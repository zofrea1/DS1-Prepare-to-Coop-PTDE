// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#pragma once

// Vagrants (the game's FrpgNetItemVagrantDb): items a player lost and humanity they never recovered, passed from one
// linked game to the next until they appear in a world in the area they were lost in. Few players and short
// sessions meant they never did (2026-11-25): an item had to wander through ten games first, and the game holding
// it when it closed took it along. The user's choice: VagrantWanders (how far an item wanders before it can come as a
// Good Vagrant), VagrantStay (how long each game keeps one) and VagrantPassOnAtQuit (a game passes on what it holds
// before it leaves). With NetworkEventLog the map loads' vagrant checks have their lines too.

#include <cstddef>
#include <cstdint>

namespace coop::vagrants {

struct Settings {
    int wanders = 2;               // VagrantWanders, 2..10 (the game's own 10)
    int stay_seconds = 150;        // VagrantStay, 10..300 (the game's own 300)
    bool pass_on_at_quit = true;   // VagrantPassOnAtQuit
    bool log = true;               // NetworkEventLog
    bool firelink_spots = true;    // VagrantSpotsFirelink: Firelink Shrine's map gets vagrant spots
    int cooldown_seconds = 300;    // VagrantCooldown, 0..1800: no other vagrant in a world this long after one came
                                   // (the game's 1800 to 2400 s, longer with each one)
    int humanity_min = 1;          // VagrantHumanity, 1..5: humanity a lost bloodstain needs to make one (the game's 5)
    bool check_on_arrival = true;  // VagrantCheckOnArrival: one that arrives for a map loaded here is checked at once
};

void install(const Settings& s);
// Every frame on the game thread: the hand-offs before a return to the title or a close, the test requests.
void tick();
// How many vagrants this game holds (-1 when its list is not there), and how many linked games it can pass them to.
int held();
int targets();
// D77: a vagrant a Remastered game handed to ours (32 bytes, the game's layout), added to the list as one from a
// linked game (0xBD2CC0); false when the list is not there or the game turned it down.
bool received(const uint8_t* data);
// Test (RemoteControl "vagrant"): on the next frame, a vagrant at our feet as if another game had passed it on, for
// map index `map_index` (the number the map load's check is given; -1: the last one checked), with wander count
// `wanders`; `humanity`: the game's humanity vagrant (goods 350) instead of an item (Prism Stone, or `item` when not 0:
// the game's item id, category in the top nibble).
void add_test(int map_index, int wanders, bool humanity, uint32_t item = 0);
// Test (RemoteControl "vagrantcheck N"): on the next frame, the map check for map index N, as a load runs it.
void check_test(int map_index);

// A vagrant that came into a world is the host's alone: the game wakes the spot enemy only in the world's own game
// (its record says which), and the guests' and invaders' copies of that enemy stay hidden at their spot. Seen by the
// host only, at the Undead Parish's sunlight altar in a two-player session (2026-11-28; the guest's copy was then
// killed there by the host's health report). The host names its vagrants that are out (2.8.0, session.cpp
// kVagrantShow) and the others' games wake their copies as the game wakes the host's; the game's own enemy sync moves
// them and carries their health from there.
struct Spot {
    int32_t entity = 0;
    uint16_t flags = 0;  // the spot record's: 0x10 humanity, 0x08 an item's second kind ("enemy B"); kSpotDead
};
constexpr uint16_t kSpotDead = 0x8000;  // dead in the host's game (named until the map is made again)
// Host (our own world): the vagrants out now: woken, alive and in view (up to 8).
size_t shown_spots(Spot* out, size_t max);
// Guest or invader: the host's list as it last came (applied on the next frame); an empty list hides what it woke.
void set_host_spots(const Spot* spots, size_t n);

}  // namespace coop::vagrants
