// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// Remastered (x64) port of src/coop/text.cpp. Each RVA carries its PTDE address; what Remastered forces is said where
// it happens: x64 calls instead of PTDE's register conventions, 64-bit pointers and DLStrings in the action box, four
// box channels instead of two, the member-left box found by its call site, and a second filter at the box's common add
// function for the notices Remastered adds without RecallMenuEvent (D27, D58).
#include "text.h"

#include "hook.h"
#include "log.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cwchar>
#include <deque>
#include <string>
#include <utility>

namespace coop::text {

namespace {

constexpr uintptr_t kFmgLookup = 0x53DF10;   // PTDE 0x00D175E0; (FMG, id) -> wchar_t* or 0 (PTDE: edx = id, cdecl FMG)
constexpr uintptr_t kMsgRepoVar = 0x1C7E3E8;  // PTDE 0x013785DC MsgRepository: FMG of category N at +8 + 8*N (PTDE +4 + 4*N)
constexpr uintptr_t kMenuManVar = 0x1C88D98;  // PTDE 0x013786D0

// The action box (MenuMan+0xF80; PTDE +0xEC0): four channels of three rotating lines (PTDE two), channel at +8 + 16*n:
// lines, int16 index (+8), int16 showings (+0xA), in-use flags at +0xC..+0xE (PTDE +4 + 12*n, +4, +6, +8..+10).
// 0x71FC60 queues a line (box, channel, text) and MenuMan+0x108 = 1 shows it (menu id 0x36 of the +0x30 array; PTDE
// +0xF4), as RecallMenuEvent (0x48FC40) does through 0x71CD50.
constexpr uintptr_t kActionBox = 0xF80;      // PTDE 0xEC0
constexpr uintptr_t kActionBoxShow = 0x108;  // PTDE 0xF4
constexpr uintptr_t kActionBoxAdd = 0x71FC60;  // PTDE 0x00515B80 (ecx = box, eax = channel, push text; ret 4)
// The channels our lines use. Remastered's box has four (0x71FC60 refuses a channel above 3); PTDE's two are kept
// until a game test shows which ones the box shows outside the arena (D26). Remastered's own users: channel 0 the
// leave notices, 1 to 3 the Battle of Stoicism's lines.
constexpr int kChannels = 2;
constexpr uintptr_t kChannelStride = 0x10;  // PTDE 12
constexpr uintptr_t kLineStride = 0x30;     // PTDE 0x20: a DLString (PTDE an MSVC std::wstring at +4)

// The box shows a channel's current line, then (its window's state 2, 0x707F50; PTDE 0xFA83C0) moves on with
// 0x7080A2's call of 0x708830 ((box, repeats); the repeats are the window's +0x214, PTDE +0xFC): a line goes only once
// it has been shown that many times (channel +0xA counts them), so every line came up three times in a row. The
// game's own notices (a phantom summoned, an invader) are meant that way; ours each appeared three times running (the
// user, 2026-11-30: "Another player rested" three times). Ours now come up as many times as show() was asked (1 to 3,
// by importance: the user's rule, 2026-11-30), known by their text (the last few we showed). Remastered's rotation
// also moves a channel on before its count when the channel's next line is waiting (0x708960); PTDE's did not.
constexpr uintptr_t kBoxRotateSite = 0x7080A2;  // PTDE 0x00FA847A
constexpr uintptr_t kBoxRotate = 0x708830;      // PTDE 0x00510AD0
std::deque<std::pair<std::wstring, int>> g_our_lines;  // text, how many times to show it
SRWLOCK g_our_lines_lock = SRWLOCK_INIT;  // the box may be run apart from show()'s thread
constexpr size_t kOurLinesKept = 12;

// RecallMenuEvent's body ((event holder [0x1C7B1B0], channel, event text id); PTDE 0x00D74950 stdcall(channel, id)
// -> bool): an event text in the action box. The Lua native (0x4B04D0) and the game's own summon notices end here.
constexpr uintptr_t kRecallMenuEvent = 0x48FC40;
// The box's common add (channel, text) = 0x71FC60 + show; RecallMenuEvent ends here, with its text's tags filled in.
// Remastered also calls it directly with an event text (0x53CD40's pointer, unchanged) from seven functions that have
// no PTDE twin (map-ui.md): 0x10A9C0, 0x10E9F0 and 0x115F70 (150013 and 20000437, channel 0), 0x11CE70 (506001,
// 506003), 0x120740, 0x1211D0 and 0x121280 (506100-506106). Those never reach RecallMenuEvent's id filter, so the
// ones a seamless session replaces are dropped here, by their text (D27).
constexpr uintptr_t kBoxAddShow = 0x71CD50;
// Event texts in the event-text FMG (MsgRepository +0x330 patch, then +0xF8; read by 0x53CD40).
constexpr uintptr_t kEventText[2] = {0x330, 0xF8};

// The information box: 0x4D5420 opens it ((0, type, -1, 0, -1, 1); type 0 is the modal list that waits for a button;
// PTDE 0x00D4C090 cdecl(type, -1, 0, -1, 1)), 0x4D5F00 adds a line by message id ((category, id); PTDE 0x00D4C190
// ecx = id, cdecl(push category)), 0x4D5DB0 adds a line from the message buffer ((category, id); PTDE 0x00D4C290
// edi = id). The game always opens it right before adding a line.
constexpr uintptr_t kInfoOpen = 0x4D5420;       // PTDE 0x00D4C090
constexpr uintptr_t kInfoAdd = 0x4D5F00;        // PTDE 0x00D4C190
constexpr uintptr_t kInfoAddBuffer = 0x4D5DB0;  // PTDE 0x00D4C290
// Two more ways into the box. 0x4D58E0 adds a list line (the "items / souls obtained" rows, through 0x4D5D60, and the
// Lua AddInfomationList) to whatever box [0x1C7B608] holds, and 0x4D55A0 opens the box for the items AddInventoryItem
// hands out. A box this module holds back must be opened before either of them runs: a list line would otherwise go
// into the box before it (one already closed), and the held-back box would open a frame later with nothing in it, a
// modal list that waits for a button and has nothing to show.
constexpr uintptr_t kInfoAddList = 0x4D58E0;    // PTDE 0x00D4BB30
constexpr uintptr_t kInfoOpenItems = 0x4D55A0;  // PTDE 0x00D4BFA0
// The member-left notice's box (PTDE: the return address 0x00D7941D of 0xD79380's call of 0xD4C090). That notice is
// always 20001020 or 20001025, both dropped in a seamless session. Its line is only added when the leaving member's
// record can still be found (0x48AC30; PTDE 0xD5E820); when it cannot, the held-back box opened empty. Remastered's
// notice (0x485F40) opens the box through the Lua native InfomationMenu (0x4AE2D0), whose own call of 0x4D5420 every
// Lua caller shares, so the notice's call of the native is redirected instead of testing a return address.
constexpr uintptr_t kMemberLeftOpenSite = 0x485FF8;  // PTDE 0x00D79418 (return 0x00D7941D)
constexpr uintptr_t kInfoMenuNative = 0x4AE2D0;

// FMG pointers in MsgRepository (base, then the 1.0.2 patch FMG the game checks first); PTDE {0x2C, 0x1C0} etc.
constexpr uintptr_t kGoodsName[2] = {0x58, 0x380};
constexpr uintptr_t kGoodsInfo[2] = {0xA8, 0x378};
constexpr uintptr_t kGoodsCaption[2] = {0xC8, 0x328};

// Remastered Seamless Co-op's RecallMenuEvent block list: being summoned, phantom/dark spirit summoned,
// summoned to the world of X, phantom vanquished (returning home), dark spirit vanquished.
constexpr uint32_t kBlockedEventTexts[] = {140013, 140014, 140023, 140024, 140030, 140031,
                                           140033, 140034, 140153, 140154, 140192};
// Remastered only: the event texts its own code adds to the box directly (kBoxAddShow) that seamless play replaces with
// its own lines. 150013 "<?leaveName?> has returned home" is the action-box form of the modal "phantom X has returned
// home" PTDE blocks (kBlockedNotices 2000042x), D58. 20000437 ("A competitor left Battle of Stoicism") and the arena's
// 5061xx lines are the arena's own and stay.
constexpr uint32_t kBlockedDirectTexts[] = {150013};
// The game's modal notices about leaving that seamless play replaces with its own lines: phantom returned to
// world of origin, sent home by summoner, phantom X has returned home, returning to your world, you were sent
// home, disconnected from master of world (returning to your world), connection unstable (leaving session),
// failed to create/join session, P2P connection lost. A seamless session handles all of these itself; the box
// waits for a button and some of them were left on screen.
constexpr uint32_t kBlockedNotices[] = {20000415, 20000416, 20000420, 20000421, 20000425, 20000430,
                                        20000435, 20000450, 20001000, 20001001, 20001003, 20001004,
                                        20001015, 20001020, 20001025};

const wchar_t* (*g_item_text)(uint32_t, Fmg) = nullptr;
const wchar_t* (*g_dialog_text)(uint32_t) = nullptr;
bool g_box_ok = false;

using FmgFn = const wchar_t* (*)(uintptr_t fmg, uint32_t id);
FmgFn g_fmg_orig = nullptr;
using RecallFn = void (*)(uintptr_t holder, int channel, uint32_t id);
RecallFn g_recall_orig = nullptr;
using AddShowFn = void (*)(int channel, const wchar_t* text);
AddShowFn g_add_show_orig = nullptr;
using InfoOpenFn = void (*)(int, int, int, int, int, int);
InfoOpenFn g_info_open_orig = nullptr;
using InfoAddFn = void (*)(int category, uint32_t id);
InfoAddFn g_info_add_orig = nullptr;
InfoAddFn g_info_buffer_orig = nullptr;
using InfoListFn = void (*)(int, int, int);
InfoListFn g_info_list_orig = nullptr;
InfoOpenFn g_info_items_orig = nullptr;
using InfoNativeFn = uint64_t (*)(uintptr_t, int, int, int, int, int);
uintptr_t g_info_native = 0;
bool g_member_left_box = false;  // the member-left notice's box was dropped this frame (its line goes too)

bool g_seamless = false;
ULONGLONG g_seamless_until = 0;
struct PendingOpen {
    bool pending = false;
    int args[6] = {};  // PTDE 5: Remastered's open has a leading 0
} g_open;
int g_dropped = 0;

uintptr_t msg_repo() {
    uintptr_t repo = 0;
    return read_ptr(va(kMsgRepoVar), &repo) ? repo : 0;
}

Fmg classify(uintptr_t fmg) {
    const uintptr_t repo = msg_repo();
    if (!repo) return Fmg::Other;
    auto is = [&](const uintptr_t (&offs)[2]) {
        for (uintptr_t o : offs) {
            uintptr_t p = 0;
            if (read_ptr(repo + o, &p) && p == fmg) return true;
        }
        return false;
    };
    if (is(kGoodsName)) return Fmg::GoodsName;
    if (is(kGoodsInfo)) return Fmg::GoodsInfo;
    if (is(kGoodsCaption)) return Fmg::GoodsCaption;
    return Fmg::Other;
}

const wchar_t* custom_text(uint32_t id, uintptr_t fmg) {
    const Fmg kind = classify(fmg);
    if (kind != Fmg::Other) return g_item_text ? g_item_text(id, kind) : nullptr;
    return g_dialog_text ? g_dialog_text(id) : nullptr;
}

// Only ids from 300000 up are ours to answer (items 389000+, dialogs 93129700). PTDE: a naked hook on edx.
const wchar_t* hk_fmg(uintptr_t fmg, uint32_t id) {
    if (id >= 300000) {
        if (const wchar_t* ours = custom_text(id, fmg)) return ours;
    }
    return g_fmg_orig(fmg, id);
}

bool filtering() { return g_seamless || GetTickCount64() < g_seamless_until; }

template <size_t N>
bool listed(const uint32_t (&list)[N], uint32_t id) {
    for (uint32_t v : list) {
        if (v == id) return true;
    }
    return false;
}

// PTDE returned the original's bool; Remastered's body returns nothing.
void hk_recall(uintptr_t holder, int channel, uint32_t id) {
    if (filtering() && listed(kBlockedEventTexts, id)) {
        if (++g_dropped <= 50) LOG_INFO("[coop] Game notice %u not shown (co-op session)", id);
        return;
    }
    g_recall_orig(holder, channel, id);
}

// The event text of `id` as the game's own direct callers pass it (0x53CD40: the patch FMG first, then the base), so
// a line can be known by its pointer; the FMG text is never copied before it reaches the box.
bool is_event_text(const wchar_t* text, uint32_t id) {
    const uintptr_t repo = msg_repo();
    if (!repo || !text || !g_fmg_orig) return false;
    for (uintptr_t o : kEventText) {
        uintptr_t fmg = 0;
        if (read_ptr(repo + o, &fmg) && fmg && g_fmg_orig(fmg, id) == text) return true;
    }
    return false;
}

void hk_add_show(int channel, const wchar_t* text) {
    if (filtering()) {
        for (uint32_t id : kBlockedDirectTexts) {
            if (is_event_text(text, id)) {
                if (++g_dropped <= 50) LOG_INFO("[coop] Game notice %u not shown (co-op session)", id);
                return;
            }
        }
    }
    g_add_show_orig(channel, text);
}

void open_pending() {
    if (!g_open.pending) return;
    g_open.pending = false;
    g_info_open_orig(g_open.args[0], g_open.args[1], g_open.args[2], g_open.args[3], g_open.args[4], g_open.args[5]);
}

// In a seamless session the box is opened when its first line arrives, so a dropped notice leaves no empty box.
void hk_info_open(int a0, int type, int a, int b, int c, int d) {
    open_pending();
    if (!filtering()) {
        g_info_open_orig(a0, type, a, b, c, d);
        return;
    }
    g_open.pending = true;
    g_open.args[0] = a0;
    g_open.args[1] = type;
    g_open.args[2] = a;
    g_open.args[3] = b;
    g_open.args[4] = c;
    g_open.args[5] = d;
}

// The member-left notice's InfomationMenu call (PTDE: hk_info_open's return-address test). Never shown in a seamless
// session, with or without its line (see kMemberLeftOpenSite). The native returns false (al = 0) either way.
uint64_t hk_member_left_open(uintptr_t lua, int type, int a, int b, int c, int d) {
    if (filtering()) {
        open_pending();
        g_member_left_box = true;
        return 0;
    }
    return reinterpret_cast<InfoNativeFn>(g_info_native)(lua, type, a, b, c, d);
}

// true: drop this line (and the box opened for it)
bool info_line(uint32_t id) {
    if (g_member_left_box && listed(kBlockedNotices, id)) {
        g_member_left_box = false;
        if (++g_dropped <= 50) LOG_INFO("[coop] Game notice %u not shown (co-op session)", id);
        return true;
    }
    if (g_open.pending && listed(kBlockedNotices, id)) {
        g_open.pending = false;
        if (++g_dropped <= 50) LOG_INFO("[coop] Game notice %u not shown (co-op session)", id);
        return true;
    }
    open_pending();
    return false;
}

void info_buffer_line() { open_pending(); }

// PTDE: naked hooks around the register conventions; here entry detours with the originals' signatures.
void hk_info_add(int category, uint32_t id) {
    if (info_line(id)) return;
    g_info_add_orig(category, id);
}

void hk_info_buffer(int category, uint32_t id) {
    info_buffer_line();
    g_info_buffer_orig(category, id);
}

void hk_info_list(int a, int b, int c) {
    info_buffer_line();
    g_info_list_orig(a, b, c);
}

void hk_info_items(int a0, int a, int b, int c, int d, int e) {
    info_buffer_line();
    g_info_items_orig(a0, a, b, c, d, e);
}

uintptr_t channel_at(uintptr_t box, int ch) { return box + 8 + static_cast<uintptr_t>(ch) * kChannelStride; }

int pick_channel(uintptr_t box) {
    for (int ch = 0; ch < kChannels; ++ch) {
        for (int line = 0; line < 3; ++line) {
            uint8_t used = 1;
            if (read8(channel_at(box, ch) + 0xC + line, &used) && !used) return ch;
        }
    }
    return 0;
}

// The text of a line of the box, a DLString (PTDE an MSVC std::wstring at +4): the text at +8, or a pointer to it
// there from 8 characters of room (+0x20) on; +0x18 its length. False when unreadable; an empty line reads as "".
bool line_text(uintptr_t str, std::wstring* out) {
    uint64_t len = 0, cap = 0;
    uintptr_t at = str + 8;
    if (!read(str + 0x18, &len) || !read(str + 0x20, &cap) || len > 512) return false;
    if (cap >= 8 && !read_ptr(str + 8, &at)) return false;
    out->assign(static_cast<size_t>(len), L' ');
    if (len && !read(at, &(*out)[0], static_cast<size_t>(len) * sizeof(wchar_t))) return false;
    return true;
}

void note_our_line(const wchar_t* text, int times) {
    AcquireSRWLockExclusive(&g_our_lines_lock);
    g_our_lines.emplace_back(text, times);
    while (g_our_lines.size() > kOurLinesKept) g_our_lines.pop_front();
    ReleaseSRWLockExclusive(&g_our_lines_lock);
}

// How many times the line `text` is to be shown: ours as we asked (the latest showing of that text), the game's own
// as the box says.
int times_for(const std::wstring& text, int repeats) {
    int times = repeats;
    AcquireSRWLockShared(&g_our_lines_lock);
    for (const auto& [line, n] : g_our_lines) {
        if (line == text) times = n;
    }
    ReleaseSRWLockShared(&g_our_lines_lock);
    return times;
}

// One call moves every channel on with one count. Each channel's current line gets its own: the call takes the
// largest, and a channel whose line wants fewer showings and has had them gets its count (+0xA, the showings so far
// once the call adds this one) raised so that the call moves it on now. Remastered has four channels (PTDE two).
void box_rotate(uintptr_t box, int repeats) {
    constexpr int kAll = 4;
    int want[kAll] = {};  // 0: no line
    int most = 0;
    for (int ch = 0; ch < kAll; ++ch) {
        const uintptr_t c = channel_at(box, ch);
        uintptr_t lines = 0;
        int16_t index = 0;
        std::wstring text;
        if (!read_ptr(c, &lines) || !lines || !read(c + 8, &index)) continue;
        if (index < 0 || index > 2 || !line_text(lines + static_cast<uintptr_t>(index) * kLineStride, &text)) {
            want[ch] = repeats;
        } else if (!text.empty()) {
            want[ch] = times_for(text, repeats);
        }
        most = (std::max)(most, want[ch]);
    }
    if (most <= 0) most = repeats;
    for (int ch = 0; ch < kAll; ++ch) {
        if (want[ch] <= 0 || want[ch] >= most) continue;
        const uintptr_t c = channel_at(box, ch);
        int16_t count = 0;
        if (!read(c + 0xA, &count)) continue;
        const int shown = count + 1;  // with this showing
        if (shown >= want[ch]) *ptr<int16_t>(c + 0xA) = static_cast<int16_t>(most - 1);
    }
    using Fn = void (*)(uintptr_t, int);
    reinterpret_cast<Fn>(va(kBoxRotate))(box, most);
}

}  // namespace

bool install() {
    int failed = 0;
    {
        // mov r8d,[rcx+0Ch] ; xor r10d,r10d ; dec r8d ; mov r9d,edx
        static const uint8_t k[13] = {0x44, 0x8B, 0x41, 0x0C, 0x45, 0x33, 0xD2, 0x41, 0xFF, 0xC8, 0x44, 0x8B, 0xCA};
        g_fmg_orig = reinterpret_cast<FmgFn>(detour(kFmgLookup, k, sizeof(k), reinterpret_cast<void*>(&hk_fmg)));
        if (!g_fmg_orig) {
            LOG_ERROR("[coop] FMG lookup at +%llX does not match this build (%s); co-op texts are unavailable",
                      static_cast<unsigned long long>(kFmgLookup), last_error());
            ++failed;
        }
    }
    {
        // mov [rsp+20h],rsi ; push r14 ; sub rsp,20h ; mov rsi,r8 ; cmp edx,3 : the action box queue we call
        static const uint8_t k[17] = {0x48, 0x89, 0x74, 0x24, 0x20, 0x41, 0x56, 0x48, 0x83,
                                      0xEC, 0x20, 0x49, 0x8B, 0xF0, 0x83, 0xFA, 0x03};
        g_box_ok = bytes_match(kActionBoxAdd, k, sizeof(k));
        if (!g_box_ok) {
            LOG_ERROR("[coop] Action box code at +%llX does not match this build; messages go to the log only",
                      static_cast<unsigned long long>(kActionBoxAdd));
            ++failed;
        } else if (!redirect_call(kBoxRotateSite, kBoxRotate, reinterpret_cast<const void*>(&box_rotate))) {
            LOG_ERROR("[coop] Action box rotation at +%llX does not match this build (%s): our messages show three times",
                      static_cast<unsigned long long>(kBoxRotateSite), last_error());
        }
    }
    {
        // push rdi ; sub rsp,70h ; mov qword ptr [rsp+28h],-2
        static const uint8_t k[15] = {0x40, 0x57, 0x48, 0x83, 0xEC, 0x70, 0x48, 0xC7,
                                      0x44, 0x24, 0x28, 0xFE, 0xFF, 0xFF, 0xFF};
        g_recall_orig = reinterpret_cast<RecallFn>(detour(kRecallMenuEvent, k, sizeof(k), reinterpret_cast<void*>(&hk_recall)));
        if (!g_recall_orig) {
            LOG_ERROR("[coop] RecallMenuEvent at +%llX does not match this build (%s)",
                      static_cast<unsigned long long>(kRecallMenuEvent), last_error());
            ++failed;
        }
    }
    {
        // sub rsp,28h ; mov eax,ecx ; mov r8,rdx
        static const uint8_t k[9] = {0x48, 0x83, 0xEC, 0x28, 0x8B, 0xC1, 0x4C, 0x8B, 0xC2};
        g_add_show_orig = reinterpret_cast<AddShowFn>(detour(kBoxAddShow, k, sizeof(k), reinterpret_cast<void*>(&hk_add_show)));
        if (!g_add_show_orig) {
            LOG_ERROR("[coop] Action box add at +%llX does not match this build (%s); Remastered's own leave notices stay",
                      static_cast<unsigned long long>(kBoxAddShow), last_error());
            ++failed;
        }
    }
    {
        // mov rax,rsp ; push rdi ; push r12 ; push r13 ; push r14 ; push r15 ; sub rsp,60h (both openers)
        static const uint8_t k[16] = {0x48, 0x8B, 0xC4, 0x57, 0x41, 0x54, 0x41, 0x55,
                                      0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x60};
        g_info_open_orig = reinterpret_cast<InfoOpenFn>(detour(kInfoOpen, k, sizeof(k), reinterpret_cast<void*>(&hk_info_open)));
        // push rbx ; sub rsp,70h ; mov qword ptr [rsp+28h],-2 (both line adders)
        static const uint8_t k2[15] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x70, 0x48, 0xC7,
                                       0x44, 0x24, 0x28, 0xFE, 0xFF, 0xFF, 0xFF};
        g_info_add_orig = reinterpret_cast<InfoAddFn>(detour(kInfoAdd, k2, sizeof(k2), reinterpret_cast<void*>(&hk_info_add)));
        g_info_buffer_orig =
            reinterpret_cast<InfoAddFn>(detour(kInfoAddBuffer, k2, sizeof(k2), reinterpret_cast<void*>(&hk_info_buffer)));
        // push rbp ; push rsi ; push rdi ; sub rsp,0F0h
        static const uint8_t k3[11] = {0x40, 0x55, 0x56, 0x57, 0x48, 0x81, 0xEC, 0xF0, 0x00, 0x00, 0x00};
        g_info_list_orig = reinterpret_cast<InfoListFn>(detour(kInfoAddList, k3, sizeof(k3), reinterpret_cast<void*>(&hk_info_list)));
        g_info_items_orig =
            reinterpret_cast<InfoOpenFn>(detour(kInfoOpenItems, k, sizeof(k), reinterpret_cast<void*>(&hk_info_items)));
        const bool member_left = redirect_call(kMemberLeftOpenSite, kInfoMenuNative,
                                               reinterpret_cast<const void*>(&hk_member_left_open), &g_info_native);
        if (!g_info_open_orig || !g_info_add_orig || !g_info_buffer_orig || !g_info_list_orig || !g_info_items_orig ||
            !member_left) {
            LOG_ERROR("[coop] Information box code does not match this build (open %d, add %d, buffer %d, list %d, "
                      "items %d, member left %d)",
                      g_info_open_orig != nullptr, g_info_add_orig != nullptr, g_info_buffer_orig != nullptr,
                      g_info_list_orig != nullptr, g_info_items_orig != nullptr, member_left);
            ++failed;
        }
    }
    return failed == 0;
}

