// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#include "deathtext.h"

#include "game.h"
#include "hook.h"
#include "log.h"
#include "rules.h"
#include "world.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <atomic>
#include <cstdint>

// D68: title.cpp (ui) swaps the band, src/dsr/title.h: 1 the band shows it, 0 Menu14 does not exist yet (ask again
// next frame), -1 it cannot be changed (title.cpp logged why; YOU DIED stays). Declared here until title.h has it;
// while title.cpp does not define it the linker takes deathtext_band_missing instead (/alternatename).
int title_death_band(bool team);
int deathtext_band_missing(bool team);
#pragma comment(linker, "/alternatename:?title_death_band@@YAH_N@Z=?deathtext_band_missing@@YAH_N@Z")

int deathtext_band_missing(bool) {
    static std::atomic<bool> said{false};
    if (!said.exchange(true)) {
        LOG_ERROR("[coop] Death text: this build has no death band (title.cpp's title_death_band, D68); a team wipe "
                  "shows YOU DIED");
    }
    return -1;
}

namespace coop::deathtext {

namespace {

// Lua SetTextEffect(type) queues a text effect for the menu. The death script (OnEvent_4000 ->
// SetTextEffect(DeadtextEffectId)) asks for TEXT_TYPE_Dead (2), or for TEXT_TYPE_GhostDead (6) when the death costs
// nothing (isDeathPenaltySkip); the scripts are the same on both games. PTDE: the native 0xD5E430 (stdcall, ret 4)
// -> the queue 0xC2A7B0 (MenuMan+0xE60), detoured.
// Remastered: the native 0x4B03F0 (rcx the script context, edx the type: `mov ecx,edx ; jmp 0x71CB70`, the queue at
// MenuMan+0xF1C) is too short to detour, and the Lua binder calls it through its holder (0x141A2F970, registered by
// 0x14001EEA0: +0 the binder's vtable 0x141354558, +8 the function), so the holder's pointer is swapped (D34; data,
// the same in the file and the unwrapped image). The game's own direct calls (0x2E9015 type 5, 0x4CA6CE type 14) are
// other texts and stay as they are.
constexpr uintptr_t kSetTextEffect = 0x4B03F0;      // PTDE 0x00D5E430
constexpr uintptr_t kSetTextEffectSlot = 0x1A2F978;  // the binder's holder +8
constexpr int kTextDead = 2;
constexpr int kTextGhostDead = 6;

using TextFn = uint64_t (*)(uintptr_t, int);

std::atomic<int> g_want{0};        // 1 from a team wipe's death text until we stand again (game thread)
std::atomic<int> g_shown{0};       // what the band holds: 0 the game's text, 1 ours (render thread)
std::atomic<bool> g_broken{false};  // the band could not be changed: the game's text stays
ULONGLONG g_up_since = 0;
bool g_installed = false;

// "YOU DIED" is no string but a band of the game's menu atlas (PTDE: rows 496-596 of the English Menu14, 1024 x 1024
// DXT5, lettered anew from assets/TeamDied.png while the text shows, through D3DX). Remastered's atlas is a Direct3D 11
// texture: title.cpp (ui) owns it and swaps the band (D68, title_death_band); render() asks for it.

uint64_t hk_set_text_effect(uintptr_t lua, int type) {
    if (type == kTextDead || type == kTextGhostDead) {
        const bool wipe = world::team_wipe_death();
        g_want = wipe ? 1 : 0;
        g_up_since = 0;
        if (wipe) {
            LOG_INFO("[coop] Death text: YOUR TEAM DIED (%s)%s",
                     rules::state().invader ? "every invader of the world fell" : "a team wipe",
                     g_broken ? ", but the menu atlas could not be changed" : "");
        }
    }
    return reinterpret_cast<TextFn>(va(kSetTextEffect))(lua, type);
}

}  // namespace

bool install() {
    if (g_installed) return true;
    if (!swap_pointer(kSetTextEffectSlot, kSetTextEffect, reinterpret_cast<const void*>(&hk_set_text_effect))) {
        LOG_ERROR("[coop] Death text: SetTextEffect's binder entry does not match this build; a team wipe is not "
                  "told apart (%s)", last_error());
        return false;
    }
    g_installed = true;
    return true;
}

void render() {
    const int want = g_want.load();
    if (want == g_shown.load() || g_broken.load()) return;
    const int r = title_death_band(want == 1);
    if (r == 0) return;  // Menu14 is not there yet: the next frame asks again
    if (r < 0) {
        g_broken = true;  // title.cpp said why
        return;
    }
    g_shown = want;
    LOG_INFO("[coop] Death text: the menu atlas shows %s", want ? "YOUR TEAM DIED" : "YOU DIED again");
}

void tick() {
    if (g_want.load() == 0) return;
    if (!game::player() || game::loading() || world::local_dead()) {
        g_up_since = 0;
        return;
    }
    const ULONGLONG t = GetTickCount64();
    if (g_up_since == 0) {
        g_up_since = t;
    } else if (t - g_up_since > 2000) {
        g_want = 0;  // standing again since the reload: the next death says YOU DIED unless it is a wipe too
    }
}

}  // namespace coop::deathtext
