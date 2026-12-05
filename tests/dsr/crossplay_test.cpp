// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// Offline test of the cross-play translation (src/dsr/coop/crossplay.cpp built with CROSSPLAY_OFFLINE): every
// conversion of crossplay-design.md sections 3-4 and 8 against hand-made frames, both directions, and the generated
// tables.
// Built and run by tests\dsr\build_crossplay_test.bat; exit code 0 when every check passes.
#include "crossplay.h"

#include "../../src/shared/floorareas.h"
#include "../../src/shared/protocol.h"
#include "../../src/shared/pullitems.h"
#include "aimsync.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <string>
#include <utility>
#include <vector>

using namespace coop::crossplay;
namespace protocol = coop::protocol;
namespace aimsync = coop::aimsync;

namespace {

int g_failed = 0;
int g_passed = 0;

void check(bool ok, const char* what) {
    std::printf("%s  %s\n", ok ? "PASS" : "FAIL", what);
    ok ? ++g_passed : ++g_failed;
}

Frame frame(uint32_t type, size_t size, uint8_t fill_from = 1) {
    Frame f;
    f.type = type;
    f.data.resize(size);
    for (size_t i = 0; i < size; ++i) f.data[i] = static_cast<uint8_t>(fill_from + i);
    return f;
}
uint32_t u32(const Frame& f, size_t at) {
    uint32_t v = 0;
    std::memcpy(&v, f.data.data() + at, 4);
    return v;
}
uint16_t u16(const Frame& f, size_t at) {
    uint16_t v = 0;
    std::memcpy(&v, f.data.data() + at, 2);
    return v;
}
void put32(Frame& f, size_t at, uint32_t v) { std::memcpy(f.data.data() + at, &v, 4); }
void put16(Frame& f, size_t at, uint16_t v) { std::memcpy(f.data.data() + at, &v, 2); }

// A world with m13_00 (block 3) and m10_01 (block 1) loaded.
World world_with_catacombs() {
    World w;
    w.map_of_block = [](int block) -> uint32_t {
        if (block == 1) return 0x0A010000u;
        if (block == 3) return 0x0D000000u;
        return 0;
    };
    return w;
}

struct Run {
    Translator t{world_with_catacombs()};
    Peer peer;
    Local local;
    Verdict to_dsr(const Frame& in, Out& out, const char** why = nullptr) {
        const char* w = nullptr;
        Verdict v = t.to_dsr(in, peer, local, out, &w);
        if (why) *why = w;
        return v;
    }
    Verdict to_ptde(const Frame& in, Out& out, const char** why = nullptr) {
        const char* w = nullptr;
        Verdict v = t.to_ptde(in, peer, local, out, &w);
        if (why) *why = w;
        return v;
    }
};

void test_type1() {
    Run r;
    r.peer.gait = 2;
    for (size_t size : {size_t(0x1C), size_t(0x24)}) {
        Frame p = frame(1, size);
        Out o;
        check(r.to_dsr(p, o) == Verdict::Ok && o.frames.size() == 1 && o.frames[0].data.size() == 0x28,
              "type 1 PTDE -> Remastered is 0x28");
        const Frame& d = o.frames[0];
        check(std::memcmp(d.data.data(), p.data.data(), 0x18) == 0, "type 1 position, anims, HP copied");
        check(d.data[0x18] == 2 && d.data[0x19] == (size == 0x24 ? 1 : 0), "type 1 gait from kGait, lock flag");
        check(std::memcmp(d.data.data() + 0x1C, p.data.data() + 0x18, size - 0x18) == 0, "type 1 facing / lock-on moved");
        Out back;
        check(r.to_ptde(d, back) == Verdict::Ok && back.frames.size() == 1 && back.frames[0].data == p.data,
              "type 1 round trip");
    }
    Out o;
    check(r.to_dsr(frame(1, 0x20), o) == Verdict::Drop, "type 1 odd size dropped");
}

void test_type6_10() {
    Run r;
    r.peer.pgd111 = 7;
    r.local.pgd11a = 9;
    r.local.pgd11c = 0x11223344;
    Frame p = frame(6, 0x110);
    // A 21-character name and its NUL.
    for (int i = 0; i < 22; ++i) put16(p, 0x54 + i * 2, i < 21 ? static_cast<uint16_t>('A' + i) : 0);
    Out o;
    check(r.to_dsr(p, o) == Verdict::Ok && o.frames.size() == 1 && o.frames[0].data.size() == 0x120, "type 6 -> 0x120");
    const Frame& d = o.frames[0];
    check(d.data[0x50] == 7 && d.data[0x51] == 9 && d.data[0x52] == p.data[0x50] && u32(d, 0x54) == 0x11223344,
          "type 6 Remastered-only fields from the peer, else ours (D38)");
    // Remastered's check 0x506CE0 wants the NUL within 18 characters: 17 kept, the rest zero.
    bool tail_zero = true;
    for (int i = 17; i < 24; ++i) tail_zero = tail_zero && u16(d, 0x60 + i * 2) == 0;
    check(u16(d, 0x60) == 'A' && u16(d, 0x60 + 16 * 2) == 'A' + 16 && tail_zero, "type 6 name moved, 17 characters kept");
    check(u32(d, 0x58) == 0, "type 6 +0x58 (the sender's server id) 0, never ours");
    check(std::memcmp(d.data.data() + 0x90, p.data.data() + 0x80, 0x90) == 0, "type 6 face block moved");
    Out back;
    check(r.to_ptde(d, back) == Verdict::Ok && back.frames[0].data.size() == 0x110, "type 6 -> 0x110");
    Frame expect = p;
    std::memset(expect.data.data() + 0x51, 0, 3);  // PTDE's padding after the summon type
    std::memset(expect.data.data() + 0x54 + 17 * 2, 0, (22 - 17) * 2);  // the name as Remastered keeps it
    back.frames[0].data[0x51] = back.frames[0].data[0x52] = back.frames[0].data[0x53] = 0;
    check(back.frames[0].data == expect.data, "type 6 round trip");
    // '#' and "<?" are refused by Remastered (0x182480, 0x1412C8E88): fullwidth forms instead.
    Frame n = frame(6, 0x110);
    const uint16_t name[] = {'a', '#', 'b', '<', '?', '<', 'c', 0};
    for (int i = 0; i < 22; ++i) put16(n, 0x54 + i * 2, i < 8 ? name[i] : 0);
    Out on;
    check(r.to_dsr(n, on) == Verdict::Ok && u16(on.frames[0], 0x60 + 2) == 0xFF03 && u16(on.frames[0], 0x60 + 6) == 0xFF1C &&
              u16(on.frames[0], 0x60 + 8) == '?' && u16(on.frames[0], 0x60 + 10) == '<' && u16(on.frames[0], 0x60 + 14) == 0,
          "type 6 name: '#' and the '<' of \"<?\" become fullwidth");

    Frame e = frame(10, 0x70);
    std::memset(e.data.data() + 0x58, 0, 4);
    Out o10, b10;
    check(r.to_dsr(e, o10) == Verdict::Ok && o10.frames[0].data.size() == 0x6C, "type 10 -> 0x6C");
    check(u32(o10.frames[0], 0x58) == u32(e, 0x5C), "type 10 tail moved by 4");
    check(r.to_ptde(o10.frames[0], b10) == Verdict::Ok && b10.frames[0].data == e.data, "type 10 round trip");
}

void test_type34_76_35() {
    Run r;
    r.peer.number = 3;
    r.local.number = 2;
    // Character in m13_00 (block 3), place 5: Remastered inserted one enemy at 4, so place 6 there.
    Frame p = frame(34, 12);
    put32(p, 0, (3u << 11) | 5u);
    put32(p, 4, 7000);
    put32(p, 8, 1234);
    Out o;
    check(r.to_dsr(p, o) == Verdict::Ok && o.frames.size() == 1 && o.frames[0].type == 34 &&
              o.frames[0].data.size() == 8, "type 34 -> 8 bytes");
    uint64_t v = 0;
    std::memcpy(&v, o.frames[0].data.data(), 8);
    check((v & 0xFFFF) == ((3u << 11) | 6u) && ((v >> 16) & 1) == 0 && ((v >> 17) & 0x1FFFF) == 7000 && (v >> 34) == 1234,
          "type 34 repacked, place remapped 5 -> 6 in m13_00");
    Out b;
    check(r.to_ptde(o.frames[0], b) == Verdict::Ok && b.frames[0].data == p.data, "type 34 round trip");

    // The sender's own player (flag 1, its number) -> 76; another player's -> drop.
    Frame own = frame(34, 12);
    put32(own, 0, 0x10000u | 3u);
    put32(own, 4, 100);
    put32(own, 8, 50);
    Out o76;
    check(r.to_dsr(own, o76) == Verdict::Ok && o76.frames.size() == 1 && o76.frames[0].type == 76 &&
              u32(o76.frames[0], 0) == 100 && u32(o76.frames[0], 4) == 50, "type 34 flag 1 (sender's own) -> 76");
    put32(own, 0, 0x10000u | 4u);
    Out od;
    check(r.to_dsr(own, od) == Verdict::Drop, "type 34 flag 1 for another player dropped");
    Frame d76 = frame(76, 8);
    put32(d76, 0, 100);
    put32(d76, 4, 50);
    Out p34;
    check(r.to_ptde(d76, p34) == Verdict::Ok && p34.frames[0].type == 34 && u32(p34.frames[0], 0) == (0x10000u | 2u) &&
              u32(p34.frames[0], 4) == 100, "type 76 -> 34 with our number");
    put32(d76, 0, 7502);  // Remastered-only SpEffect
    Out p34b;
    check(r.to_ptde(d76, p34b) == Verdict::Drop, "Remastered-only SpEffect dropped toward PTDE");

    Frame p35 = frame(35, 4);
    put32(p35, 0, 100);  // a bullet's SpEffect: {plain attack, that bullet, right hand}
    Out o35, b35;
    check(r.to_dsr(p35, o35) == Verdict::Ok && o35.frames[0].data.size() == 0x10 && u32(o35.frames[0], 0) == 100 &&
              u32(o35.frames[0], 4) == 1 && u32(o35.frames[0], 8) == 50 && u32(o35.frames[0], 12) == 0xFFFFFFFEu,
          "type 35 -> 0x10 with the bullet as its source");
    check(r.to_ptde(o35.frames[0], b35) == Verdict::Ok && b35.frames[0].data == p35.data, "type 35 round trip");
    put32(p35, 0, 3191);  // passed on by the requester's own SpEffect 3190: no source
    Out o35b;
    check(r.to_dsr(p35, o35b) == Verdict::Ok && u32(o35b.frames[0], 4) == 0xFFFFFFFFu &&
              u32(o35b.frames[0], 8) == 0xFFFFFFFFu && u32(o35b.frames[0], 12) == 0xFFFFFFFFu,
          "type 35 passed-on SpEffect with no source");
    put32(p35, 0, 2160);  // no attack or bullet gives it: the requester's right-hand weapon
    Out o35c;
    check(r.to_dsr(p35, o35c) == Verdict::Ok && u32(o35c.frames[0], 4) == 1 &&
              u32(o35c.frames[0], 8) == 0xFFFFFFFFu && u32(o35c.frames[0], 12) == 0xFFFFFFFEu,
          "type 35 weapon SpEffect checked against the right hand");
}

// The sender's number for type 34 flag 1: a PTDE host's is 1 until told; its type 6 tells it; the type 5 our host
// sends a PTDE joiner wins over that joiner's type 6.
void test_type34_numbers() {
    auto own34 = [](uint32_t slot) {
        Frame f = frame(34, 12);
        put32(f, 0, 0x10000u | slot);
        put32(f, 4, 100);
        put32(f, 8, 50);
        return f;
    };
    Run h;
    h.peer.host = true;
    Out o1;
    check(h.to_dsr(own34(1), o1) == Verdict::Ok && o1.frames[0].type == 76, "type 34 flag 1 from a PTDE host: number 1");
    Run g;
    Out o2;
    check(g.to_dsr(own34(3), o2) == Verdict::Drop, "type 34 flag 1 before a guest's number is known dropped");
    Frame d6 = frame(6, 0x110);
    put32(d6, 0, 3);
    Out o6;
    check(g.to_dsr(d6, o6) == Verdict::Ok && g.peer.number == 3, "type 6 +0 gives the sender's number");
    Out o3;
    check(g.to_dsr(own34(3), o3) == Verdict::Ok && o3.frames[0].type == 76, "type 34 flag 1 with the type 6 number");
    Frame d5 = frame(5, 4);
    put32(d5, 0, 4);
    Out o5;
    check(g.to_ptde(d5, o5) == Verdict::Ok && o5.frames.size() == 1 && g.peer.number == 4 && g.peer.number_given,
          "type 5 to a PTDE joiner gives its number");
    Out o6b;
    check(g.to_dsr(d6, o6b) == Verdict::Ok && g.peer.number == 4, "a later type 6 does not override the type 5 number");
    check(u32(o6b.frames[0], 0) == 4, "type 6 +0 toward Remastered: the number our host gave");
    Frame z6 = frame(6, 0x110);
    put32(z6, 0, 0);
    Out oz, oh;
    check(g.to_dsr(z6, oz) == Verdict::Ok && u32(oz.frames[0], 0) == 4, "type 6 +0 of 0: the given number");
    check(h.to_dsr(z6, oh) == Verdict::Ok && u32(oh.frames[0], 0) == 1, "type 6 +0 of 0 from a PTDE host: 1");
    Run j;
    Out oj;
    check(j.to_dsr(d6, oj) == Verdict::Ok && u32(oj.frames[0], 0) == 3, "type 6 +0 kept when nothing was given");
}

// Type 14: PTDE's INFE block carries its index in section 0's entry too; Remastered's check wants 0 there.
void test_type14() {
    Run r;
    Frame p = frame(14, 0x330);
    put32(p, 0, 0x45464E49u);
    put16(p, 4, 1);
    put16(p, 6, 3);
    put32(p, 8, 0xC);
    const uint16_t ids[3] = {0, 1, 6};
    const uint32_t sizes[3] = {0x140, 0x140, 0x80};
    uint32_t at = 0x30;
    for (int i = 0; i < 3; ++i) {
        put32(p, 0xC + i * 12, sizes[i]);
        put16(p, 0xC + i * 12 + 4, 7);
        put16(p, 0xC + i * 12 + 6, ids[i]);
        put32(p, 0xC + i * 12 + 8, at);
        at += sizes[i];
    }
    Out o;
    check(r.to_dsr(p, o) == Verdict::Ok && o.frames.size() == 1 && o.frames[0].data.size() == 0x330,
          "type 14 INFE passes at 0x330");
    Frame expect = p;
    put16(expect, 0xC + 4, 0);
    check(o.frames[0].data == expect.data, "type 14 section 0 index zeroed, sections 1 and 6 keep theirs");
    Out b;
    check(r.to_ptde(o.frames[0], b) == Verdict::Ok && b.frames[0].data == expect.data, "type 14 toward PTDE unchanged");
    Out d1, d2;
    check(r.to_dsr(frame(14, 0x32C), d1) == Verdict::Drop, "type 14 of another size dropped");
    Frame bad = p;
    put32(bad, 0, 0);
    check(r.to_dsr(bad, d2) == Verdict::Drop, "type 14 without INFE dropped");
}

void test_type47() {
    Run r;
    auto ev = [](uint32_t event, uint16_t pc) {
        Frame f = frame(47, 0x1C, 0);
        put16(f, 0, 0);
        put16(f, 2, 2);
        put32(f, 4, 0xC);
        put32(f, 8, event);
        put32(f, 0x10, 10001);
        put16(f, 0x18, pc);
        return f;
    };
    Out o;
    check(r.to_dsr(ev(11005030, 8), o) == Verdict::Ok && u16(o.frames[0], 0x18) == 9,
          "type 47 PC of 11005030: PTDE 8 -> Remastered 9 (inserted Multiplayer Count)");
    Out b;
    check(r.to_ptde(ev(11005030, 8), b) == Verdict::Ok && u16(b.frames[0], 0x18) == 8,
          "type 47 inserted Remastered instruction 8 -> PTDE 8 (the next one PTDE runs)");
    Out d1, d2, d3, p1;
    check(r.to_dsr(ev(11005033, 3), d1) == Verdict::Drop, "type 47 reordered event dropped");
    check(r.to_dsr(ev(50, 3), d2) == Verdict::Drop, "type 47 event 50 dropped (no map id)");
    check(r.to_ptde(ev(11005029, 3), d3) == Verdict::Drop, "type 47 Remastered-only event dropped");
    check(r.to_dsr(ev(11000000, 4), p1) == Verdict::Ok && u16(p1.frames[0], 0x18) == 4, "type 47 same event passes");
    // Young Sif's runs in the Chasm (m12_01): Remastered's 2003[46] stands where PTDE has 2003[18], same PCs.
    Out s1, s2, s3;
    check(r.to_ptde(ev(11210340, 9), s1) == Verdict::Ok && u16(s1.frames[0], 0x18) == 9 &&
              r.to_dsr(ev(11210345, 6), s2) == Verdict::Ok && u16(s2.frames[0], 0x18) == 6 &&
              r.to_ptde(ev(11210341, 13), s3) == Verdict::Ok && u16(s3.frames[0], 0x18) == 13,
          "type 47 of 11210340/341/345 (2003[46] for 2003[18]): PCs kept both ways, the end too");
}

void test_type15() {
    Run r;
    // " JBO" with m13_00 (346 objects, object 2 inserted in Remastered) and "CHR " with m13_00 (116 places).
    auto bits = [](uint32_t count, std::initializer_list<int> set) {
        std::vector<uint8_t> b((count + 7) / 8, 0);
        for (int i : set) b[i / 8] |= static_cast<uint8_t>(1 << (i % 8));
        return b;
    };
    auto block = [&](uint64_t magic, uint32_t map, uint32_t count, std::initializer_list<int> set) {
        std::vector<uint8_t> v(8);
        std::memcpy(v.data(), &magic, 8);
        std::vector<uint8_t> b = bits(count, set);
        uint32_t hdr[3] = {map, static_cast<uint32_t>(12 + b.size()), count};
        v.insert(v.end(), reinterpret_cast<uint8_t*>(hdr), reinterpret_cast<uint8_t*>(hdr) + 12);
        v.insert(v.end(), b.begin(), b.end());
        uint32_t end[3] = {0xFFFFFFFFu, 0, 0};
        v.insert(v.end(), reinterpret_cast<uint8_t*>(end), reinterpret_cast<uint8_t*>(end) + 12);
        return v;
    };
    std::vector<uint8_t> jbo = block(0x100512004F424A20ull, 0x0D000000u, 346, {0, 1, 2, 345});
    std::vector<uint8_t> chr = block(0x1008030043485220ull, 0x0D000000u, 116, {3, 4, 115});
    Frame f;
    f.type = 15;
    uint32_t n1 = static_cast<uint32_t>(jbo.size()), n2 = static_cast<uint32_t>(chr.size());
    f.data.insert(f.data.end(), reinterpret_cast<uint8_t*>(&n1), reinterpret_cast<uint8_t*>(&n1) + 4);
    f.data.insert(f.data.end(), jbo.begin(), jbo.end());
    f.data.insert(f.data.end(), reinterpret_cast<uint8_t*>(&n2), reinterpret_cast<uint8_t*>(&n2) + 4);
    f.data.insert(f.data.end(), chr.begin(), chr.end());
    Out o;
    check(r.to_dsr(f, o) == Verdict::Ok && o.frames.size() == 1, "type 15 parsed");
    const Frame& d = o.frames[0];
    const uint32_t m1 = u32(d, 0);
    check(u32(d, 4 + 8 + 8) == 347, "type 15 m13_00 objects 346 -> 347");
    auto bit = [&](size_t bits_at, int i) { return (d.data[bits_at + i / 8] >> (i % 8)) & 1; };
    const size_t ob = 4 + 8 + 12;
    check(bit(ob, 0) && bit(ob, 1) && !bit(ob, 2) && bit(ob, 3) && bit(ob, 346), "type 15 object bits moved past 2");
    const size_t cb = 4 + m1 + 4 + 8 + 12;
    check(u32(d, 4 + m1 + 4 + 8 + 8) == 117 && bit(cb, 3) && !bit(cb, 4) && bit(cb, 5) && bit(cb, 116),
          "type 15 m13_00 places 116 -> 117, bits moved past 4");
    Out b;
    check(r.to_ptde(d, b) == Verdict::Ok && b.frames[0].data == f.data, "type 15 round trip");
    Frame bad = f;
    bad.data.pop_back();
    Out ob2;
    check(r.to_dsr(bad, ob2) == Verdict::Drop, "type 15 truncated dropped");
}

void test_type40_41() {
    Run r;
    Frame f = frame(40, 8 + 3 * 2, 0);
    put16(f, 0, 0);
    put16(f, 2, 3);
    put32(f, 4, 0x10000000u);  // m16_00: object 64 inserted in Remastered
    put16(f, 8, 10);
    put16(f, 10, 64);
    put16(f, 12, 124);
    Out o;
    check(r.to_dsr(f, o) == Verdict::Ok && u16(o.frames[0], 8) == 10 && u16(o.frames[0], 10) == 65 &&
              u16(o.frames[0], 12) == 125, "type 40 m16_00 indices remapped");
    Frame d = frame(40, 8 + 2 * 2, 0);
    put16(d, 2, 2);
    put32(d, 4, 0x10000000u);
    put16(d, 8, 64);  // Remastered-only object
    put16(d, 10, 65);
    Out b;
    check(r.to_ptde(d, b) == Verdict::Ok && u16(b.frames[0], 2) == 1 && u16(b.frames[0], 8) == 64 &&
              b.frames[0].data.size() == 10, "type 40 Remastered-only object left out toward PTDE");
    Frame a = frame(41, 8 + 8, 0);
    put16(a, 2, 1);
    put32(a, 4, 0x10000000u);
    put32(a, 8, 0x80000000u | (25u << 12) | 70u);
    put32(a, 12, 1234);
    Out o41;
    check(r.to_dsr(a, o41) == Verdict::Ok && u32(o41.frames[0], 8) == (0x80000000u | (25u << 12) | 71u) &&
              u32(o41.frames[0], 12) == 1234, "type 41 index remapped, time and state kept");
}

// Type 41 across editions (2026-12-03): a PTDE guest's lever or door reaches a Remastered host's reader (0x14030C400:
// size 0x10..0x20 = n * 8 + 8, bytes 0 and 1 zero, map not -1) as a Remastered guest's sender writes it for the same
// object, and back.
Frame type41_of(uint32_t map, std::initializer_list<std::pair<uint32_t, uint32_t>> objects) {
    Frame f = frame(41, 8 + objects.size() * 8, 0);
    put16(f, 0, 0);  // the senders' two zero bytes
    put16(f, 2, static_cast<uint16_t>(objects.size()));
    put32(f, 4, map);
    size_t at = 8;
    for (const auto& o : objects) {
        put32(f, at, o.first);
        put32(f, at + 4, o.second);
        at += 8;
    }
    return f;
}

void test_type41_editions() {
    Run r;
    const uint32_t running = 150u << 12, stopped = 0x80000000u | (40u << 12);
    // m13_00: objects 0..1 keep their index, PTDE 2.. move up one (Remastered's 2, o0200_0003, is its own).
    const Frame a = type41_of(0x0D000000u, {{running | 1u, 10}, {stopped | 5u, 2}});
    Out o;
    const bool ok = r.to_dsr(a, o) == Verdict::Ok && o.frames.size() == 1;
    check(ok && o.frames[0].data.size() == 24 && o.frames[0].data[0] == 0 && o.frames[0].data[1] == 0 &&
              u16(o.frames[0], 2) == 2 && u32(o.frames[0], 4) == 0x0D000000u && u32(o.frames[0], 8) == (running | 1u) &&
              u32(o.frames[0], 12) == 10 && u32(o.frames[0], 16) == (stopped | 6u) && u32(o.frames[0], 20) == 2,
          "type 41 m13_00 PTDE -> Remastered: object 1 kept, 5 -> 6; time, stopped and state kept; size n * 8 + 8");
    Out back;
    check(ok && r.to_ptde(o.frames[0], back) == Verdict::Ok && back.frames[0].data == a.data,
          "type 41 m13_00 back to PTDE: the same bytes");
    // m12_01 (Oolacile): the six arena posts PTDE 12..17 are Remastered 14, 13, 12, 15, 16, 17.
    Out b1, b2;
    check(r.to_dsr(type41_of(0x0C010000u, {{running | 12u, 1}}), b1) == Verdict::Ok &&
              u32(b1.frames[0], 8) == (running | 14u) && u32(b1.frames[0], 12) == 1,
          "type 41 m12_01: post 12 -> 14");
    check(r.to_dsr(type41_of(0x0C010000u, {{running | 14u, 1}}), b2) == Verdict::Ok &&
              u32(b2.frames[0], 8) == (running | 12u),
          "type 41 m12_01: post 14 -> 12");
    // m10_01: PTDE 526 -> 527 (Remastered's 526, o1421_0001, is its own); 525 kept.
    Out c1;
    check(r.to_dsr(type41_of(0x0A010000u, {{stopped | 525u, 3}, {running | 526u, 4}}), c1) == Verdict::Ok &&
              u32(c1.frames[0], 8) == (stopped | 525u) && u32(c1.frames[0], 16) == (running | 527u),
          "type 41 m10_01: 525 kept, 526 -> 527");
    // Toward PTDE, Remastered's own object is left out (n and size lowered); none left: dropped.
    Out d1, d2;
    check(r.to_ptde(type41_of(0x0D000000u, {{running | 2u, 3}, {running | 6u, 4}}), d1) == Verdict::Ok &&
              d1.frames[0].data.size() == 16 && u16(d1.frames[0], 2) == 1 && u32(d1.frames[0], 8) == (running | 5u) &&
              u32(d1.frames[0], 12) == 4,
          "type 41 to PTDE: Remastered's own object 2 left out, 6 -> 5");
    check(r.to_ptde(type41_of(0x0D000000u, {{running | 2u, 3}}), d2) == Verdict::Drop,
          "type 41 to PTDE with only Remastered's own object: dropped");
    // A map without remaps: byte for byte, both ways.
    Run plain;
    plain.t.set_world(World{[](int) -> uint32_t { return 0x0B000000u; }});
    const Frame p = type41_of(0x0B000000u, {{running | 300u, 7}, {stopped | 1u, 8}});
    Out e1, e2;
    check(plain.to_dsr(p, e1) == Verdict::Ok && e1.frames[0].data == p.data && plain.to_ptde(p, e2) == Verdict::Ok &&
              e2.frames[0].data == p.data,
          "type 41 in m11_00: byte for byte");
    Frame bad = type41_of(0x0D000000u, {{running | 1u, 10}});
    put16(bad, 2, 2);
    Out f1;
    check(r.to_dsr(bad, f1) == Verdict::Drop, "type 41 whose count and size disagree: dropped");
}

// Type 16 is a throw (backstab, riposte, grab), not a bullet (2026-12-03): {packed position of the thrower, of the
// thrown, u16 net handle of the thrown (+0x20), of the thrower (+0x22), u32 ThrowParam id (+0x24), u8 the thrown is
// dead (+0x28)}. The id passes (the same ThrowParam rows in both games); the handles are remapped.
void test_type16_throw() {
    Run r;  // m13_00 (block 3): PTDE place 6 = Remastered 7, Remastered 4 has no PTDE counterpart
    const uint16_t ptde6 = (3u << 11) | 6u, dsr7 = (3u << 11) | 7u, dsr4 = (3u << 11) | 4u, player = (5u << 11) | 1u;
    Frame t = frame(16, 0x2C);
    put16(t, 0x20, ptde6);  // a backstabbed enemy
    put16(t, 0x22, player);
    put32(t, 0x24, 4000);   // a ThrowParam id
    t.data[0x28] = 1;
    Out o;
    const bool ok = r.to_dsr(t, o) == Verdict::Ok && o.frames.size() == 1 && o.frames[0].data.size() == 0x2C;
    check(ok && std::memcmp(o.frames[0].data.data(), t.data.data(), 0x20) == 0 && u16(o.frames[0], 0x20) == dsr7 &&
              u16(o.frames[0], 0x22) == player && u32(o.frames[0], 0x24) == 4000 && o.frames[0].data[0x28] == 1 &&
              std::memcmp(o.frames[0].data.data() + 0x29, t.data.data() + 0x29, 3) == 0,
          "type 16 PTDE -> Remastered in m13_00: the thrown 6 -> 7, positions, ThrowParam id and dead flag kept");
    Out back;
    check(ok && r.to_ptde(o.frames[0], back) == Verdict::Ok && back.frames[0].data == t.data,
          "type 16 back to PTDE: the same bytes");
    Frame s = t;
    put16(s, 0x20, player);
    put16(s, 0x22, dsr4);  // a Remastered-only enemy grabs
    Out c;
    check(r.to_ptde(s, c) == Verdict::Drop, "type 16 by a Remastered-only enemy dropped toward PTDE");
    Run plain;
    plain.t.set_world(World{[](int) -> uint32_t { return 0x0B000000u; }});
    Out e;
    check(plain.to_dsr(t, e) == Verdict::Ok && e.frames[0].data == t.data, "type 16 in m11_00: byte for byte");
    Out f;
    check(r.to_dsr(frame(16, 0x28), f) == Verdict::Drop, "type 16 of another size dropped");
}

void test_type42() {
    Run r;
    Frame e = frame(42, 4 + 0x90, 0);
    put16(e, 0, 1);
    put16(e, 2, 4);
    put32(e, 4, 0x51);         // handle (kind 1)
    put32(e, 4 + 0x2C, 2);     // two items
    put32(e, 4 + 0x30, 0x40000123);
    Out o;
    check(r.to_dsr(e, o) == Verdict::Ok && o.frames[0].data.size() == 4 + 0x9C, "type 42/4 entry 0x90 -> 0x9C");
    Out b;
    check(r.to_ptde(o.frames[0], b) == Verdict::Ok && b.frames[0].data == e.data, "type 42/4 round trip");
    // Our Remastered client asks the PTDE host (5), the host gives (6 with items) -> our game gets {handle}.
    Frame ask = frame(42, 8, 0);
    put16(ask, 0, 1);
    put16(ask, 2, 5);
    put32(ask, 4, 0x51);
    Out oa;
    check(r.to_ptde(ask, oa) == Verdict::Ok, "type 42/5 to the PTDE host passes");
    Frame give = frame(42, 4 + 0x64, 0);
    put16(give, 0, 1);
    put16(give, 2, 6);
    Out og;
    check(r.to_dsr(give, og) == Verdict::Ok && og.frames[0].data.size() == 8 && u32(og.frames[0], 4) == 0x51,
          "type 42/6 from a PTDE host -> {handle} of our pickup");
    // Our Remastered host gives a PTDE client: {handle} -> the items of that entry.
    Frame dgive = frame(42, 8, 0);
    put16(dgive, 0, 1);
    put16(dgive, 2, 6);
    put32(dgive, 4, 0x51);
    Out pg;
    check(r.to_ptde(dgive, pg) == Verdict::Ok && pg.frames[0].data.size() == 4 + 0x64 && u32(pg.frames[0], 4) == 2 &&
              u32(pg.frames[0], 8) == 0x40000123, "type 42/6 from our host -> the entry's items for PTDE");
}

void test_sp_list() {
    Run r;
    Frame f58 = frame(58, 8, 0);
    put32(f58, 0, 3);
    put32(f58, 4, 77);
    Out o1;
    check(r.to_ptde(f58, o1) == Verdict::Ok && o1.frames.empty(), "type 58 held until its 59s arrive");
    Frame f59 = frame(59, 12, 0);
    put32(f59, 0, (100u << 15) | 5);
    put32(f59, 4, (7502u << 15) | 6);  // Remastered-only
    put32(f59, 8, (200u << 15) | 7);
    Out o2;
    check(r.to_ptde(f59, o2) == Verdict::Ok && o2.frames.size() == 2 && o2.frames[0].type == 58 &&
              u32(o2.frames[0], 0) == 2 && u32(o2.frames[0], 4) == 77 && o2.frames[1].data.size() == 8 &&
              u32(o2.frames[1], 4) == ((200u << 15) | 7), "types 58/59: Remastered-only entry left out, count 2");
}

void test_type18() {
    Run r;
    Frame p = frame(18, 0x6C);
    p.data[0x68] = 0xFF;
    Out o;
    check(r.to_dsr(p, o) == Verdict::Ok && o.frames.size() == 1 && o.frames[0].data.size() == 0x80,
          "type 18 PTDE 0x6C -> Remastered 0x80");
    const Frame& d = o.frames[0];
    check(std::memcmp(d.data.data(), p.data.data(), 0x4C) == 0, "type 18 +0x00..+0x4B copied in place");
    check(u32(d, 0x4C) == 0xFFFFFFFFu, "type 18 Remastered-only +0x4C = -1");
    check(std::memcmp(d.data.data() + 0x50, p.data.data() + 0x4C, 0x1C) == 0, "type 18 PTDE +0x4C..+0x67 -> +0x50");
    check(d.data[0x6C] == 3, "type 18 flags: bits 0-1 kept, bit 2 clear");
    bool zero = true;
    for (size_t i = 0x70; i < 0x80; ++i) zero = zero && d.data[i] == 0;
    check(zero, "type 18 +0x70 vector zero");
    Frame q = frame(18, 0x80);
    q.data[0x6C] = 0x07;
    Out b;
    check(r.to_ptde(q, b) == Verdict::Ok && b.frames[0].data.size() == 0x6C &&
              std::memcmp(b.frames[0].data.data(), q.data.data(), 0x4C) == 0 &&
              std::memcmp(b.frames[0].data.data() + 0x4C, q.data.data() + 0x50, 0x1C) == 0 &&
              b.frames[0].data[0x68] == 3,
          "type 18 Remastered 0x80 -> PTDE 0x6C (+0x4C and the vector left out)");
    Out c;
    check(r.to_dsr(frame(18, 0x70), c) == Verdict::Drop, "type 18 wrong size dropped");
}

// Type 12, a Lua event run in every game: PTDE's receiver runs it for the player whose number ends the frame;
// Remastered writes -1 there (its own receiver takes the sender's character).
void test_type12() {
    Run r;
    r.local.number = 2;
    Frame d = frame(12, 0x14);
    put32(d, 0x10, 0xFFFFFFFFu);
    Out p;
    check(r.to_ptde(d, p) == Verdict::Ok && p.frames.size() == 1 && p.frames[0].data.size() == 0x14 &&
              std::memcmp(p.frames[0].data.data(), d.data.data(), 0x10) == 0 && u32(p.frames[0], 0x10) == 2,
          "type 12 toward PTDE: our player number in place of -1");
    Run unknown;
    Out q;
    check(unknown.to_ptde(d, q) == Verdict::Ok && q.frames.size() == 1 && q.frames[0].data == d.data,
          "type 12 toward PTDE before our number is known: as it came");
    Out s;
    check(r.to_ptde(frame(12, 0x10), s) == Verdict::Drop, "type 12 of another size dropped toward PTDE");
    Frame e = frame(12, 0x14);
    put32(e, 0x10, 3);
    Out o;
    check(r.to_dsr(e, o) == Verdict::Ok && o.frames.size() == 1 && o.frames[0].data == e.data,
          "type 12 toward Remastered unchanged");
}

void test_misc() {
    Run r;
    r.peer.host = true;
    Out o;
    check(r.to_dsr(frame(5, 4), o) == Verdict::Ok && o.frames.size() == 2 && o.frames[1].type == 68 &&
              o.frames[1].data.size() == 0x19, "type 5 from a PTDE host: an empty 68 follows");
    Out o2;
    check(r.to_dsr(frame(5, 4), o2) == Verdict::Ok && o2.frames.size() == 1, "type 68 only once");
    Out q;
    check(r.to_ptde(frame(75, 1), q) == Verdict::Ok && q.frames.empty() && q.replies.size() == 1 &&
              q.replies[0].type == 74 && q.replies[0].data.size() == 8 && u32(q.replies[0], 0) == 0,
          "type 75 to a PTDE member answered here with 74 {0}");
    for (uint32_t t : {13u, 32u, 36u}) {
        Out a, b;
        check(r.to_dsr(frame(t, 4), a) == Verdict::Drop && r.to_ptde(frame(t, 4), b) == Verdict::Drop,
              "types 13/32/36 dropped both ways");
    }
    for (uint32_t t : {60u, 64u, 66u, 69u, 73u}) {
        Out a;
        check(r.to_ptde(frame(t, 4), a) == Verdict::Drop, "Remastered-only type dropped toward PTDE");
    }
    Out p9;
    check(r.to_dsr(frame(9, 4), p9) == Verdict::Ok && p9.frames[0].data == frame(9, 4).data, "type 9 passes");
    // Type 3: entries in m13_00 (block 3); the place Remastered lacks... none in PTDE->DSR; DSR place 4 -> PTDE none.
    Frame t3 = frame(3, 0x60, 0);
    for (int i = 0; i < 8; ++i) put32(t3, i * 12, 0xFFFFFFFFu);
    put32(t3, 0, (3u << 11) | 4u);
    put32(t3, 12, (3u << 11) | 7u);
    Out o3;
    check(r.to_ptde(t3, o3) == Verdict::Ok && u32(o3.frames[0], 0) == 0xFFFFFFFFu && u32(o3.frames[0], 12) == ((3u << 11) | 6u),
          "type 3: Remastered-only enemy entry blanked, place 7 -> 6");
    Run plain;
    plain.t.set_world(World{[](int) -> uint32_t { return 0x0B000000u; }});
    Frame t53 = frame(53, 8);
    put32(t53, 0, 2);  // kind 2, the host's clock
    Out o53b;
    check(plain.to_dsr(t53, o53b) == Verdict::Ok && o53b.frames[0].data == t53.data,
          "type 53 passes unchanged in a map without remaps");
    check(Translator::remap_index(0x0A010000u, 2, 73, true) == 74 && Translator::remap_index(0x0A010000u, 2, 72, true) == 72 &&
              Translator::remap_index(0x0A010000u, 2, 73, false) == -1, "collision index m10_01");
}

// Types 20/21 (the enemy control lists), 48/49 (NPC summons) and 53 (a host's enemy SpEffects), decoded 2026-12-04:
// remapped in m13_00 (block 3) both ways instead of dropped while a remapped map is in use.
void test_handles_20_21_48_49_53() {
    Run r;
    const uint32_t ptde6 = (3u << 11) | 6u, dsr7 = (3u << 11) | 7u, dsr4 = (3u << 11) | 4u, burg = (1u << 11) | 9u;
    for (uint32_t type : {20u, 21u}) {
        Frame l = frame(type, 4 + 3 * 4, 0);
        put32(l, 0, 3);
        put32(l, 4, 0x01F40000u | ptde6);  // a bid: weight 500 << 16 | handle
        put32(l, 8, burg);
        put32(l, 12, (3u << 11) | 2u);
        Out a;
        check(r.to_dsr(l, a) == Verdict::Ok && a.frames.size() == 1 && a.frames[0].data.size() == 16 &&
                  u32(a.frames[0], 0) == 3 && u32(a.frames[0], 4) == (0x01F40000u | dsr7) &&
                  u32(a.frames[0], 8) == burg && u32(a.frames[0], 12) == ((3u << 11) | 2u),
              "types 20/21 PTDE -> Remastered in m13_00: place 6 -> 7, the weight and others kept");
        Frame d = frame(type, 4 + 3 * 4, 0);
        put32(d, 0, 3);
        put32(d, 4, dsr4);
        put32(d, 8, dsr7);
        put32(d, 12, burg);
        Out b;
        check(r.to_ptde(d, b) == Verdict::Ok && b.frames[0].data.size() == 12 && u32(b.frames[0], 0) == 2 &&
                  u32(b.frames[0], 4) == ptde6 && u32(b.frames[0], 8) == burg,
              "types 20/21 Remastered -> PTDE: the Remastered-only enemy left out, n 3 -> 2");
        Frame only = frame(type, 8, 0);
        put32(only, 0, 1);
        put32(only, 4, dsr4);
        Out c;
        check(r.to_ptde(only, c) == Verdict::Ok && c.frames[0].data.size() == 4 && u32(c.frames[0], 0) == 0,
              "types 20/21 with only a Remastered-only enemy: an empty list");
        Out e;
        check(r.to_dsr(frame(type, 7), e) == Verdict::Drop, "types 20/21 of a size that does not read dropped");
    }
    // 48 / 49: the NPC's character handle first (0x10000000 | block << 14 | place).
    const uint32_t chr_p6 = 0x10000000u | (3u << 14) | 6u, chr_d7 = 0x10000000u | (3u << 14) | 7u;
    Frame s48 = frame(48, 0x14);
    put32(s48, 0, chr_p6);
    Out o48;
    check(r.to_dsr(s48, o48) == Verdict::Ok && u32(o48.frames[0], 0) == chr_d7 &&
              std::memcmp(o48.frames[0].data.data() + 4, s48.data.data() + 4, 0x10) == 0,
          "type 48 PTDE -> Remastered: the NPC's handle place 6 -> 7, the rest kept");
    Frame s49 = frame(49, 8);
    put32(s49, 0, 0x10000000u | (3u << 14) | 4u);
    Out o49;
    check(r.to_ptde(s49, o49) == Verdict::Drop, "type 49 for the Remastered-only c1000_0003 dropped toward PTDE");
    put32(s49, 0, 0x10044001u);  // a player's character: block 17, no map
    Out o49b;
    check(r.to_ptde(s49, o49b) == Verdict::Ok && u32(o49b.frames[0], 0) == 0x10044001u,
          "type 49 for a player's character unchanged");
    Out o48b;
    check(r.to_dsr(frame(48, 8), o48b) == Verdict::Drop, "type 48 of another size dropped");
    // 53: kind 1 names the enemy (bits 14-29 of word 1), kind 0 a SpEffect for it (id bits 13-29).
    Frame k1 = frame(53, 8, 0);
    put32(k1, 0, 1);
    put32(k1, 4, 0xC0000000u | ptde6 << 14 | 0x1234u);
    Out o1;
    check(r.to_dsr(k1, o1) == Verdict::Ok && u32(o1.frames[0], 4) == (0xC0000000u | dsr7 << 14 | 0x1234u),
          "type 53 kind 1: place 6 -> 7, the other bits kept");
    put32(k1, 4, dsr4 << 14);
    Out o2;
    check(r.to_ptde(k1, o2) == Verdict::Ok && ((u32(o2.frames[0], 4) >> 14) & 0xFFFF) == 0xFFFF,
          "type 53 kind 1 for a Remastered-only enemy: names no block toward PTDE");
    Frame k0 = frame(53, 8, 0);
    put32(k0, 0, 0);
    put32(k0, 4, 7502u << 13 | 100u);  // Remastered-only SpEffect
    Out o3;
    check(r.to_ptde(k0, o3) == Verdict::Drop, "type 53 kind 0 with a Remastered-only SpEffect dropped toward PTDE");
    put32(k0, 4, 100u << 13 | 100u);
    Out o4;
    check(r.to_ptde(k0, o4) == Verdict::Ok && o4.frames[0].data == k0.data, "type 53 kind 0 passes");
    // 54, the end of a throw: {u16 the other character (0xFFFF none), u16 the character}, both remapped.
    Frame t54 = frame(54, 4);
    put16(t54, 0, static_cast<uint16_t>(ptde6));
    put16(t54, 2, static_cast<uint16_t>(ptde6 + 1));
    Out o54;
    check(r.to_dsr(t54, o54) == Verdict::Ok && u16(o54.frames[0], 0) == dsr7 && u16(o54.frames[0], 2) == dsr7 + 1,
          "type 54 PTDE -> Remastered: both handles remapped");
    put16(t54, 0, static_cast<uint16_t>(dsr4));
    put16(t54, 2, static_cast<uint16_t>(dsr7));
    Out o54b;
    check(r.to_ptde(t54, o54b) == Verdict::Ok && u16(o54b.frames[0], 0) == 0xFFFF && u16(o54b.frames[0], 2) == ptde6,
          "type 54 toward PTDE: a Remastered-only other character becomes none");
    put16(t54, 2, static_cast<uint16_t>(dsr4));
    Out o54c;
    check(r.to_ptde(t54, o54c) == Verdict::Drop, "type 54 for a Remastered-only character dropped toward PTDE");
}

// Types 19, 39 and 50: enemy net handles remapped as type 4's, both ways, and left alone in a map without remaps.
void test_handles_19_39_50() {
    Run r;  // m13_00 (block 3): PTDE place 6 = Remastered 7, Remastered 4 has no PTDE counterpart
    const uint32_t ptde6 = (3u << 11) | 6u, dsr7 = (3u << 11) | 7u, dsr4 = (3u << 11) | 4u;
    Frame t19 = frame(19, 0xC);
    put32(t19, 0, ptde6);
    Out a;
    check(r.to_dsr(t19, a) == Verdict::Ok && u32(a.frames[0], 0) == dsr7 && u16(a.frames[0], 4) == u16(t19, 4) &&
              u16(a.frames[0], 6) == u16(t19, 6),
          "type 19 PTDE -> Remastered in m13_00: place 6 -> 7, damage kept");
    put32(t19, 0, dsr7);
    Out b;
    check(r.to_ptde(t19, b) == Verdict::Ok && u32(b.frames[0], 0) == ptde6, "type 19 Remastered -> PTDE: place 7 -> 6");
    put32(t19, 0, dsr4);
    Out c;
    check(r.to_ptde(t19, c) == Verdict::Drop, "type 19 on a Remastered-only enemy dropped toward PTDE");
    Out d;
    check(r.to_dsr(frame(19, 0x10), d) == Verdict::Drop, "type 19 of another size dropped");
    Frame t39 = frame(39, 0x14);
    put16(t39, 0x10, static_cast<uint16_t>(ptde6));
    Out e;
    check(r.to_dsr(t39, e) == Verdict::Ok && u16(e.frames[0], 0x10) == static_cast<uint16_t>(dsr7) &&
              u32(e.frames[0], 8) == u32(t39, 8) && u32(e.frames[0], 0xC) == u32(t39, 0xC),
          "type 39 PTDE -> Remastered: handle +0x10 place 6 -> 7, record kept");
    put16(t39, 0x10, static_cast<uint16_t>(dsr7));
    Out g;
    check(r.to_ptde(t39, g) == Verdict::Ok && u16(g.frames[0], 0x10) == static_cast<uint16_t>(ptde6),
          "type 39 Remastered -> PTDE: place 7 -> 6");
    Frame t50 = frame(50, 0x24);
    put32(t50, 0, ptde6);
    Out h;
    check(r.to_dsr(t50, h) == Verdict::Ok && u32(h.frames[0], 0) == dsr7 && u32(h.frames[0], 0x20) == u32(t50, 0x20),
          "type 50 PTDE -> Remastered: place 6 -> 7, groups kept");
    put32(t50, 0, dsr4);
    Out k;
    check(r.to_ptde(t50, k) == Verdict::Drop, "type 50 on a Remastered-only enemy dropped toward PTDE");
    // A map without remaps (m11_00 everywhere): the handles pass as they are.
    Run plain;
    plain.t.set_world(World{[](int) -> uint32_t { return 0x0B000000u; }});
    const uint32_t h2 = (2u << 11) | 9u;
    put32(t19, 0, h2);
    put16(t39, 0x10, static_cast<uint16_t>(h2));
    put32(t50, 0, h2);
    Out m1, m2, m3, m4;
    check(plain.to_dsr(t19, m1) == Verdict::Ok && u32(m1.frames[0], 0) == h2 && plain.to_ptde(t19, m2) == Verdict::Ok &&
              u32(m2.frames[0], 0) == h2,
          "type 19 in a map without remaps: handle unchanged both ways");
    check(plain.to_dsr(t39, m3) == Verdict::Ok && u16(m3.frames[0], 0x10) == static_cast<uint16_t>(h2) &&
              plain.to_ptde(t50, m4) == Verdict::Ok && u32(m4.frames[0], 0) == h2,
          "types 39 and 50 in a map without remaps: handles unchanged");
}

// PTC's own messages (crossplay-design.md section 8): m13_00 enemies both ways (PTDE place 6 = Remastered 7,
// Remastered 4 none in PTDE), m10_01 floors (PTDE collision 73 = Remastered 74, Remastered 73 none in PTDE), and a map
// without remaps, where every message stays byte for byte.
template <typename T>
std::vector<uint8_t> msg_of(const T& m) {
    const auto* b = reinterpret_cast<const uint8_t*>(&m);
    return std::vector<uint8_t>(b, b + sizeof(m));
}
template <typename T>
T msg_as(const std::vector<uint8_t>& v) {
    T m{};
    std::memcpy(&m, v.data(), std::min(v.size(), sizeof(m)));
    return m;
}
std::vector<uint8_t> ptc_head(uint8_t type) {
    const protocol::Header h{protocol::kMagic, type};
    return msg_of(h);
}
void add32(std::vector<uint8_t>& v, uint32_t x) {
    const auto* b = reinterpret_cast<const uint8_t*>(&x);
    v.insert(v.end(), b, b + 4);
}
void add16(std::vector<uint8_t>& v, uint16_t x) {
    const auto* b = reinterpret_cast<const uint8_t*>(&x);
    v.insert(v.end(), b, b + 2);
}
uint32_t at32(const std::vector<uint8_t>& v, size_t at) {
    uint32_t x = 0;
    std::memcpy(&x, v.data() + at, 4);
    return x;
}
uint16_t at16(const std::vector<uint8_t>& v, size_t at) {
    uint16_t x = 0;
    std::memcpy(&x, v.data() + at, 2);
    return x;
}

void test_ptc_messages() {
    Run r;
    Run plain;
    plain.t.set_world(World{[](int) -> uint32_t { return 0x0B000000u; }});
    const uint32_t ptde6 = (3u << 11) | 6u, dsr7 = (3u << 11) | 7u, dsr4 = (3u << 11) | 4u, same2 = (3u << 11) | 2u;
    const uint32_t player = (27u << 11) | 1u;  // a player's block (none in the world): never remapped
    const size_t head = sizeof(protocol::Header);
    int left = 0;

    check(Translator::ptc_remaps(protocol::kNear) && Translator::ptc_remaps(protocol::kDeadList) &&
              !Translator::ptc_remaps(protocol::kFlags) && !Translator::ptc_remaps(protocol::kLoopPhase),
          "PTC types with places: kNear, kDeadList yes; kFlags, kLoopPhase (Anor Londo's lifts) no");

    // kNear: u16 n, n x u16 handles.
    std::vector<uint8_t> near = ptc_head(protocol::kNear);
    add16(near, 4);
    for (uint32_t h : {dsr7, dsr4, same2, player}) add16(near, static_cast<uint16_t>(h));
    std::vector<uint8_t> n1 = near;
    check(r.t.ptc_message(n1, false, nullptr, &left) == Verdict::Ok && left == 1 && n1.size() == near.size() - 2 &&
              at16(n1, head) == 3 && at16(n1, head + 2) == static_cast<uint16_t>(ptde6) &&
              at16(n1, head + 4) == static_cast<uint16_t>(same2) && at16(n1, head + 6) == static_cast<uint16_t>(player),
          "kNear to PTDE in m13_00: 7 -> 6, Remastered-only 4 left out, the count 3");
    std::vector<uint8_t> n2 = n1;
    check(r.t.ptc_message(n2, true, nullptr, &left) == Verdict::Ok && left == 0 && at16(n2, head) == 3 &&
              at16(n2, head + 2) == static_cast<uint16_t>(dsr7) && at16(n2, head + 4) == static_cast<uint16_t>(same2),
          "kNear from PTDE in m13_00: 6 -> 7, the rest kept");
    std::vector<uint8_t> n3 = near;
    check(plain.t.ptc_message(n3, false, nullptr, &left) == Verdict::Ok && n3 == near &&
              plain.t.ptc_message(n3, true, nullptr, &left) == Verdict::Ok && n3 == near,
          "kNear in a map without remaps: byte for byte both ways");
    std::vector<uint8_t> n4(near.begin(), near.end() - 1);
    check(r.t.ptc_message(n4, false, nullptr) == Verdict::Drop, "kNear shorter than its count dropped");

    // kHurtList: {'HURT', n}, n x {net handle, HP, max HP}.
    std::vector<uint8_t> hurt = ptc_head(protocol::kHurtList);
    add32(hurt, 0x54525548);
    add32(hurt, 2);
    for (uint32_t w : {dsr4, 100u, 400u, dsr7, 250u, 900u}) add32(hurt, w);
    std::vector<uint8_t> h1 = hurt;
    check(r.t.ptc_message(h1, false, nullptr, &left) == Verdict::Ok && left == 1 && h1.size() == hurt.size() - 12 &&
              at32(h1, head + 4) == 1 && at32(h1, head + 8) == ptde6 && at32(h1, head + 12) == 250 &&
              at32(h1, head + 16) == 900,
          "kHurtList to PTDE in m13_00: the health of Remastered's 7 on PTDE's 6, its 4 left out");
    std::vector<uint8_t> h2 = h1;
    check(r.t.ptc_message(h2, true, nullptr) == Verdict::Ok && at32(h2, head + 4) == 1 && at32(h2, head + 8) == dsr7 &&
              at32(h2, head + 12) == 250,
          "kHurtList from PTDE in m13_00: PTDE's 6 is Remastered's 7");
    std::vector<uint8_t> h3 = hurt;
    check(plain.t.ptc_message(h3, false, nullptr) == Verdict::Ok && h3 == hurt, "kHurtList without remaps: as it was");

    // kEventLead: one character.
    protocol::EventLeadMsg lead{};
    lead.h = protocol::Header{protocol::kMagic, protocol::kEventLead};
    lead.handle = ptde6;
    lead.entity = 1300100;
    lead.anim = 7000;
    std::vector<uint8_t> l1 = msg_of(lead);
    check(r.t.ptc_message(l1, true, nullptr) == Verdict::Ok && msg_as<protocol::EventLeadMsg>(l1).handle == dsr7 &&
              msg_as<protocol::EventLeadMsg>(l1).entity == 1300100 && msg_as<protocol::EventLeadMsg>(l1).anim == 7000,
          "kEventLead from PTDE: 6 -> 7, entity and animation kept");
    lead.handle = dsr4;
    std::vector<uint8_t> l2 = msg_of(lead);
    check(r.t.ptc_message(l2, false, nullptr) == Verdict::Drop,
          "kEventLead on a Remastered-only enemy dropped to PTDE");
    lead.handle = dsr7;
    std::vector<uint8_t> l3 = msg_of(lead), l4 = l3;
    check(plain.t.ptc_message(l3, false, nullptr) == Verdict::Ok && l3 == l4, "kEventLead without remaps: as it was");

    // kBulletAim: the target's handle (kind 1) and the caster's (caster 1).
    aimsync::Aim aim{};
    aim.param = 5000;
    aim.kind = 1;
    aim.net = static_cast<uint16_t>(dsr7);
    aim.caster = 1;
    aim.caster_net = static_cast<uint16_t>(same2);
    std::vector<uint8_t> a1 = ptc_head(protocol::kBulletAim);
    std::vector<uint8_t> ab = msg_of(aim);
    a1.insert(a1.end(), ab.begin(), ab.end());
    std::vector<uint8_t> a2 = a1;
    const bool a2_ok = r.t.ptc_message(a2, false, nullptr) == Verdict::Ok;
    aimsync::Aim got{};
    std::memcpy(&got, a2.data() + head, sizeof(got));
    check(a2_ok && got.net == static_cast<uint16_t>(ptde6) && got.caster_net == static_cast<uint16_t>(same2) &&
              got.param == 5000,
          "kBulletAim to PTDE: target 7 -> 6, caster 2 kept");
    aim.caster_net = static_cast<uint16_t>(dsr4);
    std::vector<uint8_t> a3 = ptc_head(protocol::kBulletAim);
    ab = msg_of(aim);
    a3.insert(a3.end(), ab.begin(), ab.end());
    check(r.t.ptc_message(a3, false, nullptr) == Verdict::Drop,
          "kBulletAim from a Remastered-only caster dropped to PTDE");
    aim.kind = 2;  // a player: `net` is not a handle
    aim.net = static_cast<uint16_t>(dsr4);
    aim.caster = 0;
    std::vector<uint8_t> a4 = ptc_head(protocol::kBulletAim);
    ab = msg_of(aim);
    a4.insert(a4.end(), ab.begin(), ab.end());
    std::vector<uint8_t> a5 = a4;
    check(r.t.ptc_message(a5, false, nullptr) == Verdict::Ok && a5 == a4, "kBulletAim at a player: no handle to remap");

    // kNpcPhantoms: character handles (0x10000000 | block << 14 | place), the unknown ones left out.
    protocol::NpcPhantomsMsg np{};
    np.h = protocol::Header{protocol::kMagic, protocol::kNpcPhantoms};
    np.count = 2;
    np.p[0].entity = 1300800;
    np.p[0].handle = 0x10000000u | (3u << 14) | 4u;
    np.p[1].entity = 1300801;
    np.p[1].handle = 0x10000000u | (3u << 14) | 7u;
    np.p[1].kind = 3;
    std::vector<uint8_t> p1 = msg_of(np);
    const bool p1_ok = r.t.ptc_message(p1, false, nullptr, &left) == Verdict::Ok && left == 1;
    const protocol::NpcPhantomsMsg np1 = msg_as<protocol::NpcPhantomsMsg>(p1);
    check(p1_ok && p1.size() == sizeof(np) && np1.count == 1 && np1.p[0].entity == 1300801 &&
              np1.p[0].handle == (0x10000000u | (3u << 14) | 6u) && np1.p[0].kind == 3 && np1.p[1].entity == 0 &&
              np1.p[1].handle == 0,
          "kNpcPhantoms to PTDE: place 7 -> 6 moved up, the Remastered-only one left out");
    std::vector<uint8_t> p2 = msg_of(np), p3 = p2;
    check(plain.t.ptc_message(p2, false, nullptr) == Verdict::Ok && p2 == p3, "kNpcPhantoms without remaps: as it was");

    // kDeadList: the game's "CHR " list; m13_00's 116 PTDE places are 117 in Remastered.
    std::vector<uint8_t> dead = ptc_head(protocol::kDeadList);
    add32(dead, 0x43485220);
    add32(dead, 0x10080300);
    add32(dead, 0x0D000000);
    add32(dead, 12 + 15);
    add32(dead, 116);
    std::vector<uint8_t> bits(15, 0);
    bits[0] = (1 << 3) | (1 << 4);
    bits[14] = 1 << 3;  // place 115
    dead.insert(dead.end(), bits.begin(), bits.end());
    add32(dead, 0x0B000000);  // m11_00: no remaps, copied
    add32(dead, 12 + 1);
    add32(dead, 3);
    dead.push_back(5);
    add32(dead, 0xFFFFFFFFu);
    add32(dead, 0);
    add32(dead, 0);
    std::vector<uint8_t> d1 = dead;
    const size_t set = head + 8;
    auto bit = [&](size_t i) { return (d1[set + 12 + i / 8] >> (i % 8)) & 1; };
    check(r.t.ptc_message(d1, true, nullptr) == Verdict::Ok && at32(d1, set + 8) == 117 && bit(3) && !bit(4) &&
              bit(5) && bit(116) && at32(d1, set + 27) == 0x0B000000 && at32(d1, set + 27 + 8) == 3 &&
              d1[set + 27 + 12] == 5,
          "kDeadList from PTDE in m13_00: 116 -> 117 places, the dead past 4 one further; m11_00 copied");
    std::vector<uint8_t> d2 = d1;
    check(r.t.ptc_message(d2, false, nullptr) == Verdict::Ok && d2 == dead, "kDeadList round trip");
    std::vector<uint8_t> d3 = dead;
    d3.pop_back();
    check(r.t.ptc_message(d3, true, nullptr) == Verdict::Drop, "kDeadList truncated dropped");

    // Floors: kInfo's (InfoMore6) and kSign's (SignFloorMsg), m10_01 collisions.
    protocol::InfoMore6 info{};
    info.more5.more4.more3.more2.more.info.h = protocol::Header{protocol::kMagic, protocol::kInfo};
    info.more5.floor_map = 0x0A010000;
    info.more5.floor_index = 73;
    std::vector<uint8_t> i1 = msg_of(info);
    const bool i1_ok = r.t.ptc_message(i1, true, nullptr) == Verdict::Ok;
    check(i1_ok && msg_as<protocol::InfoMore6>(i1).more5.floor_index == 74 &&
              msg_as<protocol::InfoMore6>(i1).more5.floor_map == 0x0A010000,
          "kInfo floor from PTDE in m10_01: collision 73 -> 74");
    std::vector<uint8_t> i2 = msg_of(info);
    const bool i2_ok = r.t.ptc_message(i2, false, nullptr) == Verdict::Ok;
    check(i2_ok && msg_as<protocol::InfoMore6>(i2).more5.floor_index == -1 &&
              msg_as<protocol::InfoMore6>(i2).more5.floor_map == -1,
          "kInfo floor to PTDE on Remastered-only collision 73: none");
    info.more5.floor_index = 12;
    std::vector<uint8_t> i3 = msg_of(info), i4 = i3;
    check(r.t.ptc_message(i3, false, nullptr) == Verdict::Ok && i3 == i4,
          "kInfo floor before the insertion: as it was");
    protocol::SignFloorMsg sign{};
    sign.m.h = protocol::Header{protocol::kMagic, protocol::kSign};
    sign.floor_map = 0x0A010000;
    sign.floor_index = 80;
    sign.tag = protocol::kSignFloorTag;
    std::vector<uint8_t> s1 = msg_of(sign);
    check(r.t.ptc_message(s1, false, nullptr) == Verdict::Ok && msg_as<protocol::SignFloorMsg>(s1).floor_index == 79,
          "kSign floor to PTDE in m10_01: collision 80 -> 79");
    sign.floor_map = 0x0B000000;
    std::vector<uint8_t> s2 = msg_of(sign), s3 = s2;
    check(r.t.ptc_message(s2, false, nullptr) == Verdict::Ok && s2 == s3,
          "kSign floor in a map without remaps: as it was");

    // Types without places pass untouched.
    std::vector<uint8_t> other = ptc_head(protocol::kLoopPhase);
    add32(other, 0x0F010000);
    add32(other, 1);
    std::vector<uint8_t> o1 = other;
    check(r.t.ptc_message(o1, false, nullptr) == Verdict::Ok && o1 == other, "kLoopPhase (entity ids) untouched");
}

// The design's other rows of section 8: Remastered-only entities and bullets dropped toward PTDE, floor items' floors
// (type 42 entries and kItemDrop) remapped, animation ids passed as they are.
// Remastered's own Catacombs bonfire (warp id 1302962, warp point 1300982) passes to PTDE as it is where a player
// stands or respawns (the PTDE build stands its player at its spot), and is named as 1302960 in kState; kHostWorld's
// warp bits lose its entry (bit 20) toward PTDE. Other bonfires, and the way in, are left alone.
void test_bonfires() {
    Run r;
    auto bonfire_at = [](const std::vector<uint8_t>& m, size_t at) { return static_cast<int32_t>(at32(m, at)); };
    check(Translator::ptde_bonfire(1302962) == 1302960 && Translator::ptde_bonfire(1302961) == 1302961 &&
              Translator::ptde_bonfire(-1) == -1,
          "ptde_bonfire: 1302962 -> 1302960, others kept");
    protocol::WelcomeMore2 w{};
    w.more.w.h.magic = protocol::kMagic;
    w.more.w.h.type = protocol::kWelcome;
    w.more.w.bonfire = 1302962;
    w.more.w.map = 0x0D000000;
    w.arrival = protocol::kArrivalBonfire;
    std::vector<uint8_t> wm(reinterpret_cast<const uint8_t*>(&w), reinterpret_cast<const uint8_t*>(&w) + sizeof(w));
    std::vector<uint8_t> w1 = wm;
    check(!Translator::ptc_remaps(protocol::kWelcome) && r.t.ptc_message(w1, false, nullptr) == Verdict::Ok && w1 == wm,
          "kWelcome to PTDE: the host's bonfire 1302962 as it is (the PTDE build stands its player there)");
    std::vector<uint8_t> w2 = wm;
    check(r.t.ptc_message(w2, true, nullptr) == Verdict::Ok && w2 == wm, "kWelcome from PTDE: unchanged");
    protocol::HomewardMsg h{};
    h.h.magic = protocol::kMagic;
    h.h.type = protocol::kHomeward;
    h.bonfire = 1302962;
    h.bone = 1;
    std::vector<uint8_t> hm(reinterpret_cast<const uint8_t*>(&h), reinterpret_cast<const uint8_t*>(&h) + sizeof(h));
    const std::vector<uint8_t> hm0 = hm;
    check(!Translator::ptc_remaps(protocol::kHomeward) && !Translator::ptc_remaps(protocol::kCutFollow) &&
              r.t.ptc_message(hm, false, nullptr) == Verdict::Ok && hm == hm0,
          "kHomeward (and kCutFollow) to PTDE: 1302962 as it is, the trip's cost kept");
    protocol::StateMsg st{};
    st.h.magic = protocol::kMagic;
    st.h.type = protocol::kState;
    st.bonfire = 1022960;
    std::vector<uint8_t> sm(reinterpret_cast<const uint8_t*>(&st), reinterpret_cast<const uint8_t*>(&st) + sizeof(st));
    std::vector<uint8_t> s1 = sm;
    check(r.t.ptc_message(s1, false, nullptr) == Verdict::Ok && s1 == sm,
          "kState to PTDE with Firelink's bonfire: unchanged");
    st.bonfire = 1302962;
    std::vector<uint8_t> s2(reinterpret_cast<const uint8_t*>(&st), reinterpret_cast<const uint8_t*>(&st) + sizeof(st));
    std::vector<uint8_t> s3 = s2;
    check(Translator::ptc_remaps(protocol::kState) && r.t.ptc_message(s2, false, nullptr) == Verdict::Ok &&
              bonfire_at(s2, offsetof(protocol::StateMsg, bonfire)) == 1302960 && s2.size() == sizeof(st) &&
              r.t.ptc_message(s3, true, nullptr) == Verdict::Ok &&
              bonfire_at(s3, offsetof(protocol::StateMsg, bonfire)) == 1302962,
          "kState to PTDE: the host's last bonfire 1302962 -> 1302960; from PTDE unchanged");
    for (uint8_t t : {protocol::kBonfireWarp, protocol::kTravel}) {
        std::vector<uint8_t> b = ptc_head(t);
        add32(b, 1300982);
        b.push_back(0);
        const std::vector<uint8_t> b0 = b;
        check(!Translator::ptc_remaps(t) && r.t.ptc_message(b, false, nullptr) == Verdict::Ok && b == b0,
              "kBonfireWarp / kTravel to PTDE: the warp point 1300982 as it is");
    }
    protocol::HostWorldMsg hw{};
    hw.h.magic = protocol::kMagic;
    hw.h.type = protocol::kHostWorld;
    hw.lordvessel = 1;
    hw.warps = 0x1FFFFF;
    hw.keys = 1;
    hw.key[0] = 2001;
    std::vector<uint8_t> hwm(reinterpret_cast<const uint8_t*>(&hw), reinterpret_cast<const uint8_t*>(&hw) + sizeof(hw));
    std::vector<uint8_t> hw1 = hwm, hw2 = hwm;
    check(Translator::ptc_remaps(protocol::kHostWorld) && r.t.ptc_message(hw1, false, nullptr) == Verdict::Ok &&
              at32(hw1, offsetof(protocol::HostWorldMsg, warps)) == 0xFFFFFu && hw1.size() == hwm.size() &&
              hw1[offsetof(protocol::HostWorldMsg, lordvessel)] == 1 &&
              at32(hw1, offsetof(protocol::HostWorldMsg, key)) == 2001u &&
              r.t.ptc_message(hw2, true, nullptr) == Verdict::Ok && hw2 == hwm,
          "kHostWorld to PTDE: warp bit 20 (Remastered's own bonfire) cleared, the rest kept; from PTDE unchanged");
    // Lights, Kindles and the host's kindling name the bonfire's object: Remastered's own (1301962) is left out.
    for (uint8_t t : {protocol::kBonfireLit, protocol::kBonfireKindle}) {
        std::vector<uint8_t> b = ptc_head(t);
        add32(b, 1301962);
        std::vector<uint8_t> b2 = b;
        check(Translator::ptc_remaps(t) && r.t.ptc_message(b, false, nullptr) == Verdict::Drop &&
                  r.t.ptc_message(b2, true, nullptr) == Verdict::Ok,
              "kBonfireLit / kBonfireKindle of Remastered's own bonfire: dropped toward PTDE only");
        std::vector<uint8_t> c = ptc_head(t);
        add32(c, 1301960);
        const std::vector<uint8_t> c0 = c;
        check(r.t.ptc_message(c, false, nullptr) == Verdict::Ok && c == c0,
              "kBonfireLit / kBonfireKindle of the Catacombs' first bonfire: unchanged");
    }
    auto points = [](std::vector<uint8_t>& m, int32_t object, int16_t a) {
        add32(m, static_cast<uint32_t>(object));
        add32(m, static_cast<uint16_t>(a));  // a, b 0
        add32(m, 1);                         // level 1, pad
    };
    std::vector<uint8_t> k = ptc_head(protocol::kBonfires);
    points(k, 1021960, 20);
    points(k, 1301962, 10);
    points(k, 1301960, 10);
    const std::vector<uint8_t> k0 = k;
    int left = 0;
    const size_t first = sizeof(protocol::Header);
    check(Translator::ptc_remaps(protocol::kBonfires) && r.t.ptc_message(k, false, nullptr, &left) == Verdict::Ok &&
              left == 1 && k.size() == first + 24 && bonfire_at(k, first) == 1021960 &&
              bonfire_at(k, first + 12) == 1301960 && at32(k, first + 16) == 10,
          "kBonfires to PTDE: Remastered's own bonfire's record left out, the others kept in order");
    std::vector<uint8_t> k2 = k0;
    check(r.t.ptc_message(k2, true, nullptr, &left) == Verdict::Ok && k2 == k0 && left == 0,
          "kBonfires from PTDE: unchanged");
    std::vector<uint8_t> k3 = ptc_head(protocol::kBonfires);
    check(r.t.ptc_message(k3, false, nullptr) == Verdict::Ok && k3.size() == sizeof(protocol::Header),
          "kBonfires with no records: unchanged");
}

void test_ptc_entities_bullets_floors() {
    Run r;
    Run plain;
    plain.t.set_world(World{[](int) -> uint32_t { return 0x0B000000u; }});
    const uint32_t same2 = (3u << 11) | 2u;
    int left = 0;

    check(Translator::entity_in_ptde(1300100) && !Translator::entity_in_ptde(1300962) &&
              !Translator::entity_in_ptde(1210666) && Translator::entity_in_ptde(1210667) &&
              !Translator::entity_in_ptde(1609999) && Translator::entity_in_ptde(-1),
          "Remastered-only entities: m13_00 1300962, m12_01 1210661-666, m16_00 1609999; -1 is none");

    // kAnimDone: dropped toward PTDE for a Remastered-only character; its animation id (9180) passes.
    protocol::AnimDoneMsg done{};
    done.h = protocol::Header{protocol::kMagic, protocol::kAnimDone};
    done.entity = 1300962;
    done.anim = 9180;
    std::vector<uint8_t> d1 = msg_of(done), d2 = d1;
    check(r.t.ptc_message(d1, false, nullptr) == Verdict::Drop,
          "kAnimDone on a Remastered-only character dropped to PTDE");
    check(r.t.ptc_message(d2, true, nullptr) == Verdict::Ok && d2 == msg_of(done), "kAnimDone from PTDE: as it was");
    done.entity = 1300100;
    std::vector<uint8_t> d3 = msg_of(done);
    check(r.t.ptc_message(d3, false, nullptr) == Verdict::Ok && d3 == msg_of(done),
          "kAnimDone to PTDE with animation 9180: as it was (no receiver plays it)");

    // kEventLead: a Remastered-only entity is dropped toward PTDE even where its handle passes; animation 9180 passes.
    protocol::EventLeadMsg lead{};
    lead.h = protocol::Header{protocol::kMagic, protocol::kEventLead};
    lead.handle = same2;
    lead.entity = 1210661;
    lead.anim = 9181;
    std::vector<uint8_t> l1 = msg_of(lead);
    check(r.t.ptc_message(l1, false, nullptr) == Verdict::Drop, "kEventLead naming entity 1210661 dropped to PTDE");
    lead.entity = 1300100;
    std::vector<uint8_t> l2 = msg_of(lead);
    check(r.t.ptc_message(l2, false, nullptr) == Verdict::Ok && l2 == msg_of(lead),
          "kEventLead with animation 9181 to PTDE: as it was");

    // kNpcPhantoms: an entry naming a Remastered-only entity is left out toward PTDE, kept from PTDE.
    protocol::NpcPhantomsMsg np{};
    np.h = protocol::Header{protocol::kMagic, protocol::kNpcPhantoms};
    np.count = 2;
    np.p[0].entity = 1210662;
    np.p[0].handle = 0xFFFFFFFFu;
    np.p[1].entity = 6000;
    np.p[1].handle = 0xFFFFFFFFu;
    std::vector<uint8_t> p1 = msg_of(np), p2 = p1;
    const bool p1_ok = r.t.ptc_message(p1, false, nullptr, &left) == Verdict::Ok && left == 1;
    const protocol::NpcPhantomsMsg np1 = msg_as<protocol::NpcPhantomsMsg>(p1);
    check(p1_ok && np1.count == 1 && np1.p[0].entity == 6000,
          "kNpcPhantoms to PTDE: the entry of Remastered-only 1210662 left out");
    check(r.t.ptc_message(p2, true, nullptr) == Verdict::Ok && p2 == msg_of(np), "kNpcPhantoms from PTDE: as it was");

    // kBulletAim: Remastered's own bullet 10099 has no copy in PTDE.
    aimsync::Aim aim{};
    aim.param = 10099;
    std::vector<uint8_t> a1 = ptc_head(protocol::kBulletAim);
    std::vector<uint8_t> ab = msg_of(aim);
    a1.insert(a1.end(), ab.begin(), ab.end());
    std::vector<uint8_t> a2 = a1, a3 = a1;
    check(r.t.ptc_message(a2, false, nullptr) == Verdict::Drop,
          "kBulletAim of Remastered-only bullet 10099 dropped to PTDE");
    check(plain.t.ptc_message(a3, true, nullptr) == Verdict::Ok && a3 == a1,
          "kBulletAim of bullet 10099 from PTDE: as it was");

    // Type 42 entries: the floor id (block << 20 | place among the block's collisions) in m10_01 (block 1).
    Frame e = frame(42, 4 + 0x9C, 0);
    put16(e, 0, 1);
    put16(e, 2, 4);
    put32(e, 4, 0x61);
    put32(e, 4 + 0x20, (1u << 20) | 74u);
    Out o1;
    check(r.to_ptde(e, o1) == Verdict::Ok && u32(o1.frames[0], 4 + 0x20) == ((1u << 20) | 73u),
          "type 42/4 to PTDE in m10_01: floor collision 74 -> 73");
    Out o2;
    check(r.to_dsr(o1.frames[0], o2) == Verdict::Ok && u32(o2.frames[0], 4 + 0x20) == ((1u << 20) | 74u),
          "type 42/4 from PTDE in m10_01: floor collision 73 -> 74");
    put32(e, 4 + 0x20, (1u << 20) | 73u);
    Out o3;
    check(r.to_ptde(e, o3) == Verdict::Ok && u32(o3.frames[0], 4 + 0x20) == ((1u << 20) | 73u),
          "type 42/4 on Remastered-only collision 73: its id kept (the block is what the item managers read)");
    put32(e, 4 + 0x20, (2u << 20) | 90u);
    Out o4, o5;
    check(r.to_ptde(e, o4) == Verdict::Ok && u32(o4.frames[0], 4 + 0x20) == ((2u << 20) | 90u) &&
              plain.to_ptde(e, o5) == Verdict::Ok && u32(o5.frames[0], 4 + 0x20) == ((2u << 20) | 90u),
          "type 42/4 floor in a block without remaps: as it was");

    // kItemDrop: PTC's copy of the same entry.
    protocol::ItemDropMsg drop{};
    drop.h = protocol::Header{protocol::kMagic, protocol::kItemDrop};
    drop.map = 0x0A010000;
    const uint32_t f73 = (1u << 20) | 73u, f74 = (1u << 20) | 74u;
    std::memcpy(drop.entry + 0x20, &f73, 4);
    std::vector<uint8_t> i1 = msg_of(drop);
    uint32_t got = 0;
    const bool i1_ok = r.t.ptc_message(i1, true, nullptr) == Verdict::Ok;
    std::memcpy(&got, i1.data() + offsetof(protocol::ItemDropMsg, entry) + 0x20, 4);
    check(i1_ok && got == f74 && i1.size() == sizeof(drop), "kItemDrop from PTDE in m10_01: floor collision 73 -> 74");
    std::vector<uint8_t> i2 = i1;
    check(r.t.ptc_message(i2, false, nullptr) == Verdict::Ok && i2 == msg_of(drop), "kItemDrop round trip");
    std::vector<uint8_t> i3 = msg_of(drop);
    check(plain.t.ptc_message(i3, true, nullptr) == Verdict::Ok && i3 == msg_of(drop),
          "kItemDrop without remaps: as it was");
}

// A PTDE replay of `frames` frames: count, two words, frames, the look (ChrBodyScale's table at +0x58), a name.
std::vector<uint8_t> ptde_replay(uint32_t frames) {
    std::vector<uint8_t> r(pullitems::replay_size(true, frames));
    for (size_t i = 0; i < r.size(); ++i) r[i] = static_cast<uint8_t>(i * 7 + 3);
    std::memcpy(r.data(), &frames, 4);
    const size_t look = pullitems::kReplayHead + frames * pullitems::kPtdeFrame;
    const uint32_t table = pullitems::kPtdeBodyScaleVtable;
    std::memcpy(r.data() + look + pullitems::kLookScaleAt, &table, 4);
    uint8_t* name = r.data() + look + pullitems::kPtdeLook;
    std::memset(name, 0, pullitems::kReplayName);
    const char16_t text[] = u"Solaire";
    std::memcpy(name, text, sizeof(text));
    return r;
}

void test_stains() {
    const uint8_t wiki[] = {'W', 'i', 'k', 'i', 'p', 'e', 'd', 'i', 'a'};
    check(pullitems::adler32(wiki, sizeof(wiki)) == 0x11E60398u, "Adler-32 of \"Wikipedia\"");
    const std::vector<uint8_t> p = ptde_replay(3);
    check(p.size() == 0x9E + 3 * 0x10 && pullitems::replay_frames(true, p.data(), p.size()) == 3, "PTDE replay read");
    uint8_t d[pullitems::kReplayMax] = {};
    const size_t dn = pullitems::replay_to_dsr(p.data(), 3, d);
    const size_t look = pullitems::kReplayHead + 3 * pullitems::kDsrFrame;
    check(dn == 0x9A + 3 * 0x14 && pullitems::replay_frames(false, d, dn) == 3, "replay to Remastered: 0x14 a frame");
    check(std::memcmp(d + pullitems::kReplayHead + pullitems::kDsrFrame, p.data() + pullitems::kReplayHead +
                      pullitems::kPtdeFrame, pullitems::kPtdeFrame) == 0 &&
              d[pullitems::kReplayHead + 0x10] == 0 && d[pullitems::kReplayHead + 0x13] == 0,
          "replay frames copied, Remastered's last four bytes 0");
    const size_t plook = pullitems::kReplayHead + 3 * pullitems::kPtdeFrame;
    check(std::memcmp(d + look + pullitems::kLookScaleAt, p.data() + plook + pullitems::kLookScaleAt + 4, 0x14) == 0,
          "body scale moved up over PTDE's table");
    uint8_t back[pullitems::kReplayMax] = {};
    const size_t bn = pullitems::replay_to_ptde(d, 3, back);
    check(bn == p.size() && std::memcmp(back, p.data(), bn) == 0, "replay round trip (PTDE's table put back)");

    uint8_t z[pullitems::kReplayMax + 16];
    const size_t zn = pullitems::zlib_store(p.data(), p.size(), z);
    uint8_t u[pullitems::kReplayMax] = {};
    check(zn == p.size() + 11 && z[0] == 0x78 && z[1] == 0x01 && z[2] == 0x01, "zlib stored stream");
    check(pullitems::zlib_unstore(z, zn, u, sizeof(u)) == p.size() && std::memcmp(u, p.data(), p.size()) == 0,
          "zlib stored stream read back");
    check(pullitems::zlib_unstore(z, zn - 1, u, sizeof(u)) == 0, "zlib stream cut short refused");
    z[2] = 0x03;  // a fixed-Huffman block
    check(pullitems::zlib_unstore(z, zn, u, sizeof(u)) == 0, "zlib compressed block refused");
    z[2] = 0x01;
    z[20] ^= 1;
    check(pullitems::zlib_unstore(z, zn, u, sizeof(u)) == 0, "zlib stream with a wrong Adler-32 refused");
    check(pullitems::zlib_unstore(z, zn, u, 10) == 0, "zlib stream larger than its room refused");

    const uint64_t me = 0x0110000135EBA8D0ull;
    uint8_t head[pullitems::kStainRawAt] = {};
    pullitems::put_author(head, me);
    const uint64_t id = 77;
    const uint32_t map = 0x0A010000;
    const float place[4] = {-47.9f, -21.8f, -35.6f, 1.5f};
    std::memcpy(head + pullitems::kIdAt, &id, 8);
    std::memcpy(head + pullitems::kMapAt, &map, 4);
    std::memcpy(head + pullitems::kPosAt, place, 16);
    std::vector<uint8_t> s(pullitems::kStainHead + p.size() + 11);
    s.resize(pullitems::make_stain(head, p.data(), p.size(), s.data()));
    check(s.size() == 0x34 + 0x9E + 3 * 0x10 + 11 && pullitems::stain_ok(s.data(), s.size(), me), "bloodstain made");
    check(!pullitems::stain_ok(s.data(), s.size(), me + 1), "bloodstain of another author refused");
    check(!pullitems::stain_ok(s.data(), s.size() - 1, me), "bloodstain cut short refused");
    std::vector<uint8_t> sa = s;
    check(pullitems::stain_area(sa.data(), sa.size()) == 0, "bloodstain with no area behind it: none");
    pullitems::put_area(sa, 101010);
    uint8_t ra[pullitems::kReplayMax] = {};
    check(sa.size() == s.size() + 4 && pullitems::stain_ok(sa.data(), sa.size(), me) &&
              pullitems::stain_area(sa.data(), sa.size()) == 101010 &&
              pullitems::stain_body(sa.data(), sa.size()) == s.size() &&
              pullitems::stain_replay(sa.data(), sa.size(), ra) == 3,
          "bloodstain with its area behind it (2026-12-04): checked, its replay read, the body without it");
    sa.push_back(0);
    check(!pullitems::stain_ok(sa.data(), sa.size(), me), "bloodstain with five bytes behind its replay refused");
    std::vector<uint8_t> wrap(s.begin(), s.begin() + pullitems::kStainHead + 3);
    const uint32_t huge = 0xFFFFFFFFu;  // 0x34 + it wraps to 0x33 in a 32-bit size_t, 4 short of these 0x37 bytes
    std::memcpy(wrap.data() + pullitems::kStainSizeAt, &huge, 4);
    check(pullitems::stain_body(wrap.data(), wrap.size()) == 0 && !pullitems::stain_ok(wrap.data(), wrap.size(), me),
          "bloodstain whose compressed size runs past its end refused");
    const std::vector<uint8_t> big = ptde_replay(pullitems::kReplayFramesMax);
    std::vector<uint8_t> sb(pullitems::kStainHead + big.size() + 11);
    sb.resize(pullitems::make_stain(head, big.data(), big.size(), sb.data()));
    check(sb.size() <= protocol::kNetExtraMax && pullitems::stain_ok(sb.data(), sb.size(), me),
          "bloodstain of 0x1C frames within NetExtra's 0x400 bytes");
    std::vector<uint8_t> over = ptde_replay(pullitems::kReplayFramesMax + 1);
    std::vector<uint8_t> so(pullitems::kStainHead + over.size() + 11);
    so.resize(pullitems::make_stain(head, over.data(), over.size(), so.data()));
    check(!pullitems::stain_ok(so.data(), so.size(), me), "bloodstain of 0x1D frames refused");
    std::vector<uint8_t> lie = p;
    const uint32_t more = 4;
    std::memcpy(lie.data(), &more, 4);  // four frames claimed, three there
    std::vector<uint8_t> sl(pullitems::kStainHead + lie.size() + 11);
    sl.resize(pullitems::make_stain(head, lie.data(), lie.size(), sl.data()));
    check(!pullitems::stain_ok(sl.data(), sl.size(), me), "bloodstain whose frame count is not its size refused");
    std::vector<uint8_t> noname = p;
    std::memset(noname.data() + noname.size() - pullitems::kReplayName, 'A', pullitems::kReplayName);
    std::vector<uint8_t> sn(pullitems::kStainHead + noname.size() + 11);
    sn.resize(pullitems::make_stain(head, noname.data(), noname.size(), sn.data()));
    check(!pullitems::stain_ok(sn.data(), sn.size(), me), "bloodstain whose name has no end refused");
    std::vector<uint8_t> far = s;
    const float nan = std::numeric_limits<float>::quiet_NaN();
    std::memcpy(far.data() + pullitems::kPosAt, &nan, 4);
    check(!pullitems::stain_ok(far.data(), far.size(), me), "bloodstain at no place refused");
    std::vector<uint8_t> bad_map = s;
    const uint32_t m99 = 0x63000000;
    std::memcpy(bad_map.data() + pullitems::kMapAt, &m99, 4);
    check(!pullitems::stain_ok(bad_map.data(), bad_map.size(), me), "bloodstain of no map refused");
}

// A wandering ghost: a bloodstain's layout with two bytes (its seconds and plays) where the facing was.
void test_ghosts() {
    const std::vector<uint8_t> p = ptde_replay(5);
    const uint64_t me = 0x0110000135EBA8D0ull;
    uint8_t head[pullitems::kStainRawAt] = {};
    pullitems::put_author(head, me);
    const uint64_t id = 0x1234567890ull;
    const uint32_t map = 0x0E010000;
    const float place[3] = {12.5f, -30.0f, 140.25f};
    std::memcpy(head + pullitems::kIdAt, &id, 8);
    std::memcpy(head + pullitems::kMapAt, &map, 4);
    std::memcpy(head + pullitems::kPosAt, place, 12);
    head[pullitems::kGhostTimeAt] = 40;
    head[pullitems::kGhostCountAt] = 8;
    std::vector<uint8_t> g(pullitems::kStainHead + p.size() + 11);
    g.resize(pullitems::make_stain(head, p.data(), p.size(), g.data()));
    check(g.size() == 0x34 + 0x9E + 5 * 0x10 + 11 && pullitems::ghost_ok(g.data(), g.size(), me), "ghost made");
    check(g[0x28] == 40 && g[0x29] == 8 && g[0x2A] == 0 && g[0x2B] == 0, "ghost's seconds and plays at +0x28 / +0x29");
    uint8_t r[pullitems::kReplayMax] = {};
    check(pullitems::stain_replay(g.data(), g.size(), r) == 5 && std::memcmp(r, p.data(), p.size()) == 0,
          "ghost's replay read back");
    check(!pullitems::ghost_ok(g.data(), g.size(), me + 1), "ghost of another author refused");
    {
        // The look's line: the equipment ids where the look keeps them (+8 behind the frames).
        std::vector<uint8_t> q = p;
        const size_t look = pullitems::kReplayHead + 5 * pullitems::kPtdeFrame;
        const int32_t helm = 10000, bare = -1;
        std::memcpy(q.data() + look + 8 + 8 * 4, &helm, 4);
        std::memcpy(q.data() + look + 8 + 19 * 4, &bare, 4);
        std::vector<uint8_t> h(pullitems::kStainHead + q.size() + 11);
        h.resize(pullitems::make_stain(head, q.data(), q.size(), h.data()));
        char t[512];
        pullitems::look_text(h.data(), h.size(), t, sizeof(t));
        const std::string s = t;
        check(s.find("protectors 10000 ") != std::string::npos && s.find(" -1, body") != std::string::npos,
              "ghost's look line: slot 8 and slot 19 where the look has them");
        pullitems::look_text(h.data(), h.size() - 1, t, sizeof(t));
        check(t[0] == 0, "ghost's look line: none for a replay cut short");
    }
    check(!pullitems::ghost_ok(g.data(), g.size() - 1, me), "ghost cut short refused");
    std::vector<uint8_t> no_time = g;
    no_time[pullitems::kGhostTimeAt] = 0;
    check(!pullitems::ghost_ok(no_time.data(), no_time.size(), me), "ghost of no seconds refused");
    std::vector<uint8_t> no_plays = g;
    no_plays[pullitems::kGhostCountAt] = 0;
    check(!pullitems::ghost_ok(no_plays.data(), no_plays.size(), me), "ghost of no plays refused");
    std::vector<uint8_t> far = g;
    const float inf = std::numeric_limits<float>::infinity();
    std::memcpy(far.data() + pullitems::kPosAt + 8, &inf, 4);
    check(!pullitems::ghost_ok(far.data(), far.size(), me), "ghost at no place refused");
    std::vector<uint8_t> no_id = g;
    std::memset(no_id.data() + pullitems::kIdAt, 0, 8);
    check(!pullitems::ghost_ok(no_id.data(), no_id.size(), me), "ghost of no id refused");
    const std::vector<uint8_t> big = ptde_replay(pullitems::kReplayFramesMax);
    std::vector<uint8_t> gb(pullitems::kStainHead + big.size() + 11);
    gb.resize(pullitems::make_stain(head, big.data(), big.size(), gb.data()));
    check(gb.size() <= protocol::kNetExtraMax && pullitems::ghost_ok(gb.data(), gb.size(), me),
          "ghost of 0x1C frames within NetExtra's 0x400 bytes");
    std::vector<uint8_t> lie = p;
    const uint32_t fewer = 2;
    std::memcpy(lie.data(), &fewer, 4);  // two frames claimed, five there
    std::vector<uint8_t> gl(pullitems::kStainHead + lie.size() + 11);
    gl.resize(pullitems::make_stain(head, lie.data(), lie.size(), gl.data()));
    check(!pullitems::ghost_ok(gl.data(), gl.size(), me), "ghost whose frame count is not its size refused");
    // Remastered's form and back, as each side converts it.
    uint8_t d[pullitems::kReplayMax] = {}, back[pullitems::kReplayMax] = {};
    const size_t dn = pullitems::replay_to_dsr(r, 5, d);
    const size_t bn = pullitems::replay_to_ptde(d, pullitems::replay_frames(false, d, dn), back);
    check(bn == p.size() && std::memcmp(back, p.data(), bn) == 0, "ghost's replay round trip through Remastered's");
}

// A curse statue: PTDE's 0x30-byte node packet, carried as it is.
void test_statues() {
    const uint64_t me = 0x0110000135EBA8D0ull;
    uint8_t s[pullitems::kStatueSize] = {};
    pullitems::put_author(s, me);
    const uint64_t id = 0xABCDEF01ull;
    const uint32_t map = 0x0D010000;
    const float place[4] = {-120.5f, -15.25f, 88.0f, -2.5f};
    std::memcpy(s + pullitems::kIdAt, &id, 8);
    std::memcpy(s + pullitems::kMapAt, &map, 4);
    std::memcpy(s + pullitems::kPosAt, place, 16);
    check(pullitems::statue_ok(s, sizeof(s), me), "statue made");
    check(pullitems::kAngleAt == 0x28 && pullitems::kStatueSize == 0x30, "statue's facing at +0x28, 0x30 bytes");
    check(!pullitems::statue_ok(s, sizeof(s), me + 1), "statue of another author refused");
    check(!pullitems::statue_ok(s, sizeof(s) - 1, me), "statue cut short refused");
    check(pullitems::statue_area(s, sizeof(s)) == 0, "statue with no area behind it: none");
    uint8_t longer[pullitems::kStatueSize + 4] = {};
    std::memcpy(longer, s, sizeof(s));
    const int32_t area = 131000;
    std::memcpy(longer + pullitems::kStatueSize, &area, 4);
    check(pullitems::statue_ok(longer, sizeof(longer), me) && pullitems::statue_area(longer, sizeof(longer)) == 131000,
          "statue with its area behind it (2026-12-04)");
    check(!pullitems::statue_ok(longer, sizeof(longer) - 2, me), "statue of the wrong size refused");
    uint8_t bad[pullitems::kStatueSize];
    std::memcpy(bad, s, sizeof(s));
    const float nan = std::numeric_limits<float>::quiet_NaN();
    std::memcpy(bad + pullitems::kAngleAt, &nan, 4);
    check(!pullitems::statue_ok(bad, sizeof(bad), me), "statue of no facing refused");
    std::memcpy(bad, s, sizeof(s));
    const uint32_t none = 0xFFFFFFFF;
    std::memcpy(bad + pullitems::kMapAt, &none, 4);
    check(!pullitems::statue_ok(bad, sizeof(bad), me), "statue of no map refused");
    std::memcpy(bad, s, sizeof(s));
    std::memset(bad + pullitems::kIdAt, 0, 8);
    check(!pullitems::statue_ok(bad, sizeof(bad), me), "statue of no id refused");
}

// Our own message as the game keeps it (a write request: PTDE 0xBDE060, Remastered's the same up to +0x38), put into
// the node packet's layout. xplay21h: PTDE sent the request's first 0x34 bytes as they were, 4 bytes off from the
// place on, and no own message passed the check.
void test_message_request() {
    const uint64_t me = 0x0110000140B556CEull;
    uint8_t r[0x40] = {};
    pullitems::put_author(r, me);
    const uint64_t id = 0x0000000100000007ull;
    const uint32_t map = 0x0A010000, extra = 0xFFFFFFFF;
    const float place[3] = {41.25f, -3.5f, 102.75f}, angle = 1.5f;
    const uint16_t text[4] = {10010, 0xFFFF, 0, 0};  // "Here!" (no word), no ratings
    std::memcpy(r + 0x10, &id, 8);
    std::memcpy(r + 0x18, &map, 4);
    std::memcpy(r + 0x1C, &extra, 4);
    std::memcpy(r + 0x20, place, 12);
    std::memcpy(r + 0x2C, &angle, 4);
    std::memcpy(r + 0x30, text, 8);
    uint8_t m[pullitems::kMessageSize] = {};
    pullitems::message_from_request(r, m);
    check(pullitems::message_ok(m, sizeof(m), me), "own request into a message");
    float got[3] = {}, a = 0;
    uint16_t t = 0;
    std::memcpy(got, m + pullitems::kPosAt, 12);
    std::memcpy(&a, m + pullitems::kAngleAt, 4);
    std::memcpy(&t, m + pullitems::kTemplateAt, 2);
    check(std::memcmp(m, r, 0x1C) == 0 && got[0] == place[0] && got[1] == place[1] && got[2] == place[2] &&
              a == angle && t == 10010,
          "own request: author, id, map, place, facing and text where the packet has them");
    // The request's first 0x34 bytes as they were (up to the fix): the u32 at +0x1C read as x (-1: no number).
    check(!pullitems::message_ok(r, pullitems::kMessageSize, me), "own request taken as a packet refused");
    const uint16_t word_text[2] = {10000, 30005};  // "**** ahead" with a word
    std::memcpy(r + 0x30, word_text, 4);
    pullitems::message_from_request(r, m);
    check(pullitems::message_ok(m, sizeof(m), me), "own request with a word into a message");
    // The area behind it (2026-12-04): none, one, a negative MSB id, and -1 / -2 (none to the game either).
    std::vector<uint8_t> v(m, m + sizeof(m));
    pullitems::put_area(v, 0);
    check(v.size() == pullitems::kMessageSize && pullitems::message_area(v.data(), v.size()) == 0,
          "message area: none put, none read (a build before 2026-12-04 sends this)");
    pullitems::put_area(v, 101010);
    check(v.size() == pullitems::kMessageWithArea && pullitems::message_ok(v.data(), v.size(), me) &&
              pullitems::message_area(v.data(), v.size()) == 101010,
          "message area: 101010 behind the message, which still passes the check");
    v.resize(pullitems::kMessageSize);
    pullitems::put_area(v, static_cast<uint32_t>(-13));
    check(pullitems::message_area(v.data(), v.size()) == static_cast<uint32_t>(-13),
          "message area: a negative MSB id (m10_01's -13) is an area of its own");
    v.resize(pullitems::kMessageSize);
    pullitems::put_area(v, 0xFFFFFFFFu);
    pullitems::put_area(v, 0xFFFFFFFEu);
    check(v.size() == pullitems::kMessageSize, "message area: -1 and -2 are not put");
    const uint32_t minus_one = 0xFFFFFFFFu;
    v.resize(pullitems::kMessageWithArea);
    std::memcpy(v.data() + pullitems::kAreaAt, &minus_one, 4);
    check(pullitems::message_area(v.data(), v.size()) == 0, "message area: -1 behind one reads as none");
}

void test_own_list() {
    uint8_t b[8 + 8 * pullitems::kOwnListMax + 16] = {};
    uint64_t got[pullitems::kOwnListMax] = {};
    check(pullitems::own_list_make(nullptr, 0, b) == 8 && pullitems::own_list_read(b, 8, got) == 0,
          "own list: an empty one (all erased) is a list");
    const uint64_t ids[3] = {0x0000000100000007ull, 0x0000000100000009ull, 0x000000020000000Aull};
    const size_t n = pullitems::own_list_make(ids, 3, b);
    check(n == 32 && pullitems::own_list_read(b, n, got) == 3 && got[0] == ids[0] && got[2] == ids[2],
          "own list: three ids there and back");
    check(pullitems::own_list_read(b, n - 1, got) == -1 && pullitems::own_list_read(b, n + 8, got) == -1,
          "own list: a size not its count's refused");
    b[4] = 1;
    check(pullitems::own_list_read(b, n, got) == -1, "own list: its second word not 0 refused");
    b[4] = 0;
    std::memset(b + 16, 0, 8);
    check(pullitems::own_list_read(b, n, got) == -1, "own list: an id 0 refused");
    uint64_t many[pullitems::kOwnListMax + 4];
    for (size_t i = 0; i < pullitems::kOwnListMax + 4; ++i) many[i] = i + 1;
    const size_t m = pullitems::own_list_make(many, pullitems::kOwnListMax + 4, b);
    check(m == 8 + 8 * pullitems::kOwnListMax &&
              pullitems::own_list_read(b, m, got) == static_cast<int>(pullitems::kOwnListMax),
          "own list: at most kOwnListMax ids");
    const uint32_t over = pullitems::kOwnListMax + 1;
    std::memcpy(b, &over, 4);
    check(pullitems::own_list_read(b, 8 + 8 * static_cast<size_t>(over), got) == -1,
          "own list: a count over kOwnListMax refused");
}

}  // namespace

