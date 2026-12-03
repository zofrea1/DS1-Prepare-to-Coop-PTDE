// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// Remastered: the pull databases (pulldb.h). PTDE's games pass messages to each other as node packets (slot 1
// 0xBDDF30, kind 0); Remastered's FrpgNetBloodMessageDb (FrpgNetManImp [0x1C8A9A0] + 0xB58; PTDE [0x137E204] + 0xB40)
// sent its own to FromSoftware's server and asked the server for others' (online-extras-design.md section 3):
//  * Writing one: the soapstone's write (the kneel's event: player, a text chosen [0x1C88D98]+0x8B4, a place found
//    [0x1C74E08]+0xBF0, then 0x797900; PTDE 0xE50930 -> 0xBDE240) refuses while FrpgNetManImp +8 (online) is clear,
//    which it always is here (D64: the game runs offline, cutoff.cpp), and while +0x9EB or +0x9E9 is 1: the marks
//    0x77C1B0 sets once a connection the game had is lost (PTDE +0x9DF, +0x9DD). All three are the connection, which
//    is Prepare to Co-op's here, so the gate jumps past them (c587362 skipped only the first, and the write still
//    did nothing in xplay21e). 0x7979A0 then keeps the write request (0x50 bytes) in the database's own list (+0x40,
//    at most +0x70 = 6, the oldest dropped) and 0x797CD0 makes its item, adds it (0x797660) and places it
//    (0x795740) at once: none of that waits for the server's answer, which only gives the item its server id (+0x40).
//  * Registering it: 0x797CD0 has the item's register request built by 0x79D670 (item, &job) while the item has no
//    server id (+0x40), and queues the job (0x1410DF4B0 skips a null one). The builder is detoured to build none:
//    nothing goes to FromSoftware's server. Our own messages are read from the own list instead (own_messages).
//  * Others' messages: every +0xD0 s (param 0x23 +0x54, else 120 s; 0x7975E0) the game asks the server for a list
//    (0x79A450 -> 0x79A5B0, only while connected) with per-area counts (0x79B220: param +0xB8 "best" 3, +0xBC 2,
//    an area's cap +0xC0 10, the reply's total +0x50 40; an area that already has messages asks for fewer, to its
//    cap), and each message of the reply goes in through 0x7984E0 (db, record): the game's own checks (0x7985F0: an
//    author, an id, a map, a finite place; 0x79CF10: the place's range), its item, the same-author-and-id merge and
//    the drop of our own (0x797660), and its placement when its map is loaded. Its list keeps +0x38 (0x80): the update
//    0x796E80 drops others' oldest above it, to 0x60.
//  * Placing others' messages when their map loads: 0x7994E0 (db, block) places every item of the block's map while
//    FrpgNetManImp +8 is set (and +0x9EB, +0x9E9 are not 1), else only our own; offline, others' messages vanished
//    once their map was left and loaded again. The same three tests go there (a jump past them).
//  * Rating: reading a message keeps it for the rating menu (0x799960) and a rating goes to the server by the item's
//    server id (0x799C70, 0x79A830); both only while connected, so ratings stay off here (not carried).
// Here the linked games' messages are kept (as the server kept them) and handed to 0x7984E0 at the game's interval,
// with the game's counts for each map they are in, the map we are in first.
#include "pulldb.h"

