// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#include "netrate.h"

#include "game.h"
#include "hook.h"
#include "log.h"
#include "rules.h"

#include <windows.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace coop::netrate {

namespace {

// The player's character (PadManipulator 0xE1DC60, ebx = manipulator): [ebx+0x234] counts down and the update goes
// (packet type 1 through 0xD31B40) when it runs out, then it is reloaded at 0xE1DF7F. The game's reload is
// `mov dword ptr [ebx+234h], 5` (5 frames); the FPS Unlock's ghost fix makes it `add dword ptr [ebx+234h], 5 << 16`
// and counts 1/65536 of a 30 FPS frame, so the rate holds at any frame rate. Only the immediate is written here.
constexpr uint32_t kSendReload = 0x00E1DF7F;
constexpr uint8_t kReloadMov = 0xC7, kReloadAdd = 0x81;
const uint8_t kReloadOperand[5] = {0x83, 0x34, 0x02, 0x00, 0x00};  // [ebx+234h]
constexpr int32_t kUnit = 65536;

// The send test before it (`cmp dword ptr [ebx+234h], 0`, then `jg` past the update). At most one update goes a frame,
// so a game drawing fewer frames a second than the rate (a slow PC, a long frame) sends every frame and, with the
// FPS Unlock's reload added on, the counter sinks further below zero each time (at 30 a second and 25 FPS it wrapped
// round after about two hours, and then no update went for a quarter of an hour). A game that sped up again sent
// every frame until it had made up the debt. The stub holds the counter at minus one reload, so a slow game simply
// sends every frame; a game as fast as the rate or faster never reaches it, and its leftover part of a frame carries
// on as before. (The game's own `mov` reload never goes below zero.)
constexpr uint32_t kSendTest = 0x00E1DDE4;
const uint8_t kSendTestCode[7] = {0x83, 0xBB, 0x34, 0x02, 0x00, 0x00, 0x00};

// The enemies' positions (WorldChrMan+0x2B4, the table 0xE563D0 builds; 0xE57850 per frame): a round of updates
// (0xE56BC0, packet type 3, 8 enemies a packet, one packet every other frame until the round is through) starts when
// +0x1C4 has counted down by the frame time, and +0x1C4 is reloaded from +0x1BC, 0.25 s (from the shared 0x12DF764).
// A round's first call is skipped when the last round's packet went the frame before (+0x1CC), so a round of up to 8
// enemies goes every other frame at best: 30 a second at 60 FPS, 15 at 30 FPS (a gap of 0.05 s: 15 to 20 at 60 FPS).
// The receiver (0xE556F0) keeps only the newest position, which the enemy's copy moves to. (An enemy's actions are
// messages of their own, sent the frame they start: 0xE56AB0, packet type 0x21.)
constexpr uint32_t kChrTable = 0x2B4;

// An enemy another game moves walks or runs by its copy's speed: the NetAIManipulator's update (0xE21DD0) hands its
// move (vt+0x98, 0xE20C50) this frame's step toward the last update (velocity x the frame's dt, 0xE2265D), and the move
// takes the step's length times 30 for a speed in m/s, at 30 FPS: under 2.5 the stick it gives the character is 0.5
// (walk), else 1.0 (run). At a high frame rate the step is a fraction of a 30 FPS frame's: an enemy running at 5 m/s
// read 1.0 m/s at 144 FPS and 2.5 at 60, so the copy played its walk while it was moved at a run, and slid (the
// 2026-11-01 report from the deck at 90 FPS and a 5800X3D; attacks, which come as their own messages, looked right).
// The players' copies had the same factor (0xE1E8FE), which the FPS Unlock turns into 1 / dt (ghost.cpp); this one
// is turned the same way here: its operand reads our 1 / dt, from the frame's step the game uses (0x11E7E90, which
// the FPS Unlock writes every frame; 1/30 when it does not run).
constexpr uint32_t kEnemyGait = 0x00E20E92;  // mulsd xmm0, qword ptr [011E7CD8h] (30.0)
const uint8_t kEnemyGaitCode[8] = {0xF2, 0x0F, 0x59, 0x05, 0xD8, 0x7C, 0x1E, 0x01};
constexpr uint32_t kFrameStep = 0x011E7E90;
alignas(8) volatile double g_enemy_steps = 30.0;  // frames per second of this frame
constexpr uint32_t kRoundGap = 0x1BC;
constexpr float kVanillaRoundGap = 0.25f;
// Who moves each enemy: the session host's game hands them out every +0x19C (3 s, from 0x115FB9C; countdown +0x1A0,
// 0xE57850 -> 0xE558F0), from the bids each guest's game reports every +0x1A4 (5 s, 0x115F58C; countdown +0x1A8) and
// its own (both set by 0xE563D0). In vanilla co-op the phantoms stand by the host, whose game moves the area's enemies.
// In ours a guest walks on alone while the host's game, far off, still has the area's enemies (not updating them): until
// the guest's next report and the host's next hand-out (up to 8 s) they stood where they were, and once the guest's
// game had them their AI started with the player already on top of them, so an ambusher (the Undead Burg's hollows by
// the sewer from Firelink Shrine, no event of theirs, the jump their AI's own) skipped its jump as often as not
// (2026-11-01). Above the game's rate both go every second.
constexpr uint32_t kHandoutGap = 0x19C, kHandoutLeft = 0x1A0;
constexpr uint32_t kReportGap = 0x1A4, kReportLeft = 0x1A8;
constexpr float kVanillaHandout = 3.0f, kVanillaReport = 5.0f, kSessionHandout = 1.0f, kSessionReport = 1.0f;

// Another player's character (NetworkManipulator update 0xE1F950, edi = manipulator) takes every update that came
// for it, one after another, in the same frame (pop 0xD30140, esi = the manipulator's sample: it copies the update
// in, nothing else). Each is decoded (0xE1EDC0, esi = manipulator) against the time since the one before (+0x2BC,
// zeroed after each), so the second of two that came in one frame has a gap of 0 and the character jumps to it. With
// smoothing on, the pop takes all that are waiting and keeps the newest: each update holds the whole state (position,
// facing, both animation layers with their time, HP), so nothing else is lost.
constexpr uint32_t kPopCall = 0x00E1F989;
constexpr uint32_t kPop = 0x00D30140;
constexpr uint32_t kSample = 0x254;  // the manipulator's sample, which the pop fills ([edi+0x254] at 0xE1F983)

// The decode moves the character toward the update at the speed that covers it in the gap x 1.2 (the double at
// 0x11E84F8), an enemy's (0xE21270, esi = NetAIManipulator; gap +0x288) in the gap x 1.1 (0x11E8500); xmm0 holds the
// gap as a double at these instructions. 20% (10%) of slack is a 33 ms margin at six updates a second, but a few ms
// at thirty, where an update a little late leaves the character standing at the last one until it comes. With
// smoothing on, the time is at least the gap plus NetworkSmoothing: a character is drawn about one update and that
// much behind, plus the ping.
constexpr uint32_t kPlayerCover = 0x00E1F3A1;  // mulsd xmm0, qword ptr [011E84F8h]
constexpr uint32_t kEnemyCover = 0x00E21663;   // mulsd xmm0, qword ptr [011E8500h]
const uint8_t kPlayerCoverCode[8] = {0xF2, 0x0F, 0x59, 0x05, 0xF8, 0x84, 0x1E, 0x01};
const uint8_t kEnemyCoverCode[8] = {0xF2, 0x0F, 0x59, 0x05, 0x00, 0x85, 0x1E, 0x01};

// The same decode sets the turn its character is given every 30 FPS frame (+0x290; the FPS Unlock scales it by the
// frame time) to a fifth of the angle left (the shared 0.2 at 0x1160764, loaded at these two places), which takes the
// 5 frames of a sixth of a second. The stubs below load a 30 FPS frame over the time the turn is to take instead: the
// gap the update took since the one before (+0x2BC) plus NetworkSmoothing, never less than the game's fifth and at
// most the whole turn in one frame.
constexpr uint32_t kTurnLoadXyz = 0x00E1F83C;  // movss xmm5, dword ptr [01160764h]
constexpr uint32_t kTurnLoadW = 0x00E1F8CB;    // movss xmm4, dword ptr [01160764h]
const uint8_t kTurnLoadXyzCode[8] = {0xF3, 0x0F, 0x10, 0x2D, 0x64, 0x07, 0x16, 0x01};
const uint8_t kTurnLoadWCode[8] = {0xF3, 0x0F, 0x10, 0x25, 0x64, 0x07, 0x16, 0x01};

// Both decodes jump the character to the update, instead of moving it there, when the distance over the gap since the
// update before is above a speed (or the gap is not between 0 and 2 s): 20 m/s for players (the double at 0x11E7E50),
// the enemy's own for enemies (NetAIManipulator +0x80: NpcParam networkWarpDist, 16 for nearly all of them; logged
// 16.0 for the Asylum Demon, 2026-10-26). At the game's own rates the gap is a sixth of a second for players and
// about 0.3 s for enemies (a round every 9 frames at 30 FPS), so only a copy metres away jumps. At thirty a second one metre over a
// thirtieth reads as 30 m/s: a copy a frame or two behind (the smoothing keeps it NetworkSmoothing behind on purpose)
// jumped from update to update, and a fast one (the Asylum Demon's leap off its perch, the Taurus Demon's onto the
// bridge) at every update, in steps 30 times a second on a picture drawn 144 times, standing still between them, with
// its run left at a walk (2026-10-25: better at thirty than sixty, which halves the gap again; a good connection does
// not help, the ping is not in it). With smoothing on, the time in the test is at least the game's own gap, so a copy
// jumps only as far off as it would at the game's own rate. xmm1 = the distance and xmm0 = the gap (floats) there.
constexpr uint32_t kPlayerSnap = 0x00E1F370;  // cvtps2pd xmm1,xmm1 ; cvtps2pd xmm2,xmm0 ; divsd xmm1,xmm2
constexpr uint32_t kEnemySnap = 0x00E2162B;   // cvtps2pd xmm2,xmm0 ; cvtps2pd xmm1,xmm1 ; divsd xmm1,xmm2
const uint8_t kPlayerSnapCode[10] = {0x0F, 0x5A, 0xC9, 0x0F, 0x5A, 0xD0, 0xF2, 0x0F, 0x5E, 0xCA};
const uint8_t kEnemySnapCode[10] = {0x0F, 0x5A, 0xD0, 0x0F, 0x5A, 0xC9, 0xF2, 0x0F, 0x5E, 0xCA};
constexpr double kEnemyGap = 0.3;  // an enemy's gap at the game's own rate: a 0.25 s round taken every 9th frame at 30

// Read by the stubs; all of it is the game's own behaviour at the game's own rate (g_frame 0 leaves the fifth,
// g_smooth 0 the gap x 1.2 / 1.1, g_drain 0 one update per pop, the snap floors 0 the gap itself). The game thread
// alone runs this code.
float g_frame = 0.0f;
float g_min_gap = 1.0f / 30.0f;
float g_game_turn = 0.2f;
double g_smooth = 0.0;
double g_player_slack = 1.2;
double g_enemy_slack = 1.1;
uint8_t g_drain = 0;
uint32_t g_pop = kPop;
int32_t g_send_floor = INT32_MIN;  // minus the send reload, once written (INT32_MIN: no floor)
double g_player_snap_floor = 0.0;
double g_enemy_snap_floor = 0.0;
bool g_receiving = false;  // above the game's own rate: the patches below are in use

// DynamicSmoothing: each other player's character, and each enemy another game moves, gets its own smoothing from
// how evenly its updates come (the gap +0x2BC / +0x288 at every update taken: the time since the update before).
// The estimate is RFC 3550's interarrival jitter kept on those gaps, J += (|gap - mean gap| - J) / 16, the mean gap
// followed the same way. An update later than gap + smoothing stops the character at the one before until it comes;
// 2.5 J is about the 97th percentile of the lateness of an even spread, plus 4 ms for the frame it is read on. The
// smoothing goes up fast (kRiseRate) and down slowly (kFallRate), within [kDynMin, kMaxSmoothing]: a burst of late
// updates raises it for a few seconds, a steady link brings it down to kDynMin. A player's smoothing is shown on
// their floating health bar (OverheadPlayerDisplay 5).
// The gaps are measured in our own frames, when the game takes the updates, so two things in them are ours and not the
// network's: the frame they fall on (an update a little late or early moves to the frame before or after: up to a
// frame either way), and a long frame (a stall while effects or a map block load): every copy's next update comes that
// much late at once. Until 1.4.0's five-player test (2026-10-31) both counted as jitter, and the Steam Deck (60 to 90
// frames a second, stalls as players came into the Asylum Demon's fight and its effects loaded) showed every player's
// smoothing jumping about on their health bars on a network with a low ping. Now a deviation within half of our frame
// is not counted, and the gaps that cover a long frame of ours (kHitchMin and kHitchRatio times our usual frame) are
// left out. The smoothing also comes back down faster after a burst (kFallRate, 0.01 until then: 18 s from 200 ms).
// The floor. 16 ms until the 2026-11-02 test: two PCs at home at sixty a second, where the jitter read 2 to 3 ms and
// the smoothing sat at the floor; the other player's character still stood 8 to 24 times in 15 s (updates 34 to 43
// ms apart, with 17 between them on average), and a boss another game moved up to four times a second (gaps to 56 ms
// at 28). Movement looked jittery on the best link there is. 25 ms covers those gaps (with each update covered over
// at least the mean gap, below), for 9 ms more delay.
constexpr double kDynMin = 0.025;
constexpr double kJitterGain = 2.5;
constexpr double kJitterFloor = 0.004;
constexpr double kRiseRate = 0.08;  // seconds of smoothing a second
constexpr double kFallRate = 0.025;
constexpr double kOutlier = 0.25;   // a gap this far off the mean counts as only this far
constexpr double kHitchMin = 0.04;
// The late tail. J is a mean, and on a good link most updates come on time: at 60 a second (a 17 ms gap) J read 2 to
// 4 ms and the smoothing stayed at 16 ms, so the copy covered each update in 33 ms; the gaps of 35 to 46 ms that come
// once or twice a second on any Steam link left it standing until the next one, 9 to 34 times in 15 s (the 2026-11-01
// host on a guest's screen, at home; the guest who walked, stopped and walked on in every other game, earlier that day,
// was the same thing on a worse link). The smoothing also covers the latest update of the last few seconds, up to twice
// the mean gap (50 ms at least: a single long hiccup is J's to answer). Players' characters only.
constexpr double kTailHalfLife = 4.0;
constexpr double kTailCapMin = 0.05;
constexpr double kHitchRatio = 2.5;
bool g_dynamic = true;
double g_frame_clock = 0;  // clock_now() at our last tick (once a frame)
double g_frame_dt = 0;     // the frame before it
double g_mean_frame = 0;   // our usual frame, long ones left out

bool long_frame(double frame) { return g_mean_frame > 0 && frame > kHitchMin && frame > kHitchRatio * g_mean_frame; }

// A frame clearly slower than our usual one (1.5 times, and 8 ms over): what the late tail leaves out.
bool slow_frame(double frame) {
    return g_mean_frame > 0 && frame > 1.5 * g_mean_frame && frame > g_mean_frame + 0.008;
}

// The enemies' jump test (snap_enemy) allows for how far behind a copy is on purpose: it covers each update in gap +
// smoothing, so the copy of an enemy moving at v is about v x that behind. The test's 4.8 m (16 m/s over the game's
// own 0.3 s) was meant for the game's own rate, where nothing is held back; the Taurus Demon running down the bridge
// at sixty a second slid instead of running (2026-10-29). The speed is the enemy's own between its last two updates,
// at most kSpeedCap times the test's (a warp beyond that still jumps).
constexpr double kSpeedCap = 2.0;

struct Track {
    uint32_t manip = 0;
    double last = 0;       // when its last update was taken (g_clock)
    double mean = 0;       // the mean gap
    double jitter = 0;     // J
    double tail = 0;       // the late tail: the latest an update came lately (past the mean gap), decaying
    double smooth = 0;     // the smoothing in use
    double cover = 0;      // this update's time to cover (gap + smoothing, or the game's slack)
    float target[3] = {};  // an enemy's last update (NetAIManipulator +0x240)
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
Track* track(uint32_t manip, bool make) {
    const uint32_t h = (manip >> 4) * 2654435761u;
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
Track* note_update(uint32_t manip, double gap, double slack, bool enemy) {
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
            // last read waited the whole frame, and the copy stood inside our own hitch, which no smoothing can cover
            // (a 45 ms gap in a 28 ms frame at 60 Hz is that and nothing more). What is later still is the sender's or
            // the network's, and counts.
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
    // of a few ms, was covered that soon, and the copy then stood until the next one, which came at the usual time:
    // with 8 ms frames here and 11 to 14 ms on the sender, a 5 ms gap and then a 35 ms one, a stand of 14 ms. What an
    // update carries is the sender's own step, which is about the mean however soon it came.
    const double slacked = gap * slack;
    const double base = g_receiving && t->mean > gap && gap > 0 && gap < 2.0 ? t->mean : gap;
    t->cover = g_receiving && base + t->smooth > slacked ? base + t->smooth : slacked;
    t->last = g_clock;
    if (t->updates < 0xFFFF) ++t->updates;
    return t;
}

// The stubs' arguments and results (the game thread alone runs them).
float g_in_dist = 0.0f;
float g_in_gap = 0.0f;
double g_in_gap_d = 0.0;
double g_out_d = 0.0;
float g_out_f = 0.0f;

void __stdcall player_snap_c(uint32_t manip) {
    note_update(manip, g_in_gap, g_player_slack, false);
    const double gap = g_in_gap;
    // Two updates in one frame at the same place: nothing to cover, and no 0 / 0 (2.8.0).
    if (!(gap > 0) && !(g_in_dist > 0)) {
        g_out_d = 0.0;
        return;
    }
    g_out_d = static_cast<double>(g_in_dist) / (gap > 0 && gap < g_player_snap_floor ? g_player_snap_floor : gap);
}

void __stdcall enemy_snap_c(uint32_t manip) {
    Track* t = note_update(manip, g_in_gap, g_enemy_slack, true);
    const double gap = g_in_gap;
    if (!t || !(gap > 0) || g_enemy_snap_floor <= 0) {
        g_out_d = static_cast<double>(g_in_dist) / (gap > 0 && gap < g_enemy_snap_floor ? g_enemy_snap_floor : gap);
        return;
    }
    float now[3] = {};
    float limit = 0;
    std::memcpy(now, ptr<float>(manip + 0x240), sizeof(now));
    std::memcpy(&limit, ptr<float>(manip + 0x80), sizeof(limit));
    double dist = g_in_dist;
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
    g_out_d = rate;
}

// The time to cover this update (set by the jump test just before, for the same update), else the game's slack.
void __stdcall cover_c(uint32_t manip, uint32_t enemy) {
    const Track* t = track(manip, false);
    const double slacked = g_in_gap_d * (enemy ? g_enemy_slack : g_player_slack);
    g_out_d = t && t->last == g_clock && t->cover > 0 ? t->cover : slacked;
}

// A player's turn a 30 FPS frame: the frame over the time the turn is to take (the gap plus their smoothing), never
// less than the game's fifth and at most the whole turn in one frame.
void __stdcall turn_c(uint32_t manip) {
    float gap = 0.0f;
    std::memcpy(&gap, ptr<float>(manip + 0x2BC), sizeof(gap));
    const Track* t = track(manip, false);
    const float smooth = g_frame > 0 ? static_cast<float>(t ? t->smooth : g_smooth) : 0.0f;
    float time = gap + smooth;
    if (!(time >= g_min_gap)) time = g_min_gap;  // also 0 (two updates in one frame) and NaN
    float f = g_frame / time;
    if (!(f >= g_game_turn)) f = g_game_turn;
    g_out_f = f;
}

// Each stub keeps every register and the flags of the game's code around its call into C, but for its result.
#define SAVE_STATE                                    \
    __asm pushfd                                      \
    __asm pushad                                      \
    __asm sub esp, 128                                \
    __asm movdqu xmmword ptr [esp], xmm0              \
    __asm movdqu xmmword ptr [esp + 16], xmm1         \
    __asm movdqu xmmword ptr [esp + 32], xmm2         \
    __asm movdqu xmmword ptr [esp + 48], xmm3         \
    __asm movdqu xmmword ptr [esp + 64], xmm4         \
    __asm movdqu xmmword ptr [esp + 80], xmm5         \
    __asm movdqu xmmword ptr [esp + 96], xmm6         \
    __asm movdqu xmmword ptr [esp + 112], xmm7
#define RESTORE_STATE                                 \
    __asm movdqu xmm0, xmmword ptr [esp]              \
    __asm movdqu xmm1, xmmword ptr [esp + 16]         \
    __asm movdqu xmm2, xmmword ptr [esp + 32]         \
    __asm movdqu xmm3, xmmword ptr [esp + 48]         \
    __asm movdqu xmm4, xmmword ptr [esp + 64]         \
    __asm movdqu xmm5, xmmword ptr [esp + 80]         \
    __asm movdqu xmm6, xmmword ptr [esp + 96]         \
    __asm movdqu xmm7, xmmword ptr [esp + 112]        \
    __asm add esp, 128                                \
    __asm popad                                       \
    __asm popfd

// Our own player's sends, for the other end's gaps (player_net_watch there counts the late ones): with the frame rate
// above the network rate an update goes on the first frame the counter allows, so a gap past 1.5 periods is a frame of
// ours that came late (a hitch, a load of effects or map) or a frame the FPS cap held. Read and logged by tick.
double g_send_last = 0;
int g_sends = 0, g_sends_late = 0, g_sends_late_slow = 0;
double g_send_max_gap = 0;
int g_send_rate = 0;

void __cdecl note_send() {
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

// The send test: the counter is held at g_send_floor or above, then compared with 0 for the game's `jg`; a send that
// goes (the counter at 0 or below) is noted first.
__declspec(naked) void send_test() {
    __asm {
        push eax
        mov eax, dword ptr [g_send_floor]
        cmp dword ptr [ebx + 234h], eax
        jge keep
        mov dword ptr [ebx + 234h], eax
    keep:
        pop eax
        cmp dword ptr [ebx + 234h], 0
        jg no_send
    }
    SAVE_STATE
    __asm call note_send
    RESTORE_STATE
    __asm {
    no_send:
        cmp dword ptr [ebx + 234h], 0
        ret
    }
}

__declspec(naked) void turn_fraction_xmm5() {
    SAVE_STATE
    __asm {
        push esi
        call turn_c
    }
    RESTORE_STATE
    __asm {
        movss xmm5, dword ptr [g_out_f]
        ret
    }
}

__declspec(naked) void turn_fraction_xmm4() {
    SAVE_STATE
    __asm {
        push esi
        call turn_c
    }
    RESTORE_STATE
    __asm {
        movss xmm4, dword ptr [g_out_f]
        ret
    }
}

// xmm0 = the gap (> 0, double) -> the time to cover the update: max(gap x slack, gap + smoothing).
__declspec(naked) void cover_player() {
    __asm movsd qword ptr [g_in_gap_d], xmm0
    SAVE_STATE
    __asm {
        push 0
        push esi
        call cover_c
    }
    RESTORE_STATE
    __asm {
        movsd xmm0, qword ptr [g_out_d]
        ret
    }
}

__declspec(naked) void cover_enemy() {
    __asm movsd qword ptr [g_in_gap_d], xmm0
    SAVE_STATE
    __asm {
        push 1
        push esi
        call cover_c
    }
    RESTORE_STATE
    __asm {
        movsd xmm0, qword ptr [g_out_d]
        ret
    }
}

// The jump tests: xmm1 = distance / max(gap, floor) as doubles (for an enemy, the distance less how far behind its
// copy is on purpose); xmm2 is left the gap, as the game's code leaves it. A gap of 0 or below still jumps (distance
// / 0, or the game's own test after).
__declspec(naked) void snap_player() {
    __asm {
        movss dword ptr [g_in_dist], xmm1
        movss dword ptr [g_in_gap], xmm0
    }
    SAVE_STATE
    __asm {
        push esi
        call player_snap_c
    }
    RESTORE_STATE
    __asm {
        movsd xmm1, qword ptr [g_out_d]
        cvtps2pd xmm2, xmm0
        ret
    }
}

__declspec(naked) void snap_enemy() {
    __asm {
        movss dword ptr [g_in_dist], xmm1
        movss dword ptr [g_in_gap], xmm0
    }
    SAVE_STATE
    __asm {
        push esi
        call enemy_snap_c
    }
    RESTORE_STATE
    __asm {
        movsd xmm1, qword ptr [g_out_d]
        cvtps2pd xmm2, xmm0
        ret
    }
}

// Every update the pop gave a player's sample, standing or moving (taken_updates). The decode reaches the jump test,
// where note_update counts, only for an update the character has to move to (when it stands there already, 0xE1F341
// falls through to 0xE1F5D1), so a player standing still read "0.0 updates a second" while 60 came (2026-12-02,
// xplay10; the same on Remastered). Kept by sample address; a slot is freed when a read finds it empty, or taken over
// when all are in use.
struct Taken {
    uint32_t sample = 0;
    uint32_t count = 0;
};
constexpr int kTakenSlots = 128;
Taken g_taken[kTakenSlots];

Taken* taken_slot(uint32_t sample, bool make) {
    const uint32_t h = (sample >> 4) * 2654435761u;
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

void __stdcall note_taken(uint32_t sample) {
    if (!sample) return;
    Taken* t = taken_slot(sample, true);
    if (t->sample != sample) *t = Taken{sample, 0};
    ++t->count;
}

// esi = the sample; al = an update was taken. With g_drain, every waiting update is taken and the last one stays.
// The pop needs esi only; note_taken keeps esi, edi, ebx and ebp.
__declspec(naked) void pop_newest() {
    __asm {
        push ebx
        xor ebx, ebx
    again:
        call dword ptr [g_pop]
        test al, al
        jz done
        mov bl, 1
        push esi
        call note_taken
        cmp byte ptr [g_drain], 0
        jne again
    done:
        mov al, bl
        pop ebx
        ret
    }
}

bool patch_call(uint32_t at, const uint8_t* expect, size_t n, void* fn) {
    uint8_t code[16];
    std::memset(code, 0x90, sizeof(code));
    code[0] = 0xE8;
    const int32_t rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(fn) - (at + 5));
    std::memcpy(code + 1, &rel, 4);
    return n >= 5 && n <= sizeof(code) && bytes_match(at, expect, n) && patch(at, expect, code, n);
}

bool g_turn = false;
bool g_newest = false;
bool g_cover = false;
bool g_snap = false;
bool g_floor = false;
int g_smooth_ms = 32;
int g_applied = 0;  // the rate the send reload holds (0: not yet written)
bool g_reload_bad = false;

// The send reload for `rate`; false when the instruction is neither the game's nor the FPS Unlock's.
bool write_reload(int rate) {
    uint8_t op = 0;
    if (!read8(kSendReload, &op) || !bytes_match(kSendReload + 1, kReloadOperand, sizeof(kReloadOperand))) return false;
    int32_t value = 0;
    if (op == kReloadAdd) {
        value = static_cast<int32_t>(std::lround(30.0 * kUnit / rate));
    } else if (op == kReloadMov) {
        value = static_cast<int32_t>(std::lround(30.0 / rate));
        if (value < 1) value = 1;
    } else {
        return false;
    }
    uint32_t old = 0;
    if (!read32(kSendReload + 6, &old)) return false;
    if (static_cast<int32_t>(old) != value && !patch(kSendReload + 6, &old, &value, sizeof(value))) return false;
    g_send_floor = -value;
    return true;
}

void set_round_gap(float gap) {
    uint32_t wcm = 0, table = 0, now = 0;
    if (!read32(game::kWorldChrManVar, &wcm) || !wcm || !read32(wcm + kChrTable, &table) || !table ||
        !read32(table + kRoundGap, &now)) {
        return;
    }
    float current = 0.0f;
    std::memcpy(&current, &now, sizeof(current));
    if (current != gap) *ptr<float>(table + kRoundGap) = gap;
}

// A period and its countdown in the table: the period set, the countdown no longer than it.
void set_period(uint32_t table, uint32_t gap_at, uint32_t left_at, float gap) {
    uint32_t g = 0, l = 0;
    if (!read32(table + gap_at, &g) || !read32(table + left_at, &l)) return;
    float now_gap = 0.0f, left = 0.0f;
    std::memcpy(&now_gap, &g, 4);
    std::memcpy(&left, &l, 4);
    if (now_gap != gap) *ptr<float>(table + gap_at) = gap;
    if (left > gap) *ptr<float>(table + left_at) = gap;
}

void set_handout(bool session) {
    uint32_t wcm = 0, table = 0;
    if (!read32(game::kWorldChrManVar, &wcm) || !wcm || !read32(wcm + kChrTable, &table) || !table) return;
    set_period(table, kHandoutGap, kHandoutLeft, session ? kSessionHandout : kVanillaHandout);
    set_period(table, kReportGap, kReportLeft, session ? kSessionReport : kVanillaReport);
}

// The receiving side follows the session's rate: the game's own at six a second, else newest updates, the turn in
// the update's time and NetworkSmoothing (or each character's own, DynamicSmoothing).
void set_receiving(bool on) {
    if (on == g_receiving) return;
    g_receiving = on;
    g_frame = on && g_turn ? 1.0f / 30.0f : 0.0f;
    g_drain = on && g_newest ? 1 : 0;
    g_smooth = on && g_cover ? g_smooth_ms / 1000.0 : 0.0;
    g_player_snap_floor = on && g_snap ? 1.0 / kVanilla : 0.0;
    g_enemy_snap_floor = on && g_snap ? kEnemyGap : 0.0;
    for (Track& t : g_tracks) t = Track{};
}

// ---------------------------------------------------------------- enemy states sent again
// An enemy's actions go to the other games as the states its two animation layers' machines are in (packet type 0x21:
// per enemy a record of two words, 0xE2C030 for layer 1 and layer 0), sent by the game that moves it only when they
// change: its AI's update (ComManipulator vt+0x24, 0xE240A0) compares them with the enemy's record at 0xE241A8 and, if
// they differ, writes the record and marks it (0xE562D0) for the next packet (0xE56AB0). A copy's update
// (NetAIManipulator, 0xE21E66) takes the record whenever it differs from what the copy plays. A game that made its
// copies again (a load: its player's death or a join) has each in the starting animation its map gives it until the
// enemy's state next changes. In xplay10 (2026-12-02) a hollow the Remastered guest's hit had woken (c2500_0039 in the
// Undead Burg, starting animation 9008) stood idle there for five minutes, and the PTDE host's copy, made by the
// reload after its death, sat in 9008 the whole time; the same between two PTDE games. The game's own co-op never met
// this: a host's death ended the session. So when another player's character is made here again (session.cpp: they
// are back in the world after their load), the records of the enemies we move are marked once more. Only a record that
// holds the states the enemy is in now is marked (any other one its next update marks itself), at most kResendBatch a
// frame: a packet carries 64 records at most (the receiver, 0xE555E0, takes 0x300 bytes). A record already on the list
// for the next packet (table +0x5E8, nodes {next, prev, handle}; the sender 0xE56AB0 empties it) is not marked again:
// 0xE562D0 would put it on twice (its flag bit 3 stays set after a send, so the list is what tells). Nor one of zeros.
//
// D81: also when another player arrives in a map index where we move enemies (session.cpp: their character's floor
// here turns to that block), the records of the enemies we move in it are marked once (resend_block_states). Players
// of PTC split up far more than the game's own co-op did, and one walking into an area another player woke found its
// copies in their starting animations until each enemy next changed (a copy made by their block load has no record
// from before: the receiver drops those for a map index it has no page for). Table pages are by map index (the
// block's set is made at 0xE3EE99 with it: page b holds the characters of WorldChrMan set block b, and a floor's block
// is HitIns+0xF), and net handles keep it across the games (the translator remaps the index within the page only).
// A whole walk (above) covers every map index: arrivals wait behind it or are dropped while it is due.
constexpr uint32_t kMarkState = 0x00E562D0;  // edx = the table, stdcall(net handle): flags |= 8, onto the list +0x5E8
constexpr uint32_t kPageChrs = 4;            // {count, entries of 0x20: +0 the character}
constexpr uint32_t kPageCount = 8;
constexpr uint32_t kPageRecords = 0x14;      // 8 bytes each: layer 1's state, layer 0's
constexpr uint32_t kMarkList = 0x5E8;        // the table's list for the next packet: nodes {next, prev, handle}
constexpr uint32_t kMarkNodeHandle = 8;
constexpr uint32_t kChrOwnAi = 0x410;        // the character's own AI (ComManipulator); +0x2C the one moving it
constexpr int kResendBatch = 32;
constexpr uint32_t kMaxBlocks = 0x20;        // map indices (net handles carry 5 bits)
bool g_resend = false;
uint32_t g_resend_table = 0;  // the table the walk began in (a load makes another)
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

bool mark_state(uint32_t table, uint32_t handle) {
    __try {
        __asm {
            mov edx, table
            push handle
            mov eax, 0x00E562D0
            call eax
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

// Whether a record is on the list for the next packet already.
bool queued(uint32_t table, uint32_t handle) {
    const uint32_t head = *ptr<uint32_t>(table + kMarkList);
    if (!head) return false;
    int steps = 0;
    for (uint32_t n = *ptr<uint32_t>(head); n && n != head && steps < 1024; n = *ptr<uint32_t>(n), ++steps) {
        if (*ptr<uint32_t>(n + kMarkNodeHandle) == handle) return true;
    }
    return false;
}

bool entity_active(uint32_t chr);  // below

// D81's diagnostics (xplay16: copies in the arriving game that had no states and that no resend reached). A character
// as "handle entity HP map-entity distance", and for one this game updates (an active map entity) its update rate and
// whether the game offers it to the session host's hand-out: "bid N" (our bid now) or "no bid". Appended to `out`
// while it has room.
// What the game offers (WorldChrMan's update 0xE40A20, the loop around its bid call 0xE40C26): a character whose map
// entity is asked for and active ([chr+0xC]+0xC and +8 at 2), whose bid (0xE6D250) is above 0, and that has its
// update rate chr+0xF4 at -1..4, or is seen (chr+0x1FD bit 3), or whose entity is flagged (+0x14 bit 0, or bit 1
// unless the entity under it [+0x1C] has bit 0). WorldChrMan's pass gives a character the player's room does not
// show the rate 5 or 30 (updated every 5th or 30th frame), and the game never offers it: no game is handed it unless
// another game's room shows it. rules::bid_for works a bid out for any character, so it is shown only for one the
// game offers (xplay18: "bid 189" was shown for copies no game offered).
constexpr uint32_t kChrEntityId = 0x208;
constexpr uint32_t kChrHp = 0x2D4;
bool offered(uint32_t chr, int* rate) {
    const uint32_t ent = *ptr<uint32_t>(chr + 0xC);
    *rate = *ptr<int32_t>(chr + 0xF4);
    if (!ent || *ptr<int32_t>(ent + 8) != 2 || *ptr<int32_t>(ent + 0xC) != 2) return false;
    const uint8_t flags = *ptr<uint8_t>(ent + 0x14);
    const uint32_t under = *ptr<uint32_t>(ent + 0x1C);
    if ((flags & 1) || ((flags & 2) && !(under && (*ptr<uint8_t>(under + 0x14) & 1)))) return true;
    return (*rate > -2 && *rate < 5) || (*ptr<uint8_t>(chr + 0x1FD) & 8);
}
void describe_chr(char* out, size_t cap, uint32_t handle, uint32_t chr) {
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
void log_others(uint32_t table, uint32_t block, const char* who, bool later);  // below
void others_later(uint32_t block, const char* who);

// One frame of the walk, through the pages before `end`: true when it is through (or cannot go on).
bool resend_walk(uint32_t table, uint32_t end) {
    int marked = 0;
    __try {
        const uint32_t pages = *ptr<uint32_t>(table + 4);
        for (; g_resend_page < pages && g_resend_page < end && g_resend_page < kMaxBlocks;
             ++g_resend_page, g_resend_index = 0) {
            const uint32_t page = *ptr<uint32_t>(table + 8 + g_resend_page * 4);
            if (!page) continue;
            const uint32_t n = *ptr<uint32_t>(page + kPageCount), chrs = *ptr<uint32_t>(page + kPageChrs);
            const uint32_t records = *ptr<uint32_t>(page + kPageRecords);
            if (!chrs || !records || n > 0x800) continue;
            const uint32_t chr_count = *ptr<uint32_t>(chrs), chr_entries = *ptr<uint32_t>(chrs + 4);
            if (!chr_entries) continue;
            for (; g_resend_index < n && g_resend_index < chr_count; ++g_resend_index) {
                if (marked >= kResendBatch) return false;  // the rest in the next frames
                const uint32_t chr = *ptr<uint32_t>(chr_entries + g_resend_index * 0x20);
                if (!chr) continue;
                const uint32_t moving = *ptr<uint32_t>(chr + 0x2C);
                const uint32_t handle = g_resend_page << 11 | g_resend_index;
                if (!moving || moving != *ptr<uint32_t>(chr + kChrOwnAi)) {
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
                if (mark_state(table, handle)) {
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
    uint32_t wcm = 0, table = 0;
    if (game::loading() || !read32(game::kWorldChrManVar, &wcm) || !wcm || !read32(wcm + kChrTable, &table) ||
        table != g_resend_table) {
        if (g_resend || g_block_walk) LOG_INFO("[coop] Enemy states sent again: stopped by a load after %d", g_resent);
        g_resend = g_block_walk = false;
        g_block_count = 0;
        return;
    }
    static int lines = 0;
    if (g_resend) {
        if (!resend_walk(table, kMaxBlocks)) return;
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
    if (!resend_walk(table, g_blocks[0].block + 1)) return;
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
// A copy takes a record once: the copy's update (NetAIManipulator vt+0x20, 0xE21DD0) gets it only while the receiver
// (0xE555E0) has flagged it new (page +0x1C, bit 2, tested by 0xE55290), adopts it into its own two words (+0x1EC
// layer 1, +0x1F0 layer 0) if it differs from them, and clears the flag (0xE3D610) either way; the action controller
// applies what was adopted once (vt+0x80 reads and clears +0x28D; 0xE2EB12 -> 0xE2B320 per layer). The manipulator's
// reset (vt+0x10, 0xE20A20, called through the character's vt+0x34, 0xE6ADF0) sets the two words to -1 and clears
// the flag too. Far from us a copy's map entity is inactive (chr+0xC, +8 state 0; the copy is not updated either,
// chr+0xF4 -1); when we come near, the game sets it going again in the starting animation its map gives it, and the
// record, though it holds the states the owner last sent, is not new any more: the copy stays in that animation until
// the enemy's state next changes there. In xplay11 (2026-12-02) the Remastered host died, respawned at Firelink and
// came back to the Burg; its copy of a hollow the PTDE guest had woken and moved had been there since the reload,
// 130 m off and inactive, and near it again it played its starting animation 9005 until the hollow's state next
// changed, 26 s on. The owner cannot know when our copy wakes, so it is done here: kRearmDelay after the map entity of
// a copy the network moves turns active, its record is flagged new again and its two words set to -1, so its next
// update adopts and applies it as for any new record. A record of zeros (none came since the page was made) is left
// as it is. Nothing is sent: an owner on 2.8.0 (either game) is the same.
constexpr uint32_t kChrEntity = 0xC;      // the map entity
constexpr uint32_t kEntState = 8;         // 2 active
constexpr uint32_t kChrNetAi = 0x414;     // NetAIManipulator
constexpr uint32_t kNetStates = 0x1EC;    // layer 1's state, +4 layer 0's: what the copy last adopted
constexpr uint32_t kNetHandle = 0x230;    // page << 11 | index
constexpr uint32_t kPageFlags = 0x1C;     // a byte each: bit 2 a new record
constexpr uint8_t kRecordNew = 4;
constexpr double kRearmDelay = 0.5;       // the game plays the starting animation first
constexpr int kRearmBatch = 32;
constexpr int kRearmPending = 128;
struct Rearm {
    uint32_t handle;
    uint32_t chr;
    double due;
};
Rearm g_rearm[kRearmPending];
int g_rearm_count = 0;
uint8_t g_copy_seen[0x10000];  // by handle: bit 0 seen, bit 1 its map entity active
uint32_t g_rearm_table = 0;

// D81's timing, measured in the arriving game: when each map index's page (its copies) was made here, and at our
// player's arrival in a map index (our floor's block) how many of the copies another game moves have no record yet,
// then how soon they get one. A resend that came before the page was made would be dropped (0xE555E0 skips a handle
// whose page is missing), and those copies would wait for the enemies' next change.
constexpr uint32_t kChrFloor = 0x29C;  // HitIns
constexpr uint32_t kHitBlock = 0xF;    // its map index
constexpr double kWatchFor = 10.0;
uint32_t g_page_ptr[kMaxBlocks];
double g_page_made[kMaxBlocks];
int g_my_block = -1;
int g_watch_block = -1;  // an arrival watched until its copies with no record have one
double g_watch_at = 0, g_watch_first = 0;
int g_watch_none = 0;

int floor_block(uint32_t chr) {
    const uint32_t hit = *ptr<uint32_t>(chr + kChrFloor);
    if (!hit) return -1;
    const uint8_t b = *ptr<uint8_t>(hit + kHitBlock);
    return b < kMaxBlocks ? b : -1;
}

// The copies another game moves in map index `block`, and how many of them have no record yet; false: no page.
bool count_unsent(uint32_t table, uint32_t block, int* moved, int* none, char* list = nullptr, size_t cap = 0) {
    *moved = *none = 0;
    if (list) *list = 0;
    if (block >= *ptr<uint32_t>(table + 4)) return false;
    const uint32_t page = *ptr<uint32_t>(table + 8 + block * 4);
    if (!page) return false;
    const uint32_t n = *ptr<uint32_t>(page + kPageCount), chrs = *ptr<uint32_t>(page + kPageChrs),
                   records = *ptr<uint32_t>(page + kPageRecords);
    if (!chrs || !records || n > 0x800) return true;
    const uint32_t chr_count = *ptr<uint32_t>(chrs), entries = *ptr<uint32_t>(chrs + 4);
    if (!entries) return true;
    for (uint32_t idx = 0; idx < n && idx < chr_count; ++idx) {
        const uint32_t chr = *ptr<uint32_t>(entries + idx * 0x20);
        if (!chr) continue;
        const uint32_t net = *ptr<uint32_t>(chr + kChrNetAi);
        if (!net || *ptr<uint32_t>(chr + 0x2C) != net) continue;
        ++*moved;
        const uint32_t* rec = ptr<uint32_t>(records + idx * 8);
        if (!rec[0] && !rec[1]) {
            ++*none;
            if (list) describe_chr(list, cap, block << 11 | idx, chr);
        }
    }
    return true;
}

void watch_arrival(uint32_t table, double c) {
    static int lines = 0;
    const uint32_t me = game::player();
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
void log_others(uint32_t table, uint32_t block, const char* who, bool later) {
    static int lines = 0;
    if (lines >= 100) return;
    char updated[1000] = "", idle[800] = "";
    int n_updated = 0, n_offered = 0, n_idle = 0;
    bool walked = false;
    __try {
        if (block < *ptr<uint32_t>(table + 4)) {
            const uint32_t page = *ptr<uint32_t>(table + 8 + block * 4);
            const uint32_t n = page ? *ptr<uint32_t>(page + kPageCount) : 0;
            const uint32_t chrs = page ? *ptr<uint32_t>(page + kPageChrs) : 0;
            const uint32_t entries = chrs ? *ptr<uint32_t>(chrs + 4) : 0;
            if (entries && n <= 0x800) {
                walked = true;
                const uint32_t chr_count = *ptr<uint32_t>(chrs);
                for (uint32_t idx = 0; idx < n && idx < chr_count; ++idx) {
                    const uint32_t chr = *ptr<uint32_t>(entries + idx * 0x20);
                    if (!chr) continue;
                    const uint32_t net = *ptr<uint32_t>(chr + kChrNetAi);
                    if (!net || *ptr<uint32_t>(chr + 0x2C) != net) continue;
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

void others_tick(uint32_t table, double c) {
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
bool record_of(uint32_t table, uint32_t handle, uint32_t** rec, uint8_t** flags, uint32_t* chr) {
    const uint32_t pi = handle >> 11, idx = handle & 0x7FF;
    if (pi >= *ptr<uint32_t>(table + 4)) return false;
    const uint32_t page = *ptr<uint32_t>(table + 8 + pi * 4);
    if (!page || idx >= *ptr<uint32_t>(page + kPageCount)) return false;
    const uint32_t chrs = *ptr<uint32_t>(page + kPageChrs), records = *ptr<uint32_t>(page + kPageRecords),
                   fl = *ptr<uint32_t>(page + kPageFlags);
    if (!chrs || !records || !fl || idx >= *ptr<uint32_t>(chrs)) return false;
    const uint32_t entries = *ptr<uint32_t>(chrs + 4);
    if (!entries) return false;
    *chr = *ptr<uint32_t>(entries + idx * 0x20);
    *rec = ptr<uint32_t>(records + idx * 8);
    *flags = ptr<uint8_t>(fl + idx);
    return true;
}

bool entity_active(uint32_t chr) {
    const uint32_t ent = *ptr<uint32_t>(chr + kChrEntity);
    return ent && *ptr<uint32_t>(ent + kEntState) == 2;
}

void rearm_tick() {
    uint32_t wcm = 0, table = 0;
    if (game::loading() || !read32(game::kWorldChrManVar, &wcm) || !wcm || !read32(wcm + kChrTable, &table) || !table) {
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
            uint32_t chr = 0;
            if (record_of(table, r.handle, &rec, &flags, &chr) && chr == r.chr) {
                const uint32_t net = *ptr<uint32_t>(chr + kChrNetAi);
                if (net && *ptr<uint32_t>(chr + 0x2C) == net && entity_active(chr) &&
                    *ptr<uint32_t>(net + kNetHandle) == r.handle && (rec[0] || rec[1])) {
                    const int anim = game::chr_action(chr);
                    uint32_t* words = ptr<uint32_t>(net + kNetStates);
                    words[0] = words[1] = 0xFFFFFFFF;
                    *flags |= kRecordNew;
                    ++done;
                    if (++lines <= 100) {
                        LOG_INFO("[coop] Enemy copy %08X woken here (animation %d): the owner's last states %08X %08X "
                                 "taken again",
                                 chr, anim, rec[0], rec[1]);
                    }
                }
            }
            r = g_rearm[--g_rearm_count];
        }
        // Copies the network moves whose map entities the game has just set going.
        const uint32_t pages = *ptr<uint32_t>(table + 4);
        for (uint32_t pi = 0; pi < pages && pi < kMaxBlocks; ++pi) {
            const uint32_t page = *ptr<uint32_t>(table + 8 + pi * 4);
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
            const uint32_t n = *ptr<uint32_t>(page + kPageCount), chrs = *ptr<uint32_t>(page + kPageChrs);
            if (!chrs || n > 0x800) continue;
            const uint32_t chr_count = *ptr<uint32_t>(chrs), entries = *ptr<uint32_t>(chrs + 4);
            if (!entries) continue;
            for (uint32_t idx = 0; idx < n && idx < chr_count; ++idx) {
                const uint32_t handle = pi << 11 | idx;
                const uint32_t chr = *ptr<uint32_t>(entries + idx * 0x20);
                uint8_t& seen = g_copy_seen[handle];
                if (!chr) {
                    seen = 0;
                    continue;
                }
                const bool active = entity_active(chr);
                if ((seen & 3) == 1 && active && g_rearm_count < kRearmPending) {
                    const uint32_t net = *ptr<uint32_t>(chr + kChrNetAi);
                    if (net && *ptr<uint32_t>(chr + 0x2C) == net) {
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
    uint32_t wcm = 0, table = 0;
    if (game::loading() || !read32(game::kWorldChrManVar, &wcm) || !wcm || !read32(wcm + kChrTable, &table) || !table) {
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
    uint32_t wcm = 0, table = 0;
    if (block < 0 || block >= static_cast<int>(kMaxBlocks) || g_resend || game::loading() ||
        !read32(game::kWorldChrManVar, &wcm) || !wcm || !read32(wcm + kChrTable, &table) || !table) {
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
        // Another player into the same map index before its walk ended: the records it has not reached go to both,
        // and those it marked went out to every game already.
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
    g_turn = bytes_match(kTurnLoadW, kTurnLoadWCode, sizeof(kTurnLoadWCode)) &&
             patch_call(kTurnLoadXyz, kTurnLoadXyzCode, sizeof(kTurnLoadXyzCode),
                        reinterpret_cast<void*>(&turn_fraction_xmm5)) &&
             patch_call(kTurnLoadW, kTurnLoadWCode, sizeof(kTurnLoadWCode), reinterpret_cast<void*>(&turn_fraction_xmm4));
    g_newest = redirect_call(kPopCall, kPop, reinterpret_cast<void*>(&pop_newest));
    g_cover = bytes_match(kEnemyCover, kEnemyCoverCode, sizeof(kEnemyCoverCode)) &&
              patch_call(kPlayerCover, kPlayerCoverCode, sizeof(kPlayerCoverCode), reinterpret_cast<void*>(&cover_player)) &&
              patch_call(kEnemyCover, kEnemyCoverCode, sizeof(kEnemyCoverCode), reinterpret_cast<void*>(&cover_enemy));
    g_floor = patch_call(kSendTest, kSendTestCode, sizeof(kSendTestCode), reinterpret_cast<void*>(&send_test));
    g_snap = bytes_match(kEnemySnap, kEnemySnapCode, sizeof(kEnemySnapCode)) &&
             patch_call(kPlayerSnap, kPlayerSnapCode, sizeof(kPlayerSnapCode), reinterpret_cast<void*>(&snap_player)) &&
             patch_call(kEnemySnap, kEnemySnapCode, sizeof(kEnemySnapCode), reinterpret_cast<void*>(&snap_enemy));
    bool gait = false;
    {
        uint8_t code[8];
        std::memcpy(code, kEnemyGaitCode, 4);
        const uint32_t operand = reinterpret_cast<uint32_t>(&g_enemy_steps);
        std::memcpy(code + 4, &operand, 4);
        gait = patch(kEnemyGait, kEnemyGaitCode, code, sizeof(code));
    }
    if (gait) {
        LOG_INFO("[coop] Enemies another player's game moves walk and run by their real speed at any frame rate");
    } else {
        LOG_ERROR("[coop] Network rate: the walk/run test of enemies other games move did not match this build");
    }
    uint8_t op = 0;
    const bool send = read8(kSendReload, &op) && (op == kReloadMov || op == kReloadAdd) &&
                      bytes_match(kSendReload + 1, kReloadOperand, sizeof(kReloadOperand));
    if (!g_turn) LOG_ERROR("[coop] Network rate: the turn of other players' characters did not match this build");
    if (!g_newest) LOG_ERROR("[coop] Network rate: the other players' update queue did not match this build");
    if (!g_cover) LOG_ERROR("[coop] Network rate: the movement toward updates did not match this build (no smoothing)");
    if (!send) LOG_ERROR("[coop] Network rate: the player update's reload did not match this build");
    if (!g_floor) LOG_ERROR("[coop] Network rate: the player update's send test did not match this build");
    if (!g_snap) LOG_ERROR("[coop] Network rate: the jump test toward updates did not match this build");
    return g_turn && g_newest && g_cover && send && g_floor && g_snap;
}

void set_smoothing(int ms) {
    g_smooth_ms = ms < 0 ? 0 : ms > kMaxSmoothing ? kMaxSmoothing : ms;
}

void set_dynamic(bool on) { g_dynamic = on; }

int smoothing_ms(uint32_t manip) {
    if (!g_receiving || !manip) return -1;
    const Track* t = track(manip, false);
    // Against the real clock: g_clock moves only when some update comes in, so a host whose only copy is a guest
    // standing still kept showing that guest's smoothing.
    if (!t || clock_now() - t->last > 3.0) return -1;
    return static_cast<int>(t->smooth * 1000.0 + 0.5);
}

bool copy_stats(uint32_t manip, CopyStats* out) {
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

double since_update(uint32_t manip) {
    const Track* t = manip ? track(manip, false) : nullptr;
    if (!t || t->last <= 0) return -1;
    return clock_now() - t->last;
}

int taken_updates(uint32_t manip) {
    uint32_t sample = 0;
    if (!manip || !read32(manip + kSample, &sample) || !sample) return -1;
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
    float step = 0.0f;
    std::memcpy(&step, reinterpret_cast<const void*>(kFrameStep), sizeof(step));
    g_enemy_steps = step > 0.0005f && step < 1.0f ? 1.0 / step : 30.0;
    if (g_frame_dt > 0 && !long_frame(g_frame_dt)) {
        g_mean_frame = g_mean_frame > 0 ? g_mean_frame + (g_frame_dt - g_mean_frame) / 32.0 : g_frame_dt;
    }
    if (rate < kVanilla) rate = kVanilla;
    if (rate > kMax) rate = kMax;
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
