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
#include <vector>

// More players in a session than the game holds (MaxPlayers 7 to 64, as PTDE's 5 to 64). PTDE's game holds four:
// itself and three others. Remastered's holds six: itself and five others (D35: the same design as PTDE's, starting
// from six).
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
//    GameDataMan+0xC8 + slot (PTDE +0x84; five bytes, the qword at +0xD0 next: three bytes of padding, room for
//    eight others), which moves into an array of ours for every slot (below, as PTDE's g_slot_bytes). Remastered's
//    users go through GameDataMan's own getters (0x7555D0.. 0x758F80), each checking the slot against 4 or walking it
//    to 5 (PTDE: 16 + 3 bounds, 9 block ends and 6 inline bytes spread over the game);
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
// patch checked against the bytes it replaces; nothing changes at six. Every bound above is an 8-bit immediate or wider
// and every size a 32-bit one, so the same patches hold up to kMaxPlayers (64, as PTDE). The party list is widened
// apart, at any player count, to partylist::kWide entries (partylist.cpp). The floating health bars are fed from every
// other player first (below); past six players their records move into an array of ours and more bars are made in the
// HUD (kMaxBars, as PTDE).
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

// ---------------------------------------------------------------- the records' inline bytes
// GameDataMan+0xC8 + slot (PTDE +0x84 + slot): a byte for each other player's record, five before the qword at +0xD0
// (three bytes of padding: room for eight). Its users are six functions of GameDataMan's own, one access each with a
// `ret` after it (PTDE: six accesses spread over the game): 0x7557F0 and 0x755820 clear it (the slot in rdx,
// GameDataMan in rax), 0x758EA0 and 0x758F40 set it to 1 and 0x758EF0 and 0x758F90 read it, for the slot of a player's
// id (the slot in rcx, GameDataMan in r11 / r9); the constructor clears it too (kGdmMade). Nothing else in the image
// or the dump addresses GameDataMan+0xC8..+0xCF (every load of the GameDataMan global and every indexed byte at +0xC8
// looked at). Past six players each access goes to g_slot_bytes[slot] instead (the slot checked against the last one
// first, kLastSlot); until all six hooks are in, each does its instruction's own work.
constexpr uintptr_t kByteClear1 = 0x75580E;  // mov byte ptr [rdx+rax+0C8h], 0 (0x7557F0)
constexpr uintptr_t kByteClear2 = 0x755862;  // the same (0x755820)
static const uint8_t kByteClearBytes[8] = {0xC6, 0x84, 0x02, 0xC8, 0x00, 0x00, 0x00, 0x00};
constexpr uintptr_t kByteSet1 = 0x758ECF;  // mov byte ptr [rcx+r11+0C8h], 1 (0x758EA0)
static const uint8_t kByteSet1Bytes[9] = {0x42, 0xC6, 0x84, 0x19, 0xC8, 0x00, 0x00, 0x00, 0x01};
constexpr uintptr_t kByteGet1 = 0x758F1D;  // movzx eax, byte ptr [rcx+r11+0C8h] (0x758EF0)
static const uint8_t kByteGet1Bytes[9] = {0x42, 0x0F, 0xB6, 0x84, 0x19, 0xC8, 0x00, 0x00, 0x00};
constexpr uintptr_t kByteSet2 = 0x758F6F;  // mov byte ptr [rcx+r9+0C8h], 1 (0x758F40)
static const uint8_t kByteSet2Bytes[9] = {0x42, 0xC6, 0x84, 0x09, 0xC8, 0x00, 0x00, 0x00, 0x01};
constexpr uintptr_t kByteGet2 = 0x758FBD;  // movzx eax, byte ptr [rcx+r9+0C8h] (0x758F90)
static const uint8_t kByteGet2Bytes[9] = {0x42, 0x0F, 0xB6, 0x84, 0x09, 0xC8, 0x00, 0x00, 0x00};
uint8_t g_slot_bytes[kMaxPlayers] = {};
bool g_bytes_moved = false;

// The byte of `slot` (the register the instruction indexed with): ours once moved (none past them), else GameDataMan's.
uint8_t* slot_byte(uintptr_t gdm, uintptr_t slot) {
    if (!g_bytes_moved) return ptr<uint8_t>(gdm + 0xC8 + slot);
    return slot < static_cast<uintptr_t>(kMaxPlayers) ? &g_slot_bytes[slot] : nullptr;
}

// Each hook does its instruction's work and goes on at the next one (the function's `ret`).
void byte_store(Regs& r, uintptr_t gdm, uintptr_t slot, uint8_t value, uintptr_t next) {
    if (uint8_t* b = slot_byte(gdm, slot)) *b = value;
    jump_rva(r, next);
}

void byte_load(Regs& r, uintptr_t gdm, uintptr_t slot, uintptr_t next) {
    const uint8_t* b = slot_byte(gdm, slot);
    r.rax = b ? *b : 0;  // movzx eax: the whole register
    jump_rva(r, next);
}

void hk_byte_clear1(Regs& r) { byte_store(r, r.rax, r.rdx, 0, kByteClear1 + sizeof(kByteClearBytes)); }
void hk_byte_clear2(Regs& r) { byte_store(r, r.rax, r.rdx, 0, kByteClear2 + sizeof(kByteClearBytes)); }
void hk_byte_set1(Regs& r) { byte_store(r, r.r11, r.rcx, 1, kByteSet1 + sizeof(kByteSet1Bytes)); }
void hk_byte_get1(Regs& r) { byte_load(r, r.r11, r.rcx, kByteGet1 + sizeof(kByteGet1Bytes)); }
void hk_byte_set2(Regs& r) { byte_store(r, r.r9, r.rcx, 1, kByteSet2 + sizeof(kByteSet2Bytes)); }
void hk_byte_get2(Regs& r) { byte_load(r, r.r9, r.rcx, kByteGet2 + sizeof(kByteGet2Bytes)); }

// All six in place before the bytes move (a hook that failed leaves the rest doing the game's work).
bool move_bytes() {
    const bool ok = mid_hook(kByteClear1, kByteClearBytes, sizeof(kByteClearBytes), &hk_byte_clear1) &&
                    mid_hook(kByteClear2, kByteClearBytes, sizeof(kByteClearBytes), &hk_byte_clear2) &&
                    mid_hook(kByteSet1, kByteSet1Bytes, sizeof(kByteSet1Bytes), &hk_byte_set1) &&
                    mid_hook(kByteGet1, kByteGet1Bytes, sizeof(kByteGet1Bytes), &hk_byte_get1) &&
                    mid_hook(kByteSet2, kByteSet2Bytes, sizeof(kByteSet2Bytes), &hk_byte_set2) &&
                    mid_hook(kByteGet2, kByteGet2Bytes, sizeof(kByteGet2Bytes), &hk_byte_get2);
    if (!ok) return false;
    // The game's own so far (none: GameDataMan is made after us).
    uintptr_t gdm = 0;
    if (read_ptr(va(game::kGameDataManVar), &gdm) && gdm) read(gdm + 0xC8, g_slot_bytes, kGameRemote);
    g_bytes_moved = true;
    return true;
}

