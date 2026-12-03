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
#include "pulldb.h"

#include "hook.h"
#include "steam.h"
#include "../shared/pullitems.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstring>

namespace coop::pulldb {
namespace {

using pullitems::kMessageSize;

constexpr uint32_t kNetManVar = 0x0137E204;
constexpr uint32_t kMessageDbOffset = 0xB40;      // Remastered 0xB58
constexpr uint32_t kMsgOwnHead = 0x3C;            // the own requests' list: its head node (node +8 the request)
constexpr uint32_t kMessageReceive = 0x00BDDF30;  // slot 1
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

bool receive(uint32_t db, Packet* p) {
    __try {
        reinterpret_cast<ReceiveFn>(kMessageReceive)(db, 0, 0, p);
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
    return receive(db, &p);
}

}  // namespace coop::pulldb
