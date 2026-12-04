// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// Cross-play translation, the Remastered half (crossplay.h; ds1sc-re/remastered-port/crossplay-design.md sections
// 2-9). Frames of the PTDE peers arrive here canonical (PTDE layout, plaintext) and leave here canonical; nothing
// else in either build converts a game frame. Built twice: into the dll, and with CROSSPLAY_OFFLINE into
// tests/dsr/crossplay_test.exe (the Translator only, no game memory).
#include "crossplay.h"

#include "../../shared/protocol.h"
#include "aimsync.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace coop::crossplay {

namespace {

struct PcMap {
    uint32_t event;
    uint16_t n_ptde, n_dsr;
    const uint16_t* p2d;  // PTDE PC -> Remastered PC (n_ptde entries)
    const uint16_t* d2p;  // Remastered PC -> PTDE PC (n_dsr entries)
};
struct MsbRemap {
    uint32_t map;  // area << 24 | block << 16
    uint8_t kind;  // 0 enemy, 1 object, 2 collision
    uint16_t n_ptde, n_dsr;
    const int16_t* p2d;
    const int16_t* d2p;
};
#include "crossplay_tables.inc"

uint32_t rd32(const std::vector<uint8_t>& d, size_t at) {
    uint32_t v = 0;
    std::memcpy(&v, d.data() + at, 4);
    return v;
}
uint16_t rd16(const std::vector<uint8_t>& d, size_t at) {
    uint16_t v = 0;
    std::memcpy(&v, d.data() + at, 2);
    return v;
}
void wr32(std::vector<uint8_t>& d, size_t at, uint32_t v) { std::memcpy(d.data() + at, &v, 4); }
void wr16(std::vector<uint8_t>& d, size_t at, uint16_t v) { std::memcpy(d.data() + at, &v, 2); }

template <size_t N>
bool in_sorted(const uint32_t (&list)[N], uint32_t v) {
    return std::binary_search(list, list + N, v);
}

Verdict drop(const char** why, const char* reason) {
    if (why) *why = reason;
    return Verdict::Drop;
}

Frame make(uint32_t type, size_t size) {
    Frame f;
    f.type = type;
    f.data.assign(size, 0);
    return f;
}

// Type 6's name toward Remastered (section 3.2, section 14): PTDE's wchar[22] at `from` into the zeroed wchar[24] at
// `to`. Remastered's check 0x506CE0 refuses the whole frame (the player's data never reaches its record) for a name
// whose NUL is not within its first 18 characters (0x182420), that holds "<?" (0x1412C8E88) or '#' (0x182480);
// PTDE's receiver has none of these rules. So at most 17 characters are kept, '#' becomes the fullwidth U+FF03 and a
// '<' before '?' the fullwidth U+FF1C.
void name_to_dsr(const std::vector<uint8_t>& d, size_t from, std::vector<uint8_t>& f, size_t to) {
    constexpr int kKept = 17, kPtdeChars = 22;
    for (int i = 0; i < kKept; ++i) {
        uint16_t c = rd16(d, from + i * 2);
        if (!c) break;
        if (c == '#') c = 0xFF03;
        if (c == '<' && i + 1 < kPtdeChars && rd16(d, from + (i + 1) * 2) == '?') c = 0xFF1C;
        wr16(f, to + i * 2, c);
    }
}

const MsbRemap* find_remap(uint32_t map, int kind) {
    for (const MsbRemap& r : kMsbRemaps) {
        if (r.map == (map & 0xFFFF0000u) && r.kind == kind) return &r;
    }
    return nullptr;
}

// Type 18, a hit on another member's player (section 3.4, D36). Both games build it from the attacker's hit record
// (PTDE 0xE519D0, Remastered 0x14035A840 behind Arxan stubs, traced in the unwrapped image) and the same fields sit at
// the same offsets up to +0x4C: position +0x00, the four damage shorts x factors +0x10, +0x18, the attack param id
// +0x1C, +0x20, +0x24, eight ids +0x28 (default -1), +0x48. Remastered then has one dword PTDE lacks (+0x4C, its hit
// record +0x48; its applier 0x142C95788 never reads it), PTDE's +0x4C..+0x67 four bytes later, the flags byte
// (+0x68 / +0x6C: bit 0, bit 1 = +0x20 holds the hit record's id) and a 16-byte vector at +0x70 that Remastered fills
// only with flag bit 2 (a hit through a kind-3 object at hit record +0x130; zero otherwise).
constexpr size_t kHit18Ptde = 0x6C;
constexpr size_t kHit18Dsr = 0x80;
constexpr size_t kHit18Same = 0x4C;   // bytes at the same offsets in both
constexpr size_t kHit18Tail = 0x1C;   // PTDE +0x4C..+0x67 = Remastered +0x50..+0x6B

Frame hit18_to_dsr(const std::vector<uint8_t>& d) {
    Frame f = make(18, kHit18Dsr);
    std::memcpy(f.data.data(), d.data(), kHit18Same);
    wr32(f.data, kHit18Same, 0xFFFFFFFFu);  // unread by Remastered's applier; its default for the ids beside it
    std::memcpy(f.data.data() + 0x50, d.data() + kHit18Same, kHit18Tail);
    f.data[0x6C] = d[0x68] & 3;            // bit 2 clear and +0x70 zero: what Remastered sends for such a hit
    return f;
}

Frame hit18_to_ptde(const std::vector<uint8_t>& d) {
    Frame f = make(18, kHit18Ptde);
    std::memcpy(f.data.data(), d.data(), kHit18Same);
    std::memcpy(f.data.data() + kHit18Same, d.data() + 0x50, kHit18Tail);
    f.data[0x68] = d[0x6C] & 3;  // the +0x70 vector has no PTDE field: PTDE's own direction rule applies
    return f;
}

constexpr uint32_t kMaxCanonical = 0x7F8;  // payload: size + 8 <= 0x800 in both games
constexpr uint32_t kHighestPtdeType = 0x3B;  // PTDE's queues hold types below 0x3C (0xD28270)

}  // namespace

// ---------------------------------------------------------------- tables

int Translator::remap_index(uint32_t map_id, int kind, int index, bool to_dsr) {
    const MsbRemap* r = find_remap(map_id, kind);
    if (!r || index < 0) return index;
    const int n_from = to_dsr ? r->n_ptde : r->n_dsr;
    const int n_to = to_dsr ? r->n_dsr : r->n_ptde;
    if (index < n_from) return (to_dsr ? r->p2d : r->d2p)[index];
    return index + (n_to - n_from);  // parts made at run time follow the MSB list (likely; section 6.2)
}

int Translator::map_pc(uint32_t event, int pc, bool to_dsr) {
    if (in_sorted(kPcDropped, event)) return -1;
    if (to_dsr ? in_sorted(kPcPtdeOnly, event) : in_sorted(kPcDsrOnly, event)) return -1;
    const PcMap* end = kPcMaps + sizeof(kPcMaps) / sizeof(kPcMaps[0]);
    const PcMap* m = std::lower_bound(kPcMaps, end, event, [](const PcMap& a, uint32_t e) { return a.event < e; });
    if (m == end || m->event != event) return pc;
    const int n_from = to_dsr ? m->n_ptde : m->n_dsr;
    const int n_to = to_dsr ? m->n_dsr : m->n_ptde;
    if (pc < 0) return -1;
    if (pc == n_from) return n_to;  // past the last instruction: the event's end
    if (pc > n_from) return -1;
    return (to_dsr ? m->p2d : m->d2p)[pc];
}

bool Translator::speffect_in_ptde(uint32_t id) { return !in_sorted(kDsrOnlySpEffect, id); }

// Type 35 toward Remastered (section 3.6). Its 12 bytes after the SpEffect id are the request's source, which the
// receiver 0x14014C5D0 checks against its own params before the request counts: {AtkParam_Pc id, Bullet id, weapon
// slot -6..7}. The id must be in the bullet's spEffectId0-4 (with any AtkParam_Pc row whose disableHitSpEffect is
// clear), else in the attack's spEffectId0-4, else in the requester's weapon in that slot (spEffectBehaviorId0-2 plus
// its reinforcement, 0x140532B20 / 0x140532EB0; -2 right hand, -1 left); with no source at all {-1, -1, -1} (the
// game's own default, 0x14014C5B0) only an id one of the requester's active SpEffects passes on (stateInfo 152 / 153,
// atkOccurrenceSpEffectId; 0x1404043B0). PTDE's request has the id alone, so the source is one Remastered's params
// give that id (generated from them, param_ids.py); an id no attack or bullet gives is checked against the
// requester's right-hand weapon (left-hand weapon effects stay unapplied).
Translator::Sp35From Translator::sp35_source(uint32_t id) {
    if (in_sorted(kSp35Passed, id)) return {-1, -1, -1};
    const Sp35Source* end = kSp35Sources + sizeof(kSp35Sources) / sizeof(kSp35Sources[0]);
    const Sp35Source* s =
        std::lower_bound(kSp35Sources, end, id, [](const Sp35Source& a, uint32_t v) { return a.speffect < v; });
    if (s != end && s->speffect == id) return {s->atk, s->bullet, -2};
    return {kSp35PlainAtk, -1, -2};
}
bool Translator::bullet_in_ptde(uint32_t id) { return !in_sorted(kDsrOnlyBullet, id); }

namespace {
// Entity ids only Remastered's MSBs hold (sections 6.2 and 6.3, msb_remap.py), sorted: m10_01 o1421_0001; m12_01's
// six c1000 parts (1210661-666), its o0200_0005..0010 (one id for all six, PTDE's 1211500-505) and o2920_0001; m13_00
// c1000_0003 and o0200_0003; m16_00 o6450_0010. Every other entity id names the same part in both games.
constexpr uint32_t kDsrOnlyEntity[] = {1011972, 1210661, 1210662, 1210663, 1210664, 1210665, 1210666,
                                       1211666, 1211900, 1300962, 1301962, 1609999};
// A Bullet row Remastered's params have too (kPtdeOnlyBullet holds only its "none" mark today).
bool bullet_in_dsr(uint32_t id) { return id == 0xFFFFFFFFu || !in_sorted(kPtdeOnlyBullet, id); }
}  // namespace

bool Translator::entity_in_ptde(int32_t id) { return id < 0 || !in_sorted(kDsrOnlyEntity, static_cast<uint32_t>(id)); }

bool Translator::remap_net(uint32_t* handle, bool to_dsr) const {
    const uint32_t v = *handle;
    if (v == 0xFFFFFFFFu || (v & 0xFFFF) == 0xFFFF) return true;
    if (!world_.map_of_block) return true;
    const int block = static_cast<int>((v >> 11) & 0x1F);
    const uint32_t map = world_.map_of_block(block);
    if (!map) return true;  // a player's block (the world's block count) or a block we cannot name
    const int place = remap_index(map, 0, static_cast<int>(v & 0x7FF), to_dsr);
    if (place < 0 || place > 0x7FF) return false;
    *handle = (v & ~0x7FFu) | static_cast<uint32_t>(place);
    return true;
}

bool Translator::remap_chr(uint32_t* handle, bool to_dsr) const {
    const uint32_t v = *handle;
    if ((v & 0xF0000000u) != 0x10000000u || !world_.map_of_block) return true;
    const uint32_t map = world_.map_of_block(static_cast<int>((v >> 14) & 0x3FFF));
    if (!map) return true;
    const int place = remap_index(map, 0, static_cast<int>(v & 0x3FFF), to_dsr);
    if (place < 0 || place > 0x3FFF) return false;
    *handle = (v & ~0x3FFFu) | static_cast<uint32_t>(place);
    return true;
}

