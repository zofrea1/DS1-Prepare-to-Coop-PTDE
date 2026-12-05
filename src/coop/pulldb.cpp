// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// PTDE: the pull databases' items with Remastered games (pulldb.h). FrpgNetBloodMessageDb ([0x137E204] + 0xB40, ctor
// 0xBDD360; Remastered +0xB58):
//  * Our own messages: its +0x3C std::list holds our write requests (0x40 bytes, at most +0x58 = 6, made by 0xBDE060:
//    +0x00 the author, FrpgNetManImp +0xA00; +0x10 the id; +0x18 the map; +0x1C a u32 the node packet does not carry,
//    which the item made from a node packet holds as -1, 0xBDBB60; +0x20 the place; +0x2C the facing; +0x30 the
//    template, +0x32 the word; +0x34, +0x36 the ratings), the layout of Remastered's own requests. The list is read,
//    not hooked, and each request is put into the node packet's layout (pullitems.h) as the item 0xBDBB60 reads it.
//    Up to the 2026-12-03 fix the request's first 0x34 bytes went as the packet, so the place, facing and text were
//    read 4 bytes off and no own message passed the check (xplay21h: Warpage's never reached Remastered).
//    0xE50930 -> 0xBDE240 -> 0xBDE150 is the only write; a request is in the list at once, also with no link
//    (xplay21k: Warpage's "Here!", 1 -> 2 nodes), and the save's come back into it (vfunc 7, 0xBDE290). Each
//    request's item (request +0x38, its flags +0x40 | 2) is the one the map places. The request has no area (no
//    server takes it), so the area a Remastered game counts it by (pullitems.h) is noted when it first shows in the
//    list (own_area): the floor we stand on then.
//  * A linked game's message: slot 1 (0xBDDF30, thiscall(db, from, packet), ret 8) takes a FrpgNetDbPacket of kind 0
//    (+4) and hands its data (+8) to 0xBDDE70: the item (0xBDBB60), its add with the same-author-and-id merge
//    (0xBDD720, db + 0x24, at most +0x2C = 0x80), its placement when its map is loaded. `from` is not read. Called at
//    the fixed address, not through the method table, so netlog's slot-1 hook does not count it as the node network's
//    (session.cpp counts it, netlog::extra_arrived).
//  * A linked PTDE game's messages come again with its node packets every 20 s or so, and its item's 300 s
//    (0xBDD930: they run only while it is neither placed nor kept for a rating; a merge does not reset them) end it
//    once that game stops sending it: erased, or the game gone. A Remastered game's message is kept here, as
//    FromSoftware's server kept a Remastered player's messages, and handed over again every 20 s (messages_again),
//    also once its writer's game is gone (D84, the user's U2 of 2026-12-04: online extras stay when their writer goes
//    offline, as in the native game); it is kept no longer once its writer's list of its own leaves it out
//    (messages_listed: erased, or the oldest of seven), as the server dropped an erased one, or once newer ones push it
//    past the kMessagesKept newest. Up to 2026-12-03 it came once: our game's copy went after 300 s away from it and
//    never came back. From then to 2026-12-05 the hand-over stopped for a writer whose game was not linked, or from
//    whom nothing had come for 300 s (kWriterGone), so its messages went 300 s after we left their map.
// FrpgNetBloodStainDb ([0x137E204] + 0xB44, ctor 0xBDAF20; Remastered +0xB60):
//  * Our own: at a death (0xE50A20, the replay recorded: 0x9E + 0x10 a frame, 0xE44D30, the look 0xBFC530) the gate
//    0xBDB7F0 (FrpgNetManImp +8, not +0x9DF, not +0x9DD) hands it to 0xBDB700, which keeps only the newest in the
//    +0x3C std::list (node +8 a holder {item, debug menu}; older ones to +0x4C) and adds the item (0xBDB330). The
//    item (FrpgNetBloodStainDbItem, 0x48 bytes): +0x04 author, +0x14 id, +0x1C map, +0x20 place, +0x2C facing,
//    +0x30 the replay's size, +0x34 its compressed size, +0x38 the compressed replay (0xBD97F0: deflate level 9).
//  * A linked game's: slot 1 (0xBDB540, as the message's) takes kind 0 and hands the packet to 0xBDB4B0: the item
//    from the data (0xBD9540: the node packet layout, pullitems.h), its add with the game's checks (0xBDB330: place,
//    facing, the same-author-and-id merge). Touched, it is inflated into 0x400 bytes (0xBDA190 -> 0xBD9720) and read
//    by 0xDB59C0, which trusts the frame count: a Remastered game's replay is taken only as the stored stream its
//    sender makes, checked whole first (add_stain).
//  * To a Remastered game our own goes with its replay inflated by the game's own inflate (0xBD9720: eax the item,
//    the 0x400-byte buffer on the stack, ret 4) and stored (pullitems::make_stain), as every carried replay is.
// FrpgNetWanderingGhostDb ([0x137E204] + 0xB3C, ctor 0xBE10B0; Remastered +0xB50):
//  * Our own: the ghost manager's update (0xDAFA20) hands a replay of our last seconds (the recorder's, 0xE44D30, the
//    look 0xBFC530) to 0xBE0EE0 (through 0xBE0FD0), which makes the item (author FrpgNetManImp +0xA00, the seconds it
//    lasts and its plays from the database's +0x2C and +0x30: 40.0 and 8), compresses the replay (0xBE0030), marks it
//    taken (+0x3E) and adds it (0xBE0C50). The item's list (+0x24) keeps ours with the others'; ours are those taken
//    whose author is our Steam id (a played one is taken too).
//  * A linked game's: slot 1 (0xBE1080, as the stain's) takes kind 1 and hands the packet to 0xBE0FF0 (nothing while
//    the database's +0x39 is set): the item from the data (0xBDFDD0, pullitems.h), its add (0xBE0C50: the place
//    range, at most the database's seconds, the same author and id merged: plays added, the fewer seconds kept).
//    Played (the update: 0xBE05E0 picks an untaken one), it is inflated into 0x400 bytes (0xBDFC30, as the stain's
//    inflate) and read by 0xDB59C0 as a bloodstain's replay is, so a Remastered game's is checked whole first
//    (add_ghost).
// FrpgNetSpiritualStatueDb ([0x137E204] + 0xB4C, ctor 0xBD7E10; Remastered +0xB70):
//  * Our own: a death by the curse (0xD78B10: the death's curse byte set, so no bloodstain, 0xE50A20, but the curse
//    count) has 0xBD7350 -> 0xBD72D0 make a record (0xBD71F0, 0x3C bytes: the node packet's 0x30, pullitems.h, author
//    FrpgNetManImp +0xA00; +0x30 a type, +0x34 its item) and keep it in the own list (+0x3C, node +8 the record); its
//    item (0xBD7040) is marked own (+0x39) and never runs out.
//  * A linked game's: slot 1 (0xBD7020) takes kind 0 and hands the data to 0xBD6FD0: the item (0xBD4B30, 0x40 bytes,
//    +0x34 its 300 s), its add (0xBD6910: the place range, the facing within 2 pi, the same author and id merged
//    away). The update (0xBD6A90) drops a linked game's statue when its seconds are spent, keeps at most +0x2C (0x40),
//    and sends its list (but a game's own statues to that game) to the linked games (0xBD6090).
#include "pulldb.h"

