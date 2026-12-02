// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#include "visible.h"

#include "game.h"
#include "hook.h"
#include "log.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <cstring>
#include <vector>

namespace coop::visible {

namespace {

// 0x320EF0 (PTDE 0xE6AA30, a character's model update): movups xmm0,[rbx+334h] (PTDE movq xmm0,[esi+264h] /
// [esi+26Ch] onto 16 bytes of stack, eax = the model chr+0x24; Remastered: the model chr+0x60 in rdi), then the model
// takes those as its display groups. PTDE called 0x468DF0 for it; Remastered inlines that call into the model update,
// so the groups are changed in xmm0 by a mid-hook right after the load (0x320F2A: movups xmm1,xmm0 ; movd eax,xmm1),
// rbx = the character, instead of on the stack in place of the call.
constexpr uintptr_t kModelGroupsSite = 0x320F2A;  // PTDE 0xE6AAF3: call 0x468DF0
static const uint8_t kModelGroupsCode[] = {0x0F, 0x10, 0xC8, 0x66, 0x0F, 0x7E, 0xC8};

constexpr int kMaxOthers = 8;
constexpr int kMaxExtra = 192;
// The other players' characters this frame (the first g_count), then the enemies farenemies.cpp shows (to g_total).
uintptr_t g_others[kMaxOthers + kMaxExtra] = {};
volatile int g_count = 0;
volatile int g_total = 0;
bool g_installed = false;
// The Death Knell's view (spectate.cpp, set_view): our own standing character and the characters around it, drawn while
// the world is drawn from the teammate's floor. And, for diagnostics only, characters given no group (set_hidden).
constexpr int kMaxView = 96;
uintptr_t g_view[kMaxView] = {};
volatile int g_view_n = 0;
uintptr_t g_hidden[4] = {};
volatile int g_hidden_n = 0;

bool listed(const uintptr_t* list, int n, uintptr_t chr) {
    for (int i = 0; i < n; ++i) {
        if (list[i] == chr) return true;
    }
    return false;
}

// At the groups: for one of the other players' characters (rbx) the groups become every group.
void model_groups_stub(Regs& r) {
    const uintptr_t chr = r.rbx;
    uint32_t groups;
    if (listed(g_hidden, g_hidden_n, chr)) {
        groups = 0;
    } else if (listed(g_others, g_total, chr) || listed(g_view, g_view_n, chr)) {
        groups = 0xFFFFFFFF;
    } else {
        return;
    }
    for (uint32_t& g : r.xmm0.u32) g = groups;
}

// keep_players_asked's fields. Remastered: the map entity chr+0x18 (PTDE +0xC; verified: [chr+0x18]+0x30 is PTDE's
// +0x1C, the dead flag's block). Runtime check (the constructors are Arxan-split, static reads give no proof): the
// "never update" byte chr+0x28 (PTDE +0x14, after the pointer that was PTDE's +0x10, Remastered's +0x20) and the
// entity's ask +0x14 (PTDE +0xC, after its state +0x10, PTDE +8). An ask outside 0..2 means the offset is wrong: the
// function then stops for the run and says so.
constexpr uintptr_t kChrEntity = 0x18;  // PTDE 0xC
constexpr uintptr_t kChrNever = 0x28;   // PTDE 0x14 (runtime check)
constexpr uintptr_t kEntAsk = 0x14;     // PTDE 0xC (runtime check)
bool g_ask_bad = false;

}  // namespace

bool install() {
    g_installed = mid_hook(kModelGroupsSite, kModelGroupsCode, sizeof(kModelGroupsCode), &model_groups_stub);
    if (!g_installed) {
        LOG_ERROR("[coop] Other players' characters: the model update did not match this build (they may still vanish "
                  "across map boundaries): %s", last_error());
    }
    return g_installed;
}

void tick() {
    if (!g_installed) return;
    const std::vector<uintptr_t> others = game::loading() ? std::vector<uintptr_t>{} : game::remote_player_chrs();
    int n = 0;
    for (uintptr_t c : others) {
        if (n < kMaxOthers) g_others[n++] = c;
    }
    // The shown enemies stay after the players (set_extra writes them from g_count on): moved up or down with them.
    const int extra = g_total - g_count;
    if (n != g_count && extra > 0) std::memmove(&g_others[n], &g_others[g_count], extra * sizeof(uintptr_t));
    g_count = n;
    g_total = n + (extra > 0 ? extra : 0);
}

void set_extra(const uintptr_t* chrs, int n) {
    if (n < 0 || !chrs) n = 0;
    if (n > kMaxExtra) n = kMaxExtra;
    const int base = g_count;
    if (n > 0) std::memcpy(&g_others[base], chrs, n * sizeof(uintptr_t));
    g_total = base + n;
}

void set_view(const uintptr_t* chrs, int n) {
    if (n < 0 || !chrs) n = 0;
    if (n > kMaxView) n = kMaxView;
    if (n > 0) std::memcpy(g_view, chrs, n * sizeof(uintptr_t));
    g_view_n = n;
}

void set_hidden(const uintptr_t* chrs, int n) {
    if (n < 0 || !chrs) n = 0;
    if (n > 4) n = 4;
    if (n > 0) std::memcpy(g_hidden, chrs, n * sizeof(uintptr_t));
    g_hidden_n = n;
}

int keep_players_asked() {
    if (g_ask_bad) return 0;
    int changed = 0;
    for (int i = 0; i < g_count && i < kMaxOthers; ++i) {
        const uintptr_t chr = g_others[i];
        uintptr_t ent = 0;
        uint32_t ask = 0;
        uint8_t never = 1;
        if (!chr || !read8(chr + kChrNever, &never) || never || !read_ptr(chr + kChrEntity, &ent) || !ent ||
            !read32(ent + kEntAsk, &ask)) {
            continue;
        }
        if (ask == 2) continue;
        if (ask > 2) {
            g_ask_bad = true;
            LOG_ERROR("[coop] Other players' characters: entity ask %u at +0x%X is not 0..2: the Remastered offset is "
                      "wrong (runtime check), keep-asked is off for this run", ask, static_cast<unsigned>(kEntAsk));
            return changed;
        }
        *ptr<uint32_t>(ent + kEntAsk) = 2;
        ++changed;
    }
    if (changed) {
        static int lines = 0;
        if (++lines <= 30) {
            LOG_INFO("[coop] Other players' characters: %d kept asked for after the game let them go (across a map "
                     "boundary)", changed);
        }
    }
    return changed;
}

}  // namespace coop::visible
