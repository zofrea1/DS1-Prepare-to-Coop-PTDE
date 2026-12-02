// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#include "vagrants.h"

#include "game.h"
#include "hook.h"
#include "log.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace coop::vagrants {

namespace {

// How the game runs them (PTDE, 2026-11-25; the developers' debug menu still names each value, 0x11D97A4..):
//  * Made in the world of the player who loses something, in their own world ([0x13784A0]+0xB4F): a bloodstain with five or
//    more humanity that is lost (0xD78B81 -> 0xBD3480: the "humanity vagrant", goods 350), and each item left lying
//    when its drop goes away whose parameters allow it (0xDC5F2A -> 0xBD3160). Its wander count starts at 1 and it
//    leaves at once.
//  * A list in every game (FrpgNetItemVagrantDbIf, [[0x137E204]+0xB54]: +0x24 the list's sentinel, +0x28 its count;
//    +0x10 the linked games it can pass to, each with a budget at +0x40). One that came from another game stays for
//    "item re-send time" (0x12DE224, 300 s; its countdown at item+0x24), then the network tick (0xBD3F90, from
//    0xBF1B2C) passes the list's first to one linked game with its count raised by one (0xBD40FA) and deletes its own
//    copy: one vagrant, never a copy. A budget allows one every 120 s (0x12DE234, at most 1: 0x12DE238). The list is
//    memory only: a game that closes holding one ends it.
//  * When a map loads (0xDDE8D2 -> 0xBD41A0 with the map's index), each vagrant from another game (item+0x20 bit 30)
//    lost in that map ((item+0x14 >> 20) & 0xFF) may appear at one of the map's vagrant places: an item once its
//    count is 10 ("item enemy A", 0x12DE228) or 20 ("B", 0x12DE22C); humanity (bit 31) from [0x1378708] (0) or 20
//    (0x12DE230). An item below its count is put on the ground in that world instead (up to 8 a load: 0xDC9140 ->
//    0xBD2660 -> 0xDC7F70), for the player to pick up.
//  * A vagrant coming raises the world's rest level (db+0x48, 0..4; 0xBD3AC0) and starts that level's rest: no
//    vagrant at all for "ban" seconds (db+0x4C; the check spawns nothing while it runs), then "grace" seconds (db+0x50)
//    in which another raises the level again; when both run out the level drops by one and the lower level's rest
//    starts over. Table 0x12DE240, 8 bytes a level (ban, grace): 0/0, 1800/3000, 2100/2700, 2400/2400, 2400/1800.
//    So one vagrant meant 80 minutes of rest before the level was back at 0, and at least 30 with none.
//  * Only in the player's own world ([0x13784A0]+0xB4F), and only when a map loads (or streams in): one that arrives
//    while its map is loaded waits for the next load there, and its stay usually ends before.
//  * Humanity: a lost bloodstain makes one only with five or more humanity (0xD78B81 cmp eax,5).
// VagrantWanders sets the item's first count (its second, and humanity's, at twice it: the game's 10 and 20), and
// VagrantStay the 300 s. VagrantCooldown makes every level's rest one ban of that many seconds and no grace (so the
// level is back at 0 when it ends), VagrantHumanity the bloodstain's five, and VagrantCheckOnArrival runs the map's
// check for one that arrives while its map is loaded and none of its spots is taken (the check gives a taken spot's
// vagrant back to the list as a new one: hence only then). VagrantPassOnAtQuit runs the hand-off before the game leaves its links: every vagrant's
// countdown to 0 and every linked game's budget up, at Quit Game (or a network error's return to the title), and
// for a close of the window (held back up to 3 s).
// Remastered (2026-12-01, map-feat.md): the same machinery, x64. FrpgNetItemVagrantDbIf is [[0x1C8A9A0]+0xB80]: the
// list a std::list of pointers (+0x28 its sentinel, +0x30 its count; a node +0 next, +8 previous, +0x10 the item), the
// made spot enemies the same (+0x48, count +0x50), the rest +0x58 (off), +0x5C level, +0x60 ban, +0x64 grace. An item
// is PTDE's moved on by 4 (+8 where it was lost, a vec4; +0x18 the map word; +0x24 the bits; +0x2C the countdown). The
// hand-off is no longer a packet to a linked game: when the first one's countdown runs out the update (0x7AC740) raises
// its count, asks FromSoftware's server to relay it (kind 3: [3][2], the 0x24-byte data, a CRC; 0x0D3110, 0x0FF550,
// 0x7F82F0) and deletes it, one an update and no budget. PTC's capture of that request and its own links (D4, D31) are
// agent "sess"'s (online-extras-design.md); this file gives it the data both ways (to_ptde, from_ptde), counts what
// went (handed_off) and adds what comes (received, as the game's push handler 0x7AF730 does).
constexpr uintptr_t kItemA = 0x1A337E4;      // PTDE 0x012DE228
constexpr uintptr_t kItemB = 0x1A337E8;      // PTDE 0x012DE22C
constexpr uintptr_t kHumanityB = 0x1A337EC;  // PTDE 0x012DE230
constexpr uintptr_t kStay = 0x1A337E0;       // PTDE 0x012DE224
constexpr uintptr_t kNetMan = 0x1C8A9A0;     // PTDE 0x0137E204
constexpr uintptr_t kDbOffset = 0xB80;       // PTDE 0xB54
constexpr uintptr_t kReturnState = 0x1C74DF8;  // PTDE 0x013784A4: [[it]] != 0: a return to the title is asked for
// Quit Game: PTDE [MenuMan+0x60] = 21; Remastered writes it through the menu state setter 0x71ABF0(0x11, 21), into
// [MenuMan+0x30+4*0x11].
constexpr uintptr_t kMenuManVar = 0x1C88D98;  // PTDE 0x013786D0
constexpr uintptr_t kMenuQuit = 0x74;         // PTDE 0x60
constexpr uint32_t kQuitRequest = 21;
constexpr uintptr_t kCheckCall = 0x3D9FAE;  // PTDE 0x00DDE8D2: mov ecx,ebx ; call kCheck (the map load)
constexpr uintptr_t kCheck = 0x7AD940;      // PTDE 0x00BD41A0: (ecx = the map index)
constexpr uintptr_t kAdd = 0x7AC9B0;        // PTDE 0x00BD2CC0: (rcx db, rdx data, r8b from another game) -> the item
constexpr uintptr_t kDataOk = 0x7AF7A0;     // the push handler's test of the data (rcx db, rdx data)
constexpr uintptr_t kSenderVar = 0x1C8B038;  // [[it]+0x158]: the word the game's own vagrants carry at data+0x20
constexpr uint32_t kHumanityItem = 0x4000015E; // goods 350: what the game's humanity vagrant carries
constexpr uint32_t kTestItem = 0x40000172;     // goods 370, the Prism Stone
constexpr uintptr_t kRestTable = 0x1A33778;   // PTDE 0x012DE248: levels 1..4: ban, grace (floats, seconds)
// cmp ecx,5 in the humanity vagrant's maker 0x7AD1F0 (PTDE `cmp eax,5` at 0xD78B81 before its call).
constexpr uintptr_t kHumanityCmp = 0x7AD1F4;  // PTDE 0x00D78B81
static const uint8_t kHumanityCmpBytes[3] = {0x83, 0xF9, 0x05};
// The database's fields (PTDE in the comments).
constexpr uintptr_t kList = 0x28;     // PTDE 0x24: the vagrants
constexpr uintptr_t kCount = 0x30;    // PTDE 0x28 (a qword now)
constexpr uintptr_t kSpots = 0x48;    // PTDE 0x3C: the spot enemies made
constexpr uintptr_t kRestOff = 0x58;  // PTDE 0x44
constexpr uintptr_t kRestBan = 0x60;  // PTDE 0x4C
// An item's fields.
constexpr uintptr_t kItemPos = 0x8;     // PTDE 0x4
constexpr uintptr_t kItemMap = 0x18;    // PTDE 0x14
constexpr uintptr_t kItemBits = 0x24;   // PTDE 0x20
constexpr uintptr_t kItemStay = 0x2C;   // PTDE 0x24
constexpr double kPassWait = 4.0;              // a hand-off at most this long
constexpr UINT_PTR kCloseTimer = 0x56A9;
constexpr UINT kCloseWaitMs = 3000;

void host_spots_tick();

Settings g_s;
bool g_installed = false;
bool g_arrival_on = false;
uintptr_t g_check = 0;  // the map check (its address, from redirect_call)

double now() { return GetTickCount64() / 1000.0; }

// Each vagrant this game passes on (the update's hand-off, as sess's capture reports it: handed_off), counted and in
// the log.
volatile LONG g_sent = 0;
int g_sent_lines = 0;

bool put32(uintptr_t addr, uint32_t v) {
    __try {
        *reinterpret_cast<volatile uint32_t*>(addr) = v;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

uintptr_t db() {
    uintptr_t nm = 0, d = 0;
    return read_ptr(va(kNetMan), &nm) && nm && read_ptr(nm + kDbOffset, &d) ? d : 0;
}

// A std::list of pointers kept by its sentinel node ([owner+offset]): each node +0 the next, +0x10 its element (PTDE
// +8).
template <class F>
int each(uintptr_t owner, uintptr_t offset, F fn) {
    uintptr_t sentinel = 0, node = 0;
    if (!owner || !read_ptr(owner + offset, &sentinel) || !sentinel || !read_ptr(sentinel, &node)) return -1;
    int n = 0;
    while (node && node != sentinel && n < 4096) {
        uintptr_t e = 0;
        if (read_ptr(node + 0x10, &e) && e) fn(e);
        ++n;
        if (!read_ptr(node, &node)) break;
    }
    return n;
}

uint32_t return_state() {
    uintptr_t p = 0;
    uint32_t v = 0;
    return read_ptr(va(kReturnState), &p) && p && read32(p, &v) ? v : 0;
}

bool quitting() {
    uintptr_t mm = 0;
    uint32_t request = 0;
    return read_ptr(va(kMenuManVar), &mm) && mm >= 0x10000 && read32(mm + kMenuQuit, &request) &&
           request == kQuitRequest;
}

// ---------------------------------------------------------------- the hand-off before leaving
struct Pass {
    bool on = false;
    double start = 0;
    double emptied = 0;
    int count = 0;
    LONG sent = 0;  // g_sent when it began
    const char* why = "";
} g_pass;

HWND g_window = nullptr;
WNDPROC g_prev = nullptr;
bool g_close_waits = false;  // a close held back for the hand-off
bool g_close_go = false;     // ours: the close goes through

// Remastered has no linked games' budgets (PTDE raised them here, +0x10 list, +0x40): every countdown to 0 is enough,
// and the update hands off the list's first each time it runs.
void push_frame(uintptr_t d) {
    const uint32_t zero = 0;  // 0.0f
    each(d, kList, [&](uintptr_t item) { put32(item + kItemStay, zero); });
}

// Starts a hand-off of what we hold; false when there is nothing to pass on or nobody to take it.
bool begin(const char* why) {
    if (g_pass.on) return true;
    const uintptr_t d = db();
    const int count = held(), linked = targets();
    if (!d || count <= 0) return false;
    if (linked == 0) {
        LOG_INFO("[net] Vagrants: %d held before %s, and no linked game to pass them to: they end here", count, why);
        return false;
    }
    g_pass = Pass{true, now(), 0, count, g_sent, why};
    LOG_INFO("[net] Vagrants: passing the %d this game holds on before %s (VagrantPassOnAtQuit; PTC's links take them)",
             count, why);
    push_frame(d);
    return true;
}

void close_now() {
    if (!g_close_waits || !g_window) return;
    g_close_waits = false;
    g_close_go = true;
    KillTimer(g_window, kCloseTimer);
    PostMessageW(g_window, WM_CLOSE, 0, 0);
}

void pass_step() {
    if (!g_pass.on) return;
    const uintptr_t d = db();
    const int left = d ? held() : -1;
    const double t = now();
    if (left > 0 && targets() != 0 && t - g_pass.start < kPassWait) {
        push_frame(d);
        return;
    }
    // A moment for the network to send the last of them.
    if (left <= 0 && g_pass.emptied == 0) g_pass.emptied = t;
    if (left <= 0 && t - g_pass.emptied < 0.5 && t - g_pass.start < kPassWait) return;
    g_pass.on = false;
    // The update deletes each one it hands off: what left the list went (handed_off counts those PTC's links took).
    const int went = g_pass.count - (std::max)(left, 0);
    const LONG taken = g_sent - g_pass.sent;
    LOG_INFO("[net] Vagrants: %d of %d passed on before %s (%ld taken by PTC's links)%s", (std::max)(went, 0),
             g_pass.count, g_pass.why, taken, left > 0 ? " (the rest end with this game's links)" : "");
    close_now();
}

LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wp, LPARAM lp) {
    if (message == WM_CLOSE && !g_close_go && !g_close_waits && g_s.pass_on_at_quit && game::player() &&
        begin("the game closing")) {
        g_close_waits = true;
        SetTimer(window, kCloseTimer, kCloseWaitMs, nullptr);
        return 0;
    }
    if (message == WM_TIMER && wp == kCloseTimer) {
        close_now();
        return 0;
    }
    return CallWindowProcW(g_prev, window, message, wp, lp);
}

struct WindowSearch {
    DWORD pid;
    HWND best;
    long area;
};

BOOL CALLBACK find_window(HWND window, LPARAM parameter) {
    auto* s = reinterpret_cast<WindowSearch*>(parameter);
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    if (pid != s->pid || !IsWindowVisible(window) || GetWindow(window, GW_OWNER) != nullptr) return TRUE;
    RECT r{};
    if (!GetWindowRect(window, &r)) return TRUE;
    const long area = (r.right - r.left) * (r.bottom - r.top);
    if (area > s->area) {
        s->area = area;
        s->best = window;
    }
    return TRUE;
}

// The game's window, once a character is loaded (made long before): its closes come to window_proc first.
void watch_window() {
    static bool tried = false;
    if (tried || !g_s.pass_on_at_quit || !game::player()) return;
    tried = true;
    WindowSearch s{GetCurrentProcessId(), nullptr, 0};
    EnumWindows(find_window, reinterpret_cast<LPARAM>(&s));
    if (!s.best) {
        LOG_INFO("[net] Vagrants: the game window was not found; a close does not wait for the hand-off");
        return;
    }
    g_window = s.best;
    g_prev = reinterpret_cast<WNDPROC>(
        SetWindowLongPtrW(g_window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&window_proc)));
    if (!g_prev) {
        g_window = nullptr;
        LOG_ERROR("[net] Vagrants: could not watch the game window's close (error %lu)", GetLastError());
    }
}

// ---------------------------------------------------------------- the map load's check, in the log
struct Look {
    int held = 0;    // the whole list
    int here = 0;    // from another game, lost in this map
    int ready = 0;   // of them, far enough to come as a vagrant
    int minc = 0, maxc = 0;
};

Look look(int map_index) {
    Look l;
    const uintptr_t d = db();
    uint32_t a = 10, b = 20, hb = 20;
    read32(va(kItemA), &a);
    read32(va(kItemB), &b);
    read32(va(kHumanityB), &hb);
    each(d, kList, [&](uintptr_t item) {
        ++l.held;
        uint32_t map = 0, bits = 0;
        if (!read32(item + kItemMap, &map) || !read32(item + kItemBits, &bits)) return;
        if (!(bits & 0x40000000) || static_cast<int>((map >> 20) & 0xFF) != map_index) return;
        const int c = static_cast<int>((bits >> 20) & 0x3FF);
        const bool humanity = (bits & 0x80000000) != 0;
        const uint32_t need = humanity ? 0 : (std::min)(a, b);
        l.minc = l.here ? (std::min)(l.minc, c) : c;
        l.maxc = l.here ? (std::max)(l.maxc, c) : c;
        ++l.here;
        if (static_cast<uint32_t>(c) >= need) ++l.ready;
        (void)hb;
    });
    return l;
}

// ---------------------------------------------------------------- Firelink Shrine's vagrant spots (the user's, 2026-11-25)
// Where a vagrant appears: each floor collision of a map names three vagrant spots, the entities of the vagrant
// enemies standing ready in that map (MSB1 Collision type data +0x18 items (c3490), +0x1C and +0x20 humanity (c3491));
// a vagrant lost on that floor takes the spot its kind and wander count pick (0xBD44BB: 0xDD1310 the floor's record,
// 0xDD6830/6870/68B0 the spot's entity) when that spot is in the list of the vagrant enemies made (db+0x3C), and the
// enemy goes to where the vagrant was lost. Every map has spots but Firelink Shrine (m10_02): no c3490/c3491 there and
// every collision's three entities -1, so a vagrant lost there never came. Its map (the MSB, read by 0xD24460 from a
// copy of the file: ecx = its size, the second argument the file's bytes; Remastered 0x51E040: rcx the map's MSB
// object, rdx the file's bytes, r8 the size, and it copies them too) now gets spots of the Undead Burg's kind
// (vagrant_spots.inc, three enemies a place) at the places the user chose, on the collisions under them, and every
// collision names one (Petrus's ruin by default). The parts of each kind lie together in an MSB (the loader keeps each
// kind's first index and count, 0xD24BBB), so the two models go after its enemy models and the parts after its
// enemies, and every index past them is moved on: each event's part (base +0), a treasure's and an object action's
// (+4 in their data), an object's and an enemy's collision (+4 / +0x1C, their dummies too) and a connecting
// collision's (+0). At each Firelink check, a vagrant lost there from another game is moved to the free point of the
// place nearest to where it was lost (a point with a character on it is passed over: Petrus's ruin has NPCs) and its
// floor names that place.
#include "vagrant_spots.inc"

constexpr uintptr_t kMsbLoad = 0x51E040;  // PTDE 0x00D24460: (rcx MSB object, rdx file bytes, r8 size)
// mov rax,rsp ; push rbp ; push r12 ; push r13 ; push r14 ; push r15 ; mov rbp,rsp
static const uint8_t kMsbLoadBytes[15] = {0x48, 0x8B, 0xC4, 0x55, 0x41, 0x54, 0x41, 0x55,
                                          0x41, 0x56, 0x41, 0x57, 0x48, 0x8B, 0xEC};
constexpr uintptr_t kVagrantMaps = 0x1C7A0B0;  // PTDE 0x0137D6B8: the per-map floors' vagrant records (0x3ED0A0)
constexpr uintptr_t kMsbPart = 0x51F7C0;       // (rcx MSB, edx type, r8d index) -> the part, or 0
// The map index of Firelink Shrine (m10_02): the game's map list in the same order as PTDE's (runtime check: the log's
// "the load checked map index(es)" names it in Firelink).
constexpr int kFirelinkIndex = 2;
constexpr float kClear = 1.6f;
constexpr int kSpotBase = 1023900;  // place p: entities kSpotBase + 10 p + 0..2
struct Place {
    const char* name;
    const char* collision;
    game::Vec3 at[3];
    int n;
};
// 2.7.0's third place, between the Firekeeper and Lautrec above the New Londo lift, is gone (2.7.1, the user): it lay
// on h0001B2, one of the floors that name the shrine's bonfire (MSB1 Collision DisableBonfireEntityID 1021960), and a
// bonfire is off while a character hostile to players stands on one of its floors (0xE3DF90, the bonfire's update;
// waiting enemies count too). Its three waiting enemies kept Firelink's bonfire off for every player. The game's own
// spots never stand on a bonfire's floor, and neither do these two.
const Place kPlaces[] = {
    {"the bridge by the Ring of Sacrifice", "h0028B2_0000", {{-32.1f, -50.0f, 3.1f}, {-29.6f, -50.0f, 4.6f}, {-34.6f, -50.0f, 1.6f}}, 3},
    {"Petrus's ruin", "h0007B2_0000", {{-25.0f, -53.27f, 83.5f}, {-26.1f, -53.27f, 83.1f}, {-24.0f, -53.27f, 84.0f}}, 3},
};
constexpr int kPlaceCount = sizeof(kPlaces) / sizeof(kPlaces[0]);
constexpr int kDefaultPlace = 1;  // the place every other collision names (Petrus's ruin, by the bonfire)
bool g_spots = true;          // VagrantSpotsFirelink
volatile LONG g_spots_in = 0;  // Firelink's map got them (this load)
using MsbLoadFn = uintptr_t (*)(uintptr_t, const uint8_t*, uint64_t);
MsbLoadFn g_msb_load_orig = nullptr;

uint32_t rd32(const std::vector<uint8_t>& e, size_t at) {
    uint32_t v = 0;
    if (at + 4 <= e.size()) std::memcpy(&v, &e[at], 4);
    return v;
}
void wr32(std::vector<uint8_t>& e, size_t at, uint32_t v) {
    if (at + 4 <= e.size()) std::memcpy(&e[at], &v, 4);
}
std::string entry_name(const std::vector<uint8_t>& e) {
    const uint32_t o = rd32(e, 0);
    std::string s;
    for (size_t i = o; i < e.size() && e[i]; ++i) s.push_back(static_cast<char>(e[i]));
    return s;
}

struct MsbSection {
    uint32_t version = 0;
    std::string name;
    std::vector<std::vector<uint8_t>> entries;
};

// MSB1: each section is {version, name offset, count of offsets} with that many offsets (the entries', then the next
// section's, 0 for the last), absolute; an entry's own offsets are relative to it.
bool parse_msb(const uint8_t* d, uint32_t size, std::vector<MsbSection>* out) {
    std::vector<uint32_t> starts;
    struct Raw {
        uint32_t version, name;
        std::vector<uint32_t> entries;
    };
    std::vector<Raw> raw;
    uint32_t off = 0;
    for (int guard = 0; guard < 16; ++guard) {
        if (off + 12 > size) return false;
        uint32_t ver, name, count;
        std::memcpy(&ver, d + off, 4);
        std::memcpy(&name, d + off + 4, 4);
        std::memcpy(&count, d + off + 8, 4);
        if (count == 0 || count > 100000 || off + 12 + 4ull * count > size || name >= size) return false;
        Raw r{ver, name, {}};
        for (uint32_t i = 0; i + 1 < count; ++i) {
            uint32_t e;
            std::memcpy(&e, d + off + 12 + 4 * i, 4);
            if (e >= size) return false;
            r.entries.push_back(e);
            starts.push_back(e);
        }
        starts.push_back(off);
        raw.push_back(r);
        uint32_t next;
        std::memcpy(&next, d + off + 12 + 4 * (count - 1), 4);
        if (!next) break;
        if (next <= off || next >= size) return false;
        off = next;
    }
    starts.push_back(size);
    std::sort(starts.begin(), starts.end());
    for (const Raw& r : raw) {
        MsbSection s;
        s.version = r.version;
        for (uint32_t i = r.name; i < size && d[i]; ++i) s.name.push_back(static_cast<char>(d[i]));
        for (uint32_t e : r.entries) {
            const uint32_t end = *std::upper_bound(starts.begin(), starts.end(), e);
            s.entries.emplace_back(d + e, d + end);
        }
        out->push_back(std::move(s));
    }
    return true;
}

std::vector<uint8_t> write_msb(const std::vector<MsbSection>& secs) {
    std::vector<uint8_t> out;
    std::vector<size_t> heads;
    std::vector<std::vector<uint32_t>> offs(secs.size());
    std::vector<uint32_t> names(secs.size());
    for (size_t k = 0; k < secs.size(); ++k) {
        const MsbSection& s = secs[k];
        heads.push_back(out.size());
        const size_t n = s.entries.size() + 1;
        out.resize(out.size() + 12 + 4 * n);
        names[k] = static_cast<uint32_t>(out.size());
        out.insert(out.end(), s.name.begin(), s.name.end());
        out.push_back(0);
        while (out.size() % 4) out.push_back(0);
        for (const auto& e : s.entries) {
            offs[k].push_back(static_cast<uint32_t>(out.size()));
            out.insert(out.end(), e.begin(), e.end());
        }
    }
    for (size_t k = 0; k < secs.size(); ++k) {
        const uint32_t count = static_cast<uint32_t>(secs[k].entries.size() + 1);
        const uint32_t next = k + 1 < secs.size() ? static_cast<uint32_t>(heads[k + 1]) : 0;
        uint8_t* h = &out[heads[k]];
        std::memcpy(h, &secs[k].version, 4);
        std::memcpy(h + 4, &names[k], 4);
        std::memcpy(h + 8, &count, 4);
        for (size_t i = 0; i < offs[k].size(); ++i) std::memcpy(h + 12 + 4 * i, &offs[k][i], 4);
        std::memcpy(h + 12 + 4 * offs[k].size(), &next, 4);
    }
    return out;
}

MsbSection* section(std::vector<MsbSection>& secs, const char* name) {
    for (auto& s : secs) {
        if (s.name == name) return &s;
    }
    return nullptr;
}

// The maps given spots, kept for the rest of the run: the loader copies one at once, but nothing it was handed is ever
// freed (a load of the same map gives the same bytes, which are handed again).
std::vector<std::vector<uint8_t>*> g_new_msbs;
std::string g_spots_line;

// Firelink Shrine's map: its parts' entities are 102xxxx and its collisions include the three under the places.
bool is_firelink(std::vector<MsbSection>& secs) {
    MsbSection* parts = section(secs, "PARTS_PARAM_ST");
    if (!parts) return false;
    int found = 0, firelink_ids = 0;
    for (const auto& e : parts->entries) {
        const std::string n = entry_name(e);
        for (const Place& p : kPlaces) found += n == p.collision ? 1 : 0;
        const uint32_t eo = rd32(e, 0x58);
        const int ent = eo ? static_cast<int>(rd32(e, eo)) : -1;
        firelink_ids += ent / 10000 == 102 ? 1 : 0;
    }
    return found == kPlaceCount && firelink_ids >= 3;
}

bool add_spots(std::vector<MsbSection>& secs, std::string* why) {
    MsbSection* models = section(secs, "MODEL_PARAM_ST");
    MsbSection* events = section(secs, "EVENT_PARAM_ST");
    MsbSection* parts = section(secs, "PARTS_PARAM_ST");
    if (!models || !events || !parts) return *why = "a section is missing", false;
    int m_at = -1, enemy_models = 0, p_at = -1, enemies = 0;
    for (size_t i = 0; i < models->entries.size(); ++i) {
        const std::string n = entry_name(models->entries[i]);
        if (n == "c3490" || n == "c3491") return *why = "it has vagrant models already", false;
        if (rd32(models->entries[i], 4) == 2) m_at = static_cast<int>(i) + 1, ++enemy_models;
    }
    std::vector<std::string> names;
    for (size_t i = 0; i < parts->entries.size(); ++i) {
        names.push_back(entry_name(parts->entries[i]));
        if (rd32(parts->entries[i], 4) == 2) p_at = static_cast<int>(i) + 1, ++enemies;
        const uint32_t eo = rd32(parts->entries[i], 0x58);
        const int ent = eo ? static_cast<int>(rd32(parts->entries[i], eo)) : -1;
        if (ent >= kSpotBase && ent < kSpotBase + 10 * kPlaceCount) return *why = "an entity of the spots is taken", false;
    }
    if (m_at < 0 || p_at < 0) return *why = "no enemies", false;
    for (const auto& e : events->entries) {
        if (rd32(e, 8) == 5) return *why = "it has generators", false;
    }
    int collision[kPlaceCount];
    for (int p = 0; p < kPlaceCount; ++p) {
        auto it = std::find(names.begin(), names.end(), kPlaces[p].collision);
        if (it == names.end()) return *why = "a place's collision is missing", false;
        collision[p] = static_cast<int>(it - names.begin());
    }
    const int added = 3 * kPlaceCount;
    auto moved = [&](uint32_t v) { return static_cast<int>(v) >= p_at ? v + added : v; };
    // Every index past the insertion moves on.
    for (auto& e : parts->entries) {
        const uint32_t typ = rd32(e, 4);
        const uint32_t model = rd32(e, 0xC);
        if (static_cast<int>(model) >= m_at) wr32(e, 0xC, model + 2);
        const uint32_t to = rd32(e, 0x5C);
        int at = -1;
        if (typ == 1 || typ == 9) at = 4;
        if (typ == 2 || typ == 10) at = 0x1C;
        if (typ == 11) at = 0;
        if (to && at >= 0) wr32(e, to + at, moved(rd32(e, to + at)));
        // Each collision names a place's spots (the shrine's unless it is under another place).
        if (typ == 5 && to) {
            int place = kDefaultPlace;
            for (int p = 0; p < kPlaceCount; ++p) place = entry_name(e) == kPlaces[p].collision ? p : place;
            for (int k = 0; k < 3; ++k) wr32(e, to + 0x18 + 4 * k, static_cast<uint32_t>(kSpotBase + 10 * place + k));
        }
    }
    for (auto& e : events->entries) {
        const uint32_t typ = rd32(e, 8), bo = rd32(e, 0x10), to = rd32(e, 0x14);
        if (bo) wr32(e, bo, moved(rd32(e, bo)));
        if ((typ == 4 || typ == 7) && to) wr32(e, to + 4, moved(rd32(e, to + 4)));
    }
    // The models after the enemy models, the parts after the enemies.
    std::vector<uint8_t> mi(kModelItem, kModelItem + sizeof(kModelItem));
    std::vector<uint8_t> mh(kModelHumanity, kModelHumanity + sizeof(kModelHumanity));
    wr32(mi, 8, enemy_models);
    wr32(mh, 8, enemy_models + 1);
    wr32(mi, 0x10, kPlaceCount);
    wr32(mh, 0x10, 2 * kPlaceCount);
    models->entries.insert(models->entries.begin() + m_at, {mi, mh});
    std::vector<std::vector<uint8_t>> fresh;
    for (int p = 0; p < kPlaceCount; ++p) {
        const int col = collision[p] >= p_at ? collision[p] + added : collision[p];
        const uint8_t* tpl[3] = {kPartItem, kPartHumanity, kPartHumanity2};
        for (int k = 0; k < 3; ++k) {
            std::vector<uint8_t> e(tpl[k], tpl[k] + sizeof(kPartItem));
            wr32(e, 8, enemies + static_cast<uint32_t>(fresh.size()));
            wr32(e, 0xC, m_at + (k ? 1 : 0));
            std::memcpy(&e[0x14], &kPlaces[p].at[0], 12);
            const float rot[3] = {0.0f, 0.0f, 0.0f};
            std::memcpy(&e[0x20], rot, 12);
            char name[16];
            std::snprintf(name, sizeof(name), "c349%d_%04d", k ? 1 : 0, 9000 + 3 * p + k);
            std::memcpy(&e[rd32(e, 0)], name, 10);  // the template's names are 10 characters too
            wr32(e, rd32(e, 0x58), static_cast<uint32_t>(kSpotBase + 10 * p + k));
            wr32(e, rd32(e, 0x5C) + 0x1C, static_cast<uint32_t>(col));
            fresh.push_back(std::move(e));
        }
    }
    parts->entries.insert(parts->entries.begin() + p_at, fresh.begin(), fresh.end());
    char line[160];
    std::snprintf(line, sizeof(line), "%d vagrant enemies at %d places (parts %d.., models %d..)", added, kPlaceCount,
                  p_at, m_at);
    *why = line;
    return true;
}

// The parse copies what it needs; a bad read leaves the map as it is.
bool safe_parse(const uint8_t* bytes, uint32_t size, std::vector<MsbSection>* secs) {
    __try {
        return parse_msb(bytes, size, secs);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// (&size, &bytes) at the loader's start: Firelink's map with its spots.
void msb_load(uint32_t* size, const uint8_t** bytes) {
    if (!g_spots || !size || !bytes || !*bytes || *size < 64 || *size > (64u << 20)) return;
    std::vector<MsbSection> secs;
    if (!safe_parse(*bytes, *size, &secs) || !is_firelink(secs)) return;
    std::string why;
    if (!add_spots(secs, &why)) {
        LOG_INFO("[net] Vagrants: Firelink Shrine's map left as it is (%s)", why.c_str());
        return;
    }
    std::vector<uint8_t> built = write_msb(secs);
    std::vector<uint8_t>* keep = nullptr;
    for (std::vector<uint8_t>* b : g_new_msbs) keep = *b == built ? b : keep;
    if (!keep) {
        keep = new std::vector<uint8_t>(std::move(built));
        g_new_msbs.push_back(keep);
    }
    *bytes = keep->data();
    *size = static_cast<uint32_t>(keep->size());
    if (!InterlockedExchange(&g_spots_in, 1)) {
        LOG_INFO("[net] Vagrants: Firelink Shrine's map gets vagrant spots: %s", why.c_str());
    }
}

// The loader with the map's bytes, Firelink's with its spots (PTDE: a naked hook on the stack's arguments).
uintptr_t hk_msb_load(uintptr_t msb, const uint8_t* bytes, uint64_t size) {
    if (size <= 0xFFFFFFFFull) {
        uint32_t n = static_cast<uint32_t>(size);
        msb_load(&n, &bytes);
        size = n;
    }
    return g_msb_load_orig(msb, bytes, size);
}

// Characters standing near a point (not our spots' own, which wait around their place's first point: the three of a
// place push one another up to a few tenths of a metre apart).
// Remastered: WorldChrMan's sets are records of 0x18 bytes (+0x180 their count, +0x188 the first; a set's block at
// +0x10), a block's characters at +0x48 (a count, then at +0x50 entries of 0x38 bytes, the character first; 0x372C20,
// 0x36ADE0, 0x33EC10). PTDE: a pointer a set at +0x240, entries of 0x20.
constexpr uintptr_t kChrHp = 0x3E8;      // PTDE 0x2D4
constexpr uintptr_t kChrEntity = 0x2B0;  // PTDE 0x208
bool someone_near(const game::Vec3& at) {
    uintptr_t wcm = 0;
    uint32_t nsets = 0;
    if (!read_ptr(va(game::kWorldChrManVar), &wcm) || !wcm || !read32(wcm + 0x180, &nsets)) return false;
    for (uint32_t k = 0; k < nsets && k < 64; ++k) {
        uintptr_t head = 0, block = 0, entries = 0;
        uint32_t n = 0;
        if (!read_ptr(wcm + 0x188 + k * 0x18, &head) || !head || !read_ptr(wcm + 0x188 + k * 0x18 + 0x10, &block) ||
            !block || !read32(block + 0x48, &n) || !read_ptr(block + 0x50, &entries) || !entries) {
            continue;
        }
        for (uint32_t i = 0; i < n && i < 4096; ++i) {
            uintptr_t chr = 0;
            uint32_t hp = 0;
            if (!read_ptr(entries + i * 0x38, &chr) || !chr || !read32(chr + kChrHp, &hp) ||
                static_cast<int32_t>(hp) <= 0) {
                continue;
            }
            uint32_t entity = 0;
            read32(chr + kChrEntity, &entity);
            if (static_cast<int>(entity) >= kSpotBase && static_cast<int>(entity) < kSpotBase + 10 * kPlaceCount) continue;
            game::Vec3 p{};
            if (!game::chr_position(chr, &p)) continue;
            const float dx = p.x - at.x, dz = p.z - at.z;
            if (std::fabs(p.y - at.y) < 3.0f && dx * dx + dz * dz < kClear * kClear) return true;
        }
    }
    return false;
}

// The free point of the place nearest to `lost`, or -1. `used`: points taken in this check.
int firelink_point(const game::Vec3& lost, std::vector<game::Vec3>& used, game::Vec3* out) {
    int order[kPlaceCount];
    float dist[kPlaceCount];
    for (int i = 0; i < kPlaceCount; ++i) {
        order[i] = i;
        const game::Vec3& a = kPlaces[i].at[0];
        dist[i] = (a.x - lost.x) * (a.x - lost.x) + (a.y - lost.y) * (a.y - lost.y) + (a.z - lost.z) * (a.z - lost.z);
    }
    std::sort(order, order + kPlaceCount, [&](int a, int b) { return dist[a] < dist[b]; });
    for (int i : order) {
        for (int k = 0; k < kPlaces[i].n; ++k) {
            const game::Vec3& pt = kPlaces[i].at[k];
            bool taken = false;
            for (const auto& u : used) {
                const float dx = u.x - pt.x, dz = u.z - pt.z;
                taken = taken || dx * dx + dz * dz < kClear * kClear;
            }
            if (taken || someone_near(pt)) continue;
            used.push_back(pt);
            *out = pt;
            return i;
        }
    }
    return -1;
}

// The collision a vagrant was lost on (its map word: the map index in bits 20..27, the floor's record below; as
// 0xDD1310 and 0xDD6830 read it), for its vagrant spots: its type data, or 0.
// Remastered (0x3ED0A0, 0x3E2800): the maps at tbl+0x30 (0x98 bytes each, their count tbl+0x28), a map's records at
// +0x50 (200 bytes each, their count +0x48), a record's MSB at +0x10 and its collision's index at +0x18 (a short); the
// part is 0x51F7C0(MSB, 5, index), its type data the part + [part+0x5C] (an offset: the game keeps the MSB's image as
// it was read, where PTDE had made it a pointer).
uintptr_t lost_floor_data(uint32_t map_word) {
    uintptr_t tbl = 0, maps = 0, recs = 0, msb = 0;
    uint32_t nmaps = 0, nrecs = 0, idx = 0, to = 0;
    const uint32_t m = (map_word >> 20) & 0xFF, sub = map_word & 0xFFFFF;
    if (!read_ptr(va(kVagrantMaps), &tbl) || !tbl || !read32(tbl + 0x28, &nmaps) || m >= nmaps ||
        !read_ptr(tbl + 0x30, &maps) || !maps || !read32(maps + m * 0x98 + 0x48, &nrecs) || sub >= nrecs ||
        !read_ptr(maps + m * 0x98 + 0x50, &recs) || !recs || !read_ptr(recs + sub * 200 + 0x10, &msb) || !msb ||
        !read32(recs + sub * 200 + 0x18, &idx)) {
        return 0;
    }
    const int i = static_cast<int16_t>(idx & 0xFFFF);
    if (i < 0) return 0;
    uintptr_t part = 0;
    __try {
        part = reinterpret_cast<uintptr_t (*)(uintptr_t, int, int)>(va(kMsbPart))(msb, 5, i);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        part = 0;
    }
    if (!part || !read32(part + 0x5C, &to) || !to) return 0;
    return part + static_cast<int32_t>(to);
}

// Before Firelink's check: each vagrant lost there by another player to a free point of the nearest place.
void place_firelink(std::string* where, int* count) {
    std::vector<game::Vec3> used;
    std::vector<uintptr_t> items;
    each(db(), kList, [&](uintptr_t item) { items.push_back(item); });
    for (uintptr_t item : items) {
        uint32_t map = 0, bits = 0, pos[3] = {};
        if (!read32(item + kItemMap, &map) || !read32(item + kItemBits, &bits)) continue;
        if (!(bits & 0x40000000) || static_cast<int>((map >> 20) & 0xFF) != kFirelinkIndex) continue;
        if (!read32(item + kItemPos, &pos[0]) || !read32(item + kItemPos + 4, &pos[1]) ||
            !read32(item + kItemPos + 8, &pos[2])) {
            continue;
        }
        game::Vec3 lost{}, at{};
        std::memcpy(&lost.x, &pos[0], 4);
        std::memcpy(&lost.y, &pos[1], 4);
        std::memcpy(&lost.z, &pos[2], 4);
        const int place = firelink_point(lost, used, &at);
        ++*count;
        if (place < 0) {
            *where += (where->empty() ? "" : "; ") + std::string("one with no free point");
            continue;
        }
        const uintptr_t td = lost_floor_data(map);
        if (td) {
            for (int k = 0; k < 3; ++k) put32(td + 0x18 + 4 * k, static_cast<uint32_t>(kSpotBase + 10 * place + k));
        }
        uint32_t v[3];
        std::memcpy(&v[0], &at.x, 4);
        std::memcpy(&v[1], &at.y, 4);
        std::memcpy(&v[2], &at.z, 4);
        put32(item + kItemPos, v[0]);
        put32(item + kItemPos + 4, v[1]);
        put32(item + kItemPos + 8, v[2]);
        char line[200];
        std::snprintf(line, sizeof(line), "%s at (%.1f, %.1f, %.1f), lost at (%.1f, %.1f, %.1f)%s", kPlaces[place].name,
                      at.x, at.y, at.z, lost.x, lost.y, lost.z, td ? "" : " (its floor not found)");
        *where += (where->empty() ? "" : "; ") + std::string(line);
    }
}

// The vagrant enemies made for Firelink's spots (db+0x48, PTDE +0x3C: +0 entity, +4 map, +6 flags).
std::string spot_slots() {
    std::string s;
    each(db(), kSpots, [&](uintptr_t slot) {
        uint32_t ent = 0, f = 0;
        if (!read32(slot, &ent) || static_cast<int>(ent) < kSpotBase || static_cast<int>(ent) >= kSpotBase + 30) return;
        read32(slot + 4, &f);
        char b[32];
        std::snprintf(b, sizeof(b), "%s%u/%X", s.empty() ? "" : " ", ent, (f >> 16) & 0xFFFF);
        s += b;
    });
    return s;
}

volatile LONG g_last_index = -1;
std::mutex g_indices_lock;
std::set<int> g_load_indices;  // the indices one load checked (told on the next frame with a character)
std::set<int> g_loaded_maps;   // every index checked since the last load began: the maps loaded now
// Maps whose vagrant is done since the game last checked them (VagrantCheckOnArrival): their spot enemy is dead until
// the map's characters are made again, and a check now would put the next vagrant on it (it "dies" at once, wasted,
// and starts the rest).
std::set<int> g_spent_maps;
std::set<int> g_live_maps;     // maps with a spot taken at the last look
bool g_arrival_running = false;
int g_lines = 0;

void safe_look(int map_index, Look* out) {
    __try {
        *out = look(map_index);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void note_index(int map_index) {
    std::lock_guard<std::mutex> lock(g_indices_lock);
    if (g_load_indices.size() < 32) g_load_indices.insert(map_index);
}

// Firelink's check after its load (2026-11-25): a load runs the check before the map's characters are made, and when
// Firelink was loaded already (a death or a warp there, the hub's usual loads) the spot reserved was the old vagrant
// enemy's, made again a moment later with its reservation gone: the vagrant was passed on instead of coming. So the
// check for Firelink waits for the load to end and our character to stand there (kFirelinkCheckDelay), as a check run
// then did come every time; a load that ends away from Firelink's map leaves it to Firelink's next load.
constexpr ULONGLONG kFirelinkCheckDelay = 1500;
volatile LONG g_firelink_waiting = 0;
ULONGLONG g_firelink_ready_at = 0;
bool g_firelink_now = false;  // the check that waited, run now

void hk_check(int map_index) {
    {
        std::lock_guard<std::mutex> lock(g_indices_lock);
        if (g_loaded_maps.size() < 64) g_loaded_maps.insert(map_index);
        if (!g_arrival_running) g_spent_maps.erase(map_index);  // the game's own check: its spot enemies are new
    }
    if (map_index == kFirelinkIndex && g_spots_in && !g_firelink_now) {
        InterlockedExchange(&g_firelink_waiting, 1);
        g_firelink_ready_at = 0;
        note_index(map_index);
        return;
    }
    std::string where;
    int placed = 0;
    if (map_index == kFirelinkIndex && g_spots_in) place_firelink(&where, &placed);
    Look before{};
    safe_look(map_index, &before);
    if (g_check) reinterpret_cast<void (*)(int)>(g_check)(map_index);
    InterlockedExchange(&g_last_index, map_index);
    if (map_index == kFirelinkIndex && g_spots_in && placed) {
        LOG_INFO("[net] Vagrants: Firelink's check: %d vagrant(s) lost there by another player%s%s; its spots' enemies "
                 "(entity/flags): %s", placed, placed ? ": " : "", where.c_str(), spot_slots().c_str());
    }
    if (!g_s.log) return;
    note_index(map_index);
    if (before.here <= 0 || g_lines >= 200) return;
    ++g_lines;
    const int after = held();
    LOG_INFO("[net] Vagrants: map index %d loaded with %d of the %d we hold lost there by another player (wander count "
             "%d..%d; %d far enough to come as vagrants, the rest as items on the ground): %d left the list",
             map_index, before.here, before.held, before.minc, before.maxc, before.ready,
             after >= 0 ? (std::max)(before.held - after, 0) : 0);
}

// ---------------------------------------------------------------- a vagrant that arrives while its map is loaded
// VagrantCheckOnArrival (the user, 2026-11-26: more vagrants). Every 2 s, in our own world with no rest running: a
// vagrant from another game in our list, lost in a map loaded now (its check ran since the last load began: the spot
// records themselves are freed when a vagrant there dies, and the check makes them again) with none of its spots
// taken (a spot whose vagrant died is free again: the check only clears it), gets that map's check now, once per
// vagrant: one tried is known by its address and its data (item+4..+0x24: where it was lost, its items, its count),
// as the game reuses a freed one's memory.
std::map<uintptr_t, uint64_t> g_arrival_tried;

uint64_t item_sig(uintptr_t item) {
    uint64_t h = 1469598103934665603ull;
    for (uintptr_t o = kItemPos; o < kItemBits + 4; o += 4) {
        uint32_t v = 0;
        if (!read32(item + o, &v)) return 0;
        h = (h ^ v) * 1099511628211ull;
    }
    return h;
}
double g_arrival_next = 0;
int g_arrival_lines = 0;

void check_arrivals() {
    const double t = now();
    if (t < g_arrival_next) return;
    g_arrival_next = t + 2.0;
    const uintptr_t d = db();
    if (!d || game::loading() || !game::player()) return;
    // Each map's spot records taken: in use (1) and not done (4: its vagrant died). The check would take one back from
    // where it waits or walks; a map whose taken spot is gone since the last look had its vagrant end there.
    int taken[256] = {};
    std::set<int> live;
    each(d, kSpots, [&](uintptr_t slot) {
        uint32_t w = 0;
        if (!read32(slot + 4, &w)) return;
        const int m = static_cast<int16_t>(w & 0xFFFF);
        if (m < 0 || m > 255) return;
        if (((w >> 16) & 5) == 1) {
            ++taken[m];
            live.insert(m);
        }
    });
    std::set<int> loaded, spent;
    {
        std::lock_guard<std::mutex> lock(g_indices_lock);
        for (int m : g_live_maps) {
            if (!live.count(m)) g_spent_maps.insert(m);
        }
        loaded = g_loaded_maps;
        spent = g_spent_maps;
    }
    g_live_maps = live;
    uint8_t off = 1;
    uint32_t rest_bits = 0;
    float rest = 0;
    if (!game::own_world() || !read8(d + kRestOff, &off) || off || !read32(d + kRestBan, &rest_bits)) return;
    std::memcpy(&rest, &rest_bits, 4);
    if (rest > 0) return;
    int map = -1;
    uintptr_t pick = 0;
    uint32_t count = 0;
    uint64_t pick_sig = 0;
    each(d, kList, [&](uintptr_t item) {
        uint32_t where = 0, bits = 0;
        if (map >= 0 || !read32(item + kItemMap, &where) || !read32(item + kItemBits, &bits)) return;
        const uint64_t sig = item_sig(item);
        const auto tried = g_arrival_tried.find(item);
        if (tried != g_arrival_tried.end() && tried->second == sig) return;
        if (!((bits >> 30) & 1)) return;  // our own: it leaves, it does not come here
        const int m = static_cast<int>((where >> 20) & 0xFF);
        if (!loaded.count(m) || spent.count(m) || taken[m] != 0) return;
        map = m;
        pick = item;
        pick_sig = sig;
        count = (bits >> 20) & 0x3FF;
    });
    if (map < 0) return;
    g_arrival_tried[pick] = pick_sig;
    const int before = held();
    g_arrival_running = true;
    if (map == kFirelinkIndex && g_spots_in) {
        g_firelink_now = true;
        hk_check(map);
        g_firelink_now = false;
    } else {
        hk_check(map);
    }
    g_arrival_running = false;
    if (g_s.log && g_arrival_lines < 100) {
        ++g_arrival_lines;
        const int after = held();
        LOG_INFO("[net] Vagrants: one lost in map index %d (through %u games) arrived while that map is loaded: its "
                 "check run now (VagrantCheckOnArrival), %s", map, count,
                 after >= 0 && after < before ? "it comes" : "it stays in the list");
    }
}

// ---------------------------------------------------------------- test
volatile LONG g_test_pending = 0;
volatile LONG g_check_pending = -1;
int g_test_index = -1, g_test_wanders = 2;
bool g_test_humanity = false;
uint32_t g_test_item = 0;

uintptr_t call_add(uintptr_t d, uint32_t* data) {
    __try {
        return reinterpret_cast<uintptr_t (*)(uintptr_t, uint32_t*, uint8_t)>(va(kAdd))(d, data, 1);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// The word the game's own vagrants carry at data+0x20 (0x7AD260 reads it there), 0 when it is not there.
uint32_t sender_word() {
    uintptr_t p = 0;
    uint32_t v = 0;
    return read_ptr(va(kSenderVar), &p) && p && read32(p + 0x158, &v) ? v : 0;
}

void run_test() {
    const uintptr_t d = db();
    game::Vec3 pos{};
    float angle = 0;
    const int index = g_test_index >= 0 ? g_test_index : static_cast<int>(g_last_index);
    if (!d || !game::position(&pos, &angle) || index < 0) {
        LOG_INFO("[net] Vagrant test: not added (database %llX, map index %d, a character %s)",
                 static_cast<unsigned long long>(d), index,
                 game::player() ? "yes" : "no");
        return;
    }
    const uint32_t item = g_test_humanity ? kHumanityItem : g_test_item ? g_test_item : kTestItem;
    uint32_t data[9];
    std::memcpy(&data[0], &pos.x, 4);
    std::memcpy(&data[1], &pos.y, 4);
    std::memcpy(&data[2], &pos.z, 4);
    std::memcpy(&data[3], &angle, 4);
    data[4] = static_cast<uint32_t>(index & 0xFF) << 20;
    data[5] = item;
    data[6] = item;
    data[7] = (static_cast<uint32_t>(g_test_wanders & 0x3FF) << 20) | 1u;
    data[8] = sender_word();
    const uintptr_t added = call_add(d, data);
    uint32_t bits = 0;
    if (added) read32(added + kItemBits, &bits);
    LOG_INFO("[net] Vagrant test: %s (%s, map index %d, wander count %d) at (%.1f, %.1f, %.1f): item %llX, flags %08X; "
             "%d held",
             added ? "added" : "NOT added", g_test_humanity ? "humanity" : g_test_item ? "the item asked" : "Prism Stone",
             index, g_test_wanders, pos.x,
             pos.y, pos.z, static_cast<unsigned long long>(added), bits, held());
}

}  // namespace

int held() {
    const uintptr_t d = db();
    uint64_t n = 0;
    return d && read(d + kCount, &n) && n < 100000 ? static_cast<int>(n) : -1;
}

// Remastered has no linked games of its own (the server relayed them): PTC's links are sess's (D31). TODO(D4): their
// count once sess has them; until then not known (-1), and a pass before leaving goes ahead.
int targets() { return -1; }

void to_ptde(const uint8_t* data, uint8_t* ptde) { std::memcpy(ptde, data, kPtdeDataSize); }

void from_ptde(const uint8_t* ptde, uint8_t* data) {
    std::memcpy(data, ptde, kPtdeDataSize);
    const uint32_t w = sender_word();
    std::memcpy(data + kPtdeDataSize, &w, 4);
}

void handed_off(const uint8_t* data) {
    InterlockedIncrement(&g_sent);
    if (!data || !g_s.log || g_sent_lines >= 200) return;
    ++g_sent_lines;
    uint32_t map = 0, bits = 0;
    std::memcpy(&map, data + 0x10, 4);
    std::memcpy(&bits, data + 0x1C, 4);
    LOG_INFO("[net] Vagrants: one passed on to a linked game (lost in map index %u, through %u game(s) with this one)",
             (map >> 20) & 0xFF, (bits >> 20) & 0x3FF);
}

bool received(const uint8_t* ptde) {
    const uintptr_t d = db();
    if (!d || !ptde) return false;
    alignas(16) uint8_t data[kDataSize] = {};
    from_ptde(ptde, data);
    uintptr_t added = 0;
    __try {
        if (reinterpret_cast<bool (*)(uintptr_t, const uint8_t*)>(va(kDataOk))(d, data)) {
            added = reinterpret_cast<uintptr_t (*)(uintptr_t, const uint8_t*, uint8_t)>(va(kAdd))(d, data, 1);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        added = 0;
    }
    uint32_t map = 0, bits = 0;
    std::memcpy(&map, data + 0x10, 4);
    std::memcpy(&bits, data + 0x1C, 4);
    if (g_s.log && g_sent_lines < 200) {
        ++g_sent_lines;
        LOG_INFO("[net] Vagrants: one came from a linked game (lost in map index %u, through %u game(s)): %s; %d held",
                 (map >> 20) & 0xFF, (bits >> 20) & 0x3FF, added ? "added" : "turned down by the game", held());
    }
    return added != 0;
}

void install(const Settings& s) {
    g_s = s;
    g_s.wanders = (std::max)(2, (std::min)(s.wanders, 10));
    g_s.stay_seconds = (std::max)(10, (std::min)(s.stay_seconds, 300));
    g_s.cooldown_seconds = (std::max)(0, (std::min)(s.cooldown_seconds, 1800));
    g_s.humanity_min = (std::max)(1, (std::min)(s.humanity_min, 5));
    // The game's own values first (another build would have others: then nothing is changed).
    uint32_t a = 0, b = 0, hb = 0, stay = 0;
    const bool ours = read32(va(kItemA), &a) && read32(va(kItemB), &b) && read32(va(kHumanityB), &hb) &&
                      read32(va(kStay), &stay) && a == 10 && b == 20 && hb == 20 && stay == 0x43960000;  // 300.0f
    if (!ours) {
        LOG_ERROR("[net] Vagrants: the game's values are not the ones known (%u %u %u %08X); left alone", a, b, hb, stay);
    } else {
        const float stay_f = static_cast<float>(g_s.stay_seconds);
        uint32_t stay_bits = 0;
        std::memcpy(&stay_bits, &stay_f, 4);
        put32(va(kItemA), static_cast<uint32_t>(g_s.wanders));
        put32(va(kItemB), static_cast<uint32_t>(2 * g_s.wanders));
        put32(va(kHumanityB), static_cast<uint32_t>(2 * g_s.wanders));
        put32(va(kStay), stay_bits);
    }
    // The rest after a vagrant came: each level one ban of VagrantCooldown seconds, no grace (the game's table checked
    // first).
    static const float kGameRest[8] = {1800, 3000, 2100, 2700, 2400, 2400, 2400, 1800};
    bool rest_ok = true;
    for (int i = 0; i < 8 && rest_ok; ++i) {
        uint32_t v = 0, want = 0;
        std::memcpy(&want, &kGameRest[i], 4);
        rest_ok = read32(va(kRestTable) + 4 * i, &v) && v == want;
    }
    if (rest_ok) {
        const float ban = static_cast<float>(g_s.cooldown_seconds), none = 0;
        uint32_t ban_bits = 0, none_bits = 0;
        std::memcpy(&ban_bits, &ban, 4);
        std::memcpy(&none_bits, &none, 4);
        for (int level = 0; level < 4; ++level) {
            put32(va(kRestTable) + 8 * level, ban_bits);
            put32(va(kRestTable) + 8 * level + 4, none_bits);
        }
    } else {
        LOG_ERROR("[net] Vagrants: the game's rest table is not the one known; VagrantCooldown left alone");
    }
    // cmp ecx,5 -> cmp ecx,N
    const uint8_t cmp_n[3] = {0x83, 0xF9, static_cast<uint8_t>(g_s.humanity_min)};
    const bool humanity_ok = g_s.humanity_min == 5 || patch(kHumanityCmp, kHumanityCmpBytes, cmp_n, 3);
    if (!humanity_ok) {
        LOG_ERROR("[net] Vagrants: the humanity test at %llX does not match; VagrantHumanity left alone",
                  static_cast<unsigned long long>(kHumanityCmp));
    }
    const bool check = redirect_call(kCheckCall, kCheck, reinterpret_cast<const void*>(&hk_check), &g_check);
    g_spots = s.firelink_spots;
    if (g_spots) {
        g_msb_load_orig = reinterpret_cast<MsbLoadFn>(
            detour(kMsbLoad, kMsbLoadBytes, sizeof(kMsbLoadBytes), reinterpret_cast<void*>(&hk_msb_load)));
        if (!g_msb_load_orig) {
            g_spots = false;
            LOG_ERROR("[net] Vagrants: the map loader at %llX does not match this build; Firelink Shrine gets no "
                      "vagrant spots (%s)", static_cast<unsigned long long>(kMsbLoad), last_error());
        }
    }
    // The hand-offs are logged by sess's capture (handed_off): Remastered has no send site of its own.
    const bool send = true;
    g_installed = true;
    LOG_INFO("[net] Vagrants: lost items come as vagrants after %d games (VagrantWanders; the game's own 10), each game "
             "keeps one %d s (VagrantStay; the game's 300), passed on before leaving: %s%s",
             g_s.wanders, g_s.stay_seconds, g_s.pass_on_at_quit ? "yes" : "no (VagrantPassOnAtQuit)",
             check && send ? "" : "; the map loads' checks or the hand-offs are not logged (their sites do not match)");
    g_arrival_on = g_s.check_on_arrival && check;
    LOG_INFO("[net] Vagrants: a world rests %d s after one came (VagrantCooldown; the game's 1800 to 2400 s, longer "
             "with each), a lost bloodstain with %d or more humanity makes one (VagrantHumanity; the game's 5), one "
             "that arrives while its map is loaded is checked at once: %s",
             rest_ok ? g_s.cooldown_seconds : 1800, humanity_ok ? g_s.humanity_min : 5,
             g_arrival_on ? "yes" : g_s.check_on_arrival ? "no (the check's site does not match)"
                                                         : "no (VagrantCheckOnArrival)");
}

void tick() {
    if (!g_installed) return;
    if (InterlockedExchange(&g_test_pending, 0)) run_test();
    const LONG check_index = InterlockedExchange(&g_check_pending, -1);
    if (check_index >= 0) hk_check(static_cast<int>(check_index));
    if (g_firelink_waiting) {
        if (game::loading() || !game::player()) {
            g_firelink_ready_at = 0;
        } else if (!g_firelink_ready_at) {
            g_firelink_ready_at = GetTickCount64() + kFirelinkCheckDelay;
        } else if (GetTickCount64() >= g_firelink_ready_at) {
            InterlockedExchange(&g_firelink_waiting, 0);
            // Only where Firelink's map is loaded: Firelink, or the Undead Burg it loads with (the check also lays the
            // vagrants not yet far enough on its ground, which needs its map). Remastered: while game::map_id() is not
            // known there (-1), by the load's own checks (Firelink's index among them).
            const uint32_t here = static_cast<uint32_t>(game::map_id());
            bool run = here == 0x0A020000u || here == 0x0A010000u;
            if (game::map_id() == -1) {
                std::lock_guard<std::mutex> lock(g_indices_lock);
                run = g_loaded_maps.count(kFirelinkIndex) != 0;
            }
            if (g_s.log) {
                LOG_INFO("[net] Vagrants: Firelink's check, held until its load ended: %s (we are in map %08X, %d held)",
                         run ? "run now" : "left to Firelink's next load", here, held());
            }
            if (run) {
                g_firelink_now = true;
                hk_check(kFirelinkIndex);
                g_firelink_now = false;
            }
        }
    }
    {
        static bool was_loading = false;
        const bool loading = game::loading();
        if (loading && !was_loading) {
            // A load begins: its checks say which maps are loaded after it (Firelink's held check reads them too).
            std::lock_guard<std::mutex> lock(g_indices_lock);
            g_loaded_maps.clear();
            g_spent_maps.clear();
            g_live_maps.clear();
            g_arrival_tried.clear();
        }
        was_loading = loading;
        if (g_arrival_on && !loading) check_arrivals();
    }
    watch_window();
    host_spots_tick();
    if (g_s.log && game::player()) {
        std::string list;
        {
            std::lock_guard<std::mutex> lock(g_indices_lock);
            for (int i : g_load_indices) list += (list.empty() ? "" : ", ") + std::to_string(i);
            g_load_indices.clear();
        }
        static int told = 0;
        if (!list.empty() && ++told <= 30) {
            const int m = game::map_id();
            LOG_INFO("[net] Vagrants: the load checked map index(es) %s; we are in m%02d_%02d (%d held, %d linked games "
                     "to pass them to; -1 not known here)",
                     list.c_str(), (m >> 24) & 0xFF, (m >> 16) & 0xFF, held(), targets());
        }
    }
    if (g_s.pass_on_at_quit) {
        static bool asked = false;
        const bool quit = quitting();
        const bool now_asked = quit || return_state() != 0;
        if (now_asked && !asked) begin(quit ? "Quit Game" : "the return to the title");
        asked = now_asked;
    }
    pass_step();
}

void check_test(int map_index) { InterlockedExchange(&g_check_pending, map_index); }

namespace {

constexpr uintptr_t kChrByEntity = 0x480EB0;  // PTDE 0x00D6C360: (rcx [0x1C7B1B0], edx entity, 0, 0) -> character
// PTDE wrote the wake's fields itself (chr+0x14, the controller's +0xC4 bit 0x40 and 0xE32120, the entity block's bit
// 0); Remastered's wake (inside 0x7AE290) calls the item's kind (vtable +0x108; PTDE +0x84), writes chr+0x28 (PTDE
// +0x14) and calls 0x325B20(chr, 0), which puts the controller's bit (+0x68 -> +0x104, 0x37B580) and the entity block's
// ([[chr+0x18]+0x20] bit 0) in place: done the same way here.
constexpr uintptr_t kSetDisabled = 0x325B20;  // PTDE 0x00E69A40: (rcx character, dl disabled)
constexpr uintptr_t kChrKindSlot = 0x108;     // PTDE 0x84

uintptr_t chr_by_entity(int entity) {
    uintptr_t lua = 0;
    if (!read_ptr(va(game::kLuaEventsVar), &lua) || !lua) return 0;
    __try {
        return reinterpret_cast<uintptr_t (*)(uintptr_t, int, uintptr_t, uintptr_t)>(va(kChrByEntity))(lua, entity, 0,
                                                                                                      0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// A spot enemy waits hidden: its entity block's bit 0 ([[chr+0x18]+0x20]; PTDE [[chr+0xC]+0x14]), and its
// controller's state bit 0x40.
bool spot_hidden(uintptr_t chr) {
    uintptr_t ent = 0;
    uint8_t b = 0;
    return read_ptr(chr + 0x18, &ent) && ent && read8(ent + 0x20, &b) && (b & 1) != 0;
}

// The game's own wake of a spot enemy (PTDE 0xBD3E40: an item's kind first, then chr+0x14, the controller's state bit
// 0x40 off and put in place, the entity block's bit 0 off); `wake` false sets them back (hidden).
bool set_spot_awake(uintptr_t chr, uint16_t flags, bool wake) {
    uintptr_t vt = 0, fn = 0;
    if (!read_ptr(chr, &vt) || !vt || !read_ptr(vt + kChrKindSlot, &fn) || !fn) return false;
    __try {
        if (wake && !(flags & 0x10)) {
            reinterpret_cast<void (*)(uintptr_t, uint8_t)>(fn)(chr, static_cast<uint8_t>((flags >> 3) & 1));
        }
        if (wake) *ptr<uint8_t>(chr + 0x28) = 0;
        reinterpret_cast<void (*)(uintptr_t, uint8_t)>(va(kSetDisabled))(chr, wake ? 0 : 1);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

std::mutex g_host_lock;
std::vector<Spot> g_host_spots;      // the host's list as it last came
bool g_host_spots_new = false;
std::map<int, uint16_t> g_woken;     // the spot enemies we woke for the host (entity -> flags)
uint32_t g_woken_map = 0xFFFFFFFF;   // the map they were woken in (a load makes them anew)

void host_spots_tick() {
    const bool loading = game::loading() || !game::player();
    if (loading) {
        g_woken.clear();
        return;
    }
    std::vector<Spot> want;
    {
        std::lock_guard<std::mutex> lock(g_host_lock);
        if (!g_host_spots_new && g_woken.empty() && g_host_spots.empty()) return;
        g_host_spots_new = false;
        want = g_host_spots;
    }
    const uint32_t map = static_cast<uint32_t>(game::map_id());
    if (map != g_woken_map) {
        g_woken.clear();
        g_woken_map = map;
    }
    std::set<int> listed;
    for (const Spot& sp : want) {
        listed.insert(sp.entity);
        if (sp.flags & kSpotDead) continue;  // dead in the host's game: ours dies by its health report, if we woke it
        const uintptr_t chr = chr_by_entity(sp.entity);
        if (!chr) continue;
        uint32_t hp = 0;
        if (!read32(chr + kChrHp, &hp) || static_cast<int>(hp) <= 0) continue;
        if (!spot_hidden(chr)) {
            g_woken.emplace(sp.entity, sp.flags);
            continue;
        }
        if (set_spot_awake(chr, sp.flags, true)) {
            g_woken[sp.entity] = sp.flags;
            LOG_INFO("[net] Vagrants: the host's %s vagrant (spot enemy %d) shown here too", (sp.flags & 0x10) ? "humanity"
                     : "item", sp.entity);
        }
    }
    for (auto it = g_woken.begin(); it != g_woken.end();) {
        if (listed.count(it->first)) {
            ++it;
            continue;
        }
        const uintptr_t chr = chr_by_entity(it->first);
        uint32_t hp = 0;
        // Gone from the host's list: hidden again as the host's game hid it (one that fled), unless it died.
        if (chr && read32(chr + kChrHp, &hp) && static_cast<int>(hp) > 0 && !spot_hidden(chr)) {
            set_spot_awake(chr, it->second, false);
            LOG_INFO("[net] Vagrants: the host's vagrant (spot enemy %d) is out no more: hidden here again", it->first);
        }
        it = g_woken.erase(it);
    }
}

}  // namespace

size_t shown_spots(Spot* out, size_t max) {
    // The ones named last time, and those that left the record list dead (the game empties it on a kill): named on, as
    // dead, for kDeadNamed seconds, so the others' copies die by the health report and are not hidden first.
    static std::map<int, uint16_t> last;
    static std::map<int, std::pair<uint16_t, ULONGLONG>> dead;
    static uint32_t map_was = 0xFFFFFFFF;
    constexpr ULONGLONG kDeadNamed = 60000;
    const uint32_t map_now = static_cast<uint32_t>(game::map_id());
    if (map_now != map_was || game::loading()) {
        last.clear();
        dead.clear();
        map_was = map_now;
    }
    size_t n = 0;
    each(db(), kSpots, [&](uintptr_t slot) {
        if (n >= max) return;
        uint32_t ent = 0;
        uint16_t f = 0;
        if (!read32(slot, &ent) || !ent) return;
        __try {
            f = *ptr<uint16_t>(slot + 6);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return;
        }
        if (!(f & 1) || !(f & 2)) return;  // in use and woken
        const uintptr_t chr = chr_by_entity(static_cast<int>(ent));
        uint32_t hp = 0;
        // Hidden again (an item vagrant that fled hides itself): not out. A dead one stays named, as dead, until the
        // map is made again, so the others' copies die as ours did and are not hidden first.
        if (!chr || !read32(chr + kChrHp, &hp) || spot_hidden(chr)) return;
        out[n].entity = static_cast<int32_t>(ent);
        out[n].flags = static_cast<uint16_t>(f | (static_cast<int>(hp) <= 0 || (f & 4) ? kSpotDead : 0));
        ++n;
    });
    std::map<int, uint16_t> now_named;
    for (size_t k = 0; k < n; ++k) now_named[out[k].entity] = out[k].flags;
    const ULONGLONG t = GetTickCount64();
    for (const auto& e : last) {
        if (now_named.count(e.first) || dead.count(e.first)) continue;
        const uintptr_t chr = chr_by_entity(e.first);
        uint32_t hp = 0;
        if (chr && read32(chr + kChrHp, &hp) && static_cast<int>(hp) <= 0) dead[e.first] = {e.second, t};
    }
    for (auto it = dead.begin(); it != dead.end();) {
        if (t - it->second.second > kDeadNamed) {
            it = dead.erase(it);
            continue;
        }
        if (!now_named.count(it->first) && n < max) {
            out[n].entity = it->first;
            out[n].flags = static_cast<uint16_t>(it->second.first | kSpotDead);
            ++n;
        }
        ++it;
    }
    last = now_named;
    return n;
}

void set_host_spots(const Spot* spots, size_t n) {
    std::lock_guard<std::mutex> lock(g_host_lock);
    g_host_spots.assign(spots, spots + n);
    g_host_spots_new = true;
}

void add_test(int map_index, int wanders, bool humanity, uint32_t item) {
    g_test_item = item;
    g_test_index = map_index;
    g_test_wanders = (std::max)(1, (std::min)(wanders, 999));
    g_test_humanity = humanity;
    InterlockedExchange(&g_test_pending, 1);
}

}  // namespace coop::vagrants