// ---------------------------------------------------------------- per-type helpers

// A floor item's floor (its entry +0x20): the id of the collision it lies on, block << 20 | its place in the block's
// HitIns array (PTDE HitIns +4, set by the block's collision loader at 0xDD4064 from the loop index and the block;
// Remastered HitIns +8, 0x1403E5E71). Both games' item managers read only the block of it (PTDE 0xDC6CF0 / 0xDC6FB0,
// Remastered 0x1403F93A0 / 0x1403F9A60: the items of a block that is unloaded), so the place is remapped only so that
// the id names the same collision in the other game; one that game lacks keeps its id (its block is still right).
uint32_t Translator::floor_item_id(uint32_t id, bool to_dsr) const {
    if (id == 0xFFFFFFFFu || !world_.map_of_block) return id;
    const uint32_t map = world_.map_of_block(static_cast<int>((id >> 20) & 0xFF));
    if (!map) return id;
    const int place = remap_index(map, 2, static_cast<int>(id & 0xFFFFF), to_dsr);
    if (place < 0 || place > 0xFFFFF) return id;
    return (id & ~0xFFFFFu) | static_cast<uint32_t>(place);
}

// Lists of {u32 net handle, ...}: a handle with no counterpart becomes -1, as the senders mark unused entries.
Verdict Translator::handles_u32(Frame& f, uint32_t first, uint32_t stride, bool to_dsr, const char** why) const {
    int kept = 0, total = 0;
    for (size_t o = first; o + 4 <= f.data.size(); o += stride) {
        uint32_t h = rd32(f.data, o);
        if (h == 0xFFFFFFFFu) continue;
        ++total;
        if (remap_net(&h, to_dsr)) {
            ++kept;
        } else {
            h = 0xFFFFFFFFu;
        }
        wr32(f.data, o, h);
    }
    if (total && !kept) return drop(why, "every character is one the other game lacks");
    return Verdict::Ok;
}

Verdict Translator::handle_u16(Frame& f, uint32_t at, bool to_dsr, bool required, const char** why) const {
    if (f.data.size() < at + 2) return drop(why, "too short for its handle");
    uint32_t h = rd16(f.data, at);
    if (h == 0xFFFF) return Verdict::Ok;
    if (!remap_net(&h, to_dsr)) {
        if (required) return drop(why, "a character the other game lacks");
        h = 0xFFFF;
    }
    wr16(f.data, at, static_cast<uint16_t>(h));
    return Verdict::Ok;
}

// Types 20 and 21, the game's enemy control (2026-12-04): a guest's bids, every 5 s to the host (PTDE 0xE57DD0 ->
// 0xD2E3F0, Remastered in 0x140351800), and the host's list of the enemies each member's game moves, every 3 s to that
// member (PTDE 0xE57850, Remastered 0x140351800). Both {u32 n, n x u32 entry}, 4 + 4n bytes, in both games; an
// entry's low 16 bits are the net handle, a bid's high 16 its weight (PTDE 0xE56270: weight << 16 | handle).
// Remastered's readers take 0 < n < 0x400; PTDE's guest takes n = 0 too, as "move none". Each handle is remapped,
// the weight kept; one the other game lacks is left out (the rest move up, n lowered). Until now they were
// dropped while m12_01 or m13_00 was in use, so a guest of the other edition there was never handed an enemy: its
// game moved none near it, and the host's game moved them only within its own reach.
Verdict Translator::control_list(Frame& f, bool to_dsr, const char** why) const {
    if (f.data.size() < 4) return drop(why, "enemy control list too short");
    const uint32_t n = rd32(f.data, 0);
    if (n >= 0x400 || f.data.size() != 4 + n * 4) return drop(why, "enemy control list size");
    std::vector<uint8_t> out(4);
    uint32_t kept = 0;
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t h = rd32(f.data, 4 + i * 4);
        if (!remap_net(&h, to_dsr)) continue;
        out.resize(out.size() + 4);
        wr32(out, out.size() - 4, h);
        ++kept;
    }
    wr32(out, 0, kept);
    f.data.swap(out);
    return Verdict::Ok;
}

// Types 48 and 49, an NPC phantom summoned (0x14: {u32 character handle, u32, u32, u32 chr type, i32}; PTDE
// 0xDB3BF0 / 0xEA28C0, Remastered 0x1402E9C80) and leaving (8: {u32 character handle, u32}; PTDE 0xEA2890 /
// 0xEA2E90, Remastered 0x1402E9CD0 / 0x1402EA350 / 0x1402EA5B0), the handle first in both games (2026-12-04). It
// names the NPC's character (0x10000000 | block << 14 | place) and is remapped; for an NPC the other game lacks
// (m12_01's c1000_0006..0011, m13_00's c1000_0003) the frame is dropped.
Verdict Translator::npc_summon(Frame& f, bool to_dsr, const char** why) const {
    if (f.data.size() != (f.type == 48 ? 0x14u : 8u)) return drop(why, "NPC summon size");
    uint32_t h = rd32(f.data, 0);
    if (!remap_chr(&h, to_dsr)) return drop(why, "NPC summon of a character the other game lacks");
    wr32(f.data, 0, h);
    return Verdict::Ok;
}

// Type 53, a host's enemy SpEffects to a joiner (PTDE 0xE56E90, Remastered 0x140352350; 8 bytes, the same in both
// games, 2026-12-04): word 0 bits 0-1 the kind; word 1 (30 bits): kind 1 an enemy (its net handle in bits 14-29),
// kind 0 one SpEffect for the enemy last named (id bits 13-29, time left bits 0-12), kind 2 the host's clock. Kind 1's
// handle is remapped; an enemy the other game lacks becomes 0xFFFF, which names no block in either reader, so the
// kind-0 frames after it are taken for nobody. Toward PTDE a SpEffect only Remastered has is dropped.
Verdict Translator::type53(Frame& f, bool to_dsr, const char** why) const {
    if (f.data.size() != 8) return drop(why, "type 53 size");
    const uint32_t kind = rd32(f.data, 0) & 3, w = rd32(f.data, 4);
    if (kind == 1) {
        uint32_t h = (w >> 14) & 0xFFFF;
        if (!remap_net(&h, to_dsr)) h = 0xFFFF;
        wr32(f.data, 4, (w & ~0x3FFFC000u) | (h & 0xFFFF) << 14);
    } else if (kind == 0 && !to_dsr && !speffect_in_ptde((w >> 13) & 0x1FFFF)) {
        return drop(why, "Remastered-only SpEffect");
    }
    return Verdict::Ok;
}

namespace {

// A set list as type 15's blocks and PTC's kDeadList hold one (" JBO" objects, "CHR " characters): from `o` to `end`
// of `d`, entries {u32 map, u32 bytes (12 + bits), u32 count, a bit per part}, ending {-1, 0, 0}. Each set's bits go
// to the other game's places of `kind` (a part that game lacks loses its bit); a map without remaps is copied as it
// is. Appended to `out`. 0: done; 1: an entry does not read; 2: the list does not end at `end`.
int convert_sets(const std::vector<uint8_t>& d, size_t o, size_t end, int kind, bool to_dsr,
                 std::vector<uint8_t>& out) {
    while (o + 12 <= end) {
        const uint32_t map = rd32(d, o), bytes = rd32(d, o + 4), count = rd32(d, o + 8);
        if (map == 0xFFFFFFFFu) {
            out.insert(out.end(), d.begin() + o, d.begin() + o + 12);
            return o + 12 == end ? 0 : 2;
        }
        if (bytes < 12 || o + bytes > end || bytes - 12 < (count + 7) / 8) return 1;
        const MsbRemap* r = find_remap(map, kind);
        if (!r) {
            out.insert(out.end(), d.begin() + o, d.begin() + o + bytes);
            o += bytes;
            continue;
        }
        const int n_from = to_dsr ? r->n_ptde : r->n_dsr, n_to = to_dsr ? r->n_dsr : r->n_ptde;
        uint32_t new_count = 0;
        if (static_cast<int>(count) >= n_from) {
            new_count = count + static_cast<uint32_t>(n_to - n_from);
        } else {
            for (uint32_t i = 0; i < count; ++i) {
                const int j = Translator::remap_index(map, kind, static_cast<int>(i), to_dsr);
                if (j >= 0) new_count = std::max(new_count, static_cast<uint32_t>(j) + 1);
            }
        }
        const uint32_t new_bytes = 12 + (new_count + 7) / 8;
        const size_t base = out.size();
        out.resize(base + new_bytes, 0);
        wr32(out, base, map);
        wr32(out, base + 4, new_bytes);
        wr32(out, base + 8, new_count);
        for (uint32_t i = 0; i < count; ++i) {
            if (!((d[o + 12 + i / 8] >> (i % 8)) & 1)) continue;
            const int j = Translator::remap_index(map, kind, static_cast<int>(i), to_dsr);
            if (j < 0 || static_cast<uint32_t>(j) >= new_count) continue;
            out[base + 12 + j / 8] |= static_cast<uint8_t>(1u << (j % 8));
        }
        o += bytes;
    }
    return 2;
}

constexpr uint64_t kObjSetsMagic = 0x100512004F424A20ull;  // " JBO", version 0x10051200
constexpr uint64_t kChrSetsMagic = 0x1008030043485220ull;  // "CHR ", version 0x10080300

}  // namespace

// Type 15: [u32 n1][" JBO" block][u32 n2]["CHR " block]; a block = u64 magic, then a set list (convert_sets). Writers
// PTDE 0xE90990/0xE92080 and 0xE3E540/0xE42080 (verified).
Verdict Translator::type15(Frame& f, bool to_dsr, const char** why) const {
    const std::vector<uint8_t>& d = f.data;
    std::vector<uint8_t> out;
    size_t at = 0;
    static const uint64_t kMagic[2] = {kObjSetsMagic, kChrSetsMagic};
    const int kinds[2] = {1, 0};  // objects, then characters
    for (int part = 0; part < 2; ++part) {
        if (at + 4 > d.size()) return drop(why, "type 15 too short");
        const uint32_t n = rd32(d, at);
        const size_t begin = at + 4, end = begin + n;
        if (end > d.size() || n < 8 + 12) return drop(why, "type 15 block size");
        uint64_t magic = 0;
        std::memcpy(&magic, d.data() + begin, 8);
        if (magic != kMagic[part]) return drop(why, "type 15 magic");
        std::vector<uint8_t> block(d.begin() + begin, d.begin() + begin + 8);
        const int bad = convert_sets(d, begin + 8, end, kinds[part], to_dsr, block);
        if (bad) return drop(why, bad == 1 ? "type 15 entry" : "type 15 list end");
        const size_t len_at = out.size();
        out.resize(len_at + 4);
        wr32(out, len_at, static_cast<uint32_t>(block.size()));
        out.insert(out.end(), block.begin(), block.end());
        at = end;
    }
    if (at != d.size()) return drop(why, "type 15 trailing bytes");
    f.data.swap(out);
    return Verdict::Ok;
}

