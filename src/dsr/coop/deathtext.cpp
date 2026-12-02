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

std::atomic<int> g_want{0};  // 1 from a team wipe's death text until we stand again (game thread)
ULONGLONG g_up_since = 0;
bool g_installed = false;

// "YOU DIED" is no string but a band of the game's menu atlas (PTDE: rows 496-596 of the English Menu14, 1024 x 1024
// DXT5, lettered anew from assets/TeamDied.png, team_died_art.inc, while the text shows).
// TODO(D29, D22): Remastered draws with Direct3D 11. Agent "ui" builds the one texture path (the CreateTexture2D hook
// and the writable death-text atlas behind DsrExtension, D23) and the 2x band from Remastered's own atlas (D22); the
// band swap goes through it. Until then note_texture and render do nothing: a team wipe is decided and logged as on
// PTDE, and the game shows YOU DIED.

uint64_t hk_set_text_effect(uintptr_t lua, int type) {
    if (type == kTextDead || type == kTextGhostDead) {
        const bool wipe = world::team_wipe_death();
        g_want = wipe ? 1 : 0;
        g_up_since = 0;
        if (wipe) {
            LOG_INFO("[coop] Death text: YOUR TEAM DIED (%s), but on Remastered the menu atlas is not changed yet (it "
                     "waits for the Direct3D 11 texture path): the game shows YOU DIED",
                     rules::state().invader ? "every invader of the world fell" : "a team wipe");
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

void note_texture(IDirect3DTexture9*, const void*, unsigned) {}  // PTDE's Direct3D 9 path; TODO(D29)

void render() {}  // TODO(D29): the band takes the text that is asked for (g_want)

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