#include "game.h"
#include "hook.h"
#include "log.h"
#include "steam.h"
#include "../../shared/pullitems.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <random>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace coop::pulldb {
namespace {

using pullitems::kMessageSize;

constexpr uintptr_t kNetDbsVar = 0x1C8A9A0;  // FrpgNetManImp (PTDE [0x0137E204])
constexpr uintptr_t kNetMapAt = 0xA20;       // its current map (0x0CCD80 reads it), -1 while none
constexpr uintptr_t kMessageDbAt = 0xB58;    // FrpgNetBloodMessageDb (PTDE +0xB40)

// The message database (ctor 0x796960): its lists are std::lists, the field the head node's pointer, a node's value
// at +0x10.
constexpr uintptr_t kMsgItemsHead = 0x28;  // the items (FrpgNetBloodMessageDbItem, 0x58 bytes)
constexpr uintptr_t kMsgItemsCap = 0x38;   // u32: the items kept (0x80)
constexpr uintptr_t kMsgOwnHead = 0x48;    // our write requests (0x50 bytes; 0x797BC0)
constexpr uintptr_t kMsgListEvery = 0xD0;  // float: seconds between list requests
// An item: +0x08 author (16), +0x18 id, +0x20 map, +0x4C flags (2 ours, 4 dropped).
constexpr uintptr_t kItemAuthor = 0x08, kItemId = 0x18, kItemMap = 0x20, kItemFlags = 0x4C;
constexpr uint32_t kItemDropped = 4;
// A write request: +0x00 author (FrpgNetManImp +0xA08, all zero offline), +0x10 id (0x77E7C0), +0x18 map, +0x1C u32,
// +0x20 place, +0x2C facing, +0x30 template, +0x32 word, +0x34 / +0x36 ratings.
constexpr size_t kRequestRead = 0x38;
// The server's record of a message (0x7984E0, 0x79CDC0): PTDE's 0x34 bytes, then +0x34 u32 its server id (item
// +0x40) and +0x38 u32 its server area (item +0x44, which the list request counts by; 0 here, as it is offline).
constexpr size_t kRecordSize = 0x3C;

// The write's connection tests (rcx = FrpgNetManImp): cmp byte [rcx+8], 0 ; jz 0x797968 (refused) ; cmp byte
// [rcx+9EBh], 1 ; jz 0x797968 ; cmp byte [rcx+9E9h], 1 ; jz 0x797968. The first becomes jmp 0x797926 (the write).
constexpr uintptr_t kMessageGate = 0x79790E;
static const uint8_t kMessageGateCode[24] = {0x80, 0x79, 0x08, 0x00, 0x74, 0x54, 0x80, 0xB9, 0xEB, 0x09, 0x00, 0x00,
                                             0x01, 0x74, 0x4B, 0x80, 0xB9, 0xE9, 0x09, 0x00, 0x00, 0x01, 0x74, 0x42};
static const uint8_t kMessageGateHead[2] = {0x80, 0x79};
static const uint8_t kMessageGateJmp[2] = {0xEB, 0x16};
// The map-load placement's (r14 = FrpgNetManImp): cmp byte [r14+8], 0 ; jz 0x79956C (our own only) ; cmp byte
// [r14+9EBh], 1 ; jz 0x79956C ; cmp byte [r14+9E9h], 1 ; jnz 0x799575 (all). The first becomes jmp 0x799575.
constexpr uintptr_t kMessageLoadPlace = 0x799551;
static const uint8_t kMessageLoadPlaceCode[27] = {0x41, 0x80, 0x7E, 0x08, 0x00, 0x74, 0x14, 0x41, 0x80,
                                                  0xBE, 0xEB, 0x09, 0x00, 0x00, 0x01, 0x74, 0x0A, 0x41,
                                                  0x80, 0xBE, 0xE9, 0x09, 0x00, 0x00, 0x01, 0x75, 0x09};
static const uint8_t kMessageLoadPlaceHead[2] = {0x41, 0x80};
static const uint8_t kMessageLoadPlaceJmp[2] = {0xEB, 0x22};
// FrpgNetManImp's connection state, logged when it changes: +8 online, +0x9E9 and +0x9EB the lost-connection marks.
constexpr uintptr_t kNetOnlineAt = 0x8, kNetLostAt = 0x9E9, kNetLostToo = 0x9EB;
// The register request's builder: mov r11, rsp ; push rbx ; sub rsp, 0C0h ; mov qword [rsp+28h], -2
constexpr uintptr_t kMessageRegister = 0x79D670;
static const uint8_t kMessageRegisterCode[20] = {0x4C, 0x8B, 0xDC, 0x53, 0x48, 0x81, 0xEC, 0xC0, 0x00, 0x00,
                                                 0x00, 0x48, 0xC7, 0x44, 0x24, 0x28, 0xFE, 0xFF, 0xFF, 0xFF};
// A server record into the list: (db, record).
constexpr uintptr_t kMessageAdd = 0x7984E0;
// Param 0x23 (NetworkParam, one row), as 0x5322D0(0x23, 0) finds it: the param table [0x1C7E000], 0x48 bytes an
// entry (+0x10 its count, +0x18 its resource), the resource's +0x38 its file, whose first row's data is at +[file+0x34].
constexpr uintptr_t kParamTable = 0x1C7E000;
constexpr uintptr_t kNetworkParam = 0x23;
constexpr uintptr_t kParamListBest = 0xB8, kParamListMore = 0xBC, kParamAreaCap = 0xC0;  // floats: 3, 2, 10
constexpr uintptr_t kParamListTotal = 0x50;                                               // int: 40

constexpr double kEmptyRetry = 10.0;  // a list with nothing kept for it waits for the links this long, not a round

// The soapstone's write, traced in the log (xplay21f: a message written did not register after d6b6be8). The kneel's
// event (0x14035CD50, Arxan-split) calls 0x797900 only for the player (vt+0x150), with a text chosen (MenuMan
// [0x1C88D98] +0x8B4 its template, +0x8B8 its word; 0x71C370) and a place found ([0x1C74E08] +0xBF0, 0x2CA670; the
// place +0xBE0, 0x2CA650). The place is set each frame (0x24F6B0 -> 0x2CA610, at 0x250B8B) while the player's floor
// lets multiplayer items be used (chr+0x2A8 bit 5, items.cpp) and the menus allow it, and cleared at 0x250E72. Past
// the three connection tests nothing refuses: 0x7979A0 keeps the request (0x797BC0, which fails only on memory) in
// the own list (+0x50 its count) whatever becomes of its item.
constexpr uintptr_t kMenuManVar = 0x1C88D98;
constexpr uintptr_t kMenuTemplate = 0x8B4, kMenuWord = 0x8B8;
constexpr uintptr_t kPlaceVar = 0x1C74E08;
constexpr uintptr_t kPlaceFound = 0xBF0;
constexpr uintptr_t kChrMultiFlags = 0x2A8;
constexpr uint8_t kChrMultiOk = 0x20;  // bit 5
constexpr uintptr_t kMsgOwnCount = 0x50;

// Remastered's Arxan puts back patches in the functions it checks, some 20 s after a load (DS1 FPS Unlock's patch
// watch, 2026-12-01: 3 of its 131). Each site written here is read back every frame: when the game's own bytes are
// back, that is logged and ours are written again.
struct Watched {
    uintptr_t rva;
    const char* what;
    size_t n;
    uint8_t ours[24];
    uint8_t orig[24];
    int put_back;
};
std::vector<Watched> g_watched;
double g_written_at = 0;

using RegisterFn = uintptr_t* (*)(uintptr_t item, uintptr_t* job);
using MessageAddFn = void (*)(uintptr_t db, const uint8_t* record, uintptr_t, uintptr_t);

struct Kept {
    uint8_t data[kMessageSize];
    double arrived;
};
// The linked games' messages, by (author, id): the server's part. Game thread.
std::map<std::pair<uint64_t, uint64_t>, Kept> g_kept;
bool g_installed = false;

double now() { return static_cast<double>(GetTickCount64()) / 1000.0; }

uintptr_t message_db() {
    uintptr_t dbs = 0, db = 0;
    return read_ptr(va(kNetDbsVar), &dbs) && dbs && read_ptr(dbs + kMessageDbAt, &db) ? db : 0;
}

// Each value of a database's std::list (head: the field holding the head node's pointer).
template <typename F>
void each_value(uintptr_t head_at, F f) {
    uintptr_t head = 0, node = 0;
    if (!read_ptr(head_at, &head) || !head || !read_ptr(head, &node)) return;
    for (int i = 0; node && node != head && i < 4096; ++i) {
        uintptr_t v = 0;
        if (read_ptr(node + 0x10, &v) && v) f(v);
        if (!read_ptr(node, &node)) return;
    }
}

uintptr_t* hk_register(uintptr_t, uintptr_t* job) {
    if (job) *job = 0;  // no job: 0x1410DF4B0 queues none, and the caller has nothing to release
    return job;
}

// Param 0x23's row, 0 if the params are not loaded.
uintptr_t network_param() {
    uintptr_t table = 0, res = 0, file = 0;
    int32_t count = 0;
    uint16_t rows = 0;
    uint32_t off = 0;
    if (!read_ptr(va(kParamTable), &table) || !table) return 0;
    const uintptr_t e = table + kNetworkParam * 0x48;
    if (!read(e + 0x10, &count) || count <= 0 || !read_ptr(e + 0x18, &res) || !res || !read_ptr(res + 0x38, &file) ||
        !file || !read(file + 0xA, &rows) || !rows || !read(file + 0x34, &off) || !off) {
        return 0;
    }
    return file + off;
}

// A float count of the param as 0x79B220 reads it, else its default.
uint32_t param_count(uintptr_t row, uintptr_t at, uint32_t fallback) {
    float f = 0;
    if (!row || !read(row + at, &f) || !(f >= 1.0f) || f > 1000.0f) return fallback;
    return static_cast<uint32_t>(static_cast<int64_t>(f));
}

bool add_record(uintptr_t db, const uint8_t* record) {
    __try {
        reinterpret_cast<MessageAddFn>(va(kMessageAdd))(db, record, 0, 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

// One list round: for each map with messages kept, the map we are in first, as many as the game's request would ask
// for there (its "best" and "more" counts, fewer when the map already holds messages, to its cap), at most the
// reply's total in all. Returns how many went in; -1 if nothing was kept for any map.
int deliver(uintptr_t db) {
    std::map<uint32_t, std::vector<const Kept*>> by_map;
    std::set<std::pair<uint64_t, uint64_t>> have;
    std::map<uint32_t, uint32_t> count;
    each_value(db + kMsgItemsHead, [&](uintptr_t item) {
        uint8_t author[16];
        uint64_t id = 0;
        uint32_t map = 0, flags = 0;
        if (!read(item + kItemAuthor, author, sizeof(author)) || !read(item + kItemId, &id) ||
            !read(item + kItemMap, &map) || !read(item + kItemFlags, &flags)) {
            return;
        }
        have.insert({pullitems::author_id(author), id});
        if (!(flags & kItemDropped)) ++count[map];
    });
    if (g_kept.empty()) return -1;
    for (const auto& k : g_kept) {
        if (have.count(k.first)) continue;
        uint32_t map = 0;
        std::memcpy(&map, k.second.data + pullitems::kMapAt, sizeof(map));
        by_map[map].push_back(&k.second);
    }
    const uintptr_t row = network_param();
    const uint32_t best = param_count(row, kParamListBest, 3), more = param_count(row, kParamListMore, 2);
    const uint32_t cap = param_count(row, kParamAreaCap, 10);
    int32_t total = 0;
    if (!row || !read(row + kParamListTotal, &total) || total <= 0 || total > 1000) total = 40;
    uintptr_t dbs = 0;
    uint32_t here = 0xFFFFFFFF;
    if (read_ptr(va(kNetDbsVar), &dbs) && dbs) read(dbs + kNetMapAt, &here);
    std::vector<uint32_t> maps;
    if (by_map.count(here)) maps.push_back(here);
    for (const auto& m : by_map) {
        if (m.first != here) maps.push_back(m.first);
    }
    static std::mt19937 rng(static_cast<uint32_t>(GetTickCount64()));
    int added = 0;
    std::string where;
    for (uint32_t map : maps) {
        if (added >= total) break;
        const uint32_t holds = count[map];
        const uint32_t room = cap > holds ? cap - holds : 0;
        uint32_t n = (std::min)(best + more, room);
        n = (std::min)(n, static_cast<uint32_t>(total - added));
        auto& list = by_map[map];
        std::shuffle(list.begin(), list.end(), rng);
        uint32_t in = 0;
        for (const Kept* k : list) {
            if (in >= n) break;
            uint8_t record[kRecordSize] = {};
            std::memcpy(record, k->data, kMessageSize);
            if (add_record(db, record)) ++in;
        }
        if (!in) continue;
        added += static_cast<int>(in);
        char b[40];
        std::snprintf(b, sizeof(b), "%s%u in m%02u_%02u", where.empty() ? "" : ", ", in, map >> 24, (map >> 16) & 0xFF);
        where += b;
    }
    if (added) {
        LOG_INFO("[coop] Online extras: %d message(s) of other Prepare to Co-op players went into our game's list (%s; "
                 "%zu kept)", added, where.c_str(), g_kept.size());
    }
    return added;
}

// After a site is written (patch or detour): its bytes now are ours, `orig` the game's.
void watch(uintptr_t rva, const char* what, const uint8_t* orig, size_t n) {
    Watched w{};
    w.rva = rva;
    w.what = what;
    w.n = (std::min)(n, sizeof(w.ours));
    if (!read(va(rva), w.ours, w.n)) return;
    std::memcpy(w.orig, orig, w.n);
    g_watched.push_back(w);
}

// Every frame: a site whose game bytes are back is logged and written again.
void watch_patches() {
    for (Watched& w : g_watched) {
        uint8_t cur[sizeof(w.ours)];
        if (!read(va(w.rva), cur, w.n) || std::memcmp(cur, w.ours, w.n) == 0) continue;
        const bool game = std::memcmp(cur, w.orig, w.n) == 0;
        ++w.put_back;
        if (w.put_back <= 5 || w.put_back % 100 == 0) {
            LOG_INFO("[coop] Online extras: %s (0x%llX) was put back to %s %.0f s after it was written (%d time(s))%s",
                     w.what, static_cast<unsigned long long>(w.rva), game ? "the game's own bytes" : "other bytes",
                     now() - g_written_at, w.put_back, game ? "; written again" : "; left alone");
        }
        if (game) patch(w.rva, nullptr, w.ours, w.n);
    }
}

bool watched_intact(uintptr_t rva) {
    for (const Watched& w : g_watched) {
        uint8_t cur[sizeof(w.ours)];
        if (w.rva == rva) return read(va(w.rva), cur, w.n) && std::memcmp(cur, w.ours, w.n) == 0;
    }
    return false;
}

// The write's inputs, logged when one changes (at most 80 lines; the place flag's own changes at most every 10 s).
void trace_write() {
    static int lines = 0;
    static uint32_t last_text = ~0u;
    static uint64_t last_own = ~0ull;
    static uint8_t last_found = 0xFF;
    static double found_logged = -1e9;
    if (lines >= 80) return;
    uintptr_t menu = 0, place = 0;
    uint16_t text = 0, word = 0;
    uint8_t found = 0, flags = 0;
    uint64_t own = 0;
    if (!read_ptr(va(kMenuManVar), &menu) || !menu || !read(menu + kMenuTemplate, &text) ||
        !read(menu + kMenuWord, &word)) {
        return;
    }
    if (read_ptr(va(kPlaceVar), &place) && place) read8(place + kPlaceFound, &found);
    const uintptr_t me = game::player();
    if (me) read8(me + kChrMultiFlags, &flags);
    if (const uintptr_t db = message_db()) read(db + kMsgOwnCount, &own);
    const uint32_t both = static_cast<uint32_t>(text) << 16 | word;
    const bool changed = both != last_text || own != last_own;
    if (!changed && (found == last_found || now() - found_logged < 10.0)) return;
    if (found != last_found) found_logged = now();
    last_text = both;
    last_own = own;
    last_found = found;
    ++lines;
    LOG_INFO("[coop] Online extras: message write: text %u word %u, place found %u (our floor lets multiplayer "
             "items be used: %s), action %d, our own messages %llu, the write's connection tests %s", text, word,
             found, flags & kChrMultiOk ? "yes" : "no", me ? game::chr_action(me) : -1,
             static_cast<unsigned long long>(own), watched_intact(kMessageGate) ? "jumped past" : "in place");
}

// The game's connection state, once and at each change (the tests the patches above jump past; for the logs).
void log_net_state() {
    uintptr_t dbs = 0;
    uint8_t online = 0, lost = 0, lost_too = 0;
    if (!read_ptr(va(kNetDbsVar), &dbs) || !dbs || !read8(dbs + kNetOnlineAt, &online) ||
        !read8(dbs + kNetLostAt, &lost) || !read8(dbs + kNetLostToo, &lost_too)) {
        return;
    }
    static int last = -1;
    const int state = online << 16 | lost << 8 | lost_too;
    if (state == last) return;
    last = state;
    LOG_INFO("[coop] Online extras: our game's own connection: online %u, lost marks %u %u (the message and "
             "bloodstain paths go past these)", online, lost, lost_too);
}

}  // namespace

bool install() {
    if (g_installed) return true;
    g_installed = true;
    bool ok = bytes_match(kMessageGate, kMessageGateCode, sizeof(kMessageGateCode)) &&
              patch(kMessageGate, kMessageGateHead, kMessageGateJmp, sizeof(kMessageGateJmp));
    if (!ok) {
        LOG_ERROR("[coop] Online extras: the game's message write (0x%llX) does not match this build (%s); messages "
                  "cannot be written here", static_cast<unsigned long long>(kMessageGate), last_error());
    }
    if (!bytes_match(kMessageLoadPlace, kMessageLoadPlaceCode, sizeof(kMessageLoadPlaceCode)) ||
        !patch(kMessageLoadPlace, kMessageLoadPlaceHead, kMessageLoadPlaceJmp, sizeof(kMessageLoadPlaceJmp))) {
        LOG_ERROR("[coop] Online extras: the game's message placement at a map's load (0x%llX) does not match this "
                  "build (%s); others' messages show only until their map is loaded again",
                  static_cast<unsigned long long>(kMessageLoadPlace), last_error());
        ok = false;
    }
    if (!detour(kMessageRegister, kMessageRegisterCode, sizeof(kMessageRegisterCode),
                reinterpret_cast<void*>(&hk_register))) {
        LOG_ERROR("[coop] Online extras: the game's message register request (0x%llX) does not match this build (%s)",
                  static_cast<unsigned long long>(kMessageRegister), last_error());
        ok = false;
    }
    if (ok) {
        LOG_INFO("[coop] Online extras: messages are written here too; ours go to the Prepare to Co-op games we are "
                 "linked with, and theirs come into our game's list at its own interval and counts");
    }
    g_written_at = now();
    watch(kMessageGate, "the message write's connection tests", kMessageGateHead, sizeof(kMessageGateHead));
    watch(kMessageLoadPlace, "the message placement's connection tests", kMessageLoadPlaceHead,
          sizeof(kMessageLoadPlaceHead));
    watch(kMessageRegister, "the message register request's detour", kMessageRegisterCode,
          sizeof(kMessageRegisterCode));
    return ok;
}

std::vector<std::vector<uint8_t>> own_messages() {
    std::vector<std::vector<uint8_t>> out;
    const uintptr_t db = message_db();
    const uint64_t me = steam::self();
    if (!db || !me) return out;
    uint8_t mine[16], zero[16] = {};
    pullitems::put_author(mine, me);
    each_value(db + kMsgOwnHead, [&](uintptr_t req) {
        uint8_t r[kRequestRead];
        if (!read(req, r, sizeof(r))) return;
        // Written here (offline: no author) or by this player's game online before.
        static std::set<uint64_t> told;
        uint64_t rid = 0;
        std::memcpy(&rid, r + 0x10, sizeof(rid));
        if (std::memcmp(r, zero, 16) != 0 && std::memcmp(r, mine, 16) != 0) {
            if (told.size() < 64 && told.insert(rid).second) {
                LOG_INFO("[coop] Online extras: a message in our game's own list has another author; not sent");
            }
            return;
        }
        std::vector<uint8_t> m(kMessageSize);
        std::memcpy(m.data(), mine, 16);
        std::memcpy(m.data() + pullitems::kIdAt, r + 0x10, 8);
        std::memcpy(m.data() + pullitems::kMapAt, r + 0x18, 4);
        std::memcpy(m.data() + pullitems::kPosAt, r + 0x20, 12);
        std::memcpy(m.data() + pullitems::kAngleAt, r + 0x2C, 4);
        std::memcpy(m.data() + pullitems::kTemplateAt, r + 0x30, 8);  // template, word, ratings
        if (pullitems::message_ok(m.data(), m.size(), me)) {
            out.push_back(std::move(m));
        } else if (told.size() < 64 && told.insert(rid).second) {
            uint32_t map = 0;
            uint16_t text = 0, word = 0;
            float pos[3] = {}, angle = 0;
            std::memcpy(&map, r + 0x18, 4);
            std::memcpy(pos, r + 0x20, 12);
            std::memcpy(&angle, r + 0x2C, 4);
            std::memcpy(&text, r + 0x30, 2);
            std::memcpy(&word, r + 0x32, 2);
            LOG_INFO("[coop] Online extras: a message in our game's own list fails our check, not sent: id %016llx, "
                     "map %08X, at (%.1f, %.1f, %.1f) facing %.2f, text %u word %u",
                     static_cast<unsigned long long>(rid), map, pos[0], pos[1], pos[2], angle, text, word);
        }
    });
    return out;
}

void message_received(const uint8_t* data) {
    uint64_t id = 0;
    std::memcpy(&id, data + pullitems::kIdAt, sizeof(id));
    const auto key = std::make_pair(pullitems::author_id(data + pullitems::kAuthorAt), id);
    Kept& k = g_kept[key];
    std::memcpy(k.data, data, kMessageSize);
    k.arrived = now();
    // As many as the game's own list keeps (+0x38); the oldest go first.
    uint32_t cap = 0x80;
    if (const uintptr_t db = message_db()) {
        read(db + kMsgItemsCap, &cap);
        if (cap < 0x20 || cap > 0x1000) cap = 0x80;
    }
    while (g_kept.size() > cap) {
        auto oldest = g_kept.begin();
        for (auto it = g_kept.begin(); it != g_kept.end(); ++it) {
            if (it->second.arrived < oldest->second.arrived) oldest = it;
        }
        g_kept.erase(oldest);
    }
}

void tick() {
    static double next = 0;
    if (!g_installed || !game::in_game()) return;
    log_net_state();
    watch_patches();
    trace_write();
    if (now() < next || game::loading() || game::loading_screen()) return;
    const uintptr_t db = message_db();
    if (!db) return;
    float every = 0;
    if (!read(db + kMsgListEvery, &every) || !(every >= 1.0f) || every > 3600.0f) every = 120.0f;
    const int added = deliver(db);
    next = now() + (added < 0 ? kEmptyRetry : static_cast<double>(every));
}

}  // namespace coop::pulldb