// Type 40: {u8 0, u8 0, u16 n, u32 map, n x u16 object index} (verified both games).
Verdict Translator::type40(Frame& f, bool to_dsr, const char** why) const {
    if (f.data.size() < 8) return drop(why, "type 40 too short");
    const uint32_t n = rd16(f.data, 2), map = rd32(f.data, 4);
    if (f.data.size() != 8 + n * 2) return drop(why, "type 40 size");
    if (!find_remap(map, 1)) return Verdict::Ok;
    std::vector<uint8_t> out(f.data.begin(), f.data.begin() + 8);
    uint16_t kept = 0;
    for (uint32_t i = 0; i < n; ++i) {
        const int j = remap_index(map, 1, rd16(f.data, 8 + i * 2), to_dsr);
        if (j < 0 || j > 0xFFFF) continue;
        out.resize(out.size() + 2);
        wr16(out, out.size() - 2, static_cast<uint16_t>(j));
        ++kept;
    }
    if (!kept) return drop(why, "objects the other game lacks");
    wr16(out, 2, kept);
    f.data.swap(out);
    return Verdict::Ok;
}

// Type 41: {0, 0, u16 n, u32 map, n x {u32 index (bits 0-11) | time x 100 << 12 | stopped << 31, u32 state}}.
// The same in both games (2026-12-03): the senders (PTDE 0xE945D0, Remastered 0x140305FA0) write at most two
// objects, (anim +8 + anim +0xC) x 100 truncated, the stopped byte and the state; neither tests the role, so a
// guest of either game sends its levers and doors. The readers (PTDE 0xE90A60 -> 0xE91D20, Remastered 0x14030C400
// -> 0x140306140 -> 0x1402F7E10) set the same four fields of the object's anim (PTDE obj+0xA8, Remastered obj+0xE0).
// Remastered's builder 0x1403049E4 makes object i from the map's MSB Object part i (0x14051F7C0(msb, 1, i)) and
// keeps i at obj+0x18 (0x1402F8530), so the remap by MSB order (6.3) names the object a Remastered guest would.
Verdict Translator::type41(Frame& f, bool to_dsr, const char** why) const {
    if (f.data.size() < 8) return drop(why, "type 41 too short");
    const uint32_t n = rd16(f.data, 2), map = rd32(f.data, 4);
    if (f.data.size() != 8 + n * 8) return drop(why, "type 41 size");
    if (!find_remap(map, 1)) return Verdict::Ok;
    std::vector<uint8_t> out(f.data.begin(), f.data.begin() + 8);
    uint16_t kept = 0;
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t packed = rd32(f.data, 8 + i * 8);
        const int j = remap_index(map, 1, static_cast<int>(packed & 0xFFF), to_dsr);
        if (j < 0 || j > 0xFFF) continue;
        const size_t o = out.size();
        out.resize(o + 8);
        wr32(out, o, (packed & ~0xFFFu) | static_cast<uint32_t>(j));
        wr32(out, o + 4, rd32(f.data, 8 + i * 8 + 4));
        ++kept;
    }
    if (!kept) return drop(why, "objects the other game lacks");
    wr16(out, 2, kept);
    f.data.swap(out);
    return Verdict::Ok;
}

// Type 42, floor items (section 3.7): {u16 1, u16 subtype} + payload. Entries: PTDE 0x90 bytes, Remastered 0x9C (the
// first 0x90 in PTDE's layout). Subtype 6 gives items: PTDE {u32 n, 6 x 16 bytes}, Remastered {u32 handle} (the
// client gives itself its own copy's items).
constexpr size_t kEntryFloor = 0x20;  // a floor item entry's floor (floor_item_id), the same offset in both games

Verdict Translator::type42(const Frame& in, Peer& peer, Out& out, bool to_dsr, const char** why) {
    const std::vector<uint8_t>& d = in.data;
    if (d.size() < 4) return drop(why, "type 42 too short");
    const uint16_t sub = rd16(d, 2);
    const size_t ptde_entry = 0x90, dsr_entry = 0x9C;
    switch (sub) {
    case 0:
        if (d.size() != 4) return drop(why, "type 42/0 size");
        out.frames.push_back(in);
        return Verdict::Ok;
    case 1:
    case 2:
    case 5:
        if (d.size() != 8) return drop(why, "type 42 size");
        if (sub == 5 && !to_dsr) peer.pickup = rd32(d, 4);  // our game asks this PTDE host for the entry
        out.frames.push_back(in);
        return Verdict::Ok;
    case 3:
    case 4: {
        const size_t from = 4 + (to_dsr ? ptde_entry : dsr_entry), to = 4 + (to_dsr ? dsr_entry : ptde_entry);
        if (d.size() != from) return drop(why, "type 42 entry size");
        Frame f = make(42, to);
        std::memcpy(f.data.data(), d.data(), 4 + ptde_entry);
        wr32(f.data, 4 + kEntryFloor, floor_item_id(rd32(d, 4 + kEntryFloor), to_dsr));
        const uint32_t handle = rd32(d, 4);
        Entry& e = entries_[handle];
        std::memcpy(e.ptde, d.data() + 4, ptde_entry);
        if (to_dsr) {
            // Remastered's 12 extra bytes (section 3.7): +0x90 the source kind for its play log (-1 a player's drop),
            // +0x94 the dropper's id (0x141C8B038 +0xB0; 0 none), +0x98 the dropper's PlayerGameData +0x11C. Only two
            // things read them: the item-get log record (0x1403FE4FF -> 0x1400F6450) and, for a dropper id that is
            // not ours, the weapon-level pickup rule (0x1403F8F30: a weapon above our PlayerGameData +0x119 tier
            // cannot be picked up). What our game last sent for this handle, else zero: no
            // dropper, so a PTDE player's drop is never held back by a rule PTDE does not have.
            if (e.has_extra) std::memcpy(f.data.data() + 4 + ptde_entry, e.extra, 12);
        } else {
            std::memcpy(e.extra, d.data() + 4 + ptde_entry, 12);
            e.has_extra = true;
        }
        out.frames.push_back(std::move(f));
        return Verdict::Ok;
    }
    case 6:
        if (to_dsr) {
            if (d.size() != 4 + 0x64) return drop(why, "type 42/6 size");
            if (peer.pickup == 0xFFFFFFFFu) return drop(why, "type 42/6 with no pickup asked");
            Frame f = make(42, 8);
            std::memcpy(f.data.data(), d.data(), 4);
            wr32(f.data, 4, peer.pickup);
            peer.pickup = 0xFFFFFFFFu;
            out.frames.push_back(std::move(f));
            return Verdict::Ok;
        } else {
            if (d.size() != 8) return drop(why, "type 42/6 size");
            auto it = entries_.find(rd32(d, 4));
            if (it == entries_.end()) return drop(why, "type 42/6 for an entry never seen");
            Frame f = make(42, 4 + 0x64);
            std::memcpy(f.data.data(), d.data(), 4);
            std::memcpy(f.data.data() + 4, it->second.ptde + 0x2C, 0x64);  // n items, 6 x {id, -1, count, durability}
            if (rd32(f.data, 4) > 6) return drop(why, "type 42/6 item count");
            out.frames.push_back(std::move(f));
            return Verdict::Ok;
        }
    default:
        return drop(why, "type 42 subtype unknown");
    }
}

// Type 47 (section 3.8): {u16 0, u16 kind, u32 payload size, u32 event, u16 slot, u16, payload}; PC at 0x14 (kind 1)
// or 0x18 (kind 2).
Verdict Translator::type47(Frame& f, bool to_dsr, const char** why) const {
    if (f.data.size() < 0x10) return drop(why, "type 47 too short");
    const uint16_t kind = rd16(f.data, 2);
    if (f.data.size() != 0x10 + rd32(f.data, 4)) return drop(why, "type 47 size");
    const size_t pc_at = kind == 1 ? 0x14 : kind == 2 ? 0x18 : 0;
    if (!pc_at || f.data.size() < pc_at + 2) return drop(why, "type 47 kind");
    const int pc = map_pc(rd32(f.data, 8), rd16(f.data, pc_at), to_dsr);
    if (pc < 0 || pc > 0xFFFF) return drop(why, "type 47 event the other game runs differently");
    wr16(f.data, pc_at, static_cast<uint16_t>(pc));
    return Verdict::Ok;
}

// Types 58/59 toward PTDE (section 3.2): 58 = {u32 count, u32 time} announces count entries that follow in 59 chunks
// (u32 SpEffect id << 15 | remaining). Entries with a Remastered-only id are left out, so the 58 waits for its 59s.
Verdict Translator::sp_hold(const Frame& in, Peer& peer, Out& out, const char** why) const {
    auto flush = [&]() {
        Frame f58 = make(58, 8);
        wr32(f58.data, 0, static_cast<uint32_t>(peer.sp_entries.size()));
        wr32(f58.data, 4, peer.sp_time);
        out.frames.push_back(std::move(f58));
        for (size_t i = 0; i < peer.sp_entries.size(); i += 127) {  // chunks of at most 0x1FC bytes
            const size_t n = std::min<size_t>(127, peer.sp_entries.size() - i);
            Frame f59 = make(59, n * 4);
            std::memcpy(f59.data.data(), &peer.sp_entries[i], n * 4);
            out.frames.push_back(std::move(f59));
        }
        peer.sp_holding = false;
        peer.sp_entries.clear();
    };
    if (in.type == 58) {
        if (in.data.size() != 8) return drop(why, "type 58 size");
        if (peer.sp_holding) flush();  // the previous list never completed: send what came
        peer.sp_count = rd32(in.data, 0);
        peer.sp_time = rd32(in.data, 4);
        peer.sp_seen = 0;
        peer.sp_entries.clear();
        peer.sp_holding = true;
        if (peer.sp_count == 0) flush();
        return Verdict::Ok;
    }
    if (in.data.size() % 4) return drop(why, "type 59 size");
    std::vector<uint32_t> kept;
    for (size_t o = 0; o < in.data.size(); o += 4) {
        const uint32_t e = rd32(in.data, o);
        if (speffect_in_ptde(e >> 15)) kept.push_back(e);
    }
    if (!peer.sp_holding) {
        if (kept.empty()) return drop(why, "Remastered-only SpEffects");
        Frame f59 = make(59, kept.size() * 4);
        std::memcpy(f59.data.data(), kept.data(), kept.size() * 4);
        out.frames.push_back(std::move(f59));
        return Verdict::Ok;
    }
    peer.sp_entries.insert(peer.sp_entries.end(), kept.begin(), kept.end());
    peer.sp_seen += static_cast<uint32_t>(in.data.size() / 4);
    if (peer.sp_seen >= peer.sp_count) flush();
    return Verdict::Ok;
}

// Type 14 toward Remastered (section 3.10): the host's "INFE" block, 0x330 bytes in both games: {u32 'INFE', u16 1,
// u16 3 sections, u32 0xC table offset}, then per section {u32 size, u16 index, u16 section, u32 offset} for sections 0
// (0x140), 1 (0x140) and 6 (0x80). Both games write the same, except the index of section 0: PTDE's 0xD388F0 writes
// the same index (0xDDADE0 + 1) into all three entries, Remastered's 0x1404F26E0 writes 0 for section 0. Remastered
// checks the block before it reads it (0x1404F2E60): size, magic, counts, sizes, sections (the tables 0x14136A010 /
// 0x14136A020), offsets, and every entry's index below its section's count ([obj + 0x128 + section * 0x18]). The
// index it writes for section 0 is always 0, and PTDE's there failed that check, so the whole block was refused: a
// Remastered guest of a PTDE host stayed at join step 2 (its move to step 3, 0x50E8F0, waits for a type 14 read whole,
// session-design 13.8; run xplay6, 2026-12-02). PTDE reads section 0 without the index (0xD38076), so the other way
// needs nothing.
namespace {
Verdict infe_to_dsr(Frame& f, const char** why) {
    std::vector<uint8_t>& d = f.data;
    if (d.size() != 0x330 || rd32(d, 0) != 0x45464E49u) return drop(why, "type 14 not the INFE block");
    const uint16_t sections = rd16(d, 6);
    const uint32_t table = rd32(d, 8);
    if (sections > 8 || table + sections * 12u > d.size()) return drop(why, "type 14 section table");
    for (uint32_t i = 0; i < sections; ++i) {
        const size_t e = table + i * 12u;
        if (rd16(d, e + 6) == 0) wr16(d, e + 4, 0);
    }
    return Verdict::Ok;
}
}  // namespace