// floorareas.h (generated by floor_areas.py from Remastered's tables 0x141A2CA60..0x141A2D718 and both games' MSBs):
// a PTDE floor below 0 gets Remastered's area, by PTDE's collision index; anything else keeps its id.
void test_floor_areas() {
    namespace fa = floorareas;
    check(fa::kBlockCount == 17 && fa::kBlocks[0].map == 0x0A000000u && fa::kBlocks[2].map == 0x0A020000u &&
              fa::kBlocks[16].map == 0x12010000u,
          "floor areas: 17 blocks, m10_00 first, Firelink 2, m18_01 last");
    bool below = true, sorted = true;
    int total = 0;
    for (const fa::Block& b : fa::kBlocks) {
        for (int i = 0; i < b.count; ++i) {
            below = below && b.entries[i].id < 0 && b.entries[i].area / 1000u == (b.map >> 24) * 10u + ((b.map >> 16) & 0xFF);
            sorted = sorted && (i == 0 || b.entries[i - 1].index < b.entries[i].index);
        }
        total += b.count;
    }
    check(below && sorted && total == 383, "floor areas: 383 entries, each for an id below 0, its area in its own map");
    check(fa::remastered_area(0, 49, -12) == 100010u, "floor areas: m10_00 collision 49 (-12) is 100010");
    check(fa::remastered_area(2, 25, -2) == 102000u, "floor areas: Firelink's -2 floors are 102000");
    // m10_01: Remastered inserted a collision before these, so PTDE's 103 is its 104 (h1119B1, the Burg's bonfire).
    check(fa::remastered_area(1, 103, -11010911) == 101101u, "floor areas: m10_01 PTDE 103 (Remastered 104) is 101101");
    check(fa::remastered_area(1, 104, -2) == 101101u && fa::remastered_area(1, 102, 101011) == 101011u,
          "floor areas: m10_01 PTDE 104 (-2) is 101101; an id of 0 or more stays");
    // m12_01: PTDE 11 is Remastered 15 (h0014B1).
    check(fa::remastered_area(5, 11, -11210014) == 121101u, "floor areas: m12_01 PTDE 11 (Remastered 15) is 121101");
    check(fa::remastered_area(0, 49, -2) == static_cast<uint32_t>(-2) &&
              fa::remastered_area(1, 110, -11010911) == static_cast<uint32_t>(-11010911) &&
              fa::remastered_area(17, 0, -2) == static_cast<uint32_t>(-2) &&
              fa::remastered_area(-1, 0, -2) == static_cast<uint32_t>(-2),
          "floor areas: another id, a floor not in the table, or no block keep the id");
}

int main() {
    test_type1();
    test_type6_10();
    test_type34_76_35();
    test_type34_numbers();
    test_type14();
    test_type47();
    test_type15();
    test_type40_41();
    test_type41_editions();
    test_type16_throw();
    test_type42();
    test_sp_list();
    test_type18();
    test_type12();
    test_misc();
    test_handles_19_39_50();
    test_handles_20_21_48_49_53();
    test_ptc_messages();
    test_bonfires();
    test_ptc_entities_bullets_floors();
    test_stains();
    test_ghosts();
    test_statues();
    test_message_request();
    test_own_list();
    test_floor_areas();
    std::printf("\n%d passed, %d failed\n", g_passed, g_failed);
    return g_failed ? 1 : 0;
}
