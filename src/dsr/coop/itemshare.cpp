// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#include "itemshare.h"

#include "game.h"
#include "hook.h"
#include "log.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>

namespace coop::itemshare {

namespace {

// ---------------------------------------------------------------- the game's floor items
// The item manager ([0x1C7A0C8]; PTDE [0x137D6BC]) keeps the items on the floor as objects of 0x100 bytes (PTDE 0xC0);
// +0x20 (PTDE +0x10) is the entry they are made from, 0x9C bytes (PTDE 0x90): +0x00 the handle (the kind in the low 4
// bits, an id above, given by the manager that makes it), +0x08 the event flag a pickup sets (-1 none), +0x0C the
// character it came from (-1), +0x10 the position (x, y, z, w), +0x20 the floor it lies on, +0x24 the pickup radius,
// +0x28 flags (0x40 can be picked up, 0x80 the other players' too), +0x2C the number of items, +0x30 the items, 16
// bytes each: {id with its category in the top 4 bits, -1, count, durability}, six at most. Remastered only: +0x90
// where it came from (-1 a player's drop), +0x94 the dropper's word ([[0x1C8B038]+0xB0], read by 0x7F6500), +0x98 the
// dropper's PlayerGameData+0x11C (PlayerIns vtable +0x168, 0x35C920: PlayerIns+0x578). Only the game's record of a
// pickup reads those three (the give 0x3FE3B0 -> 0x0F6450: +0x90 = -1 is "our own drop" when +0x94 is our word, else
// "another player's"); the item packets carry them along. Between the games a drop is PTDE's 0x90 bytes (the wire's
// kItemEntryBytes, cross-play): ours goes out without them, and our copy of another's gets ours (fill_extra).
// A player's drop from the inventory (0x3FB630 -> 0x3FB6D0; PTDE 0xDC8C60 from the menus -> 0xDC88E0, also the part of
// a pickup that did not fit) is kind 1, made at the player's feet. Unless the item's param says otherwise (0x400390:
// weapon +0x104 bit 0, armor +0xDE bit 6, ring +0x3C bit 2, goods +0x46 bit 4; PTDE's goods bit is 3) it gets 0x80, and
// then goes through 0x3FDCD0 (PTDE 0xDC7E90): a summoned client asks the host for it (packet 0x2A, kind 3), the host
// (or a solo player) makes it with 0x3FDE30 -> 0x3FDF60 (PTDE 0xDC7E00 -> 0xDC7D20) and the host tells its clients
// (kind 4): in vanilla co-op the host's phantoms see the host's drop and can pick it up. Prepare to Co-op runs every
// game's item manager as its own world's (rules.cpp, kItemClientChecks: a guest's items are its own, and the host's
// item packets are dropped), so until 1.4.0 a drop lay in its player's game alone.
// Pickup (0x3FB120, rcx = manager, edx = handle; PTDE 0xDC9460, stdcall(manager, handle)): its entry is an Arxan jump
// stub (the body from 0x3FB144), so it is called as the game calls it and never hooked; its calls are redirected
// instead: the action 0x4D03F0 (PTDE 0xD535A0, the function's only caller there) at 0x4D040A, and two inlined copies of
// that action at 0x4D0112 and 0x4D01AE. An item with 0x80 goes through 0x3FE0C0 (PTDE 0xDC8EB0: a client asks the host,
// kind 5; else 0x3FE210, PTDE 0xDC8E50: removed with 0x3FDAB0, which tells clients, and given), one without is removed
// with 0x3FDB30 (PTDE 0xDC76F0) and given with 0x3FE3B0 (PTDE 0xDC8CD0; the items that do not fit are dropped again).
// Invaders (the user's choice, 2026-11-25, rolling back the rule of the Grok review be211f6c that kept them out): an
// invader's game keeps the game's own client rules (it loots nothing of the host's world), so the host's game joins
// the two channels. On the host every shared drop keeps or gets 0x80, the game's own "the clients see it too": the
// host's drop (0x3FDE30 sends it to the clients as packet 0x2A kind 4 when 0x80 is set at 0x3FDE77; PTDE 0xDC7E1B), an
// invader's (its game asks the host with kind 3; the host makes it with 0x3FDE30 and hk_net_create shares it with the
// co-op players) and the host's copy of a co-op guest's (made with 0x3FDE30 too, so it is sent to the invaders). Co-op
// guests drop the host's item packets (rules.cpp) and see the shared copies only. Every way a shared drop leaves the
// host's floor tells both sides: the host's pickup of a 0x80 item goes through 0x3FE210 -> 0x3FDAB0 (which tells the
// clients, kind 2), a guest's through remote_claim -> drop_copy (0x3FDAB0 for a 0x80 item), and an invader's pickup
// request (kind 5, answered in the item packet reader at 0x3FD5E5: 0x3FE2F0 tells the invader it is theirs, then
// 0x3FDAB0 at 0x3FD639; PTDE 0xDC906A, 0xDC78A0 at 0xDC908E) is seen by hk_client_pickup, which tells the co-op players
// it is gone. Remastered has a second copy of that answer (find, 0x3FE2F0, 0x3FDAB0 at 0x3FE1EF), reached only through
// Arxan's stubs: redirected too. Off the host (a co-op guest), a drop we share loses its 0x80 at once (before 0x3FDE30
// reads it), and our copies of the others' never have it.
// Kind 1 holds 30 at most: its maker 0x3F9050 (PTDE 0xDC7B30) removes the oldest ([manager+0x28]'s handle, 0x3FDB30 at
// 0x3F915D; PTDE 0xDC76F0 from 0xDC7BAA) while [manager+0x18] (PTDE +0x14) >= 30 before it links a new one, past our
// pickup too. A copy is made only while there is room, and one the cap took from our floor (gone outside a load) is
// made again once there is (tick).
constexpr uintptr_t kItemManVar = 0x1C7A0C8;  // PTDE 0x0137D6BC
constexpr uintptr_t kNetCreate = 0x3FDF60;    // PTDE 0x00DC7D20: (rcx manager, rdx entry) -> the object (a shared item made here)
// PTDE 0x00DC7C80 made by kind (ecx = entry, edx = manager), and 0xDC7B30 for kind 1. Remastered's dispatch by kind
// (0x3FB0D0) first sends a 0x80 entry to 0x3FDCD0 and has no direct caller; every entry made here is kind 1 without
// 0x80, so its kind-1 maker is called: (rcx manager, rdx entry) -> the object.
constexpr uintptr_t kCreate = 0x3F9050;
constexpr uintptr_t kPickup = 0x3FB120;       // PTDE 0x00DC9460: (rcx manager, edx handle); an Arxan jump stub
constexpr uintptr_t kPickupBody = 0x3FB144;   // its body, past the stub: call 0x3F8600 (the find) ; mov rdx,rax ; test rax,rax
// The pickup's calls (PTDE: the function was detoured, its one caller 0xD535AD): the action 0x4D03F0's and its two
// inlined copies'.
constexpr uintptr_t kPickupSites[3] = {0x4D040A, 0x4D0112, 0x4D01AE};
constexpr uintptr_t kFind = 0x3F8600;       // PTDE 0x00DC4AE0: (rcx manager, edx handle) -> the object, 0 none
constexpr uintptr_t kRemove = 0x3FDB30;     // PTDE 0x00DC76F0: (rcx manager, edx handle, r8b 1)
constexpr uintptr_t kHostMake = 0x3FDE30;   // PTDE 0x00DC7E00: (rcx manager, rdx entry): made, and sent to the clients when 0x80 is set
constexpr uintptr_t kTellRemove = 0x3FDAB0; // PTDE 0x00DC78A0: (rcx manager, edx handle): removed, and the clients told (host)
// The host's answer to a client's pickup request: call 0x3FDAB0 (PTDE 0x00DC908E), and Remastered's second copy of it.
constexpr uintptr_t kClientPickupCalls[2] = {0x3FD639, 0x3FE1EF};
constexpr uintptr_t kWordVar = 0x1C8B038;   // no PTDE twin: [[it]+0xB0] is the word a drop of ours carries at +0x94
constexpr uintptr_t kWord = 0xB0;
constexpr uintptr_t kPgdWord = 0x11C;       // no PTDE twin: PlayerGameData+0x11C, a drop of ours carries it at +0x98
constexpr uintptr_t kObjEntry = 0x20;       // PTDE 0x10
constexpr uintptr_t kObjFlags = kObjEntry + 0x28;
constexpr size_t kGameEntryBytes = 0x9C;    // Remastered's entry: PTDE's 0x90 bytes, then +0x90, +0x94, +0x98
constexpr uint64_t kInvaderTaker = 1;        // "taken by an invader" in our taken messages (no player's id)
constexpr uint32_t kPlayerDrop = 1;
constexpr uint32_t kCanPickUp = 0x40;
constexpr uint32_t kShared = 0x80;
constexpr int kMaxItems = 6;
constexpr uintptr_t kDropCount = 0x18;  // the manager's count of kind-1 items (PTDE 0x14)
constexpr uint32_t kDropCap = 30;       // 0x3F9050 removes the oldest at this many
constexpr float kMakeNear = 60.0f;     // a copy is made once our player is this near it
constexpr int kMaxRemade = 3;          // a copy taken off our floor that often is not made again
constexpr size_t kMaxDrops = 96;
constexpr float kAtOurFeet = 5.0f;   // a drop of ours lies here (a queued one waits a frame or so)
constexpr double kClaimWait = 3.0;  // a request the host did not answer may be made again after this
static_assert(kEntryBytes <= kGameEntryBytes, "PTDE's entry is the first part of Remastered's");

// The registry: every shared drop of this session, ours and the others', in every game.
struct Shared {
    Drop d;
    uint32_t handle = 0;  // our copy of it (the original if it is ours); 0 none here (not made yet, or gone)
    bool made = false;    // our copy was made: never made again (a load took it away, as it takes our own drops)
    bool taken = false;
    uint64_t taker = 0;
    double claimed_at = 0;  // our request to pick it up went to the host then (a guest)
    bool loaded_since = false;  // a load came since our copy was made: a copy missing now went with it
    int remade = 0;             // times our copy was made again after the cap (or a block) took it
    // The host gave it to us while our copy was gone from our floor (not by a load) and could not be made again then:
    // the cap's 30 left no room, or the making failed. Made and taken by tick once there is room; the others took
    // theirs off their floors on the host's word, so this is the only way it still comes to us.
    bool granted = false;
    int grant_tries = 0;  // makings that failed for it
};
std::vector<Shared> g_shared;

bool g_enabled = true;
bool g_coop = false;
bool g_host = false;
uint64_t g_self = 0;
uint32_t g_seq = 0;
bool g_granting = false;  // our own pickup of a drop the host gave us: not a request
bool g_bridge = true;     // the host joins the invaders' channel to ours (install: the sites match)
bool g_making = false;    // the host making a copy with kHostMake: not a drop of ours
uintptr_t g_made_obj = 0; // what that making made
void (*g_out_drop)(const Drop&) = nullptr;
void (*g_out_claim)(uint64_t, uint32_t) = nullptr;
void (*g_out_taken)(uint64_t, uint32_t, uint64_t) = nullptr;

using CreateFn = uintptr_t (*)(uintptr_t man, void* entry);
using PickupFn = void (*)(uintptr_t man, uint32_t handle);
using TellRemoveFn = void (*)(uintptr_t man, uint32_t handle);
CreateFn g_net_create_orig = nullptr;
PickupFn g_pickup_orig = nullptr;
int g_lines = 0;

double now() { return GetTickCount64() / 1000.0; }

uintptr_t manager() {
    uintptr_t m = 0;
    return read_ptr(va(kItemManVar), &m) ? m : 0;
}

using FindFn = uintptr_t (*)(uintptr_t man, uint32_t handle);

uintptr_t find_object(uintptr_t man, uint32_t handle) {
    __try {
        return reinterpret_cast<FindFn>(va(kFind))(man, handle);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// PTDE's part of the entry (the 0x90 bytes the games exchange).
bool read_entry(uintptr_t obj, uint8_t* out) { return read(obj + kObjEntry, out, kEntryBytes); }

uintptr_t create(uint8_t* entry, uintptr_t man) {
    __try {
        return reinterpret_cast<CreateFn>(va(kCreate))(man, entry);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

void remove_object(uintptr_t man, uint32_t handle) {
    __try {
        reinterpret_cast<void (*)(uintptr_t, uint32_t, uint8_t)>(va(kRemove))(man, handle, 1);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// The host's removal that tells the clients (the invaders' games) too.
void tell_remove(uintptr_t man, uint32_t handle) {
    __try {
        reinterpret_cast<TellRemoveFn>(va(kTellRemove))(man, handle);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// The host's making that sends the item to the clients when the entry has 0x80. The object, 0 if not made.
uintptr_t host_make(uint8_t* entry, uintptr_t man) {
    g_making = true;
    g_made_obj = 0;
    __try {
        reinterpret_cast<void (*)(uintptr_t, void*)>(va(kHostMake))(man, entry);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    g_making = false;
    return g_made_obj;
}

uint32_t entry_u32(const uint8_t* e, int at) {
    uint32_t v = 0;
    std::memcpy(&v, e + at, 4);
    return v;
}

float entry_f(const uint8_t* e, int at) {
    float v = 0;
    std::memcpy(&v, e + at, 4);
    return v;
}

// Remastered's last 12 entry bytes for our copy of a drop, which came without them (PTDE's 0x90 bytes): what the
// game's own player drop (0x3FB6D0) puts there, from our game, as vagrants.cpp fills a vagrant's sender word. +0x90:
// that drop leaves it unwritten; -1 is what the pickup's record takes for a player's drop. The record then counts the
// pickup as our own drop (+0x94 is our word), not another player's: the dropper's word never reaches us (D38; see the
// report).
void fill_extra(uint8_t* e) {
    const uint32_t source = 0xFFFFFFFFu;
    uint32_t word = 0, pgd_word = 0;
    uintptr_t holder = 0;
    if (read_ptr(va(kWordVar), &holder) && holder) read32(holder + kWord, &word);
    const uintptr_t pgd = game::player_game_data();
    if (pgd) read32(pgd + kPgdWord, &pgd_word);
    std::memcpy(e + 0x90, &source, 4);
    std::memcpy(e + 0x94, &word, 4);
    std::memcpy(e + 0x98, &pgd_word, 4);
}

// A floor item of ours that a drop's entry names: the same handle, kind, items and place.
bool is_copy(uintptr_t obj, uint32_t handle, const uint8_t* e) {
    uint8_t now_e[kEntryBytes];
    if (!read_entry(obj, now_e)) return false;
    if (entry_u32(now_e, 0) != handle || (handle & 0xF) != kPlayerDrop) return false;
    const uint32_t n = entry_u32(e, 0x2C);
    if (entry_u32(now_e, 0x2C) != n || n < 1 || n > kMaxItems) return false;
    for (uint32_t i = 0; i < n; ++i) {
        if (entry_u32(now_e, 0x30 + i * 16) != entry_u32(e, 0x30 + i * 16) ||
            entry_u32(now_e, 0x38 + i * 16) != entry_u32(e, 0x38 + i * 16)) {
            return false;
        }
    }
    for (int i = 0; i < 3; ++i) {
        if (std::fabs(entry_f(now_e, 0x10 + i * 4) - entry_f(e, 0x10 + i * 4)) > 0.05f) return false;
    }
    return true;
}

// Our copy of a drop, if it is still on our floor.
bool copy_here(Shared& s, uintptr_t man) {
    if (!s.handle) return false;
    const uintptr_t obj = find_object(man, s.handle);
    if (obj && is_copy(obj, s.handle, s.d.entry)) return true;
    s.handle = 0;
    return false;
}

Shared* find(uint64_t origin, uint32_t seq) {
    for (Shared& s : g_shared) {
        if (s.d.origin == origin && s.d.seq == seq) return &s;
    }
    return nullptr;
}

Shared* by_handle(uintptr_t man, uint32_t handle) {
    for (Shared& s : g_shared) {
        if (s.handle == handle && copy_here(s, man)) return &s;
    }
    return nullptr;
}

Shared& add(const Drop& d) {
    if (g_shared.size() >= kMaxDrops) {
        // The oldest taken one goes first, else the oldest.
        auto it = std::find_if(g_shared.begin(), g_shared.end(), [](const Shared& s) { return s.taken && !s.granted; });
        g_shared.erase(it != g_shared.end() ? it : g_shared.begin());
    }
    Shared s;
    s.d = d;
    g_shared.push_back(s);
    return g_shared.back();
}

// What a drop holds, for the log: "id x count" for each item.
std::string items_text(const uint8_t* e) {
    std::string t;
    const uint32_t n = std::min<uint32_t>(entry_u32(e, 0x2C), kMaxItems);
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t id = entry_u32(e, 0x30 + i * 16);
        char b[48];
        std::snprintf(b, sizeof(b), "%s%u:%u x%u", t.empty() ? "" : ", ", id >> 28, id & 0x0FFFFFFF,
                      entry_u32(e, 0x38 + i * 16));
        t += b;
    }
    return t;
}

const char* who(uint64_t id) { return id == g_self ? "us" : "another player"; }

// A drop from another game's entry, checked before our item manager makes it.
bool sane(const uint8_t* e) {
    const uint32_t n = entry_u32(e, 0x2C);
    if ((entry_u32(e, 0) & 0xF) != kPlayerDrop || n < 1 || n > kMaxItems) return false;
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t cat = entry_u32(e, 0x30 + i * 16) >> 28;
        if (cat != 0 && cat != 1 && cat != 2 && cat != 4) return false;
    }
    for (int i = 0; i < 4; ++i) {
        const float v = entry_f(e, 0x10 + i * 4);
        if (!std::isfinite(v) || std::fabs(v) > 100000.0f) return false;
    }
    return true;
}

// ---------------------------------------------------------------- our drops
// (The part of a pickup that did not fit is dropped this way too, at our feet: shared as a drop of ours.) True when it
// is shared: the caller takes the game's own bit off.
bool note_created(uintptr_t obj) {
    if (!g_enabled || !g_coop) return false;
    uint8_t e[kEntryBytes];
    if (!read_entry(obj, e)) return false;
    const uint32_t handle = entry_u32(e, 0), flags = entry_u32(e, 0x28);
    if ((handle & 0xF) != kPlayerDrop || !(flags & kShared) || !(flags & kCanPickUp)) return false;
    // Our player's own drop: one at our feet. A host's game also makes the drops its clients ask for (kind 3): an
    // invader's (a co-op guest's game makes its own), shared with the co-op players as well.
    game::Vec3 me{};
    if (!game::position(&me, nullptr)) return false;
    const float dx = entry_f(e, 0x10) - me.x, dz = entry_f(e, 0x18) - me.z;
    const bool ours = std::sqrt(dx * dx + dz * dz) <= kAtOurFeet;
    if ((!ours && !(g_host && g_bridge)) || !sane(e)) return false;
    // A count of our own, from the time we started: a game started again does not repeat a drop the others still know.
    if (!g_seq) g_seq = static_cast<uint32_t>(std::time(nullptr)) << 4;
    Drop d;
    d.origin = g_self;
    d.seq = ++g_seq;
    d.map = game::map_id();
    std::memcpy(d.entry, e, sizeof(d.entry));
    d.entry[0] = static_cast<uint8_t>(kPlayerDrop);  // no handle: each game's manager gives its own
    d.entry[1] = d.entry[2] = d.entry[3] = 0;
    const uint32_t own_flags = flags & ~kShared;
    std::memcpy(d.entry + 0x28, &own_flags, 4);
    Shared& s = add(d);
    s.handle = handle;
    s.made = true;
    if (++g_lines <= 200) {
        LOG_INFO("[coop] %s drop (%s) lies on the other co-op players' floors too (map %08X)",
                 ours ? "Our" : "An invader's", items_text(e).c_str(), d.map);
    }
    if (g_out_drop) g_out_drop(d);
    return true;
}

uintptr_t hk_net_create(uintptr_t man, void* entry) {
    const uintptr_t obj = g_net_create_orig(man, entry);
    if (g_making) {
        g_made_obj = obj;  // the host's copy of another's drop (host_make)
        return obj;
    }
    if (obj && note_created(obj) && !(g_host && g_bridge)) {
        // A guest's drop: the game's own channel stays out of it (the host's keeps 0x80 for the invaders).
        uint32_t flags = 0;
        if (read32(obj + kObjFlags, &flags)) *ptr<uint32_t>(obj + kObjFlags) = flags & ~kShared;
    }
    return obj;
}

// Room for one more kind-1 item without the cap taking the oldest off a floor.
bool room(uintptr_t man) {
    uint32_t n = 0;
    return read32(man + kDropCount, &n) && n < kDropCap;
}

// Our copy of a drop, made by our item manager as one of its own (a handle of its own). A guest's has no 0x80; the
// host's has it and is sent to the clients, so the invaders see it too. The handle, 0 if not.
uint32_t make_copy(Shared& s, uintptr_t man) {
    uint8_t e[kGameEntryBytes] = {};
    std::memcpy(e, s.d.entry, kEntryBytes);
    fill_extra(e);
    e[0] = static_cast<uint8_t>(kPlayerDrop);
    e[1] = e[2] = e[3] = 0;
    const bool bridge = g_host && g_bridge;
    const uint32_t flags = bridge ? (entry_u32(e, 0x28) | kCanPickUp | kShared) : (entry_u32(e, 0x28) | kCanPickUp) & ~kShared;
    std::memcpy(e + 0x28, &flags, 4);
    const uintptr_t obj = bridge ? host_make(e, man) : create(e, man);
    uint32_t handle = 0;
    if (!obj || !read32(obj + kObjEntry, &handle)) return 0;
    s.handle = handle;
    s.loaded_since = false;
    return handle;
}

// ---------------------------------------------------------------- pickups
void take_ours(Shared& s, uintptr_t man) {
    s.taken = true;
    s.taker = g_self;
    const uint32_t handle = s.handle;
    s.handle = 0;
    g_granting = true;
    g_pickup_orig(man, handle);
    g_granting = false;
}

void hk_pickup(uintptr_t man, uint32_t handle) {
    if (g_granting || !g_enabled || !g_coop) {
        g_pickup_orig(man, handle);
        return;
    }
    Shared* s = by_handle(man, handle);
    if (!s) {
        g_pickup_orig(man, handle);
        return;
    }
    if (g_host) {
        // The host decides: the first to ask has it.
        if (++g_lines <= 200) LOG_INFO("[coop] Picked up a shared drop (%s)", items_text(s->d.entry).c_str());
        const uint64_t origin = s->d.origin;
        const uint32_t seq = s->d.seq;
        take_ours(*s, man);
        if (g_out_taken) g_out_taken(origin, seq, g_self);
        return;
    }
    // A guest asks the host and picks it up once the host says it is ours (remote_taken).
    if (now() - s->claimed_at >= kClaimWait) {
        s->claimed_at = now();
        if (++g_lines <= 200) {
            LOG_INFO("[coop] Asked the host for a shared drop (%s, dropped by %s)", items_text(s->d.entry).c_str(),
                     who(s->d.origin));
        }
        if (g_out_claim) g_out_claim(s->d.origin, s->d.seq);
    }
}

// Our copy of a drop someone else took: off our floor.
void drop_copy(Shared& s) {
    const uintptr_t man = manager();
    if (man && !game::loading() && copy_here(s, man)) {
        // The host's copies carry 0x80: the invaders' games have them too and are told.
        const uintptr_t obj = find_object(man, s.handle);
        uint32_t flags = 0;
        if (g_host && obj && read32(obj + kObjFlags, &flags) && (flags & kShared)) {
            tell_remove(man, s.handle);
        } else {
            remove_object(man, s.handle);
        }
    }
    s.handle = 0;
}

// An invader's game asked the host to pick up an item (kind 5): the host's answer removes it with 0x3FDAB0 (rcx =
// manager, edx = the handle) and gives it to them. One of the shared drops: taken, and the co-op players are told.
void note_client_pickup(uintptr_t man, uint32_t handle) {
    if (!g_coop || !g_host || !g_enabled) return;
    Shared* s = by_handle(man, handle);
    if (!s || s->taken) return;
    s->taken = true;
    s->taker = kInvaderTaker;
    s->handle = 0;
    if (++g_lines <= 200) LOG_INFO("[coop] An invader picked up a shared drop (%s)", items_text(s->d.entry).c_str());
    if (g_out_taken) g_out_taken(s->d.origin, s->d.seq, kInvaderTaker);
}

// The redirected call: seen, then the removal it was (PTDE's naked hook kept every register for 0xDC78A0's eax).
void hk_client_pickup(uintptr_t man, uint32_t handle) {
    note_client_pickup(man, handle);
    reinterpret_cast<TellRemoveFn>(va(kTellRemove))(man, handle);
}

}  // namespace

bool install() {
    // push rbp ; sub rsp,60h ; mov rax,[rip+...] (the stack cookie) ; xor rax,rsp
    // (PTDE: push ebp ; mov ebp,esp ; and esp,-16)
    static const uint8_t kNetCreateCode[16] = {0x40, 0x55, 0x48, 0x83, 0xEC, 0x60, 0x48, 0x8B,
                                               0x05, 0xB3, 0xD8, 0x6A, 0x01, 0x48, 0x33, 0xC4};
    // push rbp ; push rsi ; push rdi ; push r14 ; push r15 ; sub rsp,30h (PTDE kCreate: push esi ; mov esi,[ecx] ; and esi,0Fh)
    static const uint8_t kCreateCode[12] = {0x40, 0x55, 0x56, 0x57, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x30};
    // mov r8d,edx ; mov r9,rcx ; and r8d,0Fh (PTDE: push esi ; mov esi,[esp+8])
    static const uint8_t kFindCode[10] = {0x44, 0x8B, 0xC2, 0x4C, 0x8B, 0xC9, 0x41, 0x83, 0xE0, 0x0F};
    // mov [rsp+8],rbx ; mov [rsp+18h],rsi (PTDE: mov eax,[esp+8] ; mov ecx,[esp+4])
    static const uint8_t kRemoveCode[10] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x18};
    // call 0x3F8600 ; mov rdx,rax ; test rax,rax: the pickup's body finds the item first (PTDE sub esp,6Ch ; push ebx
    // ; mov ebx,[esp+74h], its entry)
    static const uint8_t kPickupBodyCode[11] = {0xE8, 0xB7, 0xD4, 0xFF, 0xFF, 0x48, 0x8B, 0xD0, 0x48, 0x85, 0xC0};
    // 0x3FDB30 is detoured by rules_part2.cpp (per-player treasure, hk_item_remove) before we get here: its own bytes
    // or that jump (SafetyHook's jmp rel32, or its 14-byte jmp [rip]). Until this was seen (PTDE) the check refused, and
    // no drop was ever shared (2026-11-01 test).
    uint8_t first = 0;
    const bool remove_ok = bytes_match(kRemove, kRemoveCode, sizeof(kRemoveCode)) ||
                           (read8(va(kRemove), &first) && (first == 0xE9 || first == 0xFF));
    if (!bytes_match(kCreate, kCreateCode, sizeof(kCreateCode)) || !bytes_match(kFind, kFindCode, sizeof(kFindCode)) ||
        !remove_ok) {
        LOG_ERROR("[coop] Shared drops: the item manager does not match this build; drops stay with their player");
        return false;
    }
    g_net_create_orig = reinterpret_cast<CreateFn>(detour(kNetCreate, kNetCreateCode, sizeof(kNetCreateCode),
                                                         reinterpret_cast<void*>(&hk_net_create)));
    if (!g_net_create_orig) {
        LOG_ERROR("[coop] Shared drops: the shared item maker does not match this build; drops stay with their player");
        return false;
    }
    g_pickup_orig = reinterpret_cast<PickupFn>(va(kPickup));
    bool pickup_ok = bytes_match(kPickupBody, kPickupBodyCode, sizeof(kPickupBodyCode));
    for (uintptr_t site : kPickupSites) {
        pickup_ok = pickup_ok && redirect_call(site, kPickup, reinterpret_cast<const void*>(&hk_pickup));
    }
    if (!pickup_ok) {
        LOG_ERROR("[coop] Shared drops: the pickup does not match this build; drops stay with their player");
        g_enabled = false;  // the maker is hooked but does nothing then (and a redirected pickup passes everything on)
        return false;
    }
    // mov [rsp+18h],rbx ; push rdi ; sub rsp,0D0h (PTDE: mov eax,[0x137D82C], SessMan)
    static const uint8_t kHostMakeCode[13] = {0x48, 0x89, 0x5C, 0x24, 0x18, 0x57, 0x48, 0x81, 0xEC, 0xD0, 0x00, 0x00, 0x00};
    // mov [rsp+10h],edx ; push rbx ; sub rsp,20h ; mov rbx,rcx (PTDE: mov ecx,[0x137D82C])
    static const uint8_t kTellRemoveCode[12] = {0x89, 0x54, 0x24, 0x10, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9};
    bool bridge_ok = bytes_match(kHostMake, kHostMakeCode, sizeof(kHostMakeCode)) &&
                     bytes_match(kTellRemove, kTellRemoveCode, sizeof(kTellRemoveCode));
    for (uintptr_t site : kClientPickupCalls) {
        bridge_ok = bridge_ok && redirect_call(site, kTellRemove, reinterpret_cast<const void*>(&hk_client_pickup));
    }
    if (!bridge_ok) {
        LOG_ERROR("[coop] Shared drops: the host's item maker or the invaders' pickups do not match this build; "
                  "invaders' and co-op players' drops stay apart");
        g_bridge = false;
    }
    return true;
}

void set_enabled(bool on) { g_enabled = on && g_pickup_orig; }

void set_session(bool coop, bool host, uint64_t self) {
    const bool on = coop && g_enabled;
    if (!on && g_coop && !g_shared.empty()) {
        // The session is over: what still lies on our floor stays as any item does; nobody else has it now.
        if (++g_lines <= 200) LOG_INFO("[coop] Shared drops: %zu forgotten (the session is over)", g_shared.size());
        for (const Shared& s : g_shared) {
            if (s.granted && ++g_lines <= 200) {
                LOG_INFO("[coop] A shared drop the host gave us (%s) never found room on our floor: lost with the "
                         "session", items_text(s.d.entry).c_str());
            }
        }
        g_shared.clear();
    }
    g_coop = on;
    g_host = host;
    g_self = self;
}

void set_out(void (*drop)(const Drop&), void (*claim)(uint64_t, uint32_t), void (*taken)(uint64_t, uint32_t, uint64_t)) {
    g_out_drop = drop;
    g_out_claim = claim;
    g_out_taken = taken;
}

void remote_drop(const Drop& d) {
    // (One of ours comes back only in the host's list for a newcomer: ours from before we left, if it still lies there.)
    if (!g_coop || !sane(d.entry)) return;
    if (find(d.origin, d.seq)) return;  // heard already
    add(d);
    if (++g_lines <= 200) {
        LOG_INFO("[coop] A drop of another player's (%s, map %08X) is shared with us", items_text(d.entry).c_str(), d.map);
    }
    tick();  // on our floor at once if we are there
}

void remote_claim(uint64_t from, uint64_t origin, uint32_t seq) {
    if (!g_coop || !g_host) return;
    Shared* s = find(origin, seq);
    if (!s) {
        // Not in our list (it should be: every drop comes through us): theirs, then, and nobody else's from now on.
        Drop d;
        d.origin = origin;
        d.seq = seq;
        s = &add(d);
        s->made = true;
    }
    if (!s->taken) {
        s->taken = true;
        s->taker = from;
        drop_copy(*s);
        if (++g_lines <= 200) LOG_INFO("[coop] A guest picked up a shared drop (%s)", items_text(s->d.entry).c_str());
    }
    // Who has it, to everyone (again, if a second request came: that guest's copy goes).
    if (g_out_taken) g_out_taken(origin, seq, s->taker);
}

void remote_taken(uint64_t origin, uint32_t seq, uint64_t taker) {
    if (!g_coop) return;
    Shared* s = find(origin, seq);
    if (!s) {
        Drop d;
        d.origin = origin;
        d.seq = seq;
        s = &add(d);
        s->made = true;  // it never lies here now
    }
    const uintptr_t man = manager();
    if (taker == g_self && !s->taken && s->claimed_at > 0) {
        // Ours: picked up now, as the game would have when we asked.
        if (man && !game::loading() && copy_here(*s, man)) {
            if (++g_lines <= 200) LOG_INFO("[coop] The host gave us the shared drop (%s)", items_text(s->d.entry).c_str());
            take_ours(*s, man);
            return;
        }
        // Gone from our floor since we asked (not by a load): made again and taken, so the grant is not lost.
        if (man && !game::loading() && !s->loaded_since && room(man) && make_copy(*s, man)) {
            if (++g_lines <= 200) {
                LOG_INFO("[coop] The host gave us the shared drop (%s), gone from our floor meanwhile: made again and "
                         "taken", items_text(s->d.entry).c_str());
            }
            take_ours(*s, man);
            return;
        }
        // Not now: most likely the cap itself took our copy (0x3F9050 takes the oldest at 30 and counts the new one,
        // so the count stays at 30 and there is no room). Ours all the same: tick makes and takes it once there is.
        if (!s->loaded_since) {
            s->taken = true;
            s->taker = g_self;
            s->granted = true;
            s->handle = 0;
            if (++g_lines <= 200) {
                LOG_INFO("[coop] The host gave us the shared drop (%s), gone from our floor meanwhile and no room to "
                         "make it again now: it comes once there is", items_text(s->d.entry).c_str());
            }
            return;
        }
        // Gone from our floor meanwhile (a load): nobody has it, and nobody else will.
        if (++g_lines <= 200) LOG_INFO("[coop] The host gave us a shared drop that is no longer on our floor");
    }
    if (!s->taken && ++g_lines <= 200 && s->handle) {
        LOG_INFO("[coop] A shared drop (%s) was picked up by another player: off our floor", items_text(s->d.entry).c_str());
    }
    s->taken = true;
    s->taker = taker;
    drop_copy(*s);
}

std::vector<Drop> live() {
    std::vector<Drop> out;
    for (const Shared& s : g_shared) {
        if (!s.taken && sane(s.d.entry)) out.push_back(s.d);
    }
    return out;
}

void tick() {
    // Two seconds after a load (or the session's start) before anything is made: the map's floor is in by then.
    static double settled_at = 0;
    static double last_call = 0;
    static double checked_at = 0;
    if (g_coop && game::loading()) {
        // A copy missing after this load went with it (as a load takes the dropper's own): not made again.
        for (Shared& s : g_shared) s.loaded_since = true;
    }
    if (!g_coop || !game::in_game() || game::loading()) return;
    if (now() - last_call > 0.5) settled_at = now();
    last_call = now();
    if (g_shared.empty() || now() - settled_at < 2.0) return;
    const uintptr_t man = manager();
    if (!man) return;
    // Our copies, once a second: one gone without a load (the kind-1 cap took it, or its block went away) is made again
    // once we are in its map and there is room; one a load took stays gone.
    if (now() - checked_at >= 1.0) {
        checked_at = now();
        for (Shared& s : g_shared) {
            if (!s.handle || s.taken) continue;
            const uintptr_t obj = find_object(man, s.handle);
            if (obj && is_copy(obj, s.handle, s.d.entry)) {
                s.loaded_since = false;  // still here after the load
                continue;
            }
            const bool by_load = s.loaded_since;
            s.handle = 0;
            // (An object of another kind of ours under that handle: not ours any more, and not made again either.)
            if (!obj && !by_load && s.remade < kMaxRemade) {
                s.made = false;
                ++s.remade;
            }
            if (++g_lines <= 200) {
                LOG_INFO("[coop] A shared drop (%s) is gone from our floor (%s)", items_text(s.d.entry).c_str(),
                         by_load ? "a load" : obj ? "its handle is another item's" : "not picked up: made again later");
            }
        }
        // The host gave us these while our copy was gone and the floor full (remote_taken): made in its map, where the
        // ones we have not picked up are made, and picked up at once.
        for (Shared& s : g_shared) {
            if (!s.granted || s.d.map != game::map_id() || !room(man)) continue;
            if (!make_copy(s, man)) {
                if (++s.grant_tries >= 5) {
                    s.granted = false;
                    if (++g_lines <= 200) {
                        LOG_ERROR("[coop] A shared drop the host gave us (%s) could not be put on our floor: lost",
                                  items_text(s.d.entry).c_str());
                    }
                }
                continue;
            }
            s.granted = false;
            if (++g_lines <= 200) {
                LOG_INFO("[coop] The shared drop the host gave us (%s) is ours now: made and taken",
                         items_text(s.d.entry).c_str());
            }
            take_ours(s, man);
        }
    }
    const int map = game::map_id();
    game::Vec3 me{};
    if (!game::position(&me, nullptr)) return;
    int made = 0;
    for (Shared& s : g_shared) {
        if (s.made || s.taken || s.d.map != map || made >= 4) continue;
        // Near our player: a block far off may not keep it.
        const float dx = entry_f(s.d.entry, 0x10) - me.x, dz = entry_f(s.d.entry, 0x18) - me.z;
        if (std::sqrt(dx * dx + dz * dz) > kMakeNear) continue;
        // Only while the cap leaves room: making it would take the oldest drop off our floor.
        if (!room(man)) break;
        s.made = true;
        ++made;
        if (!make_copy(s, man)) {
            if (++g_lines <= 200) LOG_ERROR("[coop] A shared drop could not be put on our floor");
            continue;
        }
        if (++g_lines <= 200) {
            LOG_INFO("[coop] A shared drop (%s, dropped by %s) lies on our floor at (%.1f, %.1f, %.1f)",
                     items_text(s.d.entry).c_str(), who(s.d.origin), entry_f(s.d.entry, 0x10),
                     entry_f(s.d.entry, 0x14), entry_f(s.d.entry, 0x18));
        }
    }
}

}  // namespace coop::itemshare