// ---------------------------------------------------------------- PTDE -> Remastered

Verdict Translator::to_dsr(const Frame& in, Peer& peer, const Local& local, Out& out, const char** why) {
    const std::vector<uint8_t>& d = in.data;
    if (d.size() > kMaxCanonical) return drop(why, "larger than a session frame");
    if (in.type > kHighestPtdeType) return drop(why, "no such PTDE type");
    Frame f = in;
    switch (in.type) {
    case 1: {  // player state: 0x1C / 0x24 -> 0x28 (section 3.1)
        if (d.size() != 0x1C && d.size() != 0x24) return drop(why, "type 1 size");
        f = make(1, 0x28);
        std::memcpy(f.data.data(), d.data(), 0x18);
        // Movement class from PTC's kGait (D37); until the first Info, the walking class.
        f.data[0x18] = static_cast<uint8_t>(peer.gait >= 0 && peer.gait <= 3 ? peer.gait : 1);
        f.data[0x19] = d.size() == 0x24 ? 1 : 0;
        std::memcpy(f.data.data() + 0x1C, d.data() + 0x18, d.size() - 0x18);
        break;
    }
    case 6: {  // player data: 0x110 -> 0x120 (section 3.2)
        if (d.size() != 0x110) return drop(why, "type 6 size");
        // +0 is the sender's player number (its PlayerGameData +8, = PlayerIns +0x410): the slot its type 34 names
        // for its own player. 0 before its game has one; a joiner's may still be its save's until its game takes the
        // host's (the type 5 we saw then wins).
        const uint32_t number = rd32(d, 0);
        if (number > 0 && number <= 0xFFFF && !peer.number_given) peer.number = static_cast<int>(number);
        f = make(6, 0x120);
        std::memcpy(f.data.data(), d.data(), 0x50);
        // Remastered's check 0x506CE0 refuses +0 outside 1..0x7FFE or equal to our own number (PTDE takes any): a
        // joiner's frame can still carry its save's number, the 1 it had as a host, until its game takes the host's.
        // The number our host gave it (type 5) wins, as for type 34; a PTDE host's is 1.
        if (peer.number_given && peer.number > 0) {
            wr32(f.data, 0, static_cast<uint32_t>(peer.number));
        } else if (number == 0 && peer.host) {
            wr32(f.data, 0, 1);
        }
        // D38: PTDE's +0x111/+0x112 (carried by PTC), else ours; +0x54/+0x5C what our game has.
        f.data[0x50] = static_cast<uint8_t>(peer.pgd111 >= 0 ? peer.pgd111 : local.pgd119);
        f.data[0x51] = static_cast<uint8_t>(peer.pgd112 >= 0 ? peer.pgd112 : local.pgd11a);
        f.data[0x52] = d[0x50];
        wr32(f.data, 0x54, local.pgd11c);
        // +0x58 is the sender's server player id (the login reply 0x7FE850 writes it to [0x1C8B038]+0xB0 and
        // PlayerGameData+0x1B8), not a setting: 0x506CE0 refused every frame carrying ours, which this wrote until
        // 2026-12-02 (section 14). A PTDE player has none: 0, an offline game's value.
        wr32(f.data, 0x58, 0);
        f.data[0x5C] = local.b5c;
        name_to_dsr(d, 0x54, f.data, 0x60);  // name: wchar[22] -> wchar[24]
        std::memcpy(f.data.data() + 0x90, d.data() + 0x80, 0x90);
        break;
    }
    case 10: {  // equipment: 0x70 -> 0x6C (section 3.3)
        if (d.size() != 0x70) return drop(why, "type 10 size");
        f = make(10, 0x6C);
        std::memcpy(f.data.data(), d.data(), 0x58);
        std::memcpy(f.data.data() + 0x58, d.data() + 0x5C, 0x14);
        break;
    }
    case 13:
    case 32:
    case 36:
        return drop(why, "no Remastered reader (section 3.11)");
    case 14:
        if (infe_to_dsr(f, why) == Verdict::Drop) return Verdict::Drop;
        break;
    case 18:
        if (d.size() != kHit18Ptde) return drop(why, "type 18 size");
        f = hit18_to_dsr(d);
        break;
    case 34: {  // SpEffect on a character: 12 bytes -> 8 (section 3.5), or 76 for the sender's own player
        if (d.size() != 12) return drop(why, "type 34 size");
        const uint32_t d0 = rd32(d, 0), id = rd32(d, 4) & 0x1FFFF, time = rd32(d, 8) & 0x3FFFFFFF;
        if (d0 & 0x10000) {
            // The sender's number: from its type 6 or the type 5 our host gave it; a host's is 1 (the session's
            // start sets it, party.cpp keep_number), which its type 6 may not have told us yet (run xplay6: every
            // flag-1 entry of the PTDE host was dropped, the number never having been set).
            const int sender = peer.number >= 0 ? peer.number : peer.host ? 1 : -1;
            if (sender < 0) return drop(why, "type 34 on a player before the sender's number is known");
            if (static_cast<int>(d0 & 0xFFFF) != sender) return drop(why, "type 34 on another member's player");
            f = make(76, 8);
            wr32(f.data, 0, id);
            wr32(f.data, 4, time);
            break;
        }
        uint32_t h = d0 & 0xFFFF;
        if (!remap_net(&h, true)) return drop(why, "type 34 on a character Remastered lacks");
        const uint64_t v = (h & 0xFFFFull) | (static_cast<uint64_t>(id) << 17) | (static_cast<uint64_t>(time) << 34);
        f = make(34, 8);
        std::memcpy(f.data.data(), &v, 8);
        break;
    }
    case 35: {  // SpEffect request: 4 -> 0x10 (section 3.6)
        if (d.size() != 4) return drop(why, "type 35 size");
        const uint32_t id = rd32(d, 0);
        f = make(35, 0x10);
        wr32(f.data, 0, id);
        const Sp35From src = sp35_source(id);
        wr32(f.data, 4, static_cast<uint32_t>(src.atk));
        wr32(f.data, 8, static_cast<uint32_t>(src.bullet));
        wr32(f.data, 12, static_cast<uint32_t>(src.slot));
        break;
    }
    case 42:
        return type42(in, peer, out, true, why);
    case 47:
        if (type47(f, true, why) == Verdict::Drop) return Verdict::Drop;
        break;
    case 15:
        if (type15(f, true, why) == Verdict::Drop) return Verdict::Drop;
        break;
    case 40:
        if (type40(f, true, why) == Verdict::Drop) return Verdict::Drop;
        break;
    case 41:
        if (type41(f, true, why) == Verdict::Drop) return Verdict::Drop;
        break;
    case 3:
        if (d.size() != 0x60) return drop(why, "type 3 size");
        if (handles_u32(f, 0, 12, true, why) == Verdict::Drop) return Verdict::Drop;
        break;
    case 4:
        if (d.size() != 0x50) return drop(why, "type 4 size");
        if (handles_u32(f, 0, 8, true, why) == Verdict::Drop) return Verdict::Drop;
        break;
    case 33:
        if (d.size() % 12) return drop(why, "type 33 size");
        if (handles_u32(f, 0, 12, true, why) == Verdict::Drop) return Verdict::Drop;
        break;
    // Three more types with enemy net handles (2026-12-02; same layout in both games, checked in both builders):
    // 19, a guest's damage to a character, guest -> host, 0xC: {u32 net handle (PTDE chr+0x78, Remastered chr+0xDC),
    // s16 damage, s16, s16, u16 0} (PTDE sender 0xD31B80 from the hit handler 0xE80140, Remastered 0x140508170;
    // receiver PTDE 0xE413B0 SetHPs the character the handle names, no ownership test). 39, an enemy's position and
    // states to one member, 0x14: {packed position, its two-word state record, u16 net handle at +0x10} (PTDE
    // 0xE57390, Remastered 0x140351F27 -> buffer 0x141C77580). 50, a character's display groups, 0x24: {u32 net
    // handle, 0x20 bytes of chr+0x264 / Remastered chr+0x334} (ChrIns vt+0x50, PTDE 0xE83BC0, Remastered 0x140320590,
    // EnemyIns's update calls it). Unmapped, in a remapped map they named another enemy or none.
    case 19:
        if (d.size() != 0xC) return drop(why, "type 19 size");
        if (handles_u32(f, 0, 0xC, true, why) == Verdict::Drop) return Verdict::Drop;
        break;
    case 39:
        if (d.size() != 0x14) return drop(why, "type 39 size");
        if (handle_u16(f, 0x10, true, true, why) == Verdict::Drop) return Verdict::Drop;
        break;
    case 50:
        if (d.size() != 0x24) return drop(why, "type 50 size");
        if (handles_u32(f, 0, 0x24, true, why) == Verdict::Drop) return Verdict::Drop;
        break;
    case 11:
        if (handle_u16(f, 2, true, true, why) == Verdict::Drop) return Verdict::Drop;
        break;
    // 16, a throw (backstab, riposte, grab; not a bullet), 0x2C: {packed position of the thrower, packed position of
    // the thrown, u16 net handle of the thrown, u16 of the thrower, u32 ThrowParam id, u8 the thrown is dead}
    // (2026-12-03: PTDE sender 0xE0D4D0 from the throw manager [0x137D69C] (0xE0D5A0), reader 0xE0D09F; Remastered
    // reader 0x1403A93D5, the id to 0x140537460 at 0x1403A95C9). Both games have the same 195 ThrowParam rows with
    // the same data, so the id passes; the two handles are remapped.
    case 16:
        if (d.size() != 0x2C) return drop(why, "type 16 size");
        if (handle_u16(f, 0x20, true, true, why) == Verdict::Drop ||
            handle_u16(f, 0x22, true, true, why) == Verdict::Drop) {
            return Verdict::Drop;
        }
        break;
    case 17:
    case 46:
        if (handle_u16(f, 0, true, true, why) == Verdict::Drop) return Verdict::Drop;
        break;
    // 54, the end of a throw, 4 bytes: {u16 net handle of the other character of the throw (0xFFFF none), u16 of the
    // character} (PTDE 0xE0D380, Remastered 0x1403A8B00, 2026-12-04). Until now only the first was remapped.
    case 54:
        if (d.size() != 4) return drop(why, "type 54 size");
        if (handle_u16(f, 2, true, true, why) == Verdict::Drop || handle_u16(f, 0, true, false, why) == Verdict::Drop) {
            return Verdict::Drop;
        }
        break;
    case 20:
    case 21:
        if (control_list(f, true, why) == Verdict::Drop) return Verdict::Drop;
        break;
    case 48:
    case 49:
        if (npc_summon(f, true, why) == Verdict::Drop) return Verdict::Drop;
        break;
    case 53:
        if (type53(f, true, why) == Verdict::Drop) return Verdict::Drop;
        break;
    default:
        break;
    }
    out.frames.push_back(std::move(f));
    // A PTDE host never sends 68; a Remastered joiner may wait for it: an empty one right after the host's 5, the
    // native order (section 4.1). 68 is the host's play-session id (GameDataMan+0xC0, "%04d%02d%02d%02d%02d%02d%010d",
    // 0x1407F8600) that only Remastered's play log reads (0x140124040); empty is the value a game has before any host
    // set one (0x1407F81E0 clears it on leaving), and 0x1401823F0 accepts it.
    if (in.type == 5 && peer.host && !peer.sent_68) {
        out.frames.push_back(make(68, 0x19));
        peer.sent_68 = true;
    }
    return Verdict::Ok;
}

