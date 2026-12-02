// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#pragma once

// The Indictment against Prepare to Co-op's invaders (2.8.0, the user's report of 2026-11-26: "Cannot use indictment"
// after an invasion). The game's own Revenge Request (FrpgMenuDlgRevengeRequest) opens after a death while an invader
// is in the party (the global event script's SoloPlayDeath: IsInParty_EnemyMember) for a player who holds an
// Indictment, and asks "Indict this invader?" when the party holds one whose invade type (PlayerGameData+0x110) is an
// indictable one: 3 Red Eye Orb (ForceJoinBlack), 8 Thieves' Guild or 10 Dragon Eye. Our invaders join with the
// summon param of a red sign (-2, session.cpp build_invitation) and have none of those, so the game said "Cannot use
// indictment" instead (dialog 18200). Here the Revenge Request also counts the session's invaders: it names them,
// and the session tells each invader that it asks (kRevenge) and then its answer. In the game's own design the
// invader's game waits for that answer before going home (PK_Sucess_RevengeMenuWait); ours waits too (session.cpp,
// at most kRevengeWait), and on a "yes" does what the game's script does for an indicted invader: one sin point
// (SetBountyRankPoint(1)) and the line "You were indicted". The game's own answer to the invaders' games goes out as
// well (its network database of indictments, which need not reach them).

#include <cstdint>
#include <string>
#include <vector>

namespace coop::indict {

bool install();

// The session's invaders in this world, each frame (empty when we are not a co-op player of a session).
struct Invader {
    uint64_t id = 0;
    uintptr_t chr = 0;    // their character here
    std::string name;    // for the log
};
void set_invaders(const std::vector<Invader>& invaders);

// What the session tells the invaders our Revenge Request names: taken once each.
enum class News { None, Asking, Indicted, NotIndicted };
News take_news(std::vector<Invader>* who);

// Invader side: a co-op player of the world we invade indicted us. Game thread.
void indicted_by(const std::string& who);

// Diagnostics (RemoteControl `revenge`, stress.cpp), game thread: the Revenge Request opens as the event script opens
// it after a death (0xC0F780(0, 0, 0)), with our own character standing in for an invader for a minute (an Indictment
// is given first when none is held).
void test_request();

}  // namespace coop::indict
