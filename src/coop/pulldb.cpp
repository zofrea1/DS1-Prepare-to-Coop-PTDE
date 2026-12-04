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
//    Each request's item (request +0x38: 0xBDDF50 -> 0xBDBBF0, the request's fields; its flags +0x40 | 2: ours) is
//    the one the map places; the update (0xBDD930) makes one for a request without one and lets a dropped request's
//    go (| 4). The only write is 0xE50930 -> 0xBDE240 -> 0xBDE150 (the gate: FrpgNetManImp +8 set, +0x9DF and +0x9DD
//    clear, as the bloodstain's 0xBDB7F0); vfuncs 6 and 7 (0xBDC460, 0xBDE290) write the requests out and read them
//    back as ours. An item with our author from a packet is refused (0xBDD720). So our items marked ours and not let
//    go are read too, each id once (xplay21k, 2026-12-03: Warpage's message was on the ground and nothing was read
//    from the list), and own_messages_state logs what both hold.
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

#include "hook.h"
#include "log.h"
#include "steam.h"
#include "../shared/pullitems.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <set>
#include <string>

namespace coop::pulldb {
namespace {

using pullitems::kMessageSize;

constexpr uint32_t kNetManVar = 0x0137E204;
constexpr uint32_t kMessageDbOffset = 0xB40;      // Remastered 0xB58
constexpr uint32_t kMsgOwnHead = 0x3C;            // the own requests' list: its head node (node +8 the request)
constexpr uint32_t kMsgOwnCount = 0x40;           // its count (at most +0x58, 6)
using pullitems::kRequestRead;
constexpr uint32_t kMsgItemsHead = 0x24;          // the items' list: its head node (node +8 the item); +0x28 its count
// An item (FrpgNetBloodMessageDbItem, 0x48 bytes; ours from the request by 0xBDBBF0, a linked game's from the node
// packet by 0xBDBB60): +0x04 the packet's first 0x1C bytes (author, id, map), +0x20 the request's +0x1C (-1 from a
// packet), +0x24 the packet's next 0x18 (place, facing, template, word, ratings), +0x3C the seconds it lasts, +0x40
// the flags (| 2 ours, | 4 let go). 0xBDC460 writes a linked game's into the packet's layout so.
constexpr uint32_t kMsgItemHead = 0x04, kMsgItemRest = 0x24, kMsgItemFlags = 0x40, kMsgItemSize = 0x48;
constexpr uint32_t kMsgItemOurs = 2, kMsgItemGone = 4;
// The write's gate (0xBDE240): FrpgNetManImp +8 set, +0x9DD and +0x9DF clear (bytes).
constexpr uint32_t kNetOnline = 0x8, kNetOffA = 0x9DD, kNetOffB = 0x9DF;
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

// Our message items: those marked ours and not let go, each in the node packet's layout: fn(item, packet). Their
// number.
template <typename Fn>
int each_own_item(uint32_t db, Fn fn) {
    uint32_t head = 0, node = 0;
    int n = 0;
    if (!read32(db + kMsgItemsHead, &head) || !head || !read32(head, &node)) return 0;
    for (int i = 0; node && node != head && i < 1024; ++i) {
        uint32_t item = 0, flags = 0;
        uint8_t m[kMessageSize];
        if (read32(node + 8, &item) && item && read32(item + kMsgItemFlags, &flags) && (flags & kMsgItemOurs) &&
            !(flags & kMsgItemGone) && read_bytes(item + kMsgItemHead, m, pullitems::kPosAt) &&
            read_bytes(item + kMsgItemRest, m + pullitems::kPosAt, kMessageSize - pullitems::kPosAt)) {
            ++n;
            fn(item, m);
        }
        if (!read32(node, &node)) break;
    }
    return n;
}

std::string hex(const uint8_t* p, size_t n) {
    static const char kHex[] = "0123456789ABCDEF";
    std::string s;
    for (size_t i = 0; i < n; ++i) {
        if (i && i % 4 == 0) s += ' ';
        s += kHex[p[i] >> 4];
        s += kHex[p[i] & 15];
    }
    return s;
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

std::vector<std::vector<uint8_t>> own_messages() {
    std::vector<std::vector<uint8_t>> out;
    const uint32_t db = message_db();
    const uint64_t me = steam::self();
    if (!db || !me) return out;
    std::set<uint64_t> seen;
    static std::set<uint64_t> told;  // the messages whose reason not to send them was logged (game thread)
    const auto take = [&](const uint8_t* m) {
        uint64_t id = 0;
        std::memcpy(&id, m + pullitems::kIdAt, sizeof(id));
        if (!seen.insert(id).second) return;
        if (pullitems::message_ok(m, kMessageSize, me)) {
            out.emplace_back(m, m + kMessageSize);
            return;
        }
        if (told.size() >= 64 || !told.insert(id).second) return;
        // A save from the Games for Windows LIVE years keeps requests a gamertag wrote: not a Steam id.
        char text[17] = {};
        std::memcpy(text, m, 16);
        uint32_t map = 0;
        uint16_t tmpl = 0, word = 0;
        float pos[3] = {}, angle = 0;
        std::memcpy(&map, m + pullitems::kMapAt, 4);
        std::memcpy(pos, m + pullitems::kPosAt, 12);
        std::memcpy(&angle, m + pullitems::kAngleAt, 4);
        std::memcpy(&tmpl, m + pullitems::kTemplateAt, 2);
        std::memcpy(&word, m + pullitems::kWordAt, 2);
        if (pullitems::author_id(m) != me) {
            LOG_INFO("[net] A message of our game's own has another author (\"%.16s\", ours %016llx): not sent to "
                     "Remastered games", text, static_cast<unsigned long long>(me));
        } else {
            LOG_INFO("[net] A message of our game's own fails our check, not sent to Remastered games: id %016llx, "
                     "map %08X, at (%.1f, %.1f, %.1f) facing %.2f, text %u word %u",
                     static_cast<unsigned long long>(id), map, pos[0], pos[1], pos[2], angle, tmpl, word);
        }
    };
    uint32_t head = 0, node = 0;
    if (read32(db + kMsgOwnHead, &head) && head && read32(head, &node)) {
        for (int i = 0; node && node != head && i < 64; ++i) {
            uint32_t req = 0;
            uint8_t r[kRequestRead], m[kMessageSize];
            if (read32(node + 8, &req) && req && read_bytes(req, r, sizeof(r))) {
                pullitems::message_from_request(r, m);
                take(m);
            }
            if (!read32(node, &node)) break;
        }
    }
    each_own_item(db, [&](uint32_t, const uint8_t* m) { take(m); });  // each request's own: most were seen
    return out;
}

void own_messages_state(size_t carried) {
    static ULONGLONG last = 0;
    static int lines = 0;
    static uint32_t was_requests = ~0u;
    static int was_ours = -1;
    const uint32_t db = message_db();
    uint32_t nm = 0, head = 0, count = 0, node = 0, req = 0, items = 0, item0 = 0;
    uint8_t on = 0, off_a = 0, off_b = 0;
    uint8_t first_node[12] = {}, first_req[0x40] = {}, first_item[kMsgItemSize] = {};
    bool have_node = false, have_req = false;
    int ours = 0;
    if (read32(kNetManVar, &nm) && nm) {
        read_bytes(nm + kNetOnline, &on, 1);
        read_bytes(nm + kNetOffA, &off_a, 1);
        read_bytes(nm + kNetOffB, &off_b, 1);
    }
    if (db) {
        read32(db + kMsgOwnHead, &head);
        read32(db + kMsgOwnCount, &count);
        read32(db + kMsgItemsHead + 4, &items);
        if (head && read32(head, &node) && node && node != head &&
            read_bytes(node, first_node, sizeof(first_node))) {
            have_node = true;
            std::memcpy(&req, first_node + 8, sizeof(req));
            have_req = req && read_bytes(req, first_req, sizeof(first_req));
        }
        ours = each_own_item(db, [&](uint32_t item, const uint8_t*) {
            if (!item0 && read_bytes(item, first_item, sizeof(first_item))) item0 = item;
        });
    }
    const ULONGLONG t = GetTickCount64();
    const bool changed = count != was_requests || ours != was_ours;
    if (!changed && (t - last < 60000 || lines >= 60)) return;
    if (!changed) ++lines;
    last = t;
    was_requests = count;
    was_ours = ours;
    LOG_INFO("[net] Our messages (diagnostic): database %08X, write gate +8 %u +0x9DD %u +0x9DF %u; requests %u "
             "(head %08X, first node %08X: %s; its request %08X: %s); items %u, ours %d (first %08X: %s); %u carried",
             db, on, off_a, off_b, count, head, node, have_node ? hex(first_node, sizeof(first_node)).c_str() : "-",
             req, have_req ? hex(first_req, sizeof(first_req)).c_str() : "-", items, ours, item0,
             item0 ? hex(first_item, sizeof(first_item)).c_str() : "-", static_cast<unsigned>(carried));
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
    std::vector<uint8_t> buf(data, data + size);
    Packet p{};
    p.vtable = kPacketVtable;
    p.kind = pullitems::kStainKind;
    p.data = reinterpret_cast<uint32_t>(buf.data());
    p.size = static_cast<uint32_t>(buf.size());
    return receive(kStainReceive, db, &p);
}

}  // namespace coop::pulldb