// ---------------------------------------------------------------- Remastered -> PTDE

Verdict Translator::to_ptde(const Frame& in, Peer& peer, const Local& local, Out& out, const char** why) {
    const std::vector<uint8_t>& d = in.data;
    if (d.size() > kMaxCanonical) return drop(why, "larger than a session frame");
    Frame f = in;
    switch (in.type) {
    case 1: {  // 0x28 -> 0x1C / 0x24
        if (d.size() != 0x28) return drop(why, "type 1 size");
        const bool lock = d[0x19] != 0;
        f = make(1, lock ? 0x24 : 0x1C);
        std::memcpy(f.data.data(), d.data(), 0x18);
        std::memcpy(f.data.data() + 0x18, d.data() + 0x1C, lock ? 12 : 4);
        break;
    }
    case 6: {  // 0x120 -> 0x110
        if (d.size() != 0x120) return drop(why, "type 6 size");
        f = make(6, 0x110);
        std::memcpy(f.data.data(), d.data(), 0x50);
        f.data[0x50] = d[0x52];
        std::memcpy(f.data.data() + 0x54, d.data() + 0x60, 0x2A);  // 21 characters, then the NUL
        std::memcpy(f.data.data() + 0x80, d.data() + 0x90, 0x90);
        break;
    }
    case 10: {  // 0x6C -> 0x70
        if (d.size() != 0x6C) return drop(why, "type 10 size");
        f = make(10, 0x70);
        std::memcpy(f.data.data(), d.data(), 0x58);
        std::memcpy(f.data.data() + 0x5C, d.data() + 0x58, 0x14);
        break;
    }
    case 13:
    case 32:
    case 36:
        return drop(why, "no Remastered sender (section 3.11)");
    case 18:
        if (d.size() != kHit18Dsr) return drop(why, "type 18 size");
        f = hit18_to_ptde(d);
        break;
    case 5:  // our host gives this PTDE joiner its player number (section 6.4): the one its type 34 will name
        if (d.size() == 4 && rd32(d, 0) > 0 && rd32(d, 0) <= 0xFFFF) {
            peer.number = static_cast<int>(rd32(d, 0));
            peer.number_given = true;
        }
        break;
    case 34: {  // 8 -> 12
        if (d.size() != 8) return drop(why, "type 34 size");
        uint64_t v = 0;
        std::memcpy(&v, d.data(), 8);
        if ((v >> 16) & 1) return drop(why, "type 34 player flag (Remastered uses 76)");
        const uint32_t id = static_cast<uint32_t>((v >> 17) & 0x1FFFF);
        if (!speffect_in_ptde(id)) return drop(why, "Remastered-only SpEffect");
        uint32_t h = static_cast<uint32_t>(v & 0xFFFF);
        if (!remap_net(&h, false)) return drop(why, "type 34 on a character PTDE lacks");
        f = make(34, 12);
        wr32(f.data, 0, h & 0xFFFF);
        wr32(f.data, 4, id);
        wr32(f.data, 8, static_cast<uint32_t>(v >> 34) & 0x3FFFFFFF);
        break;
    }
    case 76: {  // SpEffect on our own player -> 34 with the player flag and our number
        if (d.size() != 8) return drop(why, "type 76 size");
        const uint32_t id = rd32(d, 0);
        if (!speffect_in_ptde(id)) return drop(why, "Remastered-only SpEffect");
        if (local.number < 0 || local.number > 0xFFFF) return drop(why, "type 76 before our player number is known");
        f = make(34, 12);
        wr32(f.data, 0, 0x10000u | static_cast<uint32_t>(local.number));
        wr32(f.data, 4, id & 0x1FFFF);
        wr32(f.data, 8, rd32(d, 4) & 0x3FFFFFFF);
        break;
    }
    case 35: {  // 0x10 -> 4
        if (d.size() != 0x10) return drop(why, "type 35 size");
        if (!speffect_in_ptde(rd32(d, 0))) return drop(why, "Remastered-only SpEffect");
        f = make(35, 4);
        std::memcpy(f.data.data(), d.data(), 4);
        break;
    }
    // 12, a Lua event run in every game (LuaCallStart and the like), 0x14: {kind, event, param, value, the sender's
    // player number}. PTDE's sender 0xD66130 writes its number (PlayerGameData+8) last, and its receiver 0xD65CA0 runs
    // the event for the player of that number (0xD3F510). Remastered's sender 0x140506E20 writes -1 there, and its
    // receiver 0x140506E70 takes the sender's character (+0x570) instead. With -1, a PTDE game ran a Remastered
    // player's events for nobody: the summon arrival (global_event.lua SummonMotion_wait: 6951, which fades the
    // character in) never played on the copy of a Remastered phantom. The game makes such a copy hidden (0xEE2B10:
    // chr types 1, 2 and 12 lose chr+0x1FE bit 7), so a Remastered invader showed only its health bar (xplay21m,
    // 2026-12-03). Toward PTDE our number goes there; toward Remastered nothing changes (it is not read).
    case 12:
        if (d.size() != 0x14) return drop(why, "type 12 size");
        if (local.number > 0 && local.number <= 0xFFFF) wr32(f.data, 0x10, static_cast<uint32_t>(local.number));
        break;
    case 75: {  // a joiner's list check: a PTDE member never answers, so answer for it: "not in my list" (4.1)
        Frame a = make(74, 8);
        out.replies.push_back(std::move(a));
        return Verdict::Ok;
    }
    case 42:
        return type42(in, peer, out, false, why);
    case 47:
        if (type47(f, false, why) == Verdict::Drop) return Verdict::Drop;
        break;
    case 15:
        if (type15(f, false, why) == Verdict::Drop) return Verdict::Drop;
        break;
    case 40:
        if (type40(f, false, why) == Verdict::Drop) return Verdict::Drop;
        break;
    case 41:
        if (type41(f, false, why) == Verdict::Drop) return Verdict::Drop;
        break;
    case 58:
    case 59:
        return sp_hold(in, peer, out, why);
    case 3:
        if (d.size() != 0x60) return drop(why, "type 3 size");
        if (handles_u32(f, 0, 12, false, why) == Verdict::Drop) return Verdict::Drop;
        break;
    case 4:
        if (d.size() != 0x50) return drop(why, "type 4 size");
        if (handles_u32(f, 0, 8, false, why) == Verdict::Drop) return Verdict::Drop;
        break;
    case 33:
        if (d.size() % 12) return drop(why, "type 33 size");
        if (handles_u32(f, 0, 12, false, why) == Verdict::Drop) return Verdict::Drop;
        break;
    case 19:
        if (d.size() != 0xC) return drop(why, "type 19 size");
        if (handles_u32(f, 0, 0xC, false, why) == Verdict::Drop) return Verdict::Drop;
        break;
    case 39:
        if (d.size() != 0x14) return drop(why, "type 39 size");
        if (handle_u16(f, 0x10, false, true, why) == Verdict::Drop) return Verdict::Drop;
        break;
    case 50:
        if (d.size() != 0x24) return drop(why, "type 50 size");
        if (handles_u32(f, 0, 0x24, false, why) == Verdict::Drop) return Verdict::Drop;
        break;
    case 11:
        if (handle_u16(f, 2, false, true, why) == Verdict::Drop) return Verdict::Drop;
        break;
    case 16:  // a throw (to_dsr above): the ThrowParam id passes
        if (d.size() != 0x2C) return drop(why, "type 16 size");
        if (handle_u16(f, 0x20, false, true, why) == Verdict::Drop ||
            handle_u16(f, 0x22, false, true, why) == Verdict::Drop) {
            return Verdict::Drop;
        }
        break;
    case 17:
    case 46:
        if (handle_u16(f, 0, false, true, why) == Verdict::Drop) return Verdict::Drop;
        break;
    case 54:  // the end of a throw (to_dsr above)
        if (d.size() != 4) return drop(why, "type 54 size");
        if (handle_u16(f, 2, false, true, why) == Verdict::Drop ||
            handle_u16(f, 0, false, false, why) == Verdict::Drop) {
            return Verdict::Drop;
        }
        break;
    case 20:
    case 21:
        if (control_list(f, false, why) == Verdict::Drop) return Verdict::Drop;
        break;
    case 48:
    case 49:
        if (npc_summon(f, false, why) == Verdict::Drop) return Verdict::Drop;
        break;
    case 53:
        if (type53(f, false, why) == Verdict::Drop) return Verdict::Drop;
        break;
    default:
        if (in.type > kHighestPtdeType) return drop(why, "Remastered-only type (section 4)");
        break;
    }
    out.frames.push_back(std::move(f));
    return Verdict::Ok;
}

// ---------------------------------------------------------------- PTC's own messages (section 8)
// Each game names an enemy by its net handle (block << 11 | place in the block) and a floor by its map and its place
// among that map's collisions; in the maps of section 6.2 / 6.5 the places differ between the games. PTC's messages
// that carry them are rewritten here for a PTDE player, on the way out and on the way in (crossplay::ptc_message, from
// session.cpp's sends and on_message); between players of one game nothing changes. Entity ids, event flags, item and
// bonfire ids, talk ids and map ids are the same in both games and pass (section 8's table).

