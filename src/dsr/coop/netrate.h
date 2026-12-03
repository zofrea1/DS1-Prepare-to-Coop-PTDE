// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#pragma once

// How often the games of a session tell each other where things are (NetworkTickRate). The game sends its player's
// character (position, facing, animations, HP) six times a second, and the positions of the enemies it moves in a
// round every quarter second; the others are drawn about 1.2 of that gap behind, plus the ping. In a session every
// game sends at the host's rate (session::net_rate): a faster one draws the others closer to where they are, for a
// little more upload (a packet of about 60 bytes to each player per update).
//
// Above the game's own rate the receiving side changes too (NetworkSmoothing, each player's own): of the updates that
// came for a player in one frame only the newest is taken (the game took each, and the second jumped), and a
// character covers each update in at least the gap plus the smoothing (the game's 20% of slack is a few ms at thirty
// a second, so an update a little late made it stop and go). A character is then drawn about one update interval
// plus the smoothing behind, plus the ping: about 66 ms at thirty a second with the default 33 ms.
//
// A game sends at most one update a frame: one drawing fewer frames a second than the rate sends every frame (25 a
// second at 25 FPS), and the others' games take the gap as it comes.

#include <cstdint>

namespace coop::netrate {

constexpr int kVanilla = 6;         // the game's own rate: every 5 frames at 30 FPS
constexpr int kMax = 60;            // twice per 30 FPS frame (the FPS Unlock's reload counts parts of a frame)
constexpr int kMaxSmoothing = 200;  // ms

// The receiving side's patches (newest update, movement and turn in the update's time). False when this build of the
// game differs somewhere (what did match is still used).
bool install();
// NetworkSmoothing in ms (0 .. kMaxSmoothing): the margin for late updates above the game's own rate.
void set_smoothing(int ms);
// DynamicSmoothing: each other player's character and each enemy copy gets its own margin from how evenly its updates
// come (25 ms .. kMaxSmoothing; NetworkSmoothing is where it starts). Off: NetworkSmoothing for all.
void set_dynamic(bool on);
// The smoothing in ms that a character's network manipulator (chr+0x2C of another player's character, or of an
// enemy another game moves) is drawn with now, -1 when none (the game's own rate, or no update lately).
int smoothing_ms(uintptr_t manip);
// A copy's updates since the last call (which resets the counts): how many, how many jumped, its smoothing, jitter
// and mean gap, and (an enemy) its speed between the last two updates. False if the manipulator has none.
struct CopyStats {
    int updates = 0;
    int jumps = 0;
    int smoothing_ms = 0;
    int jitter_ms = 0;
    int gap_ms = 0;
    float speed = 0;
    int stalls = 0;      // updates that came only after the copy had covered the one before (it stood meanwhile)
    int stalls_slow = 0; // of them, taken in a slow frame of ours (the stand was inside our own hitch)
    int max_gap_ms = 0;  // the longest gap since the last read
    int tail_ms = 0;     // a player's late tail now (the latest an update came lately, decaying)
};
bool copy_stats(uintptr_t manip, CopyStats* out);
// Another player's character: every update its game took since the last call (which resets it), standing or moving.
// copy_stats' updates count only those it moved to (one where it already stands skips the jump test). -1 when the
// manipulator has no sample.
int taken_updates(uintptr_t manip);
// Seconds since a copy's network manipulator last took an update, -1 when it has taken none we know of.
double since_update(uintptr_t manip);
// Another player's character was made here again (they are back in the world after their load, or joined): the states
// of the enemies we move go out once more over the next frames (packet type 0x21), so that their game's new copies
// leave the starting animation their map gives them. Only what the game sends anyway when a state changes.
void resend_enemy_states();
// D81: another player arrived in map index `block` here (their character's floor turned to it; `who` for the log): the
// states of the enemies we move in it go out once more, at most 32 a frame, after any whole resend (and not while one
// is running: that covers every map index). Records of zeros and records already marked for the next packet are left.
void resend_block_states(int block, const char* who);
// Every frame on the game thread: send `rate` updates a second (kVanilla .. kMax), and receive as that rate wants.
void tick(int rate);

}  // namespace coop::netrate
