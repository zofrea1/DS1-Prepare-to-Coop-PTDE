// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// A stress test for sessions of many players (2026-11-24, the 64-player work): with no 64 games to join, the world's
// own characters stand in for players. `npcs N` turns the N living characters nearest our player into white phantoms
// the game's own way (0xE407F0, as a summon sign does) and adds each to the party list as an NPC member (0xEA2510, a
// live summon: the summon-in animation and the notice), then places them in rings around our player: each takes a
// party entry (partylist.cpp, past the game's three NPC handles while the test runs) and a floating health bar with its
// name (players.cpp makes the gauges in the HUD). `npcs 0` sends them home (0xEA2A10). `perf S` measures the game
// thread's frames for S seconds (frames, mean and worst frame time, the 99th percentile) into the log and the reply
// file. Diagnostics only: a release build's remote control is a stub, so neither command ever comes.
//
// Remastered port of src/coop/stress.cpp (PTDE addresses in the comments beside Remastered's). Remastered's party
// list keeps the game's six entries until partylist.cpp is widened there (D5): `npcs` adds stand-ins only as far as
// the party's add takes them.
#include "stress.h"
#include "coop.h"  // coop_fake_app_id, coop_off_for_run
#include "achievements.h"
#include "bells.h"
#include "vagrants.h"

#include "game.h"
#include "rules.h"
#include "handout.h"
#include "handout_pair.h"
#include "hook.h"
#include "indict.h"
#include "covenant.h"
#include "items.h"
#include "knell.h"
#include "log.h"
#include "netlog.h"
#include "partylist.h"
#include "players.h"
#include "session.h"
#include "steam.h"
#include "talk.h"
#include "world.h"
#include "remote.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <vector>

