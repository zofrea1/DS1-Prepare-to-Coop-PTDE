// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#include "players.h"

#include "game.h"
#include "hook.h"
#include "partylist.h"
#include "log.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <cstdint>
#include <cstring>

// More players in a session than the game holds (MaxPlayers up to kWideMax here). PTDE's game holds four: itself and
// three others. Remastered's holds six: itself and five others (D35: the same design as PTDE's, starting from six).
//  * The game session's member limit, SessMan+0xF4 (PTDE +0x8C), is set to 6 when the session manager starts
//    (0x509528, PTDE 0xD2CB1B) and is what the session's room is made with (0x50A740 -> attribute 0x80000001). Unlike
//    PTDE, Remastered also holds it at 6: its setter takes 6 alone (0x510250: `lea eax,[rdx-6]`), and the raise and
//    lower by a member's flags (0x511477, PTDE 0xD291C6) clamp it to 6 both ways. That function is Arxan's to decrypt
//    at start-up (the file holds other bytes): it is patched once its bytes are there (runtime check, from tick()).
//  * The network library (DLNRD) makes each session object with a pool of member objects, made up front for a number
//    of people: SteamMatchingSystem's slot 9 (vtable 0x15D7A60, 0x10B3E70: rcx self, rdx out, r8d people; it makes a
//    0x510-byte session through 0x10B5F80(..., people - 1, people, 1)), as PTDE's 0x722940. A member the pool has no
//    object for is not added and its join falls through: the people asked for are raised to MaxPlayers + 1.
//  * The network library allocates from the game's network heap (a singleton made by 0x1698A0 on 8 MB, PTDE 4 MB;
//    its allocator [0x1B68F70], PTDE [0x13787F8]); every frame of a session the game asks it for its free space
//    (vt+0x30) and leaves the session when under 64 KB (0x50BC93, PTDE 0xD2EF0C). The heap is made by a static
//    initializer, after this file's patches: 16 MB for eight players, 2 MB more for each one past eight.
//  * GameDataMan ([0x1C8A530]) keeps the other players' PlayerGameData in one block (+0x18: five records of 0x660
//    after a 0x10-byte head, the count at block-8; PTDE +0xC, three of 0x4C0), made by its constructor 0x754B10 as
//    0x1FF0 bytes, with r14 = 5 as the count, the size of the state bytes and the records' init loop. Each record has
//    a state byte in a heap array ([GameDataMan+0x28] + slot; PTDE inline at +0x10) and another inline one at
//    GameDataMan+0xC8 + slot (PTDE +0x84; five bytes, the qword at +0xD0 next: three bytes of padding, room for up to
//    eight others). Remastered's users go through GameDataMan's own getters (0x7555D0.. 0x758F80), each checking the
//    slot against 4 or walking it to 5 (PTDE: 16 + 3 bounds, 9 block ends and 6 inline bytes spread over the game);
//    outside them, two loops over the slots in the session manager (0x50BEEE, 0x50C0DE). Left at five: the walk
//    0x517F60 (loop end 0x517FA5), which pairs slot n with dword n of a five-entry array in the session manager's
//    object at +0x318 (0xC8 bytes, from 0x509AA0: five dwords, +0x14 an amount, +0x18 a count, five names of 0x22
//    from +0x1C; its caller 0x4C8342 waits until every other non-invader's dword is set, then gives our character
//    vt+0x3E8 the amount). Walked to seven it would read the amount and the count as the flags of slots 5 and 6, and
//    the wait could hold for good; at five, slots 5 and 6 are not waited for (as its five names keep five). The
//    array's writer is not in the dumped image's clear code (a call-time decrypted function, it seems).
//  * WorldChrMan's player characters live in a set (+0x38 its count, +0x40 entries of 0x38; PTDE +0x24, four of 0x20),
//    made by 0x33EE60 (from 0x36E1C6) as 6 x 0x38.
// All of it is widened here before the game makes these objects (coop_install_early, from dearxan's callback), each
// patch checked against the bytes it replaces; nothing changes at six. The inline bytes cap this build at kWideMax.
// The floating health bars are fed from every other player first (below), seven of them: eight players at most here.
// Left alone: the bound `cmp ecx,6` at 0x120A44 (and 0x1209CB) belongs to the Battle of Stoicism arena's scoring
// (no PTDE twin): 0x120980 checks a score packet (type 64, two bytes: the scorer's and the victim's member numbers)
// against the arena's own slots, a vector at +0x70 mapping a member to one of the arena's six; the object (0x150
// bytes, 0x11F640, "SCORING" / "--- Score ---" / "---- MVP ----") is made by the arena's match manager (0x11B990,
// beside its Host/ClientController) and read from 0x12076F only. A packet outside the six is skipped (al = 0, the
// loop's next record). Co-op sessions never run it: the arena's matchmaking is the FromSoftware server's (Asterids).

