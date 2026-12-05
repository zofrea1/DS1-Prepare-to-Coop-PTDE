// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// Remastered port of src/coop/aimsync.cpp (PTDE addresses in the comments beside Remastered's).
#include "aimsync.h"

#include "game.h"
#include "hook.h"
#include "log.h"
#include "party.h"
#include "rules.h"
#include "steam.h"

#include <windows.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <vector>

namespace coop::aimsync {

namespace {

// BulletIns (PTDE, 0x2C0 bytes; BulletMan [0x137D6DC]: 128 in an array at +0, more in a list at +4 linked by +0x2B8).
// Initialized by 0xDA8170, stdcall(bullet, emitter +0x1A0, target, arg), from its emitter's 0xDAE800 and 0xDAF7E0;
// the target (0x40 bytes, built by 0xDACB30 from the emitter's +0x230, or 0xFD6900 for a lock-on) is copied to +0x230.
// Remastered: the init is 0x4241D0 (rcx bullet, rdx emitter +0x1A0, r8 target, r9 arg; the same order of calls:
// BulletParam, then 0x424620 = PTDE 0xDA2C60), called from 0x421317 and 0x421418, and both callers read the bullet's
// handle (+8) right after it. The target's 0x40 bytes go to +0x290 (four movaps at 0x424252..0x424273).
constexpr uintptr_t kInit = 0x4241D0;                          // PTDE 0x00DA8170
constexpr uintptr_t kInitSites[2] = {0x421317, 0x421418};      // PTDE 0x00DAE83E, 0x00DAF8B4: E8 B4 2E 00 00 / E8 B3 2D 00 00
constexpr uintptr_t kHandle = 0x08;  // PTDE 0x04: the ctor (0x423F10) sets it to -1; the callers of the init read it
constexpr uintptr_t kQuat = 0x20;    // PTDE 0x20: its orientation
constexpr uintptr_t kVel = 0x30;     // PTDE 0x30: its velocity, the homing's turn included
constexpr uintptr_t kVel2 = 0x40;    // PTDE 0x40: the same at its birth
constexpr uintptr_t kState = 0x88;   // PTDE 0x70: 1..3 flying (the init sets 1 or 2), 4 over
constexpr uintptr_t kParam = 0x94;   // PTDE 0x84: its BulletParam id (the init looks the row up by it)
constexpr uintptr_t kOwner = 0x9C;   // PTDE 0x8C: its owner's handle (to WorldChrMan's chr-by-handle 0x3714B0)
constexpr uintptr_t kTarget = 0x290; // PTDE 0x230
// The target: +0 the character's handle (-1 none), +4 an optional point object (refcounted at +0x12; we never set
// one), +0x10 the offset on the character, +0x20 a world point used without a character (0x46DA30: valid unless it
// is the game's "none" vector at 0x10D52D0), +0x30 a flag byte. The homing (0xDA34C0) turns toward it each frame by
// 0xFD6AC0 (the handle's character, 0xFE3A10, times the offset).
// Remastered: the same 0x40 bytes (the target's ctor 0x423680: handle -1, the point object at +8, a qword, 0; the
// offset and the point the "none" vector; the flag 1); the "none" vector is (0, 0, 0, 1) at 0x14B6A90, which the
// bullet's no-target test compares the point with (0x425FF6: handle -1 and the point equal to it).
constexpr uintptr_t kTargetObj = 0x08;      // PTDE 0x04
constexpr uintptr_t kNoPoint = 0x14B6A90;   // PTDE 0x010D52D0
// The characters' fields read here (PTDE's in the comments): the handle, the net handle, the controller moving it,
// its own AI's and the network's (qwords on Remastered).
constexpr uintptr_t kChrHandle = 0x08;      // PTDE 0x04
constexpr uintptr_t kChrNetHandle = 0xDC;   // PTDE 0x78
constexpr uintptr_t kChrManip = 0x70;       // PTDE 0x2C
constexpr uintptr_t kChrOwnAi = 0x570;      // PTDE 0x410
constexpr uintptr_t kChrNetAi = 0x578;      // PTDE 0x414
constexpr uintptr_t kChrRate = 0x164;       // PTDE 0xF4: the update rate, -1 = not run here
constexpr double kMatchWindow = 1.0;  // a report and its copy's birth at most this far apart
constexpr int kMaxLines = 60;

struct Birth {
    uintptr_t bullet = 0;
    uint32_t handle = 0;
    int32_t param = -1;
    double born = 0;
    uint64_t owner = 0;  // the player whose bullet it is (Steam id; 0 for ours)
    bool enemy = false;  // an enemy's: `net` is that enemy's net handle
    uint16_t net = 0;
};
struct Pending {
    uint64_t from = 0;
    Aim aim;
    double at = 0;
};

std::mutex g_lock;
std::vector<Birth> g_own;     // ours, reported on the next frame
std::vector<Birth> g_copies;  // the others' in our game, waiting for their report
std::vector<Pending> g_pending;
bool g_active = false;
// Lines logged, [0] for enemies' bullets and [1] for the players': apart, as an enemy's casts spent the one budget
// before a player's spell came (xplay24a 1.7: the 60 lines were gone by 14:42 in both games).
int g_lines[2] = {};
int g_late_lines[2] = {};
long g_sent = 0, g_applied = 0, g_late = 0;
using InitFn = void (*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t);

double seconds() {
    static LARGE_INTEGER f{};
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    LARGE_INTEGER c{};
    QueryPerformanceCounter(&c);
    return static_cast<double>(c.QuadPart) / static_cast<double>(f.QuadPart);
}

bool rd(uintptr_t addr, void* out, size_t n) {
    __try {
        std::memcpy(out, reinterpret_cast<const void*>(addr), n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool wr(uintptr_t addr, const void* in, size_t n) {
    __try {
        std::memcpy(reinterpret_cast<void*>(addr), in, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

uint32_t handle_of(uintptr_t chr) {
    uint32_t h = 0xFFFFFFFF;
    return chr && read32(chr + kChrHandle, &h) ? h : 0xFFFFFFFF;
}

uint32_t own_handle() { return handle_of(game::player()); }

// Another player's character's handle (PTDE: the players' handles, 0x10044000 (ours) and on, a range seen in the
// game's logs). Remastered: the same test by WorldChrMan's player list (game::remote_player_chrs: +0x38 count, +0x40
// entries), which is where those handles come from; no constant of the range is in either game's code.
bool player_handle(uint32_t h) {
    for (uintptr_t chr : game::remote_player_chrs()) {
        if (handle_of(chr) == h) return true;
    }
    return false;
}

bool no_point(const float* p) {
    float none[4] = {};
    return rd(va(kNoPoint), none, sizeof(none)) && std::memcmp(p, none, sizeof(none)) == 0;
}

float length(const float* v) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }

float angle_between(const float* a, const float* b) {
    const float la = length(a), lb = length(b);
    if (la < 1e-4f || lb < 1e-4f) return 0;
    float c = (a[0] * b[0] + a[1] * b[1] + a[2] * b[2]) / (la * lb);
    c = c > 1 ? 1 : (c < -1 ? -1 : c);
    return std::acos(c) * 57.29578f;
}

// Still the bullet we saw born (a slot's handle stays the same when it is used again: its parameter and state too).
bool live(const Birth& b) {
    uint32_t h = 0, state = 0;
    int32_t param = -1;
    return rd(b.bullet + kHandle, &h, 4) && h == b.handle && rd(b.bullet + kState, &state, 4) && state <= 3 &&
           rd(b.bullet + kParam, &param, 4) && param == b.param;
}

void on_born(uintptr_t bullet) {
    if (!g_active || !bullet) return;
    uint32_t owner = 0, h = 0;
    int32_t param = -1;
    if (!rd(bullet + kOwner, &owner, 4) || owner == 0xFFFFFFFF || !rd(bullet + kHandle, &h, 4) ||
        !rd(bullet + kParam, &param, 4) || param < 0) {
        return;
    }
    Birth b;
    b.bullet = bullet;
    b.handle = h;
    b.param = param;
    b.born = seconds();
    if (owner == own_handle()) {
        std::lock_guard<std::mutex> lock(g_lock);
        if (g_own.size() < 64) g_own.push_back(b);
        return;
    }
    if (player_handle(owner)) {  // the players' handles (PTDE 0x10044000 (ours) and on)
        for (const auto& r : party::remotes()) {
            if (r.chr && r.steam_id && handle_of(r.chr) == owner) {
                b.owner = r.steam_id;
                std::lock_guard<std::mutex> lock(g_lock);
                if (g_copies.size() < 64) g_copies.push_back(b);
                return;
            }
        }
        return;
    }
    // An enemy's: ours to report when this game moves it (its own AI in control, chr+0x70 == +0x570; PTDE +0x2C ==
    // +0x410), a copy to aim when the network moves it here (+0x578; PTDE +0x414).
    const uintptr_t chr = rules::chr_of_handle(owner);
    uint32_t net = 0;
    uintptr_t current = 0, own_ai = 0, net_ai = 0;
    if (!chr || !read32(chr + kChrNetHandle, &net) || static_cast<int>(net) < 0 || net > 0xFFFF ||
        !read_ptr(chr + kChrManip, &current) || !read_ptr(chr + kChrOwnAi, &own_ai) ||
        !read_ptr(chr + kChrNetAi, &net_ai) || !current) {
        return;
    }
    b.enemy = true;
    b.net = static_cast<uint16_t>(net);
    std::lock_guard<std::mutex> lock(g_lock);
    if (current == own_ai) {
        if (g_own.size() < 64) g_own.push_back(b);
    } else if (current == net_ai) {
        if (g_copies.size() < 64) g_copies.push_back(b);
    }
}

void hk_init(uintptr_t bullet, uintptr_t emitter, uintptr_t target, uintptr_t arg) {
    reinterpret_cast<InitFn>(va(kInit))(bullet, emitter, target, arg);
    __try {
        on_born(bullet);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// Our bullet's report: its launch, and its target as the other games know it (`handle`: its target's handle here).
bool report(const Birth& b, double t, Aim* a, uint32_t* handle) {
    uint8_t block[0x40] = {};
    if (!live(b) || !rd(b.bullet + kTarget, block, sizeof(block))) return false;
    uint32_t th = 0;
    std::memcpy(&th, block, 4);
    *handle = th;
    std::memcpy(a->offset, block + 0x10, 16);
    std::memcpy(a->point, block + 0x20, 16);
    if (th == 0xFFFFFFFF && no_point(a->point)) return false;  // not aimed: every game's copy leaves the same way
    a->param = b.param;
    if (!rd(b.bullet + kVel, a->vel, 12) || !rd(b.bullet + kQuat, a->quat, 16)) return false;
    a->age = static_cast<float>(t - b.born);
    a->caster = b.enemy ? 1 : 0;
    a->caster_net = b.enemy ? b.net : 0;
    a->kind = 0;
    if (th != 0xFFFFFFFF) {
        const uintptr_t chr = rules::chr_of_handle(th);
        uint32_t net = 0;
        if (chr && chr == game::player()) {
            a->kind = 2;
            a->player = steam::self();
        } else if (chr) {
            for (const auto& r : party::remotes()) {
                if (r.chr == chr && r.steam_id) {
                    a->kind = 2;
                    a->player = r.steam_id;
                }
            }
            if (!a->kind && read32(chr + kChrNetHandle, &net) && static_cast<int>(net) >= 0 && net <= 0xFFFF) {
                a->kind = 1;
                a->net = static_cast<uint16_t>(net);
            }
        }
    }
    return true;
}

// The report's target in our game: the enemy by its net handle, the player by their Steam id.
uint32_t target_here(const Aim& a) {
    if (a.kind == 1) return handle_of(rules::chr_by_net_handle(a.net));
    if (a.kind != 2) return 0xFFFFFFFF;
    if (a.player == steam::self()) return own_handle();
    for (const auto& r : party::remotes()) {
        if (r.steam_id == a.player && r.chr) return handle_of(r.chr);
    }
    return 0xFFFFFFFF;
}

void apply(const Birth& c, const Aim& a, double t) {
    uint8_t block[0x40] = {};
    float vel[3] = {};
    if (!rd(c.bullet + kTarget, block, sizeof(block)) || !rd(c.bullet + kVel, vel, 12)) return;
    uint32_t had = 0;
    uintptr_t obj = 0;
    std::memcpy(&had, block, 4);
    std::memcpy(&obj, block + kTargetObj, sizeof(obj));
    const uint32_t th = target_here(a);
    bool target = false;
    if (obj == 0 && (th != 0xFFFFFFFF || !no_point(a.point))) {
        // The caster's target: its character here (with the caster's offset on it) or the caster's point.
        std::memcpy(block, &th, 4);
        std::memcpy(block + 0x10, a.offset, 16);
        std::memcpy(block + 0x20, a.point, 16);
        target = wr(c.bullet + kTarget, block, 0x30);
    }
    // The caster's launch, when the copy is the same kind of shot (its speed within half of the caster's).
    const float sa = length(a.vel), sc = length(vel);
    const float off = angle_between(vel, a.vel);
    bool launch = false;
    if (sa > 0.01f && sc > 0.01f && std::fabs(sa - sc) <= 0.5f * sa) {
        launch = wr(c.bullet + kQuat, a.quat, 16) && wr(c.bullet + kVel, a.vel, 12) && wr(c.bullet + kVel2, a.vel, 12);
    }
    ++g_applied;
    if (g_lines[c.enemy ? 0 : 1] < kMaxLines) {
        ++g_lines[c.enemy ? 0 : 1];
        char who[40];
        if (c.enemy) {
            std::snprintf(who, sizeof(who), "enemy net %u", static_cast<unsigned>(c.net));
        } else {
            std::snprintf(who, sizeof(who), "%016llX", static_cast<unsigned long long>(c.owner));
        }
        LOG_INFO("[coop] Bullet %d of %s here: %s%s; our copy left %.1f degrees off the caster's launch "
                 "(speed %.2f, theirs %.2f), the report came %.3f s after its birth (sent %.3f s after theirs)%s",
                 a.param, who,
                 target ? (th != 0xFFFFFFFF ? "homes in on the caster's target" : "turns toward the caster's point")
                        : (a.kind ? "the caster's target is not in our world" : "kept its target"),
                 launch ? ", launched as the caster's" : ", its launch kept", off, sc, sa, t - c.born, a.age,
                 had != 0xFFFFFFFF ? " (it had a target of its own)" : "");
    }
}

// Where the caster of a report that found no copy is in our game. Each game makes its own copy of a bullet from its
// own copy of the caster (an enemy's, from the animation it plays here): a caster our game does not have, or does not
// run (update rate -1, far from our player), makes none here. Such lines come in sessions of one edition too (xplay24b,
// PTDE only: bullet 25500 three times; Remastered-only runs xplay10 and xplay15b), with no fault of the report's.
void caster_here(const Pending& p, char* out, size_t n) {
    uintptr_t chr = 0;
    if (p.aim.caster == 1) {
        chr = rules::chr_by_net_handle(p.aim.caster_net);
    } else {
        for (const auto& r : party::remotes()) {
            if (r.steam_id == p.from && r.chr) chr = r.chr;
        }
    }
    if (!chr) {
        std::snprintf(out, n, "not in our game");
        return;
    }
    int32_t rate = 0;
    rd(chr + kChrRate, &rate, 4);  // the update rate (WorldChrMan's pass; PTDE 0xE3F8D7): -1 not run here
    game::Vec3 c{}, me{};
    float angle = 0;
    if (game::chr_position(chr, &c) && game::position(&me, &angle)) {
        const float d[3] = {c.x - me.x, c.y - me.y, c.z - me.z};
        std::snprintf(out, n, "%.0f m from us, update rate %d%s", length(d), static_cast<int>(rate),
                      rate < 0 ? ", not run here" : "");
    } else {
        std::snprintf(out, n, "update rate %d", static_cast<int>(rate));
    }
}

}  // namespace

bool install() {
    bool ok = true;
    for (uintptr_t site : kInitSites) {
        ok = redirect_call(site, kInit, reinterpret_cast<const void*>(&hk_init)) && ok;
    }
    if (ok) LOG_INFO("[coop] Aimed bullets: the other players' copies take the caster's launch and target");
    return ok;
}

void tick(bool active, void (*send)(const Aim& aim)) {
    const double t = seconds();
    std::vector<Birth> own;
    {
        std::lock_guard<std::mutex> lock(g_lock);
        g_active = active;
        if (!active) {
            g_own.clear();
            g_copies.clear();
            g_pending.clear();
            return;
        }
        own.swap(g_own);
    }
    for (const Birth& b : own) {
        Aim a;
        uint32_t th = 0xFFFFFFFF;
        if (!report(b, t, &a, &th)) continue;
        if (send) send(a);
        ++g_sent;
        if (g_lines[b.enemy ? 0 : 1] < kMaxLines) {
            ++g_lines[b.enemy ? 0 : 1];
            // Aimed at a point: no character as its target (a point of its own), or a target handle that names no
            // enemy or player here.
            char why[112] = "";
            if (!a.kind && th != 0xFFFFFFFF) {
                std::snprintf(why, sizeof(why), "; its target handle %08X names no enemy or player here", th);
            } else if (!a.kind) {
                std::snprintf(why, sizeof(why), "; no character as its target, its point (%.1f, %.1f, %.1f)",
                              a.point[0], a.point[1], a.point[2]);
            }
            LOG_INFO("[coop] Bullet %d%s: %s left aimed at %s, the others told (velocity %.2f %.2f %.2f)%s", a.param,
                     b.enemy ? " of an enemy we move" : "", b.enemy ? "it" : "ours",
                     a.kind == 1 ? "an enemy" : (a.kind == 2 ? "a player" : "a point"), a.vel[0], a.vel[1], a.vel[2],
                     why);
        }
    }
    std::lock_guard<std::mutex> lock(g_lock);
    for (size_t i = 0; i < g_pending.size();) {
        const Pending& p = g_pending[i];
        bool done = false;
        for (size_t k = 0; k < g_copies.size(); ++k) {
            const Birth& c = g_copies[k];
            // A player's bullet by its caster's Steam id; an enemy's by the enemy's net handle (whichever game moves it).
            const bool same_caster = p.aim.caster == 1 ? (c.enemy && c.net == p.aim.caster_net)
                                                       : (!c.enemy && c.owner == p.from);
            if (!same_caster || c.param != p.aim.param || std::fabs(c.born - p.at) > kMatchWindow) continue;
            if (live(c)) apply(c, p.aim, t);
            g_copies.erase(g_copies.begin() + static_cast<long>(k));
            done = true;
            break;
        }
        if (done || t - p.at > kMatchWindow) {
            if (!done) ++g_late;
            if (!done && ++g_late_lines[p.aim.caster == 1 ? 0 : 1] <= 10) {
                char who[32] = " (their character)", where[96];
                if (p.aim.caster == 1) {
                    std::snprintf(who, sizeof(who), " (enemy net %u)", static_cast<unsigned>(p.aim.caster_net));
                }
                caster_here(p, where, sizeof(where));
                LOG_INFO("[coop] Bullet %d of %016llX%s: its report found no copy of it here within %.1f s (the caster "
                         "here: %s)", p.aim.param, static_cast<unsigned long long>(p.from), who, kMatchWindow, where);
            }
            g_pending.erase(g_pending.begin() + static_cast<long>(i));
        } else {
            ++i;
        }
    }
    for (size_t k = 0; k < g_copies.size();) {
        if (t - g_copies[k].born > kMatchWindow) {
            g_copies.erase(g_copies.begin() + static_cast<long>(k));  // unaimed: no report comes for it
        } else {
            ++k;
        }
    }
}

void on_aim(uint64_t from, const Aim& aim) {
    std::lock_guard<std::mutex> lock(g_lock);
    if (!g_active || g_pending.size() >= 64) return;
    Pending p;
    p.from = from;
    p.aim = aim;
    p.at = seconds();
    g_pending.push_back(p);
}

}  // namespace coop::aimsync