namespace coop::stress {

namespace {

constexpr uintptr_t kEnemyVtable = 0x1322E68;  // PTDE 0x0118979C EnemyIns (NPCs too)
// Remastered: rcx WorldChrMan, edx handle, r8d chr type, r9b kind -> character or 0 (PTDE: edx = handle,
// stdcall(type, kind), WorldChrMan from its global). Its entry is a jump into Arxan's code (map-feat): called, never
// hooked; the body (traced in the unwrapped image) does PTDE's steps, see force_phantom.
constexpr uintptr_t kMakePhantom = 0x371990;   // PTDE 0x00E407F0
// Remastered: (rcx party, edx handle, r8d chr type, r9d 2 = NPC, f1, f2, f3 on the stack) -> al, as the summon sign's
// call at 0x4194CC passes them. PTDE stdcall(party, handle, chr type, 2 = NPC, f1, f2, f3).
constexpr uintptr_t kPartyAdd = 0x2E93B0;      // PTDE 0x00EA2510
constexpr uintptr_t kPartyLeave = 0x2E96A0;    // PTDE 0x00EA2A10: rcx party, edx handle (PTDE eax = handle, stdcall(party))
// The party list (PartyMemberInfo, partylist.h): [GameMan+0xCC8], its count at +0x14 and the member entries from +0x1C
// (0x14 bytes each, the handle first). PTDE [GameMan+0xBEC], +0x10, +0x18.
constexpr uintptr_t kGameManParty = 0xCC8;     // PTDE 0xBEC
constexpr uintptr_t kPartyCount = 0x14;        // PTDE 0x10
constexpr uintptr_t kPartyEntries = 0x1C;      // PTDE 0x18
// The character's fields read here (PTDE's in the comments).
constexpr uintptr_t kChrHandle = 0x08;         // PTDE 0x04
constexpr uintptr_t kChrEntity = 0x18;         // PTDE 0x0C: its map entity, +0x20 bit 0 disabled (PTDE +0x14)
constexpr uintptr_t kEntityFlags = 0x20;       // PTDE 0x14
constexpr uintptr_t kChrCtrl = 0x68;           // PTDE 0x28
constexpr uintptr_t kCtrlBody = 0x28;          // PTDE 0x1C: the physics body, +0x10 position, rotation from +0
constexpr uintptr_t kChrType = 0xD4;           // PTDE 0x70
constexpr uintptr_t kChrTeam = 0xD8;           // PTDE 0x74
constexpr uintptr_t kChrRate = 0x164;          // PTDE 0xF4: the update rate, -1 = not run here
constexpr uintptr_t kChrHp = 0x3E8;            // PTDE 0x2D4
// PlayerGameData's covenant byte (the vow test): PlayerIns vt+0x5D8 (0x360EB0) reads it from its PlayerGameData.
constexpr uintptr_t kPgdVow = 0x113;           // PTDE 0x10B
// WorldChrMan's character sets: +0x440 + index * 8 (PTDE +0x240 + index * 4), each {count, +8 entries of 0x38 with
// the character first} (PTDE {count, +4 entries of 0x20}); the sets the handle lookup (0x3714B0) takes: index below
// [[WorldChrMan+0x10]+0x18] + 2.
constexpr uintptr_t kWcmSets = 0x440;          // PTDE 0x240
constexpr uintptr_t kWcmInfo = 0x10;
constexpr uintptr_t kInfoBlocks = 0x18;
constexpr uintptr_t kSetEntries = 0x08;        // PTDE 0x04
constexpr uintptr_t kSetEntry = 0x38;          // PTDE 0x20

volatile LONG g_want = -1;       // npcs N (-1: no request)
volatile LONG g_perf_req = 0;    // perf S
volatile LONG g_spread = 0;
volatile LONG g_indict_req = 0;   // revenge 1 / indicted 2 (indict.cpp's tests)
volatile LONG g_barlist_req = 0;  // barlist
// Covenant tests (2.8.0), done on the game thread: 1 deed (a = which, b = units, c = forest), 2 curse (a = seconds),
// 3 vow (a = the covenant to set, -1 only reads), 4 eye (the Eye of Death's use; text = the hosts it may knock on,
// "" those named before), 5 join, 6 invade, 18 testhosts / eyehosts (text = those hosts, named only).
volatile LONG g_cov_req = 0;
volatile LONG g_cov_a = 0, g_cov_b = 0, g_cov_c = 0;
char g_cov_text[64] = "";
volatile LONG g_session_req = 0;  // coophost 1 / coopleave 2 (the hotkeys' calls, for a game not in front)      // npcs N R: the first ring's radius in tenths of a metre (0: 2.5 m)
std::vector<uint32_t> g_mine;    // the handles we made phantoms of
struct Pending {
    uint32_t handle;
    double since;
};
std::vector<Pending> g_pending;  // brought next to our player, made phantoms once their map entity is active
int g_want_now = 0;
double g_perf_until = 0;
std::vector<double> g_frames;    // frame times (ms) while measuring
LARGE_INTEGER g_last = {};
double g_freq = 0;

uint32_t rd(uintptr_t a) {
    uint32_t v = 0;
    return read32(a, &v) ? v : 0;
}

uintptr_t rdp(uintptr_t a) {  // PTDE's rd read pointers too (4 bytes there)
    uintptr_t v = 0;
    return read_ptr(a, &v) ? v : 0;
}

double now_s() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return static_cast<double>(t.QuadPart) / g_freq;
}

// A character handle's character (0x10000000 | block << 14 | place), as 0xE3E340 (Remastered 0x3714B0).
uintptr_t chr_by_handle(uint32_t handle) {
    const uintptr_t wcm = rdp(va(game::kWorldChrManVar));
    const uintptr_t set = wcm ? rdp(wcm + kWcmSets + ((handle >> 14) & 0x3F) * 8) : 0;
    const uint32_t at = handle & 0x3FFF;
    if (!set || at >= rd(set)) return 0;
    const uintptr_t entries = rdp(set + kSetEntries);
    return entries ? rdp(entries + at * kSetEntry) : 0;
}

uintptr_t body_of(uintptr_t chr) { return rdp(rdp(chr + kChrCtrl) + kCtrlBody); }

bool position(uintptr_t chr, float* xyz) {
    const uintptr_t body = body_of(chr);
    if (!body) return false;
    for (int i = 0; i < 3; ++i) {
        if (!read32(body + 0x10 + i * 4, reinterpret_cast<uint32_t*>(&xyz[i]))) return false;
    }
    return true;
}

// The event command Warp Character's own move (0xD71A90): the character's vt+0x30C(position, rotation, 1) with the
// rotation its body has, then +0x1FD bit 1 (warped).
// Remastered (0x480080, knell.cpp): vt+0x628 (rcx character, rdx position, r8 rotation, r9b 1), then +0x2A5 bit 1.
constexpr uintptr_t kChrWarpSlot = 0x628;   // PTDE 0x30C
constexpr uintptr_t kChrWarpFlags = 0x2A5;  // PTDE 0x1FD

void place(uintptr_t chr, const float* xyz) {
    const uintptr_t body = body_of(chr);
    if (!body) return;
    __try {
        alignas(16) float pos[4] = {xyz[0], xyz[1], xyz[2], *reinterpret_cast<float*>(body + 0x1C)};
        alignas(16) float rot[4];
        std::memcpy(rot, reinterpret_cast<const void*>(body), sizeof(rot));
        using WarpFn = void (*)(uintptr_t chr, float* pos, float* rot, uint8_t);
        reinterpret_cast<WarpFn>(*ptr<uintptr_t>(*ptr<uintptr_t>(chr) + kChrWarpSlot))(chr, pos, rot, 1);
        *ptr<uint8_t>(chr + kChrWarpFlags) |= 2;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// Util_RequestRegene (0xD5D820, stdcall(bonfire object)): the rest of a bonfire's menu (test command regene).
// Remastered: the Lua native 0x4B1280 (rcx the script's context, unused; edx the bonfire), world.cpp's kRequestRegene.
constexpr uintptr_t kRequestRegene = 0x4B1280;  // PTDE 0x00D5D820

bool call_regene(int obj) {
    __try {
        reinterpret_cast<uintptr_t (*)(uintptr_t, uintptr_t)>(va(kRequestRegene))(0, static_cast<uintptr_t>(obj));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

uintptr_t party() {
    const uintptr_t gm = rdp(va(game::kGameManVar));
    return gm ? rdp(gm + kGameManParty) : 0;
}

bool in_party(uintptr_t p, uint32_t handle) {
    for (int i = 0; i < partylist::entries(); ++i) {
        if (rd(p + kPartyEntries + i * 0x14) == handle) return true;
    }
    return false;
}

uintptr_t make_phantom(uint32_t handle) {
    uintptr_t chr = 0;
    __try {
        // chr type 1: a white phantom; kind 1: a white sign's
        using MakeFn = uintptr_t (*)(uintptr_t wcm, uint32_t handle, int32_t type, uint8_t kind);
        chr = reinterpret_cast<MakeFn>(va(kMakePhantom))(rdp(va(game::kWorldChrManVar)), handle, 1, 1);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    return chr;
}

// The steps of 0xE407F0 past its test (vt+0x9C, true only for the human characters NPC summons are): enemies stand in
// as phantoms too. Chr type 1 (+0x70) and the type's handler (vt+0x98), the team for it (0xE66AB0: ecx = the sign's
// kind, edx = the type), then 0xE4FB50 (esi = the character).
// Remastered (0x371990's body, traced in the unwrapped image): the test is vt+0x140 (false for EnemyIns, as PTDE's
// vt+0x9C is), then the character enabled (0x325B20(chr, 0); PTDE did the same inline: the stand-ins are enabled
// already), chr type +0xD4 and the type's handler vt+0x138, the sign's kind written to the character's PlayerGameData
// (vt+0x168, +0x118: Remastered only; an EnemyIns has none, its vt+0x168 returns 0, so that step is not one of ours),
// the team +0xD8 unless 5 from 0x3224F0 (ecx = the type, edx = the sign's kind: its switch is on ecx), then 0x355D90
// (rcx = the character). Both functions' entries are jumps into Arxan's code: called, never hooked.
// 0x355D90 (PTDE 0xE4FB50) is a PlayerIns step: unless the character's +0x7D8 (PTDE +0x60C) holds one already, it
// builds the face holder there from the character's PlayerGameData (vt+0x168, PTDE vt+0xAC). The game takes it only
// past 0x371990's test vt+0x140 (PTDE vt+0x9C), true for PlayerIns alone (NPC summons are PlayerIns). An EnemyIns has
// neither: its fields end below +0x5B0 (PTDE +0x438), so the step read what lies past the character, and where that
// was 0 it built the holder from no PlayerGameData and faulted in the face weights (0x7548F3 reading 0x4E0, PTDE
// 0xBF5320 reading 0x3A0): that stand-in was refused (2026-12-02 xplay11, `npcs 20` at MaxPlayers 12: 11 of 19 here,
// 1 of 19 on PTDE; the party itself had room). Had it not faulted, it would have written the holder's pointer past
// the character. So the step is taken only where the game's own test takes it.
constexpr uintptr_t kTeamForType = 0x3224F0;     // PTDE 0x00E66AB0
constexpr uintptr_t kAfterType = 0x355D90;       // PTDE 0x00E4FB50
constexpr uintptr_t kTypeHandlerSlot = 0x138;    // PTDE 0x98
constexpr uintptr_t kHumanTestSlot = 0x140;      // PTDE 0x9C: true for PlayerIns, false for EnemyIns

bool force_phantom(uintptr_t chr) {
    __try {
        *ptr<int32_t>(chr + kChrType) = 1;
        reinterpret_cast<void (*)(uintptr_t)>(*ptr<uintptr_t>(*ptr<uintptr_t>(chr) + kTypeHandlerSlot))(chr);
        if (*ptr<int32_t>(chr + kChrTeam) != 5) {
            *ptr<int32_t>(chr + kChrTeam) = reinterpret_cast<int32_t (*)(int32_t, int32_t)>(va(kTeamForType))(1, 1);
        }
        if (reinterpret_cast<bool (*)(uintptr_t)>(*ptr<uintptr_t>(*ptr<uintptr_t>(chr) + kHumanTestSlot))(chr)) {
            reinterpret_cast<void (*)(uintptr_t)>(va(kAfterType))(chr);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

// A floating bar's record keeps a name pointer at +0x10 (PTDE +0x10). The bar filler (0x670010; PTDE 0x1012C30) takes
// it from the character: an NPC summon's name (vt+0x160, vt+0x100; PTDE vt+0xA8, vt+0x80), else its PlayerGameData's
// (vt+0x168 -> 0x762A60, which never gives null; PTDE vt+0xAC + 0xA0). A stand-in (EnemyIns) has neither, so its
// record keeps the pointer it had: null in a record no one used yet (MenuMan's constructor 0x719E2D; move_records).
// PTDE's gauge hands that null to its text's setter, which takes it as empty (0x79F790): a bar without a name.
// Remastered's gauge update (0x6F5D80) measures the string itself (0x6F604C `cmp word ptr [rdx], 0`) and faulted on
// it about 30 ms after the first stand-in joined the party (2026-12-02, `npcs 5` and `npcs 20`: the game closed).
// So before stand-ins join, every record without a name gets an empty one, as PTDE shows it. Players never come here:
// only the stress test lets characters of other kinds into the filler (players.cpp hk_bars_kind).
constexpr uintptr_t kRecordName = 0x10;
const wchar_t kNoName[1] = {0};

void name_records() {
    const wchar_t* const empty = kNoName;
    for (int slot = 0;; ++slot) {
        const uintptr_t rec = players::bar_record(slot);
        if (!rec) break;
        uintptr_t name = 0;
        if (read_ptr(rec + kRecordName, &name) && !name) write(rec + kRecordName, &empty, sizeof(empty));
    }
}

bool party_add(uintptr_t p, uint32_t handle) {
    using AddFn = char (*)(uintptr_t, uint32_t, int32_t, int32_t, int32_t, int32_t, int32_t);
    __try {
        return reinterpret_cast<AddFn>(va(kPartyAdd))(p, handle, 1, 2, -1, -1, -1) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void party_leave(uintptr_t p, uint32_t handle) {
    __try {
        reinterpret_cast<void (*)(uintptr_t, uint32_t)>(va(kPartyLeave))(p, handle);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

struct Candidate {
    uint32_t handle;
    uintptr_t chr;
    float d2;
};

// The characters that carry a talk script: a bonfire's own character (c1000, no model to see; its script is the
// bonfire's "Rest" and menu) and the NPCs. Left out of the stand-ins: on 2026-12-02 (xplay11, both games) the Burg
// bonfire's c1000_0001 (handle 10004008) was the nearest to a player at the bonfire, stood in 2.5 m off as Bar 0, and
// its bar hung over nothing. The map talk managers as talk.cpp walks them (TalkMan +0x18 groups of 0x30, +0x10 their
// maps of 0x60, +0x28 entries of 0x48 at +0x20, the talk id at +0x20; PTDE +0x14/0x1C, +8/0x3C, +0x18/0x2C at +0x14,
// +0x10), each talk id's character handle from the game's own lookup.
constexpr uintptr_t kTalkManVar = 0x1C7B648;    // PTDE 0x0137D7C8
constexpr uintptr_t kHandleByTalk = 0x3712E0;   // PTDE 0x00E3D560: (WorldChrMan, talk id) -> handle, < 0 none

int handle_by_talk(uintptr_t wcm, int talk) {
    __try {
        return reinterpret_cast<int (*)(uintptr_t, int)>(va(kHandleByTalk))(wcm, talk);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

std::vector<uint32_t> talker_handles(uintptr_t wcm) {
    std::vector<uint32_t> out;
    const uintptr_t man = rdp(va(kTalkManVar));
    const uintptr_t groups = man ? rdp(man + 0x20) : 0;
    if (!groups) return out;
    const uint32_t group_n = rd(man + 0x18);
    for (uint32_t g = 0; g < group_n && g < 64; ++g) {
        const uintptr_t group = groups + g * 0x30;
        const uintptr_t maps = rdp(group + 0x18);
        const uint32_t map_n = maps ? rd(group + 0x10) : 0;
        for (uint32_t m = 0; m < map_n && m < 64; ++m) {
            const uintptr_t mgr = maps + m * 0x60;
            const uintptr_t entries = rdp(mgr + 0x20);
            const uint32_t entry_n = entries ? rd(mgr + 0x28) : 0;
            for (uint32_t e = 0; e < entry_n && e < 1024; ++e) {
                const int talk = static_cast<int>(rd(entries + e * 0x48 + 0x20));
                if (talk < 0) continue;
                const int handle = handle_by_talk(wcm, talk);
                if (handle >= 0) out.push_back(static_cast<uint32_t>(handle));
            }
        }
    }
    return out;
}

// The living, enabled characters of the loaded map blocks that are not phantoms yet and carry no talk script,
// nearest first.
// Remastered: the sets the handle lookup takes (see kWcmSets); each one's handle read from the character (+8; PTDE
// made it from the set and the place, 0x10000000 | block << 14 | place).
std::vector<Candidate> candidates(uintptr_t me, const float* at) {
    std::vector<Candidate> out;
    const uintptr_t wcm = rdp(va(game::kWorldChrManVar));
    if (!wcm) return out;
    const std::vector<uint32_t> talkers = talker_handles(wcm);
    const uint32_t sets = rd(rdp(wcm + kWcmInfo) + kInfoBlocks) + 2;
    for (uint32_t block = 0; block < sets && block < 64; ++block) {
        const uintptr_t set = rdp(wcm + kWcmSets + block * 8);
        if (!set) continue;
        const uint32_t n = rd(set);
        const uintptr_t entries = rdp(set + kSetEntries);
        if (!entries || n > 4096) continue;
        for (uint32_t i = 0; i < n; ++i) {
            const uintptr_t chr = rdp(entries + i * kSetEntry);
            if (!chr || chr == me || rdp(chr) != va(kEnemyVtable)) continue;
            uint8_t flags = 0;
            if (!read8(rdp(chr + kChrEntity) + kEntityFlags, &flags) || (flags & 1)) continue;  // disabled
            const int32_t hp = static_cast<int32_t>(rd(chr + kChrHp));
            const int32_t type = static_cast<int32_t>(rd(chr + kChrType));
            if (hp <= 0 || type == 1 || type == 2 || type == 0xC) continue;
            uint32_t handle = 0;
            if (!read32(chr + kChrHandle, &handle) || handle == 0xFFFFFFFF) continue;
            if (std::find(talkers.begin(), talkers.end(), handle) != talkers.end()) continue;
            float p[3];
            if (!position(chr, p)) continue;
            const float dx = p[0] - at[0], dy = p[1] - at[1], dz = p[2] - at[2];
            out.push_back({handle, chr, dx * dx + dy * dy + dz * dz});
        }
    }
    std::sort(out.begin(), out.end(), [](const Candidate& a, const Candidate& b) { return a.d2 < b.d2; });
    return out;
}

// barlist: every floating bar that has a character or is shown, into the log: its character (handle, kind, chr type),
// where its body stands and how far that is from ours, where its model stands (the filler places the bar from the
// model's matrix, [chr+0x60]+0x30 as 3x4 rows, else the control's at [chr+0x68]+0xA0; PTDE [chr+0x24]+0x20), and
// where its record puts it on screen (+0 x, +4 y, +8 depth, +0xC shown). For telling which character a bar on screen
// belongs to (2026-12-02: with `bars 1` one bar stayed over our own character's head).
constexpr uintptr_t kPlayerVtable = 0x13251F0;  // PTDE 0x0118A5D4 PlayerIns
constexpr uintptr_t kChrModel = 0x60;           // PTDE 0x24
constexpr uintptr_t kModelMatrix = 0x30;        // PTDE 0x20

void log_bars() {
    const uintptr_t me = game::player();
    float at[3] = {};
    const bool have_me = me && position(me, at);
    int listed = 0;
    for (int slot = 0; slot < players::kMaxBars; ++slot) {
        const uintptr_t rec = players::bar_record(slot);
        if (!rec) break;
        const uintptr_t chr = players::bar_chr(slot);
        uint8_t shown = 0;
        float sx = 0, sy = 0, depth = 0;
        read8(rec + 0xC, &shown);
        read(rec, &sx);
        read(rec + 4, &sy);
        read(rec + 8, &depth);
        if (!chr && !shown) continue;
        ++listed;
        uint32_t handle = 0xFFFFFFFF;
        read32(chr + kChrHandle, &handle);
        const uintptr_t vt = rdp(chr);
        const char* kind = !chr ? "none" : vt == va(kEnemyVtable) ? "EnemyIns" : vt == va(kPlayerVtable) ? "PlayerIns"
                                                                                                    : "other";
        float p[3] = {}, m[3] = {};
        const bool placed = chr && position(chr, p);
        const uintptr_t model = chr ? rdp(chr + kChrModel) : 0;
        bool modelled = model != 0;
        for (int i = 0; modelled && i < 3; ++i) modelled = read(model + kModelMatrix + i * 0x10 + 0xC, &m[i]);
        float d = -1, dm = -1;
        if (have_me && placed) d = std::sqrt((p[0] - at[0]) * (p[0] - at[0]) + (p[1] - at[1]) * (p[1] - at[1]) +
                                             (p[2] - at[2]) * (p[2] - at[2]));
        if (have_me && modelled) dm = std::sqrt((m[0] - at[0]) * (m[0] - at[0]) + (m[1] - at[1]) * (m[1] - at[1]) +
                                                (m[2] - at[2]) * (m[2] - at[2]));
        LOG_INFO("[coop] Bar %d: character %llX (handle %08X, %s, chr type %d%s) body at (%.1f, %.1f, %.1f) %.1f m "
                 "from ours, model %llX at (%.1f, %.1f, %.1f) %.1f m from ours; record: screen (%.0f, %.0f) depth "
                 "%.3f, %s", slot, static_cast<unsigned long long>(chr), handle, kind,
                 chr ? static_cast<int>(rd(chr + kChrType)) : -1, chr == me && chr ? ", OURS" : "", p[0], p[1], p[2],
                 d, static_cast<unsigned long long>(model), m[0], m[1], m[2], dm, sx, sy, depth,
                 shown ? "shown" : "hidden");
    }
    LOG_INFO("[coop] Bars listed: %d (our character %llX at (%.1f, %.1f, %.1f))", listed,
             static_cast<unsigned long long>(me), at[0], at[1], at[2]);
}

void dismiss_all() {
    const uintptr_t p = party();
    int gone = 0;
    for (uint32_t h : g_mine) {
        if (p && in_party(p, h)) {
            party_leave(p, h);
            ++gone;
        }
    }
    g_mine.clear();
    players::want_bars(0);
    partylist::set_npc_test(false);
    LOG_INFO("[coop] Stress test: %d NPC phantoms sent home", gone);
}

// The place of stand-in i: rings around our player, 12 to a ring, 1.5 m apart, the first at the asked radius.
void ring_place(size_t i, const float* at, float* out) {
    const float r0 = g_spread > 0 ? g_spread / 10.0f : 2.5f;
    const int ring = static_cast<int>(i / 12), k = static_cast<int>(i % 12);
    const float r = r0 + 1.5f * ring, a = (k + 0.5f * ring) * 6.2831853f / 12.0f;
    out[0] = at[0] + r * std::cos(a);
    out[1] = at[1] + 0.3f;
    out[2] = at[2] + r * std::sin(a);
}

void summon(int want) {
    const uintptr_t me = game::player();
    const uintptr_t p = party();
    float at[3];
    if (!me || !p || !position(me, at)) {
        LOG_INFO("[coop] Stress test: no player or party yet");
        return;
    }
    // Drop the ones that left (died, or a load took them).
    g_mine.erase(std::remove_if(g_mine.begin(), g_mine.end(), [&](uint32_t h) { return !in_party(p, h); }),
                 g_mine.end());
    if (want <= 0) {
        g_pending.clear();
        g_want_now = 0;
        dismiss_all();
        return;
    }
    g_want_now = want;
    players::want_bars(want);
    partylist::set_npc_test(true);
    // Each stand-in is brought next to our player first: one far away is not updated (its map entity inactive,
    // chr+0xF4 = -1; Remastered +0x164), and the phantom's steps fault on it. It becomes a phantom once its entity is
    // active (tick).
    int brought = 0;
    const int missing = want - static_cast<int>(g_mine.size() + g_pending.size());
    if (missing > 0) {
        for (const Candidate& c : candidates(me, at)) {
            if (brought >= missing) break;
            if (in_party(p, c.handle)) continue;
            bool queued = false;
            for (const Pending& q : g_pending) queued = queued || q.handle == c.handle;
            if (queued) continue;
            float xyz[3];
            ring_place(g_mine.size() + g_pending.size(), at, xyz);
            place(c.chr, xyz);
            g_pending.push_back({c.handle, now_s()});
            ++brought;
        }
    }
    // The ones made already go back to their places (they wander off with their AI).
    for (size_t i = 0; i < g_mine.size(); ++i) {
        const uintptr_t chr = chr_by_handle(g_mine[i]);
        if (!chr) continue;
        float xyz[3];
        ring_place(i, at, xyz);
        place(chr, xyz);
    }
    LOG_INFO("[coop] Stress test: %d NPC phantoms, %d brought over to become phantoms; party +0x14 = %d, HUD gauges %d",
             static_cast<int>(g_mine.size()), brought, static_cast<int>(rd(p + kPartyCount)), players::gauges());
}

// The stand-ins brought over: a phantom each once its entity is active (0.3 s after the move at the earliest), given
// up after 5 s.
void pending_tick() {
    if (g_pending.empty()) return;
    const uintptr_t p = party();
    if (!p) return;
    name_records();
    int made = 0, refused = 0, waited_out = 0;
    for (auto it = g_pending.begin(); it != g_pending.end();) {
        const double age = now_s() - it->since;
        const uintptr_t chr = chr_by_handle(it->handle);
        if (!chr) {
            it = g_pending.erase(it);
            continue;
        }
        const int32_t rate = static_cast<int32_t>(rd(chr + kChrRate));
        if (age < 0.3 || (rate < 0 && age < 5.0)) {
            ++it;
            continue;
        }
        if (rate < 0) {
            ++waited_out;
        } else if ((make_phantom(it->handle) || force_phantom(chr)) && party_add(p, it->handle)) {
            g_mine.push_back(it->handle);
            ++made;
        } else {
            ++refused;
        }
        it = g_pending.erase(it);
    }
    if (made || refused || waited_out) {
        LOG_INFO("[coop] Stress test: %d NPC phantoms (%d new, %d refused, %d never active); party +0x14 = %d",
                 static_cast<int>(g_mine.size()), made, refused, waited_out, static_cast<int>(rd(p + kPartyCount)));
    }
}

void perf_report() {
    if (g_frames.empty()) return;
    std::vector<double> f = g_frames;
    std::sort(f.begin(), f.end());
    double sum = 0;
    for (double v : f) sum += v;
    const double mean = sum / f.size();
    const double p99 = f[(std::min)(f.size() - 1, static_cast<size_t>(f.size() * 0.99))];
    const double p50 = f[f.size() / 2];
    LOG_INFO("[coop] Stress test perf: %d phantoms, %d frames, mean %.3f ms (%.1f FPS), median %.3f ms, 99th %.3f ms, "
             "worst %.3f ms", static_cast<int>(g_mine.size()), static_cast<int>(f.size()), mean, 1000.0 / mean, p50,
             p99, f.back());
}


// ---------------------------------------------------------------- the hand-out, in the game (handouttest N)
// The game's own pair step (0x46FF00 for every pair in order, as its loop at 0xE559DD) against handout::settle_pass,
// on random bid lists made in the game's network heap (vt+0x28 allocates, vt+0x34 frees: the heap the hand-out's
// lists come from), on the game thread: every list and count compared. Then both timed on lists of players in one
// place and in many. Records and sentinels are ours (the pair step reads only +0x04, +0x10, +0x14 of a record).
// Remastered: the heap's global 0x1B68F10 (the member record's ctor 0x354460 takes it, as PTDE's 0xE561C0 takes
// 0x13787F8), vt+0x50 allocates (rcx heap, edx size, r8d align: 0x3505E0 asks 0x18, 8 for a node), vt+0x68 frees
// (handout_pair.h); the pair step 0x3546D0 (rcx A, rdx B; handout.cpp), reading a record's +0x08, +0x10, +0x18.
constexpr uintptr_t kNetHeapVar = 0x1B68F10;   // PTDE 0x013787F8
constexpr uintptr_t kGamePairStep = 0x3546D0;  // PTDE 0x0046FF00
constexpr uintptr_t kHeapAllocSlot = 0x50;     // PTDE 0x28
volatile LONG g_handout_req = 0;  // handouttest N

using NetAllocFn = void* (*)(uintptr_t heap, size_t size, uint32_t align);
using NetFreeFn = void (*)(uintptr_t heap, void* block);
using PairStepFn = void (*)(handout::Member*, handout::Member*);

struct HoWorld {
    std::vector<handout::Member> recs;
    std::vector<handout::Node> heads;
    std::vector<handout::MemberNode> mnodes;
    handout::MemberNode mhead{};
    std::vector<handout::Node*> made;
    HoWorld() = default;
    HoWorld(const HoWorld&) = delete;
    // lists[i] = record i's values; order = the member list (record per member)
    bool build(uintptr_t heap, const std::vector<std::vector<uint32_t>>& lists) {
        const uintptr_t vt = *ptr<uintptr_t>(heap);
        const NetAllocFn alloc = *ptr<NetAllocFn>(vt + kHeapAllocSlot);
        const size_t m = lists.size();
        recs.assign(m, handout::Member{});
        heads.assign(m, handout::Node{});
        mnodes.assign(m, handout::MemberNode{});
        mhead.next = mhead.prev = &mhead;
        for (size_t i = 0; i < m; ++i) {
            handout::Node* h = &heads[i];
            h->next = h->prev = h;
            recs[i].id = static_cast<uint32_t>(i);
            recs[i].heap = heap;
            recs[i].head = h;
            recs[i].count = static_cast<int64_t>(lists[i].size());
            handout::MemberNode* mn = &mnodes[i];
            mn->rec = &recs[i];
            mn->next = &mhead;
            mn->prev = mhead.prev;
            mhead.prev->next = mn;
            mhead.prev = mn;
        }
        size_t most = 0;
        for (const auto& l : lists) most = (std::max)(most, l.size());
        for (size_t k = 0; k < most; ++k) {  // made interleaved, as reports arrive
            for (size_t i = 0; i < m; ++i) {
                if (k >= lists[i].size()) continue;
                auto* n = static_cast<handout::Node*>(alloc(heap, sizeof(handout::Node), 8));
                if (!n) return false;
                made.push_back(n);
                n->value = lists[i][k];
                handout::Node* h = &heads[i];
                n->next = h;
                n->prev = h->prev;
                h->prev->next = n;
                h->prev = n;
            }
        }
        return true;
    }
    // record i's list as places in `made` (the same in both worlds when the same entries are left)
    std::vector<int> list_of(size_t i) const {
        std::vector<int> out;
        for (const handout::Node* n = heads[i].next; n != &heads[i]; n = n->next) {
            out.push_back(static_cast<int>(std::find(made.begin(), made.end(), n) - made.begin()));
        }
        return out;
    }
    void release(uintptr_t heap) {  // what the pass left
        const NetFreeFn fr = *ptr<NetFreeFn>(*ptr<uintptr_t>(heap) + handout::kHeapFreeSlot);
        for (size_t i = 0; i < recs.size(); ++i) {
            handout::Node* n = heads[i].next;
            while (n != &heads[i]) {
                handout::Node* next = n->next;
                fr(heap, n);
                n = next;
            }
            heads[i].next = heads[i].prev = &heads[i];
        }
    }
};

double ho_ms(const LARGE_INTEGER& a, const LARGE_INTEGER& b) {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    return static_cast<double>(b.QuadPart - a.QuadPart) * 1000.0 / static_cast<double>(f.QuadPart);
}

void game_pass(HoWorld& w) {
    const PairStepFn step = reinterpret_cast<PairStepFn>(va(kGamePairStep));
    for (handout::MemberNode* a = w.mhead.next; a != &w.mhead; a = a->next)
        for (handout::MemberNode* b = a->next; b != &w.mhead; b = b->next) step(a->rec, b->rec);
}

// Places: each member's enemies are its place's (places = 1: everyone together; = members: everyone apart).
std::vector<std::vector<uint32_t>> ho_lists(uint32_t& seed, int members, int enemies, int places, bool random_bids) {
    auto rnd = [&seed]() {
        seed = seed * 1664525u + 1013904223u;
        return seed >> 8;
    };
    std::vector<std::vector<uint32_t>> lists(members);
    for (int i = 0; i < members; ++i) {
        const int place = i % places;
        std::vector<uint32_t>& v = lists[i];
        for (int k = 0; k < enemies; ++k) v.push_back(static_cast<uint32_t>(((place % 32) << 11) | ((k * 3 + place / 32 * 700) & 0x7FF)));
        for (size_t k = v.size(); k > 1; --k) std::swap(v[k - 1], v[rnd() % k]);
        for (uint32_t& e : v) {
            const uint32_t bid = random_bids ? (rnd() % 8 == 0 ? 0 : rnd() % 4) : 256 + rnd() % 256;
            e |= bid << 16;
        }
    }
    return lists;
}

void handout_test(int cases) {
    const uintptr_t heap = *ptr<uintptr_t>(va(kNetHeapVar));
    if (!heap) {
        LOG_INFO("[stress] handouttest: no network heap");
        return;
    }
    uint32_t seed = 20261125;
    int same = 0, differ = 0;
    long long pairs = 0, pairs_run = 0;
    for (int c = 0; c < cases; ++c) {
        uint32_t s2 = seed;
        const int members = 2 + static_cast<int>((seed = seed * 1664525u + 1013904223u) >> 8) % 63;
        const int enemies = static_cast<int>((seed = seed * 1664525u + 1013904223u) >> 8) % 120;
        const int places = 1 + static_cast<int>((seed = seed * 1664525u + 1013904223u) >> 8) % members;
        s2 = seed;
        const auto lists = ho_lists(seed, members, enemies, places, true);
        // a few enemies twice in a list
        auto lists2 = lists;
        if (c % 4 == 0) {
            for (auto& l : lists2) {
                if (l.size() > 2) l.push_back(l[(s2 >> 8) % l.size()]);
            }
        }
        HoWorld w1, w2;
        if (!w1.build(heap, lists2) || !w2.build(heap, lists2)) {
            LOG_INFO("[stress] handouttest: the network heap is full");
            w1.release(heap);
            w2.release(heap);
            return;
        }
        game_pass(w1);
        const handout::PassStats st = handout::settle_pass(&w2.mhead);
        bool ok = true;
        for (int i = 0; ok && i < members; ++i) {
            ok = w1.recs[i].count == w2.recs[i].count && w1.list_of(i) == w2.list_of(i);
        }
        ok ? ++same : ++differ;
        if (!ok && differ <= 3) {
            LOG_INFO("[stress] handouttest: case %d DIFFERS (%d members, %d enemies, %d places)", c, members, enemies,
                     places);
        }
        pairs += st.pairs;
        pairs_run += st.pairs_run;
        w1.release(heap);
        w2.release(heap);
    }
    LOG_INFO("[stress] handouttest: %d random hand-outs in the network heap, %d identical, %d different (%lld pairs, "
             "%lld shared an enemy)", cases, same, differ, pairs, pairs_run);
    struct Shape {
        int members, enemies, places;
    };
    for (const Shape sh : {Shape{8, 160, 1}, Shape{8, 160, 8}, Shape{32, 160, 1}, Shape{32, 160, 32},
                           Shape{64, 160, 1}, Shape{64, 160, 8}, Shape{64, 160, 64}}) {
        const auto lists = ho_lists(seed, sh.members, sh.enemies, sh.places, false);
        HoWorld w1, w2;
        if (!w1.build(heap, lists) || !w2.build(heap, lists)) {
            LOG_INFO("[stress] handouttest: the network heap is full");
            w1.release(heap);
            w2.release(heap);
            return;
        }
        LARGE_INTEGER t0, t1, t2;
        QueryPerformanceCounter(&t0);
        game_pass(w1);
        QueryPerformanceCounter(&t1);
        handout::settle_pass(&w2.mhead);
        QueryPerformanceCounter(&t2);
        bool ok = true;
        for (int i = 0; ok && i < sh.members; ++i) ok = w1.recs[i].count == w2.recs[i].count;
        LOG_INFO("[stress] handouttest: %2d players, %d enemies each, %2d place(s): game %.3f ms, ours %.3f ms (%s)",
                 sh.members, sh.enemies, sh.places, ho_ms(t0, t1), ho_ms(t1, t2), ok ? "same counts" : "COUNTS DIFFER");
        w1.release(heap);
        w2.release(heap);
    }
}

}  // namespace

bool remote(const char* line, char* reply, size_t size) {
    char cmd[16] = {};
    if (sscanf_s(line, "%15s", cmd, static_cast<unsigned>(sizeof(cmd))) != 1) return false;
    if (std::strcmp(cmd, "npcs") == 0) {
        int n = 0, spread = 0;
        sscanf_s(line, "%*s %d %d", &n, &spread);
        n = (std::max)(0, (std::min)(players::kMaxBars, n));
        InterlockedExchange(&g_spread, spread);
        InterlockedExchange(&g_want, n);
        std::snprintf(reply, size, "npcs %d: in the log", n);
        return true;
    }
    if (std::strcmp(cmd, "plights") == 0) {
        // plights 0|1|all: the other players' light (PlayerLights) off / on; all = on every character but ours too.
        char what[8] = {};
        sscanf_s(line, "%*s %7s", what, static_cast<unsigned>(sizeof(what)));
        if (std::strcmp(what, "count") == 0) {
            // plights count: lights refreshed on other characters since the last count, and how long that was
            static ULONGLONG last = GetTickCount64();
            const ULONGLONG now = GetTickCount64();
            const long n = world::take_lights_given();
            std::snprintf(reply, size, "plights count %ld in %llu ms", n, now - last);
            last = now;
            return true;
        }
        if (std::strcmp(what, "own") == 0) {
            // plights own 0|1: our own light put out under Chameleon by us (1) or left to the game (0)
            int on = 1;
            sscanf_s(line, "%*s %*s %d", &on);
            world::set_own_chameleon_light(on != 0);
            std::snprintf(reply, size, "plights own %s", world::own_chameleon_light() ? "on" : "off");
            return true;
        }
        const bool all = std::strcmp(what, "all") == 0;
        world::set_player_lights(all || what[0] == '1');
        world::set_lights_everyone(all);
        std::snprintf(reply, size, "plights %s", all ? "all" : world::player_lights() ? "players" : "off");
        return true;
    }
    if (std::strcmp(cmd, "talkhear") == 0) {
        // talkhear TALK LINE: the NPC with talk id TALK says LINE here as if another player's game had begun it.
        int talk = -1, line_id = -1;
        sscanf_s(line, "%*s %d %d", &talk, &line_id);
        talk::test_hear(talk, line_id);
        std::snprintf(reply, size, "talkhear %d %d: in the log", talk, line_id);
        return true;
    }
    if (std::strcmp(cmd, "talkguard") == 0) {
        // talkguard 0|1: the guard of our own talk against another game's lines off (as before 2.8.0) or on.
        int on = 1;
        sscanf_s(line, "%*s %d", &on);
        talk::set_guard_test(on != 0);
        std::snprintf(reply, size, "talkguard %d", on != 0 ? 1 : 0);
        return true;
    }
    if (std::strcmp(cmd, "talkstate") == 0) {
        talk::test_state(reply, static_cast<int>(size));
        return true;
    }
    if (std::strcmp(cmd, "look") == 0) {
        // look N: our own character drawn with look N (0 game, 1 blue, 2 white, 3 dark; -1 back to the role's).
        int n = -1;
        sscanf_s(line, "%*s %d", &n);
        session::set_test_look(n);
        std::snprintf(reply, size, "look %d", n);
        return true;
    }
    if (std::strcmp(cmd, "chrtype") == 0) {
        // chrtype N: our own character's chr type set to N (0x455FC0; tests of the phantom looks).
        int n = 0;
        sscanf_s(line, "%*s %d", &n);
        InterlockedExchange(&g_cov_a, n);
        InterlockedExchange(&g_cov_req, 13);
        std::snprintf(reply, size, "chrtype %d", n);
        return true;
    }
    if (std::strcmp(cmd, "remake") == 0) {
        // remake ENTITY: that character made again from the map now (tests of the lizards' return).
        int entity = 0;
        sscanf_s(line, "%*s %d", &entity);
        InterlockedExchange(&g_cov_a, entity);
        InterlockedExchange(&g_cov_req, 17);
        std::snprintf(reply, size, "remake %d: asked", entity);
        return true;
    }
    if (std::strcmp(cmd, "regene") == 0) {
        // regene OBJECT: rest as a bonfire's menu does (Util_RequestRegene, 0xD5D820), for tests of a rest's world reset.
        int obj = 0;
        sscanf_s(line, "%*s %d", &obj);
        InterlockedExchange(&g_cov_a, obj);
        InterlockedExchange(&g_cov_req, 16);
        std::snprintf(reply, size, "regene %d: asked", obj);
        return true;
    }
    if (std::strcmp(cmd, "chrstate") == 0) {
        // chrstate ENTITY: that character's state in the log (tests: HP, the disabled bit, flags, AI, mover).
        int entity = 0;
        sscanf_s(line, "%*s %d", &entity);
        InterlockedExchange(&g_cov_a, entity);
        InterlockedExchange(&g_cov_req, 15);
        std::snprintf(reply, size, "chrstate %d: in the log", entity);
        return true;
    }
    if (std::strcmp(cmd, "hitlog") == 0) {
        // hitlog on|off: each of our player's hits on an enemy in the log, with the game's gate that stopped it.
        const bool on = !std::strstr(line, " off");
        std::snprintf(reply, size, "hitlog %s", rules::hit_log(on));
        return true;
    }
    if (std::strcmp(cmd, "knellprice") == 0) {
        // knellprice SIGN BLADE: the Death Knell's price now, as if we had gone to a summon sign (SIGN 1) or to a
        // co-operator (0), as a blade of the Darkmoon (BLADE 1) or not; no stagger (2.8.0 tests).
        int sign = 0, blade = 0;
        sscanf_s(line, "%*s %d %d", &sign, &blade);
        InterlockedExchange(&g_cov_a, sign);
        InterlockedExchange(&g_cov_b, blade);
        InterlockedExchange(&g_cov_req, 14);
        std::snprintf(reply, size, "knellprice sign %d blade %d: in the log", sign, blade);
        return true;
    }
    if (std::strcmp(cmd, "give") == 0) {
        // give ID [N]: N of the goods ID into the inventory (tests).
        int id = 0, n = 1;
        sscanf_s(line, "%*s %d %d", &id, &n);
        InterlockedExchange(&g_cov_a, id);
        InterlockedExchange(&g_cov_b, n);
        InterlockedExchange(&g_cov_req, 9);
        std::snprintf(reply, size, "give %d x%d: in the log", id, n);
        return true;
    }
    if (std::strcmp(cmd, "useitem") == 0) {
        // useitem ID [force]: the goods ID used as from the menu: the item check first (the co-op's answer and the
        // game's own rule, items::test_can_use), then the co-op's part of the use; `force` skips the check (up to
        // 2.9.0's test builds useitem always did). The invasion items' searches take only the test hosts' worlds
        // (testhosts; session::test_worlds), so they are not refused here any more.
        int id = 0;
        char force[16] = "";
        sscanf_s(line, "%*s %d %15s", &id, force, static_cast<unsigned>(sizeof(force)));
        InterlockedExchange(&g_cov_a, id);
        InterlockedExchange(&g_cov_b, std::strcmp(force, "force") == 0 ? 1 : 0);
        InterlockedExchange(&g_cov_req, 10);
        std::snprintf(reply, size, "useitem %d%s: in the log", id, std::strcmp(force, "force") == 0 ? " force" : "");
        return true;
    }
    if (std::strcmp(cmd, "fakeappid") == 0) {
        // fakeappid N: the Steam app check (coop.cpp, app_off) sees app N on the next tick, as if this game's Steam ran
        // it as N (2.9.0: a Steam that keeps the game on another app than the one asked for turns the co-op off for
        // the run). Not in a session. The co-op stays off for the run once it went off.
        unsigned app = 0;
        sscanf_s(line, "%*s %u", &app);
        coop_fake_app_id(app);
        std::snprintf(reply, size, "fakeappid %u: in the log%s", app, coop_off_for_run() ? " (already off)" : "");
        return true;
    }
    if (std::strcmp(cmd, "nancopy") == 0) {
        // nancopy: an other player's character here is put at (nan, nan, nan), as a copy was on the Deck (2.8.0's
        // copy_nan_watch test).
        InterlockedExchange(&g_cov_req, 12);
        std::snprintf(reply, size, "nancopy: in the log");
        return true;
    }
    if (std::strcmp(cmd, "fakeinvader") == 0) {
        // fakeinvader [N]: the host counts N invaders that are not there (1 when left out, 0 none): the blades' test, and
        // the invader limit's (2.8.0).
        int on = 1;
        sscanf_s(line, "%*s %d", &on);
        InterlockedExchange(&g_cov_a, on);
        InterlockedExchange(&g_cov_req, 8);
        std::snprintf(reply, size, "fakeinvader %d", on);
        return true;
    }
    if (std::strcmp(cmd, "forest") == 0) {
        // forest MAP HOST [RING]: a covenant ring's summon is tried now. MAP (4 hex digits, such as 0A02) is the
        // host's map a Forest Hunter's goes to instead of the Darkroot Garden's 0C00 (tests away from the forest),
        // HOST the only host whose world it takes (tests must not walk into strangers' worlds), RING a ring id put
        // on for the test (103 Cat Covenant Ring, 102 Darkmoon Blade Covenant Ring, -1 none).
        char map[8] = "", host[40] = "";
        int ring = 0;
        sscanf_s(line, "%*s %7s %39s %d", map, static_cast<unsigned>(sizeof(map)), host,
                 static_cast<unsigned>(sizeof(host)), &ring);
        if (!host[0]) {
            std::snprintf(reply, size, "forest: name the map and the host (forest MAP HOST [RING])");
            return true;
        }
        std::snprintf(g_cov_text, sizeof(g_cov_text), "%s %s", map, host);
        InterlockedExchange(&g_cov_a, ring);
        InterlockedExchange(&g_cov_req, 11);
        std::snprintf(reply, size, "forest %s %s ring %d: in the log", map, host, ring);
        return true;
    }
    if (std::strcmp(cmd, "coopprotect") == 0) {
        InterlockedExchange(&g_cov_req, 7);
        std::snprintf(reply, size, "coopprotect");
        return true;
    }
    if (std::strcmp(cmd, "coopinvade") == 0) {
        // coopinvade HOST: an invasion of the world whose host's Steam name holds HOST, and of no other (tests must
        // not walk into strangers' worlds). Without HOST nothing happens.
        char host[64] = "";
        sscanf_s(line, "%*s %63s", host, static_cast<unsigned>(sizeof(host)));
        if (!host[0]) {
            std::snprintf(reply, size, "coopinvade: name the host (coopinvade HOST)");
            return true;
        }
        strncpy_s(g_cov_text, host, _TRUNCATE);
        InterlockedExchange(&g_cov_req, 6);
        std::snprintf(reply, size, "coopinvade %s", host);
        return true;
    }
    if (std::strcmp(cmd, "coopjoin") == 0) {
        // coopjoin [HOST]: a join (our password) of the world whose host's Steam name holds HOST and of no other;
        // without HOST, of the hosts `testhosts` named (none named: no search, session::test_search_held).
        char host[64] = "";
        sscanf_s(line, "%*s %63s", host, static_cast<unsigned>(sizeof(host)));
        strncpy_s(g_cov_text, host, _TRUNCATE);
        InterlockedExchange(&g_cov_req, 5);
        std::snprintf(reply, size, "coopjoin %s", host[0] ? host : "(the test hosts)");
        return true;
    }
    if (std::strcmp(cmd, "deed") == 0) {
        // deed N [UNITS] [FOREST]: a covenant deed as if it had just happened (0 an invasion won, 1 an invader
        // repelled, 2 a boss felled), paid in the covenant's coin.
        int which = 0, units = 1, forest = 0;
        sscanf_s(line, "%*s %d %d %d", &which, &units, &forest);
        InterlockedExchange(&g_cov_a, which);
        InterlockedExchange(&g_cov_b, units);
        InterlockedExchange(&g_cov_c, forest);
        InterlockedExchange(&g_cov_req, 1);
        std::snprintf(reply, size, "deed %d x%d%s: in the log", which, units, forest ? " (forest)" : "");
        return true;
    }
    if (std::strcmp(cmd, "curse") == 0) {
        int seconds = 60;
        sscanf_s(line, "%*s %d", &seconds);
        InterlockedExchange(&g_cov_a, seconds);
        InterlockedExchange(&g_cov_req, 2);
        std::snprintf(reply, size, "curse %d s: in the log", seconds);
        return true;
    }
    if (std::strcmp(cmd, "vow") == 0) {
        // vow [N]: the character's covenant; with N it is set (a test: 0 none .. 9 Chaos Servant).
        int set = -1;
        sscanf_s(line, "%*s %d", &set);
        InterlockedExchange(&g_cov_a, set);
        InterlockedExchange(&g_cov_req, 3);
        std::snprintf(reply, size, "vow: in the log");
        return true;
    }
    if (std::strcmp(cmd, "eye") == 0 || std::strcmp(cmd, "eyehosts") == 0 || std::strcmp(cmd, "testhosts") == 0) {
        // eye [HOSTS]: the Eye of Death used now; testhosts HOSTS (or eyehosts): named only. HOSTS (parts of host
        // names, comma-separated) are the only worlds this machine's searches take, kept until named again: every
        // invasion, group invasion, blade, Forest Hunter and Eye of Death; while none is named none is searched
        // (session::test_eye_guard: a test never invades, asks or curses a stranger's world or the Deck).
        char hosts[64] = "";
        sscanf_s(line, "%*s %63s", hosts, static_cast<unsigned>(sizeof(hosts)));
        const bool use = cmd[3] == 0;
        if (!use && !hosts[0]) {
            std::snprintf(reply, size, "%s: name the hosts (%s HOST[,HOST])", cmd, cmd);
            return true;
        }
        strncpy_s(g_cov_text, hosts, _TRUNCATE);
        InterlockedExchange(&g_cov_req, use ? 4 : 18);
        std::snprintf(reply, size, "%s %s: %s", cmd, hosts[0] ? hosts : "(the hosts named before)",
                      use ? "the Eye of Death used (see the log)" : "the only hosts this machine's searches take");
        return true;
    }
    if (std::strcmp(cmd, "coophost") == 0 || std::strcmp(cmd, "coopleave") == 0) {
        InterlockedExchange(&g_session_req, cmd[4] == 'h' ? 1 : 2);
        std::snprintf(reply, size, "%s", cmd);
        return true;
    }
    if (std::strcmp(cmd, "bars") == 0) {
        int on = 1;
        sscanf_s(line, "%*s %d", &on);
        players::show_all_bars(on != 0);
        std::snprintf(reply, size, "bars %d", on != 0);
        return true;
    }
    if (std::strcmp(cmd, "barlist") == 0) {
        InterlockedExchange(&g_barlist_req, 1);
        std::snprintf(reply, size, "barlist: in the log");
        return true;
    }
    if (std::strcmp(cmd, "handout") == 0) {
        handout::describe(reply, size);
        return true;
    }
    if (std::strcmp(cmd, "handouttest") == 0) {
        int n = 200;
        sscanf_s(line, "%*s %d", &n);
        InterlockedExchange(&g_handout_req, (std::max)(1, n));
        std::snprintf(reply, size, "handouttest %d: in the log", (std::max)(1, n));
        return true;
    }
    if (std::strcmp(cmd, "bellsound") == 0) {
        int entity = 1401110, sound = 130300002;
        sscanf_s(line, "%*s %d %d", &entity, &sound);
        bells::play_sound(entity, sound);
        std::snprintf(reply, size, "bellsound %d %d: in the log", entity, sound);
        return true;
    }
    if (std::strcmp(cmd, "bellrecv") == 0 || std::strcmp(cmd, "bellsend") == 0) {
        int id = 10020;
        sscanf_s(line, "%*s %d", &id);
        if (cmd[4] == 'r') bells::received(id); else bells::send_event(id);
        std::snprintf(reply, size, "%s %d: in the log", cmd, id);
        return true;
    }
    if (std::strcmp(cmd, "ach") == 0) {
        achievements::test(line, reply, size);
        return true;
    }
    if (std::strcmp(cmd, "infohold") == 0) {
        // infohold MS: as a guest, a fellow guest's Info is dropped until MS ms after the host says it arrived (the
        // host's word comes first, xplay21b); 0 ends it. Set it before the other player joins.
        int ms = 0;
        sscanf_s(line, "%*s %d", &ms);
        session::test_info_hold(ms);
        std::snprintf(reply, size, "infohold %d", ms);
        return true;
    }
    if (std::strcmp(cmd, "msgtrace") == 0) {
        // msgtrace N: the next N new messages and bloodstains from linked games, raw, with their sender (netlog.cpp).
        int n = 40;
        sscanf_s(line, "%*s %d", &n);
        netlog::trace_messages(n);
        std::snprintf(reply, size, "msgtrace: the next %d in the log", n);
        return true;
    }
    if (std::strcmp(cmd, "lobbydump") == 0) {
        // lobbydump [N] [all]: the game's own lobby search on Spacewar (keys 1000000c = I46, 1000000d = I7; no tag)
        // asking for up to N (50) results; the log has each owner's lobby count and tag, or with "all" every lobby's
        // keys.
        int n = 50;
        char what[8] = "";
        sscanf_s(line, "%*s %d %7s", &n, what, static_cast<unsigned>(sizeof(what)));
        const bool all = std::strcmp(what, "all") == 0;
        // "untag": our tag not equal (a lobby without the key does not pass: 0 found, 2026-11-26).
        std::vector<std::pair<std::string, std::string>> except;
        if (std::strcmp(what, "untag") == 0) except.emplace_back("ptdesc_game", session::game_tag());
        steam::find_lobbies_except({{"1000000c", "I46"}, {"1000000d", "I7"}}, except, n, [n, all](std::vector<uint64_t> lobbies) {
            LOG_INFO("[diag] lobbydump: %zu lobbies (asked for up to %d)", lobbies.size(), n);
            std::map<std::string, std::pair<int, std::string>> owners;  // 2000000e+f text -> lobbies, tag
            for (uint64_t lobby : lobbies) {
                std::string kv, e, f, tag;
                for (const auto& [k, v] : steam::lobby_all_data(lobby)) {
                    kv += " " + k + "=" + v;
                    if (k == "2000000e") e = v;
                    if (k == "2000000f") f = v;
                    if (k == "ptdesc_game") tag = v;
                }
                auto& o = owners[e + "/" + f];
                ++o.first;
                o.second = tag;
                if (all) LOG_INFO("[diag] lobby %016llx:%s", static_cast<unsigned long long>(lobby), kv.c_str());
            }
            for (const auto& [id, o] : owners) {
                LOG_INFO("[diag] lobbydump owner %s: %d lobby(ies), tag '%s'", id.c_str(), o.first, o.second.c_str());
            }
        });
        std::snprintf(reply, size, "lobbydump: searching up to %d (see the log)", n);
        return true;
    }
    if (std::strcmp(cmd, "notice") == 0) {
        // notice <text>: shown in the message box as the co-op's notices are (long lines in pieces).
        const char* t = std::strstr(line, "notice");
        t = t ? t + 6 : line;
        while (*t == ' ') ++t;
        session::test_say(t);
        std::snprintf(reply, size, "notice: shown");
        return true;
    }
    if (std::strcmp(cmd, "vagrantcheck") == 0) {
        int index = 2;
        sscanf_s(line, "%*s %d", &index);
        vagrants::check_test(index);
        std::snprintf(reply, size, "vagrantcheck %d: next frame", index);
        return true;
    }
    if (std::strcmp(cmd, "vagrant") == 0) {
        // vagrant [map index (-1: the last checked)] [wander count] [h: humanity]: one at our feet, as if passed on.
        int index = -1, wanders = 2;
        char kind[8] = "";
        sscanf_s(line, "%*s %d %d %7s", &index, &wanders, kind, static_cast<unsigned>(sizeof(kind)));
        // r: Rubbish (goods 380), an item with a vagrant item lot (the Prism Stone has none).
        vagrants::add_test(index, wanders, kind[0] == 'h', kind[0] == 'r' ? 0x4000017Cu : 0u);
        std::snprintf(reply, size, "vagrant %d %d %s: in the log", index, wanders, kind[0] == 'h' ? "humanity" : "item");
        return true;
    }
    if (std::strcmp(cmd, "revenge") == 0 || std::strcmp(cmd, "indicted") == 0) {
        // revenge: the game's Revenge Request (Indictment) with our own character as a stand-in invader; indicted: what
        // an indicted invader's game does (a sin point, "You were indicted").
        InterlockedExchange(&g_indict_req, cmd[0] == 'r' ? 1 : 2);
        std::snprintf(reply, size, "%s: next frame (see the log)", cmd);
        return true;
    }
    if (std::strcmp(cmd, "perf") == 0) {
        int s = 10;
        sscanf_s(line, "%*s %d", &s);
        InterlockedExchange(&g_perf_req, (std::max)(1, s));
        std::snprintf(reply, size, "perf %d s: in the log", (std::max)(1, s));
        return true;
    }
    return false;
}

void tick() {
    // The Eye of Death's test guard (session::test_eye_guard): on once this machine's remote control is on.
    static bool eye_guard = false;
    if (!eye_guard && remote_enabled()) {
        eye_guard = true;
        session::test_eye_guard();
    }
    if (g_freq == 0) {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        g_freq = static_cast<double>(f.QuadPart);
        QueryPerformanceCounter(&g_last);
    }
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    const double dt_ms = static_cast<double>(t.QuadPart - g_last.QuadPart) * 1000.0 / g_freq;
    g_last = t;
    if (const LONG n = InterlockedExchange(&g_handout_req, 0)) handout_test(n);
    if (const LONG s = InterlockedExchange(&g_perf_req, 0)) {
        g_frames.clear();
        g_perf_until = now_s() + s;
    } else if (g_perf_until > 0) {
        g_frames.push_back(dt_ms);
        if (now_s() >= g_perf_until) {
            g_perf_until = 0;
            perf_report();
        }
    }
    if (InterlockedExchange(&g_barlist_req, 0)) log_bars();
    if (coop_off_for_run()) {
        // Off for the run (coop.cpp, app_off): what would start the session's work (and reach Steam) is not run; the
        // item, vow, give, rest and state commands are.
        const LONG c = g_cov_req;
        const bool session_test = c == 1 || c == 2 || c == 4 || c == 5 || c == 6 || c == 7 || c == 8 || c == 11;
        if (session_test) InterlockedCompareExchange(&g_cov_req, 0, c);
        const LONG s = InterlockedExchange(&g_session_req, 0), r = InterlockedExchange(&g_indict_req, 0);
        if (session_test || s || r) LOG_INFO("[diag] not run: Prepare to Co-op is off for this run");
    }
    if (const LONG r = InterlockedExchange(&g_indict_req, 0)) {
        if (r == 1) {
            indict::test_request();
        } else {
            session::test_indicted();
        }
    }
    if (const LONG s = InterlockedExchange(&g_session_req, 0)) {
        if (s == 1) session::host();
        else session::leave();
    }
    if (const LONG c = InterlockedExchange(&g_cov_req, 0)) {
        if (c == 1) {
            session::test_deed(g_cov_a, g_cov_b, g_cov_c != 0);
        } else if (c == 2) {
            session::test_curse(g_cov_a);
        } else if (c == 3) {
            const uintptr_t pgd = game::player_game_data();
            if (pgd && g_cov_a >= 0 && g_cov_a <= 9) *reinterpret_cast<uint8_t*>(pgd + kPgdVow) = static_cast<uint8_t>(g_cov_a);
            LOG_INFO("[diag] vow: %d (%ls)%s; Humanity %d, Souvenirs %d, Eyes of Death %d, Dragon Scales %d, Sunlight "
                     "Medals %d", covenant::vow(), covenant::vow_name(covenant::vow()), g_cov_a >= 0 ? " (set)" : "",
                     items::count(500), items::count(374), items::count(109), items::count(1110), items::count(375));
        } else if (c == 4) {
            if (g_cov_text[0]) session::test_eye_hosts(g_cov_text);
            if (!session::test_eye_named()) {
                LOG_INFO("[diag] eye: no host named (eye HOST[,HOST]): not used");
            } else {
                if (items::count(109) < 1) items::give(109, 1);
                LOG_INFO("[diag] eye: %s", session::gravelord_curse() ? "used in the session" : "not in a session");
            }
        } else if (c == 18) {
            session::test_eye_hosts(g_cov_text);
        } else if (c == 5) {
            session::test_join(g_cov_text);
        } else if (c == 6) {
            session::test_invade(g_cov_text);
        } else if (c == 11) {
            char map[8] = "", host[40] = "";
            sscanf_s(g_cov_text, "%7s %39s", map, static_cast<unsigned>(sizeof(map)), host,
                     static_cast<unsigned>(sizeof(host)));
            session::test_forest(map, host, static_cast<int>(g_cov_a));
        } else if (c == 7) {
            session::protect();
        } else if (c == 8) {
            session::test_invader(static_cast<int>(g_cov_a));
        } else if (c == 13) {
            const int before = game::chr_type();
            const bool ok = rules::set_player_chr_type(static_cast<int>(g_cov_a));
            if (const uintptr_t me = game::player()) *reinterpret_cast<int*>(me + kChrType) = static_cast<int>(g_cov_a);
            LOG_INFO("[diag] chrtype: %d -> %d (%s)", before, game::chr_type(), ok ? "set" : "failed");
        } else if (c == 12) {
            session::test_nan_copy();
        } else if (c == 10) {
            const int usable = g_cov_b ? 1 : items::test_can_use(g_cov_a);
            if (usable != 1) {
                LOG_INFO("[diag] useitem %d: not used (%s)", static_cast<int>(g_cov_a),
                         usable < 0 ? "no character" : "the item check refuses it now, as the menu would");
            } else {
                LOG_INFO("[diag] useitem %d%s: %s", static_cast<int>(g_cov_a),
                         g_cov_b ? " (forced past the item check)" : " (the item check allows it)",
                         items::test_use(g_cov_a) ? "handled by the co-op" : "left to the game");
            }
        } else if (c == 14) {
            knell::test_price(g_cov_a != 0, g_cov_b != 0);
        } else if (c == 15) {
            rules::log_chr_state(static_cast<int>(g_cov_a));
        } else if (c == 17) {
            rules::test_remake(static_cast<int>(g_cov_a));
        } else if (c == 16) {
            const int obj = static_cast<int>(g_cov_a);
            LOG_INFO("[diag] regene %d: resting as a bonfire's menu does", obj);
            if (!call_regene(obj)) LOG_INFO("[diag] regene %d: faulted", obj);
        } else if (c == 9) {
            const bool ok = items::give(g_cov_a, g_cov_b);
            LOG_INFO("[diag] give %d x%d: %s; now %d", static_cast<int>(g_cov_a), static_cast<int>(g_cov_b),
                     ok ? "given" : "refused", items::count(g_cov_a));
        }
    }
    const LONG want = InterlockedExchange(&g_want, -1);
    if (want >= 0 && !game::loading()) summon(static_cast<int>(want));
    if (!game::loading()) pending_tick();
}

}  // namespace coop::stress