namespace {

constexpr size_t kPtcHead = sizeof(protocol::Header);
// kNear: Header, u16 n, n x u16 net handle (session.cpp send_near).
constexpr size_t kNearCount = kPtcHead;
constexpr size_t kNearEntries = kPtcHead + 2;
// kHurtList: Header, {u32 'HURT', u32 n}, n x {u32 net handle, i32 HP, i32 max HP} (deadlist.cpp build_hurt).
constexpr uint32_t kHurtMagic = 0x54525548;
constexpr size_t kHurtCount = kPtcHead + 4;
constexpr size_t kHurtEntries = kPtcHead + 8;
constexpr size_t kHurtStride = 12;
// kDeadList: Header, then the game's "CHR " list (deadlist.cpp build, the same list as type 15's second block).
// kNpcPhantoms / kNpcSummons: NpcPhantomsMsg, a character handle at +4 of each entry.
constexpr size_t kNpcCount = offsetof(protocol::NpcPhantomsMsg, count);
constexpr size_t kNpcEntries = offsetof(protocol::NpcPhantomsMsg, p);
constexpr size_t kNpcStride = (sizeof(protocol::NpcPhantomsMsg) - kNpcEntries) / protocol::kNpcPhantomsMax;
constexpr size_t kNpcHandle = 4;
static_assert(kNpcStride == 20, "NpcPhantomsMsg entry: entity, handle, kind, f1, f2");
// kEventLead: EventLeadMsg.handle, a net handle.
constexpr size_t kLeadHandle = offsetof(protocol::EventLeadMsg, handle);
// kBulletAim: Header, aimsync::Aim (packed): the target's net handle when kind is 1, the caster's when caster is 1.
constexpr size_t kAimKind = kPtcHead + offsetof(aimsync::Aim, kind);
constexpr size_t kAimNet = kPtcHead + offsetof(aimsync::Aim, net);
constexpr size_t kAimCaster = kPtcHead + offsetof(aimsync::Aim, caster);
constexpr size_t kAimCasterNet = kPtcHead + offsetof(aimsync::Aim, caster_net);
static_assert(sizeof(aimsync::Aim) == protocol::kAimBytes, "aimsync::Aim is part of the wire format");
// kAnimDone: AnimDoneMsg.entity; kEventLead: EventLeadMsg.entity.
constexpr size_t kAnimDoneEntity = offsetof(protocol::AnimDoneMsg, entity);
constexpr size_t kLeadEntity = offsetof(protocol::EventLeadMsg, entity);
// kBulletAim's bullet: its BulletParam id.
constexpr size_t kAimParam = kPtcHead + offsetof(aimsync::Aim, param);
// kItemDrop: ItemDropMsg.entry, PTDE's floor item entry; its floor at +0x20 (floor_item_id).
constexpr size_t kDropFloor = offsetof(protocol::ItemDropMsg, entry) + kEntryFloor;
// kInfo (InfoMore5) and kSign (SignFloorMsg, tagged): a floor {i32 map, i32 index}, -1 none.
constexpr size_t kInfoFloor = offsetof(protocol::InfoMore5, floor_map);
constexpr size_t kSignFloor = offsetof(protocol::SignFloorMsg, floor_map);
constexpr size_t kSignTag = offsetof(protocol::SignFloorMsg, tag);
static_assert(offsetof(protocol::InfoMore5, floor_index) == kInfoFloor + 4, "kInfo floor: map, index");
static_assert(offsetof(protocol::SignFloorMsg, floor_index) == kSignFloor + 4, "kSign floor: map, index");

// A bonfire PTC names by its warp id (the bonfire's character entity + 2000): kWelcome (where a joiner stands and its
// respawn), kState (the host's last bonfire), kHomeward (where the guests go) and kCutFollow (the respawn a cutscene
// set); or by its warp point (the bonfire's Player part, its object - 980, WarpNextStage_Bonfire's argument):
// kBonfireWarp (where the guests go) and kTravel (where a guest asks the host to take everyone). Remastered registers
// one bonfire PTDE's maps lack (2026-12-04, every map's event 0 compared: 2009[03] RegisterBonfire): the Catacombs'
// third, warp id 1302962, warp point 1300982 (object o0200_0003 1301962, character c1000_0003 1300962, Player part
// c0000_0003 1300982 at (21.6, -157.3, 252.7), flag 11300976; the warp list's 21st entry {220, 1301962, 2020}). A
// PTDE game told either loads m13_00 and finds no such spot: the map's default start, a fall to death. Both pass to
// PTDE as they are: the PTDE build gives its game ids of its own and stands its player at that Player part's place
// (src/coop/crossplay.h stand_in; the user, 2026-12-04: PTDE players are brought along and dropped where the host
// is), for a join, an invader's arrival, a followed warp, Homeward, a cutscene and the respawns after them. A
// Remastered guest's kTravel there reaches a PTDE host as 1300982, which its warp list lacks: refused
// (kTravelNotThere). kState's is named as the Catacombs' first (1302960, 67 m off): a PTDE game keeps the host's last
// bonfire and reads it nowhere.
constexpr size_t kStateBonfire = offsetof(protocol::StateMsg, bonfire);
// kHostWorld.warps, bit i: the host has rested at the warp list's i-th bonfire. Remastered's list has 21 entries, the
// last its own bonfire; PTDE's has the first 20, the same. Bit 20 is cleared toward PTDE (it reads only bits 0-19).
constexpr size_t kHostWarps = offsetof(protocol::HostWorldMsg, warps);
constexpr uint32_t kPtdeWarps = (1u << 20) - 1;
struct BonfireStandIn {
    int32_t dsr, ptde;
};
constexpr BonfireStandIn kDsrOnlyBonfire[] = {{1302962, 1302960}};
// The bonfires' kindling and lights name a bonfire by its object entity (the warp id - 1000; world.cpp's table, the
// game's Util_RequestLevelUpFirst / Util_RequestLevelUp): kBonfireLit and kBonfireKindle (BonfireMsg), and kBonfires,
// the host's table as BonfirePoints records, the object first. Remastered's own bonfire is object 1301962. Toward
// PTDE it is left out (2026-12-04): a PTDE guest's game made a table entry for every bonfire of the host's table it
// lacked (world.cpp mirror_host_bonfires, 0xBD8AA0), an entry no bonfire of its maps ever reads, and it stayed in
// the table (its points set back to none at home); a light or a Kindle of it matched no bonfire there (each
// bonfire's update compares the request with its own id). The stand-in above is a place to stand, not a bonfire's
// points.
constexpr size_t kLitBonfire = offsetof(protocol::BonfireMsg, bonfire);
static_assert(protocol::kBonfirePointsBytes == 12, "kBonfires: i32 object, i16 a, i16 b, u8 level, u8 pad[3]");

// A floor {map, place among the map's collisions} at `at`: the other game's place, or none (-1, -1) when it lacks
// that collision.
void floor_remap(std::vector<uint8_t>& m, size_t at, bool to_dsr) {
    const uint32_t map = rd32(m, at);
    const int index = static_cast<int>(rd32(m, at + 4));
    if (map == 0xFFFFFFFFu || index < 0) return;
    const int j = Translator::remap_index(map, 2, index, to_dsr);
    if (j == index) return;
    wr32(m, at, j < 0 ? 0xFFFFFFFFu : map);
    wr32(m, at + 4, j < 0 ? 0xFFFFFFFFu : static_cast<uint32_t>(j));
}

}  // namespace

bool Translator::ptc_remaps(uint8_t type) {
    switch (type) {
    case protocol::kInfo:
    case protocol::kDeadList:
    case protocol::kNpcPhantoms:
    case protocol::kHurtList:
    case protocol::kEventLead:
    case protocol::kNpcSummons:
    case protocol::kSign:
    case protocol::kNear:
    case protocol::kBulletAim:
    case protocol::kAnimDone:
    case protocol::kItemDrop:
    case protocol::kState:
    case protocol::kHostWorld:
    case protocol::kBonfireLit:
    case protocol::kBonfireKindle:
    case protocol::kBonfires:
        return true;
    default:
        return false;
    }
}

int32_t Translator::ptde_bonfire(int32_t bonfire) {
    for (const BonfireStandIn& b : kDsrOnlyBonfire) {
        if (b.dsr == bonfire) return b.ptde;
    }
    return bonfire;
}

Verdict Translator::ptc_message(std::vector<uint8_t>& m, bool to_dsr, const char** why, int* left_out) const {
    if (left_out) *left_out = 0;
    if (m.size() < kPtcHead) return drop(why, "PTC message too short");
    // A list of `n` entries from `first`, `stride` bytes each, its net handle (`wide`: u32, else u16) at the start of
    // each: remapped in place; an entry whose enemy the other game lacks is taken out (the bytes after it move up).
    auto list = [&](size_t first, uint32_t n, size_t stride, bool wide) -> uint32_t {
        uint32_t kept = 0;
        for (uint32_t i = 0; i < n; ++i) {
            const size_t at = first + static_cast<size_t>(kept) * stride;
            uint32_t h = wide ? rd32(m, at) : rd16(m, at);
            if (!remap_net(&h, to_dsr)) {
                const auto from = m.begin() + static_cast<std::ptrdiff_t>(at);
                m.erase(from, from + static_cast<std::ptrdiff_t>(stride));
                if (left_out) ++*left_out;
                continue;
            }
            if (wide) {
                wr32(m, at, h);
            } else {
                wr16(m, at, static_cast<uint16_t>(h));
            }
            ++kept;
        }
        return kept;
    };
    switch (m[offsetof(protocol::Header, type)]) {
    case protocol::kNear: {
        if (m.size() < kNearEntries) return drop(why, "kNear too short");
        const uint32_t n = rd16(m, kNearCount);
        if (m.size() < kNearEntries + n * 2ull) return drop(why, "kNear shorter than its count");
        wr16(m, kNearCount, static_cast<uint16_t>(list(kNearEntries, n, 2, false)));
        break;
    }
    case protocol::kHurtList: {
        if (m.size() < kHurtEntries || rd32(m, kPtcHead) != kHurtMagic) return drop(why, "kHurtList does not read");
        const uint32_t n = rd32(m, kHurtCount);
        if (n > 4096 || m.size() < kHurtEntries + n * static_cast<size_t>(kHurtStride)) {
            return drop(why, "kHurtList shorter than its count");
        }
        wr32(m, kHurtCount, list(kHurtEntries, n, kHurtStride, true));
        break;
    }
    case protocol::kEventLead: {
        if (m.size() < kLeadHandle + 4) return drop(why, "kEventLead too short");
        uint32_t h = rd32(m, kLeadHandle);
        if (!remap_net(&h, to_dsr)) return drop(why, "kEventLead: a character the other game lacks");
        if (!to_dsr && m.size() >= kLeadEntity + 4 && !entity_in_ptde(static_cast<int32_t>(rd32(m, kLeadEntity)))) {
            return drop(why, "kEventLead: a character PTDE lacks");
        }
        wr32(m, kLeadHandle, h);
        break;
    }
    case protocol::kAnimDone:
        // Its animation id passes as it is: no receiver plays it (a game's events only wait for one they play).
        if (!to_dsr && m.size() >= kAnimDoneEntity + 4 &&
            !entity_in_ptde(static_cast<int32_t>(rd32(m, kAnimDoneEntity)))) {
            return drop(why, "kAnimDone: a character PTDE lacks");
        }
        break;
    case protocol::kItemDrop:
        if (m.size() >= kDropFloor + 4) wr32(m, kDropFloor, floor_item_id(rd32(m, kDropFloor), to_dsr));
        break;
    case protocol::kBulletAim: {
        // Its copy is of a bullet the other game has only with both characters, so the two handles are remapped. Its
        // bullet is the BulletParam id at Aim +0 (both builds read it from the bullet, PTDE +0x84, Remastered +0x94,
        // and match a copy by it): the same ids in both games but Remastered's 10099 (section 9), which has no copy
        // in PTDE to match. No game packet carries a bullet id (type 16 is a throw).
        if (m.size() >= kAimParam + 4) {
            const int32_t param = static_cast<int32_t>(rd32(m, kAimParam));
            if (param >= 0 && (to_dsr ? !bullet_in_dsr(static_cast<uint32_t>(param))
                                      : !bullet_in_ptde(static_cast<uint32_t>(param)))) {
                return drop(why, "kBulletAim: a bullet the other game lacks");
            }
        }
        if (m.size() >= kAimNet + 2 && m[kAimKind] == 1) {
            uint32_t h = rd16(m, kAimNet);
            if (!remap_net(&h, to_dsr)) return drop(why, "kBulletAim: a target the other game lacks");
            wr16(m, kAimNet, static_cast<uint16_t>(h));
        }
        if (m.size() >= kAimCasterNet + 2 && m[kAimCaster] == 1) {
            uint32_t h = rd16(m, kAimCasterNet);
            if (!remap_net(&h, to_dsr)) return drop(why, "kBulletAim: a caster the other game lacks");
            wr16(m, kAimCasterNet, static_cast<uint16_t>(h));
        }
        break;
    }
    case protocol::kNpcPhantoms:
    case protocol::kNpcSummons: {
        // Fixed size: the kept entries first, then zeros as the sender leaves its unused ones.
        if (m.size() <= kNpcCount) return drop(why, "NPC phantom list too short");
        const size_t room = m.size() > kNpcEntries ? (m.size() - kNpcEntries) / kNpcStride : 0;
        const uint32_t n = std::min<uint32_t>(
            {m[kNpcCount], static_cast<uint32_t>(protocol::kNpcPhantomsMax), static_cast<uint32_t>(room)});
        uint32_t kept = 0;
        for (uint32_t i = 0; i < n; ++i) {
            const size_t at = kNpcEntries + i * kNpcStride;
            uint32_t h = rd32(m, at + kNpcHandle);
            if (!remap_chr(&h, to_dsr) || (!to_dsr && !entity_in_ptde(static_cast<int32_t>(rd32(m, at))))) {
                if (left_out) ++*left_out;
                continue;
            }
            wr32(m, at + kNpcHandle, h);
            if (kept != i) std::memcpy(m.data() + kNpcEntries + kept * kNpcStride, m.data() + at, kNpcStride);
            ++kept;
        }
        if (kept != n) {
            std::fill(m.begin() + static_cast<std::ptrdiff_t>(kNpcEntries + kept * kNpcStride),
                      m.begin() + static_cast<std::ptrdiff_t>(kNpcEntries + n * kNpcStride), uint8_t{0});
            m[kNpcCount] = static_cast<uint8_t>(kept);
        }
        break;
    }
    case protocol::kDeadList: {
        uint64_t magic = 0;
        if (m.size() < kPtcHead + 8 + 12) return drop(why, "kDeadList too short");
        std::memcpy(&magic, m.data() + kPtcHead, 8);
        if (magic != kChrSetsMagic) return drop(why, "kDeadList not a CHR list");
        std::vector<uint8_t> out(m.begin(), m.begin() + kPtcHead + 8);
        const int bad = convert_sets(m, kPtcHead + 8, m.size(), 0, to_dsr, out);
        if (bad) return drop(why, bad == 1 ? "kDeadList entry" : "kDeadList list end");
        m.swap(out);
        break;
    }
    case protocol::kInfo:
        if (m.size() >= kInfoFloor + 8) floor_remap(m, kInfoFloor, to_dsr);
        break;
    case protocol::kState:
        if (!to_dsr && m.size() >= kStateBonfire + 4) {
            wr32(m, kStateBonfire, static_cast<uint32_t>(ptde_bonfire(static_cast<int32_t>(rd32(m, kStateBonfire)))));
        }
        break;
    case protocol::kHostWorld:
        if (!to_dsr && m.size() >= kHostWarps + 4) wr32(m, kHostWarps, rd32(m, kHostWarps) & kPtdeWarps);
        break;
    case protocol::kBonfireLit:
    case protocol::kBonfireKindle:
        if (!to_dsr && m.size() >= kLitBonfire + 4 && !entity_in_ptde(static_cast<int32_t>(rd32(m, kLitBonfire)))) {
            return drop(why, "a bonfire PTDE lacks");
        }
        break;
    case protocol::kBonfires:
        // Whole records after the header; a record of a bonfire PTDE lacks is taken out (the rest move up).
        for (size_t at = kPtcHead; !to_dsr && at + protocol::kBonfirePointsBytes <= m.size();) {
            if (entity_in_ptde(static_cast<int32_t>(rd32(m, at)))) {
                at += protocol::kBonfirePointsBytes;
                continue;
            }
            const auto from = m.begin() + static_cast<std::ptrdiff_t>(at);
            m.erase(from, from + static_cast<std::ptrdiff_t>(protocol::kBonfirePointsBytes));
            if (left_out) ++*left_out;
        }
        break;
    case protocol::kSign:
        if (m.size() >= sizeof(protocol::SignFloorMsg) && rd32(m, kSignTag) == protocol::kSignFloorTag) {
            floor_remap(m, kSignFloor, to_dsr);
        }
        break;
    default:
        break;
    }
    return Verdict::Ok;
}

