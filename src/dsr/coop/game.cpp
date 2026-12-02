// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#include "game.h"

#include "hook.h"
#include "players.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cmath>
#include <cstring>

namespace coop::game {

namespace {

// Session (FrpgSessionManagerImp). x64: one calling convention, `this` in rcx.
constexpr uintptr_t kCreateSession = 0x50A740;  // PTDE 0xD2D4F0 thiscall(sess, map, timeout): (sess, float) -> bool
constexpr uintptr_t kJoinSession = 0x50AF20;    // PTDE 0xD2D320 (sess, NRSessionSearchResult*)
constexpr uintptr_t kLeaveSession = 0x50B420;   // PTDE 0xD2B460 (esi = sess): (sess)
constexpr uintptr_t kAbortSession = 0x50C1D0;   // PTDE 0xD2B060 stdcall(sess): state 0, no title transition
// PTDE's invitation helpers (0x6FE430 refresh, 0x6F9D90 copy, 0x6F8D80 valid, 0x6F8EE0 serialize, 0x6F95D0 init,
// 0x6F9770 deserialize, 0x6F9290 dtor, streams 0x592650 0x592910 0x592780 0x467560 0x570C80 0x570E40): Remastered's
// session design does not use them (session-design.md); the twins the session map found are 0x1071530 (refresh, via
// 0x50B4E0), 0x1068360 (copy), 0x1068D60 (valid), 0x10680F0 (init), 0x1068270 (dtor).
constexpr uintptr_t kWarpKick = 0x4AE9C0;       // PTDE 0xD62930 WarpNextStageKick (Lua native), no arguments
constexpr uintptr_t kSetFlagCore = 0x4F22B0;    // PTDE 0xD38CB0 (efm, id, value, 0)
constexpr uintptr_t kGetFlagCore = 0x4F23D0;    // PTDE 0xD38C40 (efm, id, 0) -> bool
constexpr uintptr_t kCallLua = 0x4A7520;        // PTDE 0xD65410 (script, name) -> bool

// EventFlagMan: +0x218 the active store (what the flag lookup 0x4F39A0 reads), stores of 0xF8 bytes from +0x28 (the
// own world's first, +0x120 the other world's; PTDE +0x10C, +0x14, +0x90).
constexpr uintptr_t kEfmActive = 0x218;
constexpr uintptr_t kEfmOwnStore = 0x28;

// PlayerGameData (GameDataMan+0x10) and GameDataMan fields.
constexpr uintptr_t kPgdHumanity = 0x84;    // PTDE 0x7C (likely: the +8 shift of the soul level)
constexpr uintptr_t kPgdSoulLevel = 0x90;   // PTDE 0x88 (GetLocalPlayerSoulLv: 0x4B0C10 -> 0x2E0360)
constexpr uintptr_t kPgdSouls = 0x94;       // PTDE 0x8C (likely: the +8 shift)
constexpr uintptr_t kPgdRing1 = 0x288;      // PTDE 0x280 (likely: the +8 shift)
constexpr uintptr_t kPgdRing2 = 0x28C;      // PTDE 0x284
constexpr uintptr_t kGdmDeaths = 0x98;      // PTDE 0x5C (AddDeathCount: 0x4B01F0 -> 0x7589D0; PTDE 0xD5DE20)

// Characters.
constexpr uintptr_t kWcmPlayer = 0x68;       // PTDE 0x3C
constexpr uintptr_t kWcmPlayerCount = 0x38;  // PTDE 0x24
constexpr uintptr_t kWcmPlayers = 0x40;      // PTDE 0x28
constexpr uintptr_t kWcmPlayerEntry = 0x38;  // PTDE 0x20
constexpr uintptr_t kChrType = 0xD4;         // PTDE 0x70 (getter 0x322180)
constexpr uintptr_t kChrCtrl = 0x68;         // PTDE 0x28
constexpr uintptr_t kCtrlBody = 0x28;        // PTDE 0x1C (the physics body: +0x10 position, +0x4 facing)
constexpr uintptr_t kCtrlAnim = 0x48;        // PTDE 0x2C (ActionCtrl), the animation played at +0x80 (PTDE +0x60)

uintptr_t deref(uintptr_t rva) {
    uintptr_t v = 0;
    return read_ptr(image() + rva, &v) ? v : 0;
}

template <typename T>
T field(uintptr_t base, uintptr_t off, T fallback) {
    if (!base) return fallback;
    T v;
    __try {
        std::memcpy(&v, reinterpret_cast<const void*>(base + off), sizeof(T));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return fallback;
    }
    return v;
}

template <typename T>
void put(uintptr_t base, uintptr_t off, T v) {
    if (!base) return;
    std::memcpy(reinterpret_cast<void*>(base + off), &v, sizeof(T));
}

template <typename Fn>
Fn fn(uintptr_t rva) {
    return reinterpret_cast<Fn>(image() + rva);
}

}  // namespace

uintptr_t game_man() { return deref(kGameManVar); }
uintptr_t game_data_man() { return deref(kGameDataManVar); }
uintptr_t sess_man() { return deref(kSessManVar); }
uintptr_t event_flag_man() { return deref(kEventFlagManVar); }

uintptr_t player() {
    const uintptr_t wcm = deref(kWorldChrManVar);
    return wcm ? field<uintptr_t>(wcm, kWcmPlayer, 0) : 0;
}

uintptr_t player_game_data() {
    const uintptr_t gdm = game_data_man();
    return gdm ? field<uintptr_t>(gdm, 0x10, 0) : 0;
}

int session_state() { return field<int>(sess_man(), kSessState, 0); }
int join_step() { return field<int>(sess_man(), kSessJoinStep, 0); }
void set_join_step(int step) { put<int>(sess_man(), kSessJoinStep, step); }

int member_count() {
    const uintptr_t s = sess_man();
    if (!s) return 0;
    const uintptr_t b = field<uintptr_t>(s, kSessMembersBegin, 0), e = field<uintptr_t>(s, kSessMembersEnd, 0);
    return e >= b ? static_cast<int>((e - b) / kSessMemberSize) : 0;
}

uint32_t pending_send_bytes() { return field<uint32_t>(sess_man(), 0x188, 0); }

bool own_world() { return field<uint8_t>(game_man(), kGmOwnWorld, 1) != 0; }
int chr_type() { return field<int>(player(), kChrType, -1); }
// PTDE PlayerIns+0x444. Found in the running game (2026-12-01): the player's +0x5D0 held 0x12010000 in the Asylum and
// 0x0E000000 after a warp to Blighttown (m14_00), nothing else in the first 0x1000 bytes did.
int map_id() { return field<int>(player(), 0x5D0, -1); }

bool position(Vec3* pos, float* angle) {
    const uintptr_t p = player();
    if (!p) return false;
    const uintptr_t ctrl = field<uintptr_t>(p, kChrCtrl, 0);
    const uintptr_t body = field<uintptr_t>(ctrl, kCtrlBody, 0);
    if (!body) return false;
    *pos = field<Vec3>(body, 0x10, Vec3{0, 0, 0});
    if (angle) *angle = field<float>(body, 0x4, 0.0f);
    return true;
}

int chr_action(uintptr_t chr) {
    const uintptr_t ctrl = chr ? field<uintptr_t>(chr, kChrCtrl, 0) : 0;
    const uintptr_t anim = ctrl ? field<uintptr_t>(ctrl, kCtrlAnim, 0) : 0;
    return anim ? field<int>(anim, 0x80, -1) : -1;
}

bool chr_position(uintptr_t chr, Vec3* pos) {
    const uintptr_t ctrl = field<uintptr_t>(chr, kChrCtrl, 0);
    const uintptr_t body = field<uintptr_t>(ctrl, kCtrlBody, 0);
    if (!body) return false;
    *pos = field<Vec3>(body, 0x10, Vec3{0, 0, 0});
    return true;
}

// Remastered: PlayerIns+0x354 (PTDE +0x284), written by SetFloor (0x326B50, at 0x326CBC; PTDE 0xE6E580) from the
// floor's part row (0x3E29C0: [row + [row+0x5C]] + 0x38, PTDE 0xDD6720), -2 at 0x326D47 as PTDE.
int play_region() {
    const uintptr_t p = player();
    const int r = p ? field<int>(p, 0x354, -1) : -1;
    return r >= 0 && r < 1000000 ? r : -1;
}

// The loaded maps' MSB regions (WorldPointManImp, [0x137D6E8]), as 0xD6C490 looks one up by entity id: +0x24 the
// number of id tables, then tables of 0x14 bytes from +0x28 {first id, last id, ?, count, (id, handle) pairs sorted
// by id} (0xD9C850); a handle is block << 20 | index, and +0x20 holds the blocks (0x1C bytes each), whose map data
// (+4) leads through +0x18 to the block's regions (+0x24: +8 count + 1, +0xC records) (0xD9C550). A record is the
// MSB's own: +0x10 position, +0x1C rotation in degrees.
// Remastered: WorldPointManImp is [0x1C7A4C8] (made at 0x3CE312, ctor 0x432390, PTDE 0xD9C6E0 at 0x47945B; 0x9E0
// bytes): +0x28 the block count (PTDE +0x1C), +0x30 the blocks (0x38 bytes each, PTDE 0x1C), +0x38 the number of id
// tables (PTDE +0x24), tables of 0x18 bytes from +0x40 {first id, last id, ?, count +0xC, the pairs' pointer +0x10}
// (the find 0x432300 via 0x432660, PTDE 0xD9C850). The resolve (0x432670 -> 0x4312B0, PTDE 0xD9C550): the block's map
// data [+8], its +0x28, the regions' list at +0x40 {+8 count + 1, +0xC offsets from the list, 0 for none}. A record has
// PTDE's layout (+0x10 position, +0x1C rotation; the lookup by id 0x3CF3D0 and its callers 0x47FF75 ... read them).
constexpr uintptr_t kWorldPointManVar = 0x1C7A4C8;  // PTDE 0x0137D6E8

uintptr_t region_record(uintptr_t wpm, uint32_t handle) {
    const uint32_t block = handle >> 20 & 0xFF, index = handle & 0xFFFFF;
    if (static_cast<int>(handle) < 0 || static_cast<int>(block) >= field<int>(wpm, 0x28, 0)) return 0;
    const uintptr_t blocks = field<uintptr_t>(wpm, 0x30, 0);
    const uintptr_t data = field<uintptr_t>(field<uintptr_t>(blocks, 8 + block * 0x38, 0), 0x28, 0);
    const uintptr_t list = field<uintptr_t>(data, 0x40, 0);
    const int count = field<int>(list, 8, 0) - 1;
    if (!list || static_cast<int>(index) >= count) return 0;
    const int off = field<int>(list, 0xC + index * 4, 0);
    return off ? list + off : 0;
}

bool invasion_point(int region, const Vec3& from, int map, float max_dist, float max_rise, InvasionPoint* out) {
    const uintptr_t wpm = deref(kWorldPointManVar);
    const int tables = field<int>(wpm, 0x38, 0);
    if (!wpm || tables <= 0 || tables > 64) return false;
    // The play region's own point: region 101010 (m10_01, play region 10) -> 1014010.
    const int wanted = region >= 0 ? (region / 1000) * 10000 + 4000 + region % 1000 : -1;
    const int our_map = map == -1 ? -1 : static_cast<int>(static_cast<uint32_t>(map) & 0xFFFF0000u);
    bool found = false;
    float best = max_dist * max_dist;
    for (int t = 0; t < tables; ++t) {
        const uintptr_t table = wpm + 0x40 + t * 0x18;
        const int count = field<int>(table, 0xC, 0);
        const uintptr_t pairs = field<uintptr_t>(table, 0x10, 0);
        for (int i = 0; pairs && i < count && i < 8192; ++i) {
            const int id = field<int>(pairs, i * 8, -1);
            if (id < 0 || id % 10000 < 4000 || id % 10000 >= 5000) continue;
            const uintptr_t rec = region_record(wpm, field<uint32_t>(pairs, i * 8 + 4, 0xFFFFFFFF));
            if (!rec) continue;
            const Vec3 pos = field<Vec3>(rec, 0x10, Vec3{0, 0, 0});
            const float dx = pos.x - from.x, dy = pos.y - from.y, dz = pos.z - from.z;
            const float d = dx * dx + dz * dz;
            const int point_map = (id / 100000) << 24 | (id / 10000 % 10) << 16;
            const bool exact = id == wanted;
            if (!exact && (d >= best || std::fabs(dy) > max_rise || (our_map != -1 && point_map != our_map))) continue;
            best = d;
            out->id = id;
            out->map = point_map;
            out->pos = pos;
            out->angle = field<float>(rec, 0x20, 0.0f) * 3.14159265f / 180.0f;
            out->exact = exact;
            out->dist = d + dy * dy;
            found = true;
            if (exact) return true;
        }
    }
    return found;
}

std::vector<uintptr_t> remote_player_chrs() {
    std::vector<uintptr_t> out;
    const uintptr_t wcm = deref(kWorldChrManVar);
    const uint32_t n = field<uint32_t>(wcm, kWcmPlayerCount, 0);
    const uintptr_t arr = field<uintptr_t>(wcm, kWcmPlayers, 0);
    if (!arr) return out;
    const uintptr_t me = player();
    for (uint32_t i = 1; i < n && i < static_cast<uint32_t>(players::kMaxPlayers); ++i) {
        const uintptr_t chr = field<uintptr_t>(arr, i * kWcmPlayerEntry, 0);
        if (chr && chr != me) out.push_back(chr);
    }
    return out;
}

bool is_remote_player(uintptr_t chr) {
    if (!chr) return false;
    const uintptr_t wcm = deref(kWorldChrManVar);
    const uint32_t n = field<uint32_t>(wcm, kWcmPlayerCount, 0);
    const uintptr_t arr = field<uintptr_t>(wcm, kWcmPlayers, 0);
    if (!arr) return false;
    for (uint32_t i = 1; i < n && i < static_cast<uint32_t>(players::kMaxPlayers); ++i) {
        if (field<uintptr_t>(arr, i * kWcmPlayerEntry, 0) == chr) return chr != player();
    }
    return false;
}

// PTDE 0xE2C030 (edi = layer, [ChrCtrl+0x2C]); Remastered 0x3853C0(rcx = [ChrCtrl+0x48], edx = layer), ChrCtrl =
// chr+0x68: the layer's anim (+0x30, stride 0x20) id in the low 16 bits, 0xFFF of 0x388D30 at 16, the 3-bit field at
// +0x40 at 28, as PTDE packs it (found by rules2; called at 0x367494 / 0x3674A2 for the player-state sample).
static uint32_t anim_state_call(uintptr_t ac, int layer) {
    __try {
        return reinterpret_cast<uint32_t (*)(uintptr_t, int)>(image() + 0x3853C0)(ac, layer);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0xFFFFFFFF;
    }
}

uint32_t anim_state(uintptr_t chr, int layer) {
    if (layer < 0 || layer > 1) return 0xFFFFFFFF;
    const uintptr_t ac = field<uintptr_t>(field<uintptr_t>(chr, 0x68, 0), 0x48, 0);
    return ac ? anim_state_call(ac, layer) : 0xFFFFFFFF;
}
// PTDE ChrCtrl +0x54 / +0x244 -> Remastered +0x88 / +0x298: the ChrCtrl update (slot 30, 0x37C2AB) takes [+0x298],
// else [+0x88], as PTDE 0xE36940 takes +0x244, else +0x54 (found by world).
uintptr_t manipulator(uintptr_t chr) { return field<uintptr_t>(field<uintptr_t>(chr, 0x68, 0), 0x88, 0); }
uintptr_t override_manipulator(uintptr_t chr) { return field<uintptr_t>(field<uintptr_t>(chr, 0x68, 0), 0x298, 0); }

int last_bonfire() { return field<int>(game_man(), kGmLastBonfire, -1); }
bool loading() { return player() == 0; }
bool in_game() { return player_game_data() != 0 && player() != 0; }

float stop_idle_timer() {
    const uintptr_t s = sess_man();
    if (!s) return 0;
    const float left = field<float>(s, kSessIdleTimer, -1.0f);
    if (left > 0) put<float>(s, kSessIdleTimer, -1.0f);
    return left > 0 ? left : 0;
}

bool create_session(int /*map: Remastered's create takes none*/, float timeout) {
    const uintptr_t s = sess_man();
    if (!s) return false;
    return fn<bool (*)(uintptr_t, float)>(kCreateSession)(s, timeout);
}



namespace {

// Remastered's invitation (session-design.md 3.1, D3; agent "sess"): PTDE sends the NRSessionSearchResult blob of our
// session; Remastered sends [i32 join type][i32 flag][u64 Steam lobby id of our DLNR session] and the guest builds
// the search result from the lobby id, as SteamSessionLight's own 0x10B6560 does for its lobby. No serialized
// search result is ever read (the 2022 property-list RCE path stays closed).
constexpr uintptr_t kSessDlnr = 0x8;                // PTDE +4: the DLNR session holder {object, lock} (0x1071AD0)
constexpr uintptr_t kSteamSessionLightVt = 0x15D86F8;  // SteamSessionLight's vtable (the holder's object)
constexpr uintptr_t kLightLobby = 0x3F0;            // SteamSessionLight: its Steam lobby id
constexpr uintptr_t kHandleEmpty = 0x1065ED0;       // (handle*): an empty member handle (no host)
constexpr uintptr_t kHandleId = 0x1066280;          // (handle*, id*) -> id*: the handle's id object
constexpr uintptr_t kHandleName = 0x1066380;        // (handle*, wstring*): the handle's name (empty for none)
constexpr uintptr_t kHandleDtor = 0x1066010;        // (handle*)
constexpr uintptr_t kIdDtor = 0x1067750;            // (id*)
constexpr uintptr_t kPropsInit = 0x106A160;         // (props*) -> props*: an empty property list
constexpr uintptr_t kResultBuild = 0x1067E50;       // (result*, props*, name*, id*, blob, blob size) -> result*
constexpr uintptr_t kResultDtor = 0x1068270;        // (result*)  PTDE 0x6F9290
constexpr uintptr_t kResultValid = 0x1068D60;       // (result*) -> bool: the blob (+0x58 data, +0x60 size) is set

uintptr_t dlnr_session() {
    const uintptr_t s = sess_man();
    const uintptr_t light = s ? field<uintptr_t>(s, kSessDlnr, 0) : 0;
    if (!light || field<uintptr_t>(light, 0, 0) != va(kSteamSessionLightVt)) return 0;  // runtime check
    return light;
}

}  // namespace

bool build_invitation(int join_type, int flag, std::vector<uint8_t>* out) {
    if (!sess_man() || session_state() != 3) return false;
    const uintptr_t light = dlnr_session();
    const uint64_t lobby = light ? field<uint64_t>(light, kLightLobby, 0) : 0;
    if (!lobby) return false;
    out->resize(16);
    std::memcpy(out->data(), &join_type, 4);
    std::memcpy(out->data() + 4, &flag, 4);
    std::memcpy(out->data() + 8, &lobby, 8);
    return true;
}

namespace {

bool join_lobby_session(uintptr_t s, uint64_t lobby) {
    // Buffers the size the game's own builder gives them (0x10B6560's stack), zeroed, 16-aligned.
    alignas(16) uint8_t handle[0x40] = {};
    alignas(16) uint8_t id[0x10] = {};
    alignas(16) uint8_t name[0x40] = {};
    alignas(16) uint8_t props[0x20] = {};
    alignas(16) uint8_t result[0x100] = {};
    bool ok = false;
    __try {
        fn<void (*)(void*)>(kHandleEmpty)(handle);
        fn<void* (*)(void*, void*)>(kHandleId)(handle, id);
        fn<void (*)(void*, void*)>(kHandleName)(handle, name);
        fn<void* (*)(void*)>(kPropsInit)(props);
        fn<void* (*)(void*, void*, void*, void*, const void*, size_t)>(kResultBuild)(result, props, name, id, &lobby,
                                                                                  sizeof(lobby));
        if (fn<bool (*)(void*)>(kResultValid)(result)) ok = fn<bool (*)(uintptr_t, void*)>(kJoinSession)(s, result);
        fn<void (*)(void*)>(kResultDtor)(result);
        fn<void (*)(void*)>(kHandleDtor)(handle);
        fn<void (*)(void*)>(kIdDtor)(id);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return ok;
}

}  // namespace

bool join_from_invitation(const uint8_t* data, uint32_t data_size, int map, const Vec3& pos, float angle) {
    const uintptr_t s = sess_man();
    if (!s || !game_man() || !data || data_size < 16) return false;
    const int st = session_state();
    if (st != 0 && st != 2 && st != 5) return false;  // the states the vanilla guest code accepts (0x7F9AC0)
    int join_type = -1, flag = 0;
    uint64_t lobby = 0;
    std::memcpy(&join_type, data, 4);
    std::memcpy(&flag, data + 4, 4);
    std::memcpy(&lobby, data + 8, 8);
    if (!lobby) return false;
    // PTDE also writes GameMan's join type and flag (+0xBE4/+0xBE8) and the summon point (+0xA80..+0xAC0) here.
    // Their Remastered twins are not found yet (runtime check: the game's default join type and arrival point; the
    // step 2 -> 3 move reads the join type from [WorldChrMan+0x68]+0x354, session-design 13.8).
    (void)join_type;
    (void)flag;
    (void)map;
    (void)pos;
    (void)angle;
    return join_lobby_session(s, lobby);
}

void leave_session() {
    const uintptr_t s = sess_man();
    if (!s) return;
    fn<void (*)(uintptr_t)>(kLeaveSession)(s);
}

void abort_session() {
    const uintptr_t s = sess_man();
    if (!s) return;
    __try {
        fn<void (*)(uintptr_t)>(kAbortSession)(s);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void keep_room_open() {
    const uintptr_t s = sess_man();
    if (!s) return;
    put<float>(s, kSessRoomTimer, -1.0f);
    put<uint8_t>(s, kSessLocked, 0);
}

bool flag(int id) {
    const uintptr_t efm = event_flag_man();
    if (!efm || id < 0) return false;
    return fn<bool (*)(uintptr_t, int, int)>(kGetFlagCore)(efm, id, 0);
}

void set_flag(int id, bool on) {
    const uintptr_t efm = event_flag_man();
    if (!efm || id < 0) return;
    fn<void (*)(uintptr_t, int, bool, int)>(kSetFlagCore)(efm, id, on, 0);
}

void set_own_world_flag(int id, bool on) {
    const uintptr_t efm = event_flag_man();
    if (!efm) return;
    const uintptr_t active = field<uintptr_t>(efm, kEfmActive, 0);
    put<uintptr_t>(efm, kEfmActive, efm + kEfmOwnStore);
    set_flag(id, on);
    put<uintptr_t>(efm, kEfmActive, active);
}

int bonfire_map(int bonfire) {
    if (bonfire < 0) return -1;
    const int area = (bonfire / 100000) % 100;
    const int block = (bonfire / 10000) % 10;
    if (area == 99) return -1;
    return (area << 24) | (block << 16);
}

void warp(int map, int point) {
    const uintptr_t gm = game_man();
    if (!gm || !player_game_data()) return;
    put<int>(gm, kGmWarpMap, map);
    put<int>(gm, kGmWarpPoint, point);
    if (point < 0) put<uint8_t>(gm, kGmUseBonfire, 1);
    fn<void (*)()>(kWarpKick)();
}

bool call_lua(const char* name) {
    // As 0x485C10 does for OnIrregularLeaveSession (PTDE 0xD2D2F0): the script is [[0x1C7B1B0] + 8].
    uintptr_t events = 0, script = 0;
    if (!read_ptr(image() + kLuaEventsVar, &events) || !events || !read_ptr(events + 8, &script) || !script) {
        return false;
    }
    __try {
        return fn<bool (*)(uintptr_t, const char*)>(kCallLua)(script, name);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

int soul_level() { return field<int>(player_game_data(), kPgdSoulLevel, 0); }
void test_wear_ring(int id) {
    if (const uintptr_t pgd = player_game_data()) put<int>(pgd, kPgdRing1, id);
}
bool ring_equipped(int id) {
    const uintptr_t pgd = player_game_data();
    return pgd && (field<int>(pgd, kPgdRing1, -1) == id || field<int>(pgd, kPgdRing2, -1) == id);
}
int souls() { return field<int>(player_game_data(), kPgdSouls, 0); }
void set_souls(int value) { put<int>(player_game_data(), kPgdSouls, value < 0 ? 0 : value); }
int humanity() { return field<int>(player_game_data(), kPgdHumanity, 0); }
void set_humanity(int value) { put<int>(player_game_data(), kPgdHumanity, value < 0 ? 0 : value); }
int death_count() { return field<int>(game_data_man(), kGdmDeaths, 0); }

}  // namespace coop::game
