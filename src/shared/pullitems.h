// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#pragma once

// The pull databases' items as Prepare to Co-op carries them between games (NetExtra; online-extras-design.md
// sections 3-5): in Prepare to Die Edition's node packet layout (D2), with the checks both editions run on a linked
// game's item before their game sees it (netsafe: a malformed item is dropped, never handed on).
//
// Only Prepare to Co-op players' own items travel: each game sends the ones its player made, with the player's Steam id
// as the author (16 lowercase hex digits, as PTDE writes it), and a game takes an item only when its author is the
// player whose game sent it first (NetExtraMsg.origin).

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace pullitems {

// A message: PTDE's FrpgNetBloodMessageDb node packet, kind 0, its data (0x34 bytes; the first 0x34 bytes of
// Remastered's server record are the same):
//   +0x00 its author: the Steam id as 16 lowercase hex digits ("0110000135eba8d0"), no terminator
//   +0x10 u64 its id (the author's game numbers its own); +0x18 u32 its map (area << 24 | block << 16)
//   +0x1C its place x, y, z; +0x28 its facing; +0x2C u16 its template, +0x2E u16 its word (the Blood_writing text
//   ids); +0x30 u16, +0x32 u16 its ratings
constexpr size_t kMessageSize = 0x34;
constexpr uint8_t kMessageKind = 0;  // FrpgNetDbPacket +4 on PTDE: a message (slot 1 0xBDDF30 takes kind 0 only)
constexpr size_t kAuthorAt = 0x00, kIdAt = 0x10, kMapAt = 0x18, kPosAt = 0x1C, kAngleAt = 0x28, kTemplateAt = 0x2C,
                 kWordAt = 0x2E;

// The author's 16 hex digits for a Steam id.
inline void put_author(uint8_t* out, uint64_t id) {
    static const char kHex[] = "0123456789abcdef";
    for (int i = 0; i < 16; ++i) out[i] = static_cast<uint8_t>(kHex[(id >> (60 - 4 * i)) & 0xF]);
}

// The Steam id an author's 16 hex digits name; 0 if they are not 16 hex digits.
inline uint64_t author_id(const uint8_t* in) {
    uint64_t v = 0;
    for (int i = 0; i < 16; ++i) {
        const unsigned c = in[i];
        const int d = c >= '0' && c <= '9' ? static_cast<int>(c - '0')
                      : c >= 'a' && c <= 'f' ? static_cast<int>(c - 'a' + 10)
                      : c >= 'A' && c <= 'F' ? static_cast<int>(c - 'A' + 10) : -1;
        if (d < 0) return 0;
        v = v << 4 | static_cast<uint64_t>(d);
    }
    return v;
}

// A map both games have: area 10..18 (m10 to m18), block 0..9, nothing below.
inline bool map_ok(uint32_t map) {
    const uint32_t area = map >> 24, block = (map >> 16) & 0xFF;
    return area >= 10 && area <= 18 && block <= 9 && (map & 0xFFFF) == 0;
}

// A place in a map (finite, within 10 km) and a facing (finite radians).
inline bool place_ok(const uint8_t* pos, const uint8_t* angle) {
    float p[3], a = 0;
    std::memcpy(p, pos, sizeof(p));
    std::memcpy(&a, angle, sizeof(a));
    for (float v : p) {
        if (!std::isfinite(v) || std::fabs(v) > 10000.0f) return false;
    }
    return std::isfinite(a) && std::fabs(a) <= 16.0f;
}

// The Blood_writing texts a player can put together (menu.msgbnd, both games): templates 10000..10012, of which
// 10000..10007 take a word (<?bmsg?>) from the nine word lists 30000.. to 38000..; 10008..10012 ("Good luck" to
// "Praise the Sun!") take none, so their word is left as the game wrote it.
inline bool message_text_ok(uint16_t text, uint16_t word) {
    if (text < 10000 || text > 10012) return false;
    if (text >= 10008) return true;
    static const uint16_t kWords[][2] = {{30000, 30034}, {31000, 31032}, {32000, 32022}, {33000, 33010}, {34000, 34023},
                                         {35000, 35009}, {36000, 36011}, {37000, 37014}, {38000, 38018}};
    for (const auto& w : kWords) {
        if (word >= w[0] && word <= w[1]) return true;
    }
    return false;
}

// A message from a linked game: well formed, and its author is `origin`, the Prepare to Co-op player whose game sent
// it first.
inline bool message_ok(const uint8_t* m, size_t size, uint64_t origin) {
    if (!m || size < kMessageSize || !origin || author_id(m + kAuthorAt) != origin) return false;
    uint64_t id = 0;
    uint32_t map = 0;
    uint16_t text = 0, word = 0;
    std::memcpy(&id, m + kIdAt, sizeof(id));
    std::memcpy(&map, m + kMapAt, sizeof(map));
    std::memcpy(&text, m + kTemplateAt, sizeof(text));
    std::memcpy(&word, m + kWordAt, sizeof(word));
    return id && map_ok(map) && place_ok(m + kPosAt, m + kAngleAt) && message_text_ok(text, word);
}

}  // namespace pullitems