// ---------------------------------------------------------------- drop counts

namespace {
std::mutex g_drop_lock;
std::vector<DropCount> g_drops;
}  // namespace

void note_drop(bool to_ptde, uint32_t type, const char* why) {
    std::lock_guard<std::mutex> lock(g_drop_lock);
    const std::string w = why ? why : "?";
    for (DropCount& c : g_drops) {
        if (c.to_ptde == to_ptde && c.type == type && c.why == w) {
            ++c.count;
            return;
        }
    }
    g_drops.push_back({to_ptde, type, w, 1});
}

std::vector<DropCount> drop_counts() {
    std::lock_guard<std::mutex> lock(g_drop_lock);
    return g_drops;
}

}  // namespace coop::crossplay


// ---------------------------------------------------------------- runtime (the dll only)
#ifndef CROSSPLAY_OFFLINE
#include "game.h"
#include "hook.h"
#include "log.h"
#include "party.h"
#include "rules.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <deque>
#include <set>

namespace coop::crossplay {

namespace {

std::mutex g_lock;  // everything below
FrameSender g_sender = nullptr;
std::map<uint64_t, Peer> g_peers;  // the PTDE peers of our session (Hello game 0 from a protocol-10 build)
// PTDE peers that left (peer_gone), until they come again: our game's last frames for one, sent in the frame it left,
// reach from_game after it, and are counted apart (xplay14: every "to a peer not known as PTDE" was one such).
std::set<uint64_t> g_gone;
uint64_t g_ptde_host = 0;
struct Pending {
    uint64_t from;
    std::vector<uint8_t> frame;
};
std::deque<Pending> g_in;
constexpr size_t kMaxQueued = 4096;
// Our game's world for the place remaps: every block of WorldRes's list by its index, loaded or not (a hurt list
// that comes during our death names enemies of a block our reload has not brought back yet).
World game_world() {
    World w;
    w.map_of_block = [](int block) { return rules::block_map_id(block); };
    return w;
}
Translator g_xlate{game_world()};
// Drop counts of PTC's own messages (ptc_message) are kept apart from the game frames' by this bit on the type.
constexpr uint32_t kPtcDropType = 0x100;
ULONGLONG g_last_report = 0;
uint64_t g_reported_total = 0;
// The join's own types (5 player number, 14 INFE block, 23 warp target, 51, 68): logged once per peer and direction,
// with what became of them, for the join's runs (xplay6 stalled at the guest's step 2 with nothing to show which came).
std::set<std::pair<uint64_t, uint32_t>> g_join_told;  // (peer, type | 0x100 toward PTDE)

bool join_type(uint32_t type) { return type == 5 || type == 14 || type == 23 || type == 51 || type == 68; }

void tell_join(uint64_t peer, uint32_t type, bool to_ptde, size_t size, const char* what) {
    if (!join_type(type) || !g_join_told.insert({peer, type | (to_ptde ? 0x100u : 0u)}).second) return;
    LOG_INFO("[coop] Cross-play: type %u (%zu bytes) %s PTDE %016llx: %s", type, size, to_ptde ? "to" : "from",
             static_cast<unsigned long long>(peer), what);
}

// PlayerGameData (GameDataMan+0x10) fields for the Remastered-only parts of type 6 and for type 76 (section 3.2).
constexpr uintptr_t kPgdNumber = 0x10;   // PTDE 0x8
constexpr uintptr_t kPgd119 = 0x119;     // PTDE 0x111
constexpr uintptr_t kPgd11A = 0x11A;     // PTDE 0x112
constexpr uintptr_t kPgd11C = 0x11C;     // no PTDE twin (type 6 +0x54, sender 0x505360)
constexpr uintptr_t kType6ByteVar = 0x1C8B038;  // no PTDE twin: [var]+0xB4 is type 6 +0x5C (0x505360)
constexpr uintptr_t kType6Byte = 0xB4;

Local local_values() {
    Local l;
    const uintptr_t pgd = game::player_game_data();
    if (pgd) {
        uint32_t n = 0;
        if (read32(pgd + kPgdNumber, &n)) l.number = static_cast<int>(n);
        read8(pgd + kPgd119, &l.pgd119);
        read8(pgd + kPgd11A, &l.pgd11a);
        read32(pgd + kPgd11C, &l.pgd11c);
    }
    uintptr_t obj = 0;
    if (read_ptr(va(kType6ByteVar), &obj) && obj) read8(obj + kType6Byte, &l.b5c);
    return l;
}

bool parse(const uint8_t* p, uint32_t n, Frame* f) {
    if (!p || n < 8) return false;
    uint32_t type = 0, size = 0;
    std::memcpy(&type, p, 4);
    std::memcpy(&size, p + 4, 4);
    if (size + 8 != n || size > 0x7F8) return false;
    f->type = type;
    f->data.assign(p + 8, p + n);
    return true;
}

std::vector<uint8_t> pack(const Frame& f) {
    std::vector<uint8_t> b(8 + f.data.size());
    const uint32_t size = static_cast<uint32_t>(f.data.size());
    std::memcpy(b.data(), &f.type, 4);
    std::memcpy(b.data() + 4, &size, 4);
    if (size) std::memcpy(b.data() + 8, f.data.data(), size);
    return b;
}

}  // namespace

void set_frame_sender(FrameSender fn) {
    std::lock_guard<std::mutex> lock(g_lock);
    g_sender = fn;
}

void peer_game(uint64_t peer, uint8_t game) {
    std::lock_guard<std::mutex> lock(g_lock);
    if (game == protocol::kGamePtde) {
        // Told once while the peer is ours: each answer to our knock names the host's game again (every 0.75 s while
        // it is busy).
        const auto [it, added] = g_peers.try_emplace(peer);
        it->second.host = peer == g_ptde_host;
        g_gone.erase(peer);
        if (added) {
            LOG_INFO("[coop] Cross-play: %016llx runs PTDE; its game frames are translated here",
                     static_cast<unsigned long long>(peer));
            // The blocks whose places are numbered apart, as our world indexes them (net handles carry the index;
            // section 6.2 takes it to be the same in both games: a runtime check).
            std::string blocks;
            for (int b = 0; b < 32; ++b) {
                const uint32_t map = rules::block_map_id(b);
                if (!map || (!find_remap(map, 0) && !find_remap(map, 1) && !find_remap(map, 2))) continue;
                char one[24];
                std::snprintf(one, sizeof(one), "%s%d = m%02u_%02u", blocks.empty() ? "" : ", ", b, map >> 24,
                              (map >> 16) & 0xFF);
                blocks += one;
            }
            LOG_INFO("[coop] Cross-play: places renumbered for PTDE in map index %s",
                     blocks.empty() ? "none (no world read)" : blocks.c_str());
        }
    } else {
        g_peers.erase(peer);
    }
}

void peer_gone(uint64_t peer) {
    std::lock_guard<std::mutex> lock(g_lock);
    if (g_peers.erase(peer)) {
        if (g_gone.size() >= 64) g_gone.clear();
        g_gone.insert(peer);
    }
    if (g_ptde_host == peer) g_ptde_host = 0;
    for (auto it = g_join_told.begin(); it != g_join_told.end();) it = it->first == peer ? g_join_told.erase(it) : ++it;
    for (auto it = g_in.begin(); it != g_in.end();) it = it->from == peer ? g_in.erase(it) : it + 1;
}

void set_ptde_host(uint64_t peer) {
    std::lock_guard<std::mutex> lock(g_lock);
    if (g_ptde_host != peer) {
        for (auto& [id, p] : g_peers) {
            p.host = id == peer;
            p.sent_68 = false;
        }
    }
    g_ptde_host = peer;
}

void peer_gait(uint64_t peer, int gait) {
    std::lock_guard<std::mutex> lock(g_lock);
    auto it = g_peers.find(peer);
    if (it != g_peers.end()) it->second.gait = gait;
}

void peer_pgd(uint64_t peer, uint8_t b111, uint8_t b112) {
    std::lock_guard<std::mutex> lock(g_lock);
    auto it = g_peers.find(peer);
    if (it == g_peers.end()) return;
    it->second.pgd111 = b111;
    it->second.pgd112 = b112;
}

void peer_number(uint64_t peer, int number) {
    std::lock_guard<std::mutex> lock(g_lock);
    auto it = g_peers.find(peer);
    if (it != g_peers.end()) it->second.number = number;
}

bool is_ptde_peer(uint64_t peer) {
    std::lock_guard<std::mutex> lock(g_lock);
    return g_peers.count(peer) != 0;
}

void set_world(World world) {
    std::lock_guard<std::mutex> lock(g_lock);
    g_xlate.set_world(std::move(world));
}

bool ptc_message(uint64_t peer, bool to_ptde, std::vector<uint8_t>* msg) {
    if (!msg || msg->size() < sizeof(protocol::Header)) return true;
    const uint8_t type = (*msg)[offsetof(protocol::Header, type)];
    if (!Translator::ptc_remaps(type)) return true;
    std::lock_guard<std::mutex> lock(g_lock);
    if (!g_peers.count(peer)) return true;  // a player of our own game
    const char* why = nullptr;
    int left_out = 0;
    if (g_xlate.ptc_message(*msg, !to_ptde, &why, &left_out) == Verdict::Drop) {
        note_drop(to_ptde, kPtcDropType | type, why);
        return false;
    }
    if (left_out) note_drop(to_ptde, kPtcDropType | type, "lists that left out enemies the other game lacks");
    return true;
}

void on_game_frame(uint64_t from, uint8_t game, uint8_t kind, uint8_t sub, uint8_t flags, const uint8_t* data,
                   uint32_t size) {
    (void)sub;
    (void)flags;
    if (game != protocol::kGamePtde || kind != 0 || !data || size < 8 || size > 0x800) {
        note_drop(false, 0, "GameFrame not a PTDE data frame");
        return;
    }
    std::lock_guard<std::mutex> lock(g_lock);
    if (!g_peers.count(from)) {
        note_drop(false, 0, "GameFrame from a peer not known as PTDE");
        return;
    }
    if (g_in.size() >= kMaxQueued) {
        note_drop(false, 0, "receive queue full");
        return;
    }
    g_in.push_back({from, std::vector<uint8_t>(data, data + size)});
}

void drain_to_game(const std::function<void(uint64_t from, const uint8_t* frame, uint32_t size)>& deliver) {
    const Local local = local_values();
    std::deque<Pending> batch;
    std::vector<std::pair<uint64_t, std::vector<uint8_t>>> ready;
    {
        std::lock_guard<std::mutex> lock(g_lock);
        batch.swap(g_in);
        for (const Pending& p : batch) {
            Frame in;
            if (!parse(p.frame.data(), static_cast<uint32_t>(p.frame.size()), &in)) {
                note_drop(false, 0, "malformed canonical frame");
                continue;
            }
            auto it = g_peers.find(p.from);
            if (it == g_peers.end()) continue;
            Out out;
            const char* why = nullptr;
            if (g_xlate.to_dsr(in, it->second, local, out, &why) == Verdict::Drop) {
                note_drop(false, in.type, why);
                tell_join(p.from, in.type, false, in.data.size(), why ? why : "dropped");
                continue;
            }
            tell_join(p.from, in.type, false, in.data.size(), "to our game");
            for (const Frame& f : out.replies) ready.emplace_back(p.from, pack(f));
            for (const Frame& f : out.frames) ready.emplace_back(p.from, pack(f));
        }
    }
    for (auto& [from, bytes] : ready) deliver(from, bytes.data(), static_cast<uint32_t>(bytes.size()));
}

bool from_game(uint64_t to, const uint8_t* frame, uint32_t size,
               const std::function<void(uint64_t from, const uint8_t* frame, uint32_t size)>& reply) {
    const Local local = local_values();
    Frame in;
    if (!parse(frame, size, &in)) {
        // Runtime check (D70): the game's kind-0 body is one [type][size][payload] frame (crossplay-design 2).
        static int told = 0;
        if (told < 3) {
            ++told;
            char hex[3 * 24 + 1] = {};
            for (uint32_t i = 0; i < size && i < 24; ++i) std::snprintf(hex + i * 3, 4, "%02X ", frame[i]);
            LOG_INFO("[coop] Cross-play: a game frame for %016llx is not [type][size][payload] (%u bytes): %s",
                     static_cast<unsigned long long>(to), size, hex);
        }
        note_drop(true, 0, "malformed game frame");
        return true;
    }
    std::vector<std::vector<uint8_t>> sends, replies;
    FrameSender sender = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_lock);
        sender = g_sender;
        auto it = g_peers.find(to);
        if (it == g_peers.end()) {
            note_drop(true, in.type, g_gone.count(to) ? "to a PTDE player who left" : "to a peer not known as PTDE");
            return true;
        }
        Out out;
        const char* why = nullptr;
        if (g_xlate.to_ptde(in, it->second, local, out, &why) == Verdict::Drop) {
            note_drop(true, in.type, why);
            tell_join(to, in.type, true, in.data.size(), why ? why : "dropped");
            return true;
        }
        tell_join(to, in.type, true, in.data.size(), "sent");
        for (const Frame& f : out.frames) sends.push_back(pack(f));
        for (const Frame& f : out.replies) replies.push_back(pack(f));
    }
    for (const auto& b : sends) {
        uint32_t type = 0;
        std::memcpy(&type, b.data(), 4);
        if (!sender || !sender(to, b.data(), static_cast<uint32_t>(b.size()), type > 4)) {
            note_drop(true, type, "no sender or the send failed");
        }
    }
    if (reply) {
        for (const auto& b : replies) reply(to, b.data(), static_cast<uint32_t>(b.size()));
    }
    return true;
}

