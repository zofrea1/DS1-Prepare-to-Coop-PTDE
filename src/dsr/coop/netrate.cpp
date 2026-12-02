// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#include "netrate.h"

#include "game.h"
#include "hook.h"
#include "log.h"

#include <windows.h>

#include <cmath>
#include <cstdint>
#include <cstring>

namespace coop::netrate {

namespace {

// The player's character (PadManipulator update 0x3976E0, PTDE 0xE1DC60): [rsi+0x238] (PTDE [ebx+0x234]) counts down
// and the update goes (packet type 1) when it runs out, then it is reloaded at 0x397AB9 (PTDE 0xE1DF7F). Remastered
// counts 60 FPS frames: the game's reload is `mov dword ptr [rsi+238h], 0Ah` (10 frames, a sixth of a second, as
// PTDE's 5 at 30). The FPS Unlock's ghost fix (fps-unlock src/dsr/patches.cpp, kGhostNetReload) makes it `add dword
// ptr [rsi+238h], 10 << 16` and counts 1/65536 of a 60 FPS frame, so the rate holds at any frame rate. D6: this is the
// one patch both share; only its immediate is written here, as PTDE's netrate.cpp does with the PTDE FPS Unlock's.
constexpr uintptr_t kSendReload = 0x397AB9;  // PTDE 0x00E1DF7F
constexpr uint8_t kReloadMov = 0xC7, kReloadAdd = 0x81;
static const uint8_t kReloadOperand[5] = {0x86, 0x38, 0x02, 0x00, 0x00};  // [rsi+238h]
constexpr int32_t kUnit = 65536;
constexpr double kFrames = 60.0;  // Remastered's frame counts are 60 FPS frames (PTDE 30)

// PTDE's receiving side (all from src/coop/netrate.cpp) has its Remastered twins, pinned (2026-12-02, map-sess.md 1f),
// not ported yet:
//  * NetworkManipulator (vtable 0x132ECB0) update 0x3953F0 (slot 8, PTDE 0xE1F950): `while (0x504510(queue))` at
//    0x395457 pops every update that came (PTDE pop call 0xE1F989 -> 0xD30140) and decodes each (0x395950, PTDE
//    0xE1EDC0; rdi = manipulator) against the gap +0x2DC (PTDE +0x2BC), zeroed after each. In floats now:
//    - the jump test 0x395C8F `divss xmm1, xmm0 ; comiss xmm1, [20.0f]` (xmm1 the distance, xmm0 the gap; gap 0..2 s
//      at 0x395C9C / 0x395CA1; PTDE 0xE1F370),
//    - the cover 0x395CB1 `mulss xmm0, [1.2f]` (xmm0 the gap; PTDE 0xE1F3A1),
//    - the turn 0x395D56 `movaps xmm0, [1.0] ; divps xmm0, [10.0]` into `mulps xmm4, xmm0` -> +0x2B0 (a tenth a
//      60 FPS frame; PTDE a fifth at 0xE1F83C / 0xE1F8CB);
//  * NetAIManipulator (vtable 0x132E9F0) update 0x394440 (slot 8, PTDE 0xE21DD0), its decode 0x3948E0 (PTDE 0xE21270;
//    rbx = manipulator, gap +0x288 as on PTDE): the jump test 0x394A72 `divss xmm1, xmm0 ; comiss xmm1, [rbx+80h]`
//    (networkWarpDist +0x80 as on PTDE; PTDE 0xE2162B), the cover 0x394A94 `mulss xmm0, [1.1f]` (PTDE 0xE21663);
//    its move 0x394800 (slot 40, PTDE 0xE20C50 slot 38): the walk/run factor 0x394845 `mulss xmm1, [60.0f]` (step
//    x 60 < 2.5 -> stick 0.5; PTDE 0xE20E92 `mulsd [30.0]`);
//  * the enemy table ([WorldChrMan] + 0x528, PTDE +0x2B4; per frame 0x351800, PTDE 0xE57850): hand-out gap +0x328 /
//    countdown +0x32C (PTDE +0x19C / +0x1A0, reloaded at 0x351A0D), report +0x330 / +0x334 (PTDE +0x1A4 / +0x1A8);
//    the round (PTDE +0x1BC / +0x1C4 / +0x1CC, type-3 send 0x352900 = PTDE 0xE56BC0) not pinned;
//  * the send test's floor (PTDE 0xE1DDE4): the FPS Unlock's dec at 0x3976FE is a call to its own stub.
// Above the game's own rate those make the copies smooth; without them a faster rate makes them jump from update to
// update (the 2026-10-25 reports on PTDE). So until they are ported the rate stays the game's own (vanilla: nothing is
// missing at it): tick() writes a rate above it only once receive_ready().
bool receive_ready() { return false; }

int g_applied = 0;  // the rate the send reload holds (0: not yet written)
bool g_reload_bad = false;
int g_smooth_ms = 32;
bool g_dynamic = false;

// The send reload for `rate`; false when the instruction is neither the game's nor the FPS Unlock's.
bool write_reload(int rate) {
    uint8_t op = 0;
    if (!read8(va(kSendReload), &op) || !bytes_match(kSendReload + 1, kReloadOperand, sizeof(kReloadOperand))) {
        return false;
    }
    int32_t value = 0;
    if (op == kReloadAdd) {
        value = static_cast<int32_t>(std::lround(kFrames * kUnit / rate));
    } else if (op == kReloadMov) {
        value = static_cast<int32_t>(std::lround(kFrames / rate));
        if (value < 1) value = 1;
    } else {
        return false;
    }
    int32_t old = 0;
    if (!read(va(kSendReload + 6), &old)) return false;
    return old == value || patch(kSendReload + 6, &old, &value, sizeof(value));
}

}  // namespace

bool install() {
    uint8_t op = 0;
    const bool send = read8(va(kSendReload), &op) && (op == kReloadMov || op == kReloadAdd) &&
                      bytes_match(kSendReload + 1, kReloadOperand, sizeof(kReloadOperand));
    if (!send) {
        LOG_ERROR("[coop] Network rate: the player update's reload did not match this build");
        return false;
    }
    LOG_INFO("[coop] Network rate: the receiving side (newest update, cover, turn, jump tests, enemy rounds) is not on "
             "Remastered yet; the session keeps the game's own %d updates a second (NetworkTickRate above it waits "
             "for it)", kVanilla);
    return true;
}

void set_smoothing(int ms) { g_smooth_ms = ms < 0 ? 0 : ms > kMaxSmoothing ? kMaxSmoothing : ms; }

void set_dynamic(bool on) { g_dynamic = on; }

int smoothing_ms(uintptr_t) { return -1; }

bool copy_stats(uintptr_t, CopyStats*) { return false; }

double since_update(uintptr_t) { return -1; }

void tick(int rate) {
    if (rate < kVanilla) rate = kVanilla;
    if (rate > kMax) rate = kMax;
    if (!receive_ready() && rate > kVanilla) {
        static bool told = false;
        if (!told) {
            told = true;
            LOG_INFO("[coop] Network rate: %d a second asked; Remastered keeps %d until the receiving side is ported",
                     rate, kVanilla);
        }
        rate = kVanilla;
    }
    if (rate == g_applied || g_reload_bad) return;
    if (!write_reload(rate)) {
        g_reload_bad = true;
        LOG_ERROR("[coop] Network rate: the player update's reload changed under us; left as it is");
        return;
    }
    if (g_applied) LOG_INFO("[coop] Network updates: %d a second", rate);
    g_applied = rate;
}

}  // namespace coop::netrate
