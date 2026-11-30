// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#include "indict.h"

#include "game.h"
#include "hook.h"
#include "items.h"
#include "log.h"
#include "text.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <string>
#include <vector>

namespace coop::indict {

namespace {

// The Revenge Request (all in 0xC0E400 .. 0xC0FA00; MenuMan [0x13786D0] +0x5C is its step):
//  * 0xC0F780 starts it (the global event script's OnRevengeMenuClose with 0, from SoloPlayDeath). It asks 0xC0EC50
//    whether no party member ([GameMan+0xBEC], entries from +0x18) is another player's character whose invade type
//    (PlayerIns vtable +0x2D0 = PlayerGameData+0x110) is 3, 8 or 10: then, for a player who holds an Indictment
//    (goods 373), the dialog says "Cannot use indictment" (18200). 0xC0ED20 (every member's slot PlayerIns+0x410
//    in 10000000 .. 10000039, never so for players) gives 18201. Otherwise the dialog asks "Indict this invader?"
//    (menu text 141000) and names up to three of them, each from 0xC0EDD0 (eax = a party index 0..2: that member's
//    name, PlayerGameData+0xA0, or the game's empty string).
//  * Its update (0xC0F5C0, every frame while it is open) passes the answer to 0xC0F360 (cdecl decided, yes), which
//    tells every other player in the party whose chr type (PlayerIns+0x70) is 2 (a black phantom) through the
//    network database of indictments ([0x137E204]+0xB5C, 0xBCEF60 -> 0xBCEE40: a packet to the node whose 16-byte id
//    is that player's). The dialog answers "no" by itself when its time runs out.
// The invader's own game waits for that answer after the kill (TextEffectEnd_PK_Success -> OnRevengeMenuClose with
// 1 -> 0xC0F130) and, in PK_Sucess_RevengeMenuWait, when IsRevengeRequested (0xD5E2A0) says yes and its own invade
// type is 3, 8 or 10, calls SetBountyRankPoint(1) and shows event text 100100 "You were indicted".
constexpr uint32_t kNoInvaderSite = 0x00C0F791;  // call 0xC0EC50 in 0xC0F780
constexpr uint32_t kNoInvader = 0x00C0EC50;      // al = 1: nobody in the party is an invader the game can indict
constexpr uint32_t kNameSite = 0x00C0EEBA;       // call 0xC0EDD0 in 0xC0EE70 (the dialog's names)
constexpr uint32_t kName = 0x00C0EDD0;           // eax = party index -> eax = name (or kEmptyText)
constexpr uint32_t kEmptyText = 0x01159EE4;      // the game's empty string
constexpr uint32_t kDecideSite = 0x00C0F604;     // call 0xC0F360 in 0xC0F5C0 (the answer)
constexpr uint32_t kDecide = 0x00C0F360;         // cdecl(decided, yes)
constexpr uint32_t kStart = 0x00C0F780;          // cdecl(forced, 0, 0): the event script's call (0xD64AD2)
constexpr int kNames = 3;                        // the dialog's name lines
// SetBountyRankPoint (Lua native 0xD64E00, stdcall(add)): the local player's sin points (PlayerIns vtable
// +0x2D4/+0x2D8 = PlayerGameData+0xEC) plus `add`, then the network database's count of them.
constexpr uint32_t kSetBounty = 0x00D64E00;
constexpr uint32_t kPgdBounty = 0xEC;
constexpr uint32_t kPgdName = 0xA0;
constexpr uint32_t kChrPgd = 0x414;
// "You were indicted": event text (MsgRepository [0x13785DC]: category 30 at +0x7C, its patch, category 101, at
// +0x198, asked first as RecallMenuEvent does, 0xD74950). The FMG lookup 0xD175E0: edx = id, [esp+4] = FMG (cdecl).
constexpr uint32_t kMsgRepoVar = 0x013785DC;
constexpr uint32_t kEventTextPatch = 0x198;
constexpr uint32_t kEventText = 0x7C;
constexpr uint32_t kFmgLookup = 0x00D175E0;
constexpr int kIndictedText = 100100;
constexpr int32_t kIndictment = 373;  // goods

std::vector<Invader> g_invaders;      // the session's invaders here (set_invaders)
std::vector<Invader> g_asked;         // those the open Revenge Request names (their characters can go meanwhile)
std::wstring g_names[kNames];         // their names as the request opened, for its name lines
News g_news = News::None;             // for take_news
std::vector<Invader> g_news_for;
bool g_answered = true;               // the open Revenge Request's answer was taken
bool g_installed = false;
ULONGLONG g_test_until = 0;           // test_request: set_invaders leaves the stand-in alone until then

const wchar_t* fmg_text(uint32_t fmg, int32_t id) {
    const wchar_t* s = nullptr;
    __try {
        __asm {
            push fmg
            mov edx, id
            mov eax, kFmgLookup
            call eax
            add esp, 4
            mov s, eax
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        s = nullptr;
    }
    return s;
}

std::wstring event_text(int32_t id, const wchar_t* fallback) {
    uint32_t repo = 0;
    if (read32(kMsgRepoVar, &repo) && repo) {
        for (uint32_t off : {kEventTextPatch, kEventText}) {
            uint32_t fmg = 0;
            if (!read32(repo + off, &fmg) || !fmg) continue;
            const wchar_t* s = fmg_text(fmg, id);
            if (s && *s) return s;
        }
    }
    return fallback;
}

int bounty_points() {
    const uint32_t pgd = game::player_game_data();
    uint32_t v = 0;
    return pgd && read32(pgd + kPgdBounty, &v) ? static_cast<int>(v) : -1;
}

// The game's SetBountyRankPoint(1) for our player.
bool add_sin_point() {
    __try {
        reinterpret_cast<void(__stdcall*)(int)>(kSetBounty)(1);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// A character's name (PlayerGameData+0xA0, 16 characters at most) into `out`; "" when it cannot be read.
void read_name(uint32_t at, wchar_t (&out)[17]) {
    out[0] = 0;
    __try {
        const wchar_t* n = reinterpret_cast<const wchar_t*>(static_cast<uintptr_t>(at));
        int i = 0;
        for (; i < 16 && n[i]; ++i) out[i] = n[i];
        out[i] = 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out[0] = 0;
    }
}

std::string names_of(const std::vector<Invader>& list) {
    std::string s;
    for (const auto& i : list) s += (s.empty() ? "" : ", ") + i.name;
    return s.empty() ? "none" : s;
}

// 0xC0EC50's call at the Revenge Request's start: a request with the session's invaders here can indict them.
// The request opens (its menu step 1) only for a player who holds an Indictment; without one the game answers "no"
// to the invaders at once (0xC0F360(1, 0) from 0xC0F780 itself), and so does the session here.
bool __cdecl hk_no_invader() {
    const bool none = reinterpret_cast<bool(__cdecl*)()>(kNoInvader)();
    const int held = items::count(kIndictment);
    g_asked = g_invaders;
    for (int i = 0; i < kNames; ++i) {
        wchar_t name[17] = {};
        uint32_t pgd = 0;
        if (i < static_cast<int>(g_asked.size()) && read32(g_asked[i].chr + kChrPgd, &pgd) && pgd) {
            read_name(pgd + kPgdName, name);
        }
        g_names[i] = name;
    }
    g_answered = g_asked.empty() || held <= 0;
    if (!g_answered) {
        g_news = News::Asking;
        g_news_for = g_asked;
    }
    if (none && !g_asked.empty()) {
        LOG_INFO("[coop] Revenge Request after our death: the game knows no invader it can indict; Prepare to Co-op's "
                 "here: %s; %d Indictment(s) held%s",
                 names_of(g_asked).c_str(), held, held > 0 ? " (it asks to indict them)" : "");
        return false;
    }
    LOG_INFO("[coop] Revenge Request after our death: %s by the game's own check; Prepare to Co-op's invaders here: %s; "
             "%d Indictment(s) held",
             none ? "nobody to indict" : "an invader to indict", names_of(g_asked).c_str(), held);
    return none;
}

// The dialog's name lines (slot 0..2): the session's invaders in order while there are any, else the game's own.
// Returns 0 for "the game's own".
uint32_t __cdecl name_for_slot(int slot) {
    if (g_asked.empty()) return 0;
    if (slot < 0 || slot >= kNames || g_names[slot].empty()) return kEmptyText;
    return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_names[slot].c_str()));
}

__declspec(naked) void hk_name() {
    __asm {
        push eax              // the slot, for the game's own
        push eax
        call name_for_slot
        add esp, 4
        test eax, eax
        jz own
        add esp, 4
        ret
    own:
        pop eax
        mov ecx, kName        // the game's own, returning to our caller
        jmp ecx
    }
}

// The Revenge Request's answer, every frame while it is open: the first "decided" is the answer.
uint32_t __cdecl hk_decide(uint32_t decided, uint32_t yes) {
    const uint32_t r = reinterpret_cast<uint32_t(__cdecl*)(uint32_t, uint32_t)>(kDecide)(decided, yes);
    if ((decided & 0xFF) && !g_answered) {
        g_answered = true;
        const bool indict = (yes & 0xFF) != 0;
        LOG_INFO("[coop] Revenge Request answered: %s%s%s", indict ? "indict" : "do not indict",
                 g_asked.empty() ? "" : "; Prepare to Co-op's invaders: ", g_asked.empty() ? "" : names_of(g_asked).c_str());
        if (!g_asked.empty()) {
            g_news = indict ? News::Indicted : News::NotIndicted;
            g_news_for = g_asked;
        }
    }
    return r;
}

}  // namespace

bool install() {
    if (g_installed) return true;
    bool ok = redirect_call(kNoInvaderSite, kNoInvader, reinterpret_cast<const void*>(&hk_no_invader));
    ok = redirect_call(kNameSite, kName, reinterpret_cast<const void*>(&hk_name)) && ok;
    ok = redirect_call(kDecideSite, kDecide, reinterpret_cast<const void*>(&hk_decide)) && ok;
    g_installed = ok;
    if (ok) {
        LOG_INFO("[coop] Indictment: the game's Revenge Request counts Prepare to Co-op's invaders (0x%08X, 0x%08X, "
                 "0x%08X)",
                 kNoInvaderSite, kNameSite, kDecideSite);
    } else {
        LOG_ERROR("[coop] Indictment: the Revenge Request's sites do not match this game; Prepare to Co-op's invaders "
                  "cannot be indicted");
    }
    return ok;
}

void set_invaders(const std::vector<Invader>& invaders) {
    if (GetTickCount64() < g_test_until) return;
    g_invaders = invaders;
}

News take_news(std::vector<Invader>* who) {
    const News n = g_news;
    if (n != News::None && who) *who = g_news_for;
    g_news = News::None;
    return n;
}

void indicted_by(const std::string& who) {
    const int before = bounty_points();
    const bool ok = add_sin_point();
    LOG_INFO("[coop] Indicted by %s: sin points %d -> %d%s", who.c_str(), before, bounty_points(),
             ok ? "" : " (SetBountyRankPoint faulted)");
    text::show(event_text(kIndictedText, L"You were indicted"), 3);
}

void test_request() {
    const uint32_t me = game::player();
    if (!me || !g_installed) {
        LOG_INFO("[coop] Revenge Request test: %s", me ? "the hooks are not installed" : "no character");
        return;
    }
    if (items::count(kIndictment) <= 0) {
        const bool given = items::give(kIndictment, 1);
        LOG_INFO("[coop] Revenge Request test: no Indictment held, one %s", given ? "given" : "could not be given");
    }
    g_test_until = GetTickCount64() + 60000;
    g_invaders = {Invader{0, me, "our own character (test)"}};
    reinterpret_cast<void(__cdecl*)(int, int, int)>(kStart)(0, 0, 0);
    uint32_t mm = 0, step = 0;
    const int menu_step = read32(0x013786D0, &mm) && mm && read32(mm + 0x5C, &step) ? static_cast<int>(step) : -1;
    LOG_INFO("[coop] Revenge Request test: opened (menu step %d)", menu_step);
}

}  // namespace coop::indict