// The constructor clears the inline bytes and the state bytes of its five: ours are cleared for every slot, the state
// bytes past five too.
void hk_gdm_made(Regs& r) {
    const uintptr_t gdm = r.rbx;
    uintptr_t states = 0;
    const bool have_states = read_ptr(gdm + 0x28, &states) && states;
    const uint8_t zero = 0;
    if (g_bytes_moved) std::memset(g_slot_bytes, 0, sizeof(g_slot_bytes));
    for (int s = kGameRemote; s < g_remote; ++s) {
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
// character, drawing nothing, and an NPC phantom in one of the entries could leave a player without a bar. As PTDE,
// the filler takes its characters from bar_list instead, at any player count: every other player's character first
// (WorldChrMan's player set), then the party's entries but ours (its NPC phantoms). An NPC never keeps a bar from a
// player; it gets one back as soon as a player leaves.
// Past six players (PTDE: past four, 2.7.0) the records move into an array of ours, kMaxBars of them (move_records),
// and more bars are made in the HUD (gauges_tick). The records' only users are the getter (called from the filler
// 0x6700C6, the update 0x6F5DCA and the placing 0x6F61BB) and the setter 0x71C740 (from the filler 0x670507; no bound);
// nothing else addresses MenuMan+0x908 (PTDE's compiler wrote the same uses out at 13 sites). Both go to g_records; the
// filler's loop end (0x670514 `cmp r14d, 7`) becomes kMaxBars; its line-of-sight test, one bar a frame (the bar
// [0x1C840E0], tested at 0x6702DD and turned modulo 7 at 0x67051E), goes round the bars in use (g_bar_mod).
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
uint32_t g_bar_handles[kMaxBars] = {};
uintptr_t g_bar_chrs[kMaxBars] = {};
int g_bar_count = 0;
int g_bar_limit = kGameBars;      // the records there are (bar_list's bound)
int32_t g_bar_mod = 1;            // the bars the line-of-sight test goes round (at least 1)
int32_t g_bar_count_box[6] = {};  // the filler reads its count at [rax+14h]: rax points 0x14 before [5]
bool g_records_moved = false;
struct alignas(8) Record {
    uint8_t b[kBarRecord];
};
static_assert(sizeof(Record) == kBarRecord, "a record is the game's 0x28 bytes");
Record g_records[kMaxBars];
int g_gauges = kGameBars;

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
    if (!read_ptr(va(kWcmVar), &wcm) || !wcm) {
        g_bar_mod = 1;
        return;
    }
    read_ptr(wcm + 0x68, &self);
    auto add = [&](uint32_t handle, uintptr_t chr) {
        if (g_bar_count >= g_bar_limit || !chr || chr == self) return;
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
    g_bar_mod = g_bar_count > 0 ? g_bar_count : 1;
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

// ---------------------------------------------------------------- the bars' records, moved
// 0x71C780: cmp ecx, 6 ; ja (0 past it) ; movsxd rax, ecx ; lea rcx, [rax+rax*4] ; mov rax, [MenuMan] (...).
constexpr uintptr_t kRecordGet = 0x71C780;
static const uint8_t kRecordGetBytes[19] = {0x83, 0xF9, 0x06, 0x77, 0x19, 0x48, 0x63, 0xC1, 0x48, 0x8D,
                                            0x0C, 0x80, 0x48, 0x8B, 0x05, 0x05, 0xC6, 0x56, 0x01};
// 0x71C740 (rdx the record's 0x28 bytes): movups xmm0, [rdx] ; movsxd rax, ecx ; lea rcx, [rax+rax*4] ; mov rax,
// [MenuMan] (...).
constexpr uintptr_t kRecordSet = 0x71C740;
static const uint8_t kRecordSetBytes[17] = {0x0F, 0x10, 0x02, 0x48, 0x63, 0xC1, 0x48, 0x8D, 0x0C,
                                            0x80, 0x48, 0x8B, 0x05, 0x47, 0xC6, 0x56, 0x01};
constexpr uintptr_t kFillerEnd = 0x670514;  // cmp r14d, 7 (then jl back to 0x6700C3)
static const uint8_t kFillerEndBytes[4] = {0x41, 0x83, 0xFE, 0x07};
// 0x67056D..0x67057F: ecx = (the bar + 1) modulo 7 (imul ecx ; add edx, ecx ; sar edx, 2 ; mov eax, edx ; shr eax, 1Fh
// ; add edx, eax ; imul eax, edx, 7 ; sub ecx, eax), stored by 0x670580 (mov [0x1C840E0], ecx). eax and edx are not
// read after it.
constexpr uintptr_t kBarsModSite = 0x67056D;
static const uint8_t kBarsModBytes[19] = {0xF7, 0xE9, 0x03, 0xD1, 0xC1, 0xFA, 0x02, 0x8B, 0xC2, 0xC1,
                                          0xE8, 0x1F, 0x03, 0xD0, 0x6B, 0xC2, 0x07, 0x2B, 0xC8};
constexpr uintptr_t kBarsModNext = 0x670580;

// The menus' drawing goes into one of three command buffers a frame (FrpgMenuDc, made once by 0x725DE0: its
// constructor 0x723CF0 takes the size in r8d, keeps it at +0x20 and allocates the three from the heap [0x1B68F10];
// PTDE 0xC246A0, 0x40000 each too). PTDE's writer (0x437F50) does not check the room: a full buffer hands out a null
// place and the next write faults (66 gauges, 2026-11-24: each nested dialog records its transform every frame). With
// more gauges the buffers are 2 MB here (PTDE 1 MB; twice that for the 64-bit commands, not measured).
constexpr uintptr_t kMenuBufSite = 0x725E3E;  // mov r8d, 40000h
static const uint8_t kMenuBufBytes[6] = {0x41, 0xB8, 0x00, 0x00, 0x04, 0x00};
constexpr uint32_t kMenuBufSize = 0x00200000;
uint32_t g_menu_buf = 0x40000;

// The game's record of `slot` (as the getter and the setter address it).
uintptr_t game_record(int32_t slot) {
    uintptr_t mm = 0;
    return read_ptr(va(kMenuManVar), &mm) && mm ? mm + kBarRecords + static_cast<intptr_t>(slot) * kBarRecord : 0;
}

// The getter and the setter: the game's own work until the records are moved, then g_records.
uintptr_t hk_record_get(int32_t slot) {
    const uint32_t s = static_cast<uint32_t>(slot);
    if (g_records_moved) return s < static_cast<uint32_t>(kMaxBars) ? reinterpret_cast<uintptr_t>(&g_records[s]) : 0;
    return s < static_cast<uint32_t>(kGameBars) ? game_record(slot) : 0;
}

void hk_record_set(int32_t slot, const uint8_t* from) {
    uintptr_t to = 0;
    if (g_records_moved) {
        if (static_cast<uint32_t>(slot) < static_cast<uint32_t>(kMaxBars)) {
            to = reinterpret_cast<uintptr_t>(&g_records[slot]);
        }
    } else {
        to = game_record(slot);
    }
    if (to) std::memcpy(ptr<void>(to), from, kBarRecord);
}

void hk_bars_mod(Regs& r) {
    const int32_t n = g_records_moved ? g_bar_mod : kGameBars;
    r.rcx = static_cast<uint32_t>(static_cast<int32_t>(r.rcx) % n);
    jump_rva(r, kBarsModNext);
}

// All or nothing, before the HUD exists (from dearxan's callback): every record read and write goes to g_records.
bool move_records() {
    if (!bytes_match(kMenuBufSite, kMenuBufBytes, sizeof(kMenuBufBytes))) {
        LOG_ERROR("[coop] Floating health bars: the menus' draw buffers do not match this build (seven bars)");
        return false;
    }
    if (!bytes_match(kRecordGet, kRecordGetBytes, sizeof(kRecordGetBytes)) ||
        !bytes_match(kRecordSet, kRecordSetBytes, sizeof(kRecordSetBytes)) ||
        !bytes_match(kFillerEnd, kFillerEndBytes, sizeof(kFillerEndBytes)) ||
        !bytes_match(kBarsModSite, kBarsModBytes, sizeof(kBarsModBytes))) {
        LOG_ERROR("[coop] Floating health bars: their records' users do not match this build (seven bars)");
        return false;
    }
    for (Record& r : g_records) {
        std::memset(r.b, 0, sizeof(r.b));
        r.b[0xD] = 1;  // as MenuMan's constructor (0x719E0C: the word at +0xC = 0x100)
    }
    uint8_t buf[6];
    std::memcpy(buf, kMenuBufBytes, sizeof(buf));
    std::memcpy(buf + 2, &kMenuBufSize, 4);
    if (!patch(kMenuBufSite, kMenuBufBytes, buf, sizeof(buf))) {
        LOG_ERROR("[coop] Floating health bars: the menus' draw buffers could not be grown (%s; seven bars)",
                  last_error());
        return false;
    }
    g_menu_buf = kMenuBufSize;  // (bigger buffers alone change nothing else)
    // The hooks do the game's work until g_records_moved, so a failure partway leaves the game's seven.
    const bool hooked =
        detour(kRecordGet, kRecordGetBytes, sizeof(kRecordGetBytes), reinterpret_cast<void*>(&hk_record_get)) &&
        detour(kRecordSet, kRecordSetBytes, sizeof(kRecordSetBytes), reinterpret_cast<void*>(&hk_record_set)) &&
        mid_hook(kBarsModSite, kBarsModBytes, sizeof(kBarsModBytes), &hk_bars_mod);
    uint8_t end[4];
    std::memcpy(end, kFillerEndBytes, sizeof(end));
    end[3] = static_cast<uint8_t>(kMaxBars);
    if (!hooked || !patch(kFillerEnd, kFillerEndBytes, end, sizeof(end))) {
        LOG_ERROR("[coop] Floating health bars: their records could not be moved (%s; seven bars)", last_error());
        return false;
    }
    g_records_moved = true;
    g_bar_limit = kMaxBars;
    return true;
}

// ---------------------------------------------------------------- more gauges in the HUD
// As PTDE (2.7.0): the HUD's seven bars are seven nested dialogs of one dialog (EzMenuDialog: its pieces at +0x18, the
// count +0x20, the room +0x24, their memory +0x28 {buffer, +8 room, +0xC owned}; PTDE +0xC, +0x10, +0x14, +0x18), each
// piece (EzMenuDlgObj: +0x18 its dialog, +0x20 its shape, +0x28 its flags, +0x30 its record; PTDE +0x10, +0x14, +0x18,
// +0x1C) holding a shape (CMenuNestedDialog: its child at +0x18; PTDE +0x10) holding the gauge. More are made in the
// same dialog the way the menu loader makes a nested dialog of a class (0xEFC6B0, PTDE 0x79BE30), after the bar with
// the highest slot. A gauge keeps the definition (+0x48), the menu resource (+0x50) and the menu system (+0x1D8) it was
// initialised with (0xED4470, its vt+0x88; PTDE kept the definition +0x2C and the system +0xD4 alone), so where PTDE
// hooked every piece's attach to learn its dialog's resource, the source gauge's own is taken here. A new HUD (every
// load) is grown again. A bar not in use is not drawn (bit 1 of its piece's flags, tested by its draw 0xEDB6C0): each
// drawn bar records its transforms into the menus' command buffer every frame. Remastered's dialog also keeps two
// rects a piece (kRectVectors, below), sized by its init for the pieces it had: they grow with the pieces.
constexpr uintptr_t kGaugeVtable = 0x13C8928;      // FrpgMenuDlgFloatingPCGauge (PTDE 0x11CAFAC)
constexpr uintptr_t kGaugeUpdateSlot = 0x13C89A8;  // its vt+0x80 (0x6F5B10; PTDE vt+0x40): the update, every frame
constexpr uintptr_t kGaugeUpdate = 0x6F5B10;
constexpr uintptr_t kGaugeSetPropSlot = 0x13C8A00;  // its vt+0xD8 (0x6F5B60; PTDE vt+0x58): a property (1004 the slot)
constexpr uintptr_t kGaugeSetProp = 0x6F5B60;
constexpr uintptr_t kDlgObjVtable = 0x14F23A8;  // EzMenu::EzMenuDlgObj (PTDE 0x1106264)
constexpr uintptr_t kDialogVtable = 0x14F2098;  // EzMenu::EzMenuDialog (PTDE 0x110614C)
constexpr uintptr_t kNestedVtable = 0x14F6568;  // EzMenu::DynamicUI::CMenuNestedDialog (PTDE 0x1107174)
constexpr uintptr_t kMenuHeapVar = 0x1CF8C80;   // the menus' heap, the factories' with no context (PTDE [0x131ECA0])
// The functions called, each checked at its first bytes.
constexpr uintptr_t kGaugeNew = 0x6F6CE0;  // (-, rdx context 0: the menus' heap, r8b) -> a gauge, 0x250 (PTDE 0x50D350)
static const uint8_t kGaugeNewBytes[23] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x48, 0xC7, 0x44, 0x24, 0x20, 0xFE,
                                           0xFF, 0xFF, 0xFF, 0x48, 0x8B, 0xDA, 0x48, 0x85, 0xD2, 0x74, 0x09};
constexpr uintptr_t kSetDefIndex = 0xED7790;  // (dialog, index): +0x40 (PTDE 0x516320, +0x28)
static const uint8_t kSetDefIndexBytes[4] = {0x89, 0x51, 0x40, 0xC3};
constexpr uintptr_t kInitFromDef = 0xED4C20;  // (dialog, definition, resource, system) -> al (PTDE 0x788970)
static const uint8_t kInitFromDefBytes[16] = {0x48, 0x8B, 0xC4, 0x41, 0x54, 0x41, 0x56, 0x41,
                                              0x57, 0x48, 0x83, 0xEC, 0x60, 0x48, 0xC7, 0x40};
constexpr uintptr_t kAlloc = 0xCC3E10;  // (size, alignment, heap) -> block: the heap's vt+0x50 (PTDE 0x5629C0)
static const uint8_t kAllocBytes[19] = {0x49, 0x8B, 0x00, 0x4D, 0x8B, 0xC8, 0x4C, 0x8B, 0xC2, 0x48,
                                        0x8B, 0xD1, 0x49, 0x8B, 0xC9, 0x48, 0xFF, 0x60, 0x50};
// (shape, its data, resource, system, child): CMenuNestedDialog, 0x38 bytes (PTDE 0x79F890, 0x1C).
constexpr uintptr_t kShapeCtor = 0xF00C40;
static const uint8_t kShapeCtorBytes[16] = {0x48, 0x89, 0x4C, 0x24, 0x08, 0x57, 0x48, 0x83,
                                            0xEC, 0x40, 0x48, 0xC7, 0x44, 0x24, 0x20, 0xFE};
// (object): EzMenuDlgObj, 0x40 bytes (its deleting destructor frees 0x40). PTDE's factory 0x789460 allocated and made
// one; Remastered's has no plain factory, its callers allocate (0x13F100 for a derived class).
constexpr uintptr_t kDlgObjCtor = 0xEDB3C0;
static const uint8_t kDlgObjCtorBytes[16] = {0x48, 0x89, 0x4C, 0x24, 0x08, 0x53, 0x48, 0x83,
                                             0xEC, 0x30, 0x48, 0xC7, 0x44, 0x24, 0x20, 0xFE};
constexpr uintptr_t kSetPiece = 0xEDA870;  // (dialog, piece): +0x60 (PTDE 0x783300, +0x34)
static const uint8_t kSetPieceBytes[5] = {0x48, 0x89, 0x51, 0x60, 0xC3};
// (memory {buffer, room, owned}, n, name, n): frees the old buffer if owned, makes 8 x n (PTDE 0x783D30, 4 x n). Its
// first bytes up to the element's size (kRectAlloc's first 16 are the same).
constexpr uintptr_t kTymeAlloc = 0xED6EE0;
static const uint8_t kTymeAllocBytes[64] = {
    0x4C, 0x89, 0x44, 0x24, 0x18, 0x4C, 0x89, 0x4C, 0x24, 0x20, 0x53, 0x57, 0x48, 0x83, 0xEC, 0x38,
    0x80, 0x79, 0x0C, 0x00, 0x48, 0x8B, 0xD9, 0x48, 0x63, 0xFA, 0x74, 0x0C, 0x48, 0x8B, 0x09, 0xE8,
    0xF4, 0xDE, 0x20, 0x00, 0xC6, 0x43, 0x0C, 0x00, 0x33, 0xC0, 0x48, 0x89, 0x03, 0x89, 0x43, 0x08,
    0x85, 0xFF, 0x7E, 0x25, 0x48, 0xC7, 0xC1, 0xFF, 0xFF, 0xFF, 0xFF, 0xB8, 0x08, 0x00, 0x00, 0x00};
constexpr uintptr_t kHeapOf = 0xCC29C0;  // (block) -> its heap (free: vt+0x68) (PTDE 0x562C30, vt+0x34)
static const uint8_t kHeapOfBytes[16] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83,
                                         0xEC, 0x20, 0x48, 0x8B, 0x1D, 0x4F, 0x2C, 0xFF};
// The gauge's property setter (its vt+0xD8, above), at its first bytes.
static const uint8_t kGaugeSetPropBytes[16] = {0x4C, 0x89, 0x44, 0x24, 0x18, 0x57, 0x48, 0x83,
                                               0xEC, 0x40, 0x48, 0xC7, 0x44, 0x24, 0x20, 0xFE};
// Remastered's dialog also keeps two rects a piece, for its UI scale (PTDE's has neither): +0x100 a vector {+0x108 the
// rects, +0x110 the count, +0x114 the room} of the pieces' own rects, its memory at +0x118 {buffer, +8 room, +0xC
// owned}, and +0x128 {+0x130, +0x138, +0x13C; memory +0x140} of the rects as laid out. Its init makes them once, for
// the pieces it has (0xED8A60, from 0xED4BB9 when +0x110 is 0: room for each, then each piece's rect, its vt+0xC0),
// and its layout (0xED4EB0, every update) goes over every piece (+0x20): it reads +0x108's rect of each and writes
// +0x130's (0xED560F) for each not yet laid out at the dialog's size (a new piece always). A piece added needs its two
// rects first, or that write goes past the memory: 16 bytes a piece into the next heap block, found later when that
// block is freed (0xC0000374 in a gauge's destructor while the HUD was torn down, 2026-12-02 xplay7/8).
struct RectVector {
    uint32_t data, count, room, memory;
};
constexpr RectVector kRectVectors[2] = {{0x108, 0x110, 0x114, 0x118}, {0x130, 0x138, 0x13C, 0x140}};
// (memory, n, name, n): frees the old buffer if owned, makes 16 x n (the game's new), sets it owned. Its first bytes
// up to the element's size (kTymeAlloc's first 16 are the same: one template, 8-byte elements there).
constexpr uintptr_t kRectAlloc = 0x686640;
static const uint8_t kRectAllocBytes[64] = {
    0x4C, 0x89, 0x44, 0x24, 0x18, 0x4C, 0x89, 0x4C, 0x24, 0x20, 0x53, 0x57, 0x48, 0x83, 0xEC, 0x38,
    0x80, 0x79, 0x0C, 0x00, 0x48, 0x8B, 0xD9, 0x48, 0x63, 0xFA, 0x74, 0x0C, 0x48, 0x8B, 0x09, 0xE8,
    0x94, 0xE7, 0xA5, 0x00, 0xC6, 0x43, 0x0C, 0x00, 0x33, 0xC0, 0x48, 0x89, 0x03, 0x89, 0x43, 0x08,
    0x85, 0xFF, 0x7E, 0x2A, 0x48, 0xC7, 0xC1, 0xFF, 0xFF, 0xFF, 0xFF, 0xB8, 0x10, 0x00, 0x00, 0x00};
// The init's making of the two (0xED8A60 from +0x2E): the memories +0x140 and +0x118 by kRectAlloc, each vector set to
// its buffer, count 0 and room n (the layout above).
constexpr uintptr_t kRectBuild = 0xED8A8E;
static const uint8_t kRectBuildBytes[101] = {
    0x48, 0x81, 0xC1, 0x40, 0x01, 0x00, 0x00, 0xE8, 0xA6, 0xDB, 0x7A, 0xFF, 0x33, 0xF6, 0x85, 0xFF, 0x7E,
    0x1A, 0x48, 0x8B, 0x83, 0x40, 0x01, 0x00, 0x00, 0x48, 0x89, 0x83, 0x30, 0x01, 0x00, 0x00, 0x89, 0xB3,
    0x38, 0x01, 0x00, 0x00, 0x89, 0xBB, 0x3C, 0x01, 0x00, 0x00, 0x8B, 0x7B, 0x20, 0x4C, 0x8D, 0x05, 0xFC,
    0xA0, 0x4D, 0x00, 0x44, 0x8B, 0xCF, 0x48, 0x8D, 0x8B, 0x18, 0x01, 0x00, 0x00, 0x8B, 0xD7, 0xE8, 0x6B,
    0xDB, 0x7A, 0xFF, 0x85, 0xFF, 0x7E, 0x1A, 0x48, 0x8B, 0x83, 0x18, 0x01, 0x00, 0x00, 0x48, 0x89, 0x83,
    0x08, 0x01, 0x00, 0x00, 0x89, 0xB3, 0x10, 0x01, 0x00, 0x00, 0x89, 0xBB, 0x14, 0x01, 0x00, 0x00};
// A piece's rect (EzMenuDlgObj's vt+0xC0, 0xEDB9F0: its shape's vt+0x50 into rdx's 16 bytes, rdx returned).
constexpr uintptr_t kPieceRectSlot = 0x14F2468;
constexpr uintptr_t kPieceRect = 0xEDB9F0;
// A dialog of more than 20 pieces at its init also keeps them sorted by name at +0x38 (0xED47DA), searched over the
// count +0x20 (0xEDA190): one more piece would be searched for past it. The HUD's has seven (+0x38 empty).
constexpr uint32_t kSortedPieces = 0x38;

using GaugeUpdateFn = void (*)(uintptr_t gauge, float dt, uintptr_t, uintptr_t);
using GaugeNewFn = uintptr_t (*)(uintptr_t, uintptr_t context, uint8_t flag);
using SetDefIndexFn = void (*)(uintptr_t dialog, uint32_t index);
using InitFromDefFn = uint8_t (*)(uintptr_t dialog, uintptr_t def, uintptr_t resource, uintptr_t sys);
using AllocFn = uintptr_t (*)(uint64_t size, uint64_t align, uintptr_t heap);
using ShapeCtorFn = uintptr_t (*)(uintptr_t shape, uintptr_t data, uintptr_t resource, uintptr_t sys, uintptr_t child);
using DlgObjCtorFn = uintptr_t (*)(uintptr_t obj);
using SetPieceFn = void (*)(uintptr_t dialog, uintptr_t piece);
using HeapOfFn = uintptr_t (*)(uintptr_t block);
using PieceRectFn = const uint8_t* (*)(uintptr_t piece, uint8_t* out16);
using DtorFn = void (*)(uintptr_t obj, uint32_t flags);
using FreeFn = void (*)(uintptr_t heap, uintptr_t block);
struct Variant {
    uint64_t value;
    int32_t type;  // 1 a float, 2 an integer, 3 a string (0x6F5B60)
    int32_t pad;
};
using SetPropFn = void (*)(uintptr_t gauge, int32_t id, const Variant* value);

uintptr_t g_gauge_update = 0;  // the game's update (0x6F5B10)
volatile uintptr_t g_seen_gauge = 0;  // a gauge the game updated (the hook below)
double g_gauges_checked = 0;
int g_grow_lines = 0;
bool g_gauges_on = false;
uintptr_t g_failed_dialog = 0;  // a dialog we could not grow (not tried again until the next load)
bool g_other_dialog_told = false;
// The pieces we made (bar kGameBars + i), drawn only while their bar is in use.
uintptr_t g_made_dialog = 0;
uintptr_t g_made_pieces[kMaxBars] = {};
int g_made_count = 0;

void hk_gauge_update(uintptr_t gauge, float dt, uintptr_t r8, uintptr_t r9) {
    g_seen_gauge = gauge;
    reinterpret_cast<GaugeUpdateFn>(g_gauge_update)(gauge, dt, r8, r9);
}

uintptr_t vtable_of(uintptr_t p) {
    uintptr_t vt = 0;
    return p >= 0x10000 && read_ptr(p, &vt) ? vt : 0;
}

// The gauge of a piece of the dialog, or 0.
uintptr_t gauge_of_piece(uintptr_t obj) {
    uintptr_t shape = 0, gauge = 0;
    if (vtable_of(obj) != va(kDlgObjVtable) || !read_ptr(obj + 0x20, &shape) || vtable_of(shape) != va(kNestedVtable) ||
        !read_ptr(shape + 0x18, &gauge) || vtable_of(gauge) != va(kGaugeVtable)) {
        return 0;
    }
    return gauge;
}

// An object of the game's heaps, destroyed and freed as the game's loader does on a failure (0xEFC7F2).
void destroy(uintptr_t obj) {
    const uintptr_t heap = reinterpret_cast<HeapOfFn>(va(kHeapOf))(obj);
    reinterpret_cast<DtorFn>(*ptr<uintptr_t>(vtable_of(obj) + 8))(obj, 0);
    if (heap) reinterpret_cast<FreeFn>(*ptr<uintptr_t>(vtable_of(heap) + 0x68))(heap, obj);
}

// A piece from the menus' heap, as PTDE's factory made one with no context.
uintptr_t new_piece() {
    uintptr_t heap = 0;
    if (!read_ptr(va(kMenuHeapVar), &heap) || !heap) return 0;
    const uintptr_t mem = reinterpret_cast<AllocFn>(va(kAlloc))(0x40, 8, heap);
    return mem ? reinterpret_cast<DlgObjCtorFn>(va(kDlgObjCtor))(mem) : 0;
}

// One more bar in `dialog`, as the menu loader makes a nested dialog of a class (0xEFC6B0): the gauge from its class's
// constructor (0x6F6CE0), its definition's index (+0x40) and its init from the definition (0xED4C20, which makes its
// pieces), the nested dialog's shape around it (0xF00C40, from the record's shape data) and the piece that holds the
// shape (its fields as its attach 0xEDB5A0 sets them), the gauge told its piece (+0x60).
uintptr_t make_bar(uintptr_t dialog, uintptr_t source, uintptr_t source_gauge, int slot) {
    // The record's shape: +4 the offset of {its type's name, +4 the offset of its data} (0xEFC920 picks the loader by
    // the name and hands it the data).
    uintptr_t record = 0, def = 0, resource = 0, sys = 0, heap = 0;
    int32_t to_shape = 0, to_data = 0;
    uint32_t index = 0;
    if (!read_ptr(source + 0x30, &record) || !record || !read(record + 4, &to_shape) || !to_shape) return 0;
    const uintptr_t shape_def = record + static_cast<intptr_t>(to_shape);
    if (!read(shape_def + 4, &to_data) || !to_data) return 0;
    const uintptr_t data = shape_def + static_cast<intptr_t>(to_data);
    if (!read_ptr(source_gauge + 0x48, &def) || !read_ptr(source_gauge + 0x50, &resource) ||
        !read_ptr(source_gauge + 0x1D8, &sys) || !read32(source_gauge + 0x40, &index) || !def || !resource || !sys ||
        !read_ptr(resource + 0x28, &heap) || !heap) {
        return 0;
    }
    const uintptr_t gauge = reinterpret_cast<GaugeNewFn>(va(kGaugeNew))(0, 0, 0);
    if (!gauge || vtable_of(gauge) != va(kGaugeVtable)) return 0;
    reinterpret_cast<SetDefIndexFn>(va(kSetDefIndex))(gauge, index);
    if (!reinterpret_cast<InitFromDefFn>(va(kInitFromDef))(gauge, def, resource, sys)) {
        destroy(gauge);
        return 0;
    }
    const uintptr_t shape = reinterpret_cast<AllocFn>(va(kAlloc))(0x38, 8, heap);
    if (!shape) {
        destroy(gauge);
        return 0;
    }
    reinterpret_cast<ShapeCtorFn>(va(kShapeCtor))(shape, data, resource, sys, gauge);
    const uintptr_t obj = new_piece();
    if (!obj) {
        destroy(shape);  // its destructor frees the gauge
        return 0;
    }
    *ptr<uintptr_t>(obj + 0x30) = record;
    *ptr<uintptr_t>(obj + 0x18) = dialog;
    *ptr<uintptr_t>(obj + 0x20) = shape;
    *ptr<uint8_t>(obj + 0x28) = *ptr<uint8_t>(source + 0x28);
    reinterpret_cast<SetPieceFn>(va(kSetPiece))(gauge, obj);
    const Variant v = {static_cast<uint64_t>(static_cast<uint32_t>(slot)), 2, 0};
    reinterpret_cast<SetPropFn>(va(kGaugeSetProp))(gauge, 0x3EC, &v);
    return obj;
}

// The dialog's two rect vectors as its init made them: a rect for each of its `count` pieces, in their memory.
bool rects_match(uintptr_t dialog, uint32_t count) {
    for (const RectVector& v : kRectVectors) {
        uintptr_t data = 0, buffer = 0;
        uint32_t n = 0, room = 0;
        if (!read_ptr(dialog + v.data, &data) || !read32(dialog + v.count, &n) || !read32(dialog + v.room, &room) ||
            !read_ptr(dialog + v.memory, &buffer) || !data || data != buffer || n != count || room < n) {
            LOG_ERROR("[coop] Floating health bars: the HUD's dialog keeps %u rects at +%X for its %u pieces (room "
                      "%u): no more bars made", n, v.data, count, room);
            return false;
        }
    }
    return true;
}

// The game's TTymeMemory {buffer, +8 room, +0xC owned} at `memory` grown to `n`, its first `keep` bytes kept, by its
// allocation `alloc` (kTymeAlloc, kRectAlloc: it frees an owned buffer, then makes n). The new one is made apart and
// swapped in, the old one then freed by the same (n 0), so a failure, even one thrown, leaves the memory as it was.
struct TymeMemory {
    uintptr_t buffer;
    int32_t room;
    uint8_t owned;
    uint8_t pad[3];
};
using TymeMemoryAllocFn = uint8_t (*)(TymeMemory* memory, int32_t n, const wchar_t* name, int32_t);
bool regrow(uintptr_t memory, int32_t n, size_t keep, uintptr_t alloc) {
    static const wchar_t kName[] = L"TTymeMemory[%d]";  // the init's name (0x13B2BC0)
    const auto fn = reinterpret_cast<TymeMemoryAllocFn>(alloc);
    TymeMemory fresh = {};
    if (!fn(&fresh, n, kName, n) || !fresh.buffer) return false;
    TymeMemory* m = ptr<TymeMemory>(memory);
    if (keep) std::memcpy(reinterpret_cast<void*>(fresh.buffer), reinterpret_cast<const void*>(m->buffer), keep);
    TymeMemory old = {m->buffer, m->room, m->owned, {}};
    m->buffer = fresh.buffer;
    m->room = fresh.room;
    m->owned = fresh.owned;
    fn(&old, 0, kName, 0);
    return true;
}

// Room for `grown` in both rect vectors, their rects kept.
bool grow_rects(uintptr_t dialog, int32_t grown) {
    for (const RectVector& v : kRectVectors) {
        const uint32_t n = *ptr<uint32_t>(dialog + v.count);
        if (static_cast<int32_t>(*ptr<uint32_t>(dialog + v.room)) >= grown) continue;
        if (!regrow(dialog + v.memory, grown, static_cast<size_t>(n) * 16, va(kRectAlloc))) {
            LOG_ERROR("[coop] Floating health bars: the HUD's dialog's rects could not grow (%d)", grown);
            return false;
        }
        *ptr<uintptr_t>(dialog + v.data) = *ptr<uintptr_t>(dialog + v.memory);
        *ptr<uint32_t>(dialog + v.room) = static_cast<uint32_t>(grown);
    }
    return true;
}

// A new piece's two rects, at its index `at` (the count of both): its own rect in each, as the init gives each of its
// pieces (0xED8B10); the layout then lays it out.
bool add_rects(uintptr_t dialog, uintptr_t piece, uint32_t at) {
    for (const RectVector& v : kRectVectors) {
        if (*ptr<uint32_t>(dialog + v.count) != at || *ptr<uint32_t>(dialog + v.room) <= at) return false;
    }
    for (const RectVector& v : kRectVectors) {
        alignas(16) uint8_t rect[16] = {};
        const uint8_t* got = reinterpret_cast<PieceRectFn>(va(kPieceRect))(piece, rect);
        std::memcpy(ptr<void>(*ptr<uintptr_t>(dialog + v.data) + static_cast<uintptr_t>(at) * 16), got, 16);
        *ptr<uint32_t>(dialog + v.count) = at + 1;
    }
    return true;
}

bool make_gauges(uintptr_t dialog, int want, int* made_out) {
    *made_out = 0;
    uintptr_t arr = 0, buffer = 0, sorted = 0;
    uint32_t count = 0, room = 0;
    if (!read_ptr(dialog + 0x18, &arr) || !read32(dialog + 0x20, &count) || !read32(dialog + 0x24, &room) ||
        !read_ptr(dialog + 0x28, &buffer) || !arr || arr != buffer || count > 4096 || room < count) {
        return false;
    }
    std::vector<uintptr_t> pieces(count);
    uintptr_t source = 0, source_gauge = 0;
    int gauges = 0, top = -1;
    for (uint32_t i = 0; i < count; ++i) {
        read_ptr(arr + i * 8, &pieces[i]);
        const uintptr_t g = gauge_of_piece(pieces[i]);
        if (!g) continue;
        ++gauges;
        int32_t slot = 0;
        if (read(g + 0x208, &slot) && slot > top) {
            top = slot;
            source = pieces[i];
            source_gauge = g;
        }
    }
    if (!source || gauges >= want) {
        g_gauges = gauges;
        return source != 0;
    }
    if (!read_ptr(dialog + kSortedPieces, &sorted) || sorted) {
        LOG_ERROR("[coop] Floating health bars: the HUD's dialog keeps its %u pieces sorted (more than 20 at its "
                  "init): no more bars made", count);
        return false;
    }
    if (!rects_match(dialog, count)) return false;
    // The vectors' memory, grown by the game's own allocations.
    const int32_t grown = static_cast<int32_t>(count) + (want - gauges);
    if (!grow_rects(dialog, grown)) return false;
    if (static_cast<int32_t>(room) < grown) {
        if (!regrow(dialog + 0x28, grown, static_cast<size_t>(count) * 8, va(kTymeAlloc))) {
            LOG_ERROR("[coop] Floating health bars: the HUD's dialog could not grow (%d bars)", gauges);
            return false;
        }
        arr = *ptr<uintptr_t>(dialog + 0x28);
        *ptr<uintptr_t>(dialog + 0x18) = arr;
        *ptr<uint32_t>(dialog + 0x24) = static_cast<uint32_t>(grown);
    }
    if (dialog != g_made_dialog || gauges <= kGameBars) {
        g_made_dialog = dialog;  // a new HUD (perhaps where the last one was)
        g_made_count = 0;
    }
    for (int slot = gauges; slot < want; ++slot) {
        const uintptr_t obj = make_bar(dialog, source, source_gauge, slot);
        if (!obj) {
            LOG_ERROR("[coop] Floating health bars: the menu did not make bar %d", slot);
            g_gauges = gauges + *made_out;
            return false;
        }
        if (!add_rects(dialog, obj, count)) {
            LOG_ERROR("[coop] Floating health bars: no room for bar %d's rects", slot);
            destroy(obj);  // not listed yet (its destructor takes its shape and gauge)
            g_gauges = gauges + *made_out;
            return false;
        }
        *ptr<uintptr_t>(arr + count * 8) = obj;
        ++count;
        *ptr<uint32_t>(dialog + 0x20) = count;
        ++*made_out;
        if (slot >= kGameBars && slot - kGameBars < kMaxBars) {
            g_made_pieces[slot - kGameBars] = obj;
            if (slot - kGameBars + 1 > g_made_count) g_made_count = slot - kGameBars + 1;
        }
    }
    g_gauges = gauges + *made_out;
    return true;
}

// The gauges the HUD should have: one for every other member of a full session and its NPC phantoms (three, the
// game's limit), and the test's extra ones.
int gauges_wanted() {
    const int want = g_max - 1 + 3 + g_want_extra;
    return want < kGameBars ? kGameBars : want > kMaxBars ? kMaxBars : want;
}

// Every frame: our pieces draw only while their bar is in use (bit 1 of a piece's flags, tested by its draw 0xEDB6C0).
void gauges_draw_tick() {
    if (!g_made_count || vtable_of(g_made_dialog) != va(kDialogVtable)) return;
    uintptr_t arr = 0;
    uint32_t count = 0;
    if (!read_ptr(g_made_dialog + 0x18, &arr) || !read32(g_made_dialog + 0x20, &count) || !arr) return;
    for (int i = 0; i < g_made_count; ++i) {
        const uintptr_t obj = g_made_pieces[i];
        const uint32_t at = count - static_cast<uint32_t>(g_made_count) + static_cast<uint32_t>(i);
        uintptr_t listed = 0;
        if (!obj || at >= count || !read_ptr(arr + at * 8, &listed) || listed != obj) continue;
        uint8_t* flags = ptr<uint8_t>(obj + 0x28);
        const bool use = kGameBars + i < g_bar_count;
        *flags = use ? static_cast<uint8_t>(*flags | 2) : static_cast<uint8_t>(*flags & ~2);
    }
}

void gauges_tick() {
    if (!g_records_moved || !g_gauges_on) return;
    gauges_draw_tick();
    if (game::loading()) {
        g_failed_dialog = 0;
        return;
    }
    const uintptr_t g = g_seen_gauge;
    if (!g) return;
    const double t = static_cast<double>(GetTickCount64()) / 1000.0;
    if (t - g_gauges_checked < 0.5) return;
    g_gauges_checked = t;
    uintptr_t obj = 0, dialog = 0;
    if (vtable_of(g) != va(kGaugeVtable) || !read_ptr(g + 0x60, &obj) || vtable_of(obj) != va(kDlgObjVtable) ||
        !read_ptr(obj + 0x18, &dialog)) {
        return;
    }
    const uintptr_t dialog_vt = vtable_of(dialog);
    if (dialog_vt != va(kDialogVtable)) {
        if (dialog_vt && !g_other_dialog_told) {
            g_other_dialog_told = true;
            LOG_ERROR("[coop] Floating health bars: the HUD's bars sit in a dialog of another class (vtable %llX, "
                      "not EzMenuDialog's %llX): no more bars made", static_cast<unsigned long long>(dialog_vt),
                      static_cast<unsigned long long>(va(kDialogVtable)));
        }
        return;
    }
    if (dialog == g_failed_dialog) return;
    const int want = gauges_wanted();
    int made = 0;
    bool ok = false;
    LARGE_INTEGER t0, t1, f;
    QueryPerformanceCounter(&t0);
    __try {
        ok = make_gauges(dialog, want, &made);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    QueryPerformanceCounter(&t1);
    QueryPerformanceFrequency(&f);
    if (made > 0 || !ok) {
        if (++g_grow_lines <= 40) {
            LOG_INFO("[coop] Floating health bars: %d made in the HUD in %.1f ms (%d now, %d wanted)%s", made,
                     static_cast<double>(t1.QuadPart - t0.QuadPart) * 1000.0 / static_cast<double>(f.QuadPart),
                     g_gauges, want, ok ? "" : "; stopped: this HUD keeps the bars it has");
        }
    }
    // A HUD that failed is left as it is (a fault partway could leave half a piece behind each try).
    if (!ok) g_failed_dialog = dialog;
}

bool install_gauges() {
    uintptr_t set_prop = 0, piece_rect = 0;
    if (!bytes_match(kGaugeNew, kGaugeNewBytes, sizeof(kGaugeNewBytes)) ||
        !bytes_match(kSetDefIndex, kSetDefIndexBytes, sizeof(kSetDefIndexBytes)) ||
        !bytes_match(kInitFromDef, kInitFromDefBytes, sizeof(kInitFromDefBytes)) ||
        !bytes_match(kAlloc, kAllocBytes, sizeof(kAllocBytes)) ||
        !bytes_match(kShapeCtor, kShapeCtorBytes, sizeof(kShapeCtorBytes)) ||
        !bytes_match(kDlgObjCtor, kDlgObjCtorBytes, sizeof(kDlgObjCtorBytes)) ||
        !bytes_match(kSetPiece, kSetPieceBytes, sizeof(kSetPieceBytes)) ||
        !bytes_match(kTymeAlloc, kTymeAllocBytes, sizeof(kTymeAllocBytes)) ||
        !bytes_match(kHeapOf, kHeapOfBytes, sizeof(kHeapOfBytes)) ||
        !bytes_match(kRectAlloc, kRectAllocBytes, sizeof(kRectAllocBytes)) ||
        !bytes_match(kRectBuild, kRectBuildBytes, sizeof(kRectBuildBytes)) ||
        !bytes_match(kGaugeSetProp, kGaugeSetPropBytes, sizeof(kGaugeSetPropBytes)) ||
        !read_ptr(va(kGaugeSetPropSlot), &set_prop) || set_prop != va(kGaugeSetProp) ||
        !read_ptr(va(kPieceRectSlot), &piece_rect) || piece_rect != va(kPieceRect)) {
        return false;
    }
    uintptr_t old = 0;
    g_gauge_update = va(kGaugeUpdate);  // before the slot changes: the hook may run at once
    if (!swap_pointer(kGaugeUpdateSlot, kGaugeUpdate, reinterpret_cast<const void*>(&hk_gauge_update), &old)) {
        return false;
    }
    g_gauges_on = true;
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
                 imm_match(kSetCount) && imm_match(kSetClear) && imm_match(kMemberLimit) && imm_match(kLimitSetter) &&
                 bytes_match(kByteClear1, kByteClearBytes, sizeof(kByteClearBytes)) &&
                 bytes_match(kByteClear2, kByteClearBytes, sizeof(kByteClearBytes)) &&
                 bytes_match(kByteSet1, kByteSet1Bytes, sizeof(kByteSet1Bytes)) &&
                 bytes_match(kByteGet1, kByteGet1Bytes, sizeof(kByteGet1Bytes)) &&
                 bytes_match(kByteSet2, kByteSet2Bytes, sizeof(kByteSet2Bytes)) &&
                 bytes_match(kByteGet2, kByteGet2Bytes, sizeof(kByteGet2Bytes));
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
    // The inline bytes before any slot past five is handed out (each hook does the game's work until all are in).
    one(move_bytes(), "the records' inline bytes");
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
    g_max = g_asked;
    g_remote = g_max - 1;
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
    // Past six players the bars' records move into our array and more bars are made in the HUD (as PTDE past four).
    if (g_bars && move_records() && !install_gauges()) {
        LOG_ERROR("[coop] More players: the floating health bar's update does not match this build (seven bars)");
        g_bar_limit = kGameBars;
    }
    return true;
}

int max_players() { return g_max; }

bool bars_fed() { return g_bars; }

uintptr_t bar_chr(int slot) { return g_bars && slot >= 0 && slot < g_bar_count ? g_bar_chrs[slot] : 0; }

uintptr_t bar_record(int slot) {
    if (slot < 0 || slot >= (g_records_moved ? kMaxBars : kGameBars)) return 0;
    if (g_records_moved) return reinterpret_cast<uintptr_t>(&g_records[slot]);
    uintptr_t mm = 0;
    if (!read_ptr(va(kMenuManVar), &mm) || !mm) return 0;
    return mm + kBarRecords + static_cast<uintptr_t>(slot) * kBarRecord;  // MenuMan's own
}

int bar_slot(uintptr_t rec) {
    const uintptr_t first = bar_record(0);
    const uintptr_t n = g_records_moved ? kMaxBars : kGameBars;
    if (!first || rec < first || rec >= first + n * kBarRecord || (rec - first) % kBarRecord != 0) return -1;
    return static_cast<int>((rec - first) / kBarRecord);
}

int gauges() { return g_records_moved ? g_gauges : kGameBars; }

void show_all_bars(bool on) { g_all_bars = on ? 1 : 0; }

void want_bars(int extra) {
    g_want_extra = extra < 0 ? 0 : extra;
    g_all_bars = extra > 0 ? 1 : 0;
}

void tick() {
    // The bars' characters (bar_list, kept for bar_chr between the filler's runs) are freed by a load: none is handed
    // out until the filler lists them again. After a death reload the filler had not run for 1.5 s, and the floating
    // bar's Chameleon check (session.cpp bar_answer) read the freed characters' effects: first-chance faults in
    // world.cpp find_effect, caught (2026-12-02 Remastered test, host and guest; the same code on both games).
    if (game::loading()) g_bar_count = 0;
    clamps_tick();
    gauges_tick();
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
             g_net_heap >> 20,
             !g_bars                          ? "stay with the party's"
             : g_records_moved && g_gauges_on ? "show every other player and NPC phantom, more made in the HUD"
                                              : "show every other player, seven at most",
             partylist::widened() ? "the party list widened" : "players past the party's entries have no party entry");
}

}  // namespace coop::players
