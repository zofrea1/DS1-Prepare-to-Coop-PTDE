// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#include "talk.h"

#include "game.h"
#include "hook.h"
#include "log.h"
#include "session.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <map>

namespace coop::talk {

namespace {

// ---------------------------------------------------------------- the game's talk player
// Every NPC with a talk script has a talker (0xA8 bytes, made per map by 0xD43400). [0x137D7C8] keeps groups (+0x14
// count, +0x18 array of 0x1C), each group its maps' talk managers (+8 count, +0xC array of 0x3C), each manager its
// NPCs (+0x18 count, +0x14 array of 0x2C: +0x10 the NPC's talk id, +0x14 its talker). The talk id is the MSB part's
// (its script is t<id>.esd: Oscar in the Asylum is 181602, entity 6023), not the entity id: the 1.3.0 test build
// looked a character up by it as an entity, found none and sent no line (2026-10-29). The game finds the NPC by its
// talk id with 0xE3D560 (thiscall(WorldChrMan, id) -> handle, < 0 none; each block's table +0x58 count, +0x5C pairs
// {talk id, handle}) and 0xE3E3F0 (esi = WorldChrMan, edx = handle -> character). The talker's player at +4 ("TP"
// below): +0xC the talk id, +0x10 the TalkParam row of the line (-1 none), +0x14 the page of it on screen (row +0x10
// + +0x14), +0x28/+0x2C a line paused part way, +0x44 the NPC's handle (-1: found by its talk id).
// TalkToPlayer (talk command 1:1, 0xFCEB24 -> 0xD46BC0, which follows the TalkParam chain) starts a line with
// 0xD455C0 (eax = row, stdcall(TP, a2, a3)); the TP's tick (0xD45430) turns the page with 0xD453D0 (esi = TP; false
// when there is none: the line ran out) once the voice ends or the player presses on; 0xD44410 (stdcall(TP)) stops
// a line that ran out (from 0xD453D0), was paused (TP +0x20) or was cut short.
constexpr uint32_t kTalkMan = 0x0137D7C8;
constexpr uint32_t kLineStart = 0x00D455C0;
constexpr uint32_t kPageNext = 0x00D453D0;
constexpr uint32_t kPageCall = 0x00D45521;  // the tick's call of kPageNext
constexpr uint32_t kLineStop = 0x00D44410;
constexpr uint32_t kRanOut = 0x00D453FF;  // kLineStop's return address when kPageNext found no page left
constexpr uint32_t kWorldChrMan = 0x0137D644;
constexpr uint32_t kHandleByTalk = 0x00E3D560;  // thiscall(WorldChrMan, talk id) -> handle, < 0 none; ret 4
constexpr uint32_t kChrByHandle = 0x00E3E3F0;   // esi = WorldChrMan, edx = handle -> character, or 0
// Our player's own talk. The talk window is one for all talkers: MenuMan [0x13786D0] +0x40 is what it shows (1-3 a
// talk list or a box of our own talk: the bonfire's list, an NPC's Talk / Trade / Leave; 4 a line's subtitle).
// The bonfire's list is opened by talk command 1:10 (0xFCEB24's case 10 -> 0xC2A650, +0x40 = 1); its script then
// waits for a row (MenuMan +0xB04) or for the list's own cancel. The tick of a talker whose line is on screen (+0x39
// set, +0x3C the page's text) sets +0x40 = 4 again every frame (0xD45566), and a line that runs out ends the
// player's conversation (0xD4553E -> 0xD44350: TalkMan +0x790, the talker the player talks to, becomes -1). In the
// game only one talker speaks at a time, and its scripts wait for the window. Another game's line does not: the
// host's bonfire list, open or just asked for, was replaced by the subtitle of a line the guest's talk said near it,
// and the bonfire script waited for a row from a list nobody could see. The host sat at the fire for good: no list
// to leave by, no system menu (player report on 2.7.x, 2026-11-30). Another game's line now keeps out of our
// player's own talk: it is not begun while that talk is open, it stops when one opens, it never takes the window
// from it, and its end leaves our player's conversation alone.
constexpr uint32_t kMenuMan = 0x013786D0;
constexpr uint32_t kTalkOwner = 0x790;          // TalkMan: the talk id our player talks to, -1 none
constexpr uint32_t kLinePlaying = 0x78C;        // TalkMan: a line is said (set by every talker's start and stop)
constexpr uint32_t kSubtitleShown = 0x268;      // MenuMan: the subtitle is up (cleared by every talker's stop)
constexpr uint32_t kSubtitleSite = 0x00D4554C;  // mov ecx,[edi+3Ch] ; cmp ecx,-1 ; je 0xD45577 (edi = TP)
constexpr uint32_t kSubtitleOn = 0x00D45554;    // the page's text goes to the talk window
constexpr uint32_t kSubtitleOff = 0x00D45577;   // past it
constexpr uint32_t kOwnerEndSite = 0x00D4553E;  // the tick's call of kOwnerEnd once its line ran out (edi = TP)
constexpr uint32_t kOwnerEnd = 0x00D44350;
constexpr float kHearReach = 30.0f;  // another game's line is played for a player this near the NPC
constexpr int kLogLines = 60;
constexpr int kLogSkips = 20;  // lines of another game not played here

void (*g_listener)(int, int, int, int, int, Kind) = nullptr;
void* g_start_orig = nullptr;
void* g_stop_orig = nullptr;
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
std::map<uint32_t, Sent> g_sent;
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
std::map<uint32_t, Heard> g_heard;
constexpr double kHeardKept = 120.0;  // a line that ran out here is known this long

double now() { return GetTickCount64() / 1000.0; }

int rd(uint32_t addr) {
    uint32_t v = 0;
    return read32(addr, &v) ? static_cast<int>(v) : -1;
}

// The TalkParam row on screen, or -1.
int row_of(uint32_t tp) {
    const int line = rd(tp + 0x10);
    if (line == -1) return -1;
    return line + std::max(0, rd(tp + 0x14));
}

// The character of the NPC with talk id `talk` in our game, or 0.
uint32_t chr_by_talk(int talk) {
    uint32_t wcm = 0;
    if (talk < 0 || !read32(kWorldChrMan, &wcm) || !wcm) return 0;
    uint32_t chr = 0;
    __try {
        __asm {
            push esi
            mov esi, wcm
            push talk
            mov ecx, esi
            mov eax, kHandleByTalk
            call eax
            test eax, eax
            jl none
            mov edx, eax
            mov eax, kChrByHandle
            call eax
            jmp done
        none:
            xor eax, eax
        done:
            pop esi
            mov chr, eax
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        chr = 0;
    }
    return chr;
}

// The talker's player of the NPC with talk id `talk`, or 0. `range`: how near our player must be for our game to run
// that talker at all (the block's talk update 0xD42C80 runs a talker's script and its line, 0xD46D20 -> 0xD45430, only
// while its NPC is nearer our player than the talker's own distance +0x88, or the map's +0x30 when that is below 0,
// and only while its entry +0x1C is set); a negative range: not run now.
uint32_t find_tp(int talk, float* range = nullptr) {
    if (range) *range = -1.0f;
    uint32_t man = 0, groups = 0, group_n = 0;
    if (!read32(kTalkMan, &man) || !man || !read32(man + 0x14, &group_n) || !read32(man + 0x18, &groups) || !groups) {
        return 0;
    }
    for (uint32_t g = 0; g < group_n && g < 64; ++g) {
        uint32_t maps = 0, map_n = 0;
        const uint32_t group = groups + g * 0x1C;
        if (!read32(group + 8, &map_n) || !read32(group + 0xC, &maps) || !maps) continue;
        for (uint32_t m = 0; m < map_n && m < 64; ++m) {
            uint32_t entries = 0, entry_n = 0;
            const uint32_t mgr = maps + m * 0x3C;
            if (!read32(mgr + 0x18, &entry_n) || !read32(mgr + 0x14, &entries) || !entries) continue;
            for (uint32_t e = 0; e < entry_n && e < 1024; ++e) {
                const uint32_t entry = entries + e * 0x2C;
                uint32_t talker = 0;
                if (rd(entry + 0x10) != talk || !read32(entry + 0x14, &talker) || !talker) continue;
                if (range) {
                    uint32_t own = 0, map = 0;
                    uint8_t on = 0;
                    float own_f = -1.0f, map_f = -1.0f;
                    if (read32(talker + 0x88, &own)) std::memcpy(&own_f, &own, 4);
                    if (read32(mgr + 0x30, &map)) std::memcpy(&map_f, &map, 4);
                    *range = (read8(entry + 0x1C, &on) && on) ? (own_f >= 0.0f ? own_f : map_f) : -1.0f;
                }
                return talker + 4;
            }
        }
    }
    return 0;
}

// The line starts on our copy of the NPC. Without its handle the start turns no character towards our player:
// the NPC keeps facing whoever it talks to in the other game.
bool play(uint32_t tp, int row, int a2, int a3) {
    uint32_t handle = 0;
    if (!read32(tp + 0x44, &handle)) return false;
    bool ok = true;
    g_playing = true;
    *ptr<uint32_t>(tp + 0x44) = 0xFFFFFFFF;
    __try {
        __asm {
            push a3
            push a2
            push tp
            mov eax, row
            mov ecx, kLineStart
            call ecx
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    *ptr<uint32_t>(tp + 0x44) = handle;
    g_playing = false;
    return ok;
}

void stop(uint32_t tp) {
    g_playing = true;
    __try {
        __asm {
            push tp
            mov eax, kLineStop
            call eax
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    g_playing = false;
}

// True while our player has a talk of their own open, other than with the NPC of talk id `talk`: a talk list or box
// (the bonfire's list, an NPC's menu) on the talk window, or a conversation with another talker.
bool g_guard_test_off = false;  // RemoteControl `talkguard 0`: the guard is off, as before 2.8.0

bool own_talk_open(int talk) {
    if (g_guard_test_off) return false;
    uint32_t mm = 0, mode = 0, man = 0, owner = 0;
    if (read32(kMenuMan, &mm) && mm && read32(mm + 0x40, &mode) && mode >= 1 && mode <= 3) return true;
    if (read32(kTalkMan, &man) && man && read32(man + kTalkOwner, &owner)) {
        const int who = static_cast<int>(owner);
        if (who >= 0 && who != talk) return true;
    }
    return false;
}

// A line of our own game's is being said (one we told the others of).
bool own_line_said() {
    for (const auto& [tp, sent] : g_sent) {
        uint8_t on = 0;
        if (read8(tp + 0x39, &on) && on) return true;
    }
    return false;
}

// Another game's line on `tp` stops. The talker's stop clears the shared "a line is said" and "the subtitle is up"
// for every talker: right when no line of ours is said (that line set them), put back when one is.
void stop_heard(uint32_t tp) {
    uint32_t man = 0, mm = 0;
    uint8_t playing = 0;
    uint32_t shown = 0;
    const bool ours = own_line_said();
    const bool have_man = read32(kTalkMan, &man) && man && read8(man + kLinePlaying, &playing);
    const bool have_mm = read32(kMenuMan, &mm) && mm && read32(mm + kSubtitleShown, &shown);
    stop(tp);
    if (!ours) return;
    if (have_man) *ptr<uint8_t>(man + kLinePlaying) = playing;
    if (have_mm) *ptr<uint32_t>(mm + kSubtitleShown) = shown;
}

// The talker of a line another game told us of is still where it was: a load, or its map's block going away as our
// player walks on, frees the talkers, and their memory is soon used again.
bool heard_valid(uint32_t tp, const Heard& h) { return h.talk >= 0 && !game::loading() && find_tp(h.talk) == tp; }

// Another game's line, still said here.
bool heard_playing(uint32_t tp) {
    const auto heard = g_heard.find(tp);
    return heard != g_heard.end() && !heard->second.over && heard->second.talk == rd(tp + 0xC);
}

int g_kept_out = 0;  // log lines

// The talker's tick, every frame its line is said: false keeps the page's text off the talk window.
bool __stdcall subtitle_allowed(uint32_t tp) {
    if (!heard_playing(tp) || !own_talk_open(rd(tp + 0xC))) return true;
    if (++g_kept_out <= kLogSkips) {
        LOG_INFO("[coop] NPC (talk %d): another game's line %d keeps off our talk window (our own talk is open)",
                 rd(tp + 0xC), row_of(tp));
    }
    return false;
}

// The talker's tick, once its line ran out: false leaves our player's conversation as it is. Another game's line was
// never part of it (our player's conversation is begun by our own talk scripts' lines, command 1:1).
bool __stdcall owner_end_allowed(uint32_t tp) {
    const auto heard = g_heard.find(tp);
    if (g_guard_test_off || heard == g_heard.end() || heard->second.talk != rd(tp + 0xC)) return true;
    uint32_t man = 0, owner = 0;
    return read32(kTalkMan, &man) && man && read32(man + kTalkOwner, &owner) && static_cast<int>(owner) == rd(tp + 0xC);
}

// ---------------------------------------------------------------- our game's lines
// True: the line is not started (the NPC says it already, from another game).
bool __stdcall line_started(int row, uint32_t tp, int a2, int a3) {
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
    const int talk = rd(tp + 0xC);
    if (!chr_by_talk(talk)) return false;
    // A paused line goes on from its page (0xD455C0's own test).
    const int from = rd(tp + 0x28) == row ? row + std::max(0, rd(tp + 0x2C)) : row;
    g_sent[tp] = Sent{talk, row, a2, a3};
    if (++g_lines <= kLogLines) LOG_INFO("[coop] NPC (talk %d) says line %d here: told the others", talk, from);
    g_listener(talk, row, from, a2, a3, kStart);
    return false;
}

void __stdcall page_turned(uint32_t tp, int more) {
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

void __stdcall line_stopped(uint32_t ret, uint32_t tp) {
    if (g_playing) return;
    const auto heard = g_heard.find(tp);
    if (heard != g_heard.end()) {
        if (ret == kRanOut && !heard->second.over) {
            heard->second.furthest = std::max(heard->second.furthest, row_of(tp));
            heard->second.over = true;
            heard->second.at = now();
        } else {
            if (ret != kRanOut && ++g_lines <= kLogLines) {
                LOG_INFO("[coop] NPC (talk %d): another game's line %d was stopped here by this game (from %08X)",
                         rd(tp + 0xC), row_of(tp), ret);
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
    if (ret == kRanOut || !g_listener || !session::active()) return;
    g_listener(sent.talk, sent.line, row, 0, 0, kEnd);
}

__declspec(naked) void hk_line_start() {
    __asm {
        pushad
        push dword ptr [esp + 44]  // a3
        push dword ptr [esp + 44]  // a2
        push dword ptr [esp + 44]  // TP
        push eax                   // row
        call line_started
        test al, al
        popad
        jnz said
        jmp g_start_orig
    said:
        ret 0xC
    }
}

__declspec(naked) void hk_page_next() {
    __asm {
        mov eax, kPageNext
        call eax
        pushad
        movzx eax, al
        push eax
        push esi                   // TP
        call page_turned
        popad
        ret
    }
}

__declspec(naked) void hk_line_stop() {
    __asm {
        pushad
        push dword ptr [esp + 36]  // TP
        push dword ptr [esp + 36]  // return address
        call line_stopped
        popad
        jmp g_stop_orig
    }
}

// At kSubtitleSite (jumped to; edi = TP): the replaced test, after ours.
__declspec(naked) void hk_subtitle() {
    __asm {
        pushad
        push edi
        call subtitle_allowed
        test al, al
        popad
        jz off
        mov ecx, dword ptr [edi + 0x3C]
        cmp ecx, -1
        je off
        mov eax, kSubtitleOn  // eax is loaded again there
        jmp eax
    off:
        mov eax, kSubtitleOff  // eax is not read past it
        jmp eax
    }
}

// The tick's call of kOwnerEnd (edi = TP).
__declspec(naked) void hk_owner_end() {
    __asm {
        pushad
        push edi
        call owner_end_allowed
        test al, al
        popad
        jz keep
        mov eax, kOwnerEnd  // the call's return address is still on the stack
        jmp eax
    keep:
        ret
    }
}

}  // namespace

bool install() {
    static const uint8_t start_k[6] = {0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF8};  // push ebp ; mov ebp,esp ; and esp,-8
    static const uint8_t stop_k[5] = {0xA1, 0xC8, 0xD7, 0x37, 0x01};          // mov eax,[0137D7C8h]
    g_start_orig = detour(kLineStart, start_k, sizeof(start_k), reinterpret_cast<void*>(&hk_line_start));
    g_stop_orig = detour(kLineStop, stop_k, sizeof(stop_k), reinterpret_cast<void*>(&hk_line_stop));
    const bool page = redirect_call(kPageCall, kPageNext, reinterpret_cast<void*>(&hk_page_next));
    if (!g_start_orig || !g_stop_orig || !page) {
        LOG_ERROR("[coop] NPC voice lines: the talk player did not match this build (lines stay with their speaker)");
        return false;
    }
    // Without these another game's line is not played here at all (g_window_guard).
    static const uint8_t subtitle_k[8] = {0x8B, 0x4F, 0x3C, 0x83, 0xF9, 0xFF, 0x74, 0x23};
    uint8_t jmp[8] = {0xE9, 0, 0, 0, 0, 0x90, 0x90, 0x90};
    const int32_t rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(&hk_subtitle) - (kSubtitleSite + 5));
    std::memcpy(jmp + 1, &rel, 4);
    if (bytes_match(kSubtitleSite, subtitle_k, sizeof(subtitle_k)) &&
        redirect_call(kOwnerEndSite, kOwnerEnd, reinterpret_cast<void*>(&hk_owner_end)) &&
        patch(kSubtitleSite, subtitle_k, jmp, sizeof(jmp))) {
        g_window_guard = true;
    } else {
        LOG_ERROR("[coop] NPC voice lines: the talk window guard did not match this build (another game's lines are "
                  "not played here)");
    }
    LOG_INFO("[coop] NPC voice lines are heard by every player near the NPC");
    return true;
}

void set_listener(void (*fn)(int, int, int, int, int, Kind)) { g_listener = fn; }

// A page of our own line that has not turned for kStuckPage is logged once, with what the tick (0xD45430) tests: the
// voice done (0x6D13F0 on +0x48: its handle +0x4C is the empty one [0x12C56FC], or the sound engine says so) and +8
// clear, or the timed advance (+0x58 a time, not -1, against +0x5C), or the button ([0x137D7C8]+0x784) when +0x41 is
// set or +0x58 is -1. The host's own Firelink talk turned only on the button (2026-10-29). Its turn is logged too.
constexpr double kStuckPage = 15.0;
struct Watch {
    int row = -1;
    double since = 0;
    bool told = false;
};
std::map<uint32_t, Watch> g_watch;

void tick() {
    // Our player opened a talk of their own (sat at a bonfire, spoke to an NPC) while another game's line is said
    // here: it stops, so its subtitle and its end stay out of that talk.
    if (game::loading()) {
        g_heard.clear();  // the talkers are freed
    }
    for (auto it = g_heard.begin(); it != g_heard.end();) {
        const uint32_t tp = it->first;
        if (!it->second.over && !heard_valid(tp, it->second)) {
            it = g_heard.erase(it);  // its talker is gone: nothing of it is said any more
            continue;
        }
        const int talk = it->second.talk;
        if (it->second.over || rd(tp + 0x10) == -1 || !own_talk_open(talk)) {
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
    // it kept the game's "a line is said" on (TalkMan +0x78C), which keeps the action button from every talk: the
    // bonfire's "Rest" and its list's choices did nothing, an NPC could not be spoken to, until a load. The talker's
    // run clears +0x3A every frame (0xD45543); it is set again here each frame, and a line whose +0x3A stayed set for
    // half a second is stopped. (+0x3A also keeps our player's button from turning another game's page; its voice and
    // its timer still do.)
    const double t_now = now();
    for (auto it = g_heard.begin(); it != g_heard.end();) {
        const uint32_t tp = it->first;
        Heard& h = it->second;
        if (h.over || rd(tp + 0x10) == -1) {
            ++it;
            continue;
        }
        uint8_t fresh = 0;
        read8(tp + 0x3A, &fresh);
        if (!fresh) {
            h.unrun_since = 0;
        } else if (h.unrun_since == 0) {
            h.unrun_since = t_now;
        } else if (t_now - h.unrun_since >= 0.5) {
            if (++g_kept_out <= kLogSkips) {
                LOG_INFO("[coop] NPC (talk %d): another game's line %d stops here, our game does not run that NPC's "
                         "talk from where our player stands", rd(tp + 0xC), row_of(tp));
            }
            it = g_heard.erase(it);
            stop_heard(tp);
            continue;
        }
        *ptr<uint8_t>(tp + 0x3A) = 1;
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
        uint32_t handle = 0, empty = 0, man = 0, wait = 0, elapsed = 0;
        uint8_t playing = 0, b3a = 0, b41 = 0, b8 = 0, nosound = 0, button = 0;
        read32(tp + 0x4C, &handle);
        read32(0x012C56FC, &empty);
        read32(tp + 0x58, &wait);
        read32(tp + 0x5C, &elapsed);
        read8(tp + 0x39, &playing);
        read8(tp + 0x3A, &b3a);
        read8(tp + 0x41, &b41);
        read8(tp + 8, &b8);
        read8(0x01378533, &nosound);
        if (read32(kTalkMan, &man) && man) read8(man + 0x784, &button);
        float wait_f = 0, elapsed_f = 0;
        std::memcpy(&wait_f, &wait, 4);
        std::memcpy(&elapsed_f, &elapsed, 4);
        LOG_INFO("[coop] NPC (talk %d): our page %d has not turned for %.0f s: voice %08X%s, +8 %u, +39 %u, +3A %u, "
                 "+41 %u, timed %.2f/%.2f, no sound %u, button %u", sent.talk, row, t - w.since, handle,
                 handle == empty ? " (none)" : "", b8, playing, b3a, b41, wait_f, elapsed_f, nosound, button);
    }
}

void remote(int talk, int line, int row, int a2, int a3, Kind kind) {
    if (!g_window_guard || game::loading() || !game::player()) return;
    const uint32_t chr = chr_by_talk(talk);
    float range = -1.0f;
    const uint32_t tp = chr ? find_tp(talk, &range) : 0;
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
            const bool said = !heard->second.over && rd(tp + 0x10) != -1;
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
    if (rd(tp + 0x10) != -1) {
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
    const float none = -1.0f;  // TalkToPlayer's usual arguments (no timed advance)
    int bits = 0;
    std::memcpy(&bits, &none, 4);
    LOG_INFO("[diag] talkhear: NPC (talk %d) line %d as if from another game", talk, line);
    remote(talk, line, line, bits, bits, kStart);
}

void set_guard_test(bool on) {
    g_guard_test_off = !on;
    LOG_INFO("[diag] talkguard: our own talk's guard %s", on ? "on" : "OFF (as before 2.8.0)");
}

int test_state(char* out, int size) {
    uint32_t mm = 0, mode = 0, row = 0, man = 0, owner = 0;
    uint8_t playing = 0;
    if (read32(kMenuMan, &mm) && mm) {
        read32(mm + 0x40, &mode);
        read32(mm + 0xB04, &row);
    }
    if (read32(kTalkMan, &man) && man) {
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
        read8(tp + 0x39, &said);
        read8(tp + 0x3A, &fresh);
        n += std::snprintf(out + n, size - n, "; talk %d row %d said %u unrun %u", h.talk, row_of(tp), said, fresh);
    }
    return n;
}

}  // namespace coop::talk