#include "game.h"
#include "hook.h"
#include "log.h"
#include "steam.h"
#include "../shared/floorareas.h"
#include "../shared/pullitems.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <map>
#include <set>
#include <utility>

namespace coop::pulldb {
namespace {

using pullitems::kMessageSize;

constexpr uint32_t kNetManVar = 0x0137E204;
constexpr uint32_t kMessageDbOffset = 0xB40;      // Remastered 0xB58
constexpr uint32_t kMsgOwnHead = 0x3C;            // the own requests' list: its head node (node +8 the request)
using pullitems::kRequestRead;
constexpr uint32_t kMessageReceive = 0x00BDDF30;  // slot 1
constexpr uint32_t kStainDbOffset = 0xB44;        // Remastered 0xB60
constexpr uint32_t kStainOwnHead = 0x3C;          // the own list: its head node (node +8 a holder, holder +0 the item)
constexpr uint32_t kStainReceive = 0x00BDB540;    // slot 1
// The item: +0x04 author (16), +0x14 id, +0x1C map, +0x20 place, +0x2C facing (the node packet's 0x2C bytes from
// +0x04), +0x30 the replay's size, +0x34 its compressed size, +0x38 the compressed replay.
constexpr uint32_t kStainItemHead = 0x04, kStainItemRaw = 0x30, kStainItemSize = 0x34, kStainItemData = 0x38;
uint32_t g_stain_inflate = 0x00BD9720;  // eax = the item, push the 0x400-byte buffer; ret 4 (0xBDA190's call)
constexpr uint32_t kGhostDbOffset = 0xB3C;        // FrpgNetWanderingGhostDb (0xBE0FD0 reads it); Remastered 0xB50
constexpr uint32_t kGhostItemsHead = 0x24;        // its items' list: its head node (node +8 the item)
constexpr uint32_t kGhostReceive = 0x00BE1080;    // slot 1: kind 1 -> 0xBE0FF0 (refused while the db's +0x39 is set)
// An item (FrpgNetWanderingGhostDbItem, 0x44 bytes, made from the node packet by 0xBDFDD0): +0x04 author (16), +0x14
// id, +0x1C map, +0x20 place (the packet's 0x28 bytes from +0x04), +0x2C the replay's size, +0x30 its compressed
// size, +0x34 the compressed replay, +0x38 the seconds left (float), +0x3C the plays left (u8), +0x3E taken (ours,
// made by 0xBE0EE0, or played, 0xBE05E0).
constexpr uint32_t kGhostItemHead = 0x04, kGhostItemRaw = 0x2C, kGhostItemSize = 0x30, kGhostItemData = 0x34,
                   kGhostItemSeconds = 0x38, kGhostItemPlays = 0x3C, kGhostItemTaken = 0x3E;
uint32_t g_ghost_inflate = 0x00BDFC30;  // eax = the item, push the 0x400-byte buffer; ret 4 (0xBE05E0's call)
constexpr uint32_t kStatueDbOffset = 0xB4C;       // FrpgNetSpiritualStatueDb (0xBD7350 reads it); Remastered 0xB70
constexpr uint32_t kStatueOwnHead = 0x3C;         // the own records' list: its head node (node +8 the record)
constexpr uint32_t kStatueReceive = 0x00BD7020;   // slot 1: kind 0 -> 0xBD6FD0
constexpr size_t kStatuesKept = 0x40;             // the database's +0x2C: the most it keeps
constexpr uint32_t kPacketVtable = 0x011D6FE0;    // FrpgNetDbPacket
// The floor we stand on: PlayerIns +0x284, its collision's MSB id as SetFloor (0xE6E580) takes it (0xDD6720: type
// data +0x38; -2 while a floor of flag +0x47 bit 0 holds it back). Remastered's twin is +0x354; its +0x358, which
// Remastered's items take, is the floor's hit +0x1C: the same id, with one below 0 looked up in a table for the
// collision's block (0x1403E56F0), which PTDE does not have. floor_area works that out as Remastered does, from the
// floor's hit (PlayerIns +0x29C): its record (+8, made by 0xDD6F30) holds the map's MSB (+0), the collision's place
// in the MSB's collision list (+4, a short: +0x180 the count, +0x188 the list, each part's type data at +0x5C) and
// its block (+7, 0 m10_00 .. 16 m18_01: the byte Remastered's twin keeps at +0x1B), and the table is
// floorareas.h's, keyed by PTDE's index.
constexpr uint32_t kPlayerFloorArea = 0x284;
constexpr uint32_t kPlayerFloorHit = 0x29C;
constexpr uint32_t kHitMsb = 0x08, kHitIndex = 0x0C, kHitBlock = 0x0F;
constexpr uint32_t kMsbCollisionCount = 0x180, kMsbCollisions = 0x188, kPartTypeData = 0x5C, kCollisionRegion = 0x38;

struct Packet {
    uint32_t vtable;
    uint8_t kind;
    uint8_t pad[3];
    uint32_t data;
    uint32_t size;
};
// thiscall(db, from, packet) through fastcall: ecx the database, edx unused, the two others on the stack (ret 8).
using ReceiveFn = void*(__fastcall*)(uint32_t db, uint32_t edx, uint32_t from, Packet* packet);

uint32_t message_db() {
    uint32_t nm = 0, db = 0;
    return read32(kNetManVar, &nm) && nm && read32(nm + kMessageDbOffset, &db) ? db : 0;
}

uint32_t stain_db() {
    uint32_t nm = 0, db = 0;
    return read32(kNetManVar, &nm) && nm && read32(nm + kStainDbOffset, &db) ? db : 0;
}

uint32_t statue_db() {
    uint32_t nm = 0, db = 0;
    return read32(kNetManVar, &nm) && nm && read32(nm + kStatueDbOffset, &db) ? db : 0;
}

uint32_t ghost_db() {
    uint32_t nm = 0, db = 0;
    return read32(kNetManVar, &nm) && nm && read32(nm + kGhostDbOffset, &db) ? db : 0;
}

bool read_bytes(uint32_t addr, uint8_t* out, size_t n) {
    __try {
        std::memcpy(out, ptr<const uint8_t>(addr), n);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

// The game's inflate of an item's replay (`out`: 0x400 bytes).
__declspec(naked) void __stdcall inflate_item(uint32_t /*item*/, uint8_t* /*out*/) {
    __asm {
        mov eax, [esp + 4]
        push dword ptr [esp + 8]
        call dword ptr [g_stain_inflate]
        ret 8
    }
}

bool inflate_stain(uint32_t item, uint8_t* out) {
    __try {
        inflate_item(item, out);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

// The game's inflate of a wandering ghost's replay (`out`: 0x400 bytes), as inflate_item.
__declspec(naked) void __stdcall inflate_ghost_item(uint32_t /*item*/, uint8_t* /*out*/) {
    __asm {
        mov eax, [esp + 4]
        push dword ptr [esp + 8]
        call dword ptr [g_ghost_inflate]
        ret 8
    }
}

bool inflate_ghost(uint32_t item, uint8_t* out) {
    __try {
        inflate_ghost_item(item, out);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

bool receive(uint32_t slot1, uint32_t db, Packet* p) {
    __try {
        reinterpret_cast<ReceiveFn>(slot1)(db, 0, 0, p);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

// The Remastered games' statues, newest last (game thread).
std::vector<std::vector<uint8_t>> g_statues;

// The Remastered games' messages (game thread), by (author, id).
struct KeptMessage {
    uint8_t data[kMessageSize];
    uint32_t seq;  // its NetExtra seq: its writer's counter
    ULONGLONG arrived;
};
std::map<std::pair<uint64_t, uint64_t>, KeptMessage> g_messages;
constexpr size_t kMessagesKept = 0x40;  // as the statues (kStatuesKept), within the game's own list (+0x2C, 0x80)

bool put_message(uint32_t db, const uint8_t* data) {
    uint8_t buf[kMessageSize + 4] = {};  // and the own request's four more bytes, as the node packet has them
    std::memcpy(buf, data, kMessageSize);
    Packet p{};
    p.vtable = kPacketVtable;
    p.kind = pullitems::kMessageKind;
    p.data = reinterpret_cast<uint32_t>(buf);
    p.size = sizeof(buf);
    return receive(kMessageReceive, db, &p);
}

// The area of the floor we stand on as Remastered's +0x358 would hold it (kPlayerFloorHit, floorareas.h): the floor's
// id, or Remastered's area for it when that is below 0 and its table has the floor; kPlayerFloorArea when the hit
// cannot be read. 0 without a player. Up to 2026-12-05 it was kPlayerFloorArea itself, so a PTDE player's items from
// a floor below 0 went with no area (-1, -2: all of Firelink Shrine, m10_02) or an id Remastered's players never
// stand in (-11010911 at the Undead Burg's bonfire, xplay24a), and counted for their whole map there (1c13e13).
uint32_t floor_area() {
    const uint32_t p = game::player();
    if (!p) return 0;
    uint32_t hit = 0, msb = 0, count = 0, list = 0, part = 0, type = 0, id = 0, raw = 0;
    uint8_t lo = 0, hi = 0, block = 0;
    if (read32(p + kPlayerFloorHit, &hit) && hit && read32(hit + kHitMsb, &msb) && msb && read8(hit + kHitIndex, &lo) &&
        read8(hit + kHitIndex + 1, &hi) && read8(hit + kHitBlock, &block) && read32(msb + kMsbCollisionCount, &count)) {
        const int16_t index = static_cast<int16_t>(lo | hi << 8);
        if (index >= 0 && static_cast<uint32_t>(index) < count && read32(msb + kMsbCollisions, &list) && list &&
            read32(list + 4u * static_cast<uint32_t>(index), &part) && part && read32(part + kPartTypeData, &type) &&
            type && read32(type + kCollisionRegion, &id)) {
            const uint32_t area = floorareas::remastered_area(static_cast<int8_t>(block), index, static_cast<int32_t>(id));
            static int lines = 0;
            static uint32_t told_hit = 0;
            if (area != id && hit != told_hit && lines < 24) {
                ++lines;
                told_hit = hit;
                const uint32_t m = floorareas::kBlocks[static_cast<int8_t>(block)].map;
                LOG_INFO("[net] The floor we stand on (block %d, m%02u_%02u, collision %d, id %d) has area %u on "
                         "Remastered (its table for floors below 0): our messages, bloodstains, ghosts and curse statues "
                         "made here go with it", static_cast<int8_t>(block), m >> 24, (m >> 16) & 0xFF, index,
                         static_cast<int32_t>(id), area);
            }
            return area;
        }
    }
    return read32(p + kPlayerFloorArea, &raw) ? raw : 0;
}

// The areas of our own items (pullitems.h), by kind and id (game thread). An item is noted the first time its game's
// own list holds it while we play, with the area of the floor we stand on then when the item is in the map we are in:
// made then, it was made beside us (a message at the place found, a bloodstain or curse statue where we died, a ghost
// of our last seconds). One that first shows at the list's first read after a load that came while we played (a
// death's reload, a warp) was made as the load began, and goes with the area of the last floor with one that we stood
// on before the load, when it is in that floor's map: a fall's bloodstain shows only after the death's reload began
// (xplay22i, Remastered: three stains of falls went with no area up to 2026-12-04). What the list held when we came
// into the game came from the save: its area is not known (0).
enum OwnKind { kOwnMessage, kOwnStain, kOwnGhost, kOwnStatue, kOwnKinds };
struct OwnAreas {
    std::map<uint64_t, uint32_t> by_id;
    bool listed = false;      // its own list was read whole while we played, since we came into the game
    bool after_load = false;  // its next whole read is the first after a load that came while we played
};
OwnAreas g_own_areas[kOwnKinds];

// The last floor with an area we stood on, and its map.
struct LastArea {
    uint32_t area = 0;
    int map = -1;
};
LastArea g_last_area;        // while we play
LastArea g_load_area;        // as the load we are in, or came out of, began
ULONGLONG g_away_since = 0;  // since when we have had no character (GetTickCount64), 0 while we have one
// No character for this long is the title screen (as session.cpp's kAwayHide): what the own lists hold next comes from
// a save. A death's reload or a warp takes less (xplay22i: 2 s for a fall's death in Remastered).
constexpr ULONGLONG kTitleAfter = 10000;

// Game thread, at each own list read and once a second (note_own_areas): the loads, and the floor we stand on.
void watch_play() {
    if (!game::in_game() || game::loading()) {
        if (!g_away_since) {
            g_away_since = GetTickCount64();
            g_load_area = g_last_area;
        }
        if (GetTickCount64() - g_away_since >= kTitleAfter) {
            for (OwnAreas& o : g_own_areas) o.listed = o.after_load = false;
            g_last_area = g_load_area = LastArea{};
        }
        return;
    }
    if (g_away_since) {  // a load is over
        g_away_since = 0;
        for (OwnAreas& o : g_own_areas) o.after_load = o.listed;
    }
    if (const uint32_t a = pullitems::area_value(floor_area())) g_last_area = LastArea{a, game::map_id()};
}

uint32_t own_area(OwnKind kind, uint64_t id, uint32_t map) {
    watch_play();
    OwnAreas& o = g_own_areas[kind];
    const auto it = o.by_id.find(id);
    if (it != o.by_id.end()) return it->second;
    if (!game::in_game() || game::loading()) return 0;
    const bool loaded = o.listed && o.after_load && g_load_area.map == static_cast<int>(map);
    const bool here = o.listed && !o.after_load && game::map_id() == static_cast<int>(map);
    const uint32_t a = loaded ? g_load_area.area : here ? pullitems::area_value(floor_area()) : 0;
    if (o.by_id.size() < 256) o.by_id[id] = a;
    static const char* const kNames[kOwnKinds] = {"message", "bloodstain", "wandering ghost", "curse statue"};
    static int lines[kOwnKinds] = {};
    if (lines[kind] < 12) {
        ++lines[kind];
        char area[64] = "no area (from a save, or made elsewhere)";
        if (loaded) {
            std::snprintf(area, sizeof(area), "area %d, the last floor we stood on before the load",
                          static_cast<int32_t>(a));
        } else if (a) {
            std::snprintf(area, sizeof(area), "area %d, the floor we stand on", static_cast<int32_t>(a));
        } else if (here) {
            std::snprintf(area, sizeof(area), "no area (the floor we stand on has none)");
        }
        LOG_INFO("[net] our %s %016llx in m%02u_%02u goes with %s", kNames[kind],
                 static_cast<unsigned long long>(id), map >> 24, (map >> 16) & 0xFF, area);
    }
    return a;
}

// After a whole read of a kind's own list, `ids` what it holds: the others are forgotten.
void own_list_read(OwnKind kind, const std::set<uint64_t>& ids) {
    watch_play();
    if (!game::in_game() || game::loading()) return;
    OwnAreas& o = g_own_areas[kind];
    for (auto it = o.by_id.begin(); it != o.by_id.end();) it = ids.count(it->first) ? std::next(it) : o.by_id.erase(it);
    o.listed = true;
    o.after_load = false;
}

// Our own bloodstain's item (the own list's first holder's), 0 if the list holds none; false if it was not read.
bool own_stain_item(uint32_t* item) {
    *item = 0;
    const uint32_t db = stain_db();
    uint32_t head = 0, node = 0, holder = 0;
    if (!db || !read32(db + kStainOwnHead, &head) || !head || !read32(head, &node)) return false;
    return node == head || (read32(node + 8, &holder) && holder && read32(holder, item) && *item);
}

// Our newest wandering ghost's item (taken, our Steam id its author; ours are added last), 0 if there is none.
uint32_t own_ghost_item(uint64_t me) {
    const uint32_t db = ghost_db();
    uint32_t head = 0, node = 0, item = 0;
    if (!db || !me || !read32(db + kGhostItemsHead, &head) || !head || !read32(head, &node)) return 0;
    uint8_t mine[16];
    pullitems::put_author(mine, me);
    for (int i = 0; node && node != head && i < 4096; ++i) {
        uint32_t it = 0;
        uint8_t author[16] = {}, taken = 0;
        if (read32(node + 8, &it) && it && read_bytes(it + kGhostItemTaken, &taken, 1) && taken &&
            read_bytes(it + kGhostItemHead, author, sizeof(author)) && std::memcmp(author, mine, 16) == 0) {
            item = it;
        }
        if (!read32(node, &node)) break;
    }
    return item;
}

// The area of our item whose node packet head (author, id, map) is at `head`, noted; 0 for `head`: its own list
// holds none of ours.
void note_item(OwnKind kind, uint32_t head) {
    uint64_t id = 0;
    uint32_t map = 0;
    if (!head) {
        own_list_read(kind, {});
        return;
    }
    if (!read_bytes(head + pullitems::kIdAt, reinterpret_cast<uint8_t*>(&id), sizeof(id)) ||
        !read32(head + pullitems::kMapAt, &map)) {
        return;
    }
    own_area(kind, id, map);
    own_list_read(kind, {id});
}

// Our own messages' ids and maps (the message database's own list); false if it was not read whole.
bool own_message_ids(std::vector<std::pair<uint64_t, uint32_t>>* out) {
    const uint32_t db = message_db();
    uint32_t head = 0, node = 0;
    if (!db || !read32(db + kMsgOwnHead, &head) || !head || !read32(head, &node)) return false;
    for (int i = 0; node && node != head && i < 64; ++i) {
        uint32_t req = 0, map = 0;
        uint64_t id = 0;
        if (!read32(node + 8, &req) || !req || !read_bytes(req + 0x10, reinterpret_cast<uint8_t*>(&id), sizeof(id)) ||
            !read32(req + 0x18, &map) || !read32(node, &node)) {
            return false;
        }
        out->emplace_back(id, map);
    }
    return node == head;
}

bool put_statue(uint32_t db, const uint8_t* data) {
    uint8_t buf[pullitems::kStatueSize];
    std::memcpy(buf, data, sizeof(buf));
    Packet p{};
    p.vtable = kPacketVtable;
    p.kind = pullitems::kStatueKind;
    p.data = reinterpret_cast<uint32_t>(buf);
    p.size = sizeof(buf);
    return receive(kStatueReceive, db, &p);
}

}  // namespace

std::vector<std::vector<uint8_t>> own_messages(bool* listed) {
    std::vector<std::vector<uint8_t>> out;
    const uint32_t db = message_db();
    const uint64_t me = steam::self();
    uint32_t head = 0, node = 0;
    if (!db || !me || !read32(db + kMsgOwnHead, &head) || !head || !read32(head, &node)) return out;
    static std::set<uint64_t> told;  // the requests whose reason not to send them was logged (game thread)
    int n = 0;
    bool whole = true;
    std::set<uint64_t> ids;
    for (int i = 0; node && node != head && i < 64; ++i) {
        uint32_t req = 0;
        uint8_t r[kRequestRead];
        if (!read32(node + 8, &req) || !req || !read_bytes(req, r, sizeof(r))) {
            whole = false;
        } else {
            ++n;
            uint64_t rid = 0;
            std::memcpy(&rid, r + 0x10, sizeof(rid));
            ids.insert(rid);
            std::vector<uint8_t> m(kMessageSize);
            pullitems::message_from_request(r, m.data());
            const uint64_t author = pullitems::author_id(r);
            if (pullitems::message_ok(m.data(), m.size(), me)) {
                uint32_t map = 0;
                std::memcpy(&map, r + 0x18, sizeof(map));
                pullitems::put_area(m, own_area(kOwnMessage, rid, map));
                out.push_back(std::move(m));
            } else if (told.size() < 64 && told.insert(rid).second) {
                // A save from the Games for Windows LIVE years keeps requests a gamertag wrote: not a Steam id.
                char text[17] = {};
                std::memcpy(text, r, 16);
                uint32_t map = 0;
                uint16_t tmpl = 0, word = 0;
                float pos[3] = {}, angle = 0;
                std::memcpy(&map, r + 0x18, 4);
                std::memcpy(pos, r + 0x20, 12);
                std::memcpy(&angle, r + 0x2C, 4);
                std::memcpy(&tmpl, r + 0x30, 2);
                std::memcpy(&word, r + 0x32, 2);
                if (author != me) {
                    LOG_INFO("[net] A message in our game's own list has another author (\"%.16s\", ours %016llx): "
                             "not sent to Remastered games", text, static_cast<unsigned long long>(me));
                } else {
                    LOG_INFO("[net] A message in our game's own list fails our check, not sent to Remastered games: "
                             "id %016llx, map %08X, at (%.1f, %.1f, %.1f) facing %.2f, text %u word %u",
                             static_cast<unsigned long long>(rid), map, pos[0], pos[1], pos[2], angle, tmpl, word);
                }
            }
        }
        if (!read32(node, &node)) {
            whole = false;
            break;
        }
    }
    if (whole && node == head) own_list_read(kOwnMessage, ids);
    if (listed) *listed = whole && node == head;
    static int was = -1;  // the list's count at the last line
    if (n != was) {
        LOG_INFO("[net] Our game's own messages: %d in its list, %u of them go to Remastered games", n,
                 static_cast<unsigned>(out.size()));
        was = n;
    }
    return out;
}

void note_own_areas() {
    watch_play();
    if (!game::in_game()) return;
    std::vector<std::pair<uint64_t, uint32_t>> messages;
    if (own_message_ids(&messages)) {
        std::set<uint64_t> ids;
        for (const auto& [id, map] : messages) {
            own_area(kOwnMessage, id, map);
            ids.insert(id);
        }
        own_list_read(kOwnMessage, ids);
    }
    uint32_t stain = 0;
    if (own_stain_item(&stain)) note_item(kOwnStain, stain ? stain + kStainItemHead : 0);
    if (const uint64_t me = steam::self()) {
        const uint32_t ghost = own_ghost_item(me);
        note_item(kOwnGhost, ghost ? ghost + kGhostItemHead : 0);
    }
    const uint32_t sdb = statue_db();
    uint32_t head = 0, node = 0;
    if (sdb && read32(sdb + kStatueOwnHead, &head) && head && read32(head, &node)) {
        std::set<uint64_t> ids;
        bool whole = true;
        for (int i = 0; node && node != head && i < 64 && whole; ++i) {
            uint32_t rec = 0, map = 0;
            uint64_t id = 0;
            whole = read32(node + 8, &rec) && rec &&
                    read_bytes(rec + pullitems::kIdAt, reinterpret_cast<uint8_t*>(&id), sizeof(id)) &&
                    read32(rec + pullitems::kMapAt, &map) && read32(node, &node);
            if (!whole) break;
            own_area(kOwnStatue, id, map);
            ids.insert(id);
        }
        if (whole && node == head) own_list_read(kOwnStatue, ids);
    }
}

bool add_message(const uint8_t* data, uint32_t seq) {
    const uint32_t db = message_db();
    if (!db) return false;
    const uint64_t author = pullitems::author_id(data + pullitems::kAuthorAt);
    uint64_t id = 0;
    std::memcpy(&id, data + pullitems::kIdAt, sizeof(id));
    KeptMessage& k = g_messages[std::make_pair(author, id)];
    std::memcpy(k.data, data, kMessageSize);
    k.seq = seq;
    k.arrived = GetTickCount64();
    while (g_messages.size() > kMessagesKept) {
        auto oldest = g_messages.begin();
        for (auto it = g_messages.begin(); it != g_messages.end(); ++it) {
            if (it->second.arrived < oldest->second.arrived) oldest = it;
        }
        g_messages.erase(oldest);
    }
    return put_message(db, data);
}

void messages_listed(uint64_t author, uint32_t seq, const uint64_t* ids, int n) {
    int gone = 0;
    for (auto it = g_messages.begin(); it != g_messages.end();) {
        // One sent after the list (its seq the newer) is not one the list could name.
        if (it->first.first != author || std::find(ids, ids + n, it->first.second) != ids + n ||
            static_cast<int32_t>(seq - it->second.seq) <= 0) {
            ++it;
            continue;
        }
        it = g_messages.erase(it);
        ++gone;
    }
    if (gone) {
        LOG_INFO("[net] %d message(s) of %s (%016llx) left its game's own list (erased, or the oldest of seven): "
                 "handed to our game no more; our game's copy goes at its own time", gone,
                 steam::persona(author).c_str(), static_cast<unsigned long long>(author));
    }
}

int messages_again() {
    const uint32_t db = message_db();
    if (!db) return 0;
    int n = 0;
    std::set<uint64_t> writers;
    for (const auto& [key, k] : g_messages) {
        writers.insert(key.first);
        n += put_message(db, k.data) ? 1 : 0;
    }
    // A line when the count kept changes, else every 5 minutes while some are kept (at most 60).
    static size_t told = 0;
    static ULONGLONG told_at = 0;
    static int lines = 0;
    const ULONGLONG t = GetTickCount64();
    if (!g_messages.empty() && (g_messages.size() != told || t - told_at >= 300000) && lines < 60) {
        ++lines;
        told = g_messages.size();
        told_at = t;
        LOG_INFO("[net] Remastered players' messages: %u kept from %u writer(s), %d handed to our game again; they "
                 "stay while their writers' games are gone too (D84), until a writer's list of its own leaves one out "
                 "or newer ones push the oldest past %u", static_cast<unsigned>(g_messages.size()),
                 static_cast<unsigned>(writers.size()), n, static_cast<unsigned>(kMessagesKept));
    }
    return n;
}

std::vector<uint8_t> own_stain() {
    static uint32_t last_item = 0;
    static uint64_t last_id = 0;
    static std::vector<uint8_t> last;
    const uint64_t me = steam::self();
    uint32_t item = 0, map = 0, raw = 0, size = 0, data = 0;
    uint64_t id = 0;
    if (!me || !own_stain_item(&item) || !item ||
        !read_bytes(item + kStainItemHead + pullitems::kIdAt, reinterpret_cast<uint8_t*>(&id), sizeof(id)) ||
        !read32(item + kStainItemHead + pullitems::kMapAt, &map)) {
        return {};
    }
    const uint32_t area = own_area(kOwnStain, id, map);
    if (item == last_item && id == last_id) return last;  // inflated once
    last_item = item;
    last_id = id;
    last.clear();
    uint8_t first[pullitems::kStainRawAt];
    uint8_t replay[pullitems::kReplayMax] = {};
    if (!read32(item + kStainItemRaw, &raw) || !read32(item + kStainItemSize, &size) ||
        !read32(item + kStainItemData, &data) || !data || !size || raw > sizeof(replay) ||
        !read_bytes(item + kStainItemHead, first, sizeof(first)) || !inflate_stain(item, replay) ||
        !pullitems::replay_frames(true, replay, raw)) {
        return last;
    }
    std::vector<uint8_t> out(pullitems::kStainHead + raw + 11);
    out.resize(pullitems::make_stain(first, replay, raw, out.data()));
    if (!pullitems::stain_ok(out.data(), out.size(), me)) return last;
    pullitems::put_area(out, area);
    last = std::move(out);
    return last;
}

std::vector<uint8_t> own_ghost() {
    static uint32_t last_item = 0;
    static uint64_t last_id = 0;
    static std::vector<uint8_t> last;
    const uint64_t me = steam::self();
    const uint32_t item = own_ghost_item(me);
    uint64_t id = 0;
    uint32_t map = 0;
    if (!item || !read_bytes(item + kGhostItemHead + pullitems::kIdAt, reinterpret_cast<uint8_t*>(&id), sizeof(id)) ||
        !read32(item + kGhostItemHead + pullitems::kMapAt, &map)) {
        return {};
    }
    const uint32_t area = own_area(kOwnGhost, id, map);
    if (item == last_item && id == last_id) return last;  // inflated once
    last_item = item;
    last_id = id;
    last.clear();
    uint32_t raw = 0, size = 0, data = 0;
    float seconds = 0;
    uint8_t plays = 0;
    uint8_t first[pullitems::kStainRawAt] = {};
    uint8_t replay[pullitems::kReplayMax] = {};
    if (!read32(item + kGhostItemRaw, &raw) || !read32(item + kGhostItemSize, &size) ||
        !read32(item + kGhostItemData, &data) || !data || !size || raw > sizeof(replay) ||
        !read_bytes(item + kGhostItemHead, first, pullitems::kGhostTimeAt) ||
        !read_bytes(item + kGhostItemSeconds, reinterpret_cast<uint8_t*>(&seconds), sizeof(seconds)) ||
        !read_bytes(item + kGhostItemPlays, &plays, 1) || !inflate_ghost(item, replay) ||
        !pullitems::replay_frames(true, replay, raw)) {
        return last;
    }
    const float s = std::isfinite(seconds) ? (std::min)((std::max)(seconds, 1.0f), 255.0f) : 1.0f;
    first[pullitems::kGhostTimeAt] = static_cast<uint8_t>(s);
    first[pullitems::kGhostCountAt] = (std::max)(plays, static_cast<uint8_t>(1));
    std::vector<uint8_t> out(pullitems::kStainHead + raw + 11);
    out.resize(pullitems::make_stain(first, replay, raw, out.data()));
    if (!pullitems::ghost_ok(out.data(), out.size(), me)) return last;
    pullitems::put_area(out, area);
    last = std::move(out);
    return last;
}

bool add_ghost(const uint8_t* data, size_t size) {
    const uint32_t db = ghost_db();
    uint8_t replay[pullitems::kReplayMax];
    if (!db || !pullitems::stain_replay(data, size, replay)) return false;  // whole, as PTDE's player trusts it
    std::vector<uint8_t> buf(data, data + pullitems::stain_body(data, size));  // the node packet's: no area
    Packet p{};
    p.vtable = kPacketVtable;
    p.kind = pullitems::kGhostKind;
    p.data = reinterpret_cast<uint32_t>(buf.data());
    p.size = static_cast<uint32_t>(buf.size());
    return receive(kGhostReceive, db, &p);
}

std::vector<std::vector<uint8_t>> own_statues() {
    std::vector<std::vector<uint8_t>> out;
    const uint32_t db = statue_db();
    const uint64_t me = steam::self();
    uint32_t head = 0, node = 0;
    if (!db || !me || !read32(db + kStatueOwnHead, &head) || !head || !read32(head, &node)) return out;
    for (int i = 0; node && node != head && i < 64; ++i) {
        uint32_t rec = 0;
        std::vector<uint8_t> s(pullitems::kStatueSize);
        // A save from the Games for Windows LIVE years keeps records a gamertag wrote: not a Steam id, not sent.
        if (read32(node + 8, &rec) && rec && read_bytes(rec, s.data(), s.size()) &&
            pullitems::statue_ok(s.data(), s.size(), me)) {
            uint64_t id = 0;
            uint32_t map = 0;
            std::memcpy(&id, s.data() + pullitems::kIdAt, sizeof(id));
            std::memcpy(&map, s.data() + pullitems::kMapAt, sizeof(map));
            pullitems::put_area(s, own_area(kOwnStatue, id, map));
            out.push_back(std::move(s));
        }
        if (!read32(node, &node)) break;
    }
    return out;
}

bool add_statue(const uint8_t* data) {
    const uint32_t db = statue_db();
    if (!db) return false;
    std::vector<uint8_t> s(data, data + pullitems::kStatueSize);
    for (auto it = g_statues.begin(); it != g_statues.end(); ++it) {
        if (std::memcmp(it->data(), data, pullitems::kMapAt) == 0) {  // the same author and id
            g_statues.erase(it);
            break;
        }
    }
    g_statues.push_back(s);
    if (g_statues.size() > kStatuesKept) g_statues.erase(g_statues.begin());
    return put_statue(db, data);
}

int statues_again() {
    const uint32_t db = statue_db();
    if (!db) return 0;
    int n = 0;
    for (const auto& s : g_statues) n += put_statue(db, s.data()) ? 1 : 0;
    return n;
}

bool add_stain(const uint8_t* data, size_t size) {
    const uint32_t db = stain_db();
    uint8_t replay[pullitems::kReplayMax];
    if (!db || !pullitems::stain_replay(data, size, replay)) return false;  // whole, as PTDE's reader trusts it
    std::vector<uint8_t> buf(data, data + pullitems::stain_body(data, size));  // the node packet's: no area
    Packet p{};
    p.vtable = kPacketVtable;
    p.kind = pullitems::kStainKind;
    p.data = reinterpret_cast<uint32_t>(buf.data());
    p.size = static_cast<uint32_t>(buf.size());
    return receive(kStainReceive, db, &p);
}

}  // namespace coop::pulldb
