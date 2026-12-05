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
#include <cstdio>
#include <cstring>

namespace pullitems {

// A message: PTDE's FrpgNetBloodMessageDb node packet, kind 0, its data (0x34 bytes; the first 0x34 bytes of
// Remastered's server record are the same):
//   +0x00 its author: the Steam id as 16 lowercase hex digits ("0110000135eba8d0"), no terminator
//   +0x10 u64 its id (the author's game numbers its own); +0x18 u32 its map (area << 24 | block << 16)
//   +0x1C its place x, y, z; +0x28 its facing; +0x2C u16 its template, +0x2E u16 its word (the Blood_writing text
//   ids); +0x30 u16, +0x32 u16 its ratings
constexpr size_t kMessageSize = 0x34;
// The area an item was made in (2026-12-04), a u32 its sender puts behind it (a message's at kAreaAt), as Remastered's
// list requests ask the server area by area. Remastered's game gives its own items the area it stands in only online:
// [0x1C8B038] +0x154, which 0x7F6510 copies from PlayerIns +0x358, the floor's collision as SetFloor (0x326B50) set
// it: its MSB id (type data +0x38), a negative one looked up in Remastered's own tables (0x3E1980 -> 0x3E56F0, by the
// map and the collision's index). PTDE's items have none. So each sender puts behind an item the area of the floor
// its player stood on when the item first showed in its game's own list: Remastered PlayerIns +0x358, PTDE the same
// worked out from its floor's collision (PTDE's +0x284 is the MSB id as it is, 0xDD6720: PTDE has no such tables, so
// from 2026-12-05 it looks one below 0 up in floorareas.h, by the collision's index; before, a negative id went as it
// was). An item with none (not known, or from a build before 2026-12-04) counts for its whole map, and so does one
// below 0 that is not the area the reader stands in (Remastered pulldb's shown_area).
constexpr size_t kAreaSize = 4;
constexpr size_t kAreaAt = kMessageSize;
constexpr size_t kMessageWithArea = kMessageSize + kAreaSize;
constexpr uint8_t kMessageKind = 0;  // FrpgNetDbPacket +4 on PTDE: a message (slot 1 0xBDDF30 takes kind 0 only)
constexpr size_t kAuthorAt = 0x00, kIdAt = 0x10, kMapAt = 0x18, kPosAt = 0x1C, kAngleAt = 0x28, kTemplateAt = 0x2C,
                 kWordAt = 0x2E;

// A game's own message, as its database keeps our write requests (PTDE 0xBDE060, 0x40 bytes; Remastered 0x50, the
// same up to +0x38): +0x00 the author, +0x10 the id, +0x18 the map, +0x1C a u32 the node packet does not carry (the
// item made from a node packet holds -1 there: PTDE 0xBDBB60), +0x20 the place, +0x2C the facing, +0x30 the template,
// +0x32 the word, +0x34 and +0x36 the ratings. Into the node packet's layout (kMessageSize bytes at `m`).
constexpr size_t kRequestRead = 0x38;  // a request read up to its ratings
inline void message_from_request(const uint8_t* r, uint8_t* m) {
    std::memcpy(m, r, kPosAt);                // author, id, map
    std::memcpy(m + kPosAt, r + 0x20, 12);    // place
    std::memcpy(m + kAngleAt, r + 0x2C, 4);   // facing
    std::memcpy(m + kTemplateAt, r + 0x30, 8);  // template, word, ratings
}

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

// An area as items carry it, 0 for none. -1 and -2 are none too: on one the game asks for no list at all (0x7F7A30
// takes +0x154 below 0xFFFFFFFE).
inline uint32_t area_value(uint32_t a) { return a >= 0xFFFFFFFEu ? 0 : a; }

// `area` behind an item (a byte vector) when there is one.
template <typename Bytes>
inline void put_area(Bytes& item, uint32_t area) {
    area = area_value(area);
    if (!area) return;
    const size_t at = item.size();
    item.resize(at + kAreaSize);
    std::memcpy(item.data() + at, &area, kAreaSize);
}

// The area behind a message (message_ok passed, `size` bytes); 0 if none came.
inline uint32_t message_area(const uint8_t* m, size_t size) {
    uint32_t a = 0;
    if (size >= kMessageWithArea) std::memcpy(&a, m + kAreaAt, sizeof(a));
    return area_value(a);
}

// A writer's own messages (NetExtra db 3, kind kOwnListKind, which is no game's packet kind and goes to no game): the
// ids of those its game's list of its own holds, sent when they change and every kOwnListEvery seconds while it plays.
// A message erased leaves that list (PTDE 0xC78F00 -> 0xBDCCD0; Remastered 0x798040, which also asks the server to
// remove it, 0x79D760), as does the oldest when a seventh is written (PTDE 0xBDE150, Remastered 0x7979A0). Remastered
// games then keep it no longer for their lists, as the server listed it no more; their game's copy goes at its own
// time, as a server message's did: after 300 s neither placed nor kept for a rating (PTDE 0xBDD930, Remastered
// 0x79CEC0).
//   +0x00 u32 the count (at most kOwnListMax), +0x04 u32 0, then the count's u64 ids (none 0)
constexpr uint8_t kOwnListKind = 0x40;
constexpr uint32_t kOwnListMax = 32;
constexpr double kOwnListEvery = 120.0;  // as often as Remastered's message list round (its default)

// The list of `n` ids (at most kOwnListMax are taken) at `out` (room for 8 + 8 * kOwnListMax bytes); its size.
inline size_t own_list_make(const uint64_t* ids, size_t n, uint8_t* out) {
    if (n > kOwnListMax) n = kOwnListMax;
    const uint32_t count = static_cast<uint32_t>(n), zero = 0;
    std::memcpy(out, &count, 4);
    std::memcpy(out + 4, &zero, 4);
    if (n) std::memcpy(out + 8, ids, 8 * n);
    return 8 + 8 * n;
}

// A list's ids into `ids` (room for kOwnListMax): their count, or -1 if it is not one.
inline int own_list_read(const uint8_t* d, size_t size, uint64_t* ids) {
    uint32_t n = 0, zero = 0;
    if (!d || size < 8) return -1;
    std::memcpy(&n, d, 4);
    std::memcpy(&zero, d + 4, 4);
    if (n > kOwnListMax || zero || size != 8 + 8 * static_cast<size_t>(n)) return -1;
    for (uint32_t i = 0; i < n; ++i) {
        std::memcpy(ids + i, d + 8 + 8 * i, 8);
        if (!ids[i]) return -1;
    }
    return static_cast<int>(n);
}

// A bloodstain: PTDE's FrpgNetBloodStainDb node packet, kind 0, its data (0x34 bytes and the replay):
//   +0x00 its author, +0x10 u64 its id, +0x18 u32 its map, +0x1C its place, +0x28 its facing (as a message's)
//   +0x2C u32 the replay's size, +0x30 u32 its compressed size, +0x34 the compressed replay (a zlib stream)
//   then, from 2026-12-04, the area it was made in when that is known (kAreaSize bytes; stain_area). A build before
//   that refuses a stain with one (its size must be the replay's end).
// Remastered's server record keeps the first 0x2C bytes, then two server ids, the two sizes and the replay (+0x3C).
// The games compress their own replays (deflate, level 9); Prepare to Co-op carries a replay as one stored block
// (zlib_store) of its PTDE form, which either game's inflate reads. Each sender inflates its own game's replay (its
// own bytes), so a receiver checks a linked game's replay whole without inflating anything (stain_replay).
constexpr size_t kStainHead = 0x34;
constexpr uint8_t kStainKind = 0;  // FrpgNetDbPacket +4 on PTDE (slot 1 0xBDB540 takes kind 0 only)
constexpr size_t kStainRawAt = 0x2C, kStainSizeAt = 0x30;
constexpr size_t kStainDataMax = 0x400 - kStainHead;  // NetExtra's data is at most 0x400 bytes (kNetExtraMax)

// The replay (the ghost a bloodstain plays when touched; a wandering ghost's too): ReplayData's serialized form, which
// each game inflates into 0x400 bytes (PTDE 0xBDA190, Remastered 0x79FD70) and reads (PTDE 0xDB59C0, Remastered
// 0x413460):
//   +0x00 u32 frames (Remastered takes 1..0x1C; PTDE's ReplayRecorder keeps as many: its debug menu, 0xE45C30, has
//         0x1C entries), +0x04 u32, +0x08 u32 (the recorder's; copied as they are)
//   +0x0C the frames: PTDE 0x10 bytes each, Remastered 0x14. The first 0x10 are the same in both (+0 / +4 the place
//         and facing packed, 0x4717F0 / 0x14039AC60; +8 the animation, top bits 0x80000000 / 0xC0000000 an event;
//         +0xC its time); Remastered's last four are read by neither game's player and are written as 0 here.
//   then the look (PTDE 0xBFC530, Remastered 0x761F70): u32 +0x00, two bytes, 20 u32 equipment ids, then the body
//         scale (five floats). PTDE keeps the body scale as its ChrBodyScale object, with the method table's address
//         first (0x70 bytes in all); Remastered without it (0x6C bytes).
//   then the name: 17 UTF-16 letters with a terminator among them (0x22 bytes)
// The editions' replays are converted both ways (replay_to_dsr, replay_to_ptde): PTDE's form travels (D2).
constexpr size_t kReplayHead = 0x0C, kReplayName = 0x22;
constexpr uint32_t kReplayFramesMax = 0x1C;
constexpr size_t kPtdeFrame = 0x10, kDsrFrame = 0x14, kPtdeLook = 0x70, kDsrLook = 0x6C;
constexpr size_t kLookScaleAt = 0x58;      // the body scale (Remastered); PTDE has ChrBodyScale's table here
constexpr uint32_t kPtdeBodyScaleVtable = 0x01186AC4;  // NS_FRPG::ChrBodyScale's method table in PTDE's image
constexpr size_t kReplayMax = 0x400;       // the inflated replay's room in either game

inline size_t replay_size(bool ptde, uint32_t frames) {
    return kReplayHead + frames * (ptde ? kPtdeFrame : kDsrFrame) + (ptde ? kPtdeLook : kDsrLook) + kReplayName;
}

// A replay of the edition `ptde` (true: PTDE's form), `n` bytes: its frames (1..0x1C), its size exactly theirs, a
// terminator in its name. 0 if it is not one.
inline uint32_t replay_frames(bool ptde, const uint8_t* r, size_t n) {
    uint32_t frames = 0;
    if (!r || n < kReplayHead) return 0;
    std::memcpy(&frames, r, 4);
    if (frames < 1 || frames > kReplayFramesMax || n != replay_size(ptde, frames)) return 0;
    const uint8_t* name = r + n - kReplayName;
    for (size_t i = 0; i + 1 < kReplayName; i += 2) {
        if (!name[i] && !name[i + 1]) return frames;
    }
    return 0;
}

// PTDE's replay (replay_frames(true) passed) in Remastered's form; returns its size.
inline size_t replay_to_dsr(const uint8_t* p, uint32_t frames, uint8_t* out) {
    std::memcpy(out, p, kReplayHead);
    const uint8_t* in = p + kReplayHead;
    uint8_t* o = out + kReplayHead;
    for (uint32_t i = 0; i < frames; ++i, in += kPtdeFrame, o += kDsrFrame) {
        std::memcpy(o, in, kPtdeFrame);
        std::memset(o + kPtdeFrame, 0, kDsrFrame - kPtdeFrame);
    }
    std::memcpy(o, in, kLookScaleAt);                                     // to the body scale
    std::memcpy(o + kLookScaleAt, in + kLookScaleAt + 4, kDsrLook - kLookScaleAt);  // its floats, not PTDE's table
    std::memcpy(o + kDsrLook, in + kPtdeLook, kReplayName);
    return replay_size(false, frames);
}

// Remastered's replay (replay_frames(false) passed) in PTDE's form; returns its size.
inline size_t replay_to_ptde(const uint8_t* r, uint32_t frames, uint8_t* out) {
    std::memcpy(out, r, kReplayHead);
    const uint8_t* in = r + kReplayHead;
    uint8_t* o = out + kReplayHead;
    for (uint32_t i = 0; i < frames; ++i, in += kDsrFrame, o += kPtdeFrame) std::memcpy(o, in, kPtdeFrame);
    std::memcpy(o, in, kLookScaleAt);
    const uint32_t table = kPtdeBodyScaleVtable;  // as PTDE's game writes it
    std::memcpy(o + kLookScaleAt, &table, 4);
    std::memcpy(o + kLookScaleAt + 4, in + kLookScaleAt, kDsrLook - kLookScaleAt);
    std::memcpy(o + kPtdeLook, in + kDsrLook, kReplayName);
    return replay_size(true, frames);
}

inline uint32_t adler32(const uint8_t* d, size_t n) {
    uint32_t a = 1, b = 0;
    for (size_t i = 0; i < n; ++i) {
        a = (a + d[i]) % 65521;
        b = (b + a) % 65521;
    }
    return b << 16 | a;
}

// `n` bytes (at most 0xFFFF) as a zlib stream of one stored block (no compression; either game inflates it).
// `out` needs n + 11 bytes. Returns the stream's size.
inline size_t zlib_store(const uint8_t* in, size_t n, uint8_t* out) {
    out[0] = 0x78;
    out[1] = 0x01;
    out[2] = 0x01;  // the final block, stored
    out[3] = static_cast<uint8_t>(n);
    out[4] = static_cast<uint8_t>(n >> 8);
    out[5] = static_cast<uint8_t>(~n);
    out[6] = static_cast<uint8_t>(~n >> 8);
    std::memcpy(out + 7, in, n);
    const uint32_t a = adler32(in, n);
    for (int i = 0; i < 4; ++i) out[7 + n + i] = static_cast<uint8_t>(a >> (24 - 8 * i));
    return n + 11;
}

// A zlib stream of stored blocks only (zlib_store's): its bytes into `out` (room `cap`); 0 if it is anything else
// (another block type, a length that does not check, bytes left over, a wrong Adler-32).
inline size_t zlib_unstore(const uint8_t* z, size_t n, uint8_t* out, size_t cap) {
    if (n < 2 + 5 + 4 || (z[0] & 0x0F) != 8 || (z[0] >> 4) > 7 || (z[1] & 0x20) || ((z[0] << 8) | z[1]) % 31) return 0;
    size_t at = 2, got = 0;
    for (bool last = false; !last;) {
        if (at + 5 > n) return 0;
        const uint8_t head = z[at];
        if ((head >> 1) != 0) return 0;  // stored only (and the header's other bits clear)
        last = head & 1;
        const size_t len = z[at + 1] | z[at + 2] << 8, nlen = z[at + 3] | z[at + 4] << 8;
        if ((len ^ 0xFFFF) != nlen || at + 5 + len > n || got + len > cap) return 0;
        std::memcpy(out + got, z + at + 5, len);
        got += len;
        at += 5 + len;
    }
    if (at + 4 != n) return 0;
    const uint32_t a = adler32(out, got);
    for (int i = 0; i < 4; ++i) {
        if (z[at + i] != static_cast<uint8_t>(a >> (24 - 8 * i))) return 0;
    }
    return got;
}

// A bloodstain's or wandering ghost's bytes up to its replay's end (the area, if one is behind it, left out); 0 if
// `size` is neither that nor that and an area. The compressed size is the sender's: one past `size` is refused before
// the sum, which a 32-bit size_t (PTDE) would wrap.
inline size_t stain_body(const uint8_t* s, size_t size) {
    if (!s || size <= kStainHead) return 0;
    uint32_t packed = 0;
    std::memcpy(&packed, s + kStainSizeAt, sizeof(packed));
    if (packed > size - kStainHead) return 0;
    const size_t body = kStainHead + static_cast<size_t>(packed);
    return size == body || size == body + kAreaSize ? body : 0;
}

// The area behind a bloodstain or wandering ghost (`size` bytes); 0 if none came.
inline uint32_t stain_area(const uint8_t* s, size_t size) {
    const size_t body = stain_body(s, size);
    uint32_t a = 0;
    if (body && size == body + kAreaSize) std::memcpy(&a, s + body, sizeof(a));
    return area_value(a);
}

// A carried bloodstain's replay (`size` bytes of the stain): its stored stream unstored into `out` (kReplayMax bytes),
// as many bytes as the stain's replay size, a PTDE replay. Its frame count, 0 if it is not one.
inline uint32_t stain_replay(const uint8_t* s, size_t size, uint8_t* out) {
    if (!stain_body(s, size)) return 0;
    uint32_t raw = 0, packed = 0;
    std::memcpy(&raw, s + kStainRawAt, sizeof(raw));
    std::memcpy(&packed, s + kStainSizeAt, sizeof(packed));
    const size_t got = zlib_unstore(s + kStainHead, packed, out, kReplayMax);
    return got && got == raw ? replay_frames(true, out, got) : 0;
}

// A bloodstain from a linked game: well formed (its place as a message's, its replay as stain_replay reads it), and
// its author is `origin`.
inline bool stain_ok(const uint8_t* s, size_t size, uint64_t origin) {
    if (!s || size <= kStainHead || size > kStainHead + kStainDataMax || !origin) return false;
    if (author_id(s + kAuthorAt) != origin) return false;
    uint64_t id = 0;
    uint32_t map = 0;
    std::memcpy(&id, s + kIdAt, sizeof(id));
    std::memcpy(&map, s + kMapAt, sizeof(map));
    if (!id || !map_ok(map) || !place_ok(s + kPosAt, s + kAngleAt)) return false;
    uint8_t replay[kReplayMax];
    return stain_replay(s, size, replay) != 0;
}

// A bloodstain to carry: `head` (its first kStainRawAt bytes: author, id, map, place, facing) and a PTDE replay of
// `raw` bytes (replay_frames passed), stored, into `out` (kStainHead + raw + 11 bytes). Returns the stain's size.
inline size_t make_stain(const uint8_t* head, const uint8_t* replay, size_t raw, uint8_t* out) {
    std::memcpy(out, head, kStainRawAt);
    const size_t packed = zlib_store(replay, raw, out + kStainHead);
    const uint32_t r = static_cast<uint32_t>(raw), p = static_cast<uint32_t>(packed);
    std::memcpy(out + kStainRawAt, &r, sizeof(r));
    std::memcpy(out + kStainSizeAt, &p, sizeof(p));
    return kStainHead + packed;
}

// A wandering ghost (FrpgNetWanderingGhostDbItem): a player's replay of their last seconds, which each game records
// (Remastered every 25 s, its database's +0x50) and the others' games play near the place where it was recorded, in the
// same map. It is carried as PTDE's kind-1 node packet (0xBE0FF0 -> 0xBDFDD0), a bloodstain's layout but for the
// facing: +0x00 author, +0x10 id, +0x18 map, +0x1C place, +0x28 u8 the seconds it lasts (PTDE item +0x38, Remastered
// +0x40, both floats; each game takes at most its database's own, 40), +0x29 u8 how often it may be played (PTDE item
// +0x3C, Remastered +0x44; a game's own is 8; PTDE adds them up when the same ghost comes again), +0x2C the replay's
// size, +0x30 its compressed size, +0x34 the replay (as a bloodstain's, stain_replay and make_stain), then the area as
// a bloodstain's.
constexpr uint8_t kGhostKind = 1;  // FrpgNetDbPacket +4 on PTDE (slot 1 0xBE1080 takes kind 1 only)
constexpr size_t kGhostTimeAt = 0x28, kGhostCountAt = 0x29;

// A wandering ghost from a linked game: well formed (a place, some seconds to last and plays, its replay as
// stain_replay reads it), and its author is `origin`.
inline bool ghost_ok(const uint8_t* g, size_t size, uint64_t origin) {
    if (!g || size <= kStainHead || size > kStainHead + kStainDataMax || !origin) return false;
    if (author_id(g + kAuthorAt) != origin) return false;
    uint64_t id = 0;
    uint32_t map = 0;
    std::memcpy(&id, g + kIdAt, sizeof(id));
    std::memcpy(&map, g + kMapAt, sizeof(map));
    const uint8_t facing[4] = {};
    if (!id || !map_ok(map) || !place_ok(g + kPosAt, facing)) return false;
    if (!g[kGhostTimeAt] || !g[kGhostCountAt]) return false;
    uint8_t replay[kReplayMax];
    return stain_replay(g, size, replay) != 0;
}

// A curse statue (FrpgNetSpiritualStatueDbItem): where a player died of the curse their game makes one (PTDE 0xD78B10
// -> 0xBD7350, Remastered 0x48A5A0 -> 0x7A8480), keeps it as its own, and the others' games show it for 300 s at a
// time. It is carried as PTDE's kind-0 node packet of the statue database (0xBD7020 -> 0xBD4B30), 0x30 bytes: +0x00
// author, +0x10 id, +0x18 map, +0x1C place, +0x28 facing, +0x2C and +0x2E two u16 (Remastered takes +0x2C below 2,
// 0x7A7670; a death makes both 0); then, from 2026-12-04, the area it was made in when that is known (kAreaSize
// bytes; statue_area), which a build before that refuses.
constexpr size_t kStatueSize = 0x30;
constexpr uint8_t kStatueKind = 0;  // FrpgNetDbPacket +4 on PTDE (slot 1 0xBD7020 takes kind 0 only)

// A curse statue from a linked game: its size (an area behind it or none), a place and facing, and its author is
// `origin`.
inline bool statue_ok(const uint8_t* s, size_t size, uint64_t origin) {
    if (!s || (size != kStatueSize && size != kStatueSize + kAreaSize) || !origin) return false;
    if (author_id(s + kAuthorAt) != origin) return false;
    uint64_t id = 0;
    uint32_t map = 0;
    std::memcpy(&id, s + kIdAt, sizeof(id));
    std::memcpy(&map, s + kMapAt, sizeof(map));
    return id && map_ok(map) && place_ok(s + kPosAt, s + kAngleAt);
}

// The area behind a curse statue (`size` bytes); 0 if none came.
inline uint32_t statue_area(const uint8_t* s, size_t size) {
    uint32_t a = 0;
    if (size == kStatueSize + kAreaSize) std::memcpy(&a, s + kStatueSize, sizeof(a));
    return area_value(a);
}

// A carried bloodstain's or wandering ghost's replay (stain_replay passed) for a log line: the replay's second and
// third words (Remastered's ghost takes its arm style and the hands' weapon slots from the third, its ReplayData
// +0x88: 0x4138B0, 0x4138C0, 0x4138E0), the look's first word and two bytes, its 20 equipment ids (Remastered's ghost
// puts them into its ChrAsm one by one, 0x366390) and its body scale. Empty if the replay is not one.
inline void look_text(const uint8_t* item, size_t size, char* out, size_t n) {
    uint8_t r[kReplayMax];
    if (!n) return;
    out[0] = 0;
    const uint32_t frames = stain_replay(item, size, r);
    if (!frames) return;
    const uint8_t* look = r + kReplayHead + frames * kPtdeFrame;
    uint32_t h[2] = {}, word = 0;
    int32_t e[20] = {};
    float s[5] = {};
    std::memcpy(h, r + 4, sizeof(h));
    std::memcpy(&word, look, sizeof(word));
    std::memcpy(e, look + 8, sizeof(e));
    std::memcpy(s, look + kLookScaleAt + 4, sizeof(s));
    std::snprintf(out, n,
                  "header %08X %08X, look %08X %u %u, weapons %d %d %d %d, ammo %d %d %d %d, protectors %d %d %d %d "
                  "%d, rings %d %d, items %d %d %d %d %d, body %.2f %.2f %.2f %.2f %.2f",
                  h[0], h[1], word, look[4], look[5], e[0], e[1], e[2], e[3], e[4], e[5], e[6], e[7], e[8], e[9], e[10],
                  e[11], e[12], e[13], e[14], e[15], e[16], e[17], e[18], e[19], s[0], s[1], s[2], s[3], s[4]);
}

}  // namespace pullitems
