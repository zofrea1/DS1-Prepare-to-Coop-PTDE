// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// Remastered (x64) port of src/coop/talk.cpp. Each RVA carries its PTDE address. What Remastered changes: every talk
// struct is wider (offsets below), the naked hooks become an entry detour (line start), a detour that reads its own
// return address (line stop), a redirected call (page next, whose function is an Arxan jump stub) and a mid-hook (the
// subtitle test), and the subtitle window is menu id 0x93 with the talk window's mode at menu id 9.
#include "talk.h"

#include "game.h"
#include "hook.h"
#include "log.h"
#include "session.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <intrin.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <map>

#pragma intrinsic(_ReturnAddress)

namespace coop::talk {

namespace {

// ---------------------------------------------------------------- the game's talk player
// Every NPC with a talk script has a talker, made per map. [0x1C7B648] (PTDE [0x137D7C8]) keeps groups (+0x18 count,
// +0x20 array of 0x30; PTDE +0x14, +0x18, 0x1C), each group its maps' talk managers (+0x10 count, +0x18 array of 0x60;
// PTDE +8, +0xC, 0x3C), each manager its NPCs (+0x28 count, +0x20 array of 0x48: +0x20 the NPC's talk id, +0x28 its
// talker, +0x34 enabled; PTDE +0x18, +0x14, 0x2C: +0x10, +0x14, +0x1C). The talk id is the MSB part's (its script is
// t<id>.esd: Oscar in the Asylum is 181602, entity 6023), not the entity id: the 1.3.0 test build looked a character
// up by it as an entity, found none and sent no line (2026-10-29). The game finds the NPC by its talk id with 0x3712E0
// ((WorldChrMan, id) -> handle, < 0 none; PTDE 0xE3D560) and 0x371360 ((WorldChrMan, handle) -> character; PTDE
// 0xE3E3F0). The talker's player at +8 ("TP" below; PTDE +4): +0x14 the talk id, +0x18 the TalkParam row of the line
// (-1 none), +0x1C the page of it on screen (row +0x18 + +0x1C), +0x30/+0x34 a line paused part way, +0x4C the NPC's
// handle (-1: found by its talk id) (PTDE +0xC, +0x10, +0x14, +0x28/+0x2C, +0x44).
// TalkToPlayer (talk command 1:1; the call at 0x4DEF88 in the talk command executor 0x4DB340, PTDE 0xFCEB24 ->
// 0xD46BC0, which follows the TalkParam chain) starts a line with 0x4E0190 ((TP, row, seconds, a3); PTDE 0xD455C0,
// eax = row, stdcall(TP, seconds, a3)); the TP's tick (0x4E02F0; PTDE 0xD45430) turns the page with 0x4E0530 ((TP);
// false when there is none: the line ran out; PTDE 0xD453D0, esi = TP) once the voice ends or the player presses on;
// 0x4E09C0 ((TP); PTDE 0xD44410) stops a line that ran out (from 0x4E0530), was paused (TP +0x28) or was cut short.
// Both games take the seconds as an integer (no timed advance when <= 0) and keep a3 at TP+0x60.
constexpr uintptr_t kTalkMan = 0x1C7B648;     // PTDE 0x0137D7C8
constexpr uintptr_t kLineStart = 0x4E0190;    // PTDE 0x00D455C0
constexpr uintptr_t kPageNext = 0x4E0530;     // PTDE 0x00D453D0; an Arxan jump stub: called, never hooked
constexpr uintptr_t kPageCall = 0x4E0411;     // PTDE 0x00D45521: the tick's call of kPageNext
constexpr uintptr_t kLineStop = 0x4E09C0;     // PTDE 0x00D44410
// kLineStop's return address when kPageNext found no page left: its call at 0x4E056E in page next's body chunk (which
// the stub reaches; PTDE 0x00D453FF): `call 0x4E09C0 ; xor al,al` (no page left), the same bytes in the file and in the
// running game (the unwrapped image; the stub 0x4E0530 itself stays Arxan's jump). Checked at run time (kRanOutCall).
constexpr uintptr_t kRanOut = 0x4E0573;
constexpr uintptr_t kRanOutCallSite = 0x4E056E;
constexpr uintptr_t kWorldChrMan = 0x1C77E50;  // PTDE 0x0137D644
constexpr uintptr_t kHandleByTalk = 0x3712E0;  // PTDE 0x00E3D560: (WorldChrMan, talk id) -> handle, < 0 none
constexpr uintptr_t kChrByHandle = 0x371360;   // PTDE 0x00E3E3F0: (WorldChrMan, handle) -> character, or 0
// Our player's own talk. The talk window is one for all talkers: MenuMan [0x1C88D98] menu id 9 (+0x54; PTDE +0x40) is
// what it shows (1-3 a talk list or a box of our own talk: the bonfire's list, an NPC's Talk / Trade / Leave; 4 a
// line's subtitle). The bonfire's list is opened by talk command 1:10, which sets it to 1; its script then waits for a
// row (MenuMan +0xBB0, read by ESD function 23 through 0x71BA20; PTDE +0xB04) or for the list's own cancel. The tick of
// a talker whose line is on screen (+0x41 set, +0x44 the page's text; PTDE +0x39, +0x3C) puts the page on the talk
// window again every frame (0x4E0458: the text to MenuMan +0x808 with 0x71B930, the window to subtitle mode with
// 0x669E10, the subtitle up with menu id 0x93; PTDE 0xD45566 wrote +0x40 = 4 itself), and a line that runs out ends
// the player's conversation (0x4E0435 -> 0x4E0600: TalkMan +0xC1C, the talker the player talks to, becomes -1; PTDE
// 0xD4553E -> 0xD44350, +0x790). In the game only one talker speaks at a time, and its scripts wait for the window.
// Another game's line does not: the host's bonfire list, open or just asked for, was replaced by the subtitle of a
// line the guest's talk said near it, and the bonfire script waited for a row from a list nobody could see. The host
// sat at the fire for good: no list to leave by, no system menu (player report on 2.7.x, 2026-11-30). Another game's
// line now keeps out of our player's own talk: it is not begun while that talk is open, it stops when one opens, it
// never takes the window from it, and its end leaves our player's conversation alone.
constexpr uintptr_t kMenuMan = 0x1C88D98;       // PTDE 0x013786D0
constexpr uintptr_t kTalkWindow = 0x54;         // MenuMan, menu id 9 (PTDE +0x40)
constexpr uintptr_t kTalkListRow = 0xBB0;       // MenuMan (PTDE +0xB04): diagnostics only
constexpr uintptr_t kTalkOwner = 0xC1C;         // TalkMan: the talk id our player talks to, -1 none (PTDE +0x790)
constexpr uintptr_t kLinePlaying = 0xC18;       // TalkMan: a line is said, set by every talker (PTDE +0x78C)
constexpr uintptr_t kPageButton = 0xC10;        // TalkMan: the page button (PTDE +0x784)
constexpr uintptr_t kSubtitleShown = 0x27C;     // MenuMan, menu id 0x93: the subtitle is up (PTDE +0x268, id 0x8E)
// `mov eax,[rbx+44h] ; movaps xmm6,[rsp+30h] ; mov rdi,[rsp+60h] ; cmp eax,-1 ; je 0x4E047C` (rbx = TP; PTDE 0xD4554C
// `mov ecx,[edi+3Ch] ; cmp ecx,-1 ; je`): the page's text to the talk window, unless there is none. The mid-hook sits on
// the test (kSubtitleTest), after the registers are restored, and goes past it when another game's line must keep off.
constexpr uintptr_t kSubtitleSite = 0x4E0446;
constexpr uintptr_t kSubtitleTest = 0x4E0453;
constexpr uintptr_t kSubtitleOff = 0x4E047C;    // PTDE 0x00D45577: past it
constexpr uintptr_t kOwnerEndSite = 0x4E0435;   // PTDE 0x00D4553E: the tick's call of kOwnerEnd once its line ran out
constexpr uintptr_t kOwnerEnd = 0x4E0600;       // PTDE 0x00D44350: (TP, row)
constexpr uintptr_t kNoSound = 0x1C7A6F8;       // PTDE 0x01378533: diagnostics only
constexpr uintptr_t kEmptyVoice = 0x1D04008;    // PTDE 0x012C56FC: diagnostics only
// The TP's fields (PTDE in brackets).
constexpr uintptr_t kTpTalk = 0x14;        // [0xC]
constexpr uintptr_t kTpRow = 0x18;         // [0x10]
constexpr uintptr_t kTpPage = 0x1C;        // [0x14]
constexpr uintptr_t kTpPausedRow = 0x30;   // [0x28]
constexpr uintptr_t kTpPausedPage = 0x34;  // [0x2C]
constexpr uintptr_t kTpVoiceHeld = 0x10;   // [8]
constexpr uintptr_t kTpSaid = 0x41;        // [0x39]
constexpr uintptr_t kTpFresh = 0x42;       // [0x3A]: cleared by the talker's run each frame (0x4E043D)
constexpr uintptr_t kTpButton = 0x49;      // [0x41]
constexpr uintptr_t kTpHandle = 0x4C;      // [0x44]
constexpr uintptr_t kTpVoice = 0x50;       // [0x4C]: the voice's handle
constexpr uintptr_t kTpWait = 0x58;        // [0x58]: the timed advance
constexpr uintptr_t kTpElapsed = 0x5C;     // [0x5C]
constexpr float kHearReach = 30.0f;  // another game's line is played for a player this near the NPC
constexpr int kLogLines = 60;
constexpr int kLogSkips = 20;  // lines of another game not played here

void (*g_listener)(int, int, int, int, int, Kind) = nullptr;
void* g_start_orig = nullptr;
void* g_stop_orig = nullptr;
uintptr_t g_page_orig = 0;
uintptr_t g_owner_end_orig = 0;
bool g_ran_out_known = false;  // kRanOutCallSite calls kLineStop in this build
bool g_playing = false;  // our own call of the talk player: not told to the others
bool g_window_guard = false;  // hk_subtitle and hk_owner_end are in: another game's lines may be played here
int g_lines = 0;
int g_skips = 0;

// Lines of ours the others were told of, by TP: the NPC's talk id, the line and TalkToPlayer's other two arguments,
// for its pages.
struct Sent {
    int talk;
    int line;
    int a2;
    int a3;
};
std::map<uintptr_t, Sent> g_sent;
// Lines another game told us of, by TP. Each game turns its own copy's pages: when the voice of one ends, or when
// its player presses on. The speaker's turns come over too, and a listener whose copy had gone on by itself heard
// the same pages again when the speaker turned to them later: in the host's Firelink talk with the Crestfallen
// Warrior, whose pages turned only when the host pressed on (2026-10-29). A listener's copy goes at its own pace and
// takes only the speaker's turns to a page it has not shown yet; once it has run out it keeps the line, so the
// speaker's later pages of it are not said again.
struct Heard {
    double at;     // when it began here (or ran out)
    int line;      // the TalkParam line
    int furthest;  // the furthest page of it shown here
    bool over;     // ran out here
    double unrun_since = 0;  // our game has not run its talker since then (0: it runs; see tick)
    int talk = -1;           // the NPC's talk id: the talker at that address is still this NPC's (heard_valid)
};
std::map<uintptr_t, Heard> g_heard;
constexpr double kHeardKept = 120.0;  // a line that ran out here is known this long

double now() { return GetTickCount64() / 1000.0; }

int rd(uintptr_t addr) {
    uint32_t v = 0;
    return read32(addr, &v) ? static_cast<int>(v) : -1;
}

uintptr_t talk_man() {
    uintptr_t man = 0;
    return read_ptr(va(kTalkMan), &man) && man >= 0x10000 ? man : 0;
}

uintptr_t menu_man() {
    uintptr_t mm = 0;
    return read_ptr(va(kMenuMan), &mm) && mm >= 0x10000 ? mm : 0;
}

// The TalkParam row on screen, or -1.
int row_of(uintptr_t tp) {
    const int line = rd(tp + kTpRow);
    if (line == -1) return -1;
    return line + std::max(0, rd(tp + kTpPage));
}

// The character of the NPC with talk id `talk` in our game, or 0.
uintptr_t chr_by_talk(int talk) {
    uintptr_t wcm = 0;
    if (talk < 0 || !read_ptr(va(kWorldChrMan), &wcm) || !wcm) return 0;
    uintptr_t chr = 0;
    __try {
        const int handle = reinterpret_cast<int (*)(uintptr_t, int)>(va(kHandleByTalk))(wcm, talk);
        if (handle >= 0) chr = reinterpret_cast<uintptr_t (*)(uintptr_t, int)>(va(kChrByHandle))(wcm, handle);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        chr = 0;
    }
    return chr;
}

// The talker's player of the NPC with talk id `talk`, or 0. `range`: how near our player must be for our game to run
// that talker at all (the block's talk update 0x4E2FE0, PTDE 0xD42C80, runs a talker's script and its line, 0x4DED70
// -> 0x4E02F0, only while its NPC is nearer our player than the talker's own distance +0x8C (PTDE +0x88), or the map's
// +0x4C (PTDE +0x30) when that is below 0, and only while its entry +0x34 is set); a negative range: not run now.
uintptr_t find_tp(int talk, float* range = nullptr) {
    if (range) *range = -1.0f;
    const uintptr_t man = talk_man();
    uint32_t group_n = 0;
    uintptr_t groups = 0;
    if (!man || !read32(man + 0x18, &group_n) || !read_ptr(man + 0x20, &groups) || !groups) return 0;
    for (uint32_t g = 0; g < group_n && g < 64; ++g) {
        uint32_t map_n = 0;
        uintptr_t maps = 0;
        const uintptr_t group = groups + g * 0x30;
        if (!read32(group + 0x10, &map_n) || !read_ptr(group + 0x18, &maps) || !maps) continue;
        for (uint32_t m = 0; m < map_n && m < 64; ++m) {
            uint32_t entry_n = 0;
            uintptr_t entries = 0;
            const uintptr_t mgr = maps + m * 0x60;
            if (!read32(mgr + 0x28, &entry_n) || !read_ptr(mgr + 0x20, &entries) || !entries) continue;
            for (uint32_t e = 0; e < entry_n && e < 1024; ++e) {
                const uintptr_t entry = entries + e * 0x48;
                uintptr_t talker = 0;
                if (rd(entry + 0x20) != talk || !read_ptr(entry + 0x28, &talker) || !talker) continue;
                if (range) {
                    uint8_t on = 0;
                    float own_f = -1.0f, map_f = -1.0f;
                    if (!read(talker + 0x8C, &own_f)) own_f = -1.0f;
                    if (!read(mgr + 0x4C, &map_f)) map_f = -1.0f;
                    *range = (read8(entry + 0x34, &on) && on) ? (own_f >= 0.0f ? own_f : map_f) : -1.0f;
                }
                return talker + 8;
            }
        }
    }
    return 0;
}

// The line starts on our copy of the NPC. Without its handle the start turns no character towards our player:
// the NPC keeps facing whoever it talks to in the other game.
bool play(uintptr_t tp, int row, int a2, int a3) {
    uint32_t handle = 0;
    if (!read32(tp + kTpHandle, &handle)) return false;
    bool ok = true;
    g_playing = true;
    *ptr<uint32_t>(tp + kTpHandle) = 0xFFFFFFFF;
    __try {
        reinterpret_cast<void (*)(uintptr_t, int, int, int)>(va(kLineStart))(tp, row, a2, a3);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    *ptr<uint32_t>(tp + kTpHandle) = handle;
    g_playing = false;
    return ok;
}

void stop(uintptr_t tp) {
    g_playing = true;
    __try {
        reinterpret_cast<void (*)(uintptr_t)>(va(kLineStop))(tp);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    g_playing = false;
}

// True while our player has a talk of their own open, other than with the NPC of talk id `talk`: a talk list or box
// (the bonfire's list, an NPC's menu) on the talk window, or a conversation with another talker.
bool g_guard_test_off = false;  // RemoteControl `talkguard 0`: the guard is off, as before 2.8.0

bool own_talk_open(int talk) {
    if (g_guard_test_off) return false;
    uint32_t mode = 0, owner = 0;
    const uintptr_t mm = menu_man();
    if (mm && read32(mm + kTalkWindow, &mode) && mode >= 1 && mode <= 3) return true;
    const uintptr_t man = talk_man();
    if (man && read32(man + kTalkOwner, &owner)) {
        const int who = static_cast<int>(owner);
        if (who >= 0 && who != talk) return true;
    }
    return false;
}

// A line of our own game's is being said (one we told the others of).
bool own_line_said() {
    for (const auto& [tp, sent] : g_sent) {
        uint8_t on = 0;
        if (read8(tp + kTpSaid, &on) && on) return true;
    }
    return false;
}

// Another game's line on `tp` stops. The talker's stop clears the shared "a line is said" and "the subtitle is up"
// for every talker: right when no line of ours is said (that line set them), put back when one is.
void stop_heard(uintptr_t tp) {
    uint8_t playing = 0;
    uint32_t shown = 0;
    const bool ours = own_line_said();
    const uintptr_t man = talk_man();
    const uintptr_t mm = menu_man();
    const bool have_man = man && read8(man + kLinePlaying, &playing);
    const bool have_mm = mm && read32(mm + kSubtitleShown, &shown);
    stop(tp);
    if (!ours) return;
    if (have_man) *ptr<uint8_t>(man + kLinePlaying) = playing;
    if (have_mm) *ptr<uint32_t>(mm + kSubtitleShown) = shown;
}

// The talker of a line another game told us of is still where it was: a load, or its map's block going away as our
// player walks on, frees the talkers, and their memory is soon used again.
bool heard_valid(uintptr_t tp, const Heard& h) { return h.talk >= 0 && !game::loading() && find_tp(h.talk) == tp; }

// Another game's line, still said here.
bool heard_playing(uintptr_t tp) {
    const auto heard = g_heard.find(tp);
    return heard != g_heard.end() && !heard->second.over && heard->second.talk == rd(tp + kTpTalk);
}

int g_kept_out = 0;  // log lines

// The talker's tick, every frame its line is said: false keeps the page's text off the talk window.
bool subtitle_allowed(uintptr_t tp) {
    if (!heard_playing(tp) || !own_talk_open(rd(tp + kTpTalk))) return true;
    if (++g_kept_out <= kLogSkips) {
        LOG_INFO("[coop] NPC (talk %d): another game's line %d keeps off our talk window (our own talk is open)",
                 rd(tp + kTpTalk), row_of(tp));
    }
    return false;
}

// The talker's tick, once its line ran out: false leaves our player's conversation as it is. Another game's line was
// never part of it (our player's conversation is begun by our own talk scripts' lines, command 1:1).
bool owner_end_allowed(uintptr_t tp) {
    const auto heard = g_heard.find(tp);
    if (g_guard_test_off || heard == g_heard.end() || heard->second.talk != rd(tp + kTpTalk)) return true;
    uint32_t owner = 0;
    const uintptr_t man = talk_man();
    return man && read32(man + kTalkOwner, &owner) && static_cast<int>(owner) == rd(tp + kTpTalk);
}

// ---------------------------------------------------------------- our game's lines
// True: the line is not started (the NPC says it already, from another game).
bool line_started(int row, uintptr_t tp, int a2, int a3) {
    if (g_playing) return false;
    g_sent.erase(tp);  // a talker of a map unloaded since can have the same address
    const auto heard = g_heard.find(tp);
    if (heard != g_heard.end()) {
        // Our own game makes the NPC speak while it says another game's line: ours goes on. Each game's script can
        // react to the same blow or death; the line it says already is not started again.
        const bool same = !heard->second.over && row_of(tp) == row && now() - heard->second.at < 10.0;
        g_heard.erase(heard);
        if (same) return true;
    }
    if (!g_listener || !session::active()) return false;
    const int talk = rd(tp + kTpTalk);
    if (!chr_by_talk(talk)) return false;
    // A paused line goes on from its page (0x4E0190's own test; PTDE 0xD455C0's).
    const int from = rd(tp + kTpPausedRow) == row ? row + std::max(0, rd(tp + kTpPausedPage)) : row;
    g_sent[tp] = Sent{talk, row, a2, a3};
    if (++g_lines <= kLogLines) LOG_INFO("[coop] NPC (talk %d) says line %d here: told the others", talk, from);
    g_listener(talk, row, from, a2, a3, kStart);
    return false;
}

void page_turned(uintptr_t tp, int more) {
    if (g_playing || !more) return;
    const auto heard = g_heard.find(tp);
    if (heard != g_heard.end()) {
        heard->second.furthest = std::max(heard->second.furthest, row_of(tp));
        return;
    }
    const auto s = g_sent.find(tp);
    if (s == g_sent.end() || !g_listener || !session::active()) return;
    g_listener(s->second.talk, s->second.line, row_of(tp), s->second.a2, s->second.a3, kPage);
}

// `ret`: kLineStop's return address as an RVA.
void line_stopped(uintptr_t ret, uintptr_t tp) {
    if (g_playing) return;
    const bool ran_out = g_ran_out_known && ret == kRanOut;
    const auto heard = g_heard.find(tp);
    if (heard != g_heard.end()) {
        if (ran_out && !heard->second.over) {
            heard->second.furthest = std::max(heard->second.furthest, row_of(tp));
            heard->second.over = true;
            heard->second.at = now();
        } else {
            if (!ran_out && ++g_lines <= kLogLines) {
                LOG_INFO("[coop] NPC (talk %d): another game's line %d was stopped here by this game (from +%llX)",
                         rd(tp + kTpTalk), row_of(tp), static_cast<unsigned long long>(ret));
            }
            g_heard.erase(heard);
        }
    }
    const auto s = g_sent.find(tp);
    if (s == g_sent.end()) return;
    const Sent sent = s->second;
    const int row = row_of(tp);
    g_sent.erase(s);
    // A line that ran out runs out in the other games too.
    if (ran_out || !g_listener || !session::active()) return;
    g_listener(sent.talk, sent.line, row, 0, 0, kEnd);
}

// PTDE: naked, eax = row, stdcall(TP, seconds, a3).
void hk_line_start(uintptr_t tp, int row, int a2, int a3) {
    if (line_started(row, tp, a2, a3)) return;
    reinterpret_cast<void (*)(uintptr_t, int, int, int)>(g_start_orig)(tp, row, a2, a3);
}

// The tick's call of kPageNext (PTDE: naked, esi = TP).
char hk_page_next(uintptr_t tp) {
    const char more = reinterpret_cast<char (*)(uintptr_t)>(g_page_orig)(tp);
    page_turned(tp, more ? 1 : 0);
    return more;
}

// PTDE: naked, read its return address off the stack. Reached by the detour's jump, so its own return address is
// the game's caller's.
__declspec(noinline) void hk_line_stop(uintptr_t tp) {
    const uintptr_t from = reinterpret_cast<uintptr_t>(_ReturnAddress()) - image();
    line_stopped(from, tp);
    reinterpret_cast<void (*)(uintptr_t)>(g_stop_orig)(tp);
}

// At kSubtitleTest (rbx = TP; PTDE jumped to from 0xD4554C, edi = TP): past the page's text when it must keep off;
// else the game's own test runs.
void hk_subtitle(Regs& r) {
    if (!subtitle_allowed(r.rbx)) jump_rva(r, kSubtitleOff);  // eax is not read past it
}

// The tick's call of kOwnerEnd (TP, row).
void hk_owner_end(uintptr_t tp, int row) {
    if (!owner_end_allowed(tp)) return;
    reinterpret_cast<void (*)(uintptr_t, int)>(g_owner_end_orig)(tp, row);
}

}  // namespace

bool install() {
    // mov [rsp+8],rbx ; mov [rsp+10h],rbp ; mov [rsp+18h],rsi ; push rdi
    static const uint8_t start_k[16] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C,
                                        0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57};
    // mov [rsp+8],rbx ; push rdi ; sub rsp,30h ; mov byte [rcx+41h],0
    static const uint8_t stop_k[14] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48,
                                       0x83, 0xEC, 0x30, 0xC6, 0x41, 0x41, 0x00};
    // call kLineStop, in page next's body chunk (runtime check: it sits behind an Arxan stub)
    static const uint8_t kRanOutCall[5] = {0xE8, 0x4D, 0x04, 0x00, 0x00};
    g_ran_out_known = bytes_match(kRanOutCallSite, kRanOutCall, sizeof(kRanOutCall));
    if (!g_ran_out_known) {
        LOG_ERROR("[coop] NPC voice lines: page next's stop at +%llX is not the expected call (%s); a line that runs out "
                  "is told to the others as cut short",
                  static_cast<unsigned long long>(kRanOutCallSite), last_error());
    }
    g_start_orig = detour(kLineStart, start_k, sizeof(start_k), reinterpret_cast<void*>(&hk_line_start));
    if (g_start_orig) g_stop_orig = detour(kLineStop, stop_k, sizeof(stop_k), reinterpret_cast<void*>(&hk_line_stop));
    const bool page =
        g_stop_orig && redirect_call(kPageCall, kPageNext, reinterpret_cast<const void*>(&hk_page_next), &g_page_orig);
    if (!g_start_orig || !g_stop_orig || !page) {
        LOG_ERROR("[coop] NPC voice lines: the talk player did not match this build (%s; lines stay with their speaker)",
                  last_error());
        return false;
    }
    // Without these another game's line is not played here at all (g_window_guard).
    static const uint8_t subtitle_k[18] = {0x8B, 0x43, 0x44, 0x0F, 0x28, 0x74, 0x24, 0x30, 0x48,
                                           0x8B, 0x7C, 0x24, 0x60, 0x83, 0xF8, 0xFF, 0x74, 0x24};
    static const uint8_t test_k[5] = {0x83, 0xF8, 0xFF, 0x74, 0x24};  // cmp eax,-1 ; je 0x4E047C
    if (bytes_match(kSubtitleSite, subtitle_k, sizeof(subtitle_k)) &&
        redirect_call(kOwnerEndSite, kOwnerEnd, reinterpret_cast<const void*>(&hk_owner_end), &g_owner_end_orig) &&
        mid_hook(kSubtitleTest, test_k, sizeof(test_k), &hk_subtitle)) {
        g_window_guard = true;
    } else {
        LOG_ERROR("[coop] NPC voice lines: the talk window guard did not match this build (%s; another game's lines "
                  "are not played here)", last_error());
    }
    LOG_INFO("[coop] NPC voice lines are heard by every player near the NPC");
    return true;
}

void set_listener(void (*fn)(int, int, int, int, int, Kind)) { g_listener = fn; }

// A page of our own line that has not turned for kStuckPage is logged once, with what the tick (0x4E02F0; PTDE
// 0xD45430) tests: the voice done (0x1003980 on TP+0x50, which answers at once when that handle is the empty one
// [0x1D04008]; PTDE 0x6D13F0, +0x4C, [0x12C56FC]) and +0x10 clear, or the timed advance (+0x58 a time, not -1, against
// +0x5C), or the button (TalkMan +0xC10; PTDE +0x784) when +0x49 is set or +0x58 is -1. The host's own Firelink talk
// turned only on the button (2026-10-29). Its turn is logged too.
constexpr double kStuckPage = 15.0;
struct Watch {
    int row = -1;
    double since = 0;
    bool told = false;
};
std::map<uintptr_t, Watch> g_watch;

void tick() {
    // Our player opened a talk of their own (sat at a bonfire, spoke to an NPC) while another game's line is said
    // here: it stops, so its subtitle and its end stay out of that talk.
    if (game::loading()) {
        g_heard.clear();  // the talkers are freed
    }
    for (auto it = g_heard.begin(); it != g_heard.end();) {
        const uintptr_t tp = it->first;
        if (!it->second.over && !heard_valid(tp, it->second)) {
            it = g_heard.erase(it);  // its talker is gone: nothing of it is said any more
            continue;
        }
        const int talk = it->second.talk;
        if (it->second.over || rd(tp + kTpRow) == -1 || !own_talk_open(talk)) {
            ++it;
            continue;
        }
        if (++g_kept_out <= kLogSkips) {
            LOG_INFO("[coop] NPC (talk %d): another game's line %d stops here, our player has a talk of their own",
                     talk, row_of(tp));
        }
        it = g_heard.erase(it);
        stop_heard(tp);
    }
    // Another game's line whose talker our game does not run: its NPC is farther from our player than the talker's
    // own talk distance (find_tp), or our player went away from it. The line never turned a page or ran out here, and
    // it kept the game's "a line is said" on (TalkMan +0xC18; PTDE +0x78C), which keeps the action button from every
    // talk: the bonfire's "Rest" and its list's choices did nothing, an NPC could not be spoken to, until a load. The
    // talker's run clears +0x42 every frame (0x4E043D; PTDE +0x3A at 0xD45543); it is set again here each frame, and a
    // line whose +0x42 stayed set for half a second is stopped. (+0x42 also keeps our player's button from turning
    // another game's page; its voice and its timer still do.)
    const double t_now = now();
    for (auto it = g_heard.begin(); it != g_heard.end();) {
        const uintptr_t tp = it->first;
        Heard& h = it->second;
        if (h.over || rd(tp + kTpRow) == -1) {
            ++it;
            continue;
        }
        uint8_t fresh = 0;
        read8(tp + kTpFresh, &fresh);
        if (!fresh) {
            h.unrun_since = 0;
        } else if (h.unrun_since == 0) {
            h.unrun_since = t_now;
        } else if (t_now - h.unrun_since >= 0.5) {
            if (++g_kept_out <= kLogSkips) {
                LOG_INFO("[coop] NPC (talk %d): another game's line %d stops here, our game does not run that NPC's "
                         "talk from where our player stands", rd(tp + kTpTalk), row_of(tp));
            }
            it = g_heard.erase(it);
            stop_heard(tp);
            continue;
        }
        *ptr<uint8_t>(tp + kTpFresh) = 1;
        ++it;
    }
    if (g_sent.empty()) {
        g_watch.clear();
        return;
    }
    static int lines = 0;
    const double t = now();
    for (auto it = g_watch.begin(); it != g_watch.end();) {
        it = g_sent.count(it->first) ? std::next(it) : g_watch.erase(it);
    }
    for (const auto& [tp, sent] : g_sent) {
        Watch& w = g_watch[tp];
        const int row = row_of(tp);
        if (row != w.row) {
            if (w.told && lines < 40) {
                ++lines;
                LOG_INFO("[coop] NPC (talk %d): our page %d turned after %.1f s", sent.talk, w.row, t - w.since);
            }
            w = Watch{row, t, false};
            continue;
        }
        if (w.told || t - w.since < kStuckPage || lines >= 40) continue;
        w.told = true;
        ++lines;
        uint32_t handle = 0, empty = 0;
        uint8_t playing = 0, fresh = 0, button_set = 0, held = 0, nosound = 0, button = 0;
        float wait_f = 0, elapsed_f = 0;
        read32(tp + kTpVoice, &handle);
        read32(va(kEmptyVoice), &empty);
        read(tp + kTpWait, &wait_f);
        read(tp + kTpElapsed, &elapsed_f);
        read8(tp + kTpSaid, &playing);
        read8(tp + kTpFresh, &fresh);
        read8(tp + kTpButton, &button_set);
        read8(tp + kTpVoiceHeld, &held);
        read8(va(kNoSound), &nosound);
        if (const uintptr_t man = talk_man()) read8(man + kPageButton, &button);
        LOG_INFO("[coop] NPC (talk %d): our page %d has not turned for %.0f s: voice %08X%s, +10 %u, +41 %u, +42 %u, "
                 "+49 %u, timed %.2f/%.2f, no sound %u, button %u", sent.talk, row, t - w.since, handle,
                 handle == empty ? " (none)" : "", held, playing, fresh, button_set, wait_f, elapsed_f, nosound, button);
    }
}

void remote(int talk, int line, int row, int a2, int a3, Kind kind) {
    if (!g_window_guard || game::loading() || !game::player()) return;
    const uintptr_t chr = chr_by_talk(talk);
    float range = -1.0f;
    const uintptr_t tp = chr ? find_tp(talk, &range) : 0;
    if (!tp) {
        if (kind != kEnd && ++g_skips <= kLogSkips) {
            LOG_INFO("[coop] NPC (talk %d) says line %d in another game: not here (%s)", talk, row,
                     chr ? "no talker" : "no character");
        }
        return;
    }
    auto heard = g_heard.find(tp);
    if (heard != g_heard.end() && heard->second.over && now() - heard->second.at > kHeardKept) {
        g_heard.erase(heard);
        heard = g_heard.end();
    }
    if (kind == kEnd) {
        if (heard != g_heard.end()) {
            const bool said = !heard->second.over && rd(tp + kTpRow) != -1;
            g_heard.erase(heard);
            if (said) stop_heard(tp);
        }
        return;
    }
    if (kind == kPage && heard != g_heard.end() && heard->second.line == line && row <= heard->second.furthest) {
        return;  // shown here already: this copy went on by itself
    }
    game::Vec3 me{}, at{};
    if (!game::position(&me, nullptr) || !game::chr_position(chr, &at)) return;
    const float dx = me.x - at.x, dy = me.y - at.y, dz = me.z - at.z;
    const float d2 = dx * dx + dy * dy + dz * dz;
    if (d2 > kHearReach * kHearReach) {
        if (++g_skips <= kLogSkips) {
            LOG_INFO("[coop] NPC (talk %d) says line %d in another game: %.0f m from us, not heard", talk, row,
                     std::sqrt(d2));
        }
        return;
    }
    if (range < 0.0f || d2 >= range * range) {
        if (++g_skips <= kLogSkips) {
            LOG_INFO("[coop] NPC (talk %d) says line %d in another game: %.0f m from us, beyond its talk distance here "
                     "(%.0f m), not heard", talk, row, std::sqrt(d2), range);
        }
        return;
    }
    if (own_talk_open(talk)) {
        if (++g_skips <= kLogSkips) {
            LOG_INFO("[coop] NPC (talk %d) says line %d in another game: not here, our player has a talk of their own",
                     talk, row);
        }
        return;
    }
    if (rd(tp + kTpRow) != -1) {
        if (heard == g_heard.end() || heard->second.over) {  // a line of our own game's: it is not cut short
            if (++g_skips <= kLogSkips) {
                LOG_INFO("[coop] NPC (talk %d) says line %d in another game: it says our line %d here", talk, row,
                         row_of(tp));
            }
            return;
        }
        if (row_of(tp) == row) return;  // on that page already
        stop(tp);
        g_heard.erase(tp);
    }
    if (!play(tp, row, a2, a3)) {
        if (++g_skips <= kLogSkips) LOG_INFO("[coop] NPC (talk %d): line %d from another game faulted here", talk, row);
        return;
    }
    g_heard[tp] = Heard{now(), line, row, false};
    g_heard[tp].talk = talk;
    if (++g_lines <= kLogLines) {
        LOG_INFO("[coop] NPC (talk %d) says line %d from another game here (%.0f m from us, its talk distance %.0f m)",
                 talk, row, std::sqrt(d2), range);
    }
}

void test_hear(int talk, int line) {
    // TalkToPlayer's own arguments (no timed advance; 0x4DEF7B passes -1 as the last). PTDE passed -1.0f's bits,
    // which the integer seconds also read as below 0.
    LOG_INFO("[diag] talkhear: NPC (talk %d) line %d as if from another game", talk, line);
    remote(talk, line, line, -1, -1, kStart);
}

void set_guard_test(bool on) {
    g_guard_test_off = !on;
    LOG_INFO("[diag] talkguard: our own talk's guard %s", on ? "on" : "OFF (as before 2.8.0)");
}

int test_state(char* out, int size) {
    uint32_t mode = 0, row = 0, owner = 0;
    uint8_t playing = 0;
    if (const uintptr_t mm = menu_man()) {
        read32(mm + kTalkWindow, &mode);
        read32(mm + kTalkListRow, &row);
    }
    if (const uintptr_t man = talk_man()) {
        read32(man + kTalkOwner, &owner);
        read8(man + kLinePlaying, &playing);
    }
    int heard = 0;
    for (const auto& h : g_heard) heard += h.second.over ? 0 : 1;
    int n = std::snprintf(out, size, "talk window %d, row %d, talking to %d, line said %u, another game's lines %d, guard %s",
                          static_cast<int>(mode), static_cast<int>(row), static_cast<int>(owner), playing, heard,
                          g_guard_test_off ? "off" : g_window_guard ? "on" : "not installed");
    for (const auto& [tp, h] : g_heard) {
        if (n < 0 || n >= size - 80) break;
        if (h.over) continue;
        uint8_t said = 0, fresh = 0;
        read8(tp + kTpSaid, &said);
        read8(tp + kTpFresh, &fresh);
        n += std::snprintf(out + n, size - n, "; talk %d row %d said %u unrun %u", h.talk, row_of(tp), said, fresh);
    }
    return n;
}

}  // namespace coop::talk
