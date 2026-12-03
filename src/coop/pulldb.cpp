// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// PTDE: the pull databases' items with Remastered games (pulldb.h). FrpgNetBloodMessageDb ([0x137E204] + 0xB40, ctor
// 0xBDD360; Remastered +0xB58):
//  * Our own messages: its +0x3C std::list holds our write requests (0x40 bytes, at most +0x58 = 6), each a node
//    packet's 0x34 bytes (pullitems.h) and four more; slot 6 (0xBDC460) sends them to the linked games as kind 0
//    records. The list is read, not hooked.
//  * A linked game's message: slot 1 (0xBDDF30, thiscall(db, from, packet), ret 8) takes a FrpgNetDbPacket of kind 0
//    (+4) and hands its data (+8) to 0xBDDE70: the item (0xBDBB60), its add with the same-author-and-id merge
//    (0xBDD720, db + 0x24, at most +0x2C = 0x80), its placement when its map is loaded. `from` is not read. Called at
//    the fixed address, not through the method table, so netlog's slot-1 hook does not count it as the node network's
//    (session.cpp counts it, netlog::extra_arrived).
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
#include "pulldb.h"

#include "hook.h"
#include "steam.h"
#include "../shared/pullitems.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace coop::pulldb {
namespace {

using pullitems::kMessageSize;

constexpr uint32_t kNetManVar = 0x0137E204;
constexpr uint32_t kMessageDbOffset = 0xB40;      // Remastered 0xB58
constexpr uint32_t kMsgOwnHead = 0x3C;            // the own requests' list: its head node (node +8 the request)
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
constexpr uint32_t kPacketVtable = 0x011D6FE0;    // FrpgNetDbPacket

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

}  // namespace

std::vector<std::vector<uint8_t>> own_messages() {
    std::vector<std::vector<uint8_t>> out;
    const uint32_t db = message_db();
    const uint64_t me = steam::self();
    uint32_t head = 0, node = 0;
    if (!db || !me || !read32(db + kMsgOwnHead, &head) || !head || !read32(head, &node)) return out;
    for (int i = 0; node && node != head && i < 64; ++i) {
        uint32_t req = 0;
        std::vector<uint8_t> m(kMessageSize);
        bool ok = read32(node + 8, &req) && req;
        for (size_t k = 0; ok && k < kMessageSize; k += 4) {
            uint32_t w = 0;
            ok = read32(req + static_cast<uint32_t>(k), &w);
            std::memcpy(m.data() + k, &w, 4);
        }
        // A save from the Games for Windows LIVE years keeps requests a gamertag wrote: not a Steam id, not sent.
        if (ok && pullitems::message_ok(m.data(), m.size(), me)) out.push_back(std::move(m));
        if (!read32(node, &node)) break;
    }
    return out;
}

bool add_message(const uint8_t* data) {
    const uint32_t db = message_db();
    if (!db) return false;
    uint8_t buf[kMessageSize + 4] = {};  // and the own request's four more bytes, as the node packet has them
    std::memcpy(buf, data, kMessageSize);
    Packet p{};
    p.vtable = kPacketVtable;
    p.kind = pullitems::kMessageKind;
    p.data = reinterpret_cast<uint32_t>(buf);
    p.size = sizeof(buf);
    return receive(kMessageReceive, db, &p);
}

std::vector<uint8_t> own_stain() {
    static uint32_t last_item = 0;
    static uint64_t last_id = 0;
    static std::vector<uint8_t> last;
    const uint32_t db = stain_db();
    const uint64_t me = steam::self();
    uint32_t head = 0, node = 0, holder = 0, item = 0, raw = 0, size = 0, data = 0;
    uint64_t id = 0;
    if (!db || !me || !read32(db + kStainOwnHead, &head) || !head || !read32(head, &node) || node == head ||
        !read32(node + 8, &holder) || !holder || !read32(holder, &item) || !item ||
        !read_bytes(item + kStainItemHead + pullitems::kIdAt, reinterpret_cast<uint8_t*>(&id), sizeof(id))) {
        return {};
    }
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
    if (pullitems::stain_ok(out.data(), out.size(), me)) last = std::move(out);
    return last;
}

std::vector<uint8_t> own_ghost() {
    static uint32_t last_item = 0;
    static uint64_t last_id = 0;
    static std::vector<uint8_t> last;
    const uint32_t db = ghost_db();
    const uint64_t me = steam::self();
    uint32_t head = 0, node = 0, item = 0;
    uint64_t id = 0;
    if (!db || !me || !read32(db + kGhostItemsHead, &head) || !head || !read32(head, &node)) return {};
    uint8_t mine[16];
    pullitems::put_author(mine, me);
    for (int i = 0; node && node != head && i < 4096; ++i) {  // ours are added last: the last of them is the newest
        uint32_t it = 0;
        uint8_t author[16] = {}, taken = 0;
        uint64_t n = 0;
        if (read32(node + 8, &it) && it && read_bytes(it + kGhostItemTaken, &taken, 1) && taken &&
            read_bytes(it + kGhostItemHead, author, sizeof(author)) && std::memcmp(author, mine, 16) == 0 &&
            read_bytes(it + kGhostItemHead + pullitems::kIdAt, reinterpret_cast<uint8_t*>(&n), sizeof(n))) {
            item = it;
            id = n;
        }
        if (!read32(node, &node)) break;
    }
    if (!item) return {};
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
    if (pullitems::ghost_ok(out.data(), out.size(), me)) last = std::move(out);
    return last;
}

bool add_ghost(const uint8_t* data, size_t size) {
    const uint32_t db = ghost_db();
    uint8_t replay[pullitems::kReplayMax];
    if (!db || !pullitems::stain_replay(data, size, replay)) return false;  // whole, as PTDE's player trusts it
    std::vector<uint8_t> buf(data, data + size);
    Packet p{};
    p.vtable = kPacketVtable;
    p.kind = pullitems::kGhostKind;
    p.data = reinterpret_cast<uint32_t>(buf.data());
    p.size = static_cast<uint32_t>(buf.size());
    return receive(kGhostReceive, db, &p);
}

bool add_stain(const uint8_t* data, size_t size) {
    const uint32_t db = stain_db();
    uint8_t replay[pullitems::kReplayMax];
    if (!db || !pullitems::stain_replay(data, size, replay)) return false;  // whole, as PTDE's reader trusts it
    std::vector<uint8_t> buf(data, data + size);
    Packet p{};
    p.vtable = kPacketVtable;
    p.kind = pullitems::kStainKind;
    p.data = reinterpret_cast<uint32_t>(buf.data());
    p.size = static_cast<uint32_t>(buf.size());
    return receive(kStainReceive, db, &p);
}

}  // namespace coop::pulldb
