// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// Remastered port of PTDE src/coop/rules.cpp lines 4079-8848, every public rules.h function included. While the port
// is under way rules.cpp is two translation units (rules_internal.h tells why); the leader merges them into one when
// both halves are done. Structure, names and comments follow PTDE; addresses are Remastered RVAs with the PTDE address
// next to each (`// PTDE 0x...`), and the comments say where Remastered's code differs.
#include "rules.h"
#include "rules_internal.h"

#include "deadlist.h"

#include "drops.h"
#include "farenemies.h"
#include "spectate.h"
#include "game.h"
#include "hook.h"
#include "log.h"
#include "motion.h"
#include "netrate.h"
#include "partylist.h"
#include "session.h"
#include "steam.h"
#include "summons.h"
#include "text.h"
#include "world.h"
#include "bells.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <intrin.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <map>
#include <set>
#include <unordered_map>
#include <vector>

namespace coop::rules {

using namespace detail;

namespace {

// Addresses in log lines (PTDE printed 32-bit ones with %08X).
inline unsigned long long hx(uintptr_t v) { return static_cast<unsigned long long>(v); }

// The map the local player is in. PTDE reads it from the player (game::map_id, PlayerIns+0x444); game.cpp has not
// found that field on Remastered yet (-1), and until it does the map WorldRes is in stands for it (world_map(), the
// same map but for the frames of an in-place map switch).
int world_map_now();
int here_map() {
    const int map = game::map_id();
    return map != -1 ? map : world_map_now();
}

// ---------------------------------------------------------------- a cutscene that leaves the map takes everyone
// Play Cutscene and Warp Player (EMEVD 2002[04], case 0xBC0356) plays a cutscene for one player and moves them;
// every use in PTDE names "the player" (10000) of the event, the one whose game ran it. When another player's game
// ran the event first, the network hands it on (FrpgEmkEventIns, 0xBC4000) with "the player" set to that
// player's character (type 1: 10001 + its slot) or to whatever entity that game sent (type 2), and from the
// instruction that game had reached. The Undead Asylum's crow (event 11810000) took the guest to Firelink Shrine
// and left the host behind twice: the host's game marked the Asylum as left and moved its respawn, but never
// warped (2026-10-12 and 2026-10-13 tests; the redirect below never ran on the host). So a cutscene that moves
// our own player into another map is announced: once we are there, every other player is warped after us
// (session, kCutFollow). One set off by another player's character is still turned onto ours. A warp inside the
// same map (the Seath capture, Anor Londo) moves only the player who set it off.
// Remastered: the 2002[04] case is in the 2002 handler 0x7D29A0; its instruction's entity goes through the event's
// entity resolve (0x7C9910(event+0x50, id), which also turns 10000 into the event's player, as PTDE's
// `cmp eax,2710h ; jne ; mov eax,[esi+44h]` did) and the mid-hook runs right after it: rax = the entity, r14d the
// cutscene, ebp the playback method, esi the point, bl the area and dil the block (the request's map is built from
// them at 0x7D2B62).
constexpr uintptr_t kCutWarpSite = 0x7D2B58;  // PTDE 0xBC0378: xor ecx,ecx ; mov [rsp+38h],eax
constexpr int kLocalPlayerEntity = 10000;
void (*g_cutscene_fn)(int map, int point) = nullptr;

// The request itself (0xD75190, eax = player entity, stdcall(cutscene, method, map, point, 0, 0)) first looks the
// arrival point up (0xD6C490: eax = point, edi = position out, stdcall(rotation out) -> al): a point of a map whose
// data is not loaded is not found, and then neither the cutscene nor the warp happens. The crow's arrival map is
// loaded next to the Undead Asylum only while the player stands on the Asylum's two floors that connect to it
// (m18_01 ConnectCollision h0054B1 / h0099B1 -> m10_02: the roof and the demon's arena). The guest stood there,
// so its game found the point; the host, a few steps back, did not, three tests running (2026-10-13). The
// synced event reached the host's game at the same moment as the guest's own (event sync, 0xBC4000).
// When the lookup fails for such a cutscene of our own player, the map is loaded the way a connecting floor
// loads it (WorldBlockRes +0x61, see below) and the request is made again once its point is there. The crow's
// flight (the event's first cutscene, 40 s) is still playing then, so the arrival cutscene follows it as in the
// game that set it off, and its end moves us into the map in place (0xEE21F0 -> 0xDE36E0) with the event's
// following instructions (the crow: respawn at Firelink's bonfire). If the map cannot be loaded the session
// takes us there with a loading screen once our cutscene is over (take_failed_cutscene).
// Remastered: the request is 0x48B7B0(Lua events, cutscene, method, int* map, point, 0, 0, player) and its lookup
// 0x3CF3D0(rcx FieldArea, edx point) returns the point's region (its position at +0x10), 0 when not found.
constexpr uintptr_t kPointLookupSite = 0x48B8A2;  // PTDE 0xD751D2: call 0xD6C490 in 0xD75190
constexpr uintptr_t kPointLookup = 0x3CF3D0;      // PTDE 0xD6C490
constexpr uintptr_t kCutsceneRequest = 0x48B7B0;  // PTDE 0xD75190
struct CutCheck {
    bool active = false;
    bool retry = false;  // our own request, made again once the map was loaded
    int map = -1;
    int point = -1;
    int cutscene = -1;
    int method = 0;
} g_cut_check;
struct CutFailed {
    bool pending = false;
    int map = -1;
    int point = -1;
} g_cut_failed;

// Maps load in blocks (one per map: m10_02 is area 10 block 2). FieldArea ([0x1378520], which the point lookup
// needs too) +4 = WorldRes: +0x10 the block infos (0x3C each, map id at +4), +0x7E0 the number of blocks, +0x7E4
// their WorldBlockRes (0x170 each, same order), +0x7E8 the map we are in, +0x7F0 the in-place switch target.
// Every frame WorldRes's update (0xDD9E30) marks the wanted blocks (+0x62: ours, the previous one while we are
// near it, the switch target, and the blocks whose +0x61 is set, which it clears again); 0xDDB350 adds the blocks
// a connecting floor under the player names (their group masks) and the block loads (+0x68: 0 none .. 7 in use;
// 0xDDE930), its area first. A block wanted by nobody is unloaded two frames later.
// Remastered (WorldRes update 0x3E0850): FieldArea +0x10 = WorldRes; +0x20 the block infos (0x70 each, map id at +8,
// read by 0xD7630), +0xE68 the count, +0xE70 the WorldBlockRes (0x270 each), +0xE78 our map, +0xE80 the switch
// target; WorldBlockRes +0x71 want once, +0x72 wanted, +0x78 the state (7 in use).
constexpr uintptr_t kFieldAreaVar = 0x1C7A058;  // PTDE 0x01378520
constexpr uintptr_t kFaWorldRes = 0x10;         // PTDE 0x4
constexpr uintptr_t kWrBlockInfos = 0x20;       // PTDE 0x10
constexpr uintptr_t kBlockInfoSize = 0x70;      // PTDE 0x3C
constexpr uintptr_t kBlockInfoMap = 0x8;        // PTDE 0x4
constexpr uintptr_t kWrBlockCount = 0xE68;      // PTDE 0x7E0
constexpr uintptr_t kWrBlockRes = 0xE70;        // PTDE 0x7E4
constexpr uintptr_t kWrCurrentMap = 0xE78;      // PTDE 0x7E8
constexpr uintptr_t kBlockResSize = 0x270;      // PTDE 0x170
constexpr uintptr_t kBrWantOnce = 0x71;         // PTDE 0x61
constexpr uintptr_t kBrState = 0x78;            // PTDE 0x68
constexpr uint32_t kBlockInUse = 7;

constexpr uintptr_t kFieldAreaVtable = 0x13387C8;  // PTDE 0x011910DC: set by its constructor (0x3CB3F0), which also
                                                   // fills kFieldAreaVar
uintptr_t world_res() {
    uintptr_t fa = 0, vt = 0, wr = 0;
    if (!read_ptr(va(kFieldAreaVar), &fa) || !fa || !read_ptr(fa, &vt) || vt != va(kFieldAreaVtable) ||
        !read_ptr(fa + kFaWorldRes, &wr)) {
        return 0;
    }
    return wr;
}

int world_map_now() {
    uint32_t map = 0;
    const uintptr_t wr = world_res();
    if (!wr || !read32(wr + kWrCurrentMap, &map)) return -1;
    return static_cast<int>(map);
}

// The index of `map`'s block, -1 when this world has none.
int map_block(uintptr_t wr, int map) {
    uint32_t n = 0;
    uintptr_t infos = 0;
    if (!wr || !read32(wr + kWrBlockCount, &n) || n == 0 || n > 64 || !read_ptr(wr + kWrBlockInfos, &infos) || !infos) {
        return -1;
    }
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t id = 0;
        if (read32(infos + i * kBlockInfoSize + kBlockInfoMap, &id) && static_cast<int>(id) == map) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

uintptr_t block_res(uintptr_t wr, int index) {
    uintptr_t res = 0;
    if (!wr || index < 0 || !read_ptr(wr + kWrBlockRes, &res) || !res) return 0;
    return res + static_cast<uintptr_t>(index) * kBlockResSize;
}

// Asks for the block this frame, as a connecting floor would.
void want_block(uintptr_t wr, int index) {
    const uintptr_t res = block_res(wr, index);
    if (!res) return;
    const uint8_t one = 1;
    write(res + kBrWantOnce, &one, 1);
}

int block_state(uintptr_t wr, int index) {
    uint32_t state = 0;
    const uintptr_t res = block_res(wr, index);
    if (!res || !read32(res + kBrState, &state)) return -1;
    return static_cast<int>(state);
}

// The floor a character stands on (chr+0x29C, a HitIns) if its block is loaded and in use, else 0 with the reason. The
// pointer outlives its block's unload (world.cpp's param row guard met one after a map change), so the block is
// checked every time.
// Remastered: the floor is chr+0x370 (set by 0x326B50) and a HitIns's block the signed byte at +0x1B (PTDE +0xF).
constexpr uintptr_t kChrFloor = 0x370;            // PTDE 0x29C
constexpr uintptr_t kHitBlock = 0x1B;             // PTDE 0xF
constexpr uintptr_t kHitInsVtable = 0x133C058;    // PTDE 0x01192494
constexpr uintptr_t kChrHp = 0x3E8;               // PTDE 0x2D4
uintptr_t loaded_floor(uintptr_t chr, const char** why) {
    uintptr_t hit = 0, vt = 0;
    uint32_t n = 0;
    uint8_t block = 0xFF;
    const uintptr_t wr = world_res();
    if (!read_ptr(chr + kChrFloor, &hit) || !hit) {
        *why = "no floor under them";
    } else if (!read_ptr(hit, &vt) || vt != va(kHitInsVtable) || !read8(hit + kHitBlock, &block)) {
        *why = "their floor is not a collision";
    } else if (!wr || !read32(wr + kWrBlockCount, &n) || static_cast<int8_t>(block) < 0 ||
               static_cast<uint32_t>(static_cast<int8_t>(block)) >= n) {
        *why = "their floor's block is unknown";
    } else if (block_state(wr, static_cast<int8_t>(block)) != static_cast<int>(kBlockInUse)) {
        *why = "their floor's block is not loaded here";
    } else {
        return hit;
    }
    return 0;
}

// The ground under a character, as its physics last found it: [[chr+0x28]+0x1C] (the character's physics control)
// +0x1C8, with its kind at +0x1B8 (0xEBD260 sets both from a ground contact; 0xEC3970 clears them). The character's
// update (0xE80A00) asks that object every frame (0xE68510: its vtable +8, then its material through the handle at
// +8). The game never clears the pointer when the collision is unloaded: its own characters are never where the map
// is not loaded. A co-op player's copy is: it stays in our game while we walk on and its block unloads, its physics
// finds no ground there, and the pointer it keeps is a destroyed HitIns whose vtable is the base class's, with the
// runtime's "pure virtual function call" in that slot (R6025; 2026-11-13, an invader who followed two players out of
// Blighttown: the copy of one of them, 6 s after its block went). Before that call: a HitIns of a block that is not
// in use here, an object whose slot is the pure call, or one that cannot be read, is forgotten as 0xEC3970 forgets
// it. The physics sets it again on the next ground contact.
// Remastered: [[chr+0x68]+0x28] +0x1E8, kind +0x1D8 (cleared by 0x2BAF10); the ask is 0x32FD30(rcx chr), called from
// the character's update (ChrIns vtable slot 19, 0x31FCA0), and it calls the object's vtable +0x10.
constexpr uintptr_t kGroundAskCall = 0x31FD18;  // PTDE 0xE80A75: call 0xE68510, edi = the character (here rcx)
constexpr uintptr_t kGroundAsk = 0x32FD30;      // PTDE 0xE68510
constexpr uintptr_t kPureCall = 0x10E595A;      // PTDE 0x00ABD262
constexpr uintptr_t kChrCtrl = 0x68, kCtrlPhysics = 0x28;              // PTDE 0x28 / 0x1C
constexpr uintptr_t kCtrlGround = 0x1E8, kCtrlGroundKind = 0x1D8;      // PTDE 0x1C8 / 0x1B8
constexpr uintptr_t kGroundAskSlot = 0x10;                             // PTDE 8 (the vtable's second function)
// The character's floor (kChrFloor, chr+0x370, set by 0x326B50) is the same map hit. A copy that keeps it after its
// ground is forgotten here gives a destroyed object to every reader of the floor: PlayerIns::update's param row
// (world.cpp param_row) read it 77 ms after "it was destroyed" (2026-12-02 cross-play, a PTDE guest's copy of the
// Remastered host: a handled fault). So the floor is forgotten with the ground (0, no floor until the next one, as
// param_row leaves another player's), and param_row skips it with no read. Our own floor is left, as param_row
// leaves it (PTDE the same).
volatile long g_ground_forgotten = 0;
using ChrAskFn = uintptr_t (*)(uintptr_t chr, uintptr_t rdx, uintptr_t r8, uintptr_t r9);
ChrAskFn g_ground_ask = nullptr;

// Every ground object's vtable is in the game's image. A destroyed one's first word can be anything else: 0 once its
// memory was cleared (a Remastered host, 2026-12-02 cross-play test 10: the vtable read as 0, and reading its slot
// faulted at 0x10). Such a word is not read as a vtable: the object was destroyed.
bool in_game_image(uintptr_t p) {
    static const uintptr_t size = [] {
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(image());
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(image() + dos->e_lfanew);
        return static_cast<uintptr_t>(nt->OptionalHeader.SizeOfImage);
    }();
    return p >= image() && p - image() < size;
}

void ground_guard(uintptr_t chr) {
    uintptr_t mods = 0, ctrl = 0, obj = 0, vt = 0, fn = 0;
    uint32_t n = 0;
    if (!read_ptr(chr + kChrCtrl, &mods) || !mods || !read_ptr(mods + kCtrlPhysics, &ctrl) || !ctrl ||
        !read_ptr(ctrl + kCtrlGround, &obj) || !obj) {
        return;
    }
    const char* why = nullptr;
    uint8_t block = 0xFF;
    if (!read_ptr(obj, &vt)) {
        why = "it cannot be read";
    } else if (vt == va(kHitInsVtable)) {
        const uintptr_t wr = world_res();
        if (!read8(obj + kHitBlock, &block) || !wr || !read32(wr + kWrBlockCount, &n) ||
            static_cast<int8_t>(block) < 0 || static_cast<uint32_t>(static_cast<int8_t>(block)) >= n ||
            block_state(wr, static_cast<int8_t>(block)) != static_cast<int>(kBlockInUse)) {
            why = "its block is not loaded here";
        }
    } else if (!in_game_image(vt) || !read_ptr(vt + kGroundAskSlot, &fn) || fn == va(kPureCall)) {
        why = "it was destroyed";
    }
    if (!why) return;
    const uintptr_t none = 0;
    const int32_t no_kind = -1;
    write(ctrl + kCtrlGround, &none, sizeof(none));
    write(ctrl + kCtrlGroundKind, &no_kind, sizeof(no_kind));
    uintptr_t floor = 0;
    if (chr != game::player() && read_ptr(chr + kChrFloor, &floor) && floor == obj) {
        write(chr + kChrFloor, &none, sizeof(none));
    }
    if (InterlockedIncrement(&g_ground_forgotten) <= 20) {
        LOG_INFO("[coop] Character %llX: the ground its physics last stood on (%llX, block %d) is forgotten: %s", hx(chr),
                 hx(obj), static_cast<int>(static_cast<int8_t>(block)), why);
    }
}

// PTDE's naked hk_ground_ask kept every register; on x64 the call's arguments are all the ask takes (rcx), and the
// other three argument registers are passed on as they came.
uintptr_t hk_ground_ask(uintptr_t chr, uintptr_t rdx, uintptr_t r8, uintptr_t r9) {
    ground_guard(chr);
    return g_ground_ask(chr, rdx, r8, r9);
}

bool install_ground_guard() {
    uintptr_t old = 0;
    if (!redirect_call(kGroundAskCall, kGroundAsk, reinterpret_cast<const void*>(&hk_ground_ask), &old)) return false;
    g_ground_ask = reinterpret_cast<ChrAskFn>(old);
    return true;
}

// Health our character loses to its lasting effects (poison, toxic, bleeding out, lava, a curse's drain): the
// SpEffects' change every tick (0xE72E20, eax = the character) sets the health through this one call of 0xE688E0
// (stdcall(chr, hp)). The points it takes from the local player are added up, so a reader can tell them from a hit
// (the Death Knell closes on a hit, and closed on every poison tick).
// Remastered: the tick is 0x32F480 (inside ChrIns vtable slot 28, 0x321410; Arxan splits its body, the call's bytes
// are checked), SetHP 0x322910(rcx chr, edx hp).
constexpr uintptr_t kTickHpCall = 0x32F58F;  // PTDE 0xE72EF4: call 0xE688E0
constexpr uintptr_t kTickSetHp = 0x322910;   // PTDE 0xE688E0
volatile long g_tick_loss = 0;
using SetHpFn = uintptr_t (*)(uintptr_t chr, int hp, uintptr_t r8, uintptr_t r9);
SetHpFn g_set_hp_fn = nullptr;

void note_tick_hp(uintptr_t chr, int hp) {
    if (!chr || chr != game::player()) return;
    int32_t have = 0;
    if (!read(chr + kChrHp, &have)) return;
    if (hp < 0) hp = 0;
    if (hp >= have) return;
    if (InterlockedExchangeAdd(&g_tick_loss, have - hp) == 0) {
        LOG_INFO("[coop] Our health lost to a lasting effect's tick is counted from here on (first: %d points)", have - hp);
    }
}

uintptr_t hk_tick_hp(uintptr_t chr, int hp, uintptr_t r8, uintptr_t r9) {
    note_tick_hp(chr, hp);
    return g_set_hp_fn(chr, hp, r8, r9);
}

bool install_tick_loss() {
    uintptr_t old = 0;
    if (!redirect_call(kTickHpCall, kTickSetHp, reinterpret_cast<const void*>(&hk_tick_hp), &old)) return false;
    g_set_hp_fn = reinterpret_cast<SetHpFn>(old);
    return true;
}

// The floor under a character, found as the game finds the local player's when it has none (0xDE8280): a shape cast
// in the physics world ([0x137D5DC]+0x14, filter 0x28) from 0.5 m above its physics position straight down for 0.5 m
// into an hkpAllCdPointCollector, the contacts sorted (0x7E0FA0), and the first whose body's owner belongs to a
// HitIns. Another player's character in a block our game loaded for the spectating view never touched that block's
// collision and so never had a floor there (2026-11-04: their map loaded in 0.3 s, and "no floor under them" all
// along): the view finds it this way (1.5.0).
// Remastered (the finder 0x3CEC40): the world is [0x1C74870]+0x28; the cast 0x2B1490(world, collector, filter, &start,
// &dir, float length) -> al; the collector's contacts are read with the game's own accessors, as the finder reads them
// (0x2B1600 the count, 0x2B1610 a contact's body, 0x2B1840 the body's owner: +8 word 0 and +0x10 the HitIns); the
// start is the character's position (0x321B70) + 0.5 m. The collector is freed inline there (0x3CEDE7): its buffer goes
// back to the allocator 0x8E00E0 when it grew out of the eight inline contacts.
constexpr uintptr_t kPhysWorldVar = 0x1C74870;        // PTDE 0x0137D5DC
constexpr uintptr_t kPhysWorld = 0x28;                // PTDE 0x14
constexpr uintptr_t kShapeCast = 0x2B1490;            // PTDE 0x00ECC030
constexpr uintptr_t kCollectorSort = 0x879890;        // PTDE 0x007E0FA0
constexpr uintptr_t kCollectorCount = 0x2B1600;       // PTDE: the collector's +0x14 read in place
constexpr uintptr_t kCollectorBody = 0x2B1610;        // PTDE: hkpRootCdPoint +0x20..+0x28 read in place
constexpr uintptr_t kBodyOwner = 0x2B1840;            // PTDE: the collidable's +0x10 / +0x18 read in place
constexpr uintptr_t kHeapAllocator = 0x8E00E0;        // PTDE 0x00456AA0 (the free, inlined here)
constexpr uintptr_t kAllCdPointCollectorVt = 0x12F4580;  // PTDE 0x01126630
constexpr uintptr_t kChrPosition = 0x321B70;          // (chr, float* out) -> out; PTDE read [[chr+0x28]+0x1C]+0x10
constexpr uintptr_t kSetFloorFn = 0x326B50;           // PTDE 0x00E6E580: (rcx chr, rdx floor)

struct alignas(16) CastCollector {
    uintptr_t vt;
    float early_out;
    uint32_t pad;
    uintptr_t data;      // the contacts (0x40 each)
    int32_t size;
    uint32_t cap;        // 0x80000008: eight inline, not to be freed
    uint8_t inline_hits[8 * 0x40];
};
static_assert(sizeof(CastCollector) == 0x220, "hkpAllCdPointCollector as 0x3CEC40 lays it out");
alignas(16) CastCollector g_cast;
alignas(16) float g_cast_start[4];
alignas(16) float g_cast_dir[4] = {0.0f, -1.0f, 0.0f, 0.0f};

using ShapeCastFn = bool (*)(uintptr_t world, CastCollector* coll, int filter, const float* start, const float* dir,
                             float length);
using CollectorFn = uintptr_t (*)(CastCollector* coll);
using CollectorBodyFn = uintptr_t (*)(uintptr_t world, CastCollector* coll, int i, const float* start, const float* dir,
                                      void*, void*, void*, void*);
using BodyOwnerFn = uintptr_t (*)(uintptr_t body);
using AllocatorFn = uintptr_t (*)();
using AllocatorFreeFn = void (*)(uintptr_t alloc, uintptr_t buf, uint32_t bytes);
using ChrPositionFn = float* (*)(uintptr_t chr, float* out);

uintptr_t cast_hit_floor(uintptr_t world, int i) {
    const uintptr_t body = reinterpret_cast<CollectorBodyFn>(va(kCollectorBody))(world, &g_cast, i, g_cast_start,
                                                                                    g_cast_dir, nullptr, nullptr,
                                                                                    nullptr, nullptr);
    if (!body) return 0;
    const uintptr_t ud = reinterpret_cast<BodyOwnerFn>(va(kBodyOwner))(body);
    uint16_t kind = 0xFFFF;
    uintptr_t hit = 0;
    if (!ud || !read(ud + 8, &kind) || kind != 0 || !read_ptr(ud + 0x10, &hit)) return 0;
    return hit;
}

// The cast from g_cast_start (0.5 m above the point already): the floor it finds, 0 none.
uintptr_t floor_cast_from_start() {
    uintptr_t pw = 0, world = 0;
    if (!read_ptr(va(kPhysWorldVar), &pw) || !pw || !read_ptr(pw + kPhysWorld, &world) || !world) return 0;
    uintptr_t found = 0;
    __try {
        std::memset(&g_cast, 0, sizeof(g_cast));
        g_cast.vt = va(kAllCdPointCollectorVt);
        g_cast.early_out = 3.402823e38f;
        g_cast.data = reinterpret_cast<uintptr_t>(g_cast.inline_hits);
        g_cast.cap = 0x80000008;
        if (reinterpret_cast<ShapeCastFn>(va(kShapeCast))(world, &g_cast, 0x28, g_cast_start, g_cast_dir, 0.5f)) {
            reinterpret_cast<CollectorFn>(va(kCollectorSort))(&g_cast);
            const int n = static_cast<int>(reinterpret_cast<CollectorFn>(va(kCollectorCount))(&g_cast));
            for (int i = 0; i < n && i < 64 && !found; ++i) found = cast_hit_floor(world, i);
        }
        // The free, as 0x3CEDE7 does it: a buffer the collector grew into goes back to the allocator.
        g_cast.vt = va(kAllCdPointCollectorVt);
        const uintptr_t alloc = reinterpret_cast<AllocatorFn>(va(kHeapAllocator))();
        g_cast.size = 0;
        if (static_cast<int32_t>(g_cast.cap) >= 0 && alloc) {
            uintptr_t avt = 0, free_fn = 0;
            if (read_ptr(alloc, &avt) && read_ptr(avt + 0x20, &free_fn) && free_fn) {
                reinterpret_cast<AllocatorFreeFn>(free_fn)(alloc, g_cast.data, (g_cast.cap & 0x3FFFFFFF) << 6);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    return found;
}

// From a character's physics position (its fourth word as the game's own cast takes it).
uintptr_t floor_cast(uintptr_t chr) {
    alignas(16) float pos[4] = {};
    __try {
        const float* p = reinterpret_cast<ChrPositionFn>(va(kChrPosition))(chr, pos);
        std::memcpy(g_cast_start, p, 16);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    g_cast_start[1] += 0.5f;
    return floor_cast_from_start();
}

// Every block's collisions (HitIns, 0x84 bytes each, built in place by 0xDD64F0 from the map file's collision parts in
// their order): the collision manager [0x137D6B8] +0x24 holds one 0x68-byte entry per block, in WorldRes's order (the
// draw and streaming masks are written to it by block index, 0xDE2C60 and 0xDE7C30), with the count at +0x3C and the
// collisions at +0x40 (0xDD2EE0, 0xDD3EB0). The HitIns are there for as long as their block is in use, whether or
// not their shapes are in the physics world (+0x50/+0x68), and their +0xF is that block.
// Remastered (WorldHitManImp, vtable 0x133CDC0): [0x1C7A0B0] +0x30 the entries (0x98 each; +0x28 is a count, the
// game's own loop at 0x3CC240 reads [man+0x30] and steps 0x98), count +0x48, collisions
// +0x50; HitIns are 0xC8 bytes, their block at +0x1B.
constexpr uintptr_t kHitManVar = 0x1C7A0B0;  // PTDE 0x0137D6B8
constexpr uintptr_t kHitManBlocks = 0x30;    // PTDE 0x24
constexpr uintptr_t kHitBlockSize = 0x98;    // PTDE 0x68
constexpr uintptr_t kHitBlockCount = 0x48;   // PTDE 0x3C
constexpr uintptr_t kHitBlockArray = 0x50;   // PTDE 0x40
constexpr uintptr_t kHitInsSize = 0xC8;      // PTDE 0x84

// The block's collisions (array, count), false when the block is not in use here.
bool block_hits(int block, uintptr_t* array, uint32_t* count) {
    const uintptr_t wr = world_res();
    uint32_t n = 0;
    uintptr_t man = 0, blocks = 0;
    if (block < 0 || !wr || !read32(wr + kWrBlockCount, &n) || static_cast<uint32_t>(block) >= n ||
        block_state(wr, block) != static_cast<int>(kBlockInUse) || !read_ptr(va(kHitManVar), &man) || !man ||
        !read_ptr(man + kHitManBlocks, &blocks) || !blocks) {
        return false;
    }
    const uintptr_t entry = blocks + static_cast<uintptr_t>(block) * kHitBlockSize;
    return read32(entry + kHitBlockCount, count) && read_ptr(entry + kHitBlockArray, array) && *array &&
           *count > 0 && *count < 100000;
}

// A collision (HitIns) of a block in use here, else why not.
const char* floor_in_use(uintptr_t hit) {
    uintptr_t vt = 0;
    uint32_t n = 0;
    uint8_t block = 0xFF;
    const uintptr_t wr = world_res();
    if (!read_ptr(hit, &vt) || vt != va(kHitInsVtable) || !read8(hit + kHitBlock, &block)) return "it is no collision";
    if (!wr || !read32(wr + kWrBlockCount, &n) || static_cast<int8_t>(block) < 0 ||
        static_cast<uint32_t>(static_cast<int8_t>(block)) >= n ||
        block_state(wr, static_cast<int8_t>(block)) != static_cast<int>(kBlockInUse)) {
        return "its block is not in use here";
    }
    return nullptr;
}

// 0xD6C490 as the request calls it. Remastered: 0x3CF3D0(FieldArea, point) -> the point's region, 0 none.
using PointLookupFn = uintptr_t (*)(uintptr_t fa, int point, uintptr_t r8, uintptr_t r9);
uintptr_t g_point_lookup = 0;  // the original's address (redirect_call's old target; the function itself before that)
bool point_found(int point) {
    uintptr_t fa = 0, region = 0;
    if (!read_ptr(va(kFieldAreaVar), &fa) || !fa) return false;
    __try {
        region = reinterpret_cast<PointLookupFn>(g_point_lookup ? g_point_lookup : va(kPointLookup))(fa, point, 0, 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        region = 0;
    }
    return region != 0;
}

// 0xD75190 for our own player (the event's Play Cutscene and Warp Player). Remastered: 0x48B7B0(Lua events,
// cutscene, method, &map, point, 0, 0, player).
using CutsceneRequestFn = void (*)(uintptr_t lua, int cutscene, int method, const int* map, int point, int, int,
                                   int player);
void request_cutscene(int cutscene, int method, int map, int point) {
    uintptr_t lua = 0;
    if (!read_ptr(va(game::kLuaEventsVar), &lua) || !lua) {
        LOG_ERROR("[coop] The cutscene request for map %08X failed (no event system)", map);
        return;
    }
    __try {
        reinterpret_cast<CutsceneRequestFn>(va(kCutsceneRequest))(lua, cutscene, method, &map, point, 0, 0,
                                                                  kLocalPlayerEntity);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LOG_ERROR("[coop] The cutscene request for map %08X failed", map);
    }
}

// The cutscene manager ([0x1378490]) keeps up to four cutscenes from +0x28, 0x18 bytes each (0xEE1950): the first
// word is the task while one is queued or playing.
// Remastered: [0x1C71970] +0x40, 0x28 bytes each (filled by 0x28DE50), the task a pointer.
constexpr uintptr_t kCutsceneManVar = 0x1C71970;  // PTDE 0x01378490
constexpr uintptr_t kCutsceneSlots = 0x40;        // PTDE 0x28
constexpr uintptr_t kCutsceneSlotSize = 0x28;     // PTDE 0x18
bool cutscenes_idle() {
    uintptr_t man = 0;
    if (!read_ptr(va(kCutsceneManVar), &man) || !man) return true;
    for (int i = 0; i < 4; ++i) {
        uintptr_t task = 0;
        if (!read_ptr(man + kCutsceneSlots + i * kCutsceneSlotSize, &task) || task) return false;
    }
    return true;
}

// A cutscene of ours whose map is being loaded.
struct CutWait {
    bool active = false;
    bool issued = false;  // the request was made again with the map there
    int cutscene = -1;
    int method = 0;
    int map = -1;
    int point = -1;
    int block = -1;
    double since = 0;
    double issued_at = 0;
    double idle_since = 0;
    int last_state = -2;
} g_cut_wait;

// The block is asked for right before each WorldRes update (0xDD9E30: eax = WorldRes, stdcall(float dt)), from
// its two callers, the field update 0xDE85D0 and the map load's 0xDE8970: a block that misses one update while it
// loads goes back to "not loaded" (0xDDE930 states 1, 2 and 6), and the co-op tick runs with Steam's callbacks,
// not with the game's frames.
// Remastered: 0x3E0850(rcx WorldRes, xmm1 dt), called from the field update 0x3CBB50 and the map load 0x3CBAE0.
constexpr uintptr_t kWorldResUpdate = 0x3E0850;                                // PTDE 0x00DD9E30
constexpr uintptr_t kWorldResUpdateSites[2] = {0x3CBC40, 0x3CBB04};            // PTDE 0x00DE86C3, 0x00DE89A6
using WorldResUpdateFn = uintptr_t (*)(uintptr_t wr, float dt);
WorldResUpdateFn g_world_res_update = nullptr;

// The spectating view's block (view_map): the block a followed teammate stands in, wanted on every update while the
// view asks for it, as a floor under them that connects to it would (1.5.0). `ours` when it was not in use when the
// view first asked: it is loaded for the view alone (the Death Knell then goes there by a load, not by a warp).
// g_view_loaded remembers every block the view loaded for itself until the block is let go or we stand in it: a
// teammate on a map boundary reported the Undead Burg for a moment and Firelink again, the view asked anew for
// Firelink, found it "in use" (its own doing) and took it for ours; the Death Knell then warped onto a floor there
// whose collision was not loaded, and the player fell 53 m to their death (2026-11-04, 21:00:44).
// A block's bit is set from the view's first ask until the block has left "in use" (seen in use, then not), and
// also kept while the view still wants it before it arrives; it goes when our own floor is in that block, or when the
// session ends. It is kept every frame with WorldRes's update (Grok e33ae84d: it was dropped in the same call that set
// it, as a block being loaded is not in use yet, so no block the view loaded counted as the view's).
uint64_t g_view_loaded = 0;   // bit per block index
uint64_t g_view_arrived = 0;  // of those, the blocks seen in use since
void view_loaded_tick(uintptr_t wr);
struct ViewWant {
    int map = -1;
    int block = -1;
    bool ours = false;
    double since = 0;
    double asked = 0;  // the view's last call (it lets go after kViewWantLapse without one)
    int last_state = -2;
} g_view_want;
constexpr double kViewWantLapse = 1.0;

void before_world_res_update(uintptr_t wr) {
    if (g_cut_wait.active && g_cut_wait.block >= 0) want_block(wr, g_cut_wait.block);
    if (g_view_want.block >= 0) {
        if (seconds() - g_view_want.asked > kViewWantLapse) {
            g_view_want = ViewWant{};
        } else {
            want_block(wr, g_view_want.block);
        }
    }
    view_loaded_tick(wr);
}

uintptr_t hk_world_res_update(uintptr_t wr, float dt) {
    before_world_res_update(wr);
    return g_world_res_update(wr, dt);
}

void give_up_cutscene(const char* why) {
    LOG_INFO("[coop] Our cutscene into map %08X cannot take us (%s): the session takes us there instead", g_cut_wait.map,
             why);
    g_cut_failed.pending = true;
    g_cut_failed.map = g_cut_wait.map;
    g_cut_failed.point = g_cut_wait.point;
    g_cut_wait.active = false;
}

void start_cut_wait(int map, int point, int cutscene, int method) {
    const uintptr_t wr = world_res();
    const int block = map_block(wr, map);
    g_cut_wait = CutWait{};
    g_cut_wait.active = true;
    g_cut_wait.cutscene = cutscene;
    g_cut_wait.method = method;
    g_cut_wait.map = map;
    g_cut_wait.point = point;
    g_cut_wait.block = block;
    g_cut_wait.since = seconds();
    if (block < 0) {
        give_up_cutscene("its map is not one this world can load from here");
        return;
    }
    LOG_INFO("[coop] The cutscene's arrival point %d is not loaded in our game: loading map %08X (block %d, state %d) "
             "to play our cutscene %d there", point, map, block, block_state(wr, block), cutscene);
}

// Per frame, game thread.
void cut_wait_tick() {
    if (!g_cut_wait.active) return;
    if (!g_state.active || g_state.invader || !game::in_game() || game::loading()) {
        LOG_INFO("[coop] Waiting for map %08X stopped (the session or the map changed)", g_cut_wait.map);
        g_cut_wait.active = false;
        return;
    }
    const double now = seconds();
    const uintptr_t wr = world_res();
    uint32_t current = 0;
    if (wr && read32(wr + kWrCurrentMap, &current) && static_cast<int>(current) == g_cut_wait.map) {
        LOG_INFO("[coop] Our cutscene took us into map %08X (%.1f s after it started)", g_cut_wait.map,
                 now - g_cut_wait.since);
        g_cut_wait.active = false;
        return;
    }
    const uintptr_t me = game::player();
    int32_t hp = 0;
    if (!me || !read(me + kChrHp, &hp) || hp <= 0) {
        LOG_INFO("[coop] Waiting for map %08X stopped: we died", g_cut_wait.map);
        g_cut_wait.active = false;
        return;
    }
    const int block = map_block(wr, g_cut_wait.map);
    if (block < 0) {
        give_up_cutscene("its map left this world's list");
        return;
    }
    g_cut_wait.block = block;
    want_block(wr, block);
    const int state = block_state(wr, block);
    if (state != g_cut_wait.last_state) {
        LOG_INFO("[coop] Map %08X: block state %d (%.1f s)", g_cut_wait.map, state, now - g_cut_wait.since);
        g_cut_wait.last_state = state;
    }
    if (!g_cut_wait.issued) {
        if (state == static_cast<int>(kBlockInUse) && point_found(g_cut_wait.point)) {
            g_cut_check = CutCheck{true, true, g_cut_wait.map, g_cut_wait.point, g_cut_wait.cutscene, g_cut_wait.method};
            request_cutscene(g_cut_wait.cutscene, g_cut_wait.method, g_cut_wait.map, g_cut_wait.point);
            g_cut_check.active = false;
            g_cut_wait.issued = true;
            g_cut_wait.issued_at = now;
        } else if (now - g_cut_wait.since > 90.0) {
            give_up_cutscene("its map did not load in 90 s");
        }
        return;
    }
    // Issued: the map stays wanted until the cutscene's end moves us there.
    if (!cutscenes_idle()) {
        g_cut_wait.idle_since = 0;
        return;
    }
    if (g_cut_wait.idle_since == 0) g_cut_wait.idle_since = now;
    if (now - g_cut_wait.issued_at > 2.0 && now - g_cut_wait.idle_since > 3.0) {
        give_up_cutscene("the cutscene ended without moving us");
    }
}

void note_point_lookup(int point, int ok) {
    if (!g_cut_check.active) return;
    g_cut_check.active = false;
    if (point != g_cut_check.point) return;
    if (g_cut_check.retry) {
        LOG_INFO("[coop] Map %08X is loaded now (%.1f s): our cutscene %d into it %s", g_cut_check.map,
                 seconds() - g_cut_wait.since, g_cut_check.cutscene, ok ? "is on" : "still found no arrival point");
        if (!ok) give_up_cutscene("its arrival point is missing");
        return;
    }
    if (ok) {
        LOG_INFO("[coop] The cutscene's arrival point %d is loaded here: the game takes us to map %08X", point,
                 g_cut_check.map);
        return;
    }
    start_cut_wait(g_cut_check.map, point, g_cut_check.cutscene, g_cut_check.method);
}

// PTDE: eax = point, edi = position out, [esp+4] = rotation out; ret 4, al = found. Remastered: (rcx FieldArea,
// edx point) -> the region, 0 none; the request reads the position from it.
uintptr_t hk_point_lookup(uintptr_t fa, int point, uintptr_t r8, uintptr_t r9) {
    const uintptr_t region = reinterpret_cast<PointLookupFn>(g_point_lookup)(fa, point, r8, r9);
    note_point_lookup(point, region != 0 ? 1 : 0);
    return region;
}

int cut_warp_target(int entity, int area, int block, int point, int method, int cutscene) {
    if (!seamless_rules()) return entity;
    const int dest = (area << 24) | (block << 16);
    const int here = here_map();
    if (here == -1 || (static_cast<uint32_t>(here) & 0xFFFF0000u) == static_cast<uint32_t>(dest)) return entity;
    if (entity < kLocalPlayerEntity || entity > kLocalPlayerEntity + 10) {
        LOG_INFO("[coop] Cutscene into map %08X for entity %d is left to the game", dest, entity);
        return entity;
    }
    if (entity == kLocalPlayerEntity) {
        LOG_INFO("[coop] Cutscene %d takes us to map %08X (point %d): the others follow once we are there", cutscene,
                 dest, point);
    } else {
        LOG_INFO("[coop] Cutscene %d into map %08X set off by another player (entity %d): it takes us along", cutscene,
                 dest, entity);
    }
    if (g_cut_wait.active && g_cut_wait.map == dest) {
        // The same cutscene again (an event instance per player): the one we wait with stays.
        return kLocalPlayerEntity;
    }
    g_cut_check = CutCheck{true, false, dest, point, cutscene, method};  // its point lookup comes next
    if (g_cutscene_fn) g_cutscene_fn(dest, point);
    return kLocalPlayerEntity;
}

// PTDE: eax = the instruction's player entity, edx = its point entity, edi = the cutscene, ebp = the playback method;
// the area and block bytes at the caller's [esp+0Eh] / [esp+0Fh]. Remastered: rax = the resolved entity, esi the point,
// r14d the cutscene, ebp the method, bl the area, dil the block; eax goes on to the request as its player.
void hk_cut_warp(Regs& r) {
    const int entity = static_cast<int>(static_cast<uint32_t>(r.rax));
    const int to = cut_warp_target(entity, static_cast<int>(r.rbx & 0xFF), static_cast<int>(r.rdi & 0xFF),
                                   static_cast<int>(static_cast<uint32_t>(r.rsi)), static_cast<int>(static_cast<uint32_t>(r.rbp)),
                                   static_cast<int>(static_cast<uint32_t>(r.r14)));
    if (to != entity) r.rax = static_cast<uint32_t>(to);
}

bool install_cut_warp() {
    static const uint8_t k[6] = {0x33, 0xC9, 0x89, 0x44, 0x24, 0x38};
    return mid_hook(kCutWarpSite, k, sizeof(k), &hk_cut_warp);
}

// ---------------------------------------------------------------- Black Separation Crystal
// Using it (goods 103) puts SpEffect 7 on the player; the player's update (0xE512A0) sees the effect's separation
// flag and, for the local player, either runs the Lua OnLeaveMagic (a summoned player goes home: 0xE5136A, eax =
// Lua event system) or opens the host's "send phantoms home" menu (0xE51371, 0xC2B4D0: MenuMan+0xBC = 1 when
// white phantoms are present, else 5). Neither fits a seamless session: guests keep their own body (the menu finds
// no phantom) and the Lua leave is skipped by the session guard, which left a box on screen. In a seamless
// session the crystal is the session's own leave instead: a guest or an invader goes home, the host closes their
// world. But with a white NPC phantom summoned (whoever summoned it) the host's crystal is the game's own menu
// again: it lists the loaded white phantoms of the party (0xC3F0B0: up to two, character type 1, so never a co-op
// guest), and "send home" is 0xEA2E90 (the notice, the party leave, packet 49 to every other game). A guest's
// crystal never manages them. Outside a session (the Lautrec invasion in Anor Londo too) the crystal is the game's.
// Remastered: the two calls sit next to each other in the player's update (Arxan-split; the bytes of both calls are
// checked): 0x486230(rcx Lua events) and the menu's 0x71C720 (an Arxan jump into 0x6EF560; its arguments are passed
// on as they came).
constexpr uintptr_t kSepGuestSite = 0x361B5B;  // PTDE 0x00E5136A
constexpr uintptr_t kSepGuestOrig = 0x486230;  // PTDE 0x00D78290: (Lua event system) calls OnLeaveMagic
constexpr uintptr_t kSepHostSite = 0x361B62;   // PTDE 0x00E51371
constexpr uintptr_t kSepHostOrig = 0x71C720;   // PTDE 0x00C2B4D0
void (*g_separation_fn)(bool host) = nullptr;
using PassFn = uintptr_t (*)(uintptr_t rcx, uintptr_t rdx, uintptr_t r8, uintptr_t r9);
PassFn g_sep_guest_orig = nullptr;
PassFn g_sep_host_orig = nullptr;

bool separation_handled(bool host) {
    if (!seamless_rules() || !g_separation_fn) return false;
    if (host ? !g_state.host : !g_state.guest) return false;
    if (host && g_state.invader_present) return false;  // the game's own rules while an invader is here
    if (host && summons::white_summoned()) {
        LOG_INFO("[coop] Black Separation Crystal: the game's own phantom menu (an NPC phantom is summoned)");
        return false;
    }
    LOG_INFO("[coop] Black Separation Crystal: %s", host ? "the host closes the world" : "a guest goes home");
    g_separation_fn(host);
    return true;
}

uintptr_t hk_separation_guest(uintptr_t rcx, uintptr_t rdx, uintptr_t r8, uintptr_t r9) {
    if (separation_handled(false)) return 0;
    return g_sep_guest_orig(rcx, rdx, r8, r9);
}

uintptr_t hk_separation_host(uintptr_t rcx, uintptr_t rdx, uintptr_t r8, uintptr_t r9) {
    if (separation_handled(true)) return 0;
    return g_sep_host_orig(rcx, rdx, r8, r9);
}

// ---------------------------------------------------------------- per-player treasure
// A guest pickup ORs the item's event-flag bit in the item manager (0xDC76F0) and never calls the flag setter,
// so the host is not told. Treasure flags are group 5, which the visited world's store does not have: the bit
// went nowhere and the item was back on the next load. hk_flag_store now keeps a co-op guest's group 5 in their
// own world, which makes the bookkeeping below a second line of defence. Doors use the same object-flag class
// as chests, so this does not hook those getters: only item-list flags are treated as treasure.
//
// A flag seen on an item is remembered. While the guest's own-world copy of it is on, get_flag reports it on
// (events leave the treasure alone) and the spawned item is disabled locally. The host's copy is untouched.
// Remastered (MapItemManImpl, vtable 0x133EA10): an item is its own list node, +0 the next, +0x20 its handle (PTDE
// +0x10), +0x28 its event flag (PTDE +0x18); the lists are 0x10 apart. The remove sets the flag through the flag setter
// (0x4F5780) and calls Lua besides.
constexpr uintptr_t kItemManVar = 0x1C7A0C8;  // PTDE 0x0137D6BC
constexpr uintptr_t kItemLookup = 0x3F8600;   // PTDE 0x00DC4AE0: (manager, handle) -> item
constexpr uintptr_t kItemEnable = 0x3FB510;   // PTDE 0x00DC6490: (manager, handle, enable)
constexpr uintptr_t kItemRemove = 0x3FDB30;   // PTDE 0x00DC76F0: (manager, handle, setFlag)
constexpr uintptr_t kGetFlag = 0x4F23D0;      // PTDE 0x00D38C40: (EventFlagMan, id, 0) -> al
constexpr uintptr_t kItemLists[] = {0x20, 0x30, 0x40, 0x50};  // PTDE 0x1C, 0x24, 0x2C, 0x34
constexpr uintptr_t kItemHandle = 0x20;       // PTDE 0x10
constexpr uintptr_t kItemFlag = 0x28;         // PTDE 0x18
// The bonfire talk (t<map>0<nn>.esd) builds its menu with AddTalkListData(row, text, flag): a row is only added
// when its flag is on. Level Up, Kindle and Reverse Hollowing need 11810000 (the Undead Asylum left behind),
// Reinforce Weapon / Armor and Repair need 250 / 251 / 252, Attune Magic 719 and the Bottomless Box 258; Kindle
// past the second level asks f15(257) (Rite of Kindling). They belong to the character: a guest's active store
// is the host's world, which never has the guest's progress, so those rows were missing or followed the host.
// Read by the talk scripts (and only there, so the world's own events in the host's world keep the host's
// state), a guest gets their own world's value of these. The two talk reads of the flag getter:
// Remastered: both go through the getter's wrapper 0x4F57A0 (it loads the EventFlagMan and jumps into 0x4F23D0), so the
// return address at the getter is still the talk site's. AddTalkListData reads a second flag in Remastered (0x4DC4BD: a
// pseudo-flag 69696969 that stands for 11810000); it is a row's flag too (D61).
constexpr uintptr_t kRetTalkRow = 0x4DC4DF;    // PTDE 0x00FCF7D6: AddTalkListData (talk command 1:19), row flag
constexpr uintptr_t kRetTalkRow2 = 0x4DC4C2;   // Remastered only: AddTalkListData's other read (D61)
constexpr uintptr_t kRetTalkFlag = 0x4D9159;   // PTDE 0x00D4966C: GetEventFlag (talk function 15)
constexpr int kCharacterFlags[] = {11810000, 250, 251, 252, 257, 258, 719};

bool character_flag(int id) {
    for (int f : kCharacterFlags) {
        if (f == id) return true;
    }
    return false;
}

using GetFlagFn = uintptr_t (*)(uintptr_t efm, int id, uintptr_t r8);
using ItemRemoveFn = uintptr_t (*)(uintptr_t manager, uint32_t handle, uintptr_t set_flag, uintptr_t r9);
GetFlagFn g_getflag_orig = nullptr;
ItemRemoveFn g_remove_orig = nullptr;
std::set<int> g_item_flags;
std::set<int> g_owned_flags;  // own-world bit is on; cached so get_flag does not re-enter every check
std::set<uint32_t> g_hidden_items;

}  // namespace

void detail::clear_guest_item_handles() { g_hidden_items.clear(); }

namespace {

using ItemLookupFn = uintptr_t (*)(uintptr_t manager, uint32_t handle);
using ItemEnableFn = void (*)(uintptr_t manager, uint32_t handle, bool enable);

uintptr_t lookup_item(uintptr_t manager, uint32_t handle) {
    if (!manager || !handle) return 0;
    uintptr_t item = 0;
    __try {
        item = reinterpret_cast<ItemLookupFn>(va(kItemLookup))(manager, handle);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    return item;
}

bool disable_item(uintptr_t manager, uint32_t handle) {
    __try {
        reinterpret_cast<ItemEnableFn>(va(kItemEnable))(manager, handle, false);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

// This thread is reading its own world's flags (own_flag).
bool in_own_flag() { return g_own_read_thread == static_cast<LONG>(GetCurrentThreadId()); }

// Own-world bit, through the get_flag trampoline. game::flag() would re-enter the hook. False when it could
// not be read. The store is taken for this thread only (hk_flag_store): switching the active store (+0x10C), as
// this did until 2.0.1, turned every other thread's flag read or write in that moment to our own world, and the talk
// scripts read talk_flag()s in every frame. A thread that comes while another one reads waits for it (one getter
// call): giving up, as until 2.0.1, answered with the host's world's bit instead, and a treasure the guest had
// taken at home could come back for the loading thread's check.
bool own_flag(int id, bool* out) {
    const uintptr_t efm = game::event_flag_man();
    if (!efm || !g_getflag_orig || id < 0 || in_own_flag()) return false;
    const LONG me = static_cast<LONG>(GetCurrentThreadId());
    for (int spins = 0; InterlockedCompareExchange(&g_own_read_thread, me, 0) != 0; ++spins) {
        if (spins < 64) {
            YieldProcessor();
        } else {
            SwitchToThread();  // the reader was preempted
        }
    }
    uint8_t on = 0;
    bool read = true;
    __try {
        on = static_cast<uint8_t>(g_getflag_orig(efm, id, 0));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        read = false;
    }
    InterlockedExchange(&g_own_read_thread, 0);
    if (read) *out = on != 0;
    return read;
}

bool own_flag_on(int id) {
    bool on = false;
    return own_flag(id, &on) && on;
}

bool guest_owns_flag(int id) {
    if (id < 0 || in_own_flag()) return false;
    if (g_owned_flags.count(id)) return true;
    if (!g_item_flags.count(id) || !own_flag_on(id)) return false;
    g_owned_flags.insert(id);
    return true;
}

// The getter's answer: 0 the game's own (active store), 1 on, 2 off. The bonfire menu's warp rows for every
// player (travel_closed); for a co-op guest also the warp list, which offers the bonfires of the host's world (a
// guest's own rests there are not places the host's game travels to), and the guest's own flags below.
int guest_flag_answer(uintptr_t ret, int id) {
    const bool talk_row = ret == va(kRetTalkRow) || ret == va(kRetTalkRow2);
    const bool talk_read = talk_row || ret == va(kRetTalkFlag);
    if (talk_row && (id == kFlagLordvessel || id == kFlagWarpSpot) && travel_closed(id)) return 2;
    if (!g_state.guest || g_state.invader) return 0;
    if ((ret == va(kRetWarpList) || ret == va(kRetWarpCount)) && g_host_world_known && seamless_rules()) {
        const int i = warp_index_of_flag(id);
        if (i >= 0) return (g_host_warps >> i) & 1 ? 1 : 2;
    }
    if (talk_read && character_flag(id) && seamless_rules()) {
        bool on = false;
        if (!own_flag(id, &on)) return 0;
        static std::set<int> reported;
        if (reported.insert(id * 2 + (on ? 1 : 0)).second && reported.size() <= 40) {
            LOG_INFO("[coop] Bonfire menu: flag %d is %s in our own world (%s)", id, on ? "on" : "off",
                     talk_row ? "menu row" : "talk check");
        }
        return on ? 1 : 2;
    }
    // The talk scripts' own flags (talk_flag): the guest's own world's, as its conversation flags.
    if (talk_read && talk_flag(id) && seamless_rules()) {
        bool on = false;
        if (!own_flag(id, &on)) return 0;
        static std::set<int> reported;
        if (reported.size() < 40 && reported.insert(id * 2 + (on ? 1 : 0)).second) {
            LOG_INFO("[coop] Talk: flag %d is %s in our own world (an NPC's memory of our talks; our copy of the "
                     "host's world has it %s)", id, on ? "on" : "off", game::flag(id) ? "on" : "off");
        }
        return on ? 1 : 2;
    }
    return guest_owns_flag(id) ? 1 : 0;
}

// PTDE's naked hk_get_flag read the caller's return address from the stack; the detour here is the getter itself,
// entered by a jump, so _ReturnAddress() is the caller's.
uintptr_t hk_get_flag(uintptr_t efm, int id, uintptr_t r8) {
    const int answer = guest_flag_answer(reinterpret_cast<uintptr_t>(_ReturnAddress()), id);
    if (answer == 1) return 1;
    if (answer == 2) return 0;
    return g_getflag_orig(efm, id, r8);
}

void remember_item_flag(int id) {
    if (id < 0) return;
    g_item_flags.insert(id);
}

void note_guest_pickup(uintptr_t manager, uint32_t handle) {
    if (!g_state.guest || g_state.invader) return;
    const uintptr_t item = lookup_item(manager, handle);
    if (!item) return;
    uint32_t flag = 0;
    if (!read32(item + kItemFlag, &flag) || (flag & 0x80000000u)) return;
    const int id = static_cast<int>(flag);
    remember_item_flag(id);
    ++g_flag_quiet;
    game::set_own_world_flag(id, true);
    --g_flag_quiet;
    g_owned_flags.insert(id);
    static int lines = 0;
    if (++lines <= 40) {
        LOG_INFO("[coop] Guest took item flag %d; it stays taken for them, the host keeps theirs", id);
    }
}

uintptr_t hk_item_remove(uintptr_t manager, uint32_t handle, uintptr_t set_flag, uintptr_t r9) {
    note_guest_pickup(manager, handle);
    return g_remove_orig(manager, handle, set_flag, r9);
}

void hide_owned_items() {
    if (!g_state.guest || g_state.invader || game::loading() || !g_getflag_orig) return;
    uintptr_t manager = 0;
    if (!read_ptr(va(kItemManVar), &manager) || !manager) return;
    for (uintptr_t off : kItemLists) {
        uintptr_t node = 0;
        if (!read_ptr(manager + off, &node)) continue;
        for (int guard = 0; node && guard < 4096; ++guard) {
            uintptr_t next = 0;
            uint32_t handle = 0, flag = 0;
            if (!read_ptr(node, &next)) break;
            read32(node + kItemHandle, &handle);
            read32(node + kItemFlag, &flag);
            node = next;
            if (!handle || (flag & 0x80000000u)) continue;
            const int id = static_cast<int>(flag);
            remember_item_flag(id);
            if (!guest_owns_flag(id) || !g_hidden_items.insert(handle).second) continue;
            if (!disable_item(manager, handle)) {
                g_hidden_items.erase(handle);
                continue;
            }
            static int lines = 0;
            if (++lines <= 40) LOG_INFO("[coop] Item flag %d is already the guest's; hidden here", id);
        }
    }
}

void note_hosted_session() {
    if (game::session_state() == 0) {
        g_seamless_hosted = false;
        return;
    }
    if (g_state.host && !g_state.invader && game::own_world() && game::session_state() == 3) g_seamless_hosted = true;
}

// ---------------------------------------------------------------- the host's world, every map of it
// A summoned player is given the host's flags once, on joining (0xD30A20 -> 0xD37F30): the general block and
// the join map's own blocks (groups 1 and 6 of that map). A phantom never leaves that map. A co-op guest does:
// walking on, riding a cutscene (the Asylum's crow to Firelink Shrine) or following a bonfire warp, they met the
// other maps' blocks of the visited world's store as the game had left them: empty, or from an earlier session
// in someone else's world. When a guest arrives the host sends groups 1 and 6 of every map and the guest's
// visited-world store takes them over; later changes come as flags. Group 0 stays the game's own (its 6000-8999
// blocks are the guest's own world's, see personal_flag), and groups 5 and 7 are each player's own.
// Remastered (the store builder 0x4F3440, the lookup 0x4F39A0): EventFlagMan +0x28 the own world's store, +0x120 the
// visited one; a store's group g at +g*0x18 = {areas, count (dword at +8), bytes}; an area is 0xA8 bytes, ten
// sub-blocks of 0x10 = {block, size} and the total; blocks of 0x80 bytes, bits in the same order.
constexpr int kSnapGroups[] = {1, 6};
constexpr uintptr_t kStoreOwn = 0x28;       // PTDE 0x14
constexpr uintptr_t kStoreVisited = 0x120;  // PTDE 0x90
constexpr uintptr_t kStoreGroup = 0x18;     // PTDE 0xC
constexpr uintptr_t kGroupCount = 0x8;      // PTDE 0x4
constexpr uintptr_t kAreaStride = 0xA8;     // PTDE 0x54
constexpr uintptr_t kSubBlockSize = 0x10;   // PTDE 8
constexpr uintptr_t kSubBlockBytes = 0x8;   // PTDE 4: the sub-block's size field
constexpr int kSubBlocks = 10;
constexpr uint32_t kBlockBytes = 0x80;
constexpr size_t kSnapEntry = 3 + kBlockBytes;  // group, area, sub-block, bits

// Guarded copies (the functions that hold containers cannot use __try themselves).
bool copy_from_game(void* dst, uintptr_t src, size_t n) {
    __try {
        std::memcpy(dst, reinterpret_cast<const void*>(src), n);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

bool copy_to_game(uintptr_t dst, const void* src, size_t n) {
    __try {
        if (src) {
            std::memcpy(reinterpret_cast<void*>(dst), src, n);
        } else {
            std::memset(reinterpret_cast<void*>(dst), 0, n);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

// Calls fn(group, area, sub-block, block address) for every block of the snapshot groups in a store.
template <typename F>
bool each_flag_block(uintptr_t store, F&& fn) {
    for (int g : kSnapGroups) {
        uintptr_t areas = 0;
        uint32_t count = 0;
        if (!read_ptr(store + g * kStoreGroup, &areas) || !read32(store + g * kStoreGroup + kGroupCount, &count) ||
            !areas || count > 64) {
            return false;
        }
        for (uint32_t a = 0; a < count; ++a) {
            for (int sb = 0; sb < kSubBlocks; ++sb) {
                uintptr_t block = 0;
                uint32_t size = 0;
                const uintptr_t at = areas + a * kAreaStride + sb * kSubBlockSize;
                if (!read_ptr(at, &block) || !read32(at + kSubBlockBytes, &size)) return false;
                if (block && size == kBlockBytes) fn(g, static_cast<int>(a), sb, block);
            }
        }
    }
    return true;
}

}  // namespace

// A load at home starts each map's temporary flags (xxxx5000-xxxx5999: timers, who stands where, which runs of the
// map's events are done) over. A guest's death reload stays in the host's world (the visited store at +0x90) and left
// them as they were, so the map's events started from the old fight's state (docs: "World events"). The visited
// store's temporary blocks (group 1, sub-block 5 of every map) are cleared there, as the host's own reload clears them
// at home. The flag sharing does not see this (each game's own state).
int detail::clear_visited_temporary_flags() {
    const uintptr_t efm = game::event_flag_man();
    if (!efm) return 0;
    const uintptr_t store = efm + kStoreVisited;
    constexpr int kGroup = 1, kTemporary = 5;
    uintptr_t areas = 0;
    uint32_t count = 0;
    if (!read_ptr(store + kGroup * kStoreGroup, &areas) ||
        !read32(store + kGroup * kStoreGroup + kGroupCount, &count) || !areas || count > 64) {
        return 0;
    }
    int cleared = 0;
    for (uint32_t a = 0; a < count; ++a) {
        uintptr_t block = 0;
        uint32_t size = 0;
        const uintptr_t at = areas + a * kAreaStride + kTemporary * kSubBlockSize;
        if (!read_ptr(at, &block) || !read32(at + kSubBlockBytes, &size) || !block || size != kBlockBytes) continue;
        if (copy_to_game(block, nullptr, kBlockBytes)) ++cleared;
    }
    return cleared;
}

namespace {

int install_one(const char* what, bool ok) {
    if (!ok) LOG_ERROR("[coop] Hook not installed: %s (code does not match this build)", what);
    return ok ? 0 : 1;
}

// Every WorldRes update (and on each of the view's asks): the block the view wants for itself is marked; a marked
// block stays so until it has been in use and is not any more, or the view stops waiting for one that never came, or
// our own floor is in it (we came there ourselves: it is ours).
void view_loaded_tick(uintptr_t wr) {
    if (!wr) return;
    const int want = g_view_want.ours ? g_view_want.block : -1;
    if (want >= 0 && want < 64) g_view_loaded |= 1ull << want;
    if (!g_view_loaded) return;
    int own = -1;
    const uintptr_t me = game::player();
    uintptr_t hit = 0;
    uint8_t block = 0xFF;
    if (me && !game::loading() && read_ptr(me + kChrFloor, &hit) && hit && read8(hit + kHitBlock, &block)) {
        own = static_cast<int8_t>(block);
    }
    for (int b = 0; b < 64; ++b) {
        const uint64_t bit = 1ull << b;
        if (!(g_view_loaded & bit)) continue;
        const bool in_use = block_state(wr, b) == static_cast<int>(kBlockInUse);
        if (in_use) g_view_arrived |= bit;
        bool drop = false;
        if (b == own) {
            drop = true;  // we came there ourselves: it is ours now
            if (b == want) g_view_want.ours = false;
        } else if (!in_use) {
            drop = (g_view_arrived & bit) != 0 || b != want;  // it left in use, or the view no longer waits for it
        }
        if (drop) {
            g_view_loaded &= ~bit;
            g_view_arrived &= ~bit;
        }
    }
}

}  // namespace

bool prepare_warp_kick(bool dead) { return kick_prepare(dead); }

// FieldArea's update (0xDE85D0) takes the floor at +0x30 (ours: 0xEE28B4 reads the local player's chr+0x29C), or
// for one update the one at +0x34, and from it every block's draw and display group masks (0xDE2C60: map pieces,
// objects, characters), the area's light and the connected blocks to load. The map we are in (+0x7E8) follows
// +0x30 only.
// Remastered (the field update 0x3CBB50): +0x68 the floor, +0x70 the one for one update (cleared after it).
constexpr uintptr_t kFaFloorOnce = 0x70;  // PTDE 0x34
// What is drawn is only what is there: the streaming update before it (0xDE7C30, every frame from the in-game step,
// 0xEFE089) builds every block's other mask (+0x1C of the map pieces' 0x137D5F4 blocks, the characters', objects',
// collisions', WorldBlockRes+0x20) from the floor at +0x3C, which the step sets to the local player's chr+0x29C each
// frame (0xEFE07B), and up to eight more at +0x44..+0x60 (0xDE2AE0 each, for a floor with +0x78 bit 2), which it
// clears after (0xDE8201). A map piece goes into the scene only while its draw groups meet that mask (0xE9CB80: +0x3D
// 2 loads and adds it, 0 takes it out), whatever the draw mask says. The view drew from the teammate's floor but kept
// only what our own floor streams: large parts of the world around them were missing, the same block included
// (2026-11-04: "entire, large parts of the world geometry won't display"). The cutscenes show their far collision the
// same way (0xD00210: their collisions into these slots, theirs at +0x34). Our own floor at +0x3C stays: the
// collision we stand on keeps loading as it does.
// Remastered (the streaming update's mask loop, 0x3CC2F0..0x3CC366, and its clearing at 0x3CC4CA): our floor at
// +0x80, the eight more at +0x90..+0xC8 (8 bytes each), each through 0x3CC5B0 (PTDE 0xDE2AE0), which tests the
// HitIns's +0xB0 bit 2.
constexpr uintptr_t kFaStreamExtra = 0x90;  // PTDE 0x44
constexpr int kFaStreamExtraSlots = 8;
constexpr uintptr_t kHitStreams = 0xB0;     // PTDE 0x78 (bit 2)
void view_loaded_clear() {
    g_view_loaded = 0;
    g_view_arrived = 0;
    g_view_want.ours = false;
}

int view_map(int map) {
    const int area_block = map < 0 ? -1 : static_cast<int>(static_cast<uint32_t>(map) & 0xFFFF0000u);
    if (area_block < 0) {
        if (g_view_want.block >= 0) {
            LOG_INFO("[coop] Spectating: map %08X no longer kept loaded for the view (%.1f s)",
                     static_cast<uint32_t>(g_view_want.map), seconds() - g_view_want.since);
        }
        g_view_want = ViewWant{};
        return -1;
    }
    const uintptr_t wr = world_res();
    if (g_view_want.map != area_block) {
        const int block = map_block(wr, area_block);
        g_view_want = ViewWant{};
        g_view_want.map = area_block;
        g_view_want.block = block;
        g_view_want.since = seconds();
        const int state = block_state(wr, block);
        g_view_want.ours = block >= 0 && (state != static_cast<int>(kBlockInUse) ||
                                          (block < 64 && ((g_view_loaded >> block) & 1) != 0));
        if (g_view_want.ours && block < 64) g_view_loaded |= 1ull << block;
        g_view_want.last_state = state;
        if (block < 0) {
            LOG_INFO("[coop] Spectating: map %08X is not one this world can load", static_cast<uint32_t>(area_block));
        } else {
            LOG_INFO("[coop] Spectating: map %08X kept loaded for the view (block %d, state %d%s)",
                     static_cast<uint32_t>(area_block), block, state, g_view_want.ours ? ", loading it" : ", in use");
        }
    }
    g_view_want.asked = seconds();
    view_loaded_tick(wr);
    if (g_view_want.block < 0) return -1;
    const int state = block_state(wr, g_view_want.block);
    if (state != g_view_want.last_state) {
        LOG_INFO("[coop] Spectating: map %08X block state %d (%.1f s)", static_cast<uint32_t>(g_view_want.map), state,
                 seconds() - g_view_want.since);
        g_view_want.last_state = state;
    }
    return state;
}

uintptr_t floor_at(const float* pos) {
    // The fourth word as our own character's physics position has it (the game's cast copies it).
    float w = 1.0f;
    const uintptr_t me = game::player();
    if (me) {
        alignas(16) float have[4] = {};
        __try {
            const float* p = reinterpret_cast<ChrPositionFn>(va(kChrPosition))(me, have);
            w = p[3];
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    g_cast_start[0] = pos[0];
    g_cast_start[1] = pos[1] + 0.5f;
    g_cast_start[2] = pos[2];
    g_cast_start[3] = w;
    const uintptr_t hit = floor_cast_from_start();
    if (!hit || floor_in_use(hit)) return 0;
    return hit;
}

namespace {

using SetFloorFn = void (*)(uintptr_t chr, uintptr_t floor);
bool set_floor(uintptr_t chr, uintptr_t floor) {
    __try {
        reinterpret_cast<SetFloorFn>(va(kSetFloorFn))(chr, floor);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

}  // namespace

const char* find_floor(uintptr_t chr, bool* changed) {
    *changed = false;
    const uintptr_t hit = floor_cast(chr);
    uintptr_t have = 0;
    if (!hit) return "nothing under them";
    if (floor_in_use(hit)) return "the collision under them is not of a block in use";
    if (read_ptr(chr + kChrFloor, &have) && have == hit) return nullptr;
    if (!set_floor(chr, hit)) return "their floor could not be set";
    *changed = true;
    return nullptr;
}

long tick_loss() { return g_tick_loss; }

void clear_floor(uintptr_t chr) { set_floor(chr, 0); }

// A lasting effect at a point, made as the bloodstain's marker is (0xDB6010: 0xD34C20(handle, 0x60, transform), cdecl)
// and held by its handle (0x18 bytes, vtable 0x11E69E0: +4 the effect manager, +8 the effect, +0xC/+0x10 the links of
// the effect's list of handles (its +0x64 -> +0x10 the head), +0x14 the effect that follows it). 0x547820 (esi = the
// handle) ends the effect, and does nothing when it is gone already (0x9727F0: its +0x68 bit 30 off); but when the
// ended effect hands over to one that follows it (its +0x8C, the fading out), the handle is linked into THAT one's
// list. Only the handle's destructor (0x547410 -> 0x547570, ecx = the handle) takes it out of a list; 0xD34C20 does not
// (it fills the handle from nothing). Ending a sign and making it again in the same handle linked one node into two
// lists, and both games hung for good the moment a moved sign was drawn again (2026-11-04, the second White Sign
// Soapstone use: "Summon sign of ours drawn" and no frame after). effect_end now takes the handle out as the destructor
// does, and effect_at does so first for a handle still in use. The transform is the bloodstain's: the point, four
// words not read, and the identity quaternion. The summon signs' own effect (0xDB1B8A) is id 100, white; 118 the
// Warrior of Sunlight's gold.
// Remastered (D62: the game's own handle functions): the handle is 0x30 bytes (rules::kEffectHandleBytes; vtable
// 0x1517E20: +8 the manager, +0x10 the effect, +0x28 the one that follows), its constructor 0xFDC4B0 and the
// destructor's body 0xFDC4E0, which takes it out of the lists of both. The effect lives while its +0x60 bit 30 is on,
// and keeps its handles' list at +0x58. Remastered's EffectAt (0x4FB730(handle, id, transform)) also starts with the
// constructor on the handle, filling it from nothing as PTDE's did: a handle still linked must still be taken out
// first, now by the game's destructor body and constructor rather than by hand (the links to an effect that is gone
// are forgotten first, as in PTDE: its list is not the handle's any more).
constexpr uintptr_t kEffectAt = 0x4FB730;         // PTDE 0x00D34C20
constexpr uintptr_t kEffectEnd = 0xFDC930;        // PTDE 0x00547820
constexpr uintptr_t kEffectUnlink = 0xFDC4E0;     // PTDE 0x00547570
constexpr uintptr_t kEffectHandleCtor = 0xFDC4B0;  // PTDE: none (the handle was emptied by hand)
constexpr uintptr_t kEffectHandleVt = 0x1517E20;  // PTDE 0x011E69E0
constexpr uintptr_t kHandleEffect = 0x10;         // PTDE 8
constexpr uintptr_t kHandleFollow = 0x28;         // PTDE 0x14
constexpr uintptr_t kEffectState = 0x60;          // PTDE 0x68
constexpr uint32_t kEffectAlive = 0x40000000;
static_assert(kEffectHandleBytes == 0x30, "Remastered's effect handle (0xFDC4B0 fills 0x30 bytes)");

namespace {

using HandleFn = void (*)(uint8_t* handle);
using EffectAtFn = void (*)(uint8_t* handle, int id, const void* xform);

// The effect a handle points to still lives (as 0x9727F0 asks).
bool effect_alive(uintptr_t effect) {
    uint32_t state = 0;
    return effect && read32(effect + kEffectState, &state) && (state & kEffectAlive) != 0;
}

// The handle out of whichever list holds it (the destructor's body), then emptied (the constructor). A link to an
// effect that is gone is only forgotten: its list is not the handle's any more.
void effect_release(uint8_t* handle) {
    const uintptr_t h = reinterpret_cast<uintptr_t>(handle);
    uintptr_t vt = 0, effect = 0, next = 0;
    if (!read_ptr(h, &vt) || vt != va(kEffectHandleVt)) return;
    read_ptr(h + kHandleEffect, &effect);
    read_ptr(h + kHandleFollow, &next);
    const uintptr_t none = 0;
    if (effect && !effect_alive(effect)) write(h + kHandleEffect, &none, sizeof(none));
    if (next && !effect_alive(next)) write(h + kHandleFollow, &none, sizeof(none));
    __try {
        reinterpret_cast<HandleFn>(va(kEffectUnlink))(handle);
        reinterpret_cast<HandleFn>(va(kEffectHandleCtor))(handle);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}
struct alignas(16) EffectXform {
    float pos[4];
    float unused[4];
    float rot[4];
};
alignas(16) EffectXform g_fx_xform;

}  // namespace

bool effect_at(uint8_t* handle, int id, const float* p) {
    effect_release(handle);  // a handle still linked somewhere is taken out first (0x4FB730 would not)
    g_fx_xform = EffectXform{{p[0], p[1], p[2], 0.0f}, {0.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}};
    uintptr_t effect = 0;
    __try {
        reinterpret_cast<EffectAtFn>(va(kEffectAt))(handle, id, &g_fx_xform);
        effect = *reinterpret_cast<uintptr_t*>(handle + kHandleEffect);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return effect != 0;
}

void effect_end(uint8_t* handle) {
    uintptr_t vt = 0;
    if (!read_ptr(reinterpret_cast<uintptr_t>(handle), &vt) || vt != va(kEffectHandleVt)) return;
    __try {
        reinterpret_cast<HandleFn>(va(kEffectEnd))(handle);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    effect_release(handle);  // out of the list of the effect it handed over to
}

bool map_in_use(int map) {
    const uintptr_t wr = world_res();
    const int block = map_block(wr, static_cast<int>(static_cast<uint32_t>(map) & 0xFFFF0000u));
    return block >= 0 && block_state(wr, block) == static_cast<int>(kBlockInUse);
}

uint32_t block_map_id(int index) {
    const uintptr_t wr = world_res();
    uint32_t n = 0, id = 0;
    uintptr_t infos = 0;
    if (index < 0 || !wr || !read32(wr + kWrBlockCount, &n) || n > 64 || static_cast<uint32_t>(index) >= n ||
        !read_ptr(wr + kWrBlockInfos, &infos) || !infos ||
        !read32(infos + static_cast<uintptr_t>(index) * kBlockInfoSize + kBlockInfoMap, &id)) {
        return 0;
    }
    return id;
}

bool view_only_floor(uintptr_t chr) {
    uintptr_t hit = 0;
    return read_ptr(chr + kChrFloor, &hit) && view_only_hit(hit);
}

bool view_only_hit(uintptr_t hit) {
    uint8_t block = 0xFF;
    if (!hit || !read8(hit + kHitBlock, &block)) return false;
    const int b = static_cast<int8_t>(block);
    if (b < 0) return false;
    if (g_view_want.ours && b == g_view_want.block) return true;
    return b < 64 && ((g_view_loaded >> b) & 1) != 0;
}

// The game's own test of a floor to stand on after a load (0xDE3000): its collision in the physics world (+0x50 state
// 6), and its high one too unless it has none (+0x78 bit 3, else +0x68 state 6). A block in use can hold collisions
// that are not loaded (0xDD2EE0 loads them by the groups streamed from our floor): a character put there falls.
bool floor_id(uintptr_t hit, int* map, int* index) {
    uintptr_t vt = 0, array = 0, infos = 0;
    uint32_t count = 0, id = 0;
    uint8_t b = 0xFF;
    if (!hit || !read_ptr(hit, &vt) || vt != va(kHitInsVtable) || !read8(hit + kHitBlock, &b)) return false;
    const int block = static_cast<int8_t>(b);
    if (!block_hits(block, &array, &count) || hit < array || (hit - array) % kHitInsSize != 0 ||
        (hit - array) / kHitInsSize >= count) {
        return false;
    }
    const uintptr_t wr = world_res();
    if (!read_ptr(wr + kWrBlockInfos, &infos) || !infos ||
        !read32(infos + static_cast<uintptr_t>(block) * kBlockInfoSize + kBlockInfoMap, &id)) {
        return false;
    }
    *map = static_cast<int>(id);
    *index = static_cast<int>((hit - array) / kHitInsSize);
    return true;
}

uintptr_t floor_by_id(int map, int index) {
    if (map == -1 || index < 0) return 0;
    const int block = map_block(world_res(), static_cast<int>(static_cast<uint32_t>(map) & 0xFFFF0000u));
    uintptr_t array = 0, vt = 0;
    uint32_t count = 0;
    uint8_t b = 0xFF;
    if (!block_hits(block, &array, &count) || static_cast<uint32_t>(index) >= count) return 0;
    const uintptr_t hit = array + static_cast<uintptr_t>(index) * kHitInsSize;
    if (!read_ptr(hit, &vt) || vt != va(kHitInsVtable) || !read8(hit + kHitBlock, &b) || static_cast<int8_t>(b) != block) {
        return 0;
    }
    return hit;
}

const char* give_floor(uintptr_t chr, uintptr_t hit, bool* changed) {
    *changed = false;
    uintptr_t have = 0;
    if (!chr || !hit) return "no floor";
    if (const char* why = floor_in_use(hit)) return why;
    if (read_ptr(chr + kChrFloor, &have) && have == hit) return nullptr;
    if (!set_floor(chr, hit)) return "their floor could not be set";
    *changed = read_ptr(chr + kChrFloor, &have) && have == hit;
    return *changed ? nullptr : "the game kept their floor";
}

// Remastered: the HitIns's physics states as the game's own test reads them (0x3CC871 and 0x3CD05A, the twins of
// 0xDE3000's): +0x70 == 6, and +0xB0 bit 3 or +0x98 == 6.
constexpr uintptr_t kHitState = 0x70;      // PTDE 0x50
constexpr uintptr_t kHitStateHigh = 0x98;  // PTDE 0x68
bool floor_ready(uintptr_t hit) {
    uintptr_t vt = 0;
    uint8_t lo = 0, hi = 0, flags = 0;
    if (!hit || !read_ptr(hit, &vt) || vt != va(kHitInsVtable) || !read8(hit + kHitState, &lo) ||
        !read8(hit + kHitStateHigh, &hi) || !read8(hit + kHitStreams, &flags)) {
        return false;
    }
    return lo == 6 && ((flags & 8) != 0 || hi == 6);
}

namespace {

// A floor known to be a collision of a block in use here.
const char* draw_from_loaded(uintptr_t hit, bool stream, bool* streamed) {
    uintptr_t fa = 0;
    if (!read_ptr(va(kFieldAreaVar), &fa) || !fa) return "no field";
    if (!write(fa + kFaFloorOnce, &hit, sizeof(hit))) return "the field could not be written";
    // The streaming mask too, in the first free slot (as 0xDE1DF0 adds one: none twice).
    for (int i = 0; stream && i < kFaStreamExtraSlots; ++i) {
        const uintptr_t slot = fa + kFaStreamExtra + static_cast<uintptr_t>(i) * 8;
        uintptr_t have = 0;
        if (!read_ptr(slot, &have) || have == hit) break;
        if (have == 0) {
            write(slot, &hit, sizeof(hit));
            break;
        }
    }
    uint8_t bits = 0;
    if (streamed) *streamed = stream && read8(hit + kHitStreams, &bits) && (bits & 4) != 0;
    return nullptr;
}

}  // namespace

const char* draw_from(uintptr_t chr, bool stream, bool* streamed) {
    const char* why = nullptr;
    const uintptr_t hit = loaded_floor(chr, &why);
    if (streamed) *streamed = false;
    if (!hit) return why;
    return draw_from_loaded(hit, stream, streamed);
}

const char* draw_from_hit(uintptr_t hit, bool stream, bool* streamed) {
    if (streamed) *streamed = false;
    int map = -1, index = -1;
    if (!floor_id(hit, &map, &index)) return "the floor is no collision of a block in use here";
    return draw_from_loaded(hit, stream, streamed);
}

void arm_reset_reload() {
    if (!seamless_rules() || !g_state.guest || g_state.invader) return;
    g_death_respawn = true;
    g_reset_reload = true;
}

void arm_trip_reload() {
    if (!seamless_rules() || !g_state.guest || g_state.invader) return;
    g_trip_reload = true;
}

int awake_boss() {
    for (int entity : g_awake_bosses) {
        const uintptr_t chr = chr_by_entity(entity);
        int32_t hp = 0;
        if (chr && read(chr + kChrHp, &hp) && hp > 0) return entity;
    }
    return 0;
}

State& state() { return g_state; }

bool disasters_active() {
    for (int id : kDisasterFlags) {
        if (game::flag(id)) return true;
    }
    return false;
}

namespace {

// The map (area << 24 | block << 16) a disaster flag (1AABxxxx) belongs to.
int disaster_map(int id) { return ((id / 100000) % 100) << 24 | ((id / 10000) % 10) << 16; }

}  // namespace

// 735 makes the current map's end event kill its phantoms. That event also sets flag 5001, and the game then shows
// its own notice "Disasters are gone after the defeat of the Gravelord Servant" (text 141210, 0xD78E93), so 735 is
// set only when this map's phantoms are out: its disaster flag was on, or the caller knows the map was cursed
// (a guest, whose copy of the flags may already have been cleared by the host's).
int end_disasters(bool cursed_here) {
    const int map = static_cast<int>(static_cast<uint32_t>(here_map()) & 0xFFFF0000u);
    int cleared = 0;
    bool here = cursed_here;
    for (int id : kDisasterFlags) {
        if (game::flag(id)) {
            ++cleared;
            here = here || disaster_map(id) == map;
        }
        game::set_flag(id, false);
    }
    bool end_map = false;
    for (int m : kDisasterEndMaps) end_map = end_map || m == map;
    const bool end_now = end_map && here;
    if (end_now) game::set_flag(kDisasterEnd, true);
    LOG_INFO("[coop] Disasters ended: %d map(s) had one; this map (%08X) %s", cleared, static_cast<unsigned>(map),
             end_now ? "ends its own at once (flag 735)" : end_map ? "had none" : "has no disaster to end at once");
    return cleared;
}

// PTDE 1073 (rules_internal.h: defined with its setter while the halves are apart).
void (*detail::g_flag_listener)(int id, bool on) = nullptr;

void set_flag_listener(void (*fn)(int id, bool on)) { g_flag_listener = fn; }

void hold_event_runs(bool on) { g_hold_runs = on ? 1 : 0; }

uint32_t take_held_runs() {
    const uint32_t n = g_held_runs;
    g_held_runs = 0;
    return n;
}
void set_cutscene_listener(void (*fn)(int map, int point)) { g_cutscene_fn = fn; }
bool take_failed_cutscene(int* map, int* point) {
    if (!g_cut_failed.pending) return false;
    g_cut_failed.pending = false;
    *map = g_cut_failed.map;
    *point = g_cut_failed.point;
    return true;
}
bool cutscene_loading() { return g_cut_wait.active; }
int world_map() { return world_map_now(); }
bool cutscene_playing() { return !cutscenes_idle(); }
void note_world_reset() { g_world_reset_at = GetTickCount64(); }

// PTDE 2848-2850 (rules_internal.h: defined with their setters while the halves are apart).
void (*detail::g_bonfire_warp_fn)(int bonfire) = nullptr;
void (*detail::g_bonfire_lit_fn)(int bonfire) = nullptr;
void (*detail::g_bonfire_kindle_fn)(int bonfire) = nullptr;

void set_bonfire_warp_listener(void (*fn)(int)) { g_bonfire_warp_fn = fn; }
void set_separation_listener(void (*fn)(bool host)) { g_separation_fn = fn; }
void set_bonfire_lit_listener(void (*fn)(int)) { g_bonfire_lit_fn = fn; }
void set_bonfire_kindle_listener(void (*fn)(int)) { g_bonfire_kindle_fn = fn; }

bool own_lordvessel() { return game::flag(kFlagLordvessel); }

uint32_t own_warps() {
    const WarpEntry* list = warp_list();
    uint32_t bits = 0;
    for (int i = 0; list && i < kWarpEntries; ++i) {
        if (game::flag(list[i].flag)) bits |= 1u << i;
    }
    return bits;
}

bool warp_destination(int bonfire) {
    const WarpEntry* list = warp_list();
    for (int i = 0; list && bonfire >= 0 && i < kWarpEntries; ++i) {
        if (list[i].bonfire == bonfire + 980) return game::flag(list[i].flag);
    }
    return false;
}

void set_host_world(bool known, bool lordvessel, uint32_t warps) {
    g_host_world_known = known;
    g_host_lordvessel = lordvessel;
    g_host_warps = warps;
}

void remote_bonfire_warp(int bonfire) {
    if (!g_bonfire_warp_orig || bonfire < 0) return;
    g_remote_call = true;
    world::bypass_limbo(true);
    g_bonfire_warp_orig(bonfire);
    world::bypass_limbo(false);
    g_remote_call = false;
}

void remote_bonfire_lit(int bonfire) {
    if (!g_bonfire_lit_orig || bonfire < 0) return;
    // An invader lights nothing in the world it invades, and takes nothing of its lights home (Grok f9f7497c).
    if (g_state.invader) return;
    world::note_lit_here(bonfire);
    if (world::bonfire_lit(bonfire)) {
        LOG_INFO("[coop] Bonfire %d: another player lit it, and it is lit here already (not lit again)", bonfire);
        return;
    }
    g_remote_call = true;
    g_bonfire_lit_orig(bonfire);
    g_remote_call = false;
}

void apply_remote_flag(int id, bool on) {
    if (!shared_flag(id)) return;
    if (game::flag(id) != on) note_flag_change(id);
    if (g_contested.count(id)) return;
    g_applying_remote = true;
    game::set_flag(id, on);
    g_applying_remote = false;
}

std::vector<uint8_t> world_flag_snapshot() {
    const uintptr_t efm = game::event_flag_man();
    if (!efm) return {};
    std::vector<uint8_t> out(2, 0);
    uint16_t n = 0;
    bool read_all = true;
    const bool ok = each_flag_block(efm + kStoreOwn, [&](int g, int a, int sb, uintptr_t block) {
        uint8_t bits[kBlockBytes];
        if (!copy_from_game(bits, block, kBlockBytes)) {
            read_all = false;
            return;
        }
        bool any = false;
        for (uint8_t b : bits) any |= b != 0;
        if (!any) return;
        const size_t at = out.size();
        out.resize(at + kSnapEntry);
        out[at] = static_cast<uint8_t>(g);
        out[at + 1] = static_cast<uint8_t>(a);
        out[at + 2] = static_cast<uint8_t>(sb);
        std::memcpy(&out[at + 3], bits, kBlockBytes);
        ++n;
    });
    if (!ok || !read_all) return {};
    std::memcpy(out.data(), &n, 2);
    return out;
}

int apply_world_flag_snapshot(const uint8_t* data, size_t size) {
    const uintptr_t efm = game::event_flag_man();
    uint16_t n = 0;
    if (!efm || !data || size < 2) return -1;
    std::memcpy(&n, data, 2);
    if (size < 2 + static_cast<size_t>(n) * kSnapEntry) return -1;
    // Where each block of the visited world's store is.
    std::map<uint32_t, uintptr_t> blocks;  // group << 16 | area << 8 | sub-block -> address
    if (!each_flag_block(efm + kStoreVisited, [&](int g, int a, int sb, uintptr_t block) {
            blocks[static_cast<uint32_t>(g << 16 | a << 8 | sb)] = block;
        })) {
        return -1;
    }
    for (uint16_t i = 0; i < n; ++i) {
        const uint8_t* e = data + 2 + static_cast<size_t>(i) * kSnapEntry;
        if (!blocks.count(static_cast<uint32_t>(e[0] << 16 | e[1] << 8 | e[2]))) return -1;
    }
    // The host's empty blocks are empty here too.
    for (const auto& [key, block] : blocks) {
        if (!copy_to_game(block, nullptr, kBlockBytes)) return -1;
    }
    for (uint16_t i = 0; i < n; ++i) {
        const uint8_t* e = data + 2 + static_cast<size_t>(i) * kSnapEntry;
        if (!copy_to_game(blocks[static_cast<uint32_t>(e[0] << 16 | e[1] << 8 | e[2])], e + 3, kBlockBytes)) return -1;
    }
    return n;
}

// ---------------------------------------------------------------- the host's world state (flags 0-1999)
// The flags below 10000 belong to no map (group 0, area 0, a block of 1000 per sub-block): the bosses killed (2-16),
// the bells rung (812, 813), the state of every NPC (1000-1999). A summoned player is given the host's sub-blocks 0,
// 1 and 5 by the game's join copy (0xD30A20 -> 0xD37F30), but a co-op guest of ours could keep the ones its visited-
// world store held already (its own progress, or a world it had been in before). Its game ran the host's world's
// events on that progress,
// and the game's event sync took the runs into the host's world (hk_event_sync): Darksim arrived at Firelink Shrine
// with both bells rung and the gargoyles dead in his copy, and the host's Lautrec went from his cell (1570) to Firelink
// (1577) and on to "gone to Anor Londo" (1578), the state in which he has killed the Firekeeper; another NPC (6060)
// moved on with them (2026-10-25, 11:18:08). The host sends its sub-blocks 0 and 1 to a co-op guest with the welcome
// and again on arrival, and the guest's visited store takes them, all but the flags that belong to the player
// (personal_flag), which come from the guest's own world.
// (D57: flag 4047 is in sub-block 4 of this block, so it is in no snapshot.)
constexpr int kGlobalSubBlocks[] = {0, 1};
constexpr size_t kGlobalEntry = 1 + kBlockBytes;  // sub-block, bits

namespace {

// Sub-block `sb` of the general block in a store (kStoreOwn or kStoreVisited), 0 if unreadable.
uintptr_t general_block(uintptr_t efm, uintptr_t store, int sb) {
    uintptr_t areas = 0, block = 0;
    uint32_t size = 0;
    if (!read_ptr(efm + store, &areas) || !areas || !read_ptr(areas + sb * kSubBlockSize, &block) ||
        !read32(areas + sb * kSubBlockSize + kSubBlockBytes, &size) || size != kBlockBytes) {
        return 0;
    }
    return block;
}

}  // namespace

std::vector<uint8_t> world_global_snapshot() {
    const uintptr_t efm = game::event_flag_man();
    if (!efm) return {};
    std::vector<uint8_t> out(1, 0);
    for (int sb : kGlobalSubBlocks) {
        const uintptr_t block = general_block(efm, kStoreOwn, sb);
        uint8_t bits[kBlockBytes];
        if (!block || !copy_from_game(bits, block, kBlockBytes)) return {};
        out.push_back(static_cast<uint8_t>(sb));
        out.insert(out.end(), bits, bits + kBlockBytes);
        ++out[0];
    }
    return out;
}

int apply_world_globals(const uint8_t* data, size_t size, std::string* changes) {
    const uintptr_t efm = game::event_flag_man();
    if (!efm || !data || size < 1 || size < 1 + data[0] * kGlobalEntry) return -1;
    int changed = 0;
    for (int i = 0; i < data[0]; ++i) {
        const uint8_t* e = data + 1 + i * kGlobalEntry;
        const int sb = e[0];
        if (std::find(std::begin(kGlobalSubBlocks), std::end(kGlobalSubBlocks), sb) == std::end(kGlobalSubBlocks)) {
            continue;
        }
        const uintptr_t visited = general_block(efm, kStoreVisited, sb), own = general_block(efm, kStoreOwn, sb);
        uint32_t want[kBlockBytes / 4], mine[kBlockBytes / 4], was[kBlockBytes / 4];
        if (!visited || !own || visited == own || !copy_from_game(mine, own, kBlockBytes) ||
            !copy_from_game(was, visited, kBlockBytes)) {
            return -1;
        }
        std::memcpy(want, e + 1, kBlockBytes);
        for (int idx = 0; idx < 1000; ++idx) {
            const uint32_t mask = 1u << (31 - (idx & 31));  // the getter's bit (0xD38C40; Remastered 0x4F23D0)
            uint32_t& w = want[idx >> 5];
            if (personal_flag(sb * 1000 + idx)) w = (w & ~mask) | (mine[idx >> 5] & mask);
            if ((w & mask) != (was[idx >> 5] & mask)) {
                if (++changed <= 24 && changes) {
                    *changes += (changes->empty() ? "" : " ") + std::to_string(sb * 1000 + idx) +
                                ((w & mask) ? "+" : "-");
                }
            }
        }
        if (!copy_to_game(visited, want, kBlockBytes)) return -1;
    }
    return changed;
}

// ---------------------------------------------------------------- who moves an enemy
// In the game's co-op every game bids for the enemies around (WorldChrMan's update 0xE40A20 -> 0xE6D250,
// stdcall(chr) ret 4: the authority level chr+0x204, plus 256 per step of the enemy's engagement (chr+0xF4), plus
// up to 255 for being near the local player: (1 - distance / 64) x 255). The session host's game hands each enemy
// to the highest bid (0xE57850 -> 0xE558F0) and tells the others (a guest takes its share at 0xE57850). A game
// runs an enemy's own AI (ComManipulator, chr+0x410) only if the enemy was handed to it (WorldChrMan+0x2B4 entry
// >= 0, read by 0xE3E250 from 0xE5A940) or has SetNoNetSync (chr+0x428); otherwise it follows the network
// (NetAIManipulator, chr+0x414). The engagement steps outweigh the distance, so a game far away can win: after the
// guest rested at the Undead Burg bridge bonfire, the host's game at Firelink won the Hellkite (the event
// "Set Network Update Authority" gives both games 4095), and the guest's dragon followed the host's copy, which
// had landed with no floor loaded so far from the host and fell through the bridge (2026-10-13). A game whose
// player is beyond the 64 m of the distance term bids the least (kBidFar) while another player stands nearer the enemy:
// the nearer player's game wins whenever it bids at all. Until 1.4.0 it did not bid then, which left an enemy with
// no game when the nearer player's game had no bid of its own for it: the Hellkite that flies over the Undead Burg's
// first bridge (1010302) waits out of sight, 83 to 102 m from a player in Firelink Shrine and 93 m from one on the
// bridge; with the Firelink player a metre nearer, the bridge player's game gave up its bid, Firelink's had none (the
// dragon was not active there), and nobody flew it (2026-10-29).
// Remastered: the bid is 0x330E70(rcx chr) -> eax (the same terms: authority chr+0x2AC, engagement chr+0x164, reach 64,
// cap 0x7FFF), called from WorldChrMan's update at 0x36F546 (its host 0x36F2E0 is Arxan-split; the call's bytes are
// checked). The character's controllers: current chr+0x70, own AI chr+0x570, network AI chr+0x578, SetNoNetSync
// chr+0x59C (likely); its net handle chr+0xDC; ChrCtrl chr+0x68, its AI bit at +0x100.
constexpr uintptr_t kNetPrioritySite = 0x36F546;  // PTDE 0x00E40C26
constexpr uintptr_t kNetPriority = 0x330E70;      // PTDE 0x00E6D250
constexpr float kBidReach = 64.0f;
constexpr uintptr_t kChrHandle = 0x8;          // PTDE 0x4
constexpr uintptr_t kChrManip = 0x70;          // PTDE 0x2C
constexpr uintptr_t kChrOwnAi = 0x570;         // PTDE 0x410
constexpr uintptr_t kChrNetAi = 0x578;         // PTDE 0x414
constexpr uintptr_t kChrNoNetSync = 0x59C;     // PTDE 0x428 (likely)
constexpr uintptr_t kChrNetHandle = 0xDC;      // PTDE 0x78 (map-rules.md 4.1: HP sync 0x372643)
constexpr uintptr_t kChrTeam = 0xD8;           // PTDE 0x74
constexpr uintptr_t kChrMaxHp = 0x3EC;         // PTDE 0x2D8
constexpr uintptr_t kChrEntity = 0x2B0;        // PTDE 0x208
constexpr uintptr_t kCtrlAi = 0x100;           // PTDE ChrCtrl+0xC0
std::vector<PeerSpot> g_peer_spots;

namespace {

using BidFn = uintptr_t (*)(uintptr_t chr, uintptr_t rdx, uintptr_t r8, uintptr_t r9);
BidFn g_net_priority_orig = nullptr;

float dist3(const game::Vec3& a, const game::Vec3& b) {
    const float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

// The world's events switch an enemy's AI on and off in each game by that game's own player (Set Character AI State,
// ChrCtrl+0xC0 bit 0), so the copies can differ. A game whose copy has its AI off bids low (kBidAiOff) while another
// player is near enough to take the enemy, so it goes to a game where its AI runs; a player who fell counts too
// (their game still runs the enemy while they spectate). It still bids: a boss whose copies all sleep (the Asylum
// Demon on its perch, AI off in every game) must still be moved by some game. With no bid at all it was nobody's
// until the session host next handed enemies out, up to 2.5 s into its scripted leap, whose move only the game
// that moves it plays; the rest of the leap then started from the perch and ended on it (2026-10-18).
bool ai_off_here(uintptr_t chr) {
    uintptr_t ctrl = 0;
    uint8_t ai = 1;
    return read_ptr(chr + kChrCtrl, &ctrl) && ctrl && read8(ctrl + kCtrlAi, &ai) && !(ai & 1);
}

// A player who fell is no one for an enemy to fight, but the bid's nearness term counts from their body: a guest
// who fell in the Taurus Demon's arena outbid the host fighting it 9 m away, and the demon walked back to the body
// until the host came closer (2026-10-18). While a standing player is near the enemy, a fallen player's game bids
// low (kBidFallen): a standing player's game wins, unless its copy sleeps (kBidAiOff), when the fallen player's game,
// whose copy runs, keeps the enemy.
// The low bids, lowest first: a game whose player is beyond the distance term's 64 m while another player is nearer
// (kBidFar), one whose copy sleeps while another player is near (kBidAiOff, kBidAiOffKeep for the game that moves it
// now), one whose player fell while a standing player is near (kBidFallen). Each replaces a bid the game made itself
// (0xE6D250 says nothing at all for an enemy that game does not update), so none of them adds an enemy to the bidding;
// they only order the games that already bid: a nearer standing player's game always wins, and the enemy is never left
// with no game.
// When the copies sleep in both games, both bid the same, and the enemy went back and forth between them at every
// hand-out: the Asylum Demon on its perch and the Stray Demon below changed hands every 1 to 5 s for the whole session
// (2026-11-02, two players in the Asylum). The game that moves it keeps it on a tie.
// Below them all, an invader's game (kBidInvader): in vanilla the world's enemies take no notice of an invader (its team,
// 16, is hostile to players only), and the co-op players fight them in their own games. An invader's game kept the game's
// own bid (invaders keep the game's rules, seamless_rules), whose engagement steps outweigh nearness, so it won enemies
// far from the invader: the Deck invading on 2026-11-07 moved enemies 109 m away around Syfur, which the Death Knell's
// view had woken in its game, they changed hands six times in 30 s, and on the invader's screen they attacked Syfur, who
// stood idle at full health in their own game ("invincible"). Now any co-op player's game that bids for an enemy moves
// it; the invader's moves only an enemy no co-op game bids for (one only it has awake), which then has someone. The
// co-op games' rules count an invader as no player: not a nearer player (kBidFar), nor one near a sleeping copy
// (kBidAiOff) or a fallen player's enemy (kBidFallen).
constexpr uint32_t kBidInvader = 1;
constexpr uint32_t kBidFar = 2;
constexpr uint32_t kBidAiOff = 3;
constexpr uint32_t kBidAiOffKeep = 4;
constexpr uint32_t kBidFallen = 5;
constexpr uint32_t kBidCap = 0x7FFF;  // the game's own cap (0xE6D250; Remastered 0x330E70)

// The character whose event animation is being watched (note_event_anim) and this game's last bid for it.
uintptr_t g_watch_chr = 0;
uint32_t g_watch_bid = 0;
double g_watch_bid_at = -100;

int attack_hold(uintptr_t chr);
bool moved_here(uintptr_t chr);
int lead_mode(uint32_t handle);
const char* mover(uintptr_t chr);

// A boss's entry event gives it the forced authority (Set Network Update Authority, 2004[28], Forced = 4095) in the
// host's game only: "SKIP IF Multiplayer State Client" skips that line in a guest's (the Taurus Demon's 11015383, and
// the Hellkites, Moonlight Butterfly, Sanctuary Guardian, Artorias, Manus, Pinwheel and others), so in the game's co-op
// the host's game moves those bosses the whole fight. There the host's game was the only one running the events that
// drive them; with guests running the world's events (hk_multiplay_test answers "host" in every game) each game whose
// player entered the fight gives the boss 4095 itself, and those games bid by nearness, as for every other boss. That
// is kept: the bids stay as every player's game makes them. A guest's game bidding without it (tried in 1.4.0) gave
// the boss to the host's game whenever the host was in the fight, however far back, and took it back from a guest
// fighting alone when the host walked in. The one change of hands in the 2026-10-29 Taurus fight (19:54:28) came two
// seconds after its last move ended (the attack lock), so it broke nothing off.
// The hand-out is every second since 1.4.0 (netrate.cpp, set_handout): an enemy far from the game that moves it gets to
// the near player's game at once. Between two players both near it, whose bids differ only by a few metres, it could
// then change hands every second too, and each change starts the enemy's AI over in another game (it stops, re-plans,
// turns, may take another target). So once an enemy comes to our game it stays at least kChangeHold, the pace of the
// game's own 3 s hand-out: our game bids the cap meanwhile, as for an attack. Not while our player is beyond the
// distance term's 64 m, has fallen, or our copy sleeps: then we are the wrong game anyway and it goes at once. The bids
// themselves are left as the game makes them (no bonus for the game that moves it: that changed who fought whom,
// afc7f76); only how soon after a change it may change again. An enemy we already have after a load is not held.
constexpr double kChangeHold = 3.0;
struct Gain {
    bool own = false;
    double at = -100;  // when it last came to us
};
std::unordered_map<uintptr_t, Gain> g_gains;

// The hold's bid: under an attack's (kBidCap), and the later the gain the higher. A game's bid reaches the host up to
// a second late (the report), so the game that has just lost an enemy could still be bidding its own hold when the
// host next handed it out: two holds at the cap tied, and the enemy went back and forth every second (the Asylum Demon
// before its fight and the hollows around it, every 1 to 5 s, at times every second for 10 s: 2026-11-02 evening). The
// newer gain now outbids the older one, so the game that has it keeps it.
uint32_t change_hold(uintptr_t chr, const game::Vec3& at, const game::Vec3& me) {
    const bool own = moved_here(chr);
    if (g_gains.size() > 4096) g_gains.clear();
    auto it = g_gains.find(chr);
    if (it == g_gains.end()) {
        g_gains.emplace(chr, Gain{own, -100});
        return 0;
    }
    Gain& g = it->second;
    if (own && !g.own) g.at = seconds();
    g.own = own;
    const double held = seconds() - g.at;
    if (!own || held >= kChangeHold) return 0;
    if (world::local_dead() || ai_off_here(chr) || dist3(me, at) > kBidReach) return 0;
    return kBidCap - 1 - static_cast<uint32_t>(held / kChangeHold * 255.0);
}

// A boss that keeps a state of its own between moves stays with the game that moves it through its fight (2.8.0).
// The Moonlight Butterfly flies between waypoints along the bridge: event 11205120 (one slot per point) gives it the
// next one (2004[41], points 1202180 and on) when it is inside that point's air region (1202220 and on) with SpEffect
// 10, and its flight 3020 ends there. A flight that starts outside every region gets no waypoint and never ends: it
// flies straight on along its heading, down and out of the arena (measured 2026-11-29, the same path at 30 and 200
// FPS). In the 2026-11-29 session it changed hands three times in 15 s around a landing (18:10:17 to 18:10:31), the
// last game's AI took off from where the others had left it and hovered to (197.0, 13.1, 66.6), 12 m past the last
// region, and its next flight was that endless one (13 m to -40 m high, 90 m off). In the game's own co-op the host's
// game moves these bosses the whole fight. Here the game that moves one keeps it while its player stands within the
// bid's reach and its copy's AI is on, and also while that player has fallen and their death waits for the fight
// (spectate::holding: their game still runs the world, the camera on a teammate, and the boss fights the teammates'
// characters there as the host's game fights a phantom's in the game's own co-op); the user asked for the fall to be
// covered too (2026-11-29), as it is the likeliest moment for a change of hands. It changes hands only when that game
// stops running the world (its reload once the fight is decided, a team wipe, leaving), its standing player goes far,
// or the AI sleeps there, and goes to the nearest player then as before.
bool chr_dead(uintptr_t chr);
constexpr int kHeldBosses[] = {1200801};
std::set<uintptr_t> g_held_boss_chrs;  // their characters here (boss_handover_tick)

// Our HP reaches 0 (world::local_dead) about 3 s before the death event starts the death wait (spectate::holding): in
// that gap the hold had let go, the hand-out (every second) gave the butterfly to the teammate mid-flight, and the
// wait that followed could not take it back (Grok review 43c336cd). The fall keeps it from its first moment, for
// kFallGrace s if no death wait follows (a team wipe's reload hands it over anyway).
constexpr double kFallGrace = 8.0;

bool boss_fight_hold(uintptr_t chr, const game::Vec3& at, const game::Vec3& me) {
    static double fell_at = -1;
    const bool fallen = world::local_dead();
    if (!fallen) {
        fell_at = -1;
    } else if (fell_at < 0) {
        fell_at = seconds();
    }
    if (!g_held_boss_chrs.count(chr) || !moved_here(chr) || chr_dead(chr) || ai_off_here(chr)) return false;
    // Fallen: kept while our death waits (our body may lie anywhere, below the bridge too), and from the fall until
    // that wait begins.
    if (fallen ? !spectate::holding() && seconds() - fell_at > kFallGrace : dist3(me, at) > kBidReach) return false;
    static std::set<uintptr_t> logged, logged_fallen;
    if (fallen) {
        if (logged_fallen.size() < 20 && logged_fallen.insert(chr).second) {
            LOG_INFO("[coop] Boss %llX: our player fell; this game keeps moving it while our death waits for the fight",
                     hx(chr));
        }
    } else if (logged.size() < 20 && logged.insert(chr).second) {
        LOG_INFO("[coop] Boss %llX: this game moves it in its fight and keeps it while our player stands within %.0f m "
                 "(%.0f m now)", hx(chr), kBidReach, dist3(me, at));
    }
    return true;
}

uint32_t net_priority(uintptr_t chr) {
    const uint32_t bid = static_cast<uint32_t>(g_net_priority_orig(chr, 0, 0, 0));
    // A held boss stays with its game first of all: a game whose player is dead makes no bid of its own, and with that
    // player's body far below the boss counted as one shown here only for the teammate; when the holder fell, the
    // boss went to no game at all (2026-11-29 test: both games had the Moonlight Butterfly as the other's from 3 s
    // after the fall, frozen in mid-air for a minute), and in the next try it went to the teammate's game 78 s on.
    // The fallen holder's game runs the world around that teammate while its death waits (SpectateStreaming).
    if (!g_state.invader && seamless_rules() && !g_peer_spots.empty() && g_held_boss_chrs.count(chr)) {
        game::Vec3 at{}, me{};
        if (game::chr_position(chr, &at)) {
            game::position(&me, nullptr);
            if (boss_fight_hold(chr, at, me)) return kBidCap - 1;
        }
    }
    // An enemy shown here only for another player near it (EnemiesNearOtherPlayers), or updated here only for the Death
    // Knell's view of a teammate (spectate::view_pinned): never ours to run. The view's fixed rate bids 6 x 256 against
    // a normal step's 4 x 256, and kept it when we stood within reach or the teammate was in another area, so the
    // hand-out could give the kneeling game the enemies around the teammate it watches (Grok review, 2026-11-26). The
    // body pins around our own standing character keep their bid.
    if (bid && (farenemies::shown_only(chr) || spectate::view_pinned(chr))) return 0;
    if (bid && g_state.active && g_state.invader && !g_state.leaving) {
        static bool told = false;
        if (!told) {
            told = true;
            LOG_INFO("[coop] Invading: our game bids the least for every enemy; the co-op players' games move them");
        }
        return kBidInvader;
    }
    uint32_t handle = 0;
    if (seamless_rules() && read32(chr + kChrNetHandle, &handle)) {
        const int lead = lead_mode(handle);
        if (lead >= 0) return lead == 1 ? kBidCap : 0;
    }
    if (!bid || !seamless_rules() || g_peer_spots.empty()) return bid;
    if (const int hold = attack_hold(chr)) return hold == 1 ? kBidCap : 0;
    game::Vec3 at{}, me{};
    if (!game::chr_position(chr, &at) || !game::position(&me, nullptr)) return bid;
    // Positions compare only within an area (the map id's top byte: the Undead Burg, Firelink Shrine and the Depths are
    // one); a player in another area (the Undead Asylum) stands in other coordinates and is near nothing here.
    const int area = (here_map() >> 24) & 0xFF;
    auto elsewhere = [area](const PeerSpot& p) { return p.map == -1 || ((p.map >> 24) & 0xFF) != area; };
    if (const uint32_t hold = change_hold(chr, at, me)) return hold;
    if (world::local_dead()) {
        for (const PeerSpot& p : g_peer_spots) {
            if (p.dead || p.invader || elsewhere(p) ||
                dist3(game::Vec3{p.pos[0], p.pos[1], p.pos[2]}, at) > kBidReach) {
                continue;
            }
            static std::set<uintptr_t> logged;
            if (logged.size() < 30 && logged.insert(chr).second) {
                LOG_INFO("[coop] Enemy %llX at (%.1f, %.1f, %.1f): we fell; a low bid from here while a standing "
                         "player is near it", hx(chr), at.x, at.y, at.z);
            }
            return kBidFallen;
        }
    }
    if (ai_off_here(chr)) {
        for (const PeerSpot& p : g_peer_spots) {
            if (p.invader || elsewhere(p) || dist3(game::Vec3{p.pos[0], p.pos[1], p.pos[2]}, at) > kBidReach) continue;
            static std::set<uintptr_t> logged;
            if (logged.size() < 30 && logged.insert(chr).second) {
                LOG_INFO("[coop] Enemy %llX at (%.1f, %.1f, %.1f): its AI is off in this game; the lowest bid from here "
                         "while another player is near it", hx(chr), at.x, at.y, at.z);
            }
            // The bid's high word (0xE56270 packs bid << 16 | index); the highest wins.
            return moved_here(chr) ? kBidAiOffKeep : kBidAiOff;
        }
    }
    const float mine = dist3(me, at);
    if (mine <= kBidReach) return bid;
    for (const PeerSpot& p : g_peer_spots) {
        if (p.dead || p.invader || elsewhere(p)) continue;
        const float theirs = dist3(game::Vec3{p.pos[0], p.pos[1], p.pos[2]}, at);
        if (theirs < mine) {
            static std::set<uintptr_t> logged;
            if (logged.size() < 30 && logged.insert(chr).second) {
                LOG_INFO("[coop] Enemy %llX at (%.1f, %.1f, %.1f): the lowest bid from here (we are %.0f m away, a player "
                         "in map %08X is %.0f m away)",
                         hx(chr), at.x, at.y, at.z, mine, p.map, theirs);
            }
            return kBidFar;
        }
    }
    return bid;
}

void note_sleeper_bid(uintptr_t chr, uint32_t bid);

uintptr_t hk_net_priority(uintptr_t chr, uintptr_t, uintptr_t, uintptr_t) {
    const uint32_t bid = net_priority(chr);
    if (chr == g_watch_chr) {
        g_watch_bid = bid;
        g_watch_bid_at = seconds();
    }
    note_sleeper_bid(chr, bid);
    return bid;
}

// Which game moves the Hellkite (1010300), with where it is: logged when that changes and every 60 s while it
// exists here, for the 2026-10-13 report (the dragon fell through the bridge after a rest). Every 10 s until 1.3.0
// filled a fifth of the 2026-10-25 host log with the same line.
constexpr int kWatchedEnemies[] = {1010300};

void track_watched_enemies() {
    static double last = 0;
    static int lines = 0;
    const double t = seconds();
    if (t - last < 0.5 || lines > 200 || !g_state.active || game::loading()) return;
    last = t;
    static std::map<int, std::pair<int, double>> seen;  // entity -> (control, last line)
    for (int entity : kWatchedEnemies) {
        const uintptr_t chr = chr_by_entity(entity);
        uintptr_t current = 0, own_ai = 0, net_ai = 0;
        uint32_t no_sync = 0;
        game::Vec3 at{}, me{};
        if (!chr || !read_ptr(chr + kChrManip, &current) || !read_ptr(chr + kChrOwnAi, &own_ai) ||
            !read_ptr(chr + kChrNetAi, &net_ai) || !game::chr_position(chr, &at)) {
            continue;
        }
        const int control = current == own_ai ? 1 : current == net_ai ? 2 : 0;
        auto& s = seen[entity];
        if (control == s.first && t - s.second < 60.0) continue;
        s = {control, t};
        game::position(&me, nullptr);
        read32(chr + kChrNoNetSync, &no_sync);  // SetNoNetSync (low byte)
        ++lines;
        LOG_INFO("[coop] Enemy %d: moved by %s, at (%.1f, %.1f, %.1f), %.0f m from us%s", entity,
                 control == 1 ? "this game (own AI)" : control == 2 ? "another game (network)" : "neither (?)", at.x,
                 at.y, at.z, dist3(me, at), (no_sync & 0xFF) ? ", no net sync" : "");
    }
}

// ---------------------------------------------------------------- enemies an event keeps asleep
// An ambush is a map event that switches an enemy's AI off at load and on again when its condition passes: the Undead
// Burg's hollow behind the crates (11015110: 1010102, attack 3000 once the player is within 5 m, then AI on). In the
// 2026-11-01 test it never jumped in any game, host or guest, alone or not: it stood a few seconds and then fought as a
// plain hollow, and no game logged its event's animation or its AI being switched on. So for each enemy whose AI an
// event switched off here: once we come within kSleeperNear, where that event stands (its line, the player its
// conditions test: 10000 ours, 10001 on another player's), the distance as its test takes it (EcTestDistance 0xBB6740 ->
// 0xD71480: four components, w included), our bid and who moves it; then any change of mover or AI while we are near.
// Remastered: an event instance's +0x20 is its run word's pointer, +0x30 its id (PTDE +0x28), +0x58 its player (PTDE
// +0x44; map-rules.md).
constexpr uintptr_t kEventPc = 0x20;      // PTDE 0x20
constexpr uintptr_t kEventId = 0x30;      // PTDE 0x28
constexpr uintptr_t kEventPlayer = 0x58;  // PTDE 0x44
constexpr float kSleeperNear = 8.0f;
struct Sleeper {
    uintptr_t chr = 0;
    uintptr_t ev = 0;  // the event instance that switched it off (alive while it runs; read guarded)
    int event = 0;
    double since = 0;
    bool told = false;
    int mover = -1;  // 1 this game, 2 another, 0 neither
    bool ai = false;
    uint32_t bid = 0;
    double bid_at = -100;
};
std::map<int, Sleeper> g_sleepers;  // entity -> sleeper
int g_sleeper_lines = 0;

// The position a distance test reads (chr+0x28 -> +0x1C -> +0x10: x, y, z, w). Remastered: the character's position
// getter (0x321B70, from its physics), all four words.
bool test_position(uintptr_t chr, float out[4]) {
    if (!chr) return false;
    alignas(16) float pos[4] = {};
    __try {
        const float* p = reinterpret_cast<ChrPositionFn>(va(kChrPosition))(chr, pos);
        for (int i = 0; i < 4; ++i) out[i] = p[i];
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

int mover_kind(uintptr_t chr) {
    uintptr_t current = 0, own_ai = 0, net_ai = 0;
    if (!read_ptr(chr + kChrManip, &current) || !read_ptr(chr + kChrOwnAi, &own_ai) ||
        !read_ptr(chr + kChrNetAi, &net_ai)) {
        return 0;
    }
    return current == own_ai ? 1 : current == net_ai ? 2 : 0;
}

void note_sleeper(int entity, uintptr_t chr, int state) {
    if (!state) {
        if (!g_cur_event || g_sleepers.size() >= 64) return;
        uint32_t id = 0;
        read32(g_cur_event + kEventId, &id);
        Sleeper s;
        s.chr = chr;
        s.ev = g_cur_event;
        s.event = static_cast<int>(id);
        s.since = seconds();
        g_sleepers[entity] = s;
        return;
    }
    const auto it = g_sleepers.find(entity);
    if (it == g_sleepers.end()) return;
    if (it->second.told && ++g_sleeper_lines <= 120) {
        LOG_INFO("[coop] Enemy %d: its AI is on again after %.1f s asleep", entity, seconds() - it->second.since);
    }
    g_sleepers.erase(it);
}

void note_sleeper_bid(uintptr_t chr, uint32_t bid) {
    if (g_sleepers.empty()) return;
    for (auto& [entity, s] : g_sleepers) {
        if (s.chr != chr) continue;
        s.bid = bid;
        s.bid_at = seconds();
        return;
    }
}

// The ambush of the 2026-11-01 report, looked at 3 s after every load: whether its event is already done here (its own
// flag, 11015110, a temporary one: a load at home clears it, but a guest takes the host's temporary flags with the
// host's map flags on arrival, and an event that finds it on ends at once with the crates broken and the hollow awake),
// and the hollow's AI.
struct Ambush {
    int event;
    int enemy;
};
constexpr Ambush kWatchedAmbushes[] = {{11015110, 1010102}};

void look_at_ambushes(const char* when) {
    static int lines = 0;
    for (const Ambush& a : kWatchedAmbushes) {
        const uintptr_t chr = chr_by_entity(a.enemy);
        if (!chr || lines >= 40) continue;
        ++lines;
        const int mover = mover_kind(chr);
        LOG_INFO("[coop] Ambush %d, %s: its event's flag is %s here; enemy %d's AI %s, moved by %s", a.event, when,
                 game::flag(a.event) ? "on (done: no ambush on this load)" : "off", a.enemy,
                 ai_off_here(chr) ? "off (waiting)" : "on", mover == 1 ? "this game" : mover == 2 ? "another game" : "neither");
    }
}

void track_sleepers() {
    static double last = 0;
    static bool was_loading = false;
    static double loaded_at = 0;
    const double t = seconds();
    // A load frees the characters and the events; the new map's events switch theirs off during or right after it.
    const bool loading = game::loading();
    if (loading && !was_loading) g_sleepers.clear();
    if (!loading && was_loading) {
        loaded_at = t;
        if (g_state.active) look_at_ambushes("as the load ended");
    }
    was_loading = loading;
    if (!loading && loaded_at > 0 && t - loaded_at >= 3.0) {
        loaded_at = 0;
        if (g_state.active) look_at_ambushes("3 s after the load");
    }
    if (loading || t - last < 0.5 || g_sleepers.empty() || !g_state.active) return;
    last = t;
    float me[4] = {};
    if (!test_position(game::player(), me)) return;
    for (auto it = g_sleepers.begin(); it != g_sleepers.end();) {
        Sleeper& s = it->second;
        if (chr_by_entity(it->first) != s.chr) {
            it = g_sleepers.erase(it);
            continue;
        }
        float at[4] = {};
        if (!test_position(s.chr, at)) {
            ++it;
            continue;
        }
        const float dx = me[0] - at[0], dy = me[1] - at[1], dz = me[2] - at[2], dw = me[3] - at[3];
        const float d3 = std::sqrt(dx * dx + dy * dy + dz * dz), d4 = std::sqrt(dx * dx + dy * dy + dz * dz + dw * dw);
        const int mover = mover_kind(s.chr);
        const bool ai = !ai_off_here(s.chr);
        char bid[24] = "none lately";
        if (t - s.bid_at <= 1.0) sprintf_s(bid, "%u", s.bid);
        if (d3 <= kSleeperNear && !s.told) {
            s.told = true;
            uintptr_t pc = 0;
            uint32_t player = 0;
            uint16_t line = 0xFFFF;
            if (read_ptr(s.ev + kEventPc, &pc) && pc >= 0x10000) {
                uint32_t v = 0;
                if (read32(pc, &v)) line = static_cast<uint16_t>(v & 0xFFFF);
            }
            read32(s.ev + kEventPlayer, &player);
            if (++g_sleeper_lines <= 120) {
                LOG_INFO("[coop] Enemy %d, asleep %.0f s (its AI switched off by event %d): we are %.1f m from it (%.2f as "
                         "the event's test counts, w %.2f / %.2f); the event is at line %d, testing player %d; AI here %s, "
                         "moved by %s, our bid %s", it->first, t - s.since, s.event, d3, d4, me[3], at[3],
                         line == 0xFFFF ? -1 : static_cast<int>(line), static_cast<int>(player), ai ? "on" : "off",
                         mover == 1 ? "this game" : mover == 2 ? "another game" : "neither", bid);
            }
        } else if (s.told && d3 <= 3 * kSleeperNear && (mover != s.mover || ai != s.ai) && ++g_sleeper_lines <= 120) {
            LOG_INFO("[coop] Enemy %d (asleep by event %d): now moved by %s, AI here %s; we are %.1f m from it, our bid %s",
                     it->first, s.event, mover == 1 ? "this game" : mover == 2 ? "another game" : "neither",
                     ai ? "on" : "off", d3, bid);
        }
        s.mover = mover;
        s.ai = ai;
        ++it;
    }
}

}  // namespace

// The boss fight's characters (the boss gauges: handles at MenuMan+0xF64 / +0xF78, -1 none): which game moves them,
// whether their AI is on in this game (Set Character AI State: ChrCtrl+0xC0 bit 0, 0xD6C3F0) and what this game bids,
// for the 2026-10-17 report. After a team wipe the guest walked into the Asylum Demon's hall first, and the demon
// then fought only while the host stood close to it and paused when the host walked away. Logged when that changes
// and every 10 s during the fight. The bosses an event woke in this game are followed too, gauge or not: a player
// waiting outside the fight has no gauge, but their game still runs the boss.
// Remastered: MenuMan's gauges at +0x1050 (two of 0x14: the name, then the handle at +4; 0x71CE40), so the handles at
// +0x1054 / +0x1068.
constexpr uintptr_t kMenuManVar = 0x1C88D98;   // PTDE 0x013786D0
constexpr uintptr_t kGaugeHandle1 = 0x1054;    // PTDE 0xF64
constexpr uintptr_t kGaugeHandle2 = 0x1068;    // PTDE 0xF78

// A character by its handle (ChrIns+4). The map's characters are in WorldChrMan's tables by the handle's index and
// slot; the players' (0x10044000 and on: ours, then the others') in its player list.
// Remastered (0x371460): the handle is ChrIns+8; the players WorldChrMan +0x38 count, +0x40 entries (0x38 each, the
// character first); the tables at +0x440 + index * 8, each {count, entries (+8), 0x38 each with the character first}.
uintptr_t chr_of_handle(uint32_t handle) {
    uintptr_t wcm = 0, table = 0, entries = 0, chr = 0;
    uint32_t count = 0;
    if (handle == 0xFFFFFFFF || !read_ptr(va(game::kWorldChrManVar), &wcm) || !wcm) return 0;
    // The players: WorldChrMan +0x38 count, +0x40 their entries (0x38 each, the character first; ours is entry 0).
    uint32_t players = 0;
    uintptr_t arr = 0;
    if (read32(wcm + 0x38, &players) && read_ptr(wcm + 0x40, &arr) && arr) {
        for (uint32_t i = 0; i < players && i < 8; ++i) {
            uintptr_t p = 0;
            uint32_t h = 0;
            if (read_ptr(arr + i * 0x38, &p) && p && read32(p + kChrHandle, &h) && h == handle) return p;
        }
    }
    const uint32_t index = (handle >> 14) & 0x3F, slot = handle & 0x3FFF;
    // The game's own bound on the table (0x371460, 0x3714B0): index < [[WorldChrMan+0x10]+0x18] + 2. A stale or
    // foreign handle past it has no character here (it used to read past the tables).
    uintptr_t sets = 0;
    uint32_t set_count = 0;
    if (!read_ptr(wcm + 0x10, &sets) || !sets || !read32(sets + 0x18, &set_count) ||
        static_cast<int32_t>(index) >= static_cast<int32_t>(set_count) + 2) {
        return 0;
    }
    if (!read_ptr(wcm + 0x440 + index * 8, &table) || !table || !read32(table, &count) || slot >= count ||
        !read_ptr(table + 8, &entries) || !read_ptr(entries + slot * 0x38, &chr)) {
        return 0;
    }
    return chr;
}
namespace {

void track_boss_control() {
    static double last = 0;
    static int lines = 0;
    const double t = seconds();
    if (t - last < 0.5 || lines > 300 || !g_state.active || game::loading()) return;
    last = t;
    static std::map<uintptr_t, std::pair<int, double>> seen;  // character -> (state, last line)
    // The characters: (character, entity or 0, gauge handle or -1).
    struct Followed {
        uintptr_t chr;
        int entity;
        uint32_t gauge;
    };
    std::vector<Followed> bosses;
    uintptr_t mm = 0;
    if (read_ptr(va(kMenuManVar), &mm) && mm) {
        for (uintptr_t off : {kGaugeHandle1, kGaugeHandle2}) {
            uint32_t h = 0xFFFFFFFF;
            if (!read32(mm + off, &h) || h == 0xFFFFFFFF) continue;
            if (const uintptr_t chr = chr_of_handle(h)) bosses.push_back({chr, 0, h});
        }
    }
    for (int entity : g_awake_bosses) {
        const uintptr_t chr = chr_by_entity(entity);
        if (!chr) continue;
        bool known = false;
        for (auto& b : bosses) {
            if (b.chr != chr) continue;
            b.entity = entity;
            known = true;
        }
        if (!known) bosses.push_back({chr, entity, 0xFFFFFFFF});
    }
    for (const Followed& b : bosses) {
        const uintptr_t chr = b.chr;
        uintptr_t current = 0, own_ai = 0, net_ai = 0, ctrl = 0;
        uint32_t engage = 0, authority = 0;
        uint8_t ai = 0;
        game::Vec3 at{}, me{};
        if (!read_ptr(chr + kChrManip, &current) || !read_ptr(chr + kChrOwnAi, &own_ai) ||
            !read_ptr(chr + kChrNetAi, &net_ai) || !read_ptr(chr + kChrCtrl, &ctrl) || !read8(ctrl + kCtrlAi, &ai) ||
            !game::chr_position(chr, &at)) {
            continue;
        }
        read32(chr + 0x164, &engage);     // PTDE 0xF4
        read32(chr + 0x2AC, &authority);  // PTDE 0x204
        const int control = current == own_ai ? 1 : current == net_ai ? 2 : 0;
        const int state = control * 2 + (ai & 1);
        auto& s = seen[chr];
        if (state == s.first && t - s.second < 10.0) continue;
        s = {state, t};
        game::position(&me, nullptr);
        ++lines;
        char name[48];
        if (b.entity) {
            sprintf_s(name, "%d%s", b.entity, b.gauge == 0xFFFFFFFF ? " (no gauge here)" : "");
        } else {
            sprintf_s(name, "%08X", b.gauge);
        }
        // The speed above which its copy jumps to an update instead of moving there (netrate.cpp; diagnostic). PTDE
        // reads the NetAIManipulator's +0x80; its Remastered twin is not mapped (netrate's), so none is printed.
        LOG_INFO("[coop] Boss %s: moved by %s, its AI %s in this game (engagement %u, authority %u), at (%.1f, %.1f, "
                 "%.1f), %.0f m from us",
                 name, control == 1 ? "this game (own AI)" : control == 2 ? "another game (network)" : "neither (?)",
                 (ai & 1) ? "on" : "off", engage, authority, at.x, at.y, at.z, dist3(me, at));
    }
}

}  // namespace

// Set Character AI State (0xD6C3F0: eax = entity, stdcall(state); from EMEVD 2004[01] at 0xBC299A and from Lua at
// 0xD5FDA4) on a boss (team 7): logged with the event that ran it and whether another player's game started that
// run (event sync), to see which run decides a boss's AI in each game (diagnostic).
// Which bosses' fights began in this game (awake_boss): a boss fight's events wake the boss when the fight begins
// (all but four of the bosses below: 1410802, 1510801, 1510811 and 1600800 are never switched on) and put it to
// sleep when it starts over. A run another game started can stop short of the switch in ours: a "wait for the
// animation to end" (the Taurus Demon's leap, 11015382) does not end on a copy the network moves, so a player far
// from the fight never got there and kept its fight going through a rest (2026-10-18). So the fight also counts as
// begun at an event animation on the boss (every one in the maps' events belongs to a fight), at our own boss gauge,
// and at a teammate's report of their gauge's boss.
// Remastered: 0x480CB0(rcx Lua events, edx entity, r8b state), called by EMEVD 2004[01] (0x7CE8B2) and Lua's
// EnableLogic (0x4ABD70).
constexpr uintptr_t kSetAiState = 0x480CB0;  // PTDE 0x00D6C3F0
constexpr uint32_t kBossTeam = 7;            // chr+0xD8 of a boss (PTDE chr+0x74)
using SetAiFn = uintptr_t (*)(uintptr_t lua, int entity, uintptr_t state, uintptr_t r9);
SetAiFn g_set_ai_orig = nullptr;
// The bosses with a health bar: the entities of every "Display Boss Health Bar" (2003[11]) in the maps' events,
// the DLC's included.
constexpr int kGaugeBosses[] = {1000800, 1010700, 1010750, 1010800, 1010801, 1100160, 1200800, 1200801,
                                1210401, 1210800, 1210820, 1210840, 1300800, 1310800, 1400800, 1410400,
                                1410600, 1410700, 1410802, 1500800, 1510650, 1510800, 1510801, 1510810,
                                1510811, 1600800, 1600810, 1700700, 1700800, 1800800, 1810800, 1810810};

bool detail::gauge_boss(int entity) {
    return std::find(std::begin(kGaugeBosses), std::end(kGaugeBosses), entity) != std::end(kGaugeBosses);
}

namespace {

void mark_awake(int entity, const char* why) {
    if (!gauge_boss(entity) || !g_awake_bosses.insert(entity).second) return;
    LOG_INFO("[coop] Boss %d: its fight began in this game (%s)", entity, why);
}

// A rest rebuilds characters, so a remembered answer is checked again before it is used.
int gauge_boss_of(uintptr_t chr) {
    if (!chr) return 0;
    const auto it = g_boss_of_chr.find(chr);
    if (it != g_boss_of_chr.end() && chr_by_entity(it->second) == chr) return it->second;
    for (int e : kGaugeBosses) {
        if (chr_by_entity(e) != chr) continue;
        g_boss_of_chr[chr] = e;
        return e;
    }
    return 0;
}

bool chr_dead(uintptr_t chr) {
    int32_t hp = 1;
    return chr && read(chr + kChrHp, &hp) && hp <= 0;
}

// The boss of our first boss gauge (0 none), checked twice a second. A gauge whose boss is dead is no fight: a player
// far from the Bell Gargoyles' fight had the second gargoyle's entry run end after the fight, and its game showed that
// dead gargoyle's empty gauge when they walked up; their report told every game a boss fight was on (2026-10-25,
// 11:41). The game takes a gauge down itself when its fight is won; one whose bosses have all been dead for 10 s is
// taken down here (MenuMan +0xF60, two slots of 0x14: as the game's own clearing, 0xC2A460).
// Remastered: the slots at +0x1050 (the clearing is inlined).
constexpr uintptr_t kGaugeSlots = 0x1050;  // PTDE 0xF60
int g_own_gauge_boss = 0;
double g_dead_gauge_since = 0;

void own_gauge_tick() {
    static double last = 0;
    const double t = seconds();
    if (t - last < 0.5) return;
    last = t;
    g_own_gauge_boss = 0;
    uintptr_t mm = 0;
    if (game::loading() || !read_ptr(va(kMenuManVar), &mm) || !mm) {
        g_dead_gauge_since = 0;
        return;
    }
    int shown = 0, dead = 0;
    for (uintptr_t off : {kGaugeHandle1, kGaugeHandle2}) {
        uint32_t h = 0xFFFFFFFF;
        if (!read32(mm + off, &h) || h == 0xFFFFFFFF) continue;
        ++shown;
        const uintptr_t chr = chr_of_handle(h);
        const int entity = gauge_boss_of(chr);
        if (chr_dead(chr)) {
            ++dead;
            continue;
        }
        if (!entity) continue;
        if (!g_own_gauge_boss) g_own_gauge_boss = entity;
        mark_awake(entity, "our boss gauge");
    }
    if (!shown || dead < shown) {
        g_dead_gauge_since = 0;
        return;
    }
    if (g_dead_gauge_since == 0) g_dead_gauge_since = t;
    if (t - g_dead_gauge_since < 10.0) return;
    g_dead_gauge_since = 0;
    for (uintptr_t slot = 0; slot < 2; ++slot) {
        const uintptr_t s = mm + kGaugeSlots + slot * 0x14;
        const int32_t none = -1, zero = 0;
        const uint8_t off = 0;
        write(s, &none, 4);
        write(s + 4, &none, 4);
        write(s + 8, &zero, 4);
        write(s + 0xC, &zero, 4);
        write(s + 0x10, &off, 1);
    }
    LOG_INFO("[coop] Boss gauge taken down: its boss has been dead for 10 s (the fight's own end did not come here)");
}

}  // namespace

int own_gauge_boss() { return g_own_gauge_boss; }

bool gauge_boss_dead(uint32_t handle) { return chr_dead(chr_of_handle(handle)); }

namespace {

// Diagnostic for the 2026-10-25 report (Solaire, summoned by the host, swung at a guest who came near him, neither
// hurting the other): while an NPC is in the party, each entry's character type (+0x70) and team (+0x74, the relation
// table's row; 0xE68C80 may answer otherwise) whenever they change.
// Remastered: the party's entries at +0x1C (six of 0x14: handle, type; PTDE four at +0x18); type +0xD4, team +0xD8.
constexpr uintptr_t kPartyEntries = 0x1C;  // PTDE 0x18
constexpr uintptr_t kChrType = 0xD4;       // PTDE 0x70
void party_team_tick() {
    static double last = 0;
    static std::string logged;
    static int lines = 0;
    const double t = seconds();
    if (t - last < 1.0 || lines >= 40) return;
    last = t;
    const uintptr_t gm = game::game_man();
    uintptr_t party = 0;
    if (!g_state.active || game::loading() || !gm || !read_ptr(gm + game::kGmParty, &party) || party < 0x10000) return;
    std::string line;
    bool npc = false;
    for (uint32_t i = 0; i < static_cast<uint32_t>(partylist::entries()); ++i) {
        uint32_t handle = 0xFFFFFFFF, type = 0, chr_type = 0, team = 0;
        if (!read32(party + kPartyEntries + i * 0x14, &handle) || handle == 0xFFFFFFFF) continue;
        read32(party + kPartyEntries + i * 0x14 + 4, &type);
        const uintptr_t chr = chr_of_handle(handle);
        if (chr) {
            read32(chr + kChrType, &chr_type);
            read32(chr + kChrTeam, &team);
        }
        npc |= type == 2;
        char e[64];
        std::snprintf(e, sizeof(e), "%s[%u] %s chr type %u team %u", line.empty() ? "" : ", ", i,
                      chr == game::player() ? "us" : type == 2 ? "NPC" : "player", chr_type, team);
        line += e;
    }
    if (!npc || line == logged) return;
    logged = line;
    ++lines;
    LOG_INFO("[coop] Party teams: %s", line.c_str());
}

int action_of(uintptr_t chr);
int entity_of_chr(uintptr_t chr) {
    uint32_t e = 0;
    return chr && read32(chr + kChrEntity, &e) ? static_cast<int>(e) : 0;
}

// How a lizard went from standing to disabled. Its own burrowing sets the disable bit without the game's disable call
// (0xE69A40: edi = character, stdcall(disabled)); the world's events that keep a lizard gone use that call (tested
// 2026-11-29: the Undead Burg lizard, killed in the host's world, by 11015130 and 11010710 at a load), and so does our
// hide_lizard. The burrowing action read at ctrl+0x350 told them apart until a character is made again (a rest's, or
// ours below): its new controller keeps the animation elsewhere, and that field stood at a stale value ("animation
// 500" through a burrowing), so the escapes of every lizard a rest had made again went unseen. An escape now is a
// disable that came without that call.
// Remastered: 0x325B20(rcx chr, dl disabled), the same toggle of [chr+0x18]+0x20 bit 0.
constexpr uintptr_t kSetDisabledFn = 0x325B20;  // PTDE 0x00E69A40
using SetDisabledFn = uintptr_t (*)(uintptr_t chr, uintptr_t disabled, uintptr_t r8, uintptr_t r9);
SetDisabledFn g_set_disabled_orig = nullptr;
std::map<uintptr_t, double> g_lizard_called_off;  // lizard character -> when the game's disable call last hid it

void note_disable(uintptr_t chr, uint32_t disabled, uintptr_t ret);

// PTDE's naked hook passed edi, the argument and the return address on; here the detour has them as arguments.
uintptr_t hk_set_disabled(uintptr_t chr, uintptr_t disabled, uintptr_t r8, uintptr_t r9) {
    note_disable(chr, static_cast<uint32_t>(disabled & 0xFF), reinterpret_cast<uintptr_t>(_ReturnAddress()));
    return g_set_disabled_orig(chr, disabled, r8, r9);
}

// Every crystal lizard (model c3300) in the game's maps, where the map places it (MSB).
struct Lizard {
    int entity;
    float x, y, z;
};
constexpr Lizard kCrystalLizards[] = {
    {1010400, 59.19f, 17.21f, -123.3f},    {1200400, 162.0f, -35.44f, -58.5f},     {1210200, 847.6f, -354.05f, 726.2f},
    {1210201, 891.61f, -311.96f, 790.96f}, {1210202, 950.26f, -370.19f, 956.52f},  {1210203, 890.93f, -454.13f, 911.8f},
    {1210204, 954.42f, -305.21f, 802.61f}, {1300500, 31.14f, -122.0f, 286.34f},    {1300501, 30.55f, -121.67f, 288.79f},
    {1310400, 34.0f, -234.4f, -23.0f},     {1320201, -334.36f, -262.44f, 137.57f}, {1320202, -329.86f, -262.36f, 138.06f},
    {1320203, -327.92f, -262.13f, 140.62f}, {1320204, -340.89f, -261.5f, 143.02f}, {1320205, -321.71f, -251.64f, 131.3f},
    {1320206, -317.32f, -261.49f, 109.75f}, {1320207, -331.01f, -292.18f, 125.13f}, {1320208, -328.31f, -292.34f, 124.13f},
    {1320209, -350.39f, -249.65f, 110.11f}, {1320210, -336.12f, -244.76f, 126.7f}, {1410110, 285.15f, -360.18f, 196.15f},
    {1700450, 300.58f, 372.82f, 509.6f},   {1700451, 231.88f, 160.49f, 725.59f},  {1700452, 230.77f, 160.12f, 727.89f},
    {1700453, 231.2f, 160.27f, 726.67f}};
// NpcThinkParam 330000 and 330001 (every lizard's): eye_dist 30 all around (eye_angY 180), ear_dist 10.
constexpr float kLizardSight = 30.0f;
constexpr double kLizardReturnQuiet = 15.0;  // after a return, older lists that still name it are not taken
std::set<int> g_escaped_lizards;             // the session's
std::map<int, uintptr_t> g_lizards_standing;  // entity -> our character, seen alive and enabled since our last load
std::map<int, double> g_lizard_returned;      // entity -> when the host's word brought it back
std::vector<int> g_lizards_to_make;           // to be made again on the next frame

const Lizard* crystal_lizard(int entity) {
    for (const Lizard& l : kCrystalLizards) {
        if (l.entity == entity) return &l;
    }
    return nullptr;
}

void note_disable(uintptr_t chr, uint32_t disabled, uintptr_t ret) {
    if (!(disabled & 0xFF) || !chr) return;
    const int e = entity_of_chr(chr);
    if (!crystal_lizard(e)) return;
    int32_t hp = 0;
    if (!read(chr + kChrHp, &hp) || hp <= 0) return;
    if (g_lizard_called_off.size() > 64) g_lizard_called_off.clear();
    g_lizard_called_off[chr] = seconds();
    uint32_t ev = 0;
    if (g_cur_event) read32(g_cur_event + kEventId, &ev);
    static int lines = 0;
    if (++lines <= 20) {
        LOG_INFO("[coop] Crystal lizard %d disabled by the game's call (%s %d, caller %llX): no escape", e,
                 g_cur_event ? "event" : "no map event", static_cast<int>(ev), hx(ret));
    }
}

// The game's disable ([[chr+0xC]+0x14] bit 0: the escape's, the event command's and 0xE69A40's). Remastered:
// [chr+0x18]+0x20 bit 0.
constexpr uintptr_t kChrSub = 0x18;          // PTDE 0xC
constexpr uintptr_t kSubDisabled = 0x20;     // PTDE 0x14
bool chr_disabled(uintptr_t chr) {
    uintptr_t sub = 0;
    uint8_t flags = 0;
    return read_ptr(chr + kChrSub, &sub) && sub && read8(sub + kSubDisabled, &flags) && (flags & 1);
}

// Set Character AI State (0xD6C3F0: eax = entity, stdcall(on)), past our hook (no "switched" lines for it).
// Remastered: 0x480CB0's rcx (the Lua events) is not read (it takes WorldChrMan itself), so none is passed.
void set_ai_state(int entity, int on) {
    const SetAiFn fn = g_set_ai_orig ? g_set_ai_orig : reinterpret_cast<SetAiFn>(va(kSetAiState));
    __try {
        fn(0, entity, static_cast<uintptr_t>(on & 0xFF), 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// A standing copy of an escaped lizard, gone as the escape leaves it: disabled, and its AI off. The escape's own
// lizard keeps its AI but stands held in its burrowing; a copy we hide stands in the open, and its AI walked it
// with no collision: one fell to its death in a test (2026-11-29, Darkroot Basin), and the world's event gave its
// drop as for a kill.
void hide_lizard(uintptr_t chr, int entity) {
    disable_chr(chr);
    set_ai_state(entity, 0);
}

// A rest makes the world's enemies again (WorldChrMan's world reset, +0x2CC: 0xE43F70 for each map block, which calls
// 0xE64070), each from the map like a load, but not one whose slot is busy ([chr+0xC]+8 non-zero): an escaped lizard's
// is 2 from its burrowing on, so a rest leaves it gone (tested). The same steps for one character, the reset's order:
// 0xDC7990 on its attachment (the [0x137D6BC]+0x34 list entry whose +0x1C is chr+4), 0xE63980 (edi = the block's list:
// out of its slot, the slot cleared, its disable too), 0xE662B0 (ecx = the slot, edx = block +0x10, edi = block +0x18:
// the character made again from the map's part), 0xE65E60 (eax = the slot, ecx = block +0x18: set up), then its vt+0x3C
// and vt+0x33C as 0xE43F70 does after. Block records: WorldChrMan +0x20, +0x1C of them, 0x98 bytes each: +4 the block,
// +0x3C {count, slots of 0x20: the character first}, +0x6C. The new character, 0 when it could not be made.
// Remastered (the world reset 0x370820 -> 0x36AB40 for each record -> 0x33F2D0 for each character, all in the clear):
// records WorldChrMan +0x28 count / +0x30, 0xE8 each: +8 the block, +0x48 {count, +8 slots of 0x38: the character
// first}, +0xA0; block +0x20 (PTDE +0x10), +0x28 (+0x18), +0x58 (+0x2C), +0x60 the active byte (+0x34). The steps:
// 0x3FB2A0(ItemMan, handle, 0) releases the attachment (the record loop does it so, 0x36ABCB: it finds the entry
// itself), 0x33F580(list, chr) takes it out of its slot, 0x33AFA0(factory, chr, slot, block +0x20, block +0x28, index)
// makes it, 0x33B5B0(factory, made, block +0x20, block +0x28, index) sets it up, then vt+0x78(made, 0x15E6B0's,
// block +0x58) and vt+0x688(made, record +0xA0) as 0x36AB40 does after. The factory is a stack object that holds only
// ChrInsFactory's vtable: 0x33F2D0 has an Arxan stub (0x33AAD0, its clear code in the runtime image) write that vtable
// into a stack slot and pass the slot; we build the same object. The make and set-up are Arxan stubs whose bodies are
// obfuscated in its own section, so their arguments are read from 0x33F2D0's calls (0x33F3A8, 0x33F3DB): runtime check.
// The reset also sets bit 3 of the new character's +0x526 (PTDE +0x3C6, at 0xE64181) after the set-up; PTDE's steps
// leave it as they found it, and so do these.
constexpr uintptr_t kItemManVarForAttach = 0x1C7A0C8;  // PTDE 0x0137D6BC (the attachment list's owner)
constexpr uintptr_t kChrAttachRelease = 0x3FB2A0;      // PTDE 0x00DC7990 (here: by handle)
constexpr uintptr_t kChrOutOfSlot = 0x33F580;          // PTDE 0x00E63980
constexpr uintptr_t kChrMake = 0x33AFA0;               // PTDE 0x00E662B0
constexpr uintptr_t kChrSetUp = 0x33B5B0;              // PTDE 0x00E65E60
constexpr uintptr_t kChrMakeArgs = 0x15E6B0;           // PTDE 0x013783C0 ([p+8] -> [p] -> +0x28); here its getter
constexpr uintptr_t kChrInsFactoryVt = 0x1321060;      // RTTI .?AVChrInsFactory@NS_FRPG@@
constexpr uintptr_t kWcmRecCount = 0x28, kWcmRecs = 0x30, kRecSize = 0xE8;  // PTDE 0x1C / 0x20 / 0x98
constexpr uintptr_t kRecBlock = 8, kRecList = 0x48, kRecA0 = 0xA0;           // PTDE 4 / 0x3C / 0x6C
constexpr uintptr_t kBlockB20 = 0x20, kBlockSpawn = 0x28, kBlockB58 = 0x58, kBlockActive = 0x60;
constexpr uintptr_t kSlotSize = 0x38;  // PTDE 0x20

using AttachReleaseFn = void (*)(uintptr_t item_man, uint32_t handle, uint32_t zero);
using OutOfSlotFn = void (*)(uintptr_t list, uintptr_t chr);
using ChrMakeFn = uintptr_t (*)(uintptr_t* factory, uintptr_t chr, uintptr_t slot, uint32_t b20, uintptr_t spawn,
                                uint32_t index);
using ChrSetUpFn = void (*)(uintptr_t* factory, uintptr_t made, uint32_t b20, uintptr_t spawn, uint32_t index);
using GetPtrFn = uintptr_t (*)();

uintptr_t make_again(uintptr_t chr, uintptr_t rec, uintptr_t list, uintptr_t slot, uint32_t index, uintptr_t block) {
    uintptr_t spawn = 0, b58 = 0, ra0 = 0, item_man = 0, made = 0;
    uint32_t b20 = 0, handle = 0;
    if (!read_ptr(block + kBlockSpawn, &spawn) || !spawn || !read32(block + kBlockB20, &b20)) return 0;
    read(block + kBlockB58, &b58, 4);
    read_ptr(rec + kRecA0, &ra0);
    __try {
        if (read_ptr(va(kItemManVarForAttach), &item_man) && item_man && read32(chr + kChrHandle, &handle)) {
            reinterpret_cast<AttachReleaseFn>(va(kChrAttachRelease))(item_man, handle, 0);
        }
        reinterpret_cast<OutOfSlotFn>(va(kChrOutOfSlot))(list, chr);
        uintptr_t factory = va(kChrInsFactoryVt);
        made = reinterpret_cast<ChrMakeFn>(va(kChrMake))(&factory, chr, slot, b20, spawn, index);
        if (!made) return 0;
        factory = va(kChrInsFactoryVt);
        reinterpret_cast<ChrSetUpFn>(va(kChrSetUp))(&factory, made, b20, spawn, index);
        const uintptr_t a1 = reinterpret_cast<GetPtrFn>(va(kChrMakeArgs))();
        uintptr_t vt = 0, f78 = 0, f688 = 0;
        if (read_ptr(made, &vt) && vt && read_ptr(vt + 0x78, &f78) && read_ptr(vt + 0x688, &f688)) {  // PTDE 0x3C / 0x33C
            reinterpret_cast<void (*)(uintptr_t, uintptr_t, uint32_t)>(f78)(made, a1, static_cast<uint32_t>(b58));
            reinterpret_cast<void (*)(uintptr_t, uintptr_t)>(f688)(made, ra0);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    return made;
}

uintptr_t make_chr_again(uintptr_t chr) {
    uintptr_t wcm = 0, recs = 0;
    uint32_t n = 0;
    if (!chr || !read_ptr(va(game::kWorldChrManVar), &wcm) || !wcm || !read32(wcm + kWcmRecCount, &n) ||
        !read_ptr(wcm + kWcmRecs, &recs) || !recs || n > 64) {
        return 0;
    }
    for (uint32_t b = 0; b < n; ++b) {
        const uintptr_t rec = recs + b * kRecSize;
        uint32_t count = 0;
        uintptr_t slots = 0, block = 0;
        uint8_t active = 0;
        if (!read32(rec + kRecList, &count) || !read_ptr(rec + kRecList + 8, &slots) || !slots ||
            !read_ptr(rec + kRecBlock, &block) || !block || count > 4096) {
            continue;
        }
        for (uint32_t i = 0; i < count; ++i) {
            uintptr_t c = 0;
            if (!read_ptr(slots + i * kSlotSize, &c) || c != chr) continue;
            if (!read8(block + kBlockActive, &active) || !active) return 0;
            return make_again(chr, rec, rec + kRecList, slots + i * kSlotSize, i, block);
        }
    }
    return 0;
}

}  // namespace

void clear_escaped_lizards(const char* why) {
    g_lizards_standing.clear();
    g_lizards_to_make.clear();
    if (g_escaped_lizards.empty()) return;
    LOG_INFO("[coop] Crystal lizards: %u escaped one(s) forgotten (%s)", static_cast<unsigned>(g_escaped_lizards.size()),
             why);
    g_escaped_lizards.clear();
}

namespace {

void make_returned_lizards() {
    for (int e : g_lizards_to_make) {
        const uintptr_t chr = chr_by_entity(e);
        if (!chr || chr_dead(chr) || !chr_disabled(chr)) continue;  // not loaded here, or it stands already
        const uintptr_t made = make_chr_again(chr);
        game::Vec3 at{};
        if (made) game::chr_position(made, &at);
        LOG_INFO("[coop] Crystal lizard %d is back here: %s (at (%.1f, %.1f, %.1f), %s)", e,
                 made ? "made again from the map, as a rest makes the world's enemies" : "COULD NOT be made again",
                 at.x, at.y, at.z, made && !chr_disabled(made) ? "standing" : "still gone");
    }
    g_lizards_to_make.clear();
}

}  // namespace

bool lizards_tick(bool in_session) {
    if (!in_session) {
        clear_escaped_lizards("no session");
        return false;
    }
    if (game::loading() || !game::player()) {
        g_lizards_standing.clear();
        return false;
    }
    if (!g_lizards_to_make.empty()) make_returned_lizards();
    static double last = 0;
    const double t = seconds();
    if (t - last < 0.25) return false;
    last = t;
    bool grew = false;
    for (const Lizard& l : kCrystalLizards) {
        const int e = l.entity;
        const uintptr_t chr = chr_by_entity(e);
        if (!chr || chr_dead(chr)) {
            g_lizards_standing.erase(e);
            continue;
        }
        const auto seen = g_lizards_standing.find(e);
        if (!chr_disabled(chr)) {
            if (g_escaped_lizards.count(e)) {
                hide_lizard(chr, e);
                LOG_INFO("[coop] Crystal lizard %d stood here after it escaped in the session: hidden as its escape does "
                         "(its AI off)", e);
                g_lizards_standing.erase(e);
            } else {
                g_lizards_standing[e] = chr;
            }
            continue;
        }
        // Gone from standing to disabled while alive, the same character, and not by the game's disable call: it
        // burrowed here. A lizard the world's event disables at its spot after a load (one killed in the host's world,
        // whose copy a guest's load made whole for a moment) is no escape: the first test counted the Undead Burg's.
        if (seen != g_lizards_standing.end()) {
            const auto call = g_lizard_called_off.find(chr);
            const bool called = call != g_lizard_called_off.end() && seconds() - call->second < 2.0;
            if (seen->second == chr && !called && g_escaped_lizards.insert(e).second) {
                game::Vec3 at{};
                game::chr_position(chr, &at);
                LOG_INFO("[coop] Crystal lizard %d escaped here at (%.1f, %.1f, %.1f) (action %d, moved by %s): the "
                         "other games are told", e, at.x, at.y, at.z, action_of(chr), mover(chr));
                grew = true;
            }
            g_lizards_standing.erase(seen);
        }
    }
    return grew;
}

std::vector<int> escaped_lizards() { return std::vector<int>(g_escaped_lizards.begin(), g_escaped_lizards.end()); }

void note_escaped_lizards(const int32_t* entities, size_t count, const char* from) {
    const double t = seconds();
    for (size_t k = 0; k < count; ++k) {
        const int e = entities[k];
        if (!crystal_lizard(e) || g_escaped_lizards.count(e)) continue;
        const auto r = g_lizard_returned.find(e);
        if (r != g_lizard_returned.end() && t - r->second < kLizardReturnQuiet) continue;  // a list from before it
        g_escaped_lizards.insert(e);
        LOG_INFO("[coop] Crystal lizard %d escaped in %s's game: gone here too", e, from);
    }
}

std::vector<int> lizards_free_to_return(int* kept) {
    std::vector<int> out;
    if (kept) *kept = 0;
    // The standing players: ours, and the others as their games report them (invaders too: a lizard sees anyone).
    struct Seer {
        game::Vec3 at;
        int area;
    };
    std::vector<Seer> seers;
    game::Vec3 me{};
    if (!world::local_dead() && !game::loading() && game::position(&me, nullptr)) {
        seers.push_back({me, static_cast<int>((here_map() >> 24) & 0xFF)});
    }
    for (const PeerSpot& p : g_peer_spots) {
        if (p.dead || p.map == -1) continue;
        seers.push_back({game::Vec3{p.pos[0], p.pos[1], p.pos[2]}, (p.map >> 24) & 0xFF});
    }
    for (int e : g_escaped_lizards) {
        const Lizard* l = crystal_lizard(e);
        if (!l) continue;
        const int area = (e / 100000) % 100;
        const game::Vec3 spot{l->x, l->y, l->z};
        float nearest = -1;
        for (const Seer& s : seers) {
            if (s.area != area) continue;
            const float d = dist3(s.at, spot);
            if (nearest < 0 || d < nearest) nearest = d;
        }
        if (nearest >= 0 && nearest <= kLizardSight) {
            if (kept) ++*kept;
            LOG_INFO("[coop] Crystal lizard %d stays gone: a player is %.0f m from its spot (it sees %.0f m)", e, nearest,
                     kLizardSight);
            continue;
        }
        out.push_back(e);
    }
    return out;
}

void test_remake(int entity) {
    const uintptr_t chr = chr_by_entity(entity);
    const uintptr_t made = make_chr_again(chr);
    game::Vec3 at{};
    if (made) game::chr_position(made, &at);
    LOG_INFO("[diag] remake %d: chr %llX -> %llX at (%.1f, %.1f, %.1f), %s", entity, hx(chr), hx(made), at.x, at.y, at.z,
             made ? (chr_disabled(made) ? "disabled" : "standing") : "not made");
}

void lizards_return(const int32_t* entities, size_t count, const char* why) {
    const double t = seconds();
    for (size_t k = 0; k < count; ++k) {
        const int e = entities[k];
        if (!crystal_lizard(e)) continue;
        g_lizard_returned[e] = t;
        g_lizards_standing.erase(e);
        if (g_escaped_lizards.erase(e)) LOG_INFO("[coop] Crystal lizard %d comes back (%s)", e, why);
        if (std::find(g_lizards_to_make.begin(), g_lizards_to_make.end(), e) == g_lizards_to_make.end()) {
            g_lizards_to_make.push_back(e);
        }
    }
}

void note_teammate_boss(int entity) {
    const uintptr_t chr = gauge_boss(entity) ? chr_by_entity(entity) : 0;
    if (chr && !chr_dead(chr)) mark_awake(entity, "a teammate's boss gauge");
}

int host_hp_report(uintptr_t chr) { return chr ? host_reported_hp(chr) : -1; }

void gauge_boss_chrs(std::vector<uintptr_t>* out) {
    for (int e : kGaugeBosses) {
        if (const uintptr_t chr = chr_by_entity(e)) out->push_back(chr);
    }
}

namespace {

// A boss with no one to fight while its fight goes on. After the host fell to the Bell Gargoyles, the guest's game took
// the second gargoyle, which walked back toward its perch past the guest and fought only once the guest hit it
// (2026-10-25, 11:38-11:40). From 1.3.0 to 1.4.0 every boss this game took from another game was turned on our player
// at once (at most every 10 s): bosses that changed hands every 3 to 9 s turned and jerked in fights that had nothing
// wrong with them, onto our player instead of the target their AI had chosen. Now the AI keeps its own target. Only a
// boss this game moves that has had no target for kNoTargetGrace is turned, while its AI is on, no event animation
// plays on it, no attack, and our player stands within kNoTargetReach of it: no target is the AI's target -1 (0xCE3710,
// thiscall(chr), what the events' "Character Target State" test reads: an entity id, see chr_of_target) or a character
// that is dead or gone. It is turned on our player with the event scripts' ForceChangeTarget (0xD61E00:
// stdcall(entity, target), the target 10000 = the local player; ret 8), at most once every kNoTargetRetry per boss.
// Remastered: ForceChangeTarget 0x486F60(rcx Lua events, edx entity, r8d target) (rcx is not read: it takes
// WorldChrMan itself); the target 0x5CB810(rcx chr).
constexpr uintptr_t kForceChangeTarget = 0x486F60;  // PTDE 0x00D61E00
constexpr uintptr_t kTargetOf = 0x5CB810;           // PTDE 0x00CE3710
constexpr double kNoTargetGrace = 4.0;
constexpr double kNoTargetRetry = 15.0;
constexpr float kNoTargetReach = 40.0f;
struct NoTarget {
    double since = -1;  // when it was first seen with no target (-1: it has one)
    double turned = -100;
};
std::map<uintptr_t, NoTarget> g_no_target;  // chr -> its target watch

bool force_change_target(int entity, int target) {
    __try {
        return static_cast<uint8_t>(reinterpret_cast<uintptr_t (*)(uintptr_t, int, int)>(va(kForceChangeTarget))(
                   0, entity, target)) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The AI's target, as a handle (-1 none, or the AI could not be read).
uint32_t target_of(uintptr_t chr) {
    __try {
        return static_cast<uint32_t>(reinterpret_cast<uintptr_t (*)(uintptr_t)>(va(kTargetOf))(chr));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0xFFFFFFFF;
    }
}

// The character an AI's target names. 0xCE3710 gives the target's event entity id, not a handle: the target accessor's
// vtable +0x50 (0xCB6780) asks the character's vtable +0x254, ChrIns+0x208, and PlayerIns says 10000 for the local
// player (0x470E10), as the events' entity ids do. Until the 2026-11-02 evening test it was looked up as a handle,
// which found no one for any target at all: the no-target nudge took every boss fighting a player for one fighting
// no one and turned it onto the player of the game that moved it, every 15 s and in the middle of an attack too (the
// Asylum Demon switching between the two players mid-swing and missing both).
// Remastered: the players WorldChrMan +0x38 count / +0x40 entries of 0x38 (PTDE +0x24 / +0x28, 0x20), the entity id
// ChrIns+0x2B0.
uintptr_t chr_of_target(uint32_t id) {
    if (id == 0xFFFFFFFF || id == 0) return 0;
    if (id == 10000) return game::player();
    uintptr_t wcm = 0, arr = 0;
    uint32_t players = 0;
    if (read_ptr(va(game::kWorldChrManVar), &wcm) && wcm && read32(wcm + 0x38, &players) && read_ptr(wcm + 0x40, &arr) &&
        arr) {
        for (uint32_t i = 1; i < players && i < 8; ++i) {
            uintptr_t p = 0;
            uint32_t e = 0;
            if (read_ptr(arr + i * 0x38, &p) && p && read32(p + kChrEntity, &e) && e == id) return p;
        }
    }
    return chr_by_entity(static_cast<int>(id));
}

// The animation a character plays now, by id: ActionCtrl+0x60 (ActionCtrl = ChrCtrl+0x2C; game::chr_action). It was read
// as ChrCtrl+0x350, the same field only in a character as a load makes it: one a rest makes again has its ActionCtrl
// elsewhere, and +0x350 read stale memory for the rest of its life (2026-11-29). Found in the 2026-10-29 test 4 by a scan of the Asylum Demon for values in its attack range: both took 3000,
// 3007, 3010, 3004, 3002, 3008, 3005, 3006 in turn through the fight and left that range between attacks, in the
// game that moved the demon and in the other game's copy alike. ActionCtrl+0x4F8 and +0x518 took each attack first
// (the AI's request; +0x518 kept the last attack), so +0x60 is the one playing. [ChrCtrl+0x214], which the enemy
// network sample (0xE45340) sends when set, held -1 all fight; the layer-0 clip index (game::anim_state) stayed 0
// and showed only scripted animations.
int action_of(uintptr_t chr) { return game::chr_action(chr); }

// The animation a layer of the character plays, as the game's animation controller says (ChrCtrl+0x2C, 0xE2C030: edi =
// layer, stdcall(controller)); the FPS Unlock's `anim` reads the player's so. -1 none or unreadable.
// Remastered: game::anim_state makes the same call (0x3853C0 on ChrCtrl+0x48), so it is used here.
int anim_layer(uintptr_t chr, int layer) { return chr ? static_cast<int>(game::anim_state(chr, layer)) : -1; }

// Attacks and grabs: 3000-4999 in every boss's animation list (the Asylum Demon's TAE: 3000-3023 and 3500).
bool attack_action(int id) { return id >= 3000 && id < 5000; }

// When an enemy changes hands, the game that takes it decides its next move at once: the move under way stops part
// way and another begins, in every game, as the new game moves both copies. Players saw the Asylum Demon break off
// attacks in all three 2026-10-29 tests, in the wind-up mostly, but once in mid-air in its jumping slam: a second
// after it landed from its perch, when the guest under it outbid the host whose game had run the leap, and in fights
// in which it changed hands every 3 to 9 s (the session host hands enemies out every 3 s; with neither game's copy
// more engaged, the bids differ only by nearness). The user's rule: bids, targets and turning stay as the game has
// them; an attack animation the moving game's AI began plays to its natural end before the enemy changes hands. Each
// animation counts alone: a chain of attacks is a chain of animations, each of which plays out. So while an enemy's
// animation is an attack, the game that moves it bids the cap (0x7FFF; 0xE56270 packs bid << 16) and every other
// game, whose copy plays the same attack from the network, bids nothing: a bid sent before the attack began still
// loses. This comes before every other rule (a player who fell, a copy far away): a fallen player's game finishes
// the swing. One animation holds the enemy at most kAttackHold, against a value that never changes: the same attack
// played again reads as one, and the 2026-10-29 cap of 8 s let the Asylum Demon change hands 5.7 s into its second
// jumping slam in a row (3008 twice, 12.6 s; attacks there ran 0.6 to 6.9 s, three 3005s in a row 12 s). An enemy
// whose AI is off attacks nothing.
constexpr double kAttackHold = 20.0;
constexpr double kAttackQuiet = 1.0;  // another game's attack holds while its updates for the copy come this often
// A thrower's throws one after another read as one long attack (the Undead Burg's c2540 firebomb hollows, 3008): a far
// player's game kept such an enemy through 20 s of throws, while it threw at nobody in reach and the near player's game
// bid nothing (user 2026-11-22, the Death Knell test: one of three throwers stayed with the teammate who had walked off).
// Past kAttackHoldYield, the hold lets go while the game that moves the enemy has its player more than kHoldFar from it
// and another standing player is kHoldNearer nearer: then the bids decide (the nearer game wins). Only for a regular
// enemy (team 6) that has stayed within kHoldStill of where the attack began: the player walked off from an enemy
// attacking in place (the throwers moved at most 1.6 m through their throws). Never for a boss (a gauge boss, team 7)
// nor the Hellkite: a boss repeating one attack reads as one too (the Asylum Demon's jumping slam twice, 12.6 s, three
// 3005s in a row, 12 s), and a slam that lands it by another player would otherwise change hands in mid-air, the very
// break-off the 20 s hold is there for (user 2026-11-22: bosses chain long attacks; none may reset on the players).
// Up close (players within kHoldFar) the hold stays as it was; single attacks ran 0.6 to 6.9 s.
constexpr double kAttackHoldYield = 8.0;
constexpr float kHoldFar = 15.0f;
constexpr float kHoldNearer = 5.0f;
constexpr float kHoldStill = 3.0f;
constexpr uint32_t kRegularEnemyTeam = 6;  // chr+0xD8 (PTDE chr+0x74)

// Whether the hold on this enemy's long attack gives way (above): `ours`, our game moves it (another player clearly
// nearer and ours far), else another game does (we are clearly nearer than every other player, the one moving it too).
// `began`: where the enemy was when the attack began.
bool hold_gives_way(uintptr_t chr, bool ours, const game::Vec3& began) {
    game::Vec3 at{}, me{};
    if (world::local_dead() || !game::chr_position(chr, &at) || !game::position(&me, nullptr)) return false;
    uint32_t team = 0, entity = 0;
    if (!read32(chr + kChrTeam, &team) || team != kRegularEnemyTeam || gauge_boss_of(chr) ||
        (read32(chr + kChrEntity, &entity) && std::find(std::begin(kWatchedEnemies), std::end(kWatchedEnemies),
                                                        static_cast<int>(entity)) != std::end(kWatchedEnemies))) {
        return false;
    }
    if (dist3(at, began) > kHoldStill) return false;
    const int area = (here_map() >> 24) & 0xFF;
    const float mine = dist3(me, at);
    float other = 1e9f;
    for (const PeerSpot& p : g_peer_spots) {
        if (p.dead || p.invader || p.map == -1 || ((p.map >> 24) & 0xFF) != area) continue;
        const float d = dist3(game::Vec3{p.pos[0], p.pos[1], p.pos[2]}, at);
        if (d < other) other = d;
    }
    if (other >= 1e8f) return false;
    return ours ? (mine > kHoldFar && other + kHoldNearer < mine) : (other > kHoldFar && mine + kHoldNearer < other);
}
struct AttackHold {
    int action = 0;
    double since = 0;
    bool told = false;
    game::Vec3 began{};  // where the enemy was when the attack began
};
std::map<uintptr_t, AttackHold> g_attack_holds;  // enemies in an attack

bool moved_here(uintptr_t chr) {
    uintptr_t current = 0, own_ai = 0;
    return read_ptr(chr + kChrManip, &current) && read_ptr(chr + kChrOwnAi, &own_ai) && current && current == own_ai;
}

// 0 no hold, 1 this game moves the enemy through its attack, 2 another game does.
int attack_hold(uintptr_t chr) {
    const int action = action_of(chr);
    auto it = g_attack_holds.find(chr);
    if (!attack_action(action)) {
        if (it != g_attack_holds.end()) g_attack_holds.erase(it);
        return 0;
    }
    const double t = seconds();
    if (it == g_attack_holds.end() || it->second.action != action) {
        game::Vec3 began{};
        game::chr_position(chr, &began);
        g_attack_holds[chr] = AttackHold{action, t, false, began};
    } else if (t - it->second.since > kAttackHold) {
        if (!it->second.told) {
            it->second.told = true;
            static int lines = 0;
            if (++lines <= 20) {
                // The 2026-11-01 report of an enemy that would not die (two 20 s holds of attack 3040 at Firelink):
                // who it is and what state it is in.
                uint32_t entity = 0, hp = 0, max_hp = 0, f1fc = 0, rate = 0;
                read32(chr + kChrEntity, &entity);
                read32(chr + kChrHp, &hp);
                read32(chr + kChrMaxHp, &max_hp);
                read32(chr + 0x2A4, &f1fc);  // PTDE 0x1FC
                read32(chr + 0x164, &rate);  // PTDE 0xF4
                LOG_INFO("[coop] Enemy %llX (entity %d): attack %d has gone on for %.0f s; it can change hands again "
                         "(HP %d/%d, host's report %d, moved by %s, AI %s, flags 2A4 %08X, rate %d)", hx(chr),
                         static_cast<int>(entity), action, kAttackHold, static_cast<int>(hp), static_cast<int>(max_hp),
                         g_state.guest ? host_reported_hp(chr) : -2, mover(chr), ai_off_here(chr) ? "off" : "on", f1fc,
                         static_cast<int>(rate));
            }
        }
        return 0;
    }
    const bool ours = moved_here(chr);
    const auto held_it = g_attack_holds.find(chr);  // `it` is end() when the hold was just made
    const double held = held_it != g_attack_holds.end() ? t - held_it->second.since : 0.0;
    if (held > kAttackHoldYield && hold_gives_way(chr, ours, held_it->second.began)) {
        static std::set<uintptr_t> logged;
        if (logged.size() < 40 && logged.insert(chr).second) {
            LOG_INFO("[coop] Enemy %llX: attack %d for %.0f s, moved by %s, with a player clearly nearer than the one it "
                     "is for: it may change hands", hx(chr), action, held, ours ? "this game" : "another game");
        }
        return 0;
    }
    if (ours) return 1;
    // Another game's attack holds the enemy only while that game is heard from. A copy that gets no more updates
    // stands in the last attack it was sent, and every game whose copy stood so bid nothing for 20 s: after 6700k's
    // character was taken out of three games (2026-10-31), the Asylum Demon stood in its attack 3012 there for 22 s
    // while 6700k's game, which no longer reached them, fought on with it, until the hold ran out and another game
    // took it as well.
    uintptr_t net_ai = 0;
    if (read_ptr(chr + kChrNetAi, &net_ai) && net_ai && netrate::since_update(net_ai) > kAttackQuiet) return 0;
    return 2;
}

std::string anim_probe(uintptr_t chr) { return "animation " + std::to_string(action_of(chr)); }

// Each awake boss's animations as they change, for the log: how long the last one played, which game moves it, and
// whether an attack holds it.
struct BossAnim {
    int action = -2;
    double since = 0;
};
std::map<uintptr_t, BossAnim> g_boss_anims;

void anim_timeline_tick() {
    static int lines = 0;
    if (game::loading()) {
        g_boss_anims.clear();
        g_attack_holds.clear();
    }
    if (!g_state.active || game::loading() || lines >= 800) return;
    const double t = seconds();
    for (int e : g_awake_bosses) {
        const uintptr_t chr = chr_by_entity(e);
        if (!chr) continue;
        BossAnim& b = g_boss_anims[chr];
        const int action = action_of(chr);
        if (action == b.action) continue;
        uintptr_t current = 0, own_ai = 0, net_ai = 0;
        read_ptr(chr + kChrManip, &current);
        read_ptr(chr + kChrOwnAi, &own_ai);
        read_ptr(chr + kChrNetAi, &net_ai);
        const char* by = current && current == own_ai ? "this game" : current && current == net_ai ? "another game" : "?";
        ++lines;
        if (b.action == -2) {
            LOG_INFO("[coop] Boss %d: animation %d, moved by %s", e, action, by);
        } else {
            const int hold = attack_hold(chr);
            LOG_INFO("[coop] Boss %d: animation %d -> %d after %.2f s, moved by %s%s", e, b.action, action, t - b.since,
                     by, hold == 1 ? " (an attack: kept here until it ends)" : hold == 2 ? " (an attack: no bid here)" : "");
        }
        b.action = action;
        b.since = t;
    }
}

// How the copy of a boss another game moves takes its updates (netrate.cpp): every second with a jump in it (the copy
// went to an update at once instead of moving there: a slide on screen), else every 10 s while the boss is awake.
// For the 2026-10-29 report of the Taurus Demon sliding down the bridge at sixty a second.
void boss_copy_tick() {
    static double last = 0;
    static int lines = 0;
    static std::map<uintptr_t, double> quiet;  // chr -> when its last line without a jump went
    const double t = seconds();
    if (t - last < 1.0 || lines > 400 || !seamless_rules() || game::loading()) return;
    last = t;
    for (int e : kGaugeBosses) {
        if (!g_awake_bosses.count(e)) continue;
        const uintptr_t chr = chr_by_entity(e);
        uintptr_t current = 0, net_ai = 0;
        if (!chr || !read_ptr(chr + kChrManip, &current) || !read_ptr(chr + kChrNetAi, &net_ai) || !current ||
            current != net_ai) {
            continue;
        }
        netrate::CopyStats st;
        if (!netrate::copy_stats(net_ai, &st)) continue;
        // The counts are since they were last read: the first reading after a while (the boss woke, or another game
        // moved it again) held them all ("7140 updates in the last second", 2026-10-31) and is dropped.
        static std::map<uintptr_t, double> read_at;  // the copy's manipulator -> when its counts were last read
        double& r = read_at[net_ai];
        const bool recent = t - r <= 2.0;
        r = t;
        if (!recent || st.updates == 0) continue;
        double& q = quiet[chr];
        // (Stalls: an update that came after the copy had covered the one before, so it stood until it came; a second
        // with three or more is logged as one with a jump is, to see whether enemies want the players' late tail.)
        const bool notable = st.jumps > 0 || st.stalls >= 3;
        if (!notable && t - q < 10.0) continue;
        if (!notable) q = t;
        ++lines;
        LOG_INFO("[coop] Boss %d's copy: %d update(s), %d jump(s) and %d stall(s) in the last second (longest gap %d "
                 "ms), smoothing %d ms (jitter %d ms, gap %d ms), speed %.1f m/s, animation %d", e, st.updates, st.jumps,
                 st.stalls, st.max_gap_ms, st.smoothing_ms, st.jitter_ms, st.gap_ms, st.speed, action_of(chr));
    }
}

// ---------------------------------------------------------------- enemies the session host no longer hands us
// A guest's game moves the enemies of the last list the session host sent it (0xE57850: packet 0x15 from the host,
// taken at 0xE57C3F, where 0xE553F0 clears the own table, WorldChrMan+0x2B4, and the listed handles are set). The
// host sends each member's game its list every 3 s, but only for a member whose character is in the host's world
// (0xE3D930 finds none, and that member's bids go unread). A game the host stops listing keeps its last list for good:
// on 2026-10-31 6700k's game moved the Asylum Demon for five minutes after the host took 6700k's character out (a
// wrong match, update_remote_players), while the host gave the demon to three other games in turn, and the deck, whose
// copy took both games' updates, saw it jump between two places and two attacks every frame. A game whose last list
// is more than kListStale old gives up an enemy of its list as soon as another game sends that enemy's position: the
// receiver (0xE556F0) marks the entry (bit 0 of its flags byte, which only the network's copy takes, 0xE55360), and
// the other game has been handed it since. An enemy no other game moves stays ours (the host may be loading).
// Where the players are does not matter: the host's game only compares the bids the games send it (every 5 s,
// 0xE57DD0, packet 0x14; 0xE558F0/0x46FF00 settle each enemy two lists share) and needs neither the enemy nor its map
// (net handles name the same enemy in every game: the world's 17 blocks have fixed places), so two guests in the
// Catacombs get their lists every 3 s while the host is in the Depths (0xE3D930 finds a member's character in any
// map: remote players are in no map block; PlayerIns vt+0x9C is `mov al,1`). While the host's game sends no lists
// (its load) every game keeps its last one, and those never share an enemy, so nothing is given up then. An enemy a
// scripted move's lead holds (lead_mode) is left alone: the ownership test answers for it either way.
// Remastered: the receiver (0x351800) has the reset inlined; a mid-hook at the start of its loop (0x351C9B) notes the
// time and the reset runs as it was. The own table is WorldChrMan+0x528: +8 its page count, +0x10 the pages (8 bytes
// each); a page +8 its characters ({count, +8 entries of 0x38}), +0x10 its count, +0x18 the own table (shorts), +0x38
// the flags (bytes), as the ownership test reads it (0x371860 -> 0x3517D0 -> 0x350AD0).
constexpr uintptr_t kListTakenSite = 0x351C9B;  // PTDE 0x00E57C3F (the call of kOwnTableReset 0x00E553F0)
constexpr uintptr_t kWcmOwnTable = 0x528;       // PTDE 0x2B4
constexpr double kListStale = 5.0;
double g_list_at = 0;  // when our last list came (seconds())

// PTDE's naked hk_list_taken called this and went on to the reset.
void note_list_taken(Regs&) { g_list_at = seconds(); }

// Our enemies (own table entry >= 0, and this game moves the character: an event animation's lead can say otherwise)
// with another game's position on them since the last look: the mark is cleared while our list is fresh, the enemy
// given up while it is stale. Returns how many were given up, the first one's net handle in `first`. A page is a map
// block's: +4 its characters ({count, entries of 0x20}), +8 its count, +0xC the own table (shorts), +0x1C the flags.
// (Remastered: the layout above.)
int scan_own_enemies(uintptr_t table, bool stale, uint32_t* first) {
    int dropped = 0;
    __try {
        const uint32_t pages = *ptr<uint32_t>(table + 8);
        for (uint32_t i = 0; i < pages && i < 0x20; ++i) {
            const uintptr_t page = *ptr<uintptr_t>(table + 0x10 + i * 8);
            if (!page) continue;
            const uint32_t n = *ptr<uint32_t>(page + 0x10);
            const uintptr_t own = *ptr<uintptr_t>(page + 0x18);
            const uintptr_t flags = *ptr<uintptr_t>(page + 0x38), chrs = *ptr<uintptr_t>(page + 8);
            if (!own || !flags || !chrs || n > 0x800) continue;
            const uint32_t chr_count = *ptr<uint32_t>(chrs);
            const uintptr_t chr_entries = *ptr<uintptr_t>(chrs + 8);
            for (uint32_t k = 0; k < n; ++k) {
                int16_t* o = ptr<int16_t>(own + k * 2);
                uint8_t* f = ptr<uint8_t>(flags + k);
                if (*o < 0 || !(*f & 1) || k >= chr_count || !chr_entries || lead_mode(i << 11 | k) >= 0) continue;
                const uintptr_t chr = *ptr<uintptr_t>(chr_entries + k * 0x38);
                if (!chr || !moved_here(chr)) continue;
                if (!stale) {
                    *f &= 0xFE;
                    continue;
                }
                *o = -1;  // the network's from now on: the position waiting in the entry is taken at once
                if (!dropped++ && first) *first = i << 11 | k;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return dropped;
}

void stale_list_tick() {
    static double last = 0;
    const double t = seconds();
    if (t - last < 0.25) return;
    last = t;
    uintptr_t wcm = 0, table = 0;
    if (!seamless_rules() || game::loading() || game::session_state() != 6 ||
        !read_ptr(va(game::kWorldChrManVar), &wcm) || !wcm || !read_ptr(wcm + kWcmOwnTable, &table) || !table) {
        g_list_at = t;  // the wait starts again in the next world or session
        return;
    }
    uint32_t first = 0;
    const double age = t - g_list_at;
    const int dropped = scan_own_enemies(table, age > kListStale, &first);
    static int lines = 0;
    if (dropped && ++lines <= 30) {
        const uintptr_t chr = chr_by_net_handle(first);
        const int boss = gauge_boss_of(chr);
        LOG_INFO("[coop] The session host has handed us no enemies for %.0f s, and another game moves %d of ours "
                 "(first %08X%s%s): they follow that game now", age, dropped, first, boss ? ", boss " : "",
                 boss ? std::to_string(boss).c_str() : "");
    }
}

// ---------------------------------------------------------------- another player's update with no health
// Another player's character takes its health from each of their updates (NetworkManipulator 0xE1F950: the sample's
// word +0x14, SetHP 0xE688E0). One that brings it from above 0 to 0 runs the character's death here (0x1FF bit 5,
// 0xE80790), and its party list entry goes to dying (0xEA2FD0: state 3 -> 4). The next update's health does not undo
// that: the character stays dead in this game, unseen, while its player plays on. On 2026-10-31 the deck saw it
// happen to three living players in its first three minutes of a five-player session (their health 594 again half a
// second later, their entries left dying); no other game did, and where those updates came from is not known yet.
// Every player's game says when they fall (kDied, then its status): an update with no health for a player whose game
// says they live is held back, their health kept, for kZeroHpHold at most (an old game, or its word lost), and logged
// with the update's bytes. A player matched to no character, and an invader's game, keep the game's own way.
// Remastered: the test follows the manipulator's SetHP call (0x3955BD: 0x322910(rsi, r14d)): rsi = the character,
// rdi = its NetworkManipulator, ebx = the health before the update, r14d the update's (a word); the death is the call
// of 0x32CA20 at 0x3955CB, the sample [manipulator+0x270].
constexpr uintptr_t kRemoteHpTest = 0x3955C2;   // PTDE 0x00E1F9E9: test ebx,ebx ; jle kept ; test r14d,r14d ; jne kept
constexpr uintptr_t kRemoteHpKept = 0x3955D3;   // PTDE 0x00E1FA19
constexpr uintptr_t kRemoteHpDeath = 0x3955CB;  // PTDE 0x00E1F9F4
constexpr uintptr_t kManipSample = 0x270;       // PTDE 0x254
constexpr double kZeroHpHold = 1.5;

// `chr` the character, `manip` its NetworkManipulator, `old_hp` its health before this update. True: the death goes.
bool remote_hp_zero(uintptr_t chr, uintptr_t manip, int old_hp) {
    if (!seamless_rules()) return true;
    std::string name;
    if (session::remote_player_down(chr, &name) != 0) return true;
    struct Hold {
        double first = 0;
        double last = -100;
        bool told = false;
    };
    static std::map<uintptr_t, Hold> holds;
    const double t = seconds();
    Hold& h = holds[chr];
    if (t - h.last > 1.0) h = Hold{t, t, false};
    h.last = t;
    static int lines = 0;
    if (t - h.first > kZeroHpHold) {
        if (++lines <= 40) {
            LOG_INFO("[coop] %s's character %llX: updates with no health for %.1f s, and their game has not said they "
                     "fell: the death goes ahead", name.c_str(), hx(chr), kZeroHpHold);
        }
        return true;
    }
    if (!h.told) {
        h.told = true;
        if (++lines <= 40) {
            char bytes[3 * 0x28 + 1] = "";
            uintptr_t sample = 0;
            if (read_ptr(manip + kManipSample, &sample) && sample) {
                for (uint32_t i = 0; i < 0x28; ++i) {
                    uint8_t b = 0;
                    if (!read8(sample + i, &b)) break;
                    std::snprintf(bytes + i * 3, 4, "%02X ", b);
                }
            }
            LOG_INFO("[coop] %s's character %llX: an update with no health while their game says they live: held "
                     "back, their health %d kept (the update: %s)", name.c_str(), hx(chr), old_hp, bytes);
        }
    }
    return false;
}

// At the test: ebx = the health before the update, r14d the update's. Held back, the health goes back to ebx and the
// code goes on as for an update with health. Any other update runs the game's own test (rip left alone).
void hk_remote_hp(Regs& r) {
    const int old_hp = static_cast<int>(static_cast<uint32_t>(r.rbx));
    const int new_hp = static_cast<int>(static_cast<uint32_t>(r.r14));
    if (old_hp <= 0 || new_hp > 0) return;
    if (remote_hp_zero(r.rsi, r.rdi, old_hp)) {
        jump_rva(r, kRemoteHpDeath);
        return;
    }
    const int32_t keep = old_hp;
    write(r.rsi + kChrHp, &keep, sizeof(keep));
    jump_rva(r, kRemoteHpKept);
}

bool install_remote_hp() {
    static const uint8_t k[9] = {0x85, 0xDB, 0x7E, 0x0D, 0x45, 0x85, 0xF6, 0x75, 0x08};
    return mid_hook(kRemoteHpTest, k, sizeof(k), &hk_remote_hp);
}

// The character's event animation request: [chr+0x10]+4 in PTDE (0xE6CEC0); Remastered [chr+0x20]+4, as the game's own
// "animation over" check reads it (0x32C470, called from 0x480A50, which the animation waits ask).
constexpr uintptr_t kChrAnimRequest = 0x20;  // PTDE 0x10
constexpr uintptr_t kRequestAnim = 4;        // PTDE 4

void boss_target_tick() {
    static double last = 0;
    const double t = seconds();
    if (t - last < 0.25) return;
    last = t;
    const uintptr_t me = game::player();
    game::Vec3 mine{};
    if (!seamless_rules() || game::loading() || !me || world::local_dead() || !game::position(&mine, nullptr)) {
        g_no_target.clear();
        return;
    }
    for (int e : g_awake_bosses) {
        const uintptr_t chr = chr_by_entity(e);
        if (!chr) continue;
        NoTarget& w = g_no_target[chr];
        game::Vec3 at{};
        uintptr_t request = 0;
        uint32_t anim = 0xFFFFFFFF;
        if (read_ptr(chr + kChrAnimRequest, &request) && request >= 0x10000) read32(request + kRequestAnim, &anim);
        if (!moved_here(chr) || chr_dead(chr) || ai_off_here(chr) || anim != 0xFFFFFFFF ||
            !game::chr_position(chr, &at) || dist3(mine, at) > kNoTargetReach) {
            w.since = -1;
            continue;
        }
        const uint32_t target = target_of(chr);
        const uintptr_t target_chr = chr_of_target(target);
        // Not in the middle of an attack either: the AI turns to its target at the start of the next one.
        if ((target_chr && !chr_dead(target_chr)) || attack_action(action_of(chr))) {
            w.since = -1;
            continue;
        }
        if (w.since < 0) {
            w.since = t;
            continue;
        }
        if (t - w.since < kNoTargetGrace || t - w.turned < kNoTargetRetry) continue;
        w.turned = t;
        w.since = -1;
        const bool turned = force_change_target(e, 10000);
        LOG_INFO("[coop] Boss %d: no target for %.0f s here (%s) with our player %.0f m away: turned on our player%s; %s",
                 e, kNoTargetGrace, target == 0xFFFFFFFF ? "none" : target_chr ? "it fell" : "gone",
                 dist3(mine, at), turned ? "" : " (refused)", anim_probe(chr).c_str());
    }
}

// Which game moves each boss, for the log: when another game takes one this game moved.
std::map<uintptr_t, int> g_boss_moved_by;  // chr -> who moves it (1 us, 2 network)

}  // namespace

// Remastered: the flags ChrIns+0x2A4 (PTDE +0x1FC), the disable [chr+0x18]+0x20 (PTDE [+0xC]+0x14), the AI bit
// [ChrCtrl+0x68]+0x100 (PTDE [+0x28]+0xC0), the net handle +0xDC (PTDE +0x78).
void log_chr_state(int entity) {
    const uintptr_t chr = chr_by_entity(entity);
    if (!chr) {
        LOG_INFO("[diag] chrstate %d: no character", entity);
        return;
    }
    uint32_t hp = 0, max_hp = 0, f2a4 = 0, sub20 = 0, net = 0;
    uintptr_t sub = 0, ctrl = 0;
    uint8_t ai = 0;
    read32(chr + kChrHp, &hp);
    read32(chr + kChrMaxHp, &max_hp);
    read32(chr + 0x2A4, &f2a4);  // PTDE 0x1FC
    const bool has_sub = read_ptr(chr + kChrSub, &sub) && sub && read32(sub + kSubDisabled, &sub20);
    if (read_ptr(chr + kChrCtrl, &ctrl) && ctrl) read8(ctrl + kCtrlAi, &ai);
    read32(chr + kChrNetHandle, &net);
    game::Vec3 at{};
    game::chr_position(chr, &at);
    LOG_INFO("[diag] chrstate %d: chr %llX at (%.1f, %.1f, %.1f), HP %d/%d, disabled %s ([+0x18]+0x20 %08X), flags 2A4 "
             "%08X, AI bit %u, moved by %s, net %u; %s, layers %d / %d, ctrl %llX", entity, hx(chr), at.x, at.y, at.z,
             static_cast<int>(hp), static_cast<int>(max_hp), has_sub ? ((sub20 & 1) ? "yes" : "no") : "?", sub20, f2a4,
             ai & 1, mover(chr), net, anim_probe(chr).c_str(), anim_layer(chr, 0), anim_layer(chr, 1), hx(ctrl));
}

// ---------------------------------------------------------------- our hits on enemies (RemoteControl `hitlog`)
// As on PTDE (0xE805C0, EnemyIns vt+0x22C): the hit handler (vt+0x460, 0x327C10; PTDE vt+0x228) passes every hit to
// vt+0x468 (0x3283D0, its entry an Arxan stub; traced with arxtrace.py), which applies it to this game's copy
// (0x328950, PTDE 0xE7FC80) unless one of its gates stops it, in PTDE's order: bit 15 of the action controller's
// word ([[chr+0x68]+0x48]+0xA4; PTDE [[+0x28]+0x2C]+0x84) sends the hit to the throw node's counter (0x323070, PTDE
// 0xE80360); bit 14 lets only a hit of kind 2 (hit+0xB5, PTDE +0xB1) land; and while the throw node (chr+0x448, PTDE
// +0x330) is in state 1, 3 or 5 (+0x20, PTDE +0x10) with its area on (+0x50, PTDE +0x40), the character must stand
// within 5 cm of the node's anchor (+0x30, PTDE +0x20; 0x3AC7A0, PTDE 0xE06D40). Remastered also notes the last
// player who hit the character (+0x320) after the hit. `hitlog on` swaps the slot for a wrapper that logs each of our
// player's hits on an enemy (the same line as PTDE's); `hitlog off` puts the game's pointer back.
namespace {
constexpr uintptr_t kHitApplySlot = 0x1322E68 + 0x468;  // EnemyIns vt+0x468; PTDE 0x0118979C + 0x22C
constexpr uintptr_t kHitApply = 0x3283D0;               // (chr, attacker, hit, flag byte); PTDE 0x00E805C0
constexpr uintptr_t kHitAreaTest = 0x3AC7A0;            // (throw node) -> 1 inside its area; PTDE 0x00E06D40
constexpr int kHitLogLines = 400;
constexpr double kHitLater = 0.5;

volatile LONG g_hit_log = 0;
bool g_hit_swapped = false;
volatile LONG g_hit_lines = 0;

struct HitLater {
    uintptr_t chr = 0;
    uint32_t entity = 0;
    int after = 0;
    double at = 0;
};
std::vector<HitLater> g_hit_later;  // main thread only

bool hit_area_test(uintptr_t node) {
    __try {
        return reinterpret_cast<bool (*)(uintptr_t)>(va(kHitAreaTest))(node);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return true;
    }
}

using HitApplyFn = void (*)(uintptr_t chr, uintptr_t attacker, uintptr_t hit, uintptr_t flag);

void hk_hit_apply(uintptr_t chr, uintptr_t attacker, uintptr_t hit, uintptr_t flag) {
    const auto apply = reinterpret_cast<HitApplyFn>(va(kHitApply));
    if (!g_hit_log || !attacker || attacker != game::player() || g_hit_lines >= kHitLogLines) {
        apply(chr, attacker, hit, flag);
        return;
    }
    uintptr_t ctrl = 0, action = 0, node = 0;
    uint32_t bits = 0, before = 0, entity = 0;
    uint8_t kind = 0, state = 0, area = 0;
    const bool have_bits = read_ptr(chr + kChrCtrl, &ctrl) && ctrl && read_ptr(ctrl + 0x48, &action) && action &&
                           read32(action + 0xA4, &bits);
    read8(hit + 0xB5, &kind);
    read32(chr + kChrHp, &before);
    read32(chr + kChrEntity, &entity);
    float from_anchor = -1.0f;
    if (read_ptr(chr + 0x448, &node) && node) {
        read8(node + 0x20, &state);
        read8(node + 0x50, &area);
        float f[3] = {};
        game::Vec3 at{};
        if (read(node + 0x30, f, sizeof(f)) && game::chr_position(chr, &at)) {
            const float dx = at.x - f[0], dy = at.y - f[1], dz = at.z - f[2];
            from_anchor = std::sqrt(dx * dx + dy * dy + dz * dz);
        }
    }
    const char* gate = "applied";
    if (!have_bits) {
        gate = "? (no action controller)";
    } else if ((bits >> 15) & 1) {
        gate = static_cast<uint8_t>(flag) ? "action bit 15 with the flag: nothing" :
                                            "action bit 15: to the throw node's counter, not the health";
    } else if ((bits >> 14) & 1) {
        gate = kind == 2 ? "applied (action bit 14, a kind 2 hit)" : "STOPPED by action bit 14 (only kind 2 lands)";
    } else if (node && (state == 1 || state == 3 || state == 5)) {
        gate = hit_area_test(node) ? "applied (inside the throw node's area)" : "STOPPED by the throw node's area test";
    }
    apply(chr, attacker, hit, flag);
    uint32_t after = 0;
    read32(chr + kChrHp, &after);
    InterlockedIncrement(&g_hit_lines);
    LOG_INFO("[coop] hitlog: our hit on %llX (entity %d, moved by %s): %s; HP %d -> %d; action word %08X (bit 14 %u, "
             "bit 15 %u), hit kind %u, flag %u; throw node %llX state %u, area %u, %.2f m from its anchor",
             hx(chr), static_cast<int>(entity), mover(chr), gate, static_cast<int>(before), static_cast<int>(after),
             bits, (bits >> 14) & 1, (bits >> 15) & 1, kind, static_cast<uint8_t>(flag), hx(node), state, area,
             from_anchor);
    if (GetCurrentThreadId() == g_main_thread && g_hit_later.size() < 64) {
        g_hit_later.push_back({chr, entity, static_cast<int>(after), seconds() + kHitLater});
    }
}

// The health of the enemies we hit, 0.5 s later: a number that went back up was set again after the hit.
void hit_log_tick() {
    if (g_hit_later.empty()) return;
    if (game::loading() || !g_hit_log) {
        g_hit_later.clear();
        return;
    }
    const double t = seconds();
    for (auto it = g_hit_later.begin(); it != g_hit_later.end();) {
        if (t < it->at) {
            ++it;
            continue;
        }
        uint32_t hp = 0, entity = 0;
        if (read32(it->chr + kChrEntity, &entity) && entity == it->entity && read32(it->chr + kChrHp, &hp)) {
            LOG_INFO("[coop] hitlog: %llX (entity %d) %.1f s later: HP %d (%d after the hit; the host's report %d)",
                     hx(it->chr), static_cast<int>(entity), kHitLater, static_cast<int>(hp), it->after,
                     host_reported_hp(it->chr));
        }
        it = g_hit_later.erase(it);
    }
}
}  // namespace

const char* hit_log(bool on) {
    if (on) {
        if (!g_hit_swapped) {
            if (!swap_pointer(kHitApplySlot, kHitApply, reinterpret_cast<void*>(&hk_hit_apply))) {
                LOG_ERROR("[coop] hitlog: EnemyIns vt+0x468 does not hold %llX; not on", hx(va(kHitApply)));
                return "not on: the slot does not hold the game's function";
            }
            g_hit_swapped = true;
        }
        InterlockedExchange(&g_hit_lines, 0);
        InterlockedExchange(&g_hit_log, 1);
        LOG_INFO("[coop] hitlog on: each of our player's hits on an enemy is logged (at most %d lines)", kHitLogLines);
        return "on";
    }
    InterlockedExchange(&g_hit_log, 0);
    if (g_hit_swapped && swap_pointer_abs(va(kHitApplySlot), reinterpret_cast<uintptr_t>(&hk_hit_apply),
                                          reinterpret_cast<void*>(va(kHitApply)))) {
        g_hit_swapped = false;
    }
    LOG_INFO("[coop] hitlog off%s", g_hit_swapped ? " (the slot could not be put back; the wrapper only passes on)" : "");
    return g_hit_swapped ? "off (the slot could not be put back)" : "off";
}

namespace {

void boss_handover_tick() {
    static double last = 0;
    const double t = seconds();
    if (t - last < 0.25) return;
    last = t;
    if (!seamless_rules() || game::loading()) {
        g_boss_moved_by.clear();
        g_held_boss_chrs.clear();
        return;
    }
    g_held_boss_chrs.clear();
    for (int e : kHeldBosses) {
        if (const uintptr_t c = chr_by_entity(e)) g_held_boss_chrs.insert(c);
    }
    for (int e : kGaugeBosses) {
        const uintptr_t chr = chr_by_entity(e);
        uintptr_t current = 0, own_ai = 0, net_ai = 0;
        if (!chr || !read_ptr(chr + kChrManip, &current) || !read_ptr(chr + kChrOwnAi, &own_ai) ||
            !read_ptr(chr + kChrNetAi, &net_ai)) {
            continue;
        }
        const int by = current == own_ai ? 1 : current == net_ai ? 2 : 0;
        int& was = g_boss_moved_by[chr];
        static int lines = 0;
        if (was == 1 && by == 2 && ++lines <= 120) {
            LOG_INFO("[coop] Boss %d: another game moves it now; %s", e, anim_probe(chr).c_str());
        } else if (was == 2 && by == 1 && ++lines <= 120) {
            const uint32_t target = target_of(chr);
            const uintptr_t target_chr = chr_of_target(target);
            LOG_INFO("[coop] Boss %d: this game moves it now (another game did); its target here: %s; %s", e,
                     target == 0xFFFFFFFF                 ? "none"
                     : !target_chr                        ? "no one we know"
                     : target_chr == game::player()       ? "our player"
                     : is_remote_player(target_chr)       ? "another player"
                                                          : "another character",
                     anim_probe(chr).c_str());
        }
        was = by;
    }
}

// An event waiting for an animation to end (Force Animation Playback with ShouldWaitForCompletion, 2003[18], and the
// wait at 0xBC2D2B): 0xBB9A20, cdecl(entity, animation), makes the wait, a condition object (0x24 bytes, vtable
// 0x11DD04C: +0x1C entity, +0x20 animation), and the caller hands it to the event (0x528B60, eax), which adds it to
// the event's condition group (+0x30) and updates it every frame (vtable +4, thiscall(dt, event)); the group's test
// (0xBBDA00) reads bit 0 of +8, which the update sets once 0xD71970 says the animation is over. The end never comes on
// a copy another game moves (its event animation stays held: the Hellkite's 7017 for the whole 8 s watch,
// 2026-10-25): the Bell Gargoyles' 11015396 brings the second gargoyle in with its animation 7001 and only then takes
// its invincibility off and shows its gauge. In the game of a player far from the fight it waited there the whole
// fight, so the gargoyle could not die in that game and its reward (11010750, lot 53500100) never came; when the player
// walked up after the fight it went on and showed the dead gargoyle's gauge (2026-10-25). The Taurus Demon's leap
// waited 81 s the same way (2026-10-18).
// In a session every such wait on a character gets a copy of the class's vtable with our update: the game's own
// first, and when it says the animation is over in the game that moves the character, that game tells the others
// (kAnimDone). In a game whose copy another game moves, the wait is over once that word comes, or after kAnimWaitCap
// with none (an older player, or a game that does not run the event): what the event does next (an AI switched on, a
// flag set, a character taken away) happens about when it does in the game that plays the animation. Ending such a
// wait at once was not enough (no object at all crashed at 0x528B6F: Sen's Fortress 11505051, animation 9001 on
// 1500101; ended at once, the rest of the event ran ahead of the animation, 2026-10-25).
// The game's own check can also say "over" before the animation has begun in the game that moves the character:
// 0xE6CEC0 counts the request at [chr+0x10]+4 only while the enemy is engaged (chr+0xF4) or its state ([chr+0xC]+8)
// is not 2, and the slots (+0xFC/+0x104) come with the character's next update. The Asylum Demon's drop (11810310,
// animation 9060 off its perch) ended at once in the host's game, which moved the demon, and on its word in the guest's
// (2026-10-26, both "after 0.0 s"; the Taurus Demon's 9061 and the second gargoyle's 7001 did the same on 10-25). The
// event then took off SpEffect 4160 at the start of the 28 m drop instead of at its end: state 47, which makes fall
// damage nothing (0xE7FFDC, x 0.0), and the guest's copy landed 5 % down. So in the game that moves the character the
// wait is over only once the request is no longer that animation (it goes back to -1 at the end), up to kAnimHoldCap.
// Remastered: the maker is 0x7D8CD0(entity, animation, a mode byte, a timeout), called at four places: 2003[01]/[44]
// (0x7D0A4A), 2003[18] (0x7D0F5E), the Remastered-only 2003[46] with a timeout (0x7D10A5) and 2004[14] after
// TurnCharactor (0x7CED67, animation -1 as at PTDE's 0xBC2D2B); every one gets our update (D60). The object (vtable
// 0x13FB6F8, EcTestAnimPlaying, its object locator at vt-8; 0x40 bytes): +0x10 bit 0 over, +0x2C the entity, +0x30 the
// animation; its update (slot 1, 0x7D8F90) takes (rcx the wait, xmm1 dt, r8 the event) and sets or clears the bit
// every frame by its mode (+0x28) and its timer (+0x34).
constexpr uintptr_t kAnimWait = 0x7D8CD0;                                         // PTDE 0x00BB9A20
constexpr uintptr_t kAnimWaitSites[] = {0x7D0A4A, 0x7D0F5E, 0x7D10A5, 0x7CED67};  // PTDE 0x00BC1CAD, 0x00BC2D2B
constexpr uintptr_t kAnimWaitVtable = 0x13FB6F8;  // PTDE 0x011DD04C: 4 methods: destructor, update, 2 more
constexpr uintptr_t kAnimWaitUpdate = 0x7D8F90;   // PTDE 0x00BB9900: the class's update (vtable +8; PTDE +4)
constexpr uintptr_t kWaitOver = 0x10;             // PTDE +8
constexpr uintptr_t kWaitEntity = 0x2C;           // PTDE +0x1C
constexpr uintptr_t kWaitAnim = 0x30;             // PTDE +0x20
constexpr double kAnimWaitCap = 10.0;   // no word from the game that moves the character: the wait ends anyway
constexpr double kAnimDoneEarly = 3.0;  // that game's word may come this long before our wait began (its run went first)
constexpr double kAnimHoldCap = 30.0;   // the longest our check holds a wait the game's own check called over
using AnimWaitFn = uintptr_t (*)(int entity, int anim, uint8_t mode, float timeout);
AnimWaitFn g_anim_wait = nullptr;
uintptr_t g_follow_vtable[5] = {};  // [0] the class's object locator (vtable - 8), then its 4 methods
void (*g_anim_done_fn)(int entity, int anim) = nullptr;

struct AnimWait {
    int entity = 0, anim = 0, event = 0;
    double started = 0;
    bool reported = false;  // we moved the character and told the others it was over
    bool done = false;      // over here on the other game's word or the time limit
    bool held = false;      // the game's check called it over while the animation was still requested
};
std::map<uintptr_t, AnimWait> g_anim_waits;  // the wait objects with our update
std::map<std::pair<int, int>, std::vector<double>> g_anim_done_heard;  // (entity, animation) -> when its end was told

bool moved_elsewhere(uintptr_t chr) {
    if (!chr || chr == game::player()) return false;
    if (is_remote_player(chr)) return true;
    uintptr_t current = 0, net_ai = 0;
    uint32_t handle = 0;
    // A scripted move's lead counts from its first frame: the controller follows on the next character update.
    if (read32(chr + kChrNetHandle, &handle)) {
        const int lead = lead_mode(handle);
        if (lead >= 0) return lead == 0;
    }
    return read_ptr(chr + kChrManip, &current) && read_ptr(chr + kChrNetAi, &net_ai) && current && current == net_ai;
}

// The character's event animation request ([chr+0x10]+4; Remastered [chr+0x20]+4) is this animation.
bool requesting_anim(uintptr_t chr, int anim) {
    uintptr_t request = 0;
    uint32_t id = 0;
    return chr && read_ptr(chr + kChrAnimRequest, &request) && request >= 0x10000 &&
           read32(request + kRequestAnim, &id) && static_cast<int>(id) == anim;
}

// Another game said this animation ended there, lately enough for a wait that began at `since`: the word is used up.
bool take_anim_done(int entity, int anim, double since) {
    const auto it = g_anim_done_heard.find({entity, anim});
    if (it == g_anim_done_heard.end()) return false;
    auto& times = it->second;
    times.erase(std::remove_if(times.begin(), times.end(), [&](double t) { return t < since - kAnimDoneEarly; }),
                times.end());
    if (times.empty()) {
        g_anim_done_heard.erase(it);
        return false;
    }
    times.erase(times.begin());
    return true;
}

// PTDE: __fastcall(wait, edx, dt, event), void. Remastered: (rcx wait, xmm1 dt, r8 event); the game's rax is passed
// back as it came.
uintptr_t follow_wait_update(uintptr_t wait, float dt, uintptr_t ev, uintptr_t r9) {
    const uintptr_t ret =
        reinterpret_cast<uintptr_t (*)(uintptr_t, float, uintptr_t, uintptr_t)>(va(kAnimWaitUpdate))(wait, dt, ev, r9);
    uint32_t entity = 0, anim = 0;
    uint8_t bits = 0;
    if (!read32(wait + kWaitEntity, &entity) || !read32(wait + kWaitAnim, &anim) || !read8(wait + kWaitOver, &bits)) {
        return ret;
    }
    AnimWait& w = g_anim_waits[wait];
    if (w.started == 0 || w.entity != static_cast<int>(entity) || w.anim != static_cast<int>(anim)) {
        w = AnimWait{};
        w.entity = static_cast<int>(entity);
        w.anim = static_cast<int>(anim);
        w.started = seconds();
    }
    if (w.done) {
        *ptr<uint8_t>(wait + kWaitOver) |= 1;
        return ret;
    }
    if (!seamless_rules()) return ret;
    const uintptr_t chr = chr_by_entity(w.entity);
    const bool elsewhere = moved_elsewhere(chr);
    static int lines = 0;
    if (bits & 1) {
        // Called over while the animation is still requested in the game that moves the character: not yet.
        if (!w.reported && chr && !elsewhere && seconds() - w.started < kAnimHoldCap && requesting_anim(chr, w.anim)) {
            *ptr<uint8_t>(wait + kWaitOver) &= 0xFE;
            if (!w.held && ++lines <= 60) {
                LOG_INFO("[coop] Event %d: animation %d on %d called over by the game before it began here; held until "
                         "it ends", w.event, w.anim, w.entity);
            }
            w.held = true;
            return ret;
        }
        // Over by the game's own check, in the game that moves the character: the others hear it.
        if (!w.reported && chr && !elsewhere && g_anim_done_fn) {
            w.reported = true;
            g_anim_done_fn(w.entity, w.anim);
            if (++lines <= 60) {
                LOG_INFO("[coop] Event %d: animation %d on %d ended here after %.1f s; the others were told", w.event,
                         w.anim, w.entity, seconds() - w.started);
            }
        }
        // On a copy another game moves the game's own check can call it over at once, as it does in the game that
        // moves it (0xE6CEC0, above): the event then went on at the start of the move, and the Hellkite's flight
        // over the Undead Burg's bridge (11010790) switched its dragon off again in this game while the other game
        // flew it (no log line at all, 2026-10-29). Such a wait, too, ends on that game's word or the time limit.
        // Another player's character is theirs to end (below).
        if (!(chr && elsewhere && g_world_events && seamless_rules() && !is_remote_player(chr))) return ret;
        *ptr<uint8_t>(wait + kWaitOver) &= 0xFE;
        if (!w.held && ++lines <= 60) {
            LOG_INFO("[coop] Event %d: animation %d on %d called over here, but another game moves it: held for its "
                     "word", w.event, w.anim, w.entity);
        }
        w.held = true;
    }
    if (!elsewhere || !g_world_events) return ret;
    const double waited = seconds() - w.started;
    // Another player's character: their own game waits on it as its player (entity 10000), so no word of theirs can
    // match ours; the wait ends at once, the animation playing on their screen.
    const bool player = is_remote_player(chr);
    const bool told = !player && take_anim_done(w.entity, w.anim, w.started);
    if (!player && !told && waited < kAnimWaitCap) return ret;
    w.done = true;
    *ptr<uint8_t>(wait + kWaitOver) |= 1;
    if (++lines <= 60) {
        LOG_INFO("[coop] Event %d: animation %d on %d %s after %.1f s; ours goes on", w.event, w.anim, w.entity,
                 player ? "is another player's" : told ? "ended in the game that moves it"
                                                   : "had no word from the game that moves it",
                 waited);
    }
    return ret;
}

// The game's wait object with our update, for as long as it lives; false if it is not the object expected.
bool follow_wait(uintptr_t wait, int entity, int anim) {
    uintptr_t vt = 0;
    if (!wait || !read_ptr(wait, &vt) || vt != va(kAnimWaitVtable)) return false;
    if (!g_follow_vtable[2]) {
        for (int i = 0; i < 5; ++i) {
            if (!read_ptr(va(kAnimWaitVtable) - 8 + i * 8, &g_follow_vtable[i])) return false;
        }
        g_follow_vtable[2] = reinterpret_cast<uintptr_t>(&follow_wait_update);
    }
    // The objects are freed with their event without our hearing of it: old entries go (a wait lasts seconds).
    if (g_anim_waits.size() > 128) {
        const double t = seconds();
        for (auto it = g_anim_waits.begin(); it != g_anim_waits.end();) {
            it = t - it->second.started > 600.0 ? g_anim_waits.erase(it) : std::next(it);
        }
    }
    AnimWait w;
    w.entity = entity;
    w.anim = anim;
    w.started = seconds();
    uint32_t id = 0;
    if (g_cur_event) read32(g_cur_event + kEventId, &id);
    w.event = static_cast<int>(id);
    g_anim_waits[wait] = w;
    const uintptr_t vtable = reinterpret_cast<uintptr_t>(&g_follow_vtable[1]);
    return write(wait, &vtable, sizeof(vtable));
}

uintptr_t hk_anim_wait(int entity, int anim, uint8_t mode, float timeout) {
    const uintptr_t wait = g_anim_wait(entity, anim, mode, timeout);
    const uintptr_t chr = seamless_rules() ? chr_by_entity(entity) : 0;
    if (chr && chr != game::player() && !follow_wait(wait, entity, anim)) {
        static int lines = 0;
        if (++lines <= 10) LOG_INFO("[coop] The wait for animation %d on %d was not as expected; left as it is", anim, entity);
    }
    return wait;
}

// ---------------------------------------------------------------- who moves a character through an event animation
// A scripted move (Force Animation Playback, 2003[18]: a flight, a leap, a landing) moves the character by its
// animation's root motion, and only the game that moves the character plays that motion; the copies elsewhere follow
// its positions. Which game moves an enemy is the session host's hand-out (every 3 s, by bids), so at the start of a
// scripted move it may be no game at all: the Hellkite's flight over the Undead Burg's first bridge (11010790,
// animation 7012 on 1010302) is a second dragon parked out of sight, 92 m from the host at Firelink and 93 m from the
// guest who walked into its trigger, so neither game bid for it (each saw the other nearer), it stayed nobody's, and
// in both games it hung at its start point until the event took it away again: no flight for either player
// (2026-10-29, new characters). A hand-out in the middle of such a move plays only its end, from where the copy
// stood (the Asylum Demon's leap, 2026-10-18).
// So the game whose own run of the event starts the animation (its player met the event's condition; a run another
// player's game started and the event sync passed on is not its own) moves the character from that frame until the
// animation's request ([chr+0x10]+4) ends, up to kLeadCap: the ownership test 0xE3E250 (fastcall(WorldChrMan,
// net handle), the per-handle table at WorldChrMan+0x2B4 that the hand-out fills; the character's controller is
// picked from it every frame, 0xE5A940 via EnemyIns vt+0x64 from the character loop 0xE41680, and the position
// sender 0xE56BC0 asks it too) answers "ours" for it, and it bids the most (kBidCap), so the hand-out gives it to
// this game as well. It tells the others (kEventLead); their test answers "not ours" and they bid nothing until it
// says the animation is over, so no second game plays the move. Two games that start the same move on their own
// settle it by Steam id (the lower leads).
// Remastered: the test is 0x371860(rcx WorldChrMan, edx net handle) -> al (the table WorldChrMan+0x528), the net
// handle ChrIns+0xDC, the request [chr+0x20]+4.
constexpr double kLeadCap = 30.0;    // the longest a lead lasts (a request that never clears)
constexpr double kLeadGrace = 0.5;   // the request may come a frame or two after the call
constexpr uintptr_t kOwnTest = 0x371860;  // PTDE 0x00E3E250
constexpr int kMaxLeads = 8;

struct EventLead {
    uint32_t handle = 0;  // the character's net handle (chr+0xDC: block << 11 | place), the same in every game
    int entity = -1;      // its entity id, when this game knows it (log)
    int anim = 0;
    double since = 0;
    uint64_t leader = 0;  // the game that moves it (Steam id; ours when mine)
    bool mine = false;
    bool seen = false;    // the request was seen in our game (mine)
};
std::vector<EventLead> g_leads;
// The ownership test reads these (it can run on the loading thread): handles and 1 ours / 0 another game's.
volatile LONG g_lead_n = 0;
uint32_t g_lead_handles[kMaxLeads] = {};
int32_t g_lead_modes[kMaxLeads] = {};
using OwnTestFn = uintptr_t (*)(uintptr_t wcm, uint32_t handle);
OwnTestFn g_own_test_orig = nullptr;
void (*g_lead_fn)(uint32_t handle, int entity, int anim, bool start) = nullptr;
uint64_t g_lead_self = 0;

void publish_leads() {
    InterlockedExchange(&g_lead_n, 0);
    int n = 0;
    for (const EventLead& l : g_leads) {
        if (n >= kMaxLeads) break;
        g_lead_handles[n] = l.handle;
        g_lead_modes[n] = l.mine ? 1 : 0;
        ++n;
    }
    InterlockedExchange(&g_lead_n, n);
}

int lead_mode(uint32_t handle) {
    const LONG n = g_lead_n;
    for (LONG i = 0; i < n && i < kMaxLeads; ++i) {
        if (g_lead_handles[i] == handle) return g_lead_modes[i];
    }
    return -1;
}

// PTDE's naked hook kept the registers and answered from own_test_lead. Remastered: the first instruction (mov rcx,
// [rcx+528h]) is moved to the trampoline; callers read al only, as in PTDE.
uintptr_t hk_own_test(uintptr_t wcm, uint32_t handle) {
    if (g_lead_n != 0) {
        const int lead = lead_mode(handle);
        if (lead >= 0) return static_cast<uintptr_t>(lead);
    }
    return g_own_test_orig(wcm, handle);
}

}  // namespace

// The character of a net handle in our game (as the game's damage packets find it, 0xE413B0), 0 if none.
// Remastered: 0x371B50 finds it: the block's table WorldChrMan+0x440 + block*8 (PTDE +0x240 + block*4): {count, +8
// entries of 0x38}, the character first in its entry.
uintptr_t chr_by_net_handle(uint32_t handle) {
    uintptr_t wcm = 0, set = 0, entries = 0, chr = 0;
    uint32_t n = 0, own = 0;
    const uint32_t block = (handle >> 11) & 0x1F, at = handle & 0x7FF;
    if (static_cast<int>(handle) < 0 || block > 0x1C || !read_ptr(va(game::kWorldChrManVar), &wcm) || !wcm ||
        !read_ptr(wcm + 0x440 + block * 8, &set) || !set || !read32(set, &n) || at >= n ||
        !read_ptr(set + 8, &entries) || !entries || !read_ptr(entries + at * 0x38, &chr) || !chr ||
        !read32(chr + kChrNetHandle, &own) || own != handle) {
        return 0;
    }
    return chr;
}

namespace {

EventLead* find_lead(uint32_t handle) {
    for (EventLead& l : g_leads) {
        if (l.handle == handle) return &l;
    }
    return nullptr;
}

int g_lead_lines = 0;

void end_lead(uint32_t handle, const char* why) {
    for (auto it = g_leads.begin(); it != g_leads.end(); ++it) {
        if (it->handle != handle) continue;
        const EventLead l = *it;
        g_leads.erase(it);
        publish_leads();
        if (l.mine && g_lead_fn) g_lead_fn(l.handle, l.entity, l.anim, false);
        if (++g_lead_lines <= 120) {
            LOG_INFO("[coop] Animation %d on %d (%08X): %s moves it no longer (%s, %.1f s)", l.anim, l.entity,
                     l.handle, l.mine ? "this game" : "the other game", why, seconds() - l.since);
        }
        return;
    }
}

// An event of ours forces an animation on a character other than a player's.
void lead_event_anim(uintptr_t chr, int anim, bool loop, bool remote_run, int event) {
    if (!seamless_rules() || !g_world_events || loop || remote_run || game::loading()) return;
    if (chr == game::player() || is_remote_player(chr)) return;
    // Not the host's people (team 8 Ally, 9 Hostile Ally): their state is the host's game's to keep.
    uint32_t team = 0;
    if (read32(chr + kChrTeam, &team) && (team == 8 || team == 9)) return;
    uint32_t handle = 0;
    if (!read32(chr + kChrNetHandle, &handle) || static_cast<int>(handle) < 0 || chr_by_net_handle(handle) != chr) return;
    if (!g_lead_self) g_lead_self = steam::self();
    EventLead* l = find_lead(handle);
    if (l && !l->mine) {
        if (++g_lead_lines <= 120) {
            LOG_INFO("[coop] Event %d: animation %d on %08X; the game that began it first moves it", event, anim, handle);
        }
        return;
    }
    if (!l) {
        if (g_leads.size() >= kMaxLeads) return;
        g_leads.push_back(EventLead{});
        l = &g_leads.back();
    }
    l->handle = handle;
    l->entity = -1;
    for (int e : kWatchedEnemies) {
        if (chr_by_entity(e) == chr) l->entity = e;
    }
    if (l->entity < 0) {
        if (const int boss = gauge_boss_of(chr)) l->entity = boss;
    }
    l->anim = anim;
    l->since = seconds();
    l->leader = g_lead_self;
    l->mine = true;
    l->seen = false;
    publish_leads();
    if (g_lead_fn) g_lead_fn(handle, l->entity, anim, true);
    if (++g_lead_lines <= 120) {
        LOG_INFO("[coop] Event %d: animation %d on %d (%08X) began here: this game moves it until it ends (%s)", event,
                 anim, l->entity, handle, mover(chr));
    }
}

void lead_tick() {
    if (g_leads.empty()) return;
    if (!seamless_rules() || game::loading()) {
        while (!g_leads.empty()) end_lead(g_leads.front().handle, !seamless_rules() ? "session over" : "a load");
        return;
    }
    const double t = seconds();
    for (size_t i = 0; i < g_leads.size();) {
        EventLead& l = g_leads[i];
        const double age = t - l.since;
        const char* why = nullptr;
        if (age > kLeadCap) {
            why = "time limit";
        } else if (!l.mine) {
            const auto& peers = session::peers();
            if (std::none_of(peers.begin(), peers.end(), [&](const session::PeerInfo& p) { return p.id == l.leader; })) {
                why = "its player left";
            }
        } else {
            const uintptr_t chr = chr_by_net_handle(l.handle);
            if (!chr) {
                why = "the character is gone here";
            } else if (requesting_anim(chr, l.anim)) {
                l.seen = true;
            } else if (l.seen || age > kLeadGrace) {
                why = "the animation is over";
            }
        }
        if (why) {
            end_lead(l.handle, why);
            continue;
        }
        ++i;
    }
}

}  // namespace

void set_event_lead_listener(void (*fn)(uint32_t handle, int entity, int anim, bool start)) { g_lead_fn = fn; }

void remote_event_lead(uint32_t handle, int entity, int anim, bool start, uint64_t leader) {
    if (!seamless_rules() || static_cast<int>(handle) < 0) return;
    if (!g_lead_self) g_lead_self = steam::self();
    EventLead* l = find_lead(handle);
    if (!start) {
        if (l && !l->mine && l->leader == leader) end_lead(handle, "its game said so");
        return;
    }
    if (l && l->mine) {
        if (g_lead_self < leader) return;  // ours stands; that game hears ours and follows
        if (++g_lead_lines <= 120) {
            LOG_INFO("[coop] Animation %d on %d (%08X) began in another game too: that game moves it", anim, entity,
                     handle);
        }
        g_leads.erase(g_leads.begin() + (l - g_leads.data()));
        l = nullptr;
    }
    if (!l) {
        if (g_leads.size() >= kMaxLeads) return;
        g_leads.push_back(EventLead{});
        l = &g_leads.back();
    }
    l->handle = handle;
    l->entity = entity;
    l->anim = anim;
    l->since = seconds();
    l->leader = leader;
    l->mine = false;
    publish_leads();
    if (++g_lead_lines <= 120) {
        const uintptr_t chr = chr_by_net_handle(handle);
        LOG_INFO("[coop] Animation %d on %d (%08X) began in another player's game: that game moves it until it ends "
                 "(%s here)", anim, entity, handle, chr ? mover(chr) : "not loaded");
    }
}

namespace {

bool install_own_test() {
    // mov rcx,[rcx+528h] (PTDE: push esi ; mov esi,[ecx+2B4h])
    static const uint8_t k[7] = {0x48, 0x8B, 0x89, 0x28, 0x05, 0x00, 0x00};
    g_own_test_orig = reinterpret_cast<OwnTestFn>(detour(kOwnTest, k, sizeof(k), reinterpret_cast<void*>(&hk_own_test)));
    return g_own_test_orig != nullptr;
}

// Remastered: an event instance's +0x34 is its slot (PTDE +0x2C).
constexpr uintptr_t kEventSlot = 0x34;  // PTDE 0x2C

void note_ai_state(int entity, int state) {
    if (gauge_boss(entity)) {
        if (state) {
            g_awake_bosses.insert(entity);  // the AI line below says so
        } else {
            g_awake_bosses.erase(entity);
        }
    }
    if (!g_state.active) return;
    static int lines = 0;
    const uintptr_t chr = chr_by_entity(entity);
    uint32_t team = 0;
    if (!chr || !read32(chr + kChrTeam, &team)) return;
    if (team != kBossTeam) {
        note_sleeper(entity, chr, state);
        // Other enemies an event wakes (the Undead Burg's ambushes: a hollow behind crates that jumps at the player
        // within 5 m, 11015110; one that drops in, 11015111), for the 2026-11-01 report of one that seemed to wake as
        // a plain enemy: which run woke it and which game moves it then. The switches off (every load) are not logged.
        static int woken = 0;
        if (!state || woken >= 60) return;
        ++woken;
        uint32_t id = 0, by = 0;
        if (g_cur_event) {
            read32(g_cur_event + kEventId, &id);
            read32(g_cur_event + kEventPlayer, &by);
        }
        game::Vec3 at{}, me{};
        const bool where = game::chr_position(chr, &at) && game::position(&me, nullptr);
        LOG_INFO("[coop] Enemy %d: AI switched on by %s %d%s; moved by %s, %.0f m from us", entity,
                 g_cur_event ? "event" : "Lua", static_cast<int>(id),
                 static_cast<int>(by) >= 10001 && static_cast<int>(by) <= 10010 ? " (a run another player's game started)"
                                                                                : "",
                 mover(chr), where ? dist3(me, at) : -1.0f);
        return;
    }
    if (lines >= 80) return;
    uint32_t id = 0, slot = 0, by = 0;
    if (g_cur_event) {
        read32(g_cur_event + kEventId, &id);
        read32(g_cur_event + kEventSlot, &slot);
        read32(g_cur_event + kEventPlayer, &by);
    }
    ++lines;
    LOG_INFO("[coop] Boss %d: AI switched %s by %s %d (slot %d)%s; it was %s here", entity, state ? "on" : "off",
             g_cur_event ? "event" : "Lua", static_cast<int>(id), static_cast<int16_t>(slot & 0xFFFF),
             static_cast<int>(by) >= 10001 && static_cast<int>(by) <= 10010 ? ", a run another player's game started"
                                                                            : "",
             ai_off_here(chr) ? "off" : "on");
}

// PTDE's naked hk_set_ai passed eax (entity) and [esp+4] (state) on. Remastered: (rcx Lua events, edx entity, r8b
// state).
uintptr_t hk_set_ai(uintptr_t lua, int entity, uintptr_t state, uintptr_t r9) {
    note_ai_state(entity, static_cast<int>(state & 0xFF));
    return g_set_ai_orig(lua, entity, state, r9);
}

// Event animations forced on a boss or a watched enemy (EMEVD 2003[18] -> 0xD719C0 -> the ChrIns event animation
// 0xE69590, which motion.cpp's hook passes on): the event that ran it here and whether another player's game started
// that run, then four times a second for 8 s which game moves the character, where it is, whether the animation
// still plays in this game (the request at [chr+0x10]+4; Remastered [chr+0x20]+4) and what this game bids for it
// (diagnostic: a scripted leap or flight that goes astray in co-op, docs "World events").
constexpr double kAnimWatchTime = 8.0;
int g_watch_entity = 0;
int g_watch_anim = 0;
double g_watch_from = 0;
double g_watch_next = 0;
int g_anim_lines = 0;

const char* mover(uintptr_t chr) {
    uintptr_t current = 0, own_ai = 0, net_ai = 0;
    if (!read_ptr(chr + kChrManip, &current) || !read_ptr(chr + kChrOwnAi, &own_ai) ||
        !read_ptr(chr + kChrNetAi, &net_ai)) {
        return "?";
    }
    return current == own_ai ? "this game (own AI)" : current == net_ai ? "another game (network)" : "neither (?)";
}

void anim_watch_tick() {
    if (!g_watch_chr) return;
    const double t = seconds();
    if (t - g_watch_from > kAnimWatchTime || game::loading() || g_anim_lines >= 600 ||
        chr_by_entity(g_watch_entity) != g_watch_chr) {
        g_watch_chr = 0;
        return;
    }
    if (t < g_watch_next) return;
    g_watch_next = t + 0.25;
    uintptr_t request = 0;
    int32_t playing = -1;
    game::Vec3 at{};
    if (!game::chr_position(g_watch_chr, &at)) return;
    if (read_ptr(g_watch_chr + kChrAnimRequest, &request) && request) read(request + kRequestAnim, &playing);
    char bid[24] = "none lately";
    if (t - g_watch_bid_at <= 0.5) sprintf_s(bid, "%u", g_watch_bid);
    ++g_anim_lines;
    LOG_INFO("[coop] Event animation %d on %d, +%.2f s: moved by %s, event animation %d here, AI %s, at (%.1f, %.1f, "
             "%.1f), our bid %s",
             g_watch_anim, g_watch_entity, t - g_watch_from, mover(g_watch_chr), playing,
             ai_off_here(g_watch_chr) ? "off" : "on", at.x, at.y, at.z, bid);
}

}  // namespace

void note_event_anim(uintptr_t chr, int anim, bool loop) {
    if (!g_state.active || GetCurrentThreadId() != g_main_thread || !chr || chr == game::player()) return;
    if (g_cur_event) {
        uint32_t id = 0, by = 0;
        read32(g_cur_event + kEventId, &id);
        read32(g_cur_event + kEventPlayer, &by);
        lead_event_anim(chr, anim, loop, static_cast<int>(by) >= 10001 && static_cast<int>(by) <= 10010,
                        static_cast<int>(id));
    }
    if (g_cur_event) {
        uint32_t team = 0;
        if (read32(chr + kChrTeam, &team) && team == kBossTeam) {
            if (const int boss = gauge_boss_of(chr)) mark_awake(boss, "an event animation on it");
        }
    }
    if (g_anim_lines >= 600) return;
    uint32_t id = 0, slot = 0, by = 0;
    if (g_cur_event) {
        read32(g_cur_event + kEventId, &id);
        read32(g_cur_event + kEventSlot, &slot);
        read32(g_cur_event + kEventPlayer, &by);
    }
    const bool remote_run = static_cast<int>(by) >= 10001 && static_cast<int>(by) <= 10010;
    // Another animation on the character being watched (from an event, the network or the engine) is logged too.
    if (chr == g_watch_chr && seconds() - g_watch_from <= kAnimWatchTime) {
        ++g_anim_lines;
        LOG_INFO("[coop] Event animation %d on %d, +%.2f s: animation %d starts here (%s %d%s)", g_watch_anim,
                 g_watch_entity, seconds() - g_watch_from, anim, g_cur_event ? "event" : "not an event",
                 static_cast<int>(id), remote_run ? ", a run another player's game started" : "");
        return;
    }
    if (!g_cur_event) return;
    int entity = 0;
    for (int e : kWatchedEnemies) {
        if (chr_by_entity(e) == chr) entity = e;
    }
    uint32_t team = 0;
    if (!entity && read32(chr + kChrTeam, &team) && team == kBossTeam) {
        for (int e : kGaugeBosses) {
            if (chr_by_entity(e) != chr) continue;
            entity = e;
            break;
        }
    }
    if (!entity) return;
    g_watch_chr = chr;
    g_watch_entity = entity;
    g_watch_anim = anim;
    g_watch_from = seconds();
    g_watch_next = 0;
    g_watch_bid_at = -100;
    ++g_anim_lines;
    LOG_INFO("[coop] Event animation %d on %d by event %d (slot %d)%s", anim, entity, static_cast<int>(id),
             static_cast<int16_t>(slot & 0xFFFF), remote_run ? ", a run another player's game started" : "");
    anim_watch_tick();
}

namespace {

// ---------------------------------------------------------------- Remastered's Multiplayer Count condition (D59)
// Remastered only: its events have a condition PTDE's lack, "IF Multiplayer Count" (3[24]; EcTestMultiCount, vtable
// 0x12ADE38, its update slot 1 0xC7C70: +0x28 the comparison, 0 == 1 != 2 > 3 < 4 >= 5 <=, +0x29 the count; the result
// bit 0 of +0x10). The game's update counts the players of a vanilla session (0 offline). In PTDE the four events both
// games have (Solaire's and Lautrec's signs, 11005030, 11005033, 11015100, 11015103: "count <= 2") have no such
// condition, and the twelve Remastered-only "count >= 3" events are Remastered's own scaling of bosses by the number
// of players, which PTC's scaling replaces (D45). So every use is answered with the count of a game alone, 1 (D59):
// the four take PTDE's path and the twelve never fire.
constexpr uintptr_t kMultiCountVtable = 0x12ADE38;
constexpr uintptr_t kMultiCountUpdate = 0xC7C70;  // vtable slot 1
constexpr unsigned kMultiCountAnswer = 1;

// (rcx the condition, xmm1 dt, r8 the event), as the game's update.
uintptr_t multi_count_update(uintptr_t test, float, uintptr_t, uintptr_t) {
    uint8_t cmp = 0, count = 0, bits = 0;
    if (!read8(test + 0x28, &cmp) || !read8(test + 0x29, &count) || !read8(test + 0x10, &bits)) return 0;
    bool yes = true;  // the game's own answer to a comparison it does not know
    switch (cmp) {
        case 0: yes = kMultiCountAnswer == count; break;
        case 1: yes = kMultiCountAnswer != count; break;
        case 2: yes = kMultiCountAnswer > count; break;
        case 3: yes = kMultiCountAnswer < count; break;
        case 4: yes = kMultiCountAnswer >= count; break;
        case 5: yes = kMultiCountAnswer <= count; break;
        default: break;
    }
    bits = static_cast<uint8_t>((bits & 0xFE) | (yes ? 1 : 0));
    write(test + 0x10, &bits, sizeof(bits));
    return 0;
}

}  // namespace

// Remastered: the first half's hooks are installed by install_first_half() (rules.cpp), in PTDE's order among
// themselves; this half's follow them in PTDE's order. A redirected call's original is known (its expected target), so
// it is set before the redirect: the game's thread may call the hook at once.
int install() {
    int failed = 0;
    {
        // mov [rsp+8],rbx ; mov [rsp+10h],rbp (PTDE: push ebp ; mov ebp,esp ; and esp,-16)
        static const uint8_t k[10] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10};
        g_set_ai_orig = reinterpret_cast<SetAiFn>(detour(kSetAiState, k, sizeof(k), reinterpret_cast<void*>(&hk_set_ai)));
        if (!g_set_ai_orig) LOG_ERROR("[coop] Boss AI diagnostic: Set Character AI State does not match this build");
    }
    {
        // mov [rsp+8],rbx ; push rdi ; sub rsp,20h (PTDE: mov eax,[edi+0Ch] ; mov cl,[eax+14h])
        static const uint8_t k[10] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20};
        g_set_disabled_orig = reinterpret_cast<SetDisabledFn>(
            detour(kSetDisabledFn, k, sizeof(k), reinterpret_cast<void*>(&hk_set_disabled)));
        if (!g_set_disabled_orig) LOG_ERROR("[coop] Crystal lizards: the game's disable does not match this build");
    }
    failed += install_first_half();
    failed += install_one("unloaded ground forgotten (a far player's copy)", install_ground_guard());
    failed += install_one("health lost to lasting effects counted (Death Knell)", install_tick_loss());
    {
        // push rbx ; sub rsp,20h ; cmp byte ptr [rcx+224h],0 (PTDE: push ebx ; xor bl,bl ; push esi ; mov esi,[esp+0Ch])
        static const uint8_t k[13] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x80, 0xB9, 0x24, 0x02, 0x00, 0x00, 0x00};
        g_getflag_orig = reinterpret_cast<GetFlagFn>(detour(kGetFlag, k, sizeof(k), reinterpret_cast<void*>(&hk_get_flag)));
        failed += install_one("guest item flags", g_getflag_orig != nullptr);
    }
    {
        // mov [rsp+8],rbx ; mov [rsp+18h],rsi (PTDE: mov eax,[esp+8] ; mov ecx,[esp+4])
        static const uint8_t k[10] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x18};
        g_remove_orig =
            reinterpret_cast<ItemRemoveFn>(detour(kItemRemove, k, sizeof(k), reinterpret_cast<void*>(&hk_item_remove)));
        failed += install_one("guest item pickup", g_remove_orig != nullptr);
    }
    failed += install_one("cutscenes into another map take every player", install_cut_warp());
    g_point_lookup = va(kPointLookup);
    failed += install_one("cutscene arrival point lookup",
                          redirect_call(kPointLookupSite, kPointLookup, reinterpret_cast<const void*>(&hk_point_lookup)));
    g_world_res_update = reinterpret_cast<WorldResUpdateFn>(va(kWorldResUpdate));
    for (uintptr_t site : kWorldResUpdateSites) {
        failed += install_one("a cutscene's map is loaded for it",
                              redirect_call(site, kWorldResUpdate, reinterpret_cast<const void*>(&hk_world_res_update)));
    }
    g_anim_wait = reinterpret_cast<AnimWaitFn>(va(kAnimWait));
    for (uintptr_t site : kAnimWaitSites) {
        failed += install_one("animation waits on copies another game moves",
                              redirect_call(site, kAnimWait, reinterpret_cast<const void*>(&hk_anim_wait)));
    }
    g_net_priority_orig = reinterpret_cast<BidFn>(va(kNetPriority));
    failed += install_one("enemies moved by a game whose player is near",
                          redirect_call(kNetPrioritySite, kNetPriority, reinterpret_cast<const void*>(&hk_net_priority)));
    {
        // movsxd rdi,dword ptr [rsi+0F8h]: the start of the inlined reset's loop (PTDE: the call of the reset)
        static const uint8_t k[7] = {0x48, 0x63, 0xBE, 0xF8, 0x00, 0x00, 0x00};
        failed += install_one("enemies the session host no longer hands us",
                              mid_hook(kListTakenSite, k, sizeof(k), &note_list_taken));
    }
    failed += install_one("a living player's update with no health", install_remote_hp());
    failed += install_one("event animations moved by the game that began them", install_own_test());
    g_sep_guest_orig = reinterpret_cast<PassFn>(va(kSepGuestOrig));
    failed += install_one("Black Separation Crystal (guest)",
                          redirect_call(kSepGuestSite, kSepGuestOrig, reinterpret_cast<const void*>(&hk_separation_guest)));
    g_sep_host_orig = reinterpret_cast<PassFn>(va(kSepHostOrig));
    failed += install_one("Black Separation Crystal (host)",
                          redirect_call(kSepHostSite, kSepHostOrig, reinterpret_cast<const void*>(&hk_separation_host)));
    failed += install_one("Multiplayer Count answered as a game alone (D59)",
                          swap_pointer(kMultiCountVtable + 8, kMultiCountUpdate,
                                       reinterpret_cast<const void*>(&multi_count_update)));
    return failed;
}

void set_guest_world_events(bool on) { g_world_events = on; }

void set_anim_done_listener(void (*fn)(int entity, int anim)) { g_anim_done_fn = fn; }

void remote_anim_done(int entity, int anim) {
    auto& times = g_anim_done_heard[{entity, anim}];
    const double t = seconds();
    times.erase(std::remove_if(times.begin(), times.end(), [&](double at) { return t - at > 15.0; }), times.end());
    if (times.size() < 8) times.push_back(t);
}

void track_safe_position() {
    const double t = seconds();
    if (t - g_last_spot < 0.25) return;
    g_last_spot = t;
    const uintptr_t me = game::player();
    int32_t hp = 0;
    game::Vec3 pos{};
    if (!me || game::loading() || !read(me + kChrHp, &hp) || hp <= 0 || !game::position(&pos, nullptr)) {
        return;
    }
    // Not while falling: a stain in the air or at the bottom of a pit cannot be reached.
    static game::Vec3 last{};
    static double last_t = 0;
    const double dt = t - last_t;
    const bool falling = last_t > 0 && dt < 1.0 && (last.y - pos.y) / dt > 4.0;
    last = pos;
    last_t = t;
    if (falling) return;
    g_spots[g_spot_next] = SafeSpot{t, pos, game::map_id()};
    g_spot_next = (g_spot_next + 1) % 32;
    if (g_spot_count < 32) ++g_spot_count;
}

namespace {

// What happens to our bloodstain, for the report of 2026-10-13 ("the bloodstain, at least for the guest, is not
// working properly"; both of the guest's stains had been written where the game puts them). Logged when it
// changes: where we died; the record (GameDataMan+0x18 exists, [+0x1C]: +0 position, +0x34 humanity, +0x38
// souls, +0x3C map), which the game takes from where our replay record starts, up to about 9 s before the death
// (28 samples of 1/3 s); its marker (BloodStainMan = [LuaEvents+0xC]: +0x60 position object, +0x68 effect),
// which every load puts back (0xEE2E90 -> 0xDB6010); standing within the 1.2 m the game offers it from; taking it.
// Remastered: GameDataMan+0x38 says whether the record exists (a byte), +0x40 is the record (the same fields);
// BloodStainMan = [LuaEvents]+0x18: +0x68 the position object (its position first, as in PTDE), +0x78 the effect, as
// the marker function 0x4108B0 makes them.
constexpr uintptr_t kGdmStainExists = 0x38;  // PTDE 0x18 (the low byte of a word)
constexpr uintptr_t kGdmStainRecord = 0x40;  // PTDE 0x1C
constexpr uintptr_t kLuaStainMan = 0x18;     // PTDE 0xC
constexpr uintptr_t kStainPosObj = 0x68;     // PTDE 0x60
constexpr uintptr_t kStainEffect = 0x78;     // PTDE 0x68
constexpr float kStainReach = 1.2f;  // FrpgEventConditionSelfBlood (0xD5B330): radius DAT_01160784

bool read_vec(uintptr_t addr, game::Vec3* out) {
    float v[3] = {};
    if (!read(addr, v, sizeof(v))) return false;
    std::memcpy(out, v, sizeof(v));
    return true;
}

float distance(const game::Vec3& a, const game::Vec3& b) {
    const float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

void track_bloodstain() {
    static double last = 0;
    static int lines = 0;
    const double t = seconds();
    if (t - last < 0.25 || lines > 150 || !game::in_game()) return;
    last = t;
    auto log_line = [&](const char* fmt, auto... args) {
        ++lines;
        LOG_INFO(fmt, args...);
    };
    const uintptr_t me = game::player();
    game::Vec3 here{};
    const bool placed = me && !game::loading() && game::position(&here, nullptr);
    // Our death.
    static bool dead = false;
    static game::Vec3 died_at{};
    static bool died_known = false;
    int32_t hp = 1;
    if (placed && read(me + kChrHp, &hp)) {
        if (hp <= 0 && !dead) {
            dead = true;
            died_at = here;
            died_known = true;
            log_line("[coop] We died at (%.1f, %.1f, %.1f) map %08X%s", here.x, here.y, here.z,
                     static_cast<uint32_t>(game::map_id()),
                     game::flag(kDeathLatch) ? " (death flag 4000 was already on: this death will not start)" : "");
        } else if (hp > 0) {
            dead = false;
        }
    }
    // The record.
    const uintptr_t gdm = game::game_data_man();
    uintptr_t rec = 0;
    uint8_t flags = 0;
    uint32_t map = 0, souls = 0, humanity = 0;
    game::Vec3 at{};
    if (!gdm || !read8(gdm + kGdmStainExists, &flags) || !read_ptr(gdm + kGdmStainRecord, &rec) || !rec ||
        !read_vec(rec, &at) || !read32(rec + 0x3C, &map) || !read32(rec + 0x38, &souls) ||
        !read32(rec + 0x34, &humanity)) {
        return;
    }
    // A record with no souls (-1, after a pick-up or before the first death) shows no marker.
    const bool exists = flags != 0 && static_cast<int>(souls) >= 0;
    static bool seen_exists = false;
    static game::Vec3 seen_at{};
    static uint32_t seen_map = 0;
    static int seen_souls = 0;
    static bool seen_once = false;
    static bool standing = false;
    const int player_souls = game::souls();
    static int souls_at_stain = -1;
    if (!seen_once || exists != seen_exists || (exists && (distance(at, seen_at) > 0.05f || map != seen_map ||
                                                           static_cast<int>(souls) != seen_souls))) {
        if (exists) {
            char from_death[64] = "";
            if (died_known) std::snprintf(from_death, sizeof(from_death), ", %.1f m from where we died", distance(at, died_at));
            log_line("[coop] Bloodstain: at (%.1f, %.1f, %.1f) map %08X with %d souls and %d humanity%s", at.x, at.y,
                     at.z, map, static_cast<int>(souls), static_cast<int>(humanity), from_death);
        } else if (seen_once && seen_exists) {
            if (standing && souls_at_stain >= 0) {
                log_line("[coop] Bloodstain taken: souls %d -> %d", souls_at_stain, player_souls);
            } else {
                log_line("[coop] Bloodstain: gone (we were not standing at it)");
            }
        } else if (!seen_once) {
            log_line("[coop] Bloodstain: none");
        }
        seen_exists = exists;
        seen_at = at;
        seen_map = map;
        seen_souls = static_cast<int>(souls);
        seen_once = true;
        died_known = died_known && exists;
    }
    if (!placed) return;
    // The marker, once the map is in.
    uintptr_t lua = 0, man = 0, pos_obj = 0, effect = 0;
    read_ptr(va(game::kLuaEventsVar), &lua);
    if (lua) read_ptr(lua + kLuaStainMan, &man);
    if (man) {
        read_ptr(man + kStainPosObj, &pos_obj);
        read_ptr(man + kStainEffect, &effect);
    }
    const int marker = (man ? 1 : 0) + (pos_obj ? 2 : 0) + (effect ? 4 : 0);
    static int seen_marker = -1;
    static game::Vec3 seen_marker_at{};
    game::Vec3 marker_at{};
    const bool marker_placed = pos_obj && read_vec(pos_obj, &marker_at);
    if (marker != seen_marker || (marker_placed && distance(marker_at, seen_marker_at) > 0.05f)) {
        if (marker_placed) {
            log_line("[coop] Bloodstain marker at (%.1f, %.1f, %.1f), effect %s; we are %.1f m from it", marker_at.x,
                     marker_at.y, marker_at.z, effect ? "on" : "off", distance(marker_at, here));
        } else {
            log_line("[coop] Bloodstain marker: none (manager %s, record %s)", man ? "present" : "missing",
                     exists ? "exists" : "empty");
        }
        seen_marker = marker;
        seen_marker_at = marker_at;
    }
    // Standing at it.
    if (exists && marker_placed) {
        const float d = distance(marker_at, here);
        if (d <= kStainReach && !standing) {
            standing = true;
            souls_at_stain = player_souls;
            log_line("[coop] At our bloodstain (%.1f m; the game offers it within %.1f m)", d, kStainReach);
        } else if (d > kStainReach + 1.0f && standing) {
            standing = false;
            log_line("[coop] Left our bloodstain without taking it (%.1f m)", d);
        }
    } else if (!exists) {
        standing = false;
    }
}

}  // namespace

// The record above is the one the game pays from when the stain is taken (FrpgEventConditionSelfBlood, the event's
// pick-up), so halving it there halves what the stain gives back.
bool halve_bloodstain(int* souls_was, int* humanity_was, int* souls_now, int* humanity_now) {
    const uintptr_t gdm = game::game_data_man();
    uintptr_t rec = 0;
    uint8_t flags = 0;
    int32_t s = 0, h = 0;
    if (!gdm || !read8(gdm + kGdmStainExists, &flags) || !read_ptr(gdm + kGdmStainRecord, &rec) || !rec ||
        !read(rec + 0x38, &s) || !read(rec + 0x34, &h)) {
        return false;
    }
    if (flags == 0 || s < 0 || (s <= 0 && h <= 0)) return false;  // none, or nothing in it
    const int32_t s2 = s / 2, h2 = h > 0 ? h / 2 : 0;
    if (!write(rec + 0x38, &s2, sizeof(s2)) || !write(rec + 0x34, &h2, sizeof(h2))) return false;
    if (souls_was) *souls_was = s;
    if (humanity_was) *humanity_was = h;
    if (souls_now) *souls_now = s2;
    if (humanity_now) *humanity_now = h2;
    return true;
}

namespace {

// A guest keeps the chr type they joined with (own_chr_type): every arrival in the host's world puts it back
// (hk_arrival) and the way home restores it. Reverse Hollowing at a bonfire in the host's world makes a hollow
// guest human (8 -> 0) while they stand there; without this, their next death, the next bonfire warp
// they followed and the trip home made them hollow again, after the humanity was paid.
void track_own_chr_type() {
    if (!g_state.active || !g_state.guest || g_state.invader || g_state.leaving || g_state.own_chr_type != 8) return;
    if (game::loading() || game::own_world()) return;
    const uintptr_t me = game::player();
    int32_t hp = 0;
    if (!me || !read(me + kChrHp, &hp) || hp <= 0) return;
    if (game::chr_type() != 0) return;
    g_state.own_chr_type = 0;
    LOG_INFO("[coop] Reverse Hollowing in the host's world: we stay human from now on (was hollow on joining)");
}

}  // namespace

bool set_player_chr_type(int chr_type) {
    const uintptr_t pgd = game::player_game_data();
    if (!pgd || !game::player()) return false;
    __try {
        set_chr_type(pgd, chr_type);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

void set_remote_players(const std::vector<RemotePlayer>& players) { g_remote = players; }

uint32_t driven_lift_map() { return kDrivenLiftMap; }

void set_looks(const std::vector<ChrLook>& looks) { set_looks_impl(looks); }
uint8_t chr_look(uintptr_t chr) { return look_of(chr); }

namespace {

// ---------------------------------------------------------------- map objects on a loop, in step in every game
// Anor Londo's two lifts by the first bonfire (objects 1511401 and 1511402, m15_01) loop their animation 0 for good:
// the map's load starts it (event 0: 2003[18] [1511401, 0, 1], with flag 12 on), so each game's cages run from that
// game's own load, and stand at other heights in another game. The user's Deck invaded a world there (2026-11-27):
// riding a cage down in its own game, it floated and flew about in the host's game, whose cage was elsewhere. The
// game that leads in a map (session.cpp loop_phase_tick: the host there, else a co-op player, else an invader) sends
// its cages' time every 2 s, and the other games set theirs to it.
// The object's animations: obj+0x9C -> {count, slots of 0x60}; a slot's +4 is its animation control (the game's
// subclass of hkaDefaultAnimationControl, vtable 0x1195A0C, whose update, slot 3, is Havok's 0x7C27F0): +8 the local
// time (it gains dt x speed (+0x40) each frame and wraps at the duration), +0xC its weight, +0x28 the binding ->
// +0xC the animation -> +0xC its duration (10.0 s for these cages, read 2026-11-27).
// Remastered: ObjIns+0xC8 -> {count, +8 the slots, 0x78 each} (the object's maker 0x2F9E30 stores it, with
// ObjTaeAnimEvent's constructor 0x300C70); a slot's +8 is its control (vtable 0x13460D0, whose update, slot 3 at
// +0x18, is Havok's 0x84C1A0): +0x10 the local time, +0x14 its weight, +0x5C its speed, +0x38 the binding (bit 0 of the
// pointer is a mark, cleared) -> +0x18 the animation -> +0x14 its duration. The object of an entity comes from the
// first half (obj_by_entity).
struct LoopObject {
    int entity;
    uint32_t map;  // the map id's high 16 bits
};
constexpr LoopObject kLoopObjects[] = {{1511401, 0x0F010000}, {1511402, 0x0F010000}};
constexpr uintptr_t kHavokControlUpdate = 0x84C1A0;  // PTDE 0x007C27F0
constexpr uintptr_t kObjAnims = 0xC8;               // PTDE 0x9C
constexpr uintptr_t kObjAnimSlots = 8;              // PTDE 4
constexpr uintptr_t kObjAnimSlotBytes = 0x78;       // PTDE 0x60
constexpr uintptr_t kSlotControl = 8;               // PTDE 4
constexpr uintptr_t kControlUpdate = 0x18;          // PTDE 0xC (vtable slot 3)
constexpr uintptr_t kControlTime = 0x10;            // PTDE 8
constexpr uintptr_t kControlWeight = 0x14;          // PTDE 0xC
constexpr uintptr_t kControlSpeed = 0x5C;           // PTDE 0x40
constexpr uintptr_t kControlBinding = 0x38;         // PTDE 0x28
constexpr uintptr_t kBindingAnim = 0x18;            // PTDE 0xC
constexpr uintptr_t kAnimDuration = 0x14;           // PTDE 0xC
int g_loop_lines = 0;

float read_float(uintptr_t at, bool* ok) {
    float f = 0;
    *ok = read(at, &f);
    return f;
}

// The control playing the object's loop (the heaviest that runs Havok's update), 0 none.
uintptr_t loop_control(uintptr_t obj, float* duration) {
    uintptr_t ctrl = 0, slots = 0;
    uint32_t count = 0;
    if (!obj || !read_ptr(obj + kObjAnims, &ctrl) || !ctrl || !read32(ctrl, &count) ||
        !read_ptr(ctrl + kObjAnimSlots, &slots) || !slots || count == 0 || count > 16) {
        return 0;
    }
    uintptr_t best = 0;
    float best_weight = 0;
    for (uint32_t i = 0; i < count; ++i) {
        uintptr_t c = 0, vt = 0, update = 0, binding = 0, anim = 0;
        if (!read_ptr(slots + i * kObjAnimSlotBytes + kSlotControl, &c) || !c || !read_ptr(c, &vt) ||
            !read_ptr(vt + kControlUpdate, &update) || update != va(kHavokControlUpdate) ||
            !read_ptr(c + kControlBinding, &binding) || !(binding &= ~static_cast<uintptr_t>(1)) ||
            !read_ptr(binding + kBindingAnim, &anim) || !anim) {
            continue;
        }
        bool ok1 = false, ok2 = false, ok3 = false;
        const float weight = read_float(c + kControlWeight, &ok1);
        const float dur = read_float(anim + kAnimDuration, &ok2);
        const float speed = read_float(c + kControlSpeed, &ok3);
        if (!ok1 || !ok2 || !ok3 || !(dur > 0.05f) || !(speed > 0) || !(weight > best_weight)) continue;
        best = c;
        best_weight = weight;
        *duration = dur;
    }
    return best;
}

}  // namespace

std::vector<LoopPhase> loop_phases(uint32_t map) {
    std::vector<LoopPhase> out;
    for (const LoopObject& l : kLoopObjects) {
        if (l.map != map) continue;
        float dur = 0;
        const uintptr_t c = loop_control(obj_by_entity(l.entity), &dur);
        bool ok = false;
        const float t = c ? read_float(c + kControlTime, &ok) : 0;
        if (c && ok && t >= 0 && t <= dur + 0.01f) out.push_back({l.entity, t, dur});
    }
    return out;
}

bool loop_map(uint32_t map) {
    for (const LoopObject& l : kLoopObjects) {
        if (l.map == map) return true;
    }
    return false;
}

void set_loop_phase(int entity, float time, float duration, const char* from) {
    float dur = 0;
    const uintptr_t c = loop_control(obj_by_entity(entity), &dur);
    if (!c || std::fabs(dur - duration) > 0.01f || !(duration > 0.05f)) return;
    bool ok = false;
    const float ours = read_float(c + kControlTime, &ok);
    if (!ok) return;
    float want = std::fmod(time, duration);
    if (want < 0) want += duration;
    float off = std::fabs(want - ours);
    off = (std::min)(off, duration - off);  // around the loop
    if (off < 0.1f) return;
    if (!write(c + kControlTime, &want, sizeof(want))) return;
    if (++g_loop_lines <= 40) {
        LOG_INFO("[coop] Looping object %d: in step with %s's (%.2f s of its %.1f s loop; ours was at %.2f, %.2f s off)",
                 entity, from, want, duration, ours, off);
    }
}

const InvaderLift* invader_lifts(size_t* n) {
    *n = sizeof(kInvaderLifts) / sizeof(kInvaderLifts[0]);
    return kInvaderLifts;
}

// PTDE 3258 (rules_internal.h: defined here while the halves are apart).
void (*detail::g_lever_listener)(int objact) = nullptr;

void set_lever_listener(void (*fn)(int objact)) { g_lever_listener = fn; }

void invader_pulled_lever(int objact) {
    for (const InvaderLever& lv : kInvaderLevers) {
        if (lv.objact != objact) continue;
        if (!g_invader_lift_ours.count(lv.event)) {
            LOG_INFO("[coop] Lift %d: an invader pulled its lever %d; another co-op game calls it for them", lv.event,
                     objact);
            return;
        }
        g_lever_pending[objact] = seconds();
        return;
    }
}

void set_invader_lift_caller(int event, bool ours) {
    if (ours == (g_invader_lift_ours.count(event) != 0)) return;
    if (ours) {
        g_invader_lift_ours.insert(event);
    } else {
        g_invader_lift_ours.erase(event);
    }
    LOG_INFO("[coop] Lift %d: %s", event,
             ours ? "our game calls it for the invaders (the co-op player nearest the head of the session in its maps)"
                  : "our game no longer calls it for the invaders");
}

void set_lift_driver(bool someone, bool ours, uintptr_t chr, const std::string& who) {
    if (!someone) ours = false;
    static std::string last_who;
    if (someone != g_lift_someone || ours != g_lift_ours || (someone && !ours && who != last_who)) {
        if (!someone) {
            LOG_INFO("[coop] The Demon Ruins lift: no player in its map");
        } else if (ours) {
            LOG_INFO("[coop] The Demon Ruins lift moves for our game now: it answers every player in its map");
        } else {
            LOG_INFO("[coop] The Demon Ruins lift moves for %s's game now: ours takes its runs", who.c_str());
        }
    }
    last_who = someone && !ours ? who : std::string();
    g_lift_someone = someone;
    g_lift_ours = ours;
    g_lift_driver_chr = someone && !ours ? chr : 0;
    if (!someone || ours) g_lift_held = {};
}
void set_peer_spots(const std::vector<PeerSpot>& spots) { g_peer_spots = spots; }
uint32_t bid_for(uintptr_t chr) { return chr ? net_priority(chr) : 0; }
bool enemy_ai_off(uintptr_t chr) { return chr && ai_off_here(chr); }

namespace {

// Solaire's sign before the Bell Gargoyles (m10_01 event 11015100) is placed once a load, for a human player (and a
// host, which every game is here), while the Gargoyles live (flag 3), his summon character (6540) is loaded and none
// of his states 1004 (hostile), 1005 (dead), 1006, 1010 and 1011 is on in the world's flags. It needs no talk with
// him. On 2026-11-02 two human guests stood at that fog and no game placed the sign (the sign filter never saw it),
// and the log had none of those flags. Logged once a load, 5 s into that map, in a session.
// (Remastered's event also tests Multiplayer Count, answered as a game alone: D59.)
void npc_sign_watch() {
    static double in_map_since = 0;
    static bool told = false;
    const bool there = g_state.active && !game::loading() && game::player() &&
                       (static_cast<uint32_t>(game::map_id()) & 0xFFFF0000) == 0x0A010000;
    if (!there) {
        in_map_since = 0;
        if (game::loading()) told = false;
        return;
    }
    const double t = GetTickCount64() / 1000.0;
    if (in_map_since == 0) in_map_since = t;
    if (told || t - in_map_since < 5.0) return;
    told = true;
    LOG_INFO("[coop] Solaire's sign at the Bell Gargoyles (event 11015100): Gargoyles %s, his summon %s, his states "
             "1004 %d 1005 %d 1006 %d 1010 %d 1011 %d (any on: no sign), our character type %d (0 human)",
             game::flag(3) ? "dead (no sign)" : "alive", chr_by_entity(6540) ? "loaded" : "not loaded (no sign)",
             game::flag(1004) ? 1 : 0, game::flag(1005) ? 1 : 0, game::flag(1006) ? 1 : 0, game::flag(1010) ? 1 : 0,
             game::flag(1011) ? 1 : 0, game::chr_type());
}

// Lautrec's sign before the Gaping Dragon (m10_00 event 11005033) needs a human player (and a host, which every game
// is here), the Gaping Dragon alive (flag 2), his offer of help at Firelink (11020607, from his talk there), his state
// 1572 (at Firelink, freed by a player) or 1573 (away from it), not 1574 (hostile), and his summon character (6591)
// loaded. A player's report (2.7.x, 2026-11-30): the host found the sign and the guest did not. Logged once a load,
// 5 s into the Depths, in a session. (Remastered: Multiplayer Count too, D59.)
void lautrec_sign_watch() {
    static double in_map_since = 0;
    static bool told = false;
    const bool there = g_state.active && !game::loading() && game::player() &&
                       (static_cast<uint32_t>(game::map_id()) & 0xFFFF0000) == 0x0A000000;
    if (!there) {
        in_map_since = 0;
        if (game::loading()) told = false;
        return;
    }
    const double t = GetTickCount64() / 1000.0;
    if (in_map_since == 0) in_map_since = t;
    if (told || t - in_map_since < 5.0) return;
    told = true;
    LOG_INFO("[coop] Lautrec's sign at the Gaping Dragon (event 11005033): the dragon %s, his offer at Firelink "
             "(11020607) %d, his states 1572 %d 1573 %d (one needed) 1574 %d (on: no sign), his summon %s, our character "
             "type %d (0 human)", game::flag(2) ? "dead (no sign)" : "alive", game::flag(11020607) ? 1 : 0,
             game::flag(1572) ? 1 : 0, game::flag(1573) ? 1 : 0, game::flag(1574) ? 1 : 0,
             chr_by_entity(6591) ? "loaded" : "not loaded (no sign)", game::chr_type());
}

// Lautrec's presence at Firelink follows the state the games share, in every game of a session (kLautrecRoll): there
// while 1572 (freed by a player) or 1577 (freed himself) is on, away while 1573 is. His other states (his cell, hostile,
// dead, gone to Anor Londo) are left to the world's events. A difference that lasts 3 s (a load's own events have run
// by then) is put right here.
void lautrec_tick() {
    static double differs_since = 0;
    static int lines = 0;
    const bool there = g_state.active && !g_state.invader && !g_state.leaving && !game::loading() && game::player() &&
                       (static_cast<uint32_t>(game::map_id()) & 0xFFFF0000) == 0x0A020000;
    const uintptr_t chr = there ? chr_by_entity(6301) : 0;
    int want = -1;  // 1 there, 0 away, -1 not ours to say
    if (chr) {
        if (game::flag(1573)) {
            want = 0;
        } else if (game::flag(1572) || game::flag(1577)) {
            want = 1;
        }
    }
    if (want < 0 || chr_disabled(chr) == (want == 0)) {
        differs_since = 0;
        return;
    }
    const double t = GetTickCount64() / 1000.0;
    if (differs_since == 0) {
        differs_since = t;
        return;
    }
    if (t - differs_since < 3.0) return;
    differs_since = 0;
    set_chr_disabled(chr, want ? 0 : 1);
    if (++lines <= 20) {
        LOG_INFO("[coop] Lautrec at Firelink: %s here, as the world's state says (1572 %d 1573 %d 1577 %d)",
                 want ? "back" : "away", game::flag(1572) ? 1 : 0, game::flag(1573) ? 1 : 0, game::flag(1577) ? 1 : 0);
    }
}

}  // namespace

void tick() {
    beaten_boss_tick();
    g_main_thread = GetCurrentThreadId();
    static bool was_loading = false;
    const bool loading_now = game::loading();
    if (loading_now && !was_loading) g_load_began_at = GetTickCount64();
    was_loading = loading_now;
    npc_sign_watch();
    lautrec_sign_watch();
    lautrec_tick();
    // A co-op guest's loot and items follow the host's (single player) rules for as long as it is a guest, also
    // while it leaves (the area unload on the way home must clean up the same way the items were made).
    g_strict = (g_state.active && g_state.guest && !g_state.invader) ? 0 : 1;
    world_resetting();
    cut_wait_tick();
    npc_death_tick();
    if (game::loading() && !g_host_killed.empty()) g_host_killed.clear();
    if (game::loading() && !g_gains.empty()) g_gains.clear();  // a load frees the characters
    if (game::loading() && !g_mirroring_events.empty()) g_mirroring_events.clear();
    if (game::loading() && g_lift_held.at) g_lift_held = {};  // the lift's copy is made again after a load
    // The same for the events whose NPC step did not line up: a load frees them, and a later run at the same address
    // would be taken for one (its end not marked done at home; Grok d6d05cb9). Nor are they kept past the session.
    if ((game::loading() || !g_state.guest) && !g_unaligned_events.empty()) g_unaligned_events.clear();
    if (!g_state.active && !g_flag_churn.empty()) {
        g_flag_churn.clear();
        g_contested.clear();
    }
    if (g_npc_people != g_npc_people_logged && !game::loading()) {
        LOG_INFO("[coop] %u NPC(s) in the host's world are people, not wandering ghosts",
                 g_npc_people - g_npc_people_logged);
        g_npc_people_logged = g_npc_people;
    }
    apply_teams();
    note_hosted_session();
    if (!g_state.guest) {
        g_item_flags.clear();
        g_owned_flags.clear();
        g_hidden_items.clear();
    } else {
        hide_owned_items();
        if (g_state.active && !g_state.invader) track_safe_position();
        track_own_chr_type();
    }
    track_bloodstain();
    if (local_alive()) g_stain_this_death = false;
    track_watched_enemies();
    track_sleepers();
    track_boss_control();
    own_gauge_tick();
    boss_handover_tick();
    boss_target_tick();
    boss_copy_tick();
    stale_list_tick();
    anim_timeline_tick();
    party_team_tick();
    anim_watch_tick();
    hit_log_tick();
    lead_tick();
    invader_walls_tick();
    if (!seamless_rules()) return;
    if (g_state.host && !g_state.closing && game::session_state() == 3) game::keep_room_open();
}

void place_next_load_at(int map, float x, float y, float z, float angle) { arm_knell_place(map, x, y, z, angle); }

int placements() { return static_cast<int>(g_placements); }

void place_next_load_home(int map, float x, float y, float z, float angle) {
    arm_knell_place(map, x, y, z, angle);
    g_knell_what = "The way home";
    g_invader_knell_load = false;  // the way out of the invasion, not a load that stays in it
}

void arm_join_bonfire(int bonfire) { g_join_bonfire = bonfire; }

}  // namespace coop::rules
