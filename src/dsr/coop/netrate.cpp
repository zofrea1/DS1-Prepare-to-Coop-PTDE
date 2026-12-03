// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#include "netrate.h"

#include "game.h"
#include "hook.h"
#include "log.h"
#include "rules.h"
#include "netsample.h"  // the FPS Unlock's (fps-unlock/src/dsr/netsample.h): the send reload's one writer (D6)
#include "state.h"  // the Remastered FPS Unlock's (fps-unlock/src/dsr/state.h): the frame step it hands the game

#include <windows.h>

#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace coop::netrate {

namespace {

// Remastered (D6) is PTDE's netrate.cpp at the Remastered twins of its sites (map-sess.md 1f). x64 has no inline
// assembly, so PTDE's naked stubs are mid-hooks (hook.h): each reads the registers at its site and, where it gives its
// own result, sets the register and continues after the instruction(s) it stands for; at the game's own rate the game's
// own instructions run as they are. Remastered counts 60 FPS frames where PTDE counts 30 (its reload 10, its turn a
// tenth, its gait factor 60), and its decodes work in floats where PTDE's work in doubles.

// The player's character (PadManipulator update 0x3976E0, PTDE 0xE1DC60): [rsi+0x238] (PTDE [ebx+0x234]) counts down
// and the update goes (packet type 1) when it runs out, then it is reloaded at 0x397AB9 (PTDE 0xE1DF7F). Remastered
// counts 60 FPS frames: the game's reload is `mov dword ptr [rsi+238h], 0Ah` (10 frames, a sixth of a second, as
// PTDE's 5 at 30). The FPS Unlock's ghost fix (fps-unlock src/dsr/patches.cpp, kGhostNetReload) makes it `add dword
// ptr [rsi+238h], 10 << 16` and counts 1/65536 of a 60 FPS frame, so the rate holds at any frame rate (its countdown,
// kGhostNetDec 0x3976FE, is a call to its own stub). D6: this is the one patch both share, and the FPS Unlock is its
// one writer (netsample.h): only the immediate is written, as on PTDE, through netsample_set_rate, in whichever form
// the reload is; a rate written before FixGhosts' patch goes in is carried over into its units.
constexpr uintptr_t kSendReload = 0x397AB9;  // PTDE 0x00E1DF7F
constexpr uint8_t kReloadMov = 0xC7, kReloadAdd = 0x81;
static const uint8_t kReloadOperand[5] = {0x86, 0x38, 0x02, 0x00, 0x00};  // [rsi+238h]
constexpr uintptr_t kSendCounter = 0x238;                          // PTDE 0x234
constexpr double kFrames = 60.0;  // Remastered's frame counts are 60 FPS frames (PTDE 30)

// The send test before it (`cmp dword ptr [rsi+238h], r13d` with r13d 0, then `jg` past the update; PTDE 0xE1DDE4).
// At most one update goes a frame, so a game drawing fewer frames a second than the rate (a slow PC, a long frame)
// sends every frame and, with the FPS Unlock's reload added on, the counter sinks further below zero each time (on
// PTDE, at 30 a second and 25 FPS it wrapped round after about two hours, and then no update went for a quarter of an
// hour). A game that sped up again sent every frame until it had made up the debt. The hook holds the counter at
// minus one reload (netsample_floor, in the units the reload holds at the time), so a slow game simply sends every
// frame; a game as fast as the rate or faster never reaches it, and its leftover part of a frame carries on as before.
// (The game's own `mov` reload never goes below zero.)
constexpr uintptr_t kSendTest = 0x3978D8;  // PTDE 0x00E1DDE4
static const uint8_t kSendTestCode[7] = {0x44, 0x39, 0xAE, 0x38, 0x02, 0x00, 0x00};

// The enemies' positions (the table at [WorldChrMan]+0x528, PTDE +0x2B4, built by 0x350C40; per frame 0x351800, PTDE
// 0xE57850): a round of updates (0x352900, PTDE 0xE56BC0, packet type 3) starts when +0x350 (PTDE +0x1C4) has counted
// down by the frame time, and +0x350 is reloaded from +0x348 (PTDE +0x1BC), 0.25 s as on PTDE (0x350DB9). On PTDE a
// round of up to 8 enemies goes every other frame at best: 30 a second at 60 FPS, 15 at 30 FPS. The receiver keeps
// only the newest position, which the enemy's copy moves to.
constexpr uintptr_t kChrTable = 0x528;  // PTDE 0x2B4
constexpr uintptr_t kRoundGap = 0x348;  // PTDE 0x1BC
constexpr float kVanillaRoundGap = 0.25f;

// An enemy another game moves walks or runs by its copy's speed: the NetAIManipulator's update (0x394440, PTDE
// 0xE21DD0) hands its move (vtable slot 40, 0x394800; PTDE slot 38, 0xE20C50) this frame's step toward the last update
// (velocity x the frame's dt, 0x39463A), and the move takes the step's length times 60 (PTDE 30) for a speed in m/s,
// at 60 FPS: under 2.5 the stick it gives the character is 0.5 (walk), else 1.0 (run). At a higher frame rate the step
// is a fraction of a 60 FPS frame's, so an enemy running at 5 m/s read 2.5 m/s at 120 FPS and played its walk while it
// was moved at a run, and slid (PTDE's 2026-11-01 report from the deck at 90 FPS). The players' copies move by velocity
// x dt with their own factor (the FPS Unlock's); this one is turned into 1 / dt here: the hook multiplies by the frame
// rate of the step the FPS Unlock hands the game (state.h g_frame_dt; 60 when its scheduler does not run).
constexpr uintptr_t kEnemyGait = 0x394845;  // mulss xmm1, dword ptr [0x1412B90B8] (60.0); PTDE 0x00E20E92
static const uint8_t kEnemyGaitCode[8] = {0xF3, 0x0F, 0x59, 0x0D, 0x6B, 0x48, 0xF2, 0x00};
// Who moves each enemy: the session host's game hands them out every +0x328 (3 s; countdown +0x32C, reloaded at
// 0x351A0D; PTDE +0x19C / +0x1A0), from the bids each guest's game reports every +0x330 (5 s; countdown +0x334; PTDE
// +0x1A4 / +0x1A8) and its own (all three set by 0x350C40). In vanilla co-op the phantoms stand by the host, whose game
// moves the area's enemies. In ours a guest walks on alone while the host's game, far off, still has the area's enemies
// (not updating them): until the guest's next report and the host's next hand-out (up to 8 s) they stood where they
// were, and once the guest's game had them their AI started with the player already on top of them, so an ambusher
// skipped its jump as often as not (PTDE 2026-11-01). Above the game's rate both go every second.
constexpr uintptr_t kHandoutGap = 0x328, kHandoutLeft = 0x32C;
constexpr uintptr_t kReportGap = 0x330, kReportLeft = 0x334;
constexpr float kVanillaHandout = 3.0f, kVanillaReport = 5.0f, kSessionHandout = 1.0f, kSessionReport = 1.0f;

// Another player's character (NetworkManipulator, vtable 0x132ECB0; update 0x3953F0, slot 8, PTDE 0xE1F950; rdi =
// manipulator) takes every update that came for it, one after another, in the same frame (`while (0x504510(sample))`
// at 0x395457, PTDE pop call 0xE1F989 -> 0xD30140: it copies a 40-byte update into the sample, [rdi+0x270], nothing
// else). Each is decoded (0x395950, PTDE 0xE1EDC0) against the time since the one before (+0x2DC, PTDE +0x2BC; zeroed
// after each), so the second of two that came in one frame has a gap of 0 and the character jumps to it. With
// smoothing on, the pop takes all that are waiting and keeps the newest: each update holds the whole state (position,
// facing, both animation layers with their time, HP), so nothing else is lost.
constexpr uintptr_t kPopCall = 0x395457;  // PTDE 0x00E1F989
constexpr uintptr_t kPop = 0x504510;      // PTDE 0x00D30140
constexpr uintptr_t kSample = 0x270;      // the manipulator's sample, which the pop fills; PTDE 0x254
constexpr uintptr_t kPlayerGap = 0x2DC;   // PTDE 0x2BC
constexpr uintptr_t kEnemyGapAt = 0x288;  // as on PTDE

// The decode moves the character toward the update at the speed that covers it in the gap x 1.2 (the float at
// 0x141326BC8), an enemy's (NetAIManipulator, vtable 0x132E9F0; decode 0x3948E0, PTDE 0xE21270; rbx = manipulator)
// in the gap x 1.1 (0x14132EBB8); xmm0 holds the gap at these instructions. 20% (10%) of slack is a 33 ms margin at
// six updates a second, but a few ms at thirty, where an update a little late leaves the character standing at the
// last one until it comes. With smoothing on, the time is at least the gap plus NetworkSmoothing: a character is drawn
// about one update and that much behind, plus the ping.
constexpr uintptr_t kPlayerCover = 0x395CB1;  // mulss xmm0, dword ptr [0x141326BC8]; PTDE 0x00E1F3A1
constexpr uintptr_t kEnemyCover = 0x394A94;   // mulss xmm0, dword ptr [0x14132EBB8]; PTDE 0x00E21663
static const uint8_t kPlayerCoverCode[8] = {0xF3, 0x0F, 0x59, 0x05, 0x0F, 0x0F, 0xF9, 0x00};
static const uint8_t kEnemyCoverCode[8] = {0xF3, 0x0F, 0x59, 0x05, 0x1C, 0xA1, 0xF9, 0x00};

// The same decode sets the turn its character is given every 60 FPS frame (+0x2B0; the FPS Unlock scales it by the
// frame time where it is handed over, kGhostRemoteTurn 0x39580B) to a tenth of the angle left (`movaps xmm0, [1.0 x4]
// ; divps xmm0, [10.0 x4]`, then `mulps xmm4, xmm0`), which takes the 10 frames of a sixth of a second (PTDE a fifth
// at 0xE1F83C / 0xE1F8CB). The hook loads a 60 FPS frame over the time the turn is to take instead: the gap the update
// took since the one before (+0x2DC) plus NetworkSmoothing, never less than the game's tenth and at most the whole turn
// in one frame.
constexpr uintptr_t kTurnLoad = 0x395D56;  // movaps xmm0, xmmword ptr [0x141608DB0]; PTDE 0x00E1F83C / 0x00E1F8CB
static const uint8_t kTurnLoadCode[7] = {0x0F, 0x28, 0x05, 0x53, 0x30, 0x27, 0x01};
constexpr uintptr_t kTurnLoadSize = 14;    // the movaps and the divps after it
constexpr uintptr_t kTurnShare = 0x2B0;

// Both decodes jump the character to the update, instead of moving it there, when the distance over the gap since the
// update before is above a speed (or the gap is not between 0 and 2 s): 20 m/s for players (the float at 0x1412C1F8C),
// the enemy's own for enemies (NetAIManipulator +0x80: NpcParam networkWarpDist, as on PTDE). Before it, a copy less
// than 1 mm from the update is not moved at all (both games). At the game's own rates the gap is a sixth of a second
// for players and about 0.3 s for enemies, so only a copy metres away jumps. At thirty a second one metre over a
// thirtieth reads as 30 m/s: a copy a frame or two behind (the smoothing keeps it NetworkSmoothing behind on purpose)
// jumped from update to update (PTDE 2026-10-25). With smoothing on, the time in the test is at least the game's own
// gap, so a copy jumps only as far off as it would at the game's own rate. The hooks stand at the gap's load
// (`movss xmm0, [manip+gap]`) before the `divss xmm1, xmm0`: xmm1 = the distance there, and both are given back as the
// division leaves them (PTDE 0xE1F370 / 0xE2162B: the doubles' conversion and division).
constexpr uintptr_t kPlayerSnap = 0x395C87;  // movss xmm0, dword ptr [rdi+2DCh] ; divss xmm1, xmm0
constexpr uintptr_t kEnemySnap = 0x394A6A;   // movss xmm0, dword ptr [rbx+288h] ; divss xmm1, xmm0
static const uint8_t kPlayerSnapCode[8] = {0xF3, 0x0F, 0x10, 0x87, 0xDC, 0x02, 0x00, 0x00};
static const uint8_t kEnemySnapCode[8] = {0xF3, 0x0F, 0x10, 0x83, 0x88, 0x02, 0x00, 0x00};
constexpr uintptr_t kSnapSize = 12;  // the movss and the divss
// An enemy's gap at the game's own rate. PTDE's 0.3 s (a 0.25 s round taken every 9th frame at 30); kept on Remastered
// (0.25 s and up to a frame or two at 60) so the copies of both games jump alike.
constexpr double kEnemyGap = 0.3;

// Read by the hooks; all of it is the game's own behaviour at the game's own rate (g_frame 0 leaves the tenth, g_smooth
// 0 the gap x 1.2 / 1.1, g_drain 0 one update per pop, the snap floors 0 the gap itself). The game thread alone runs
// this code.
float g_frame = 0.0f;
float g_min_gap = 1.0f / 60.0f;
float g_game_turn = 0.1f;
double g_smooth = 0.0;
double g_player_slack = 1.2;
double g_enemy_slack = 1.1;
uint8_t g_drain = 0;
using PopFn = bool (*)(uintptr_t sample);
PopFn g_pop = nullptr;
double g_player_snap_floor = 0.0;
double g_enemy_snap_floor = 0.0;
bool g_receiving = false;  // above the game's own rate: the patches below are in use

// DynamicSmoothing: each other player's character, and each enemy another game moves, gets its own smoothing from
// how evenly its updates come (the gap +0x2DC / +0x288 at every update taken: the time since the update before).
// The estimate is RFC 3550's interarrival jitter kept on those gaps, J += (|gap - mean gap| - J) / 16, the mean gap
// followed the same way. An update later than gap + smoothing stops the character at the one before until it comes;
// 2.5 J is about the 97th percentile of the lateness of an even spread, plus 4 ms for the frame it is read on. The
// smoothing goes up fast (kRiseRate) and down slowly (kFallRate), within [kDynMin, kMaxSmoothing]: a burst of late
// updates raises it for a few seconds, a steady link brings it down to kDynMin. A player's smoothing is shown on
// their floating health bar (OverheadPlayerDisplay 5).
// The gaps are measured in our own frames, when the game takes the updates, so two things in them are ours and not the
// network's: the frame they fall on (an update a little late or early moves to the frame before or after: up to a
// frame either way), and a long frame (a stall while effects or a map block load): every copy's next update comes that
// much late at once. A deviation within half of our frame is not counted, and the gaps that cover a long frame of ours
// (kHitchMin and kHitchRatio times our usual frame) are left out (PTDE 1.4.0's five-player test, 2026-10-31). The
// floor, 25 ms, covers the gaps of the best link there is (two PCs at home at sixty a second, PTDE 2026-11-02).
constexpr double kDynMin = 0.025;
constexpr double kJitterGain = 2.5;
constexpr double kJitterFloor = 0.004;
constexpr double kRiseRate = 0.08;  // seconds of smoothing a second
constexpr double kFallRate = 0.025;
constexpr double kOutlier = 0.25;   // a gap this far off the mean counts as only this far
constexpr double kHitchMin = 0.04;
// The late tail. J is a mean, and on a good link most updates come on time; the gaps of 35 to 46 ms that come once or
// twice a second on any Steam link left a copy standing until the next one (PTDE 2026-11-01). The smoothing also covers
// the latest update of the last few seconds, up to twice the mean gap (50 ms at least: a single long hiccup is J's to
// answer). Players' characters only.
constexpr double kTailHalfLife = 4.0;
constexpr double kTailCapMin = 0.05;
constexpr double kHitchRatio = 2.5;
bool g_dynamic = true;
double g_frame_clock = 0;  // clock_now() at our last tick (once a frame)
double g_frame_dt = 0;     // the frame before it (the FPS Unlock's step is ::g_frame_dt)
double g_mean_frame = 0;   // our usual frame, long ones left out

bool long_frame(double frame) { return g_mean_frame > 0 && frame > kHitchMin && frame > kHitchRatio * g_mean_frame; }

// A frame clearly slower than our usual one (1.5 times, and 8 ms over): what the late tail leaves out.
bool slow_frame(double frame) {
    return g_mean_frame > 0 && frame > 1.5 * g_mean_frame && frame > g_mean_frame + 0.008;
}

// The enemies' jump test (hk_enemy_snap) allows for how far behind a copy is on purpose: it covers each update in gap +
// smoothing, so the copy of an enemy moving at v is about v x that behind. The test's 4.8 m (16 m/s over the game's
// own 0.3 s) was meant for the game's own rate, where nothing is held back (PTDE: the Taurus Demon running down the
// bridge at sixty a second slid instead of running, 2026-10-29). The speed is the enemy's own between its last two
// updates, at most kSpeedCap times the test's (a warp beyond that still jumps).
constexpr double kSpeedCap = 2.0;

struct Track {
    uintptr_t manip = 0;
    double last = 0;       // when its last update was taken (g_clock)
    double mean = 0;       // the mean gap
    double jitter = 0;     // J
    double tail = 0;       // the late tail: the latest an update came lately (past the mean gap), decaying
    double smooth = 0;     // the smoothing in use
    double cover = 0;      // this update's time to cover (gap + smoothing, or the game's slack)
    float target[3] = {};  // an enemy's last update (NetAIManipulator +0x240, as on PTDE)
    bool has_target = false;
    bool enemy = false;
    // For the boss lines (rules.cpp): updates and jumps since they were last read, the enemy's last speed.
    uint16_t updates = 0;
    uint16_t jumps = 0;
    uint16_t stalls = 0;  // updates that came after the one before was covered: the copy stood until this one came
    uint16_t stalls_slow = 0;  // of them, taken in a slow frame of ours (the stand was inside our own hitch)
    float max_gap = 0;
    float speed = 0;
};
constexpr int kTracks = 512;
Track g_tracks[kTracks];
double g_clock = 0;

double clock_now() {
    static LARGE_INTEGER freq{};
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return static_cast<double>(t.QuadPart) / static_cast<double>(freq.QuadPart);
}

// The manipulator's track, made when first seen (in a free slot, or one unused for 10 s); null if none is free.
Track* track(uintptr_t manip, bool make) {
    const uint32_t h = static_cast<uint32_t>(manip >> 4) * 2654435761u;
    for (int i = 0; i < 16; ++i) {
        Track& t = g_tracks[(h + i) % kTracks];
        if (t.manip == manip) return &t;
    }
    if (!make) return nullptr;
    for (int i = 0; i < 16; ++i) {
        Track& t = g_tracks[(h + i) % kTracks];
        if (t.manip == 0 || g_clock - t.last > 10.0) {
            t = Track{};
            t.manip = manip;
            t.smooth = g_smooth;
            return &t;
        }
    }
    return nullptr;
}

// An update taken for `manip` `gap` s after the one before: the jitter, the smoothing and this update's cover.
Track* note_update(uintptr_t manip, double gap, double slack, bool enemy) {
    g_clock = clock_now();
    Track* t = track(manip, true);
    if (!t) return nullptr;
    t->enemy = enemy;
    const double g = gap > 0 && gap < 2.0 ? gap : 0.0;
    // The frame this update was taken in: the one our last tick ended, or the time since it, whichever is longer (the
    // tick and the game's character updates come in some order within a frame).
    const double since_tick = g_frame_clock > 0 ? g_clock - g_frame_clock : 0.0;
    const double frame = since_tick > g_frame_dt ? since_tick : g_frame_dt;
    const bool slow = slow_frame(frame);
    // The update before this one was covered in t->cover: a gap beyond that (and a frame) left the copy standing.
    if (g > 0 && t->cover > 0 && g > t->cover + 0.004) {
        if (t->stalls < 0xFFFF) ++t->stalls;
        if (slow && t->stalls_slow < 0xFFFF) ++t->stalls_slow;
    }
    if (g > t->max_gap) t->max_gap = static_cast<float>(g);
    if (g > 0 && !long_frame(frame)) {
        if (t->mean <= 0) {
            t->mean = g;
        } else {
            double d = g - t->mean;
            if (d > kOutlier) d = kOutlier;
            if (d < -kOutlier) d = -kOutlier;
            double late = std::fabs(d) - 0.5 * frame;
            if (late < 0) late = 0;
            t->jitter += (late - t->jitter) / 16.0;
            t->mean += d / 16.0;
            // Later than the mean gap only, and past what our own frame accounts for. In an ordinary frame that is half
            // of it, as for the jitter. In a slow frame of ours, all of it: an update that came on time just after our
            // last read waited the whole frame, and the copy stood inside our own hitch, which no smoothing can cover.
            // What is later still is the sender's or the network's, and counts.
            double over = d - (slow ? frame : 0.5 * frame);
            const double tail_cap = 2.0 * t->mean > kTailCapMin ? 2.0 * t->mean : kTailCapMin;
            if (over > tail_cap) over = tail_cap;
            t->tail *= std::exp(-g * 0.6931471805599453 / kTailHalfLife);
            if (over > t->tail) t->tail = over;
        }
    }
    if (!g_dynamic || !g_receiving) {
        t->smooth = g_smooth;
    } else {
        double want = kJitterGain * t->jitter + kJitterFloor;
        // (Players' copies: the enemies' rounds have uneven gaps of their own, and their smoothing was tuned on its own.)
        if (!enemy && t->tail + kJitterFloor > want) want = t->tail + kJitterFloor;
        const double cap = kMaxSmoothing / 1000.0;
        want = want < kDynMin ? kDynMin : want > cap ? cap : want;
        const double dt = g < 0.5 ? g : 0.5;
        if (want > t->smooth) {
            t->smooth = t->smooth + kRiseRate * dt < want ? t->smooth + kRiseRate * dt : want;
        } else {
            t->smooth = t->smooth - kFallRate * dt > want ? t->smooth - kFallRate * dt : want;
        }
    }
    // The time to cover this update: its gap plus the smoothing, the gap at least the mean gap. Taken in our frames, an
    // update that came early (the one before late, or both in one frame of ours, or a sender's short frame) had a gap
    // of a few ms, was covered that soon, and the copy then stood until the next one, which came at the usual time.
    // What an update carries is the sender's own step, which is about the mean however soon it came.
    const double slacked = gap * slack;
    const double base = g_receiving && t->mean > gap && gap > 0 && gap < 2.0 ? t->mean : gap;
    t->cover = g_receiving && base + t->smooth > slacked ? base + t->smooth : slacked;
    t->last = g_clock;
    if (t->updates < 0xFFFF) ++t->updates;
    return t;
}

// The jump tests' value: distance / max(gap, floor) (for an enemy, the distance less how far behind its copy is on
// purpose). A gap of 0 or below still jumps (distance / 0, or the game's own test after).
double player_snap_c(uintptr_t manip, float dist, float gap) {
    note_update(manip, gap, g_player_slack, false);
    // Two updates in one frame at the same place: nothing to cover, and no 0 / 0 (PTDE 2.8.0).
    if (!(gap > 0) && !(dist > 0)) return 0.0;
    return static_cast<double>(dist) / (gap > 0 && gap < g_player_snap_floor ? g_player_snap_floor : gap);
}

double enemy_snap_c(uintptr_t manip, float dist_in, float gap_in) {
    Track* t = note_update(manip, gap_in, g_enemy_slack, true);
    const double gap = gap_in;
    if (!t || !(gap > 0) || g_enemy_snap_floor <= 0) {
        return static_cast<double>(dist_in) / (gap > 0 && gap < g_enemy_snap_floor ? g_enemy_snap_floor : gap);
    }
    float now[3] = {};
    float limit = 0;
    std::memcpy(now, ptr<float>(manip + 0x240), sizeof(now));
    std::memcpy(&limit, ptr<float>(manip + 0x80), sizeof(limit));
    double dist = dist_in;
    if (t->has_target) {
        const double dx = now[0] - t->target[0], dy = now[1] - t->target[1], dz = now[2] - t->target[2];
        double speed = std::sqrt(dx * dx + dy * dy + dz * dz) / gap;
        if (limit > 0 && speed > kSpeedCap * limit) speed = kSpeedCap * limit;
        t->speed = static_cast<float>(speed);
        dist -= speed * t->cover;
        if (dist < 0) dist = 0;
    }
    std::memcpy(t->target, now, sizeof(now));
    t->has_target = true;
    const double rate = dist / (gap < g_enemy_snap_floor ? g_enemy_snap_floor : gap);
    if (limit > 0 && rate > limit && t->jumps < 0xFFFF) ++t->jumps;
    return rate;
}

// The time to cover this update (set by the jump test just before, for the same update), else the game's slack.
double cover_c(uintptr_t manip, bool enemy, double gap) {
    const Track* t = track(manip, false);
    const double slacked = gap * (enemy ? g_enemy_slack : g_player_slack);
    return t && t->last == g_clock && t->cover > 0 ? t->cover : slacked;
}

// A player's turn a 60 FPS frame: the frame over the time the turn is to take (the gap plus their smoothing), never
// less than the game's tenth and at most the whole turn in one frame.
float turn_c(uintptr_t manip) {
    float gap = 0.0f;
    std::memcpy(&gap, ptr<float>(manip + kPlayerGap), sizeof(gap));
    const Track* t = track(manip, false);
    const float smooth = g_frame > 0 ? static_cast<float>(t ? t->smooth : g_smooth) : 0.0f;
    float time = gap + smooth;
    if (!(time >= g_min_gap)) time = g_min_gap;  // also 0 (two updates in one frame) and NaN
    float f = g_frame / time;
    if (!(f >= g_game_turn)) f = g_game_turn;
    return f;
}

// Our own player's sends, for the other end's gaps (player_net_watch there counts the late ones): with the frame rate
// above the network rate an update goes on the first frame the counter allows, so a gap past 1.5 periods is a frame of
// ours that came late (a hitch, a load of effects or map) or a frame the FPS cap held. Read and logged by tick.
double g_send_last = 0;
int g_sends = 0, g_sends_late = 0, g_sends_late_slow = 0;
double g_send_max_gap = 0;
int g_send_rate = 0;

void note_send() {
    const double c = clock_now();
    const double gap = g_send_last > 0 ? c - g_send_last : 0.0;
    g_send_last = c;
    if (g_send_rate <= kVanilla || gap <= 0 || gap > 2.0) return;
    ++g_sends;
    if (gap > g_send_max_gap) g_send_max_gap = gap;
    if (gap > 1.5 / g_send_rate) {
        ++g_sends_late;
        if (slow_frame(g_frame_dt)) ++g_sends_late_slow;
    }
}

// The send test: the counter is held at minus one reload or above; a send that goes (the counter at 0 or below) is
// noted. The game's own `cmp` and `jg` run after (PTDE send_test).
void hk_send_test(Regs& r) {
    int32_t* counter = ptr<int32_t>(r.rsi + kSendCounter);
    const int32_t floor = netsample_floor();
    if (*counter < floor) *counter = floor;
    if (*counter <= 0) note_send();
}

void set_lane0(Xmm& x, float v) {
    std::memset(&x, 0, sizeof(x));
    x.f32[0] = v;
}

// The jump tests (PTDE snap_player / snap_enemy): every update is noted; above the game's rate xmm1 is given the value
// above and xmm0 the gap, as `movss` and `divss` leave them, and the game goes on at the `comiss`.
void hk_player_snap(Regs& r) {
    float gap = 0.0f;
    std::memcpy(&gap, ptr<float>(r.rdi + kPlayerGap), sizeof(gap));
    const double out = player_snap_c(r.rdi, r.xmm1.f32[0], gap);
    if (!g_receiving) return;
    set_lane0(r.xmm0, gap);
    r.xmm1.f32[0] = static_cast<float>(out);
    jump_rva(r, kPlayerSnap + kSnapSize);
}

void hk_enemy_snap(Regs& r) {
    float gap = 0.0f;
    std::memcpy(&gap, ptr<float>(r.rbx + kEnemyGapAt), sizeof(gap));
    const double out = enemy_snap_c(r.rbx, r.xmm1.f32[0], gap);
    if (!g_receiving) return;
    set_lane0(r.xmm0, gap);
    r.xmm1.f32[0] = static_cast<float>(out);
    jump_rva(r, kEnemySnap + kSnapSize);
}

// xmm0 = the gap (> 0) -> the time to cover the update: max(gap x slack, gap + smoothing) (PTDE cover_player /
// cover_enemy). At the game's rate its own `mulss` runs.
void hk_player_cover(Regs& r) {
    if (!g_receiving) return;
    r.xmm0.f32[0] = static_cast<float>(cover_c(r.rdi, false, r.xmm0.f32[0]));
    jump_rva(r, kPlayerCover + sizeof(kPlayerCoverCode));
}

void hk_enemy_cover(Regs& r) {
    if (!g_receiving) return;
    r.xmm0.f32[0] = static_cast<float>(cover_c(r.rbx, true, r.xmm0.f32[0]));
    jump_rva(r, kEnemyCover + sizeof(kEnemyCoverCode));
}

// The turn's share, in all four lanes as the game's `divps` leaves it (PTDE turn_fraction_xmm5 / _xmm4).
void hk_turn(Regs& r) {
    if (g_frame <= 0) return;
    const float f = turn_c(r.rdi);
    for (float& lane : r.xmm0.f32) lane = f;
    jump_rva(r, kTurnLoad + kTurnLoadSize);
}

// The enemy's walk/run factor: frames a second of the step the game was handed (PTDE g_enemy_steps).
void hk_enemy_gait(Regs& r) {
    double steps = kFrames;
    if (g_scheduler_active.load(std::memory_order_relaxed) != 0) {
        const float dt = ::g_frame_dt.load(std::memory_order_relaxed);
        if (dt > 0.0005f && dt < 1.0f) steps = 1.0 / dt;
    }
    r.xmm1.f32[0] = static_cast<float>(r.xmm1.f32[0] * steps);
    jump_rva(r, kEnemyGait + sizeof(kEnemyGaitCode));
}

// Every update the pop gave a player's sample, standing or moving (taken_updates; PTDE's note_taken). The decode reaches
// the jump test, where note_update counts, only for an update the character has to move to, so a player standing
// still read "0.0 updates a second" while 60 came (2026-12-02, xplay10, both games). Kept by sample address; a slot is
// freed when a read finds it empty, or taken over when all are in use.
struct Taken {
    uintptr_t sample = 0;
    uint32_t count = 0;
};
constexpr int kTakenSlots = 128;
Taken g_taken[kTakenSlots];

Taken* taken_slot(uintptr_t sample, bool make) {
    const uint32_t h = static_cast<uint32_t>(sample >> 4) * 2654435761u;
    for (int i = 0; i < 8; ++i) {
        Taken& t = g_taken[(h + i) % kTakenSlots];
        if (t.sample == sample) return &t;
    }
    if (!make) return nullptr;
    for (int i = 0; i < 8; ++i) {
        Taken& t = g_taken[(h + i) % kTakenSlots];
        if (t.sample == 0) return &t;
    }
    return &g_taken[h % kTakenSlots];
}

void note_taken(uintptr_t sample) {
    if (!sample) return;
    Taken* t = taken_slot(sample, true);
    if (t->sample != sample) *t = Taken{sample, 0};
    ++t->count;
}

// The sample (rcx) takes an update; true when one was taken. With g_drain, every waiting update is taken and the last
// one stays (PTDE pop_newest).
bool pop_newest(uintptr_t sample) {
    bool any = false;
    while (g_pop(sample)) {
        any = true;
        note_taken(sample);
        if (!g_drain) break;
    }
    return any;
}

bool g_turn = false;
bool g_newest = false;
bool g_cover = false;
bool g_snap = false;
bool g_floor = false;
int g_smooth_ms = 32;
int g_applied = 0;  // the rate the send reload holds (0: not yet written)
bool g_reload_bad = false;

// The send reload for `rate` (the FPS Unlock writes it, D6); false when the instruction is neither the game's nor the
// FPS Unlock's.
bool write_reload(int rate) { return netsample_set_rate(rate); }

uintptr_t chr_table() {
    uintptr_t wcm = 0, table = 0;
    if (!read_ptr(va(game::kWorldChrManVar), &wcm) || !wcm || !read_ptr(wcm + kChrTable, &table)) return 0;
    return table;
}

void set_round_gap(float gap) {
    const uintptr_t table = chr_table();
    float current = 0.0f;
    if (!table || !read(table + kRoundGap, &current)) return;
    if (current != gap) *ptr<float>(table + kRoundGap) = gap;
}

// A period and its countdown in the table: the period set, the countdown no longer than it.
void set_period(uintptr_t table, uintptr_t gap_at, uintptr_t left_at, float gap) {
    float now_gap = 0.0f, left = 0.0f;
    if (!read(table + gap_at, &now_gap) || !read(table + left_at, &left)) return;
    if (now_gap != gap) *ptr<float>(table + gap_at) = gap;
    if (left > gap) *ptr<float>(table + left_at) = gap;
}

void set_handout(bool session) {
    const uintptr_t table = chr_table();
    if (!table) return;
    set_period(table, kHandoutGap, kHandoutLeft, session ? kSessionHandout : kVanillaHandout);
    set_period(table, kReportGap, kReportLeft, session ? kSessionReport : kVanillaReport);
}

// The receiving side follows the session's rate: the game's own at six a second, else newest updates, the turn in
// the update's time and NetworkSmoothing (or each character's own, DynamicSmoothing).
void set_receiving(bool on) {
    if (on == g_receiving) return;
    g_receiving = on;
    g_frame = on && g_turn ? 1.0f / 60.0f : 0.0f;
    g_drain = on && g_newest ? 1 : 0;
    g_smooth = on && g_cover ? g_smooth_ms / 1000.0 : 0.0;
    g_player_snap_floor = on && g_snap ? 1.0 / kVanilla : 0.0;
    g_enemy_snap_floor = on && g_snap ? kEnemyGap : 0.0;
    for (Track& t : g_tracks) t = Track{};
}

// A rate above the game's own needs the receiving side (newest update, cover, jump tests; the turn is a nicety):
// without it a faster rate makes the copies jump from update to update (PTDE's 2026-10-25 reports).
bool receive_ready() { return g_newest && g_cover && g_snap; }

// ---------------------------------------------------------------- enemy states sent again
// PTDE's resend_enemy_states (see there for the why: xplay10, the PTDE host's copy of an enemy this game had woken sat
// in its starting animation after the host's death reload). The same records: the AI's update (ComManipulator slot
// 0x58, 0x3927A0; PTDE vt+0x24, 0xE240A0) compares the two layers' states (0x3853C0) with the record that 0x3724E0
// finds and, if they differ, writes it and marks it (0x372520 -> 0x353410, PTDE 0xE562D0) for the sender (0x353010,
// PTDE 0xE56AB0); a copy takes the record as PTDE's does. The receiver (0x3531C0) takes 0x300 bytes, 64 records.
// A record already on the list for the next packet (table +0x778, nodes {next, prev, handle +0x10}; PTDE +0x5E8) is not
// marked again (its flag bit 3, set at 0x353460, stays set after a send), nor one of zeros.
//
// D81, PTDE's too: when another player arrives in a map index where we move enemies (session.cpp: their character's
// floor here turns to that block), the records of the enemies we move in it are marked once (resend_block_states).
// Pages are by map index as PTDE's (net handles keep it across the games), a floor's block is HitIns+0x1B (PTDE 0xF).
constexpr uintptr_t kMarkState = 0x372520;   // (WorldChrMan, net handle): flags |= 8, onto the list +0x770
constexpr uintptr_t kPageChrs = 8;           // PTDE 4: {u32 count, +8 entries of 0x38: +0 the character}
constexpr uintptr_t kPageCount = 0x10;       // PTDE 8
constexpr uintptr_t kPageRecords = 0x28;     // PTDE 0x14: 8 bytes each, layer 1's state, layer 0's
constexpr uintptr_t kMarkList = 0x778;       // PTDE 0x5E8: the table's list for the next packet (the sender 0x353010)
constexpr uintptr_t kMarkNodeHandle = 0x10;  // PTDE 8
constexpr uintptr_t kChrMoving = 0x70;       // PTDE 0x2C
constexpr uintptr_t kChrOwnAi = 0x570;       // PTDE 0x410
constexpr int kResendBatch = 32;
constexpr uint32_t kMaxBlocks = 0x20;        // map indices (net handles carry 5 bits)
bool g_resend = false;
uintptr_t g_resend_table = 0;  // the table the walk began in (a load makes another)
uint32_t g_resend_page = 0, g_resend_index = 0;
int g_resent = 0;
// Arrivals (resend_block_states), walked one map index at a time after any whole walk; [0] is walked first.
struct BlockResend {
    uint32_t block;
    char who[96];
};
constexpr int kBlockQueue = 16;
BlockResend g_blocks[kBlockQueue];
int g_block_count = 0;
bool g_block_walk = false;  // g_blocks[0] is being walked

bool mark_state(uintptr_t wcm, uint32_t handle) {
    using MarkFn = void (*)(uintptr_t wcm, uint32_t handle);
    __try {
        reinterpret_cast<MarkFn>(va(kMarkState))(wcm, handle);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

// Whether a record is on the list for the next packet already.
bool queued(uintptr_t table, uint32_t handle) {
    const uintptr_t head = *ptr<uintptr_t>(table + kMarkList);
    if (!head) return false;
    int steps = 0;
    for (uintptr_t n = *ptr<uintptr_t>(head); n && n != head && steps < 1024; n = *ptr<uintptr_t>(n), ++steps) {
        if (*ptr<uint32_t>(n + kMarkNodeHandle) == handle) return true;
    }
    return false;
}

bool entity_active(uintptr_t chr);  // below

// D81's diagnostics (xplay16: copies in the arriving game that had no states and that no resend reached). A character
// as "handle entity HP map-entity distance", and for one this game updates (an active map entity) its update rate and
// whether the game offers it to the session host's hand-out: "bid N" (our bid now) or "no bid". Appended to `out`
// while it has room.
// What the game offers (WorldChrMan's update, the loop around its bid call 0x36F546; PTDE 0xE40B60..0xE40C3F): a
// character whose map entity is asked for and active ([chr+0x18]+0x14 and +0x10 at 2), whose update rate chr+0x164
// is -1..4 or that is seen (chr+0x2A5 bit 3), and whose bid (0x330E70) is above 0; chr+0x2AA bit 4 bids 0xFFFF
// (Remastered only). An entity flagged at +0x20 (bit 0, or bit 1 unless a test of 0x31D4F0's) counts as rate -1:
// taken here as rate -1 for both bits. WorldChrMan's pass gives a character the player's room does not show the rate
// 5 or 30 (updated every 5th or 30th frame), and the game never offers it: no game is handed it unless another game's
// room shows it. rules::bid_for works a bid out for any character, so it is shown only for one the game offers
// (xplay18: "bid 189" was shown for copies no game offered).
constexpr uintptr_t kChrEntityId = 0x2B0;  // PTDE 0x208
constexpr uintptr_t kChrHp = 0x3E8;        // PTDE 0x2D4
constexpr uintptr_t kChrRateNow = 0x164;   // PTDE 0xF4
constexpr uintptr_t kChrSeenByte = 0x2A5;  // PTDE 0x1FD; bit 3
constexpr uintptr_t kChrTopBid = 0x2AA;    // bit 4 (no PTDE twin)
bool offered(uintptr_t chr, int* rate) {
    const uintptr_t ent = *ptr<uintptr_t>(chr + 0x18);  // PTDE 0xC
    *rate = *ptr<int32_t>(chr + kChrRateNow);
    if (!ent) return false;
    const int32_t state = *ptr<int32_t>(ent + 0x10), ask = *ptr<int32_t>(ent + 0x14);  // PTDE 8, 0xC
    if (state != 2 || ask != 2) return false;
    if (*ptr<uint8_t>(chr + kChrTopBid) & 0x10) return true;
    const int r = (*ptr<uint8_t>(ent + 0x20) & 3) ? -1 : *rate;  // PTDE +0x14
    return static_cast<uint32_t>(r + 1) <= 5 || (*ptr<uint8_t>(chr + kChrSeenByte) & 8);
}
void describe_chr(char* out, size_t cap, uint32_t handle, uintptr_t chr) {
    const size_t used = std::strlen(out);
    if (used + 80 >= cap) return;
    game::Vec3 at{}, me{};
    const bool placed = game::chr_position(chr, &at) && game::position(&me, nullptr);
    const float dx = at.x - me.x, dy = at.y - me.y, dz = at.z - me.z;
    const bool active = entity_active(chr);
    char bid[32] = "";
    if (active) {
        int rate = 0;
        const bool offer = offered(chr, &rate);
        uint32_t b = 0;
        if (offer) b = rules::bid_for(chr);
        if (offer && b) {
            std::snprintf(bid, sizeof(bid), " rate %d bid %u", rate, b);
        } else {
            std::snprintf(bid, sizeof(bid), " rate %d no bid", rate);
        }
    }
    std::snprintf(out + used, cap - used, "%s%04X e%d hp%d %s %.0fm%s", used ? ", " : "", handle,
                  *ptr<int32_t>(chr + kChrEntityId), *ptr<int32_t>(chr + kChrHp), active ? "active" : "inactive",
                  placed ? std::sqrt(dx * dx + dy * dy + dz * dz) : -1.0f, bid);
}
// An arrival walk's characters left out, by why: moved by another game (or by none), ours with no record, ours whose
// record is not its states now (the game keeps it until they change), already on the list for the next packet.
struct WalkSkips {
    int other, zero, stale, queued;
    char zero_list[512], stale_list[512];
};
WalkSkips g_skips;
void log_others(uintptr_t table, uint32_t block, const char* who, bool later);  // below
void others_later(uint32_t block, const char* who);

// One frame of the walk, through the pages before `end`: true when it is through (or cannot go on).
bool resend_walk(uintptr_t wcm, uintptr_t table, uint32_t end) {
    int marked = 0;
    __try {
        const uint32_t pages = *ptr<uint32_t>(table + 8);
        for (; g_resend_page < pages && g_resend_page < end && g_resend_page < kMaxBlocks;
             ++g_resend_page, g_resend_index = 0) {
            const uintptr_t page = *ptr<uintptr_t>(table + 0x10 + g_resend_page * 8);
            if (!page) continue;
            const uint32_t n = *ptr<uint32_t>(page + kPageCount);
            const uintptr_t chrs = *ptr<uintptr_t>(page + kPageChrs), records = *ptr<uintptr_t>(page + kPageRecords);
            if (!chrs || !records || n > 0x800) continue;
            const uint32_t chr_count = *ptr<uint32_t>(chrs);
            const uintptr_t chr_entries = *ptr<uintptr_t>(chrs + 8);
            if (!chr_entries) continue;
            for (; g_resend_index < n && g_resend_index < chr_count; ++g_resend_index) {
                if (marked >= kResendBatch) return false;  // the rest in the next frames
                const uintptr_t chr = *ptr<uintptr_t>(chr_entries + g_resend_index * 0x38);
                if (!chr) continue;
                const uintptr_t moving = *ptr<uintptr_t>(chr + kChrMoving);
                const uint32_t handle = g_resend_page << 11 | g_resend_index;
                if (!moving || moving != *ptr<uintptr_t>(chr + kChrOwnAi)) {
                    if (g_block_walk) ++g_skips.other;
                    continue;
                }
                const uint32_t* rec = ptr<uint32_t>(records + g_resend_index * 8);
                if (!rec[0] && !rec[1]) {
                    if (g_block_walk) {
                        ++g_skips.zero;
                        describe_chr(g_skips.zero_list, sizeof(g_skips.zero_list), handle, chr);
                    }
                    continue;
                }
                if (rec[0] != game::anim_state(chr, 1) || rec[1] != game::anim_state(chr, 0)) {
                    if (g_block_walk) {
                        ++g_skips.stale;
                        describe_chr(g_skips.stale_list, sizeof(g_skips.stale_list), handle, chr);
                    }
                    continue;
                }
                if (queued(table, handle)) {
                    if (g_block_walk) ++g_skips.queued;
                    continue;
                }
                if (mark_state(wcm, handle)) {
                    ++marked;
                    ++g_resent;
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return true;
}

void resend_tick() {
    if (!g_resend && !g_block_count) return;
    uintptr_t wcm = 0, table = 0;
    if (game::loading() || !read_ptr(va(game::kWorldChrManVar), &wcm) || !wcm || !read_ptr(wcm + kChrTable, &table) ||
        table != g_resend_table) {
        if (g_resend || g_block_walk) LOG_INFO("[coop] Enemy states sent again: stopped by a load after %d", g_resent);
        g_resend = g_block_walk = false;
        g_block_count = 0;
        return;
    }
    static int lines = 0;
    if (g_resend) {
        if (!resend_walk(wcm, table, kMaxBlocks)) return;
        g_resend = false;
        if (++lines <= 100) LOG_INFO("[coop] Enemy states sent again: %d enemies we move", g_resent);
        return;
    }
    if (!g_block_walk) {
        g_block_walk = true;
        g_resend_page = g_blocks[0].block;
        g_resend_index = 0;
        g_resent = 0;
        std::memset(&g_skips, 0, sizeof(g_skips));
    }
    if (!resend_walk(wcm, table, g_blocks[0].block + 1)) return;
    if (g_resent && ++lines <= 200) {  // none: we move no enemy there that has a record
        LOG_INFO("[coop] Enemy states sent again: %d enemies we move in map index %u (%s arrived)", g_resent,
                 g_blocks[0].block, g_blocks[0].who);
    }
    static int skip_lines = 0;
    if (++skip_lines <= 50) {
        LOG_INFO("[coop] Map index %u at %s's arrival, left out: %d moved by another game; %d of ours with no record "
                 "[%s]; %d of ours whose record is not their states now [%s]; %d already queued",
                 g_blocks[0].block, g_blocks[0].who, g_skips.other, g_skips.zero, g_skips.zero_list, g_skips.stale,
                 g_skips.stale_list, g_skips.queued);
        log_others(table, g_blocks[0].block, g_blocks[0].who, false);
        others_later(g_blocks[0].block, g_blocks[0].who);
    }
    g_block_walk = false;
    --g_block_count;
    std::memmove(&g_blocks[0], &g_blocks[1], g_block_count * sizeof(BlockResend));
}

// ---------------------------------------------------------------- enemy copies woken here
// PTDE's comment (src/coop/netrate.cpp) has the whole of it. A copy takes a record once: the copy's update
// (NetAIManipulator vt+0x40, 0x140394440; PTDE vt+0x20 0xE21DD0) gets it only while the receiver (0x1403531C0, PTDE
// 0xE555E0) has flagged it new (page +0x38, bit 2, tested at 0x1403533EB; PTDE +0x1C, 0xE55290), adopts it into its
// own two words (+0x1EC layer 1, +0x1F0 layer 0, as PTDE's) if it differs from them (0x1403944E4; PTDE 0xE21E66), and
// clears the flag (0x140372540 -> 0x1403534E0; PTDE 0xE3D610) either way; the action controller applies what was
// adopted once (+0x28D, as PTDE's). The manipulator's reset (vt+0x20, 0x140394390; PTDE vt+0x10 0xE20A20) sets the
// two words to -1 and clears the flag too. Far from us a copy's map entity is inactive (chr+0x18, +0x10 state 0);
// when we come near, the game sets it going again in the starting animation its map gives it, and the record, though
// it holds the states the owner last sent, is not new any more: in xplay11 (2026-12-02) this game's copy of a hollow
// the PTDE guest had woken played its starting animation 9005 for 26 s after the host came back to it. So
// kRearmDelay after the map entity of a copy the network moves turns active, its record is flagged new again and its
// two words set to -1, so its next update adopts and applies it. A record of zeros is left. Nothing is sent.
constexpr uintptr_t kChrEntity = 0x18;      // PTDE 0xC: the map entity
constexpr uintptr_t kEntState = 0x10;       // PTDE 8: 2 active
constexpr uintptr_t kChrNetAi = 0x578;      // PTDE 0x414: NetAIManipulator
constexpr uintptr_t kNetStates = 0x1EC;     // as PTDE: layer 1's state, +4 layer 0's: what the copy last adopted
constexpr uintptr_t kNetHandle = 0x230;     // as PTDE: page << 11 | index
constexpr uintptr_t kPageFlags = 0x38;      // PTDE 0x1C: a byte each, bit 2 a new record
constexpr uint8_t kRecordNew = 4;
constexpr double kRearmDelay = 0.5;         // the game plays the starting animation first
constexpr int kRearmBatch = 32;
constexpr int kRearmPending = 128;
struct Rearm {
    uint32_t handle;
    uintptr_t chr;
    double due;
};
Rearm g_rearm[kRearmPending];
int g_rearm_count = 0;
uint8_t g_copy_seen[0x10000];  // by handle: bit 0 seen, bit 1 its map entity active
uintptr_t g_rearm_table = 0;

// D81's timing in the arriving game, as PTDE's: when each map index's page was made here, and at our player's arrival
// in a map index how many of the copies another game moves have no record yet, then how soon they get one.
constexpr uintptr_t kChrFloor = 0x370;  // PTDE 0x29C: HitIns
constexpr uintptr_t kHitBlock = 0x1B;   // PTDE 0xF: its map index
constexpr double kWatchFor = 10.0;
uintptr_t g_page_ptr[kMaxBlocks];
double g_page_made[kMaxBlocks];
int g_my_block = -1;
int g_watch_block = -1;  // an arrival watched until its copies with no record have one
double g_watch_at = 0, g_watch_first = 0;
int g_watch_none = 0;

int floor_block(uintptr_t chr) {
    const uintptr_t hit = *ptr<uintptr_t>(chr + kChrFloor);
    if (!hit) return -1;
    const uint8_t b = *ptr<uint8_t>(hit + kHitBlock);
    return b < kMaxBlocks ? b : -1;
}

// The copies another game moves in map index `block`, and how many of them have no record yet; false: no page.
bool count_unsent(uintptr_t table, uint32_t block, int* moved, int* none, char* list = nullptr, size_t cap = 0) {
    *moved = *none = 0;
    if (list) *list = 0;
    if (block >= *ptr<uint32_t>(table + 8)) return false;
    const uintptr_t page = *ptr<uintptr_t>(table + 0x10 + block * 8);
    if (!page) return false;
    const uint32_t n = *ptr<uint32_t>(page + kPageCount);
    const uintptr_t chrs = *ptr<uintptr_t>(page + kPageChrs), records = *ptr<uintptr_t>(page + kPageRecords);
    if (!chrs || !records || n > 0x800) return true;
    const uint32_t chr_count = *ptr<uint32_t>(chrs);
    const uintptr_t entries = *ptr<uintptr_t>(chrs + 8);
    if (!entries) return true;
    for (uint32_t idx = 0; idx < n && idx < chr_count; ++idx) {
        const uintptr_t chr = *ptr<uintptr_t>(entries + idx * 0x38);
        if (!chr) continue;
        const uintptr_t net = *ptr<uintptr_t>(chr + kChrNetAi);
        if (!net || *ptr<uintptr_t>(chr + kChrMoving) != net) continue;
        ++*moved;
        const uint32_t* rec = ptr<uint32_t>(records + idx * 8);
        if (!rec[0] && !rec[1]) {
            ++*none;
            if (list) describe_chr(list, cap, block << 11 | idx, chr);
        }
    }
    return true;
}

void watch_arrival(uintptr_t table, double c) {
    static int lines = 0;
    const uintptr_t me = game::player();
    const int mine = me ? floor_block(me) : -1;
    if (mine >= 0 && mine != g_my_block) {
        g_my_block = mine;
        int moved = 0, none = 0;
        char list[1024];
        const bool made = count_unsent(table, static_cast<uint32_t>(mine), &moved, &none, list, sizeof(list));
        if (++lines <= 200) {
            if (!made) {
                LOG_INFO("[coop] We entered map index %d: no enemy copies made here for it yet", mine);
            } else {
                LOG_INFO("[coop] We entered map index %d: its enemy copies here were made %.1f s ago; %d of the %d "
                         "another game moves have no states yet%s%s",
                         mine, c - g_page_made[mine], none, moved, none ? ": " : "", list);
            }
        }
        g_watch_block = none > 0 ? mine : -1;
        g_watch_at = c;
        g_watch_first = 0;
        g_watch_none = none;
        return;
    }
    if (g_watch_block < 0) return;
    int moved = 0, none = 0;
    count_unsent(table, static_cast<uint32_t>(g_watch_block), &moved, &none);
    if (none < g_watch_none && !g_watch_first) g_watch_first = c;
    if (none && c - g_watch_at < kWatchFor) return;
    if (++lines <= 200) {
        char first[48] = "none came";
        if (g_watch_first) {
            std::snprintf(first, sizeof(first), "the first came %.2f s after", g_watch_first - g_watch_at);
        }
        char list[1024];
        count_unsent(table, static_cast<uint32_t>(g_watch_block), &moved, &none, list, sizeof(list));
        LOG_INFO("[coop] Map index %d: of the %d copies with no states at our entry, %d have none %.1f s after "
                 "(%s)%s%s",
                 g_watch_block, g_watch_none, none, c - g_watch_at, first, none ? ": " : "", list);
    }
    g_watch_block = -1;
}

// D81's diagnostics, the owner's side (xplay17): the copies of map index `block` another game moves here, split by
// whether our game updates them (an active map entity) or not (no bid from us), and of the updated ones how many our
// game offers to the hand-out (offered(): "bid N"; "no bid" for one at rate 5 or 30, which our player's room does not
// show). Logged at the arrival's walk and kWatchFor later, beside the arriving game's 10 s line: a copy on both games'
// lists at the same time is moved by no game; with "bid N" in either game the hand-out left out a game that offered
// it, with "no bid" in both no game offered it (the game's own rule).
void log_others(uintptr_t table, uint32_t block, const char* who, bool later) {
    static int lines = 0;
    if (lines >= 100) return;
    char updated[1000] = "", idle[800] = "";
    int n_updated = 0, n_offered = 0, n_idle = 0;
    bool walked = false;
    __try {
        if (block < *ptr<uint32_t>(table + 8)) {
            const uintptr_t page = *ptr<uintptr_t>(table + 0x10 + block * 8);
            const uint32_t n = page ? *ptr<uint32_t>(page + kPageCount) : 0;
            const uintptr_t chrs = page ? *ptr<uintptr_t>(page + kPageChrs) : 0;
            const uintptr_t entries = chrs ? *ptr<uintptr_t>(chrs + 8) : 0;
            if (entries && n <= 0x800) {
                walked = true;
                const uint32_t chr_count = *ptr<uint32_t>(chrs);
                for (uint32_t idx = 0; idx < n && idx < chr_count; ++idx) {
                    const uintptr_t chr = *ptr<uintptr_t>(entries + idx * 0x38);
                    if (!chr) continue;
                    const uintptr_t net = *ptr<uintptr_t>(chr + kChrNetAi);
                    if (!net || *ptr<uintptr_t>(chr + kChrMoving) != net) continue;
                    const uint32_t handle = block << 11 | idx;
                    if (entity_active(chr)) {
                        ++n_updated;
                        int rate = 0;
                        if (offered(chr, &rate)) ++n_offered;
                        describe_chr(updated, sizeof(updated), handle, chr);
                        continue;
                    }
                    ++n_idle;
                    const size_t used = std::strlen(idle);
                    if (used + 6 < sizeof(idle)) {
                        std::snprintf(idle + used, sizeof(idle) - used, "%s%04X", used ? " " : "", handle);
                    }
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    if (!walked || (!n_updated && !n_idle)) return;
    ++lines;
    LOG_INFO("[coop] Map index %u%s %s's arrival, moved by another game here: %d updated here, %d of them offered by "
             "our game [%s]; %d not updated here (no bid from us) [%s]",
             block, later ? ", 10 s after" : " at", who, n_updated, n_offered, updated, n_idle, idle);
}

struct Later {
    uint32_t block;
    char who[96];
    double due;
};
Later g_later[4];
int g_later_count = 0;

void others_later(uint32_t block, const char* who) {
    if (g_later_count >= 4) return;
    Later& l = g_later[g_later_count++];
    l.block = block;
    std::snprintf(l.who, sizeof(l.who), "%s", who ? who : "?");
    l.due = clock_now() + kWatchFor;
}

void others_tick(uintptr_t table, double c) {
    for (int i = 0; i < g_later_count;) {
        if (c < g_later[i].due) {
            ++i;
            continue;
        }
        log_others(table, g_later[i].block, g_later[i].who, true);
        g_later[i] = g_later[--g_later_count];
    }
}

// The record of a handle, and its flag byte; false if the page does not hold it.
bool record_of(uintptr_t table, uint32_t handle, uint32_t** rec, uint8_t** flags, uintptr_t* chr) {
    const uint32_t pi = handle >> 11, idx = handle & 0x7FF;
    if (pi >= *ptr<uint32_t>(table + 8)) return false;
    const uintptr_t page = *ptr<uintptr_t>(table + 0x10 + pi * 8);
    if (!page || idx >= *ptr<uint32_t>(page + kPageCount)) return false;
    const uintptr_t chrs = *ptr<uintptr_t>(page + kPageChrs), records = *ptr<uintptr_t>(page + kPageRecords),
                    fl = *ptr<uintptr_t>(page + kPageFlags);
    if (!chrs || !records || !fl || idx >= *ptr<uint32_t>(chrs)) return false;
    const uintptr_t entries = *ptr<uintptr_t>(chrs + 8);
    if (!entries) return false;
    *chr = *ptr<uintptr_t>(entries + idx * 0x38);
    *rec = ptr<uint32_t>(records + idx * 8);
    *flags = ptr<uint8_t>(fl + idx);
    return true;
}

bool entity_active(uintptr_t chr) {
    const uintptr_t ent = *ptr<uintptr_t>(chr + kChrEntity);
    return ent && *ptr<uint32_t>(ent + kEntState) == 2;
}

void rearm_tick() {
    uintptr_t wcm = 0, table = 0;
    if (game::loading() || !read_ptr(va(game::kWorldChrManVar), &wcm) || !wcm || !read_ptr(wcm + kChrTable, &table) ||
        !table) {
        table = 0;
    }
    if (table != g_rearm_table) {  // a load: every copy is new
        g_rearm_table = table;
        std::memset(g_copy_seen, 0, sizeof(g_copy_seen));
        g_rearm_count = 0;
        std::memset(g_page_ptr, 0, sizeof(g_page_ptr));
        g_my_block = g_watch_block = -1;
        g_later_count = 0;
    }
    if (!table) return;
    const double c = clock_now();
    static int lines = 0;
    __try {
        // Due ones first, at most kRearmBatch a frame (the rest wait a frame).
        int done = 0;
        for (int i = 0; i < g_rearm_count && done < kRearmBatch;) {
            Rearm& r = g_rearm[i];
            if (c < r.due) {
                ++i;
                continue;
            }
            uint32_t* rec = nullptr;
            uint8_t* flags = nullptr;
            uintptr_t chr = 0;
            if (record_of(table, r.handle, &rec, &flags, &chr) && chr == r.chr) {
                const uintptr_t net = *ptr<uintptr_t>(chr + kChrNetAi);
                if (net && *ptr<uintptr_t>(chr + kChrMoving) == net && entity_active(chr) &&
                    *ptr<uint32_t>(net + kNetHandle) == r.handle && (rec[0] || rec[1])) {
                    const int anim = game::chr_action(chr);
                    uint32_t* words = ptr<uint32_t>(net + kNetStates);
                    words[0] = words[1] = 0xFFFFFFFF;
                    *flags |= kRecordNew;
                    ++done;
                    if (++lines <= 100) {
                        LOG_INFO("[coop] Enemy copy %llX woken here (animation %d): the owner's last states %08X %08X "
                                 "taken again",
                                 static_cast<unsigned long long>(chr), anim, rec[0], rec[1]);
                    }
                }
            }
            r = g_rearm[--g_rearm_count];
        }
        // Copies the network moves whose map entities the game has just set going.
        const uint32_t pages = *ptr<uint32_t>(table + 8);
        for (uint32_t pi = 0; pi < pages && pi < kMaxBlocks; ++pi) {
            const uintptr_t page = *ptr<uintptr_t>(table + 0x10 + pi * 8);
            if (page != g_page_ptr[pi]) {
                g_page_ptr[pi] = page;
                g_page_made[pi] = c;
                static int made_lines = 0;
                if (page && ++made_lines <= 200) {
                    LOG_INFO("[coop] Enemy copies made here for map index %u (%u characters)", pi,
                             *ptr<uint32_t>(page + kPageCount));
                }
            }
            if (!page) continue;
            const uint32_t n = *ptr<uint32_t>(page + kPageCount);
            const uintptr_t chrs = *ptr<uintptr_t>(page + kPageChrs);
            if (!chrs || n > 0x800) continue;
            const uint32_t chr_count = *ptr<uint32_t>(chrs);
            const uintptr_t entries = *ptr<uintptr_t>(chrs + 8);
            if (!entries) continue;
            for (uint32_t idx = 0; idx < n && idx < chr_count; ++idx) {
                const uint32_t handle = pi << 11 | idx;
                const uintptr_t chr = *ptr<uintptr_t>(entries + idx * 0x38);
                uint8_t& seen = g_copy_seen[handle];
                if (!chr) {
                    seen = 0;
                    continue;
                }
                const bool active = entity_active(chr);
                if ((seen & 3) == 1 && active && g_rearm_count < kRearmPending) {
                    const uintptr_t net = *ptr<uintptr_t>(chr + kChrNetAi);
                    if (net && *ptr<uintptr_t>(chr + kChrMoving) == net) {
                        g_rearm[g_rearm_count++] = {handle, chr, c + kRearmDelay};
                    }
                }
                seen = static_cast<uint8_t>(1 | (active ? 2 : 0));
            }
        }
        watch_arrival(table, c);
        others_tick(table, c);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

}  // namespace

void resend_enemy_states() {
    uintptr_t wcm = 0, table = 0;
    if (game::loading() || !read_ptr(va(game::kWorldChrManVar), &wcm) || !wcm || !read_ptr(wcm + kChrTable, &table) ||
        !table) {
        return;
    }
    g_resend = true;
    g_resend_table = table;
    g_resend_page = g_resend_index = 0;
    g_resent = 0;
    g_block_count = 0;  // the whole walk covers every map index
    g_block_walk = false;
}

void resend_block_states(int block, const char* who) {
    uintptr_t wcm = 0, table = 0;
    if (block < 0 || block >= static_cast<int>(kMaxBlocks) || g_resend || game::loading() ||
        !read_ptr(va(game::kWorldChrManVar), &wcm) || !wcm || !read_ptr(wcm + kChrTable, &table) || !table) {
        return;
    }
    if (table != g_resend_table) {
        g_block_count = 0;
        g_block_walk = false;
        g_resend_table = table;
    }
    for (int i = 0; i < g_block_count; ++i) {
        BlockResend& b = g_blocks[i];
        if (b.block != static_cast<uint32_t>(block)) continue;
        // Another player into the same map index before its walk ended: as PTDE's.
        const size_t len = std::strlen(b.who);
        if (len + 3 < sizeof(b.who)) std::snprintf(b.who + len, sizeof(b.who) - len, ", %s", who ? who : "?");
        return;
    }
    if (g_block_count >= kBlockQueue) return;
    BlockResend& b = g_blocks[g_block_count++];
    b.block = static_cast<uint32_t>(block);
    std::snprintf(b.who, sizeof(b.who), "%s", who ? who : "?");
}

bool install() {
    g_turn = mid_hook(kTurnLoad, kTurnLoadCode, sizeof(kTurnLoadCode), &hk_turn);
    uintptr_t pop = 0;
    g_newest = redirect_call(kPopCall, kPop, reinterpret_cast<const void*>(&pop_newest), &pop);
    if (g_newest) g_pop = reinterpret_cast<PopFn>(pop);
    g_cover = bytes_match(kEnemyCover, kEnemyCoverCode, sizeof(kEnemyCoverCode)) &&
              mid_hook(kPlayerCover, kPlayerCoverCode, sizeof(kPlayerCoverCode), &hk_player_cover) &&
              mid_hook(kEnemyCover, kEnemyCoverCode, sizeof(kEnemyCoverCode), &hk_enemy_cover);
    g_floor = mid_hook(kSendTest, kSendTestCode, sizeof(kSendTestCode), &hk_send_test);
    g_snap = bytes_match(kEnemySnap, kEnemySnapCode, sizeof(kEnemySnapCode)) &&
             mid_hook(kPlayerSnap, kPlayerSnapCode, sizeof(kPlayerSnapCode), &hk_player_snap) &&
             mid_hook(kEnemySnap, kEnemySnapCode, sizeof(kEnemySnapCode), &hk_enemy_snap);
    const bool gait = mid_hook(kEnemyGait, kEnemyGaitCode, sizeof(kEnemyGaitCode), &hk_enemy_gait);
    if (gait) {
        LOG_INFO("[coop] Enemies another player's game moves walk and run by their real speed at any frame rate");
    } else {
        LOG_ERROR("[coop] Network rate: the walk/run test of enemies other games move did not match this build (%s)",
                  last_error());
    }
    uint8_t op = 0;
    const bool send = read8(va(kSendReload), &op) && (op == kReloadMov || op == kReloadAdd) &&
                      bytes_match(kSendReload + 1, kReloadOperand, sizeof(kReloadOperand));
    if (!g_turn) LOG_ERROR("[coop] Network rate: the turn of other players' characters did not match this build");
    if (!g_newest) LOG_ERROR("[coop] Network rate: the other players' update queue did not match this build");
    if (!g_cover) LOG_ERROR("[coop] Network rate: the movement toward updates did not match this build (no smoothing)");
    if (!send) LOG_ERROR("[coop] Network rate: the player update's reload did not match this build");
    if (!g_floor) LOG_ERROR("[coop] Network rate: the player update's send test did not match this build");
    if (!g_snap) LOG_ERROR("[coop] Network rate: the jump test toward updates did not match this build");
    if (!receive_ready()) {
        LOG_INFO("[coop] Network rate: without the receiving side the session keeps the game's own %d updates a second",
                 kVanilla);
    }
    return g_turn && g_newest && g_cover && send && g_floor && g_snap;
}

void set_smoothing(int ms) { g_smooth_ms = ms < 0 ? 0 : ms > kMaxSmoothing ? kMaxSmoothing : ms; }

void set_dynamic(bool on) { g_dynamic = on; }

int smoothing_ms(uintptr_t manip) {
    if (!g_receiving || !manip) return -1;
    const Track* t = track(manip, false);
    // Against the real clock: g_clock moves only when some update comes in, so a host whose only copy is a guest
    // standing still kept showing that guest's smoothing.
    if (!t || clock_now() - t->last > 3.0) return -1;
    return static_cast<int>(t->smooth * 1000.0 + 0.5);
}

bool copy_stats(uintptr_t manip, CopyStats* out) {
    Track* t = manip ? track(manip, false) : nullptr;
    if (!t || !out) return false;
    out->updates = t->updates;
    out->jumps = t->jumps;
    out->smoothing_ms = static_cast<int>(t->smooth * 1000.0 + 0.5);
    out->jitter_ms = static_cast<int>(t->jitter * 1000.0 + 0.5);
    out->gap_ms = static_cast<int>(t->mean * 1000.0 + 0.5);
    out->speed = t->speed;
    out->stalls = t->stalls;
    out->stalls_slow = t->stalls_slow;
    out->max_gap_ms = static_cast<int>(t->max_gap * 1000.0f + 0.5f);
    out->tail_ms = static_cast<int>(t->tail * 1000.0 + 0.5);
    t->updates = 0;
    t->jumps = 0;
    t->stalls = 0;
    t->stalls_slow = 0;
    t->max_gap = 0;
    return true;
}

double since_update(uintptr_t manip) {
    const Track* t = manip ? track(manip, false) : nullptr;
    if (!t || t->last <= 0) return -1;
    return clock_now() - t->last;
}

int taken_updates(uintptr_t manip) {
    uintptr_t sample = 0;
    if (!manip || !read_ptr(manip + kSample, &sample) || !sample) return -1;
    Taken* t = taken_slot(sample, false);
    if (!t) return 0;
    const int n = static_cast<int>(t->count);
    if (n == 0) {
        t->sample = 0;  // nothing since the last read: the slot goes back (a freed character's sample stays otherwise)
    } else {
        t->count = 0;
    }
    return n;
}

// Every 15 s in a session, when any of our sends came late: how many, the longest gap, and how many after a slow frame.
void send_report(int rate) {
    static double last = 0;
    static int lines = 0;
    g_send_rate = rate;
    const double now = clock_now();
    if (last == 0 || rate <= kVanilla) {
        last = now;
        g_sends = g_sends_late = g_sends_late_slow = 0;
        g_send_max_gap = 0;
        return;
    }
    if (now - last < 15.0) return;
    const double window = now - last;
    last = now;
    if (g_sends_late > 0 && lines < 150) {
        ++lines;
        LOG_INFO("[coop] Our position updates, last %.0f s: %.1f a second (the session's %d), %d came late (over %.0f ms), "
                 "%d of them after a slow frame of ours; longest gap %.0f ms; our frames %.1f ms on average",
                 window, g_sends / window, rate, g_sends_late, 1500.0 / rate, g_sends_late_slow, g_send_max_gap * 1000.0,
                 g_mean_frame * 1000.0);
    }
    g_sends = g_sends_late = g_sends_late_slow = 0;
    g_send_max_gap = 0;
}

void tick(int rate) {
    resend_tick();
    rearm_tick();
    // Our frames, for the jitter estimate (note_update): the length of the last one and a mean of the usual ones.
    const double c = clock_now();
    const double dt = g_frame_clock > 0 ? c - g_frame_clock : 0.0;
    g_frame_clock = c;
    g_frame_dt = dt > 0 && dt < 1.0 ? dt : 0.0;
    if (g_frame_dt > 0 && !long_frame(g_frame_dt)) {
        g_mean_frame = g_mean_frame > 0 ? g_mean_frame + (g_frame_dt - g_mean_frame) / 32.0 : g_frame_dt;
    }
    if (rate < kVanilla) rate = kVanilla;
    if (rate > kMax) rate = kMax;
    if (!receive_ready() && rate > kVanilla) {
        static bool told = false;
        if (!told) {
            told = true;
            LOG_INFO("[coop] Network rate: %d a second asked; Remastered keeps %d without the receiving side", rate,
                     kVanilla);
        }
        rate = kVanilla;
    }
    send_report(rate);
    // The enemies' round, every frame: the table is made again with each map load.
    set_round_gap(kVanillaRoundGap * kVanilla / rate);
    set_handout(rate > kVanilla);
    set_receiving(rate > kVanilla);
    if (rate == g_applied || g_reload_bad) return;
    if (!write_reload(rate)) {
        g_reload_bad = true;
        LOG_ERROR("[coop] Network rate: the player update's reload changed under us; left as it is");
        return;
    }
    if (g_applied) {
        LOG_INFO("[coop] Network updates: %d a second (enemy rounds every %.3f s); smoothing %s", rate,
                 kVanillaRoundGap * kVanilla / rate,
                 rate <= kVanilla ? "off (the game's own)" : g_dynamic ? "on, each character's own" : "on");
    }
    g_applied = rate;
}

}  // namespace coop::netrate