void set_item_text(const wchar_t* (*fn)(uint32_t, Fmg)) { g_item_text = fn; }
void set_dialog_text(const wchar_t* (*fn)(uint32_t)) { g_dialog_text = fn; }

void show(const std::wstring& line, int times) {
    if (!g_box_ok) return;
    uintptr_t mm = 0;
    if (!read_ptr(va(kMenuManVar), &mm) || !mm) return;
    static wchar_t buf[256];
    wcsncpy_s(buf, line.c_str(), _TRUNCATE);
    note_our_line(buf, (std::max)(1, (std::min)(3, times)));
    const uintptr_t box = mm + kActionBox;
    const int channel = pick_channel(box);
    using AddFn = bool (*)(uintptr_t box, int channel, const wchar_t* text);
    __try {
        reinterpret_cast<AddFn>(va(kActionBoxAdd))(box, channel, buf);
        *ptr<uint32_t>(mm + kActionBoxShow) = 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LOG_ERROR("[coop] Showing a message failed");
    }
}

std::wstring widen(const std::string& utf8) {
    if (utf8.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), &w[0], n);
    return w;
}

void set_seamless_active(bool active) {
    if (g_seamless && !active) g_seamless_until = GetTickCount64() + 60000;
    g_seamless = active;
}

void tick() {
    if (g_info_open_orig) open_pending();
    g_member_left_box = false;
}

void debug_state(char* out, size_t size) {
    _snprintf_s(out, size, _TRUNCATE, "filter %d pending %d", filtering() ? 1 : 0, g_open.pending ? 1 : 0);
}

}  // namespace coop::text