namespace {

// ---------------------------------------------------------------- a phantom made after its arrival (shown)
// The game makes a phantom's copy hidden: 0x14028C980 clears chr+0x2A6 bit 7 (PTDE +0x1FE), the display bit, for chr
// types 1, 2 and 12 (+0xD4, PTDE +0x70). It also does this for every copy while [0x141C74E08]+0xB92 is set (read by
// 0x1402CA6D0; 0x14024F1B0 shows them again once it is clear). The arrival then shows it. The arriving player's game
// sends a Lua event (packet 12: global_event.lua SummonMotion_wait), and 0x140506E70 runs it for the sender's
// character: if that has not been made here yet, the event is lost. A PTDE member is made in our session later than a
// Remastered one would be (its first frame), so a PTDE phantom's copy stayed hidden for good after a late load: only
// its health bar showed (xplay21f: 20 s and more; 21m). So the copy of a PTDE phantom that is still hidden
// kShowLateMs after we first saw it is shown here, once. Hiding by the game later on is left alone.
constexpr uintptr_t kChrType = 0xD4;
constexpr uintptr_t kChrDisplay = 0x2A6;
constexpr uint8_t kDisplayBit = 0x80;
constexpr uintptr_t kHideAllVar = 0x1C74E08;  // [var]+0xB92: every other player's copy is hidden meanwhile
constexpr uintptr_t kHideAll = 0xB92;
constexpr ULONGLONG kShowLateMs = 5000;  // the arrival shows a copy made on time within 0.3 s (xplay21f)
struct LateCopy {
    uintptr_t chr = 0;
    ULONGLONG first = 0;
    bool done = false;
    bool seen = false;
};
std::vector<LateCopy> g_late;
ULONGLONG g_next_late = 0;

bool phantom_type(uint32_t type) { return type == 1 || type == 2 || type == 12; }

void late_copy_tick(ULONGLONG now) {
    if (now < g_next_late) return;
    g_next_late = now + 500;
    {
        std::lock_guard<std::mutex> lock(g_lock);
        if (g_peers.empty()) {
            g_late.clear();
            return;
        }
    }
    if (game::loading()) return;
    uintptr_t hide = 0;
    uint8_t all_hidden = 0;
    if (read_ptr(va(kHideAllVar), &hide) && hide && read8(hide + kHideAll, &all_hidden) && all_hidden) return;
    for (LateCopy& c : g_late) c.seen = false;
    for (const party::Remote& r : party::remotes()) {
        if (!r.chr || !is_ptde_peer(r.steam_id)) continue;
        auto it = std::find_if(g_late.begin(), g_late.end(), [&](const LateCopy& c) { return c.chr == r.chr; });
        if (it == g_late.end()) {
            g_late.push_back({});
            it = g_late.end() - 1;
            it->chr = r.chr;
            it->first = now;
        }
        it->seen = true;
        uint32_t type = 0;
        uint8_t display = 0;
        if (it->done || !read32(r.chr + kChrType, &type) || !read8(r.chr + kChrDisplay, &display)) continue;
        if (display & kDisplayBit) {
            it->done = true;  // shown by the game: its arrival came
            continue;
        }
        if (!phantom_type(type) || now - it->first < kShowLateMs) continue;
        it->done = true;
        *reinterpret_cast<volatile uint8_t*>(r.chr + kChrDisplay) = display | kDisplayBit;
        LOG_INFO("[coop] Cross-play: PTDE player %016llx's character %llX (chr type %u) was still hidden %.1f s "
                 "after it came: its arrival came before the character was made here; shown",
                 static_cast<unsigned long long>(r.steam_id), static_cast<unsigned long long>(r.chr), type,
                 (now - it->first) / 1000.0);
    }
    g_late.erase(std::remove_if(g_late.begin(), g_late.end(), [](const LateCopy& c) { return !c.seen; }),
                 g_late.end());
}

}  // namespace

void tick() {
    const ULONGLONG t = GetTickCount64();
    late_copy_tick(t);
    if (t - g_last_report < 60000) return;
    g_last_report = t;
    const std::vector<DropCount> drops = drop_counts();
    uint64_t total = 0;
    for (const DropCount& c : drops) total += c.count;
    if (total == g_reported_total) return;
    g_reported_total = total;
    // The counts are the game's whole run, not the last minute: a line repeats while another count grows (xplay15 read
    // a repeat as new drops).
    LOG_INFO("[coop] Cross-play drops since the game started (listed once a minute while they grow):");
    for (const DropCount& c : drops) {
        LOG_INFO("[coop] Cross-play drops %s %s %u: %llu (%s)", c.to_ptde ? "to PTDE" : "from PTDE",
                 (c.type & kPtcDropType) ? "PTC message" : "type", c.type & ~kPtcDropType,
                 static_cast<unsigned long long>(c.count), c.why.c_str());
    }
}

}  // namespace coop::crossplay
#endif  // CROSSPLAY_OFFLINE