namespace coop::players {

namespace {

constexpr int kGameMax = 6;     // Remastered's own (PTDE 4): itself and five others
constexpr int kGameRemote = kGameMax - 1;
constexpr int kWideMax = 8;     // the inline bytes at GameDataMan+0xC8 hold eight others; D5 asks for eight
constexpr uint32_t kPgdSize = 0x660;    // PTDE 0x4C0
constexpr uint32_t kSetEntry = 0x38;    // PTDE 0x20

int g_max = kGameMax;           // players in a session
int g_remote = kGameMax - 1;    // the others (g_max - 1)
int g_asked = kGameMax;         // MaxPlayers as the INI asked
bool g_ok = false;              // every patch in place (the member limit last)

// ---------------------------------------------------------------- the sites
// An immediate (or a displacement) at `off` of the instruction(s) `code` at `at`, `size` bytes wide.
struct Imm {
    uintptr_t at;
    uint8_t code[10];
    int len;
    int off;
    int size;
};

// `cmp reg, 4` before `ja`: the slot is past the last (GameDataMan's getters).
const Imm kLastSlot[] = {
    {0x7555D0, {0x83, 0xF9, 0x04}, 3, 2, 1}, {0x755620, {0x83, 0xF9, 0x04}, 3, 2, 1},
    {0x7556A1, {0x83, 0xF9, 0x04}, 3, 2, 1}, {0x75574F, {0x83, 0xF8, 0x04}, 3, 2, 1},
    {0x7557F0, {0x83, 0xF9, 0x04}, 3, 2, 1}, {0x755820, {0x83, 0xF9, 0x04}, 3, 2, 1},
    {0x758EA0, {0x83, 0xF8, 0x04}, 3, 2, 1}, {0x758EF0, {0x83, 0xF8, 0x04}, 3, 2, 1},
    {0x758F40, {0x83, 0xF8, 0x04}, 3, 2, 1}, {0x758F90, {0x83, 0xF8, 0x04}, 3, 2, 1},
};
// `cmp reg, 5` before `jl`/`jb`: the slot count (the getters' searches, the free-slot search 0x7557C0, the session
// manager's resets of every slot 0x50BEEE / 0x50C0DE; not 0x517FA5, above).
const Imm kSlotCount[] = {
    {0x75563D, {0x83, 0xF9, 0x05}, 3, 2, 1},       {0x7556BE, {0x83, 0xF9, 0x05}, 3, 2, 1},
    {0x7557DB, {0x48, 0x83, 0xF8, 0x05}, 4, 3, 1}, {0x758EBD, {0x83, 0xF8, 0x05}, 3, 2, 1},
    {0x758F0D, {0x83, 0xF8, 0x05}, 3, 2, 1},       {0x758F5D, {0x83, 0xF8, 0x05}, 3, 2, 1},
    {0x758FAD, {0x83, 0xF8, 0x05}, 3, 2, 1},       {0x50BEEE, {0x83, 0xFB, 0x05}, 3, 2, 1},
    {0x50C0DE, {0x83, 0xFB, 0x05}, 3, 2, 1},
    {0x755262, {0xBD, 0x05, 0x00, 0x00, 0x00}, 5, 1, 4},  // mov ebp,5: a walk of the records (0x754FF0)
};
// GameDataMan's constructor 0x754B10.
const Imm kBlockAlloc = {0x754C72, {0xBA, 0xF0, 0x1F, 0x00, 0x00}, 5, 1, 4};        // mov edx,1FF0h
const Imm kBlockCount = {0x754C83, {0x41, 0xBE, 0x05, 0x00, 0x00, 0x00}, 6, 2, 4};  // mov r14d,5
const Imm kBlockLoop = {0x754CD3, {0x48, 0x83, 0xFE, 0x05}, 4, 3, 1};               // cmp rsi,5
// mov [rbx+0C8h],edi ; mov [rbx+0CCh],dil: the inline bytes cleared (the records' state bytes were cleared above).
constexpr uintptr_t kGdmMade = 0x754F44;
static const uint8_t kGdmMadeBytes[13] = {0x89, 0xBB, 0xC8, 0x00, 0x00, 0x00, 0x40,
                                          0x88, 0xBB, 0xCC, 0x00, 0x00, 0x00};
// WorldChrMan's player set, 0x33EE60.
const Imm kSetAlloc = {0x33EE8B, {0xBA, 0x50, 0x01, 0x00, 0x00}, 5, 1, 4};         // mov edx,150h
const Imm kSetCount = {0x33EEA2, {0xBF, 0x06, 0x00, 0x00, 0x00}, 5, 1, 4};         // mov edi,6
const Imm kSetClear = {0x33EEAB, {0x41, 0xB8, 0x50, 0x01, 0x00, 0x00}, 6, 2, 4};   // mov r8d,150h
// The network heap, 0x1698A0: its block and the heap made on it.
const Imm kNetHeap[3] = {
    {0x169951, {0xB9, 0x00, 0x00, 0x80, 0x00}, 5, 1, 4},        // mov ecx,800000h
    {0x169977, {0x41, 0xB8, 0x00, 0x00, 0x80, 0x00}, 6, 2, 4},  // mov r8d,800000h
    {0x1699B9, {0x41, 0xB8, 0x00, 0x00, 0x80, 0x00}, 6, 2, 4},  // mov r8d,800000h
};
constexpr uintptr_t kNetHeapObj = 0x1C69A00;  // the heap's singleton, 0 until made (0x177BA0)
constexpr uintptr_t kNetHeapVar = 0x1B68F70;  // its allocator (PTDE 0x13787F8)
// The member limit: the session manager's start, its setter, and (Arxan's, runtime check) the raise and lower.
const Imm kMemberLimit = {0x509528, {0xC7, 0x83, 0xF4, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00}, 10, 6, 4};
const Imm kLimitSetter = {0x510267, {0x8D, 0x42, 0xFA}, 3, 2, 1};  // lea eax,[rdx-6]: the displacement -max
const Imm kLimitClamps[3] = {
    {0x5114A0, {0x83, 0xB9, 0xF4, 0x00, 0x00, 0x00, 0x06}, 7, 6, 1},  // cmp dword ptr [rcx+0F4h],6
    {0x5114A9, {0xBA, 0x06, 0x00, 0x00, 0x00}, 5, 1, 4},                // mov edx,6 (the raise's ceiling)
    {0x5114C3, {0xBA, 0x06, 0x00, 0x00, 0x00}, 5, 1, 4},                // mov edx,6 (the lower's floor)
};
// The network library's session factory: SteamMatchingSystem's vtable slot 9.
constexpr uintptr_t kFactorySlot = 0x15D7AA8;  // vtable 0x15D7A60, slot 9
constexpr uintptr_t kFactory = 0x10B3E70;

bool imm_match(const Imm& s) { return bytes_match(s.at, s.code, static_cast<size_t>(s.len)); }

bool imm_patch(const Imm& s, int64_t value) {
    uint8_t code[10];
    std::memcpy(code, s.code, sizeof(code));
    std::memcpy(code + s.off, &value, static_cast<size_t>(s.size));  // little-endian: the low bytes
    return patch(s.at, s.code, code, static_cast<size_t>(s.len));
}

// ---------------------------------------------------------------- the records' extra bytes
// The constructor clears the inline bytes and the state bytes of its five; the ones past them are ours to clear.
void hk_gdm_made(Regs& r) {
    const uintptr_t gdm = r.rbx;
    uintptr_t states = 0;
    const bool have_states = read_ptr(gdm + 0x28, &states) && states;
    const uint8_t zero = 0;
    for (int s = kGameRemote; s < g_remote; ++s) {
        write(gdm + 0xC8 + s, &zero, 1);
        if (have_states) write(states + s, &zero, 1);
    }
}

// ---------------------------------------------------------------- the network sessions' size
using FactoryFn = uintptr_t (*)(uintptr_t, uintptr_t, uint32_t, uintptr_t);
uint32_t g_people = kGameMax + 1;
int g_sessions_made = 0;

uintptr_t hk_session_factory(uintptr_t self, uintptr_t out, uint32_t people, uintptr_t r9) {
    if (g_sessions_made++ < 10) {
        LOG_INFO("[coop] The game's network library made a session object for %u people (asked for %u)",
                 people < g_people ? g_people : people, people);
    }
    if (people < g_people) people = g_people;
    return reinterpret_cast<FactoryFn>(va(kFactory))(self, out, people, r9);
}

// ---------------------------------------------------------------- the network library's error lines
// PTDE (1.4.0) logs the network library's error lines (net_error at its wrapper 0x7075F0, level 0x53724E01, which
// hands them to the library's log 0x707470 with no output set in retail). Not on Remastered: the library's log and
// its four wrappers are compiled out of this build (no `mov ecx, 3B9ACA01h` wrapper, none of the formats in the
// image, file or dump; map-sess.md, the 0x707470 row), so there is nothing to hook.

// ---------------------------------------------------------------- the network heap
constexpr uint32_t kNetHeapBase = 0x01000000;  // 16 MB: eight players
constexpr uint32_t kNetHeapPerPlayer = 0x00200000;
uint32_t net_heap_size(int max_players) {
    return kNetHeapBase + static_cast<uint32_t>(max_players > 8 ? max_players - 8 : 0) * kNetHeapPerPlayer;
}
uint32_t g_net_heap = 0x00800000;
uint64_t g_net_free_min = ~0ull;
ULONGLONG g_net_free_at = 0;

// The network heap's free space (the game's own test, 0x50BC93), 0 when there is no heap yet.
uint64_t net_heap_free() {
    uintptr_t heap = 0, vt = 0, fn = 0;
    if (!read_ptr(va(kNetHeapVar), &heap) || !heap || !read_ptr(heap, &vt) || !vt || !read_ptr(vt + 0x30, &fn) || !fn) {
        return 0;
    }
    __try {
        return reinterpret_cast<uint64_t (*)(uintptr_t)>(fn)(heap);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// ---------------------------------------------------------------- the member limit's clamps (runtime check)
bool g_clamps_due = false;
bool g_clamps_done = false;
ULONGLONG g_clamps_since = 0;

void clamps_tick() {
    if (!g_clamps_due || g_clamps_done) return;
    const ULONGLONG t = GetTickCount64();
    if (!g_clamps_since) g_clamps_since = t;
    bool match = true;
    for (const Imm& s : kLimitClamps) match = match && imm_match(s);
    if (match) {
        bool ok = true;
        for (const Imm& s : kLimitClamps) ok = imm_patch(s, g_max) && ok;
        g_clamps_done = true;
        if (ok) {
            LOG_INFO("[coop] More players: the member limit's raise and lower hold %d (decrypted after %llu ms)", g_max,
                     static_cast<unsigned long long>(t - g_clamps_since));
        } else {
            LOG_ERROR("[coop] More players: the member limit's raise and lower could not be changed (%s): a member's "
                      "flags may set the limit back to %d", last_error(), kGameMax);
        }
    } else if (t - g_clamps_since > 120000) {
        g_clamps_done = true;
        LOG_ERROR("[coop] More players: the member limit's raise and lower (0x511477, Arxan's) never showed the "
                  "bytes they should: a member's flags may set the limit back to %d", kGameMax);
    }
}

// ---------------------------------------------------------------- the floating health bars
// The HUD's floating bars over other players (and NPC phantoms) are gauges of class FrpgMenuDlgFloatingPCGauge
// (vtable 0x13C8928), each drawing the record of its slot (property 1004, kept at +0x208): MenuMan ([0x1C88D98]) +
// 0x908 + 0x28 * slot, seven records (the getter 0x71C780: slot <= 6; PTDE MenuMan+0x8F4 + 0x20 * slot), filled every
// frame by 0x670010 (PTDE 0x1012C30) and read by the gauge's update (vt+0x80 -> 0x6F5D80) and placing (0x6F61A0). The
// filler fed record `slot` from party entry `slot` while `slot` < the party's entries in use (+0x14): entry 0, our own
// character, drawing nothing, and an NPC phantom in one of the entries could leave a player without a bar. As PTDE
// (1.4.0 .. 2.6.0, eight players), the filler takes its characters from bar_list instead, at any player count: every
// other player's character first (WorldChrMan's player set), then the party's entries but ours (its NPC phantoms). An
// NPC never keeps a bar from a player; it gets one back as soon as a player leaves. Seven bars hold the seven others of
// eight players, so the records stay the game's own (PTDE moved them and made more gauges in the HUD only past eight,
// 2.7.0). Its line-of-sight test (one bar a frame, [0x1C840E0] going round modulo 7) is kept.
constexpr int kGameBars = 7;
constexpr uintptr_t kMenuManVar = 0x1C88D98;  // PTDE 0x013786D0
constexpr uintptr_t kBarRecords = 0x908;      // PTDE 0x8F4
constexpr uintptr_t kBarRecord = 0x28;        // PTDE 0x20
constexpr uintptr_t kWcmVar = 0x1C77E50;      // WorldChrMan (game.h kWorldChrManVar)
constexpr uintptr_t kChrByHandle = 0x3714B0;  // (rcx WorldChrMan, edx handle) -> character or 0 (PTDE 0xE3E340)
constexpr uintptr_t kPartyGetter = 0x2C9C90;  // PartyMemberInfo ([GameMan+0xCC8])
// 0x6700AA: mov eax, [rax+14h] (rax = the party list: its entries in use, the filler's count) ; movaps [rsp+180h],
// xmm8. 0x670132: call 0x2E9B80 (rcx the list, edx the slot -> the handle of entry `slot`, -1 past the count).
constexpr uintptr_t kBarsCount = 0x6700AA;
static const uint8_t kBarsCountBytes[12] = {0x8B, 0x40, 0x14, 0x44, 0x0F, 0x29, 0x84, 0x24, 0x80, 0x01, 0x00, 0x00};
constexpr uintptr_t kBarsHandleCall = 0x670132;
constexpr uintptr_t kPartyHandle = 0x2E9B80;
bool g_bars = false;
// The filler draws a bar only for a character of the player's kind (vt+0x140: PlayerIns, which human NPCs are too;
// PTDE vt+0x9C at 0x1012D03): 0x67015D `test al, al ; je` after the call. The stress test's stand-ins are enemies
// (stress.cpp), so while it runs (g_all_bars) any character of a bar is taken. Off, the game's own answer.
int32_t g_all_bars = 0;
constexpr uintptr_t kBarKindSite = 0x67015D;  // PTDE 0x1012D03
static const uint8_t kBarKindBytes[8] = {0x84, 0xC0, 0x0F, 0x84, 0x0B, 0x03, 0x00, 0x00};
int g_want_extra = 0;
uint32_t g_bar_handles[kGameBars] = {};
uintptr_t g_bar_chrs[kGameBars] = {};
int g_bar_count = 0;
int32_t g_bar_count_box[6] = {};  // the filler reads its count at [rax+14h]: rax points 0x14 before [5]

uintptr_t chr_of_handle(uintptr_t wcm, uint32_t handle) {
    if (handle == 0xFFFFFFFF) return 0;
    __try {
        return reinterpret_cast<uintptr_t (*)(uintptr_t, uint32_t)>(va(kChrByHandle))(wcm, handle);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

void bar_list() {
    g_bar_count = 0;
    uintptr_t wcm = 0, self = 0, set = 0, party = 0;
    if (!read_ptr(va(kWcmVar), &wcm) || !wcm) return;
    read_ptr(wcm + 0x68, &self);
    auto add = [&](uint32_t handle, uintptr_t chr) {
        if (g_bar_count >= kGameBars || !chr || chr == self) return;
        for (int i = 0; i < g_bar_count; ++i) {
            if (g_bar_chrs[i] == chr) return;
        }
        g_bar_handles[g_bar_count] = handle;
        g_bar_chrs[g_bar_count] = chr;
        ++g_bar_count;
    };
    // The other players first, every one of them (WorldChrMan+0x38 the count, +0x40 entries of 0x38; 0 is ours),
    // under their own handle (ChrIns+8), as the game finds them.
    uint32_t n = 0;
    if (read32(wcm + 0x38, &n) && read_ptr(wcm + 0x40, &set) && set && n <= kMaxPlayers) {
        for (uint32_t s = 1; s < n; ++s) {
            uintptr_t chr = 0;
            uint32_t handle = 0xFFFFFFFF;
            if (!read_ptr(set + s * kSetEntry, &chr) || !chr || !read32(chr + 8, &handle)) continue;
            if (chr_of_handle(wcm, handle) == chr) add(handle, chr);
        }
    }
    // Then the party's members in the party's order: its NPC phantoms take the bars left (and a player the set
    // above missed gets one here).
    __try {
        party = reinterpret_cast<uintptr_t (*)()>(va(kPartyGetter))();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        party = 0;
    }
    if (party) {
        for (int i = 0; i < partylist::entries(); ++i) {
            uint32_t handle = 0xFFFFFFFF;
            if (read32(party + 0x1C + i * 0x14, &handle) && handle != 0xFFFFFFFF) {
                add(handle, chr_of_handle(wcm, handle));
            }
        }
    }
}

void hk_bars_count(Regs& r) {
    bar_list();
    g_bar_count_box[5] = g_bar_count;
    r.rax = reinterpret_cast<uintptr_t>(&g_bar_count_box[5]) - 0x14;  // the filler's mov eax, [rax+14h] reads it
}

uint32_t hk_bar_handle(uintptr_t, int slot) {
    return slot >= 0 && slot < g_bar_count ? g_bar_handles[slot] : 0xFFFFFFFF;
}

void hk_bars_kind(Regs& r) {
    if ((r.rax & 0xFF) == 0 && g_all_bars) r.rax |= 1;
}

bool install_bars() {
    const uint8_t call[1] = {0xE8};
    if (!bytes_match(kBarsCount, kBarsCountBytes, sizeof(kBarsCountBytes)) ||
        !bytes_match(kBarsHandleCall, call, 1)) {
        return false;
    }
    // The handle first: alone it changes nothing (the filler's count stays the party's until the count's hook).
    if (!redirect_call(kBarsHandleCall, kPartyHandle, reinterpret_cast<const void*>(&hk_bar_handle))) return false;
    if (!mid_hook(kBarsCount, kBarsCountBytes, sizeof(kBarsCountBytes), &hk_bars_count)) {
        LOG_ERROR("[coop] Floating health bars: the filler's count could not be hooked (%s); its handles are ours but "
                  "for no bar", last_error());
        return false;
    }
    // The stress test's any-character bars (a test tool: the bars stay right without it).
    if (!mid_hook(kBarKindSite, kBarKindBytes, sizeof(kBarKindBytes), &hk_bars_kind)) {
        LOG_ERROR("[coop] Floating health bars: the filler's kind test could not be hooked (%s): the stress test's "
                  "stand-ins get no bars", last_error());
    }
    return true;
}

// ---------------------------------------------------------------- install
int install_all() {
    int failed = 0;
    auto one = [&](bool ok, const char* what) {
        if (!ok) {
            ++failed;
            LOG_ERROR("[coop] More players: %s does not match this build (%s)", what, last_error());
        }
    };
    // Everything is checked first, so that a build that differs anywhere is left as it is.
    bool match = imm_match(kBlockAlloc) && imm_match(kBlockCount) && imm_match(kBlockLoop) &&
                 bytes_match(kGdmMade, kGdmMadeBytes, sizeof(kGdmMadeBytes)) && imm_match(kSetAlloc) &&
                 imm_match(kSetCount) && imm_match(kSetClear) && imm_match(kMemberLimit) && imm_match(kLimitSetter);
    for (const Imm& s : kLastSlot) match = match && imm_match(s);
    for (const Imm& s : kSlotCount) match = match && imm_match(s);
    for (const Imm& s : kNetHeap) match = match && imm_match(s);
    uintptr_t factory_now = 0;
    match = match && read_ptr(va(kFactorySlot), &factory_now) && factory_now == va(kFactory);
    if (!match) {
        LOG_ERROR("[coop] More players: this build of the game differs; sessions keep the game's six players");
        return -1;
    }
    // The constructor's block, its count (the state bytes and the init loop too) and its loop go together, before
    // anything that walks further than five: should one fail, nothing else is changed (more room than used is
    // harmless). The member limit comes last.
    one(imm_patch(kBlockAlloc, 0x10 + static_cast<int64_t>(g_remote) * kPgdSize), "the records' block");
    if (failed) return failed;
    one(imm_patch(kBlockCount, g_remote), "the records' count");
    one(imm_patch(kBlockLoop, g_remote), "the records' loop");
    one(mid_hook(kGdmMade, kGdmMadeBytes, sizeof(kGdmMadeBytes), &hk_gdm_made), "the records' bytes");
    one(imm_patch(kSetAlloc, static_cast<int64_t>(g_max) * kSetEntry), "the character set");
    one(imm_patch(kSetClear, static_cast<int64_t>(g_max) * kSetEntry), "the character set's clear");
    one(imm_patch(kSetCount, g_max), "the character set's count");
    if (failed) return failed;
    for (const Imm& s : kLastSlot) one(imm_patch(s, g_remote - 1), "a last-slot check");
    for (const Imm& s : kSlotCount) one(imm_patch(s, g_remote), "a slot count");
    if (failed) return failed;
    g_people = static_cast<uint32_t>(g_max + 1);
    one(swap_pointer(kFactorySlot, kFactory, reinterpret_cast<const void*>(&hk_session_factory)),
        "the network sessions' size");
    if (failed) return failed;
    {
        // The three sizes go together, before the heap is made (a static initializer makes it once).
        uintptr_t made = 0;
        if (read_ptr(va(kNetHeapObj), &made) && made) {
            LOG_ERROR("[coop] More players: the network heap was made before us (it stays 8 MB)");
        } else {
            const uint32_t heap = net_heap_size(g_max);
            int done = 0;
            for (const Imm& s : kNetHeap) done += imm_patch(s, heap) ? 1 : 0;
            if (done == 3) {
                g_net_heap = heap;
            } else {
                for (const Imm& s : kNetHeap) {
                    uint8_t now[10];
                    std::memcpy(now, s.code, sizeof(now));
                    std::memcpy(now + s.off, &heap, 4);
                    patch(s.at, now, s.code, static_cast<size_t>(s.len));
                }
                one(false, "the network heap's size");
            }
        }
    }
    if (failed) return failed;
    one(imm_patch(kLimitSetter, -g_max), "the member limit's setter");
    one(imm_patch(kMemberLimit, g_max), "the member limit");
    g_clamps_due = failed == 0;
    return failed;
}

}  // namespace

bool install_early(int max_players) {
    // The party list first, at any player count (partylist.cpp).
    partylist::install();
    g_asked = max_players < kGameMax ? kGameMax : max_players > kMaxPlayers ? kMaxPlayers : max_players;
    g_max = g_asked > kWideMax ? kWideMax : g_asked;
    g_remote = g_max - 1;
    if (g_asked > kWideMax) {
        LOG_INFO("[coop] More players: MaxPlayers %d is held at %d on Remastered (GameDataMan's inline bytes hold "
                 "eight players)", g_asked, kWideMax);
    }
    // Every player needs a party entry (the party's own bookkeeping, the floating bars): more than the game's six
    // only with the list widened (partylist.cpp, D5).
    if (g_max > kGameMax && (!partylist::widened() || partylist::entries() < g_max)) {
        LOG_INFO("[coop] More players: MaxPlayers %d is held at %d (%d waits for the party list)", g_asked, kGameMax,
                 g_max);
        g_max = kGameMax;
        g_remote = kGameRemote;
    }
    // The bars at any player count: with an NPC phantom in one of the party's entries, the game's own filler could
    // leave a player without one.
    g_bars = install_bars();
    if (!g_bars) LOG_ERROR("[coop] The floating health bars do not match this build (the party's alone)");
    if (g_max == kGameMax) return true;
    const int failed = install_all();
    if (failed != 0) {
        // The member limit goes last, so a session still holds six (the parts already widened have room to spare).
        g_ok = false;
        if (failed > 0) LOG_ERROR("[coop] More players: %d patch(es) failed", failed);
        g_max = kGameMax;
        g_remote = kGameRemote;
        return false;
    }
    g_ok = true;
    return true;
}

int max_players() { return g_max; }

bool bars_fed() { return g_bars; }

uintptr_t bar_chr(int slot) { return g_bars && slot >= 0 && slot < g_bar_count ? g_bar_chrs[slot] : 0; }

uintptr_t bar_record(int slot) {
    uintptr_t mm = 0;
    if (slot < 0 || slot >= kGameBars || !read_ptr(va(kMenuManVar), &mm) || !mm) return 0;
    return mm + kBarRecords + static_cast<uintptr_t>(slot) * kBarRecord;
}

int bar_slot(uintptr_t rec) {
    const uintptr_t first = bar_record(0);
    if (!first || rec < first || rec >= first + kGameBars * kBarRecord || (rec - first) % kBarRecord != 0) return -1;
    return static_cast<int>((rec - first) / kBarRecord);
}

int gauges() { return kGameBars; }

void show_all_bars(bool on) { g_all_bars = on ? 1 : 0; }

void want_bars(int extra) {
    g_want_extra = extra < 0 ? 0 : extra;
    g_all_bars = extra > 0 ? 1 : 0;
}

void tick() {
    clamps_tick();
    if (g_ok && game::session_state() != 0) {
        const uint64_t free_bytes = net_heap_free();
        if (free_bytes && free_bytes < g_net_free_min) g_net_free_min = free_bytes;
        const ULONGLONG t = GetTickCount64();
        if (g_net_free_at == 0) g_net_free_at = t;
        if (t - g_net_free_at >= 60000 && g_net_free_min != ~0ull) {
            LOG_INFO("[coop] Network memory: %llu KB free at the least in the last minute (of %u KB; the game leaves "
                     "the session under 64 KB)", static_cast<unsigned long long>(g_net_free_min / 1024),
                     g_net_heap / 1024);
            g_net_free_min = ~0ull;
            g_net_free_at = t;
        }
    } else {
        g_net_free_at = 0;
    }
}

void log_status() {
    if (g_max == kGameMax) return;
    LOG_INFO("[coop] More players: up to %d in a session (the game's records, slots and character set widened, its "
             "network sessions made for %u, its network heap %u MB; the floating health bars %s; %s)", g_max, g_people,
             g_net_heap >> 20, g_bars ? "show every other player, seven at most" : "stay with the party's",
             partylist::widened() ? "the party list widened" : "players past the party's entries have no party entry");
}

}  // namespace coop::players
