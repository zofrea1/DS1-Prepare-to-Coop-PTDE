// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#include "session.h"

#include "achievements.h"
#include "deadlist.h"
#include "drops.h"
#include "game.h"
#include "hook.h"
#include "indict.h"
#include "covenant.h"
#include "drops.h"
#include "netlog.h"
#include "items.h"
#include "jolly.h"
#include "knell.h"
#include "log.h"
#include "motion.h"
#include "netrate.h"
#include "players.h"
#include "party.h"
#include "partylist.h"
#include "pulldb.h"
#include "rules.h"
#include "spectate.h"
#include "steam.h"
#include "itemshare.h"
#include "summons.h"
#include "talk.h"
#include "vagrants.h"
#include "bells.h"
#include "aimsync.h"
#include "text.h"
#include "world.h"
#include "version.h"
#include "../title.h"
#include "../../shared/protocol.h"
#include "../../shared/pullitems.h"
#include "crossplay.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <cwchar>
#include <mutex>
#include <deque>
#include <map>
#include <set>
#include <random>
#include <vector>

namespace coop::session {

// The Eye of Death's knocks (below, out of this file's own namespace): an answer from a knocked world.
bool knock_answer(uint64_t from, unsigned minutes);
// A message from a game linked with ours only for the online extras that is ours to hear all the same (2.9.0): the
// answer of a world we knocked on or asked (we stand in its lobby, not it in ours), a knock on ours, our group's word.
bool heard_across(uint64_t from, uint8_t type, const uint8_t* data, uint32_t size);
// Anything from a knocked world after its session failed: our knock goes again, once (2.9.0).
void knock_heard(uint64_t from);
// Tests (2.9.0, below with test_eye_guard): a test machine's searches take only the worlds of the hosts a test named,
// and none is made while none is named.
void test_worlds(std::vector<uint64_t>* found, const char* what);  // leaves the named hosts' worlds (all, off a test)
bool test_search_held(const char* what);  // a test machine with no host named: true, in the log (search nothing)
bool test_knock_refused(uint64_t from);   // a test machine: a knock from a player the test did not name

namespace {

// ---------------------------------------------------------------- wire format
// The messages, their types and the lobby keys' values are in src/shared/protocol.h (both builds).
using namespace coop::protocol;
// What this game speaks and reports: kProtocol and PREPARE_TO_COOP_VERSION, unless the hidden INI keys TestProtocol /
// TestVersion pretend otherwise (TestProtocol shows the version notices between two copies of the same build;
// TestVersion only does with kRequireSameVersion).
// Remastered speaks protocol 10 (D3): Hello and Welcome carry the game kind. A PTDE build of protocol 9 and this one
// refuse each other by the version check; the edition lobby key keeps their searches apart (steam.cpp).
uint32_t g_protocol = kProtocolCrossPlay;
std::string g_version = PREPARE_TO_COOP_VERSION;
// Dried Fingers. 1.0.0 invaders go to a world with "ptdesc_taunt" = 1 before any other, so with few players one
// such host would draw every 1.0.0 invader. Hosts from 1.1.0 on publish "ptdesc_fingers" instead, which only 1.1.0
// invaders read, and make the world kFingersWeight times as likely to be picked as one without (pick_invade_world):
// 150% more likely since 1.7.0 (65% from 1.4.0, 50% before; the invader's game decides, so an older invader still uses
// its own). While they are in effect InvasionCooldown is off (taunt, invasion_over), until the session ends and the
// rules reset.
constexpr double kFingersWeight = 2.5;
// Level matching (1.7.0): a preference, never a filter, since there are too few players for a filter. A host
// publishes the soul levels of its world's co-op players ("ptdesc_levels": "45,52,60"). An invader's pick weighs each
// world found by how close its closest player is to the invader: a player within the invader's level range (from 10%
// below the invader's soul level to 20 + 10% above it, the range the original game's Red Eye Orb used) gives the
// world the whole pull, kLevelPull times as likely as a world far from it; the pull fades with every level outside the
// range (by e^-1 every kLevelFade, at least 10% of the invader's level). Dried Fingers multiply on top of it. A world
// that publishes no levels (a host before 1.7.0) gets kLevelUnknown, between near and far. Only the worlds that can
// take an invader now are weighed (cooldown, boss fight and invader limit are passed over first), so a single world
// is still invaded as before. A group invasion (1.6.0) uses its highest soul level, so a strong player cannot bring
// low-level friends to reach low-level worlds.
constexpr double kLevelPull = 8.0;
constexpr double kLevelUnknown = 2.5;
constexpr double kLevelFade = 10.0;

// kBulletAim: one of the sender's aimed bullets (aimsync::Aim; protocol.h kAimBytes).
#pragma pack(push, 1)
struct BulletAimMsg {
    Header h;
    aimsync::Aim aim;
};
#pragma pack(pop)
static_assert(sizeof(aimsync::Aim) == kAimBytes, "aimsync::Aim is part of the wire format");
static_assert(sizeof(BulletAimMsg) == sizeof(Header) + kAimBytes, "BulletAimMsg");
static_assert(itemshare::kEntryBytes == kItemEntryBytes, "ItemDropMsg carries the item manager's entry");
static_assert(sizeof(world::BonfirePoints) == kBonfirePointsBytes, "kBonfires carries world::BonfirePoints");
constexpr double kVagrantShowResend = 3.0;
constexpr double kLizardsResend = 10.0;
uint64_t map_leader(uint32_t map);  // below
// Where PlayerGameData keeps InfoMore7's attributes (the same in our own record and in the others' records).
// Remastered: each 8 further than PTDE's {0x38 .. 0x88} (soul level +0x90 verified, GetLocalPlayerSoulLv 0x2E0360;
// the rest likely, the same +8 shift as souls and humanity).
constexpr uint32_t kAttrOffsets[9] = {0x40, 0x48, 0x50, 0x58, 0x60, 0x68, 0x70, 0x88, 0x90};
const char* const kAttrNames[9] = {"vitality", "attunement", "endurance", "strength", "dexterity",
                                   "intelligence", "faith", "resistance", "soul level"};

// ---------------------------------------------------------------- messages (Remastered Seamless Co-op's)
std::wstring fmt(const wchar_t* pattern, const std::wstring& arg) {
    std::wstring s(pattern);
    const size_t at = s.find(L"{}");
    if (at != std::wstring::npos) s.replace(at, 2, arg);
    return s;
}
// 2.9.0, the user (2026-12-03): "a small indicator in their message ... which indicates which edition they are
// playing". An arriving player's game goes behind their name in the lines that tell of an arrival ("Zofrea2
// [Remastered] has joined!"), and the world's behind the first sentence of our own arrival's line ("Joined another
// world! [PTDE]"). Shown always, never translated; no tag while the game is not known (edition_tag). importance()
// reads a line without it.
constexpr const wchar_t* kTagPtde = L" [PTDE]";
constexpr const wchar_t* kTagRemastered = L" [Remastered]";
constexpr uint8_t kGameUnknown = 0xFF;  // PeerInfo.game before their hello or Info
constexpr const wchar_t* kMsgJoined = L"{} has joined!";
constexpr const wchar_t* kMsgInvaded = L"Evil spirit {} has invaded!";
// A group invasion (1.6.0) is coming in: its first player's knock was let in (1.7.0, kGroupComing).
constexpr const wchar_t* kMsgGroupComing = L"Beware! A band of {} evil spirits is breaking into this world!";
// An invader's Death Knell view is on us (1.7.0, kKnellSpy; at most once every kKnellSpyEvery).
constexpr const wchar_t* kMsgKnellSpied = L"Your Death Knell tolls uneasily... an invader is spying on you!";
// An invader among other invaders, who can harm each other (2.8.0, friendly_fire_tick).
constexpr const wchar_t* kMsgFellowInvader =
    L"Another evil spirit is in this world. Mind your blows: you can harm each other";
constexpr const wchar_t* kMsgFellowInvaders =
    L"{} other evil spirits are in this world. Mind your blows: you can harm each other";
constexpr const wchar_t* kMsgLeft = L"{} has left";
constexpr const wchar_t* kMsgInvaderLeft = L"Evil spirit {} has left";
constexpr const wchar_t* kMsgLost = L"{} lost the connection";
constexpr const wchar_t* kMsgInvaderLost = L"Evil spirit {} lost the connection";
constexpr const wchar_t* kMsgHostLost = L"Lost the connection to the host. Returning to your world...";
constexpr const wchar_t* kMsgRulesNone = L"World rules: allies cannot harm each other";
constexpr const wchar_t* kMsgRulesHostile = L"World rules: allies can harm each other";
constexpr const wchar_t* kMsgRulesTeams = L"World rules: the host against the guests";
constexpr const wchar_t* kMsgRulesFreeForAll = L"World rules: free for all";
constexpr const wchar_t* kMsgRulesNeedsNew = L"Free for all needs every player on 1.4.0 or newer";
constexpr const wchar_t* kMsgTaunt = L"Invaders are taunted into this world";
constexpr const wchar_t* kMsgTauntOff = L"Invaders are no longer taunted into this world";
constexpr const wchar_t* kMsgCursed = L"This world is cursed";
constexpr const wchar_t* kMsgCurseLifted = L"The curse on this world is lifted";
constexpr const wchar_t* kMsgCurseFaded = L"The curse on this world has faded";  // a curse of a previous game
constexpr const wchar_t* kMsgDied = L"{} has died";
constexpr const wchar_t* kMsgInvaderDied = L"Evil spirit {} has died";
constexpr const wchar_t* kMsgGuestStart = L"Joining another world as a guest...";
constexpr const wchar_t* kMsgGuestMission = L"Joined another world!";
constexpr const wchar_t* kMsgHostWarpOut = L"The power of the homeward bone consumes you...";
constexpr const wchar_t* kMsgDarksignOut = L"The Darksign consumes your souls and humanity...";
constexpr const wchar_t* kMsgMiracleOut = L"The power of Homeward consumes you...";
constexpr const wchar_t* kMsgBoneBy = L"{}'s Homeward Bone: its power consumes you...";
constexpr const wchar_t* kMsgDarksignBy = L"{}'s Darksign consumes your souls and humanity...";
constexpr const wchar_t* kMsgMiracleBy = L"{}'s Homeward consumes you...";
constexpr const wchar_t* kMsgHomewardHostMenu = L"{} wants to go home: close the menu to take everyone";
constexpr const wchar_t* kMsgNoBone = L"Everyone needs a Homeward Bone: {} has none";
constexpr const wchar_t* kMsgNoBoneAnyone = L"Everyone needs a Homeward Bone";
constexpr const wchar_t* kMsgDarksignInvader = L"The Darksign was used in this world. Returning to your world...";
constexpr const wchar_t* kMsgDarksignSends = L"The Darksign sends the invader away";
constexpr const wchar_t* kMsgBreakInStart = L"Invading another world as an evil spirit";
constexpr const wchar_t* kMsgBreakInMission = L"Invaded another world! Defeat {} players";
constexpr const wchar_t* kMsgBreakInSuccess = L"Invasion success! Returning to your world";
constexpr const wchar_t* kMsgBreakInFailed = L"Invasion failed... Returning to your world";
constexpr const wchar_t* kMsgRewardInvader = L"Invasion reward: {}";
constexpr const wchar_t* kMsgRewardTeam = L"The invader is defeated. Reward: {}";
constexpr const wchar_t* kMsgRewardTeamMany = L"The invaders are defeated. Reward: {}";
constexpr const wchar_t* kMsgRewardForest = L"The forest is defended: your standing with Alvina rises";
constexpr const wchar_t* kMsgRewardBoss = L"Jolly co-operation! Reward: {}";
constexpr const wchar_t* kMsgRewardLater = L"Reward (now that there is room): {}";
constexpr const wchar_t* kMsgCurseBy = L"{} has cursed this world with the Eye of Death";
constexpr const wchar_t* kMsgCurseFar = L"A Gravelord Servant has cursed your world";
constexpr const wchar_t* kMsgCurseIndicted =
    L"Indicted by {}: your world is cursed and must stay open to invaders for {} minutes";
// Home after an indictment, when our world opens (shown three times, 4 s apart: flash).
constexpr const wchar_t* kMsgIndictedHome =
    L"You were indicted: your world is cursed and open to invaders for another {}";
constexpr const wchar_t* kMsgCurseLasts = L"Black phantoms walk it for {} minutes";
constexpr const wchar_t* kMsgCursePassed = L"The curse on your world has passed";
constexpr const wchar_t* kMsgCurseOff = L"This world takes no curses";
constexpr const wchar_t* kMsgEyeSeeks = L"The Eye of Death seeks out other worlds...";
constexpr const wchar_t* kMsgEyeNone = L"The Eye of Death found no world to curse";
constexpr const wchar_t* kMsgEyeCursed = L"The Eye of Death has cursed {} world(s)";
constexpr const wchar_t* kMsgEyeBusy = L"The Eye of Death is still seeking";
constexpr const wchar_t* kMsgGravelordFound = L"The Gravelord Servant who cursed you is found";
constexpr const wchar_t* kMsgGravelordSlain = L"The Gravelord Servant is defeated";
constexpr const wchar_t* kMsgBladeSearch = L"Seeking a world under invasion...";
constexpr const wchar_t* kMsgForestCalled = L"A trespasser is in the forest: summoned as a Forest Hunter";
constexpr const wchar_t* kMsgBladeNone = L"No world calls for a blade of the Darkmoon";
constexpr const wchar_t* kMsgBladeCalled = L"A world under invasion calls for a blade of the Darkmoon";
constexpr const wchar_t* kMsgBladeMission = L"Summoned as a blade of the Darkmoon! Defeat the invader";
constexpr const wchar_t* kMsgBladeDone = L"No invader is left. Returning to your world";
constexpr const wchar_t* kMsgBladeFell = L"You fell in another's defense. Returning to your world";
constexpr const wchar_t* kMsgBladeCame = L"{}, a blade of the Darkmoon, has come to your aid";
constexpr const wchar_t* kMsgPullForest = L"Trespassers walk the Darkroot Garden";
constexpr const wchar_t* kMsgPullSin = L"The Darkmoon hunts the guilty";
// 2.8.0 after the first review: the covenants' consequences and arrivals.
constexpr const wchar_t* kMsgBladeHunts = L"{}, a blade of the Darkmoon, has come to hunt you";
constexpr const wchar_t* kMsgForestInvaded = L"Forest Hunter {} has invaded: you trespass in the Darkroot Garden!";
constexpr const wchar_t* kMsgForestMission = L"Summoned as a Forest Hunter! Defeat {} trespassers";
constexpr const wchar_t* kMsgVengeance = L"{}, whose world your Eye of Death cursed, has invaded for vengeance!";
constexpr const wchar_t* kMsgCurseFarHost = L"A Gravelord Servant has cursed this world with the Eye of Death";
constexpr const wchar_t* kMsgEyeNeedsOpen = L"Your world must be open to use the Eye of Death";
constexpr const wchar_t* kMsgEyeMarked = L"The Eye of Death marks you: your world stays open to invaders for {} minutes";
constexpr const wchar_t* kMsgStaysOpen = L"Your world must stay open to invaders for another {}";
constexpr const wchar_t* kMsgForcedOpenNow = L"Your world is open to invaders: it must stay open for another {}";
constexpr const wchar_t* kMsgForcedOver = L"Your world may be closed again";
constexpr const wchar_t* kMsgForcedWaits = L"Your world must still stay open for {}: that time waits until you are back";
constexpr const wchar_t* kMsgPenaltyServed = L"The invaders have done what they came for: your world is free again";
constexpr const wchar_t* kMsgCurseHolds = L"The curse laid on your world by another holds for another {}";
constexpr const wchar_t* kMsgCurseRemains = L"The curse laid on your world still holds: {} left";
constexpr const wchar_t* kMsgHostTimeout = L"Failed to create session";
constexpr const wchar_t* kMsgJoinTimeout = L"Failed to find session";
constexpr const wchar_t* kMsgBreakInTimeout = L"Failed to find session to invade";
constexpr const wchar_t* kMsgConnectTimeout = L"Failed to connect";
constexpr const wchar_t* kMsgNoOne = L"No sessions found";
// 2.9.0: kEditionMix, from a host whose world holds a PTDE game of 2.8.0 or older.
constexpr const wchar_t* kMsgEditionMix =
    L"A player in that world needs Prepare to Co-op 2.9.0 to play with your edition";
// 2.9.0: kCrossPlayOff, with our CrossPlay off (a player of the other edition is in that world) or on (a player there
// turned theirs off).
constexpr const wchar_t* kMsgCrossPlayOffOurs =
    L"A Prepare to Die Edition player is in that world, and your CrossPlay is off";
constexpr const wchar_t* kMsgCrossPlayOffTheirs =
    L"A player in that world has CrossPlay off, so they can't play with your edition";
constexpr const wchar_t* kMsgBossFight = L"That world is in a boss fight. Try again when it is over";
constexpr const wchar_t* kMsgCooldown = L"That world was invaded recently. Invaders can enter again in {}";
constexpr const wchar_t* kMsgWorldFull = L"That world is full";
constexpr const wchar_t* kMsgWorldBusy = L"That world's host is loading or has fallen. Try again in a moment";
constexpr const wchar_t* kMsgNoInvaders = L"That world takes no invaders right now";
constexpr const wchar_t* kMsgNoWorldInvade = L"No world can take an invader right now: {}";
constexpr const wchar_t* kMsgNoWorldJoin = L"No world can take you right now: {}";
constexpr const wchar_t* kMsgNextOpens = L"The next one takes invaders again in {}";
constexpr const wchar_t* kMsgJoinRetry = L"The connection fell through. Trying again...";
constexpr const wchar_t* kMsgTryAnother = L"Trying another world...";
constexpr const wchar_t* kMsgReturnHome = L"Returning to your world...";
constexpr const wchar_t* kMsgHostClosed = L"The host closed their world. Returning to your world...";
constexpr const wchar_t* kMsgWorldClosed = L"Your world is closed. Guests return to their worlds";
constexpr const wchar_t* kMsgWorldOpen = L"Your world is open";
constexpr const wchar_t* kMsgTeamRespawn = L"Waiting for the other players...";  // a team wipe (1.1.0)
constexpr const wchar_t* kMsgMateBossFight = L"{} is fighting a boss: no resting or travel until it is decided";
constexpr const wchar_t* kMsgTravelAsked = L"{} is taking everyone to a bonfire";
constexpr const wchar_t* kMsgTravelHostMenu = L"{} wants to travel: close the menu to take everyone";
constexpr const wchar_t* kMsgTravelFollowMenu = L"The others are travelling: close the menu to follow";
constexpr const wchar_t* kMsgTravelFollowSit = L"The others are travelling: leave the bonfire to follow";
constexpr const wchar_t* kMsgTravelWaiting = L"Waiting for {} to close the menu...";
constexpr const wchar_t* kMsgTravelNoVessel = L"The host's world has no Lordvessel yet: no travel";
constexpr const wchar_t* kMsgTravelNotThere = L"The host has not rested at that bonfire yet";
constexpr const wchar_t* kMsgTravelBusy = L"The host cannot travel right now";
constexpr const wchar_t* kMsgTripBusy = L"No travel right now";
constexpr const wchar_t* kMsgTravelTimedOut = L"The host did not close the menu: no travel";
constexpr const wchar_t* kMsgTravelOld = L"The host's game cannot travel for guests (Prepare to Co-op 1.2.0 can)";
constexpr const wchar_t* kMsgKeysLent = L"Key items the host also holds are with you in this world";
constexpr const wchar_t* kMsgFellJoining = L"You fell before reaching the other world: the join is called off";
// 1.6.0, group invasions.
constexpr const wchar_t* kMsgGroupSearch = L"Looking for a world your group of {} can invade...";
constexpr const wchar_t* kMsgGroupSearchSolo = L"Looking for a world to invade. Your world stays open";
constexpr const wchar_t* kMsgGroupSearchMate = L"{} is looking for a world to invade with everyone";
constexpr const wchar_t* kMsgGroupNoneMate = L"{} found no world your group can invade";
constexpr const wchar_t* kMsgGroupNone = L"No world can take your group right now";
constexpr const wchar_t* kMsgGroupNoneWhy = L"No world can take your group right now: {}";
constexpr const wchar_t* kMsgGroupNoneSolo = L"No world can take an invader right now";
constexpr const wchar_t* kMsgGroupNoneSoloWhy = L"No world can take an invader right now: {}";
constexpr const wchar_t* kMsgGroupCalledOff = L"The search for a world to invade is called off";
constexpr const wchar_t* kMsgGroupNotNow = L"You cannot invade from your world right now";
constexpr const wchar_t* kMsgGroupInvader = L"Not while an invader is in your world";
constexpr const wchar_t* kMsgGroupBoss = L"Not during a boss fight";
constexpr const wchar_t* kMsgGroupTravel = L"Not while the party travels";
constexpr const wchar_t* kMsgGroupFallen = L"Not while you are fallen";
constexpr const wchar_t* kMsgGroupOld = L"{} needs Prepare to Co-op 1.6.0 to invade together";
constexpr const wchar_t* kMsgGroupWait = L"Wait until {} stands in your world";
constexpr const wchar_t* kMsgGroupTooMany = L"A group invasion takes up to eight players (yours has {})";
constexpr const wchar_t* kMsgGroupGoLeader = L"Your group invades another world. Your world closes for now";
constexpr const wchar_t* kMsgGroupGoSolo = L"Invading another world. Your world closes for now";
constexpr const wchar_t* kMsgGroupGoMember = L"Your group invades another world. Going home first...";
constexpr const wchar_t* kMsgGroupJoining = L"Joining your group's invasion...";
constexpr const wchar_t* kMsgGroupOff = L"Your group's invasion is called off";
constexpr const wchar_t* kMsgGroupBack = L"Your world is open again: your group is coming back";
constexpr const wchar_t* kMsgGroupBackSolo = L"Your world is open again";
constexpr const wchar_t* kMsgGroupWaiting = L"Waiting for {} to open their world again...";
constexpr const wchar_t* kMsgGroupReturning = L"Returning to {}'s world...";
constexpr const wchar_t* kMsgGroupNotBack = L"{} did not open their world again";
constexpr const wchar_t* kMsgGroupGathering = L"Your group is still on its way back";
constexpr const wchar_t* kMsgGroupIncoming = L"Not while invaders are on their way to your world";
constexpr const wchar_t* kMsgGroupOffInvader = L"An invader came into your world: the search is called off";
constexpr const wchar_t* kMsgGroupOffIncoming = L"Invaders are on their way to your world: the search is called off";

// ---------------------------------------------------------------- state
enum class Role { None, Host, Guest };
enum class Step {
    Idle,
    HostLobby,     // creating our lobby
    Hosting,
    Closing,       // host: disbanding; the guests leave, then the game session ends
    Searching,     // guest: looking for a lobby
    LobbyJoin,     // guest: entering the host's lobby
    Hello,         // guest: waiting for the host's invitation
    Joining,       // guest: game session join in progress
    Loading,       // guest: reloading into the host's world
    InWorld,       // guest: in the host's world
    GoingHome,     // guest: warping home after leaving
};

struct Pending {
    uint64_t from = 0;
    bool invade = false;
    double since = 0;
    bool knows_refusals = false;  // 1.3.0 or later (kRefusalsVersion): an invader is told kBossFight and kCooldown
    int max_players = 4;          // what the joiner's game can hold (HelloMore)
    bool protector = false;       // 2.8.0: a blade of the Darkmoon (HelloMore.protector)
    bool forest = false;          // 2.8.0: a Forest Hunter's summon (HelloMore.forest)
    bool arrival = false;         // after 2.8.0: can be stood at our bonfire (HelloMore.arrival, kArrivalBonfire)
};

struct RestPoint {
    bool valid = false;
    int bonfire = -1;
    int map = -1;
    game::Vec3 pos{};
    float angle = 0;
};

Config g_cfg;
Role g_role = Role::None;
Step g_step = Step::Idle;
bool g_invade = false;
// 2.8.0, blades of the Darkmoon: we search for, join or stand in a world under invasion as its protector (a co-op
// guest without the password, for as long as an invader is there).
bool g_protect = false;
bool g_protect_quiet = false;     // the search began by itself (DarkmoonSummons): nothing is said when none calls
double g_protect_next = 0;        // when the next search of that kind may begin
double g_protect_peace = 0;       // since when no invader has been in the world we protect (0: one is there)
bool g_protect_met = false;       // an invader was there while we were
bool g_protect_fell = false;      // we fell there: home once we stand again
// 2.8.0, the Cat Covenant Ring: a Forest Hunter's summon is an invasion that only takes a world whose host is in
// the Darkroot Garden, begun by itself; nothing is said or shown until one is found.
bool g_forest = false;
bool g_forest_quiet = false;
double g_forest_next = 0;           // when the next search of that kind may begin
std::string g_forest_map = "0C00";  // the host's map that calls (m12_00; diagnostics can change it)
std::string g_forest_host;          // diagnostics: only a world whose host's name holds this
int g_test_invader = 0;           // diagnostics: the host counts this many invaders that are not there (fakeinvader N)
std::string g_test_target;        // diagnostics: our next invasion or join: only a world whose host's name holds this
// A test machine's search that test_search_held keeps from being made (no orb or eye is used up).
constexpr const wchar_t* kMsgTestNoHosts = L"A test machine: no test host is named (testhosts HOST), so no world is "
                                           L"searched";
uint64_t g_lobby = 0;
uint64_t g_host = 0;
std::string g_key;
double g_step_since = 0;
double g_last_create = -100;
double g_last_state = 0;
double g_last_info = 0;
// Our death and the event animation we hold, as our last report said: a change of either goes out at once, and once
// more a moment later in case that one is lost, not with the next report of the second (1.5.0; see kPeerAliveFor).
bool g_info_dead = false;
int g_info_event = 0;
int g_info_floor_map = -1;  // our floor as our last report gave it (a change goes out within kFloorReportGap)
int g_info_floor_index = -1;
constexpr double kFloorReportGap = 0.25;
double g_info_again_at = 0;
double g_last_ping = 0;
int g_hello_tries = 0;
int g_search_waves = 0;
int g_search_gen = 0;
// Guest: the other worlds the search found, tried in turn when the one picked cannot take us (try_next_world).
std::vector<uint64_t> g_worlds;
int g_world_tries = 0;   // worlds tried for this search
int g_join_gen = 0;      // the current lobby join (an answer for an earlier one is stale)
bool g_last_busy = false;  // the host's last answer was "busy"
// Guest: why the worlds of this search could not take us (their answers, and the worlds an invader's search passed
// over for InvasionCooldown), for the line shown when none could (finish_search).
struct Refusals {
    int cooldown = 0, boss = 0, full = 0, busy = 0, refused = 0;
    int quiet = 0;  // a group's ask that had no answer in kGroupAskWait (not "loading or fallen": they never said)
    int older = 0, newer = 0;  // worlds of another version in the search's list (an older or a newer protocol)
    double open_at = 0;  // the soonest a world on cooldown takes invaders again (now())
};
Refusals g_refusals;
// Guest: this world's join has had its one retry (retry_join).
bool g_join_retried = false;
// Join timings (1.6.0, the user's: every wait of the mod's own between a search or a knock and the arrival is about a
// quarter of what it was, for guests and invaders alike). What the game's own join takes (its steps and its load) is
// the game's. A busy host is asked four times as often, with as much patience in all when there is no other world.
constexpr double kSearchRetryAfter = 2.0;  // a lobby list that has not come is asked for again (was 8 s)
constexpr double kSearchGiveUp = 5.0;      // no lobby list at all (was 20 s)
constexpr double kLobbyJoinGiveUp = 5.0;   // a world's lobby that does not let us in: the next world (was 20 s)
constexpr double kHelloWait = 5.0;         // a knock with no answer is sent again (was 20 s)
constexpr double kBusyRetry = 0.75;        // a host that answered busy is asked again (was 3 s)
constexpr double kJoiningGiveUp = 12.0;    // the game's join that never gets under way (was 40 s)
constexpr double kLoadingGrace = 1.5;      // the game's session gone this long into the load: the join ended (was 5 s)
constexpr double kInvaderHomeWait = 2.5;   // the game's own trip home for a finished invader, before ours (was 10 s)
constexpr double kPendingBusy = 5.0;       // host: a knock waiting for our game's session is answered busy (was 20 s)
bool g_join_seen = false;  // the game's session left state 0 since our join was handed to it (Step::Joining)
double g_join_leave_seen = 0;  // Step::Loading: since when the game has been leaving our join at home (0 not)
std::vector<Pending> g_pending;
std::vector<PeerInfo> g_peers;
// Host: the players it let in (a Welcome with kOk). Steam passes on packets from anyone in the lobby, so the host
// takes world changes only from these. Kept apart from g_peers, which also holds players not let in.
std::vector<uint64_t> g_admitted;
// Host: the players whose hello said their CrossPlay is off (HelloMore2.cross_off, 2.9.0). Such a player and one of
// the other edition are never let into our world together (host_answer, kCrossPlayOff).
std::set<uint64_t> g_cross_off;
// Host: each co-op guest's own NPC phantoms (their kNpcSummons), until they leave.
std::map<uint64_t, std::vector<summons::Phantom>> g_guest_npcs;
// Host: InvasionCooldown. The invaders that arrived in our world (kArrived) until they leave it; the end of an
// invasion, whichever way the invader goes (set_admitted), closes the world to invaders until g_invade_open_at. It
// outlives the session: a host who closes the world and opens it again is still on cooldown.
std::vector<uint64_t> g_invaders_in;
double g_invade_open_at = 0;
// Host: the fights of our world for the usage census (2.9.0, "ptdesc_fights"), since it opened (finish sets them
// back): invaders that arrived (each once, as it joins g_invaders_in), invaders that fell in it (kDead, not the
// outcome-only kLostLater), and our team's defeats (fights_tick). g_fights_down: this defeat is counted.
int g_fights_arrived = 0;
int g_fights_fallen = 0;
int g_fights_lost = 0;
bool g_fights_down = false;
// A player whose connection went quiet is dropped (nothing heard for kLostQuiet s after Steam reported the link
// lost, or for kLostSilent s in any case): the host tells the others and stops sending to them; a guest goes
// home. Nothing is counted while this game itself was not running (a machine asleep, a long stall).
constexpr double kLostQuiet = 10.0;
constexpr double kLostSilent = 60.0;
std::map<uint64_t, double> g_p2p_failed;  // when Steam last reported the link to a player lost
std::vector<uint64_t> g_lost;             // host: dropped players, until they ask to join again (kDropped)
double g_host_heard = 0;                  // guest: the last message from the host (not counting kPong)
double g_quiet_grace_until = 0;           // no drops before this (we were not running)
int g_ping_ms = -1;  // guest: our own round trip to the host (what our Info reports)
// Our round trips. Every kPingEvery s each player times each other player of the session (kPing, answered by kPong
// with the ping's number, which every version sends back as it came), and their floating health bar shows the newest.
// Until 1.4.0 a guest timed its host alone, every 2 s with one ping in flight, and every other bar showed that
// player's own ping to their host from its Info, sent once a second: a figure 2 to 3 s old on the host's screen, and
// between two guests not the round trip between them at all (each game sends its player's updates to every other).
constexpr double kPingEvery = 0.25;
struct PingOut {
    uint32_t seq = 0;
    uint64_t to = 0;
    int64_t qpc = 0;
};
constexpr uint32_t kPingSlots = 128;  // 7 other players at 4 a second: an answer up to 4.5 s late still matches
PingOut g_pings[kPingSlots];
uint32_t g_ping_seq = 0;
std::vector<std::pair<int, bool>> g_flag_queue;
int g_host_coop_players = 1;
RestPoint g_rest;
// Host: a Homeward Bone or the Darksign used (seconds, 0 none), its trip still to go (host_tick). It holds the
// travel slot from the use on (start_homeward).
double g_homeward_at = 0;
HomewardKind g_homeward_kind = kHomeBone;
uint64_t g_homeward_bumped = 0;  // the guest whose waiting travel it replaced (answered if the trip cannot go)
uint64_t g_homeward_by = 0;      // the co-op guest who used it (kHomewardAsk), 0 ourselves
double g_homeward_told = 0;      // when our menu holding up that guest's trip was last pointed out (0 not yet)
bool g_host_homeward = false;    // guest: the host takes our Homeward Bones, Darksign and miracle (StateMore4)
bool g_host_vicinity = false;    // guest: the host's VicinityScaling is on for its session (StateMore6)
bool host_vicinity();
double g_homeward_asked = 0;     // guest: when our Homeward ask went to the host's game (0: none open; homeward_asked)
bool g_homeward_waits = false;   // guest: the host's game said that ask waits for its menu (kTravelWaiting)
// Guest: the host's Homeward Bone, warp to this bonfire at g_follow_at.
int g_follow_bonfire = -1;
double g_follow_at = 0;
// Guest: the host's Homeward Bone came while we were loading (no character to take ours from): taken once we stand.
bool g_bone_owed = false;
int g_host_net_rate = 0;  // guest: the host's NetworkTickRate (StateMore), 0 not heard
bool g_host_seal_fogs = false;  // guest: the host's SealBossFogsDuringInvasions (StateMore)
bool g_host_scaling = false;    // guest: the host's scaling is in use (world::set_host_scaling)
// A cutscene is taking us into another map (rules, Play Cutscene and Warp Player): announced once we are there.
int g_cut_map = -1;
int g_cut_point = -1;
int g_cut_from = -1;
double g_cut_at = 0;
double g_cut_arrived_at = 0;  // when we were first seen there (the event sets its respawn point a moment later)
// Our own copy of such a cutscene could not take us (rules::take_failed_cutscene): we go when it is over.
int g_cut_own_map = -1;
int g_cut_own_point = -1;
double g_cut_own_at = 0;
// The respawn bonfire the other player reported on arriving there (kCutFollow), for our own way there.
int g_cut_hint_map = -1;
int g_cut_hint_bonfire = -1;
// Another player's cutscene took them into this map: we follow them there.
int g_cut_follow_map = -1;
int g_cut_follow_point = -1;
int g_cut_follow_bonfire = -1;
double g_cut_follow_at = 0;
// When a cutscene of ours was last loading or playing. Its end moves us into its map in place (0xEE21F0 ->
// 0xDE36E0: the crow lands, the player runs a few steps, no loading screen; then the event's "In Firelink..." tip),
// which need not be the same frame. The guest set off the crow and skipped first; the host skipped later, and the
// follow warp went the frame the host's cutscene ended: a loading screen to Firelink's bonfire, no landing, no tip,
// the rest of the crow's event cut off. Afterwards the host's talk with the Crestfallen Warrior turned no page by
// itself (the voice never reported its end, 0x6D13F0) until the host pressed on, while the guest's game, moved by
// the cutscene, played the same talk normally (2026-10-29); the cut-short ending is the one difference found. A
// cutscene of ours into the map now has kCutMoveGrace after its end to move us; the warp is only for one that never
// does (the 2026-10-13 crow, whose arrival point was not loaded in the host's game).
double g_cut_busy_at = 0;
bool g_cut_end_told = false;  // the end of our cutscene was logged for this follow
constexpr double kCutMoveGrace = 20.0;
// Where an invader stood when its invasion was accepted, and where a group invasion's guest stood in its host's world
// when the group went (1.9.0): the way back puts them there instead of at a bonfire, as the game's own summons go back
// to their sign, so invading does not cost the progress through an area (the user's design). Only a spot on a floor,
// alive, out of a load; otherwise the bonfire, as before.
struct Stand {
    bool valid = false;
    int map = -1;  // area << 24 | block << 16
    game::Vec3 pos{};
    float angle = 0;
    bool armed = false;     // the way home's load is aimed here (logged once)
    int loads_at = 0;       // rules::placements() when the way home began
    double trip_at = 0;     // when it began
    bool second = false;    // one more load was made to get here
    double second_at = 0;
};
// The game takes a finished invader out of the session a moment before its own load home starts, and the world counts
// as ours again at once: the way home waits for a load to reach its placement, up to this long without one. One more
// load made before that one (open48) ran on top of the game's own and sent both players to the title screen.
constexpr double kHomeLoadWait = 8.0;
Stand g_home_stand;   // ours, in our own world: an invader's
Stand g_group_stand;  // in the group's host's world (g_group.leader): a guest of a group invasion's
bool take_stand(Stand* s, const char* what);
void arm_home_stand(const char* why);
// Guest bookkeeping.
int g_home_bonfire = -1;
int g_guest_bonfire = -1;  // respawn id while we are a guest (-1 none)
bool g_home_warp_sent = true;  // GoingHome: the warp home was requested (or the game makes its own)
int g_home_map = -1;
int g_host_map = -1;
int g_host_bonfire = -1;
// Guest: the host's world rules as last seen in the world (-1 not yet), to tell the player when they change.
int g_seen_rules = -1;
int g_seen_infection = -1;
int g_seen_taunt = -1;
// The Cursed Pendant. Our own world's curse is kept in memory only, so nothing new is written to the save: it lasts
// until the pendant lifts it, the game is closed or another character is loaded, through any number of sessions,
// offline or hosting. g_host_curse is the curse of the world we visit as a guest or invader (the host's rules).
bool g_own_curse = false;
std::wstring g_curse_owner;  // the character whose world we last stood in at home
bool g_host_curse = false;
bool g_callbacks_set = false;
// A Black Separation Crystal was used (1 guest, 2 host); handled on the next tick, outside the player's update.
int g_separation = 0;
bool g_anim_log = false;  // animation sync diagnostic lines in the log (session only)
// Which player each other character in our world belongs to (kept while both exist, see update_remote_players).
std::map<uintptr_t, uint64_t> g_chr_peer;
// When the states of the enemies we move go out again (netrate::resend_enemy_states), 0 none due: a second after
// another player's character is new here (they are back in the world after their load, or joined).
double g_resend_states_at = 0;
// D81: the map index each other player's character stands in here (its floor's block), by player; a change of it is
// their arrival there (netrate::resend_block_states). The same of their own game's map (Info.map), and the map index
// last taken as their arrival (either sign's).
std::map<uint64_t, int> g_peer_block;
std::map<uint64_t, int> g_peer_map;
std::map<uint64_t, int> g_peer_arrived;
// The session member record's name (the Steam name, cut to 16 characters) of each player whose character is matched
// above: what the game writes on their floating health bar (nameplate_for), whatever Steam tells us of the name.
std::vector<std::pair<std::wstring, uint64_t>> g_member_names;
// Key items of a co-op guest in the host's world. Every load in another player's world empties the key array the
// inventory uses there (MoveMapStep 0xEFC6C3 -> 0x51C520 with clear 1), so a guest arrives without keys, and a death
// or a travel there takes the keys gained in that world as well. Keys gained there are written into the own world's
// array too (items::keep_key_for_home) and are put back after such a load. A guest also carries the keys of their
// own that the host's world has (kHostWorld): a guest who had the Big Pilgrim's Key at home got no second one when
// the Asylum Demon fell in a world without it (their own lot flag was taken), while the host got theirs
// (2026-10-19 test). Keys gained there that are gone after the trip home are given back.
std::vector<int32_t> g_keys_arrival;  // held when we arrived in the host's world
std::vector<int32_t> g_keys_seen;     // as last logged there
std::vector<int32_t> g_keys_gained;   // gained in the host's world this visit (put back after a load there)
// The Crimson Blossom is a key item (goodsType 1), so the key poll took a guest's Blossom for a key gained in the
// host's world: it was written into the own world's array for home and listed for the give-back there (2026-10-29,
// "gained here: 2012 2011 389007"); the 3 s wither at home took it away again, after it had been seen. No co-op item
// is a key of a world. A guest's Blossoms wither on the first frame home; the host's when it closes the world.
bool world_key(int32_t id) { return id < items::kFirst || id > items::kLast; }
bool g_blossoms_home = false;  // a guest going home: the Blossoms wither on the first frame there
std::vector<int32_t> g_keys_lent;     // ours that the host's world has too, carried there (not gained)
std::vector<int32_t> g_keys_carried;  // gained there and held when we left
double g_keys_polled = 0;
double g_keys_home_at = 0;            // when we were first home again with keys to check (0 not yet)
bool g_keys_lent_told = false;        // the player was told once this visit that keys came along
// A guest: what the host's world has (kHostWorld), from a 1.2.0 host.
bool g_host_world_known = false;
std::vector<int32_t> g_host_keys;
// Host: what our world has, as last sent to the guests (kHostWorld), and when it was last checked.
std::vector<uint8_t> g_world_sent;
double g_world_polled = 0;
// Bonfire travel (kTravel). Host: a guest's travel waiting for our menu to close (bonfire -1 none). Guest: our
// warp asked the host (0 not asked, cleared by the answer or the host's travel); the host's travel waits for our
// menu to close (-1 none).
constexpr double kTravelWait = 5.0;   // a guest's request without any answer: the host's game cannot do it
constexpr double kTravelMenu = 60.0;  // the host keeps a guest's travel this long while its menu stays open
constexpr double kTravelNag = 8.0;    // how often a menu that holds up a travel is pointed out
constexpr double kTravelGap = 5.0;    // host: after a trip starts, no other for this long (its load begins frames later)
uint64_t g_travel_from = 0;
double g_travel_started = -100;       // host: when our last trip (ours or a guest's) started
int g_travel_bonfire = -1;
bool g_travel_spot = false;
double g_travel_since = 0;
double g_travel_told = 0;
double g_travel_asked = 0;
int g_follow_travel = -1;
double g_follow_told = 0;  // a follow (travel or Homeward Bone) last pointed out the menu holding it up
// Our gait as last sent (motion sync).
int g_sent_gait = -1;
int g_sent_walk_stick = -1;
double g_last_gait = 0;
// Host, while disbanding: when it began and whether the game's own leave was asked for.
double g_close_at = 0;
bool g_close_left = false;
bool g_close_forced = false;  // a guest was still in the game session when it was ended
// We invade and the co-op team fell: the invasion is won, and our own death a moment later (both fell) is no
// defeat. Or we fell first (g_invade_lost): a wipe reported a moment later is no victory.
bool g_invade_won = false;
double g_invade_won_at = 0;  // when the co-op team's wipe won the invasion (now())
bool g_won_host_seen = false;  // the host's character was here at the victory
// After a won invasion the invader leaves this long after the victory, or as soon as the host's character (here at the
// victory) is gone, which is the host's world starting its reload. The game's own HostDead sends an invader home only
// when its script's timer runs out (21 s on 2026-11-11), and a co-op team's wipe keeps the session: the host and
// guests reload together and stood at their bonfire again 15 s after the last fall, with the invader still in their
// world and able to hit them. 8 s leaves time to take in the win before the team is back.
constexpr double kWonLeaveAfter = 8.0;
// The Indictment (2.8.0, indict.cpp): the co-op players whose Revenge Request asks whether to indict us (kRevenge),
// and when it asked. Our trip home after a won invasion waits for their answers, as the game's own invader waits for
// the Revenge Request to close (PK_Sucess_RevengeMenuWait), at most kRevengeWait after each ask: the dialog answers
// "no" by itself after 10 s.
std::map<uint64_t, double> g_revenge_asks;
constexpr double kRevengeWait = 15.0;
// Invaders who can harm each other (2.8.0, friendly_fire_tick): how many others are here, since when, and how many
// we were told of.
int g_ff_seen = -1;
double g_ff_since = 0;
int g_ff_told = 0;
bool g_invade_lost = false;
bool g_team_fell = false;  // we invade and fell while another invader stood: our outcome is the team's
// Invasion rewards (InvasionRewards): Humanity for the side that won, given once we stand in the world again, an
// invader's only back home. Kept through finish(), which comes before an invader is home. An invasion we won and the
// invaders our world repelled are kept apart (2.8.0 after the second review): one paid as the other lost its covenant
// reward (a Gravelord's Eye of Death, a Darkwraith's Humanity, a Forest Hunter's rank and lot).
constexpr int32_t kHumanity = 500;  // the Humanity item (goods)
int g_won = 0;                      // co-op players we defeated in invasions we won, still to pay
int g_won_count = 0;                // ... in how many invasions (the Gravelord's Eye of Death: one per invasion)
bool g_won_home = false;            // wait for our own world
bool g_won_forest = false;          // won with the host in the Darkroot Garden (the Forest Hunters' ground)
double g_won_at = 0;
int g_repelled = 0;                 // invaders our world repelled, still to pay
double g_repelled_at = 0;
// 2.8.0, a boss felled in a session: the Sunlight Medals are settled a little later, so the game's own (a boss
// cleared with a Warrior of Sunlight in the party pays everyone its medal lot) are counted first.
int g_medal_flag = 0;               // the boss's defeat flag (0: none waiting)
double g_medal_at = 0;
int g_medal_before = 0;             // the medals held when the boss fell
int g_medal_units = 0;              // diagnostics: a deed made up by test_deed
constexpr double kMedalWait = 8.0;
// 2.8.0, a curse another player laid on our own world (a Gravelord's Eye of Death, an indictment): until when, and
// by whom. The Cursed Pendant's own (g_own_curse) is apart and outlasts it.
double g_curse_until = 0;
std::atomic<int> g_nito_seen{0};    // Gravelord invitations that came over the game's links (netlog.cpp)
double g_nito_quiet_until = 0;      // ... and until when further ones (or a far Gravelord's knock) start no new curse
uint64_t g_curse_by = 0;            // the Gravelord Servant who laid the curse that is running (0: nobody we know)
bool g_curse_end_owed = false;      // a curse passed away from home: its disasters end once we stand there (curse_tick)
std::wstring g_curse_by_name;       // ... and their name (for the line after a reload)
// 2.8.0, what a covenant deed costs at home. A Gravelord Servant whose Eye of Death cursed a world, and an invader who
// was indicted, keep their own world open, to invaders too whatever AllowInvaders says, for kForcedOpen: it cannot be
// closed or left to join another world (a blade's summon included), and it opens again by itself (after a load, a
// restart). Invading stays open to them (the orbs, a Forest Hunter's summon; the search runs with the world open, as a
// group invasion's does): while they are away the time waits, and the world opens again once they are back. Meanwhile
// it takes invaders without the invader limit (MaxPlayers still holds) and without InvasionCooldown. Like a curse
// laid on the world, the time runs only while the character stands in their own world, and both are kept per
// character across a quit (PTDE-Coop-Curses.txt): neither ends early by playing elsewhere, by restarting, or (the
// curse) with the Cursed Pendant. Falling while invaders are in our world serves it (penalties_served): the forced
// opening ends, and so does a curse that came with an indictment.
// A curse another player lays on a world (an Eye of Death, an indictment) and the forced opening last kCurseMinutes:
// the same for every player (CurseMinutes and IndictmentCurse were settings in the 2.8.0 test builds).
constexpr int kCurseMinutes = 10;
constexpr double kForcedOpen = kCurseMinutes * 60.0;
// An indictment's curse runs apart from a Gravelord Servant's (g_curse_until, g_curse_by): the two can overlap, and
// a served forced opening ends only the indictment's (up to the second review of 2.8.0 an indictment took over a
// running Gravelord's curse, its Steam id and its end).
double g_indict_until = 0;
// When the curse laid on our world ends, whichever of the two lasts longer (0: none).
double curse_end() { return std::max(g_curse_until, g_indict_until); }
double g_forced_until = 0;
bool g_gravelording = false;  // the forced opening is our own Eye of Death's (2.8.0): drawn dark at home
bool g_dragon = false;        // our invasion is a Dragon Spirit's (the Dragon Eye, 2.8.0): drawn dark
bool g_dragon_asked = false;
double g_invader_since = 0;   // since when an invader has been in the world (0: none; the Abyssal Eye Orb's wait)
int g_test_look = -1;         // the look forced on our own character (test command "look"), -1 none
bool g_leave_to_invade = false;     // our close is the way out to an invasion: a forced opening lets it through
// The worlds our Eye of Death cursed (their hosts' Steam ids) and until when one of them invading us comes for
// vengeance (the line only).
std::map<uint64_t, double> g_cursed_by_us;
bool g_open_quiet = false;          // the next opening of our world says nothing (a covenant's summon that found none)
// A covenant's summon while our world is open with nobody in it: the world closes (leave), the search begins once it
// has, and the world opens again when we are home. 1 a Forest Hunter's summon, 2 the Blue Eye Orb, 3 a blade's summon.
int g_cov_go = 0;
double g_cov_go_at = 0;
bool g_reopen_world = false;  // our world was open before a covenant's summon: it opens again once we are home
bool g_reopen_said = false;   // ... and the summon took us to another world: the opening is said
int g_cov_probe_gen = 0;
bool g_cov_probing = false;
double g_cov_next = 0;
// The Eye of Death out of a session (2.8.0): the Gravelord's game knocks on up to kCurseWorlds worlds that take
// curses ("ptdesc_curse"), one after the other: it enters the world's lobby, sends the host a kCurse, waits for the
// host's answer (the curse's minutes) and leaves again.
struct CurseKnock {
    bool searching = false;
    bool joining = false;
    std::vector<uint64_t> worlds;  // lobbies still to knock on
    uint64_t lobby = 0;            // the one we are in
    uint64_t owner = 0;
    double since = 0;
    bool answered = false;
    int tried = 0, cursed = 0;
    // 2.9.0: the worlds we moved on from with no answer yet (owner, until when it is awaited): a host's answer can
    // come after kCurseKnockWait, while Steam still connects us (xplay21f: 5.5 s, the host cursed, the eye given
    // back), so its session stays open and the eye's outcome waits for it, up to kCurseAnswerWait after the knock.
    std::vector<std::pair<uint64_t, double>> waiting;
    bool stopped = false;          // our world closed: no more worlds are knocked on
    std::vector<uint64_t> resent;  // the worlds knocked on again once their session came back (knock_heard)
};
CurseKnock g_knock;
int g_knock_gen = 0;
constexpr size_t kCurseWorlds = 3;
constexpr double kCurseKnockWait = 5.0;    // on to the next world after this (its answer is still taken later)
constexpr double kCurseAnswerWait = 30.0;  // a knocked world that has not answered by then never will
// When the last Humanity was added to it. Several invaders of one team lose together, each death message a moment after
// the other: the host's two came 0.2 s apart and gave two rewards of one, each with its own item window and line, the
// second over the first, so the host saw "Reward: 1 Humanity" for the two (2026-11-07 14:40:43). They are given as one
// once none has come for kRewardGather.
constexpr double kRewardGather = 1.0;
bool g_invade_open = false;  // host: our lobby tells invaders' searches we take invaders (ptdesc_invade)
// An invader drinks from the Estus Flask (the game's own rule forbids it; coop.cpp allows it) with at most
// kInvaderEstus charges: more are set aside on arrival and given back once home, so an invasion costs only what
// was drunk. Kept in memory only: a crash or quit during the invasion leaves the flask at the cap until a rest.
// The game's own way home can refill the flask (an event script sending the invader home: back with 10 after an
// invasion begun with 10, cut to 5), so the set-aside charges come back only up to what the flask held on arrival,
// and a refill above that is the game's own and kept: given back on top of a refill, they made 15 Estus from a
// bonfire that gives 10 (2026-11-15 18:52, 2026-11-16 18:36).
constexpr int kInvaderEstus = 5;
constexpr int32_t kHomewardBone = 330;
// Chameleon (sorcery 3550: its bullet 2700 puts SpEffect 1500 on the caster, which enemies neither see nor hear).
constexpr int kChameleonEffect = 1500;
int g_estus_kept = 0;     // charges set aside for the trip home
int g_estus_arrival = 0;  // the charges the flask held before they were set aside
// Host: since when we have had no character (0: we have one), and whether the lobby is hidden for it.
double g_away_since = 0;
// A co-op teammate whose game has had no character this long (s) is not standing for a held death (title_tick).
constexpr double kTeammateAwayMax = 45.0;
bool g_hidden = false;
// Host: steam::reconnects() when our lobby was made, and the game's own session was lost while we hosted (see
// host_lobby_watch).
int g_lobby_reconnects = 0;
int g_game_session_last = 0;  // the game's session state at the last check
bool g_game_session_lost = false;
// We invade and are in the host's world: the other players' health bars are shown (hk_bar_type; set every tick).
uint8_t g_invader_bars = 0;

// Group invasions (1.6.0; the section "group invasions" below). Every game of a group keeps this through the sessions
// the group goes through: the host's own world, the world it invades, and the host's world again.
enum class GroupPhase {
    None,
    Searching,  // the group's host looks for a world and asks each found in turn; its world stays open
    Leaving,    // a world said yes: the host closes its world, the guests go home; then each knocks there
    Joining,    // knocking on that world, joining it, loading into it
    Invading,   // in that world, as evil spirits
    Returning,  // home after it: the host opens its world again, the others wait to hear its lobby
    Rejoining,  // the host: waits for the others in its world; a guest: joins the host's world again
};
struct Group {
    GroupPhase phase = GroupPhase::None;
    bool lead = false;             // we are the group's host
    uint64_t leader = 0;           // the group's host (ourselves when lead)
    std::wstring leader_name;
    std::vector<uint64_t> members;  // the group's players, the host first
    uint64_t target = 0;           // the lobby of the world the group invades
    uint64_t back = 0;             // a guest: the host's lobby once its world is open again (kGroupBack)
    double since = 0;              // when the phase began
    double ready_since = 0;        // home and standing since (a knock or a return waits a moment), 0 not
    bool told = false;             // this phase's line was shown
    // The host, searching.
    int gen = 0;                   // the current lobby list or lobby join (an older answer is stale)
    int waves = 0;                 // lobby lists asked for
    bool listing = false;
    double listed_at = 0;
    std::vector<uint64_t> worlds;  // found with room for us, still to ask
    int asks = 0;
    bool ask_pending = false;      // entering a world's lobby to ask, or waiting for its answer
    uint64_t asking = 0;           // the lobby we are in to ask (beside our own)
    uint64_t asking_host = 0;
    double asked_at = 0;
    Refusals refusals;             // why the worlds asked could not take us
    int older = 0;                 // worlds found that are not 1.6.0 (they keep no invader limit)
    // Gathering again (kGroupBack, kGroupHere). The host: when it last sent its kGroupBack, and when each other player
    // last said they are still out. A guest: when the host was last heard from, and when we last said we are out.
    double back_sent = 0;
    std::map<uint64_t, double> member_heard;
    double heard_at = 0;
    double beat_sent = 0;
};
Group g_group;
// Host: the places held for a group that asked (kGroupAsk) until its players come in or kGroupHoldFor passes. The
// invader limit and MaxPlayers count them, for anyone else who knocks meanwhile. A place its player has not taken
// by then is anyone's again (the user's design: 45 s); that player may still knock, as any invader does.
struct GroupHold {
    uint64_t leader = 0;
    std::vector<uint64_t> ids;
    double until = 0;
    int size = 0;            // the group's players, as asked (1.7.0: the warning's count)
    bool announced = false;  // the warning that they are coming was given (group_coming)
};
std::vector<GroupHold> g_group_holds;
constexpr double kGroupHoldFor = 45.0;
// The Death Knell's spying (1.7.0): an invader's game tells a co-op player it watches at most this often, and the
// one watched sees it at most this often.
constexpr double kKnellSpyEvery = 60.0;
// A player of the group who is not home and standing to knock this long after the group went gives up and gathers
// again with the others. Longer than the hold: a slow load still knocks, and gets in if the world has room by then.
constexpr double kGroupLeaveFor = 120.0;
// The group's host waits this long for a world's lobby and its answer before asking the next.
// An answer takes a fraction of a second, but a first packet Steam did not let through at once comes 3.4 s later
// (a session request that came before the asked host accepted us; joins show it too, 2026-11-07): 2 s missed every
// ask that came that way, and the asker's leave then closed the link before it came. Was 8 s, then 2 s, then 4 s, which
// a host whose Steam told it of the join late still missed (DarKevin, 2026-11-25: 8 of 9 asks unanswered within 4 s, one
// answered in 1.6 s; a lone knock there, sent again, always got in). Hosts of this version accept such a request the
// moment the join is told (steam.cpp); older ones still wait for Steam's second request.
constexpr double kGroupAskWait = 6.0;
// Home and standing this long before a group's player knocks or comes back (a quarter of what they were, 1.6.0).
constexpr double kGroupLeadKnockAfter = 0.15;
constexpr double kGroupKnockAfter = 0.4;
constexpr double kGroupLeadReopenAfter = 0.25;
constexpr double kGroupRejoinAfter = 0.4;
constexpr double kGroupBackResend = 0.75;  // the host's lobby to a player of the group not back yet (was 3 s)
// Gathering again after the invasion (Grok review a55ef919). The players of a group need not get home together: a
// guest whose knock failed is home at once while the host invades on, and a host whose connection dropped is home
// while the others fight on. So neither side waits for a fixed time from its own return. While out (joining, invading,
// on the way home) the host tells the others every kGroupBeat that it is (kGroupBack with lobby 0), and each other
// player not yet back in the host's world tells the host the same (kGroupHere); a guest waiting at home gives up only
// after kGroupQuietFor without a word from the host, and the host, its world open again, stops sending its lobby to a
// player not heard from for as long.
constexpr double kGroupBeat = 5.0;
constexpr double kGroupQuietFor = 90.0;
constexpr const char* kGroupVersion = "1.6.0";
// The first Prepare to Co-op that plays across the editions: a PTDE game of it or newer speaks kProtocolCrossPlay with
// a Remastered host (kHello).
constexpr const char* kCrossPlayVersion = "2.9.0";

double now() { return GetTickCount64() / 1000.0; }

// ---------------------------------------------------------------- the Bloody Mary (1.5.0)
// The host counts the session's co-op deaths (its own and its co-op guests', up to five) while BloodyMary is on, and
// every Death Knell's price whatever BloodyMary says (the setting is about deaths; the knell's price is its own), and
// says the count in every State; any rest and a team wipe set it back to none. world.cpp raises the enemies' health
// with it and coop.cpp keeps the Bloody Mary items in step.
constexpr int kMaxBloody = 5;
int g_bloody = 0;       // host: the count
int g_host_bloody = 0;  // guest: the host's
bool g_bloody_on = true;

// True when the count went up. `knell`: a Death Knell's price, counted with BloodyMary off too.
bool bloody_add(const char* who, const char* what = "fell", bool knell = false) {
    if ((!g_bloody_on && !knell) || g_bloody >= kMaxBloody) return false;
    ++g_bloody;
    g_last_state = 0;  // the guests hear it now, so their enemies grow when the host's do
    LOG_INFO("[coop] Bloody Mary: %s %s; the session has %d", who, what, g_bloody);
    return true;
}
// Guest: our Death Knell's Bloody Mary asked of the host (kKnellPrice) at this time (0 none), and the host's count
// then: the price's line says the enemies grow hardier only once the host's count is seen going up.
double g_knell_mary_at = 0;
int g_knell_mary_from = 0;
constexpr double kKnellMaryWait = 3.0;

void bloody_reset(const char* why) {
    if (g_bloody == 0) return;
    LOG_INFO("[coop] Bloody Mary: none any more (%s; there were %d)", why, g_bloody);
    g_bloody = 0;
    g_last_state = 0;
}
// After a session ends, the party is put back to solo for a while (see settle_after_session).
double g_settle_until = 0;
// Guest: waiting for the host's map flags since this time (0 not waiting), and the flags we changed meanwhile,
// which the snapshot (taken before the host heard of them) would otherwise undo here.
double g_world_wait = 0;
// Guest: from the welcome until our copy of the host's world is the host's, our game sends the others nothing of
// what it does there: no flag (queue_flag) and no run of a map event (rules::hold_event_runs). That copy is the
// host's from the host's map flags on arrival, 2 s on (kSettle) for what the load still had in flight; without
// them (a host before 1.4.0 sends them only then, after 1.2.0 always) 10 s after arrival. The bulk goes one way:
// the host's world into the guest's copy, never the guest's into the host's (2026-11-02, Darksim's arrival).
double g_copy_settles_at = 0;  // when our copy is the host's (0: not yet known)
bool g_copy_hold = false;      // our game's runs and flags are held back now
int g_held_flags = 0;
constexpr double kCopySettle = 2.0;
constexpr double kCopyFallback = 10.0;
std::vector<std::pair<int, bool>> g_world_ours;

void set_step(Step s) {
    g_step = s;
    g_step_since = now();
}

std::string hex64(uint64_t v) {
    char b[17];
    std::snprintf(b, sizeof(b), "%016llx", static_cast<unsigned long long>(v));
    return b;
}

// FNV-1a over a domain-separated password; only equal passwords produce equal lobby keys.
std::string password_key(const std::string& password) {
    uint64_t h = 1469598103934665603ULL;
    const std::string s = "ptde-seamless-coop/" + password;
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    return hex64(h);
}

// The longest line the action box is given in one piece. Up to 2.8.0 it was 59 (the box's one line, it was thought),
// and longer notices came in pieces, some oddly short (an indictment's "Indicted by X:" alone); the box shows
// longer lines whole (the Death Knell's 97-character price line always did: the user, 2026-11-27). Of our own
// notices the longest is 116 characters with a 12-character name in it. A notice with a player's name that would
// be longer is shown in its short form.
constexpr size_t kNoticeMax = 120;

// A longer line is shown in pieces that fit, one after another: after its colon, then after the last comma or space
// that fits.
std::vector<std::wstring> box_pieces(std::wstring line) {
    std::vector<std::wstring> pieces;
    while (line.size() > kNoticeMax) {
        size_t cut = line.find(L": ");
        if (cut == std::wstring::npos || cut + 1 > kNoticeMax) cut = line.rfind(L", ", kNoticeMax - 1);
        if (cut == std::wstring::npos || cut == 0) cut = line.rfind(L' ', kNoticeMax);
        if (cut == std::wstring::npos || cut == 0) {
            pieces.push_back(line.substr(0, kNoticeMax));
            line.erase(0, kNoticeMax);
            continue;
        }
        const bool mark = line[cut] == L':' || line[cut] == L',';
        pieces.push_back(line.substr(0, cut + (mark ? 1 : 0)));
        line.erase(0, cut + (mark ? 2 : 1));
    }
    if (!line.empty()) pieces.push_back(line);
    return pieces;
}

extern bool g_forest_quiet;  // below: a Forest Hunter's search by itself shows nothing until a world is found

// How many times running a message comes up in the game's message box, by importance (the user, 2026-11-30: "being
// invaded is important and should show three times ... the more nuisance type ones can show once per time they
// activate ... something in the middle can show twice"). The box showed every line three times; anything not listed
// here is shown once: the answers to the player's own actions (a search, a refusal, the world opened or closed),
// rewards and items, and what comes often (another player's rest, a teammate leaving). The flashed notices (a version
// refused, the indictment at home) come three times 4 s apart by themselves, each once.
struct Importance {
    const wchar_t* line;  // a kMsg template ({} for its parts)
    int times;
};
const Importance kImportance[] = {
    // Three times: something hostile is coming or has come, the player's own world is cursed, the host is gone.
    {kMsgInvaded, 3},
    {kMsgVengeance, 3},
    {kMsgForestInvaded, 3},
    {kMsgBladeHunts, 3},
    {kMsgGroupComing, 3},
    {kMsgKnellSpied, 3},
    {kMsgCurseBy, 3},
    {kMsgCurseFar, 3},
    {kMsgCurseFarHost, 3},
    {kMsgCurseIndicted, 3},
    {kMsgEyeMarked, 3},
    {kMsgHostLost, 3},
    // Twice: the session's news, about the others or about to move the player.
    {kMsgJoined, 2},
    {kMsgBladeCame, 2},
    {kMsgLost, 2},
    {kMsgInvaderLost, 2},
    {kMsgInvaderLeft, 2},
    {kMsgDied, 2},
    {kMsgInvaderDied, 2},
    {kMsgFellowInvader, 2},
    {kMsgFellowInvaders, 2},
    {kMsgHostClosed, 2},
    {kMsgGuestMission, 2},
    {kMsgBladeMission, 2},
    {kMsgForestMission, 2},
    {kMsgBreakInMission, 2},
    {kMsgBreakInSuccess, 2},
    {kMsgBreakInFailed, 2},
    {kMsgBladeDone, 2},
    {kMsgBladeFell, 2},
    {kMsgBladeCalled, 2},
    {kMsgForestCalled, 2},
    {kMsgDarksignInvader, 2},
    {kMsgBoneBy, 2},
    {kMsgDarksignBy, 2},
    {kMsgMiracleBy, 2},
    {kMsgTravelAsked, 2},
    {kMsgTravelHostMenu, 2},
    {kMsgHomewardHostMenu, 2},
    {kMsgTravelFollowMenu, 2},
    {kMsgTravelFollowSit, 2},
    {kMsgMateBossFight, 2},
    {kMsgRulesNone, 2},
    {kMsgRulesHostile, 2},
    {kMsgRulesTeams, 2},
    {kMsgRulesFreeForAll, 2},
    {kMsgTaunt, 2},
    {kMsgTauntOff, 2},
    {kMsgCursed, 2},
    {kMsgCurseLifted, 2},
    {kMsgCurseLasts, 2},
    {kMsgGravelordFound, 2},
    {kMsgGravelordSlain, 2},
    {kMsgPenaltyServed, 2},
    {kMsgFellJoining, 2},
    {kMsgGroupSearchMate, 2},
    {kMsgGroupNoneMate, 2},
    {kMsgGroupGoMember, 2},
    {kMsgGroupOffInvader, 2},
    {kMsgGroupOffIncoming, 2},
};

// `line` is `tmpl` filled in: the template's text around each {} in order, its start and its end.
bool fills(const std::wstring& line, const wchar_t* tmpl) {
    const std::wstring t(tmpl);
    size_t pos = 0, at = 0;
    for (bool first = true;; first = false) {
        const size_t hole = t.find(L"{}", pos);
        const std::wstring part = t.substr(pos, hole == std::wstring::npos ? std::wstring::npos : hole - pos);
        if (hole == std::wstring::npos) {
            if (first) return line == part;
            return line.size() >= at + part.size() && line.compare(line.size() - part.size(), part.size(), part) == 0;
        }
        if (first) {
            if (line.compare(0, part.size(), part) != 0) return false;
            at = part.size();
        } else {
            const size_t found = line.find(part, at);
            if (found == std::wstring::npos) return false;
            at = found + part.size();
        }
        pos = hole + 2;
    }
}

int importance(const std::wstring& line) {
    // An edition tag (kTagPtde, kTagRemastered) is no part of the template it fills.
    std::wstring bare = line;
    for (const wchar_t* tag : {kTagPtde, kTagRemastered}) {
        const std::wstring t(tag);
        for (size_t at = bare.find(t); at != std::wstring::npos; at = bare.find(t)) bare.erase(at, t.size());
    }
    for (const Importance& i : kImportance) {
        if (fills(bare, i.line)) return i.times;
    }
    return 1;
}

// The box's width in average letters (text_width). The box centres a line and draws all of it, however wide: a wider
// line runs past both edges of the screen (xplay19: a name of 32 W's, 129 by text_width, ~1880 of 1600 px; ~1650
// even without our edition tag, so the limit is the game's). A line of 100 spanned 1455 of 1600 px. PTDE's letters
// are smaller for its screen: 130 there.
constexpr double kBoxWidth = 100.0;

// A line's width in average letters of the box's font: W about 1.9, the other wide letters 1.5, capitals 1.25, narrow
// letters, marks and spaces 0.55, CJK and other full-width letters 2 (within 5% of xplay19's shots in both games).
double text_width(const std::wstring& s) {
    double w = 0;
    for (const wchar_t c : s) {
        if (c >= 0x1100) {
            w += 2.0;
        } else if (c == L'W') {
            w += 1.9;
        } else if (c && std::wcschr(L"Mmw@%", c)) {
            w += 1.5;
        } else if (c && std::wcschr(L"iljIftr.,:;!'|()[]` ", c)) {
            w += 0.55;
        } else if (c >= L'A' && c <= L'Z') {
            w += 1.25;
        } else {
            w += 1.0;
        }
    }
    return w;
}

// A line too wide for the box goes on more lines, as the game's own long notices in the same box do: a line feed
// (event text 20001025, "Disconnected from master of world.\nReturning to your world."; Remastered's 506001 has three
// lines). The break is at the space after a colon or comma if one leaves both lines inside the box, else at any space
// that does, else the most even one; the most even of those first. A part still too wide is broken again, to three
// lines at most. Nothing is cut: a single word wider than the box stays as it is.
std::wstring wrap_to_box(const std::wstring& line, int lines = 3) {
    if (lines <= 1 || text_width(line) <= kBoxWidth) return line;
    size_t best = std::wstring::npos;
    double best_wide = 0;
    for (int pass = 0; pass < 3 && best == std::wstring::npos; ++pass) {
        for (size_t i = 1; i + 1 < line.size(); ++i) {
            if (line[i] != L' ') continue;
            if (pass == 0 && line[i - 1] != L':' && line[i - 1] != L',') continue;
            const double left = text_width(line.substr(0, i)), right = text_width(line.substr(i + 1));
            if (pass < 2 && (left > kBoxWidth || right > kBoxWidth)) continue;
            const double wide = (std::max)(left, right);
            if (best == std::wstring::npos || wide < best_wide) {
                best = i;
                best_wide = wide;
            }
        }
    }
    if (best == std::wstring::npos) return line;
    const std::wstring left = line.substr(0, best), right = line.substr(best + 1);
    if (text_width(left) >= text_width(right)) return wrap_to_box(left, lines - 1) + L"\n" + right;
    return left + L"\n" + wrap_to_box(right, lines - 1);
}

// `times`: how many times running (1-3); 0 looks it up (importance).
void say(const std::wstring& w, int times = 0) {
    char narrow[512];
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, narrow, sizeof(narrow), nullptr, nullptr);
    if (g_forest_quiet) {
        LOG_INFO("[coop] (not shown: a Forest Hunter's search) %s", narrow);
        return;
    }
    if (times <= 0) times = importance(w);
    for (const std::wstring& piece : box_pieces(w)) text::show(wrap_to_box(piece), times);
    LOG_INFO("[coop] %s", narrow);
}

// Our own arrival's lines (guest_arrived), said once the game's loading screen is gone (game::loading_screen). They
// come at join step 5 with a character in the host's world (0x24F4BA, at the end of MoveMapStep; PTDE step 4,
// 0xEFCC43), which in PTDE came with the world on screen. Here the same point comes with the loading screen still up,
// and the box showed the lines under it, where no one saw them (xplay19: four shots, the item-tip screen in each). Both
// games wait for the loading screen as the game's own HUD does (0x138807, 0x138AD6); any other line goes as before.
std::vector<std::wstring> g_arrival_lines;

void say_on_arrival(const std::wstring& line) {
    if (game::loading_screen() || !g_arrival_lines.empty()) {
        g_arrival_lines.push_back(line);
    } else {
        say(line);
    }
}

// guest_tick: the held arrival lines, in order, once the loading screen is gone.
void say_arrival_lines() {
    if (g_arrival_lines.empty() || game::loading_screen()) return;
    for (const std::wstring& line : g_arrival_lines) say(line);
    g_arrival_lines.clear();
}

std::string utf8(const std::wstring& w) {
    char out[256];
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, out, sizeof(out), nullptr, nullptr);
    return n > 0 ? std::string(out) : std::string();
}

// The name the other players see for us: our character's name (the Steam name only while no character is loaded).
std::wstring own_name() {
    const std::wstring name = party::local_name();
    return name.empty() ? text::widen(steam::persona(steam::self())) : name;
}

// ---------------------------------------------------------------- version mismatch notices
// A message that matters (a connection refused for another Prepare to Co-op version) is shown three times, four
// seconds apart, so it is not missed among the game's own messages. The middle showing can say who has to update.
struct Flash {
    std::wstring lines[3];
    int next = 3;
    double at = 0;
};
Flash g_flash;

void flash(const std::wstring& line, const std::wstring& middle = L"") {
    g_flash.lines[0] = line;
    g_flash.lines[1] = middle.empty() ? line : middle;
    g_flash.lines[2] = line;
    g_flash.next = 0;
    g_flash.at = 0;
}

void flash_tick() {
    if (g_flash.next >= 3 || now() < g_flash.at) return;
    const std::wstring& line = g_flash.lines[g_flash.next];
    if (g_flash.next == 0 || line != g_flash.lines[0]) {
        say(line, 1);  // logged once per distinct line; each showing once (the flash is its own three)
    } else {
        text::show(line, 1);
    }
    ++g_flash.next;
    g_flash.at = now() + 4.0;
}

std::wstring our_version() { return text::widen(g_version); }

std::wstring fit_or(const std::wstring& line, const std::wstring& short_form) {
    return line.size() <= kNoticeMax ? line : short_form;
}

// The protocol and Prepare to Co-op version a lobby's host or a hello's sender speaks. 1.0.0 publishes only
// "ptdesc_ver" and its hello ends before the version: protocol 8 without a version is 1.0.0.
struct PeerVersion {
    uint32_t protocol = 0;
    std::string mod;
};

PeerVersion lobby_version(uint64_t lobby) {
    PeerVersion v;
    std::string p = steam::lobby_data(lobby, "ptdesc_proto");
    if (p.empty()) p = steam::lobby_data(lobby, "ptdesc_ver");
    // A PTDE host speaks its own protocol with PTDE players and ptdesc_xproto with ours (cross-play, D3).
    if (steam::lobby_data(lobby, kLobbyKeyEdition) == kEditionPtde) p = steam::lobby_data(lobby, kLobbyKeyCrossProtocol);
    v.protocol = static_cast<uint32_t>(std::strtoul(p.c_str(), nullptr, 10));
    v.mod = steam::lobby_data(lobby, "ptdesc_mod");
    return v;
}

// Players can play together only with the same protocol (and, with kRequireSameVersion, the same Prepare to Co-op
// version).
bool same_version(const PeerVersion& v) {
    return v.protocol == g_protocol && (!kRequireSameVersion || v.mod == g_version);
}

// Compares two versions part by part as numbers ("1.10.0" is newer than "1.9.0"); a missing version is the oldest.
int compare_versions(const std::string& a, const std::string& b) {
    const char* pa = a.c_str();
    const char* pb = b.c_str();
    while (*pa || *pb) {
        char* end_a = nullptr;
        char* end_b = nullptr;
        const unsigned long na = std::strtoul(pa, &end_a, 10);
        const unsigned long nb = std::strtoul(pb, &end_b, 10);
        if (na != nb) return na < nb ? -1 : 1;
        if (end_a == pa && end_b == pb) break;  // neither has a number left
        pa = *end_a == '.' ? end_a + 1 : end_a;
        pb = *end_b == '.' ? end_b + 1 : end_b;
    }
    return 0;
}

// Whether the other side has the newer Prepare to Co-op: the higher protocol, else the higher version.
bool is_newer(const PeerVersion& v) {
    if (v.protocol != g_protocol) return v.protocol > g_protocol;
    return compare_versions(v.mod, g_version) > 0;
}

// "Prepare to Co-op 1.1.0", or "an older / a newer Prepare to Co-op" when the other side did not say which.
std::wstring version_words(const PeerVersion& v) {
    if (!v.mod.empty()) return L"Prepare to Co-op " + text::widen(v.mod);
    if (v.protocol == 8) return L"Prepare to Co-op 1.0.0";
    return is_newer(v) ? L"a newer Prepare to Co-op" : L"an older Prepare to Co-op";
}

std::string version_text(const PeerVersion& v) {
    if (!v.mod.empty()) return v.mod;
    return v.protocol == 8 ? "1.0.0" : "unknown";
}

// A search found only sessions of another version (a joiner still knocks on that host's door, so the host learns
// why we cannot come in); what we know of that session.
struct Mismatch {
    bool active = false;
    PeerVersion host;
    bool no_one = false;  // an invader's knock while no world of our version could take us: then say why (finish_search)
};
Mismatch g_mismatch;
// The other-version worlds an invader's search knocked on in this run (the user's request, 2026-11-25: players of 1.2.0,
// which has no update check, could be invaded by nobody and never heard why). Each is knocked on once, so its host gets
// its own notice ("An evil spirit with ... can't invade ... Please update to play with them"), as a joiner's knock gives.
std::set<uint64_t> g_version_knocked;

void show_join_mismatch(const PeerVersion& host) {
    LOG_INFO("[coop] The host speaks protocol %u (Prepare to Co-op %s), we speak %u (%s)", host.protocol,
             version_text(host).c_str(), g_protocol, g_version.c_str());
    const std::wstring you = L"You have " + our_version();
    flash(L"Can't join: the host has " + version_words(host),
          is_newer(host) ? you + L". Please update to join this host" : you + L". The host needs to update");
}

void show_invade_mismatch(const std::vector<uint64_t>& lobbies) {
    PeerVersion newest = lobby_version(lobbies.front());
    for (uint64_t l : lobbies) {
        const PeerVersion v = lobby_version(l);
        if (v.protocol > newest.protocol ||
            (v.protocol == newest.protocol && compare_versions(v.mod, newest.mod) > 0)) {
            newest = v;
        }
    }
    LOG_INFO("[coop] %zu world(s) to invade, none with our protocol %u and version %s (newest found: %u, "
             "Prepare to Co-op %s)",
             lobbies.size(), g_protocol, g_version.c_str(), newest.protocol, version_text(newest).c_str());
    const std::wstring you = L"You have " + our_version();
    flash(L"Can't invade: these worlds have " + version_words(newest),
          is_newer(newest) ? you + L". Please update to invade them" : you + L". Their hosts need to update");
}

// After the knock on an other-version world (g_mismatch): the invader's own notice for that host's version.
void show_invade_mismatch_host(const PeerVersion& host) {
    LOG_INFO("[coop] The world's host speaks protocol %u (Prepare to Co-op %s), we speak %u (%s): told by our knock",
             host.protocol, version_text(host).c_str(), g_protocol, g_version.c_str());
    const std::wstring you = L"You have " + our_version();
    flash(L"Can't invade: this world has " + version_words(host),
          is_newer(host) ? you + L". Please update to invade them" : you + L". Its host needs to update");
}

// `invading`: read before finish(), which ends the search (and its g_invade).
void finish_search(const wchar_t* fallback);  // below
int protectors_here(uint64_t except);          // below (2.8.0, blades of the Darkmoon)
void finish(const std::wstring& why);           // below
void show_mismatch(const PeerVersion& host, bool invading);  // below

// The end of a knock on a world of another version (g_mismatch): what the joiner or invader is told.
void end_mismatch(const PeerVersion& host) {
    if (g_mismatch.no_one) {
        LOG_INFO("[coop] Our knock on a world of another version (Prepare to Co-op %s) is done; no world of ours could "
                 "take us", version_text(host).c_str());
        finish_search(kMsgNoOne);
        return;
    }
    const bool invading = g_invade;
    finish(L"");
    show_mismatch(host, invading);
}

void show_mismatch(const PeerVersion& host, bool invading) {
    if (invading) {
        show_invade_mismatch_host(host);
    } else {
        show_join_mismatch(host);
    }
}

// Host: someone of another version knocked. Told once a minute per player (a 1.0.0 player retries).
std::map<uint64_t, double> g_version_notice;

PeerVersion hello_version(const Hello& m, bool has_version) {
    PeerVersion them;
    them.protocol = m.protocol;
    if (has_version) {
        char v[sizeof(m.version) + 1] = {};
        std::memcpy(v, m.version, sizeof(m.version));
        them.mod = v;
    }
    return them;
}

void show_hello_mismatch(uint64_t from, const Hello& m, const PeerVersion& them) {
    char name[sizeof(m.name) + 1] = {};
    std::memcpy(name, m.name, sizeof(m.name));
    LOG_INFO("[coop] %s (%s) knocked with protocol %u (Prepare to Co-op %s); we speak %u (%s): refused", name,
             m.invade ? "invader" : "guest", them.protocol, version_text(them).c_str(), g_protocol, g_version.c_str());
    auto it = g_version_notice.find(from);
    if (it != g_version_notice.end() && now() - it->second < 60.0) return;
    g_version_notice[from] = now();
    const std::wstring line = m.invade ? L"An evil spirit with " + version_words(them) + L" can't invade"
                                       : L"A player with " + version_words(them) + L" can't join";
    // The middle showing names a guest when the name fits; an invader stays an evil spirit.
    const std::wstring you = L"You have " + our_version();
    const std::wstring who = m.invade ? std::wstring() : text::widen(name);
    std::wstring middle;
    if (is_newer(them)) {
        middle = you + L". Please update to play with them";
        if (!who.empty()) middle = fit_or(L"Please update to play with " + who, middle);
    } else {
        middle = you + L". They need to update";
        if (!who.empty()) middle = fit_or(who + L" needs to update, you have " + our_version(), middle);
    }
    flash(line, middle);
}

template <typename T>
void fill_header(T* m, MsgType t) {
    m->h.magic = kMagic;
    m->h.type = t;
}

// PTC's own messages to a player: one who runs PTDE gets those that name enemies or floors in its game's numbering
// (the places differ in a few maps; crossplay::ptc_message, crossplay-design.md section 8), as on_message takes such a
// player's messages into ours. A player of our own game gets every message as it is.
bool send_msg(uint64_t to, const void* data, uint32_t size, bool reliable) {
    const auto* bytes = static_cast<const uint8_t*>(data);
    if (size >= sizeof(Header) && crossplay::Translator::ptc_remaps(bytes[offsetof(Header, type)]) &&
        crossplay::is_ptde_peer(to)) {
        std::vector<uint8_t> theirs(bytes, bytes + size);
        if (!crossplay::ptc_message(to, true, &theirs)) return true;  // nothing of it is in that game
        return steam::send(to, theirs.data(), static_cast<uint32_t>(theirs.size()), reliable);
    }
    return steam::send(to, data, size, reliable);
}

template <typename T>
bool send_to(uint64_t to, T& msg, bool reliable = true) {
    return send_msg(to, &msg, sizeof(msg), reliable);
}

// Remastered's character (ChrIns / PlayerIns) and PlayerGameData fields this file reads (PTDE's in the comments).
constexpr uintptr_t kChrHandle = 0x8;         // PTDE 0x4
constexpr uintptr_t kChrEntity = 0x18;        // PTDE 0xC: map entity (+0x10 state, 2 active; +0x20 bit 0 disabled)
constexpr uintptr_t kEntityState = 0x10;      // PTDE 0x8
constexpr uintptr_t kEntityFlags = 0x20;      // PTDE 0x14
constexpr uintptr_t kChrAnimRequest = 0x20;   // PTDE 0x10
constexpr uintptr_t kChrCtrl = 0x68;          // PTDE 0x28: ChrCtrl
constexpr uintptr_t kCtrlPhysics = 0x28;      // PTDE 0x1C: [ChrCtrl + this] = the body
constexpr uintptr_t kChrManipulator = 0x70;   // PTDE 0x2C: the current manipulator (a remote player's network move)
constexpr uintptr_t kChrRate = 0x164;         // PTDE 0xF4: update rate (-1 not run; WorldChrMan update 0x36EB5F)
constexpr uintptr_t kChrFlags = 0x2A4;        // PTDE 0x1FC: +1 (0x2A5) bit 0 fixed rate, bit 1 warp (feat verified)
constexpr uintptr_t kChrFloor = 0x370;        // PTDE 0x29C: HitIns stood on (set floor 0x326B50 writes it)
constexpr uintptr_t kChrHp = 0x3E8;           // PTDE 0x2D4
constexpr uintptr_t kChrFlags2 = 0x524;       // PTDE 0x3C4
constexpr uintptr_t kPgdChrType = 0xA4;       // PTDE 0x9C
constexpr uintptr_t kPgdSin = 0xF4;           // PTDE 0xEC (bounty / sin)
constexpr uintptr_t kGdmNextChrType = 0x9C;   // PTDE GameDataMan +0x60
// The join step a guest's game holds in the host's world (game.h kSessJoinStep: Remastered numbers from 3 on one
// higher than PTDE, whose 4 this is).
constexpr int kJoinInWorld = 5;
// The join step at which the game has asked for its reload into the host's world (PTDE 3; set by 0x50E970, called at
// 0x49016F and 0x490196; PTDE 0xD6D0CE). The game's own leave then waits for that reload: 0x50C1D0 (PTDE 0xD2B060)
// only marks the session's end (SessMan+0x338, PTDE +0x1C7) at this step, MoveMapStep (0x24E600; PTDE 0xEFC470) still
// loads the host's world, its end makes the step 5 (0x24F4BA -> 0x50E9B0; PTDE 0xEFCC43), and the session's update
// (0x50BD05; PTDE 0xD2EF63) then ends the session.
constexpr int kJoinReload = 4;

// ---------------------------------------------------------------- the game's frames (D1, Remastered)
// Every frame of the game's own session (Remastered's DLNR: SteamSessionLight) goes through our channel as a
// GameFrame (steam::tunnel_game_frames): the game sends on its Steam channel 0, steam.cpp hands the packet to
// route_game_frame (any thread), which wraps it for a player we let in; a GameFrame from such a player is given to the
// game's reads (steam::game_frame_in) and the game's own pump dispatches it. The game's parsers therefore see only
// players Prepare to Co-op admitted. Frames for and from a PTDE player go through cross's translation (crossplay.h)
// on the game thread.
std::map<uint64_t, uint8_t> g_peer_game;  // Hello / Welcome: each player's game (Game), game thread
SRWLOCK g_route_lock = SRWLOCK_INIT;
std::map<uint64_t, uint8_t> g_route;      // the players the game's frames may go to and come from, with their game
struct PtdeFrameOut {
    uint64_t to;
    std::vector<uint8_t> frame;  // the session frame (behind the DLNR header byte)
};
std::vector<PtdeFrameOut> g_to_ptde;      // under g_route_lock: our game's kind-0 frames for PTDE players
struct ControlOut {
    uint64_t to;
    uint8_t header;              // the DLNR header byte: kind 1 or 3, the sub-channel
    std::vector<uint8_t> frame;  // the control frame (NXRV, version, code, payload)
};
std::vector<ControlOut> g_control_out;    // under g_route_lock: our game's control frames for PTDE players (13.3)
std::atomic<int> g_route_dropped{0};
std::atomic<int> g_route_promoted{0};
std::atomic<uint8_t> g_ptde_sub{0xFF};    // the sub-channel of our game's first kind-0 frame (13.4), for PTDE senders

bool is_lost(uint64_t id) { return std::find(g_lost.begin(), g_lost.end(), id) != g_lost.end(); }

void unmark_lost(uint64_t id) { g_lost.erase(std::remove(g_lost.begin(), g_lost.end(), id), g_lost.end()); }

void broadcast_raw(const void* data, uint32_t size, bool reliable = true, uint64_t except = 0) {
    if (!g_lobby) return;
    const uint64_t me = steam::self();
    for (uint64_t m : steam::lobby_members(g_lobby)) {
        if (m != me && m != except && !is_lost(m)) send_msg(m, data, size, reliable);
    }
}

template <typename T>
void broadcast(T& msg, bool reliable = true, uint64_t except = 0) {
    broadcast_raw(&msg, sizeof(msg), reliable, except);
}

bool peer_is_invader(uint64_t id);

// To the co-op players only (reliable): what an invader's game must not take, also from a host of 1.4.0 to an
// invader of an older version that would (a bonfire's first light).
template <typename T>
void broadcast_coop(T& msg, uint64_t except = 0) {
    if (!g_lobby) return;
    const uint64_t me = steam::self();
    for (uint64_t m : steam::lobby_members(g_lobby)) {
        if (m != me && m != except && !is_lost(m) && !peer_is_invader(m)) send_msg(m, &msg, sizeof(msg), true);
    }
}

// Steam knows another player's name only once it has heard of them: a joiner's hello can come before they are in our
// lobby, and Steam then answers "[unknown]". Kept, that name matched nothing for the rest of the session: the host's
// floating health bars kept the guest's Steam name instead of their character, soul level and ping, and the host's
// game made a missing guest's character at once instead of waiting until they were up (2026-10-28).
bool name_known(const std::string& name) { return !name.empty() && name != "?" && name != "[unknown]"; }

PeerInfo* peer(uint64_t id) {
    for (auto& p : g_peers) {
        if (p.id != id) continue;
        if (!name_known(p.name)) {
            const std::string now_known = steam::persona(id);
            if (name_known(now_known)) p.name = now_known;
        }
        return &p;
    }
    PeerInfo p;
    p.id = id;
    p.name = steam::persona(id);
    g_peers.push_back(p);
    return &g_peers.back();
}

// The name we show for another player: their character's name, or their Steam name until they have reported it.
// PeerInfo.name stays the Steam name, for the log.
std::wstring shown_name(const PeerInfo& p) { return p.char_name.empty() ? text::widen(p.name) : p.char_name; }

bool admitted(uint64_t id) { return std::find(g_admitted.begin(), g_admitted.end(), id) != g_admitted.end(); }

// Host: when InvasionCooldown ends, in Steam's clock, for the invaders' searches ("ptdesc_cooldown"; 0 open). Every
// game reads the same clock, so a search can pass over the world without knocking (issue_search).
void publish_cooldown() {
    if (g_role != Role::Host || !g_lobby) return;
    const double left = g_invade_open_at - now();
    const uint32_t t = steam::server_time();
    const uint32_t until = left > 0 && t ? t + static_cast<uint32_t>(std::ceil(left)) : 0;
    steam::set_lobby_data(g_lobby, "ptdesc_cooldown", std::to_string(until).c_str());
}

bool forced_open();  // below (2.8.0)

// Host: an invader who arrived in our world has left it (won, lost, sent home, gone). Once the last one has gone, the
// invasion is over and InvasionCooldown begins; until then another invader may still join the ones here (fallen
// invaders stay to spectate while one of them stands, so their places stay taken).
void invasion_over(uint64_t id) {
    const auto it = std::find(g_invaders_in.begin(), g_invaders_in.end(), id);
    if (it == g_invaders_in.end()) return;
    g_invaders_in.erase(it);
    if (!g_invaders_in.empty()) {
        LOG_INFO("[coop] %s has left the invasion; %zu invader(s) still here", steam::persona(id).c_str(),
                 g_invaders_in.size());
        return;
    }
    if (g_cfg.invasion_cooldown_s <= 0) return;
    // Our world must stay open (2.8.0, force_open): no cooldown either.
    if (forced_open()) {
        LOG_INFO("[coop] The invasion is over (%s left last); our world must stay open: no invasion cooldown",
                 steam::persona(id).c_str());
        return;
    }
    // Dried Fingers ask for invaders: no cooldown while they are in effect (to the end of the session, a close over an
    // invader included: finish() ends the invasion before the rules reset). The next session has InvasionCooldown again.
    if (rules::state().taunt) {
        LOG_INFO("[coop] The invasion is over (%s left last); Dried Fingers: no invasion cooldown",
                 steam::persona(id).c_str());
        return;
    }
    g_invade_open_at = now() + g_cfg.invasion_cooldown_s;
    publish_cooldown();
    LOG_INFO("[coop] The invasion is over (%s left last): no other invader for %d s (InvasionCooldown)",
             steam::persona(id).c_str(), g_cfg.invasion_cooldown_s);
}

// Every way a player leaves the session ends here (their leave, Bye, drop, a refused knock).
void set_admitted(uint64_t id, bool on) {
    g_admitted.erase(std::remove(g_admitted.begin(), g_admitted.end(), id), g_admitted.end());
    g_guest_npcs.erase(id);
    if (on) {
        g_admitted.push_back(id);
    } else {
        invasion_over(id);
    }
}

bool peer_is_invader(uint64_t id) {
    for (const auto& p : g_peers) {
        if (p.id == id) return p.invader;
    }
    return false;
}

uintptr_t chr_of_peer(uint64_t id);
const PeerInfo* peer_by_chr(uintptr_t chr);

// A co-op player of our session (the host or a guest; invaders do not count). The lobby can also hold players who
// never got in, and a refused joiner still broadcasts its status: a host counts the players it admitted, everyone
// else the host, players whose character is here, and the players the game lists as session members (`members`,
// party::remotes; the game's record holds the Steam name, cut to 16 characters).
bool in_member_records(const PeerInfo& p, const std::vector<party::Remote>& members);

bool coop_member(const PeerInfo& p, const std::vector<party::Remote>& members) {
    if (p.invader || now() - p.last_seen > 10.0) return false;
    if (g_role == Role::Host) return admitted(p.id);
    if (p.id == g_host || chr_of_peer(p.id)) return true;
    return in_member_records(p, members);
}

// The game lists the player among the session's members: by the member's Steam id, else by name (its records hold
// Steam names, cut to 16 characters).
bool in_member_records(const PeerInfo& p, const std::vector<party::Remote>& members) {
    const std::wstring steam_name = text::widen(p.name);
    for (const auto& m : members) {
        if (m.steam_id && m.steam_id == p.id) return true;
        if (m.name.empty()) continue;
        if (m.name == p.char_name || m.name == steam_name) return true;
        if (m.name.size() >= 16 && steam_name.compare(0, m.name.size(), m.name) == 0) return true;
    }
    return false;
}

// We invade: the host has fallen and so has every co-op guest. Since 1.1.0 the host's death alone does not end an
// invasion while a guest still stands (the fallen spectate, spectate.cpp): the co-op players win or lose together.
bool coop_team_down() {
    const std::vector<party::Remote> members = party::remotes();
    bool host_down = false;
    int down = 0;
    for (const auto& p : g_peers) {
        if (!coop_member(p, members)) continue;
        if (!p.dead) return false;
        ++down;
        if (p.id == g_host) host_down = true;
    }
    // As many fallen as the host counts co-op players (its state: the host and its co-op guests): a guest this game
    // has not matched to anyone yet (just after we arrived) counts as standing, not as gone.
    return host_down && down >= g_host_coop_players;
}

// An invasion has one outcome, whichever comes first: the co-op team's wipe (invasion_won) or our own death
// (send_death). Our death is noticed in world::tick, after the messages, so the last co-op player's kDead or the
// half-second check could come first in a mutual kill and announce victory after the failure.
bool invasion_undecided() { return g_invade && g_step == Step::InWorld && !g_invade_won && !g_invade_lost; }

// Invaders fight as one team (1.3.0, with a host of 1.3.0 or later): an invader who falls while another invader of
// this world still stands does not die yet but spectates them (spectate.cpp), and the invasion is decided for all of
// them at once: every co-op player down (they all win, the fallen too), or every invader down (they all lose, and the
// co-op team earns a Humanity for each). Fallen invaders stay in the session meanwhile, so no new one takes their
// place, and InvasionCooldown starts once the last invader has gone (invasion_over).
constexpr const char* kTeamInvasionVersion = "1.3.0";

bool team_invasion_host() {
    return g_invade && g_lobby && compare_versions(lobby_version(g_lobby).mod, kTeamInvasionVersion) >= 0;
}

// Another invader in this world: in the session (their character is here, or the game lists them; a refused knock
// still broadcasts for a moment), heard from lately.
bool invader_teammate(const PeerInfo& p, const std::vector<party::Remote>& members) {
    return p.invader && p.id != steam::self() && now() - p.last_seen <= 5.0 &&
           (chr_of_peer(p.id) || in_member_records(p, members));
}

// Another invader of this world stands (as their own game last reported it).
bool invader_teammate_standing() {
    const std::vector<party::Remote> members = party::remotes();
    for (const auto& p : g_peers) {
        if (invader_teammate(p, members) && !p.dead) return true;
    }
    return false;
}

// Invaders who can harm each other (2.8.0, rules.cpp wanted_team): an invader is told when other invaders whose games
// do the same are in the world with it, and again when more come. A band arrives one by one, so the count is told once
// it has held for two seconds.
void friendly_fire_tick() {
    if (!g_invade || g_step != Step::InWorld || g_invade_won || g_invade_lost) {
        g_ff_seen = -1;
        g_ff_told = 0;
        return;
    }
    const uint64_t me = steam::self();
    int n = 0;
    for (const auto& p : g_peers) {
        if (p.invader && p.id != me && (p.caps & kCapInvaderFriendlyFire) && now() - p.last_seen <= 5.0 &&
            chr_of_peer(p.id)) {
            ++n;
        }
    }
    if (n != g_ff_seen) {
        g_ff_seen = n;
        g_ff_since = now();
    }
    if (n < g_ff_told) g_ff_told = n;
    if (n > g_ff_told && now() - g_ff_since >= 2.0) {
        g_ff_told = n;
        LOG_INFO("[coop] Other invaders here who can harm us and we them: %d", n);
        say(n == 1 ? std::wstring(kMsgFellowInvader) : fmt(kMsgFellowInvaders, std::to_wstring(n)));
    }
}

// The Indictment (2.8.0, indict.cpp). A co-op player's game: the session's invaders standing in our world, for the
// game's Revenge Request, and what it tells each of them (kRevenge, directly). An invader's game: whether a Revenge
// Request naming us still waits for its answer (asked less than kRevengeWait ago).
void revenge_tick() {
    std::vector<indict::Invader> here;
    const bool coop_player = g_role == Role::Host ? g_step == Step::Hosting
                                                  : g_role == Role::Guest && !g_invade && g_step == Step::InWorld;
    if (coop_player) {
        const uint64_t me = steam::self();
        for (const auto& p : g_peers) {
            if (!p.invader || p.id == me) continue;
            const uintptr_t chr = chr_of_peer(p.id);
            if (chr) here.push_back({p.id, chr, utf8(shown_name(p))});
        }
    }
    indict::set_invaders(here);
    std::vector<indict::Invader> to;
    const indict::News news = indict::take_news(&to);
    if (news == indict::News::None) return;
    RevengeMsg m{};
    fill_header(&m, kRevenge);
    m.state = news == indict::News::Asking     ? kRevengeAsking
              : news == indict::News::Indicted ? kRevengeIndicted
                                               : kRevengeNotIndicted;
    const char* what = news == indict::News::Asking     ? "our Revenge Request asks whether to indict them"
                       : news == indict::News::Indicted ? "we indicted them"
                                                        : "we did not indict them";
    for (const auto& i : to) {
        const bool sent = send_to(i.id, m);
        LOG_INFO("[coop] Told %s: %s%s", i.name.c_str(), what, sent ? "" : " (not sent)");
    }
}

bool revenge_hold() {
    for (auto it = g_revenge_asks.begin(); it != g_revenge_asks.end();) {
        if (now() - it->second >= kRevengeWait) {
            LOG_INFO("[coop] %s's Revenge Request: no answer in %.0f s, we wait no longer",
                     steam::persona(it->first).c_str(), kRevengeWait);
            it = g_revenge_asks.erase(it);
        } else {
            ++it;
        }
    }
    return !g_revenge_asks.empty();
}

void invasion_won() {
    // Fallen already, with the report of it still to come this frame (send_death): that is the outcome. A fallen
    // invader who spectates a standing one wins with them; their held death then takes them home.
    const bool fallen = world::local_dead();
    if (fallen && !g_team_fell) return;
    LOG_INFO("[coop] Every co-op player of this world has fallen: invasion victory%s", fallen ? " (we had fallen)" : "");
    g_invade_won = true;
    g_invade_won_at = now();
    g_won_host_seen = g_host && chr_of_peer(g_host) != 0;
    // "Disasters are gone after the defeat of the Gravelord Servant": the one whose curse lies on our world.
    if (g_curse_by && g_host == g_curse_by && g_curse_until > now()) {
        LOG_INFO("[coop] We defeated the Gravelord Servant who cursed our world: the curse is lifted");
        say(kMsgGravelordSlain);
        g_curse_until = now();
    }
    say(kMsgBreakInSuccess);
    if (!fallen) game::call_lua("HostDead");  // the game's own invader victory
    if (g_cfg.invasion_rewards) {  // one per co-op player defeated, as "Defeat {} players" counted them
        const int units = std::max(1, g_host_coop_players);
        g_won += units;
        ++g_won_count;
        g_won_at = now();
        g_won_home = true;
        // The Forest Hunters' ground: the Darkroot Garden and Basin (m12_00), where the host stands now.
        const PeerInfo* host = g_host ? peer(g_host) : nullptr;
        g_won_forest = (game::map_id() & 0xFFFF0000) == 0x0C000000 ||
                       (host && (host->map & 0xFFFF0000) == 0x0C000000);
    }
}

// We fell while another invader stood, and now every invader has fallen: the invasion is lost for us too. The host
// is told (kDead with lost = kLostLater: no second "has died"), and its co-op team earns this invader's Humanity.
constexpr uint8_t kLostLater = 2;

PlayerEvent player_event(MsgType type, uint64_t who, bool invader, const std::string& name);

void invasion_team_lost() {
    g_invade_lost = true;
    LOG_INFO("[coop] Every invader of this world has fallen: invasion failed");
    say(kMsgBreakInFailed);
    PlayerEvent e = player_event(kDead, steam::self(), true, utf8(own_name()));
    e.lost = kLostLater;
    if (g_host) send_to(g_host, e);
}

// The invaders' team wipe (1.7.0): we invade a world of 1.3.0 or later (team invasions), the invasion is not won, and
// every other invader of this world has fallen, at least one of them: whether they came as a group or one by one, a
// fallen invader spectates the others until the last one falls, and then every one of them sees YOUR TEAM DIED, as a
// co-op team does. Asked by the death text (deathtext.cpp) while we are down: the last invader's own fall is counted
// by its game, and the ones who fell before are released (spectate.cpp) once the last one's fall is reported.
bool invaders_all_fell() {
    if (!g_invade || g_step != Step::InWorld || g_invade_won || !team_invasion_host()) return false;
    const std::vector<party::Remote> members = party::remotes();
    int fallen = 0;
    for (const auto& p : g_peers) {
        if (!invader_teammate(p, members)) continue;
        if (!p.dead) return false;  // one still stands: our fall waits (spectate.cpp), or it is not a team's
        ++fallen;
    }
    return fallen > 0;
}

// Up to N of GOODS into the inventory, all at once or one by one as far as they fit: how many landed.
int give_up_to(int32_t goods, int n) {
    if (n <= 0) return 0;
    const int before = items::count(goods);
    if (!items::give(goods, n)) {
        for (int i = 0; i < n; ++i) {
            if (!items::give(goods, 1)) break;
        }
    }
    return std::clamp(items::count(goods) - before, 0, n);
}

// What deeds and felled bosses paid that is not in the inventory yet (a full stack takes none, or only some): given
// as soon as it fits, tried every 30 s, never dropped (up to the first review of 2.8.0 the Sunlight Medals were).
struct Owed {
    int32_t goods = 0;
    int n = 0;
};
std::vector<Owed> g_owed;
double g_owed_retry_at = 0;

void owe(int32_t goods, int n) {
    if (goods == 0 || n <= 0) return;
    for (Owed& o : g_owed) {
        if (o.goods == goods) {
            o.n += n;
            return;
        }
    }
    g_owed.push_back(Owed{goods, n});
}

// Gives what is owed as far as it fits; one line names all that came, in TEXT's pattern.
void pay_owed(const wchar_t* text) {
    std::wstring got;
    for (Owed& o : g_owed) {
        const int given = give_up_to(o.goods, o.n);
        LOG_INFO("[coop] Reward: %d of %d x %ls in the inventory", given, o.n, covenant::item_name(o.goods, 2));
        if (given <= 0) continue;
        items::announce(items::kGoodsCategory, o.goods, given);
        got += (got.empty() ? L"" : L", ") + std::to_wstring(given) + L" " + covenant::item_name(o.goods, given);
        o.n -= given;
    }
    g_owed.erase(std::remove_if(g_owed.begin(), g_owed.end(), [](const Owed& o) { return o.n <= 0; }), g_owed.end());
    // The game's own item pop-up (items::announce) shows what came; the message box only repeated it and hid the
    // lines that matter, an indictment's among them (the user, 2026-11-27). The log keeps it. A reward that comes
    // later, once its stack had room, keeps its box: it turns up at no moment the player would expect it.
    if (!got.empty()) {
        if (text == kMsgRewardLater) {
            say(fmt(text, got));
        } else {
            LOG_INFO("[coop] %s", utf8(fmt(text, got)).c_str());
        }
    }
    if (!g_owed.empty()) {
        g_owed_retry_at = now() + 30.0;
        LOG_INFO("[coop] Reward: the rest did not fit in the inventory; it is tried again in 30 s");
    }
}

// Invasion rewards (InvasionRewards): a Humanity per deed, as always, and the covenant's own reward on top
// (covenant.h), in the covenant we are in when they are paid (an invader's at home).
void pay_deeds(bool won, int units, int invasions, bool forest, const wchar_t* text) {
    const int vow = covenant::vow();
    const covenant::Pay pay =
        covenant::pay_for(won ? covenant::Deed::InvasionWon : covenant::Deed::InvaderRepelled, vow, won && forest);
    // The Forest Hunters' own: rank points with Alvina and the game's reward lot, per deed.
    if (pay.rank_points > 0) {
        covenant::add_rank_points(pay.rank_points * units);
        say(kMsgRewardForest);
    }
    for (int i = 0; pay.lot && i < units; ++i) {
        const std::vector<std::wstring> drawn = drops::award_lot(pay.lot);
        LOG_INFO("[coop] Reward: the game's lot %d gave %zu item(s)", pay.lot, drawn.size());
    }
    const int coin = pay.coin_per_unit * units + pay.coin_per_win * invasions;
    LOG_INFO("[coop] Reward: %d deed(s) (%d invasion(s) won) as %ls: %d Humanity, %d x %ls", units, invasions,
             covenant::vow_name(vow), pay.humanity * units, coin, covenant::item_name(pay.coin, 2));
    owe(kHumanity, pay.humanity * units);
    owe(pay.coin, coin);
    pay_owed(text);
}

void reward_tick() {
    if (!game::in_game() || game::loading() || !game::player() || world::local_dead()) return;
    // An invasion we won: once we stand in our own world, hosting or not (a covenant's reopening or a forced opening
    // hosts on the very tick we are home; up to the second review of 2.8.0 the reward then waited for that session's
    // end).
    if (g_won > 0 && now() - g_won_at >= kRewardGather &&
        (!g_won_home || (game::own_world() && g_role != Role::Guest))) {
        const int units = g_won, invasions = g_won_count;
        const bool forest = g_won_forest;
        g_won = g_won_count = 0;
        g_won_home = g_won_forest = false;
        pay_deeds(true, units, invasions, forest, kMsgRewardInvader);
        return;
    }
    if (g_repelled > 0 && now() - g_repelled_at >= kRewardGather) {
        // The co-op side's reward for more than one invader: one line for all of them.
        const int units = g_repelled;
        g_repelled = 0;
        pay_deeds(false, units, 0, false, units > 1 ? kMsgRewardTeamMany : kMsgRewardTeam);
        return;
    }
    if (!g_owed.empty() && now() >= g_owed_retry_at && !g_invade) pay_owed(kMsgRewardLater);
}

// ---------------------------------------------------------------- covenants (2.8.0)
// A Warrior of Sunlight among the session's co-op players, ourselves included (the game's own rule for the medal).
bool sunlight_here() {
    if (covenant::vow() == covenant::kSunlight) return true;
    for (const auto& p : g_peers) {
        if (!p.invader && p.vow == covenant::kSunlight && now() - p.last_seen <= 30.0) return true;
    }
    return false;
}

// A boss fell in the session we are in (our game paid its souls, or another player's did): the medals are settled
// kMedalWait later.
void boss_felled(int flag) {
    if (g_role == Role::None || g_invade || flag == g_medal_flag) return;
    if (g_medal_flag) return;  // one at a time: two bosses seconds apart are one fight
    g_medal_flag = flag;
    g_medal_at = now();
    g_medal_before = items::count(covenant::kSunlightMedal);
}

void medal_tick() {
    if (!g_medal_flag || now() - g_medal_at < kMedalWait) return;
    if (!game::in_game() || game::loading() || !game::player() || world::local_dead()) return;
    const int vow = covenant::vow();
    const int per = covenant::sunlight_medals(vow, sunlight_here());
    const int units = g_medal_units > 0 ? g_medal_units : 1;
    const int had = items::count(covenant::kSunlightMedal);
    const int own = std::max(0, had - g_medal_before);  // what the game's own script gave meanwhile
    const int want = std::max(0, per * units - own);
    LOG_INFO("[coop] Boss %d felled in a session: %ls, a Warrior of Sunlight here %s; %d Sunlight Medal(s) due, the "
             "game gave %d",
             g_medal_flag, covenant::vow_name(vow), sunlight_here() ? "yes" : "no", per * units, own);
    g_medal_flag = 0;
    g_medal_units = 0;
    if (want <= 0) return;
    const int given = give_up_to(covenant::kSunlightMedal, want);
    items::announce(items::kGoodsCategory, covenant::kSunlightMedal, given);
    if (given > 0) {  // (the game's own pop-up shows the medals: logged only, as the other rewards)
        LOG_INFO("[coop] %s", utf8(fmt(kMsgRewardBoss, std::to_wstring(given + own) + L" " +
                                                         covenant::item_name(covenant::kSunlightMedal, given + own)))
                                  .c_str());
    }
    if (given < want) {
        owe(covenant::kSunlightMedal, want - given);
        g_owed_retry_at = now() + 30.0;
        LOG_INFO("[coop] %d Sunlight Medal(s) did not fit in the inventory; tried again in 30 s", want - given);
    }
}

void apply_curse();
void curse_for(double seconds, const std::wstring& by, bool indicted);

// We invaded and a co-op player we killed indicted us: the game's own consequence (a sin point and its line,
// indict.cpp), and Prepare to Co-op's (2.8.0): the indicted are haunted. Our own world is cursed for CurseMinutes, as
// a Gravelord's curse would curse it.
void force_open(const wchar_t* line);

void indicted(const std::wstring& by) {
    indict::indicted_by(utf8(by));
    curse_for(60.0 * kCurseMinutes, by, true);
    force_open(nullptr);  // its time runs once we are home (curse_for's line says it)
}

// A curse another player lays on our own world, for SECONDS: a Gravelord Servant's Eye of Death (in the session,
// `by` named; or over the game's links, `by` empty), or an indictment (`indicted`).
void curse_for(double seconds, const std::wstring& by, bool indicted) {
    if (seconds <= 0) return;
    const bool running = curse_end() > now();
    if (indicted) {
        g_indict_until = std::max(g_indict_until, now() + seconds);  // a Gravelord's curse and its id stay as they are
    } else {
        g_curse_by = 0;  // the caller names a Gravelord Servant after this
        g_curse_by_name = by;
        g_curse_until = std::max(g_curse_until, now() + seconds);
    }
    apply_curse();
    g_last_state = 0;
    LOG_INFO("[coop] Our world is cursed for %.0f s (%s%s)%s", seconds,
             indicted ? "indicted by " : by.empty() ? "a Gravelord Servant's invitation over the game's links" :
                                                      "the Eye of Death of ",
             utf8(by).c_str(), running ? "; a curse was running already" : "");
    const std::wstring minutes = std::to_wstring(static_cast<int>(seconds / 60.0 + 0.5));
    if (indicted) {
        // One line for all of it (the curse and the forced opening, force_open says nothing more): up to 2.8.0's
        // tests four boxes came at once, and the invasion's end hid them (the user, 2026-11-27).
        say(fmt(fmt(kMsgCurseIndicted, by).c_str(), minutes));
        return;
    }
    say(by.empty() ? std::wstring(kMsgCurseFar) : fmt(kMsgCurseBy, by));
    say(fmt(kMsgCurseLasts, minutes));
}

std::wstring minutes_seconds(int s);  // below
void penalties_save();               // below

bool forced_open() { return g_forced_until > now(); }
// Our world takes invaders: AllowInvaders, or it must stay open to them (force_open).
bool invaders_allowed() { return g_cfg.allow_invaders || forced_open(); }
int forced_left() { return forced_open() ? static_cast<int>(std::ceil(g_forced_until - now())) : 0; }

// Our world must stay open for kForcedOpen more (a Gravelord's Eye of Death that cursed a world, an indictment).
void force_open(const wchar_t* line) {
    const bool was = forced_open();
    g_forced_until = std::max(g_forced_until, now() + kForcedOpen);
    LOG_INFO("[coop] Our world must stay open to invaders for %.0f s%s", g_forced_until - now(),
             was ? " (it had to already)" : "");
    if (now() < g_invade_open_at) {
        g_invade_open_at = 0;  // no InvasionCooldown while it must stay open
        publish_cooldown();
    }
    if (line) say(fmt(line, std::to_wstring(static_cast<int>(kForcedOpen / 60.0))));
    g_last_state = 0;
    penalties_save();
}

// True (and says why) when our world must stay open: closing it, joining another or invading from it waits.
bool refuse_while_forced() {
    if (!forced_open()) return false;
    say(fmt(kMsgStaysOpen, minutes_seconds(forced_left())));
    LOG_INFO("[coop] Our world must stay open for %d s more: refused", forced_left());
    return true;
}

void penalties_save();  // below

// Our world had to stay open, and we fell while invaders were in it (2.8.0): they did what our Eye of Death or our
// indictment called them for. The forced opening ends, and so does a curse that came with an indictment (one another
// Gravelord Servant laid on us still ends only with its time or with that Gravelord's defeat); from here on our world
// keeps the usual rules (AllowInvaders, the invader limit, InvasionCooldown once these invaders have gone).
void penalties_served() {
    const bool indict = g_indict_until > now();
    g_gravelording = false;
    LOG_INFO("[coop] We fell with invaders in our world while it had to stay open (%d s left): served%s", forced_left(),
             indict ? "; the indictment's curse ends too" : "");
    g_forced_until = 0;
    if (indict) g_indict_until = now();  // curse_tick lifts it (its disasters end unless a Gravelord's curse runs)
    say(kMsgPenaltyServed);
    g_last_state = 0;
    penalties_save();
}

// ---------------------------------------------------------------- curses and forced-open worlds, per character
// PTDE-Coop-Curses.txt beside the game, one line per character with time left: name, curse seconds, forced-open
// seconds, the Steam id and the name of whoever laid the curse.
struct Penalty {
    double curse_s = 0;
    double forced_s = 0;
    uint64_t by = 0;
    std::wstring by_name;
    double indict_s = 0;  // the indictment's curse
    bool gravelording = false;  // the forced opening is our own Eye of Death's (2.8.0)
};
std::map<std::wstring, Penalty> g_penalties;
bool g_penalties_loaded = false;

std::wstring penalties_path() {
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring dir(exe);
    const size_t slash = dir.find_last_of(L"\\/");
    return (slash == std::wstring::npos ? L"" : dir.substr(0, slash + 1)) + L"PTDE-Coop-Curses.txt";
}

std::wstring widen_utf8(const std::string& s) {
    wchar_t w[256] = {};
    if (s.empty() || MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w, 255) <= 0) return std::wstring();
    return w;
}

void penalties_load() {
    g_penalties_loaded = true;
    FILE* f = nullptr;
    if (_wfopen_s(&f, penalties_path().c_str(), L"rb") != 0 || !f) return;
    char line[1024];
    while (std::fgets(line, sizeof(line), f)) {
        std::vector<std::string> cols;
        std::string cur;
        for (const char* c = line; *c && *c != '\r' && *c != '\n'; ++c) {
            if (*c == '\t') {
                cols.push_back(cur);
                cur.clear();
            } else {
                cur.push_back(*c);
            }
        }
        cols.push_back(cur);
        if (cols.size() < 3) continue;
        const std::wstring name = widen_utf8(cols[0]);
        if (name.empty()) continue;
        Penalty pen;
        pen.curse_s = std::atof(cols[1].c_str());
        pen.forced_s = std::atof(cols[2].c_str());
        if (cols.size() > 3) pen.by = std::strtoull(cols[3].c_str(), nullptr, 10);
        if (cols.size() > 4) pen.by_name = widen_utf8(cols[4]);
        if (cols.size() > 5) pen.indict_s = std::atof(cols[5].c_str());
        if (cols.size() > 6) pen.gravelording = std::atoi(cols[6].c_str()) != 0;
        if (pen.curse_s > 0 || pen.forced_s > 0 || pen.indict_s > 0) g_penalties[name] = pen;
    }
    std::fclose(f);
    LOG_INFO("[coop] Curses and forced-open worlds: %zu character(s) with time left", g_penalties.size());
}

// The time left on our character (g_curse_owner) into the file.
void penalties_save() {
    if (!g_penalties_loaded) penalties_load();
    if (g_curse_owner.empty()) return;
    Penalty pen;
    pen.curse_s = g_curse_until > now() ? g_curse_until - now() : 0;
    pen.forced_s = forced_open() ? g_forced_until - now() : 0;
    pen.by = g_curse_by;
    pen.by_name = g_curse_by_name;
    pen.indict_s = g_indict_until > now() ? g_indict_until - now() : 0;
    pen.gravelording = g_gravelording && pen.forced_s > 0;
    if (pen.curse_s > 0 || pen.forced_s > 0 || pen.indict_s > 0) {
        g_penalties[g_curse_owner] = pen;
    } else if (!g_penalties.erase(g_curse_owner)) {
        return;  // nothing was kept, nothing to write
    }
    FILE* f = nullptr;
    if (_wfopen_s(&f, penalties_path().c_str(), L"wb") != 0 || !f) {
        LOG_ERROR("[coop] PTDE-Coop-Curses.txt could not be written");
        return;
    }
    for (const auto& e : g_penalties) {
        std::fprintf(f, "%s\t%.0f\t%.0f\t%llu\t%s\t%.0f\t%d\r\n", utf8(e.first).c_str(), e.second.curse_s,
                     e.second.forced_s, static_cast<unsigned long long>(e.second.by), utf8(e.second.by_name).c_str(),
                     e.second.indict_s, e.second.gravelording ? 1 : 0);
    }
    std::fclose(f);
}

// Another character stands at home: what was left on theirs.
void penalties_take(const std::wstring& name) {
    if (!g_penalties_loaded) penalties_load();
    g_curse_until = 0;
    g_forced_until = 0;
    g_curse_by = 0;
    g_curse_by_name.clear();
    g_indict_until = 0;
    g_gravelording = false;
    const auto it = g_penalties.find(name);
    if (it == g_penalties.end()) return;
    const Penalty& pen = it->second;
    if (pen.curse_s > 0) {
        g_curse_until = now() + pen.curse_s;
        g_curse_by = pen.by;
        g_curse_by_name = pen.by_name;
    }
    if (pen.indict_s > 0) g_indict_until = now() + pen.indict_s;
    const double left = std::max(pen.curse_s, pen.indict_s);
    if (left > 0) {
        LOG_INFO("[coop] This character's world is still cursed: %.0f s left (a Gravelord's %.0f s, an indictment's "
                 "%.0f s)", left, pen.curse_s, pen.indict_s);
        say(fmt(kMsgCurseRemains, minutes_seconds(static_cast<int>(left))));
    }
    if (pen.forced_s > 0) {
        g_forced_until = now() + pen.forced_s;
        g_gravelording = pen.gravelording;
        LOG_INFO("[coop] This character's world must stay open: %.0f s left", pen.forced_s);
    }
}

// The curse's and the forced opening's time runs only while we stand in our own world; our world opens again by
// itself while it must stay open; the time left is written down every 30 s.
void penalties_tick() {
    static double last = 0;
    static double opened_at = 0;
    static double saved_at = 0;
    const double t = now();
    const double dt = last > 0 ? t - last : 0;
    last = t;
    const bool home = game::in_game() && !game::loading() && game::own_world() && g_role != Role::Guest;
    if (!home && dt > 0) {
        if (g_curse_until > t) g_curse_until += dt;
        if (g_indict_until > t) g_indict_until += dt;
        if (g_forced_until > t) g_forced_until += dt;
    }
    if (g_forced_until > 0 && t >= g_forced_until) {
        g_forced_until = 0;
        g_gravelording = false;
        LOG_INFO("[coop] Our world no longer has to stay open");
        say(kMsgForcedOver);
        g_last_state = 0;
        penalties_save();
    }
    // (not while our group invasion or a covenant's summon is on its way out: its close comes before its knock)
    if (forced_open() && g_role == Role::None && home && game::player() && !world::local_dead() &&
        g_group.phase == GroupPhase::None && g_cov_go == 0 &&
        (opened_at == 0 || t - opened_at > 30.0)) {  // (again only after 30 s: a lobby Steam would not make)
        opened_at = t;
        LOG_INFO("[coop] Our world must stay open (%d s left): it opens", forced_left());
        // Shown three times, 4 s apart, the first time it opens for this penalty (again after we were away), so it
        // is not lost among the game's own messages as we come home.
        static double flashed_for = 0;
        if (g_forced_until != flashed_for) {
            flashed_for = g_forced_until;
            const std::wstring left = minutes_seconds(forced_left());
            flash(g_indict_until > t ? fmt(kMsgIndictedHome, left) : fmt(kMsgForcedOpenNow, left));
        }
        g_open_quiet = true;
        host();
    }
    if ((curse_end() > t || forced_open()) && t - saved_at > 30.0) {
        saved_at = t;
        penalties_save();
    }
}

void curse_tick() {
    // A Gravelord Servant's invitation over the game's own links (netlog.cpp): the first starts the curse, and the
    // ones its game sends again while it holds its sign start no other until that curse has passed and as long again.
    if (g_nito_seen.exchange(0) > 0 && now() >= g_nito_quiet_until && game::in_game() && !game::loading()) {
        g_nito_quiet_until = now() + 2.0 * 60.0 * kCurseMinutes;
        curse_for(60.0 * kCurseMinutes, std::wstring(), false);
        penalties_save();
    }
    penalties_tick();
    // A curse lifted while we were away (we defeated the Gravelord Servant in their world): its disaster flags are
    // saved in our own world and would bring the black phantoms back for 600 s, so they are cleared once we stand at
    // home again.
    const bool home = game::in_game() && !game::loading() && game::own_world() && g_role != Role::Guest;
    if (g_curse_end_owed && home) {
        g_curse_end_owed = false;
        if (!g_own_curse && curse_end() <= 0 && rules::disasters_active()) {
            LOG_INFO("[coop] Home again after the curse passed: its disasters end");
            rules::end_disasters(false);
        }
    }
    bool ended = false;
    if (g_curse_until > 0 && now() >= g_curse_until) {
        g_curse_until = 0;
        g_curse_by = 0;
        g_curse_by_name.clear();
        ended = true;
    }
    if (g_indict_until > 0 && now() >= g_indict_until) {
        g_indict_until = 0;
        ended = true;
    }
    if (!ended) return;
    apply_curse();
    g_last_state = 0;
    penalties_save();
    if (curse_end() > 0) {
        LOG_INFO("[coop] One curse on our world has passed; the other runs for %.0f s more", curse_end() - now());
        return;
    }
    LOG_INFO("[coop] The curse laid on our world has passed%s", g_own_curse ? " (the Cursed Pendant's stays)" : "");
    if (!g_own_curse) {
        say(kMsgCursePassed);
        if (home) {
            rules::end_disasters(false);
        } else {
            g_curse_end_owed = true;
        }
    }
}

// ---------------------------------------------------------------- a death keeps the world's dead
// While a co-op teammate is down (fallen, on the way to their bonfire, or loading there), the host sends a fallen
// guest its list of the world's dead characters, and a guest sends a fallen host its own, each time it changes: the
// reload of the one who fell keeps them dead (deadlist.cpp). Older versions ignore the message (their reload then
// brings the world's dead back in their game, as before).
uint32_t list_hash(const std::vector<uint8_t>& v) {
    uint32_t h = 2166136261u;
    for (uint8_t b : v) h = (h ^ b) * 16777619u;
    return h ? h : 1;
}

void share_dead_lists() {
    static double at = 0;
    if (now() - at < 0.5) return;
    at = now();
    if (g_role == Role::None || g_invade || !g_lobby || game::loading() || !game::player() || world::local_dead()) {
        return;
    }
    if (g_role == Role::Guest && g_step != Step::InWorld) return;
    const std::vector<party::Remote> members = party::remotes();
    std::vector<uint8_t> msg, hurt_msg;
    uint32_t hash = 0, hurt_hash = 0;
    bool built = false;
    for (auto& p : g_peers) {
        if (!coop_member(p, members) || !p.dead || (g_role == Role::Guest && p.id != g_host)) {
            p.dead_list_sent = 0;
            p.hurt_list_sent = 0;
            continue;
        }
        if (!built) {
            built = true;
            const std::vector<uint8_t> list = deadlist::build();
            if (list.empty()) return;
            Header h{kMagic, kDeadList};
            msg.resize(sizeof(h) + list.size());
            std::memcpy(msg.data(), &h, sizeof(h));
            std::memcpy(msg.data() + sizeof(h), list.data(), list.size());
            hash = list_hash(list);
            // Their reload puts back the health of the enemies hurt here (1.3.0; older games ignore it).
            const std::vector<uint8_t> hurt = deadlist::build_hurt();
            if (!hurt.empty()) {
                Header hh{kMagic, kHurtList};
                hurt_msg.resize(sizeof(hh) + hurt.size());
                std::memcpy(hurt_msg.data(), &hh, sizeof(hh));
                std::memcpy(hurt_msg.data() + sizeof(hh), hurt.data(), hurt.size());
                hurt_hash = list_hash(hurt);
            }
        }
        if (p.dead_list_sent != hash &&
            send_msg(p.id, msg.data(), static_cast<uint32_t>(msg.size()), true)) {
            p.dead_list_sent = hash;
        }
        if (!hurt_msg.empty() && p.hurt_list_sent != hurt_hash &&
            send_msg(p.id, hurt_msg.data(), static_cast<uint32_t>(hurt_msg.size()), true)) {
            p.hurt_list_sent = hurt_hash;
        }
    }
}

// ---------------------------------------------------------------- NPC phantoms (summons.cpp)
// The co-op guests' summons as their games reported them, one per NPC (summons.cpp takes each into our party).
std::vector<summons::Phantom> guests_npcs() {
    std::vector<summons::Phantom> out;
    auto same = [](const summons::Phantom& a, const summons::Phantom& b) {
        return a.entity >= 0 ? a.entity == b.entity : a.handle == b.handle;
    };
    for (uint64_t id : g_admitted) {
        const auto it = g_guest_npcs.find(id);
        if (it == g_guest_npcs.end() || peer_is_invader(id)) continue;
        for (const summons::Phantom& ph : it->second) {
            if (std::none_of(out.begin(), out.end(), [&](const auto& o) { return same(o, ph); })) out.push_back(ph);
        }
    }
    return out;
}

// Host: the NPC phantoms in our party go to every admitted player (co-op guests and invaders) when they change and
// every 3 s while there are any; an empty list once when the last has gone.
std::vector<uint8_t> g_npc_sent;
double g_npc_sent_at = 0;

// Our list as it stands (ours, the guests' summons among them once our party holds them, then those it does not
// hold yet), sent when it changed or every 3 s while there are any; `at_once`: sent now whatever it is (a team
// wipe's dismissal, just before our load: we send nothing while loading, and the others would rebuild the
// phantoms from the list they hold).
void publish_npc_list(bool at_once) {
    NpcPhantomsMsg m{};
    fill_header(&m, kNpcPhantoms);
    // Ours, the guests' summons among them once our party holds them; then those it does not hold yet.
    summons::set_guest_summons(guests_npcs());
    std::vector<summons::Phantom> list = summons::ours();
    const std::vector<summons::Phantom> pending = summons::guest_summons_pending();
    list.insert(list.end(), pending.begin(), pending.end());
    for (const summons::Phantom& ph : list) {
        if (m.count >= kNpcPhantomsMax) break;
        auto& e = m.p[m.count++];
        e.entity = ph.entity;
        e.handle = ph.handle;
        e.kind = ph.kind;
        e.f1 = ph.f1;
        e.f2 = ph.f2;
    }
    const auto* bytes = reinterpret_cast<const uint8_t*>(&m);
    const std::vector<uint8_t> now_bytes(bytes, bytes + sizeof(m));
    const bool changed = now_bytes != g_npc_sent;
    if (!at_once && !changed && (m.count == 0 || now() - g_npc_sent_at < 3.0)) return;
    if (changed) {
        static std::string logged = "none";
        std::string ids;
        for (int i = 0; i < m.count; ++i) ids += (ids.empty() ? "" : " ") + std::to_string(m.p[i].entity);
        if (ids.empty()) ids = "none";
        if (ids != logged) LOG_INFO("[coop] Our NPC phantoms: %s%s", ids.c_str(), at_once ? " (sent at once)" : "");
        logged = ids;
    }
    g_npc_sent = now_bytes;
    g_npc_sent_at = now();
    for (uint64_t id : g_admitted) {
        if (!is_lost(id)) send_msg(id, &m, sizeof(m), true);
    }
}

void host_npc_tick() {
    static double polled = 0;
    if (now() - polled < 0.5 || !game::in_game() || game::loading() || !game::own_world()) return;
    polled = now();
    publish_npc_list(false);
}

std::vector<summons::Phantom> npc_list(const uint8_t* data, uint32_t size) {
    NpcPhantomsMsg m{};
    std::memcpy(&m, data, std::min<size_t>(size, sizeof(m)));
    std::vector<summons::Phantom> list;
    for (int i = 0; i < m.count && i < kNpcPhantomsMax; ++i) {
        summons::Phantom ph;
        ph.entity = m.p[i].entity;
        ph.handle = m.p[i].handle;
        ph.kind = m.p[i].kind;
        ph.f1 = m.p[i].f1;
        ph.f2 = m.p[i].f2;
        list.push_back(ph);
    }
    return list;
}

void on_npc_phantoms(const uint8_t* data, uint32_t size) { summons::note_host_list(npc_list(data, size)); }

// A co-op guest: the NPC phantoms our own game summoned (a sign touched in our game, a black sign's invader) go to
// the host when they change and every 3 s while there are any; an empty list once when the last has gone. A host
// before 1.4.0 ignores them: it has a summon of ours only if its game had that NPC loaded when our packet 48 came.
std::vector<uint8_t> g_mine_sent;
double g_mine_sent_at = 0;

void guest_npc_tick() {
    static double polled = 0;
    if (now() - polled < 0.5 || !g_host) return;
    polled = now();
    NpcPhantomsMsg m{};
    fill_header(&m, kNpcSummons);
    for (const summons::Phantom& ph : summons::mine()) {
        if (m.count >= kNpcPhantomsMax) break;
        auto& e = m.p[m.count++];
        e.entity = ph.entity;
        e.handle = ph.handle;
        e.kind = ph.kind;
        e.f1 = ph.f1;
        e.f2 = ph.f2;
    }
    const auto* bytes = reinterpret_cast<const uint8_t*>(&m);
    const std::vector<uint8_t> now_bytes(bytes, bytes + sizeof(m));
    const bool changed = now_bytes != g_mine_sent;
    if (!changed && (m.count == 0 || now() - g_mine_sent_at < 3.0)) return;
    if (changed && (m.count > 0 || !g_mine_sent.empty())) {
        std::string ids;
        for (int i = 0; i < m.count; ++i) ids += (ids.empty() ? "" : " ") + std::to_string(m.p[i].entity);
        LOG_INFO("[coop] The NPC phantoms we summoned, for the host: %s", ids.empty() ? "none" : ids.c_str());
    }
    g_mine_sent = now_bytes;
    g_mine_sent_at = now();
    send_to(g_host, m);
}


// ---------------------------------------------------------------- a team wipe reloads every game at once
// After a team wipe every game reloads its world, and the boss and the enemies start over as in single player, but
// only if no game is in its new world while another is still in the old one: the network goes on following the old
// world's game for an enemy, and the new world's flags go into the old one (docs: "A team wipe reloads every game
// at once"). So the respawn warps wait for each other (world.cpp holds WarpNextStageKick after "YOU DIED"). Each
// player reports where its respawn is for the death it reports: kRespawnNone (not at the warp yet), kRespawnWaiting
// (at the warp, waiting for the team), kRespawnWent (the warp went; until they stand in the world again). The host
// waits for every fallen guest still at kRespawnNone; a guest waits for the host's kRespawnWent. Each change is a
// message (kTeamRespawn), and the player report repeats it every second, also through the load.
constexpr uint32_t kRespawnNone = 0, kRespawnWaiting = 1, kRespawnWent = 2;
// With "went" (message and report): that reload keeps the world's dead (deadlist.cpp); without, it starts the world
// over. A later death's reload follows it (wipe_reload).
constexpr uint32_t kRespawnKept = 0x10, kRespawnPhase = 0x0F;
constexpr double kHostWait = 15.0;   // the host waits this long for the guests' deaths to reach their warp
constexpr double kGuestWait = 25.0;  // a guest waits this long for the host's warp (a host gone silent)
uint32_t g_respawn = kRespawnNone;   // ours, for our current death
bool g_respawn_kept = false;         // our current death's reload keeps the world's dead
bool g_respawn_waiting = false;
double g_respawn_since = 0;
double g_respawn_told = 0;  // guest: when we last told the host our warp waits
// Guest: when the host last said its warp went (message or player report). Kept apart from the host's phase, which
// its first report after standing up sets back to none: both can arrive in one poll, after a stall.
double g_host_went_at = -100;
// A rest after a lost boss fight (world.cpp): living players' worlds reload at their bonfires, as the fallen's do,
// all at once (set_reset_phase). A fallen player waits as long as a teammate who reports a pending reload is heard
// from (coop_member: within 10 s), however long that teammate stays in the bonfire menu; that teammate is told so.
uint8_t g_reset = kResetNone;  // our reload
uint32_t g_rest_id = 0;        // the last rest this game took (ours or another player's): kRest's value
bool g_reset_hold = false;     // our respawn waits for teammates' reloads

// Every other co-op player has fallen (and there is one). The dead stay dead in their reports until their
// respawned character exists (send_info), so a wipe lasts through the loads.
bool team_wiped() {
    const std::vector<party::Remote> members = party::remotes();
    int n = 0;
    for (const auto& p : g_peers) {
        if (!coop_member(p, members)) continue;
        if (!p.dead) return false;
        ++n;
    }
    return n > 0;
}

// A living co-op teammate whose world's reload after a lost boss fight is at least at `phase`.
const PeerInfo* resetting_mate(uint8_t phase) {
    const std::vector<party::Remote> members = party::remotes();
    for (const auto& p : g_peers) {
        if (coop_member(p, members) && !p.dead && p.reset >= phase) return &p;
    }
    return nullptr;
}

void host_lizards_back(const char* why);  // below

// A player's report for their current death: it only moves forward (None -> Waiting -> Went) until they live again.
void note_peer_respawn(PeerInfo* p, uint32_t value) {
    const uint32_t phase = value & kRespawnPhase;
    if (!p || !p->dead || phase <= p->respawn || phase > kRespawnWent) return;
    p->respawn = phase;
    if (phase != kRespawnWent) return;
    p->went_kept = (value & kRespawnKept) != 0;
    if (!p->went_kept) p->went_over_at = now();
    if (p->went_kept) host_lizards_back("a guest's respawn");
}

// Host: the fallen co-op guests that will say where their respawn is, and the ones of them not at their warp yet.
// A guest whose warp already went for this death (it died alone, or gave up waiting) is not waited for.
void respawn_guests(int* fallen, std::vector<const PeerInfo*>* not_ready) {
    const std::vector<party::Remote> members = party::remotes();
    for (const auto& p : g_peers) {
        if (!coop_member(p, members) || !p.team_respawn || !p.dead || p.respawn == kRespawnWent) continue;
        ++*fallen;
        if (p.respawn == kRespawnNone && not_ready) not_ready->push_back(&p);
    }
}

void respawn_signal(uint32_t phase) {
    g_respawn = phase;
    Simple m{};
    fill_header(&m, kTeamRespawn);
    m.value = phase | (phase == kRespawnWent && g_respawn_kept ? kRespawnKept : 0);
    if (g_role == Role::Host) {
        broadcast(m);
        if (phase == kRespawnWent && g_respawn_kept) host_lizards_back("our respawn");
    } else if (g_host) {
        send_to(g_host, m);
        g_respawn_told = now();
    }
}

// The world we stand in decides which curse the tendency tests see: ours at home, the host's in another player's
// world. Deciding by the world and not by the role keeps the host's curse out of a joiner's own world in the
// seconds between the host's answer and the warp, and ours out of the host's world on the way home.
void apply_curse() {
    const bool own = g_own_curse || curse_end() > now();
    rules::state().infection = game::own_world() ? own : g_host_curse;
}

void reset_rules() {
    // Our own curse outlives the session; it is lifted only with the pendant. A guest has nothing to clean up: its
    // copy of the host's world is dropped when it goes home, and the disaster flags set there are never copied into
    // its own world (rules.cpp, kDisasterFlags).
    rules::state() = rules::State{};
    g_host_curse = false;
    apply_curse();
}

void note_invasion_over();  // below

void test_forget(uint64_t id);  // below (infohold)

void finish(const std::wstring& why) {
    note_invasion_over();
    test_forget(0);
    if (!why.empty()) say(why);
    knell::left_session("the session ended");
    // A host closing its world over an invader: that invasion is over too (InvasionCooldown).
    const std::vector<uint64_t> invaders = g_invaders_in;
    for (uint64_t id : invaders) invasion_over(id);
    g_invaders_in.clear();
    g_fights_arrived = g_fights_fallen = g_fights_lost = 0;  // the census counts each opening of the world
    g_fights_down = false;
    g_group_holds.clear();  // places held for a group that was to invade our world (1.6.0)
    if (g_lobby) steam::leave_lobby(g_lobby);
    for (const auto& p : g_peers) steam::close(p.id);
    g_lobby = 0;
    g_host = 0;
    g_role = Role::None;
    g_invade = false;
    if (g_group.phase == GroupPhase::None) g_dragon = false;  // (a host's group invasion goes on after this finish)
    if (g_protect) g_protect_next = now() + 60.0;  // no new call for a minute after one ended, however it did
    g_protect = false;
    g_protect_quiet = false;
    // A Forest Hunter's summon that found a world: no new one for two minutes after it ended.
    if (g_forest && !g_forest_quiet) g_forest_next = now() + 120.0;
    g_forest = false;
    g_forest_quiet = false;
    g_test_target.clear();
    g_pending.clear();
    g_peers.clear();
    g_admitted.clear();
    g_lost.clear();
    g_p2p_failed.clear();
    g_host_heard = 0;
    g_seen_rules = g_seen_infection = g_seen_taunt = -1;
    g_homeward_at = 0;
    g_homeward_by = 0;
    g_host_homeward = false;
    g_host_vicinity = false;
    g_homeward_asked = 0;
    g_follow_bonfire = -1;
    g_bone_owed = false;
    g_host_net_rate = 0;
    g_host_seal_fogs = false;
    if (g_host_scaling) world::set_host_scaling(nullptr);
    g_host_scaling = false;
    g_follow_travel = -1;
    g_travel_bonfire = -1;
    g_travel_asked = 0;
    g_host_world_known = false;
    g_host_keys.clear();
    g_world_sent.clear();
    rules::set_host_world(false, false, 0);
    g_guest_bonfire = -1;
    g_arrival_lines.clear();  // not shown before the session ended: no longer news
    // A join's stand at the host's bonfire armed for a load that never came (a join left before its load): the next
    // load at home took it for the join's (xplay15b: "Joined: this load (map 00000000, our own world) is not ...").
    rules::arm_join_bonfire(-1);
    g_cut_map = -1;
    g_cut_own_map = -1;
    g_cut_follow_map = -1;
    g_close_at = 0;
    g_close_left = false;
    g_close_forced = false;
    g_invade_won = false;
    g_invade_won_at = 0;
    g_won_host_seen = false;
    g_revenge_asks.clear();
    g_invade_lost = false;
    g_team_fell = false;
    g_respawn_waiting = false;
    g_reset_hold = false;
    g_reset = kResetNone;
    g_respawn = kRespawnNone;
    g_host_went_at = -100;
    g_away_since = 0;
    g_hidden = false;
    g_worlds.clear();
    g_world_tries = 0;
    g_world_wait = 0;
    g_world_ours.clear();
    reset_rules();
    set_step(Step::Idle);
    g_settle_until = now() + 20.0;
}

PlayerEvent player_event(MsgType type, uint64_t who, bool invader, const std::string& name) {
    PlayerEvent e{};
    fill_header(&e, type);
    e.who = who;
    e.invader = invader ? 1 : 0;
    strncpy_s(e.name, name.c_str(), _TRUNCATE);
    return e;
}

// ---------------------------------------------------------------- host
void publish_invader_places();
void publish_world_levels();

void host_open_lobby() {
    set_step(Step::HostLobby);
    const int room = std::min(250, std::max(kLobbyRoom, g_cfg.max_players + kLobbySpare));
    steam::create_lobby(room, [](bool ok, uint64_t lobby) {
        if (!ok) {
            finish(kMsgHostTimeout);
            return;
        }
        g_lobby = lobby;
        steam::set_lobby_data(lobby, "ptdesc", "1");
        steam::set_lobby_data(lobby, kLobbyKeyEdition, kEditionRemastered);  // D3
        steam::set_lobby_data(lobby, kLobbyKeyXplay, std::to_string(crossplay::kXplay).c_str());  // D48
        steam::set_lobby_data(lobby, kLobbyKeyCrossProtocol, std::to_string(kProtocolCrossPlay).c_str());
        steam::set_lobby_data(lobby, "ptdesc_ver", kLegacyProtocol);
        steam::set_lobby_data(lobby, "ptdesc_proto", std::to_string(g_protocol).c_str());
        steam::set_lobby_data(lobby, "ptdesc_mod", g_version.c_str());
        steam::set_lobby_data(lobby, "ptdesc_key", g_key.c_str());
        steam::set_lobby_data(lobby, "ptdesc_name", steam::persona(steam::self()).c_str());
        // 2.8.0: the host's Steam id (Steam tells a lobby's owner only to its members): the cursed find the Gravelord
        // Servant's world by it.
        steam::set_lobby_data(lobby, "ptdesc_host", std::to_string(steam::self()).c_str());
        steam::set_lobby_data(lobby, "ptdesc_invade", invaders_allowed() ? "1" : "0");
        g_invade_open = invaders_allowed();
        steam::set_lobby_data(lobby, "ptdesc_taunt", "0");  // stays 0: see kFingersWeight
        steam::set_lobby_data(lobby, "ptdesc_fingers", "0");
        steam::set_lobby_data(lobby, "ptdesc_boss", "0");
        steam::set_lobby_data(lobby, "ptdesc_items", g_cfg.share_items ? "1" : "0");
        steam::set_lobby_joinable(lobby, true);
        publish_cooldown();  // a cooldown from our last session goes on
        publish_invader_places();
        publish_world_levels();
        g_away_since = 0;
        g_hidden = false;
        g_lobby_reconnects = steam::reconnects();
        g_game_session_last = game::session_state();
        g_game_session_lost = false;
        auto& st = rules::state();
        st.active = true;
        st.host = true;
        set_step(Step::Hosting);
        LOG_INFO("[coop] Hosting a co-op session (lobby %016llx)", static_cast<unsigned long long>(lobby));
        if (!g_open_quiet) say(kMsgWorldOpen);
        g_open_quiet = false;
    });
}

void host_ensure_game_session() {
    const int state = game::session_state();
    if (g_game_session_last == 3 && state != 3 && !g_game_session_lost) {
        g_game_session_lost = true;
        LOG_INFO("[coop] The game's own session was lost while we host (state %d)", state);
    }
    g_game_session_last = state;
    if (state == 3) return;
    if (!game::in_game() || !game::own_world()) return;
    if (state == 2 || state == 5) {
        // a failed attempt: clear it so a new one can start
        rules::state().leaving = true;
        game::leave_session();
        rules::state().leaving = false;
        return;
    }
    if (state != 0) return;
    if (now() - g_last_create < 5.0) return;
    g_last_create = now();
    // As for a join (guest_on_welcome): the lone-member timer of a session we left a moment ago must not end this one.
    if (const float left = game::stop_idle_timer()) {
        LOG_INFO("[coop] The game's timer from our last session had %.1f s left: stopped before our new one", left);
    }
    const bool ok = game::create_session(game::map_id(), 55.0f);
    LOG_INFO("[coop] Game session %s (map %08X)", ok ? "starting" : "could not start", game::map_id());
}

// Host: the co-op guests in our world, the ones host_answer admitted. A joiner's hello puts them in g_peers before
// the answer, and one told kBusy (we spectate, or we are between maps) knocks again every few seconds without
// getting in: counted, they kept an invasion from ending after every co-op player had fallen (coop_team_down
// needs this many) and enemies scaled for a player who was not here.
int coop_guest_count() {
    int n = 0;
    for (const auto& p : g_peers) {
        if (!p.invader && admitted(p.id) && now() - p.last_seen <= 10.0) ++n;
    }
    return n;
}

// ---------------------------------------------------------------- the invader limit (1.6.0)
// The user's design: our world takes at most as many invaders at once as it has co-op players (the host and the co-op
// guests: N) plus ExtraInvaders, which is 1 at the least, so never fewer than N + 1: a host alone meets two invaders at
// most, a party of three four. ExtraInvaders raises it for larger groups of invaders; it cannot lower it. Fallen
// invaders who spectate a standing one keep their places (team invasions, 1.3.0), and so do the places held for a group
// that asked (kGroupAsk). MaxPlayers still holds for everyone together. Older hosts keep no such limit, so groups invade
// only worlds of 1.6.0 or later.

// The places of a hold whose players came in are taken (they count as invaders here now); a hold none of whose players
// came within kGroupHoldFor is given up.
void prune_group_holds() {
    for (auto& g : g_group_holds) {
        g.ids.erase(std::remove_if(g.ids.begin(), g.ids.end(), [](uint64_t id) { return admitted(id); }), g.ids.end());
    }
    g_group_holds.erase(std::remove_if(g_group_holds.begin(), g_group_holds.end(),
                                       [](const GroupHold& g) {
                                           if (g.ids.empty()) return true;
                                           if (now() < g.until) return false;
                                           LOG_INFO("[coop] The %zu invader place(s) held for %s's group are given up "
                                                    "(they did not come within %.0f s)",
                                                    g.ids.size(), steam::persona(g.leader).c_str(), kGroupHoldFor);
                                           return true;
                                       }),
                        g_group_holds.end());
}

// A place is held for this player.
bool holds_place(uint64_t id) {
    prune_group_holds();
    for (const auto& g : g_group_holds) {
        if (std::find(g.ids.begin(), g.ids.end(), id) != g.ids.end()) return true;
    }
    return false;
}

// The places held for players who have not come in yet, `except`'s own not counted.
int held_places(uint64_t except) {
    prune_group_holds();
    int n = 0;
    for (const auto& g : g_group_holds) {
        for (uint64_t id : g.ids) n += id != except ? 1 : 0;
    }
    return n;
}

// The invaders in our world (admitted and heard from lately, fallen ones too), `except` not counted.
int invaders_here(uint64_t except) {
    int n = g_test_invader;
    for (const auto& p : g_peers) {
        if (p.invader && p.id != except && admitted(p.id) && now() - p.last_seen <= 10.0) ++n;
    }
    return n;
}

// The most invaders our world takes at once.
// 2.8.0: none while our world must stay open (force_open): MaxPlayers alone limits the invaders then.
int invader_cap() { return forced_open() ? kMaxSessionPlayers : 1 + coop_guest_count() + g_cfg.extra_invaders; }

// The players our session can hold with a joiner whose game holds `joiner_max`: every game in the session needs room
// for everyone (MaxPlayers, players.cpp). `in_session` gets the players in it: us and everyone admitted but `except`.
int session_room(int joiner_max, uint64_t except, int* in_session) {
    int n = 1;
    int room = std::min(g_cfg.max_players, joiner_max);
    for (uint64_t id : g_admitted) {
        if (id == except) continue;
        ++n;
        int theirs = 4;
        for (const PeerInfo& q : g_peers) {
            if (q.id == id && q.max_players > 0) theirs = q.max_players;
        }
        room = std::min(room, theirs);
    }
    *in_session = n;
    return room;
}

// How many more invaders our world takes now, by the invader limit and by MaxPlayers, the held places taken off: our
// lobby says it ("ptdesc_inv_room"), so that a search of 1.6.0 passes over a world without room (a group's, one
// without room for all of it).
int invader_places() {
    int in_session = 1;
    const int room = session_room(g_cfg.max_players, 0, &in_session);
    const int held = held_places(0);
    const int by_limit = invader_cap() - invaders_here(0) - held;
    const int by_room = room - in_session - held;
    return std::max(0, std::min(by_limit, by_room));
}

// Our world's numbers for searches (2.0.0, "ptdesc_counts"): the players in the session (us and everyone admitted),
// the co-op players (us and the guests), the invaders, the places held for a group on its way, our MaxPlayers, the
// players the session holds now (MaxPlayers, lowered by any game in it that holds fewer) and ExtraInvaders, as seven
// numbers. A search names each world it finds with them, and says why one cannot take an invader: until 2.0.0 the
// invader only learned how many worlds were full (2026-11-15: the user's searches passed over a full world seven times
// in two days, and nothing told whose it was or why).
std::string world_counts() {
    int in_session = 1;
    const int room = session_room(g_cfg.max_players, 0, &in_session);
    char b[64];
    std::snprintf(b, sizeof(b), "%d %d %d %d %d %d %d", in_session, 1 + coop_guest_count(), invaders_here(0),
                  held_places(0), g_cfg.max_players, room, g_cfg.extra_invaders);
    return b;
}

// Our world's editions for the usage census (2.9.0, "ptdesc_editions"; a world lobby's "ptdesc_edition" names only its
// host's): the players in the session, us and everyone admitted as in world_counts' first number, on PTDE and on
// Remastered, "<ptde> <remastered>". Each player's game as we heard it: g_peer_game (their hello), else PeerInfo.game
// (their Info; the arrival lines' tag). One not heard yet is in neither number until it is heard (no game of 2.8.0 or
// older comes into a Remastered world): the two can sum to less than the session for a moment.
std::string world_editions() {
    int ptde = 0, remastered = 1;  // us
    for (uint64_t id : g_admitted) {
        uint8_t game = kGameUnknown;
        const auto it = g_peer_game.find(id);
        if (it != g_peer_game.end()) {
            game = it->second;
        } else {
            for (const PeerInfo& q : g_peers) {
                if (q.id == id && q.game != kGameUnknown) game = q.game;
            }
        }
        if (game == kGameRemastered) {
            ++remastered;
        } else if (game != kGameUnknown) {
            ++ptde;
        }
    }
    char b[24];
    std::snprintf(b, sizeof(b), "%d %d", ptde, remastered);
    return b;
}

void publish_invader_places() {
    static uint64_t lobby = 0;
    static int last = -1;
    static std::string last_counts;
    static std::string last_editions;
    if (!g_lobby) return;
    const int n = invader_places();
    const std::string counts = world_counts();
    const std::string editions = world_editions();
    if (lobby == g_lobby && n == last && counts == last_counts && editions == last_editions) return;
    if (lobby != g_lobby || n != last) steam::set_lobby_data(g_lobby, "ptdesc_inv_room", std::to_string(n).c_str());
    if (lobby != g_lobby || counts != last_counts) steam::set_lobby_data(g_lobby, "ptdesc_counts", counts.c_str());
    if (lobby != g_lobby || editions != last_editions) {
        steam::set_lobby_data(g_lobby, "ptdesc_editions", editions.c_str());
    }
    lobby = g_lobby;
    last = n;
    last_counts = counts;
    last_editions = editions;
}

// A found world's numbers ("ptdesc_counts"); `known` false for a host of 1.10.0 or older, which publishes none.
struct WorldCounts {
    bool known = false;
    int players = 0, coop = 0, invaders = 0, held = 0, max = 0, room = 0, extra = 0;
};

WorldCounts lobby_counts(uint64_t lobby) {
    WorldCounts c;
    const std::string s = steam::lobby_data(lobby, "ptdesc_counts");
    c.known = !s.empty() && sscanf_s(s.c_str(), "%d %d %d %d %d %d %d", &c.players, &c.coop, &c.invaders,
                                        &c.held, &c.max, &c.room, &c.extra) == 7;
    return c;
}

// A found world in words for the log: whose, its version, and its numbers.
std::string describe_world(uint64_t lobby) {
    std::string name = steam::lobby_data(lobby, "ptdesc_name");
    if (name.empty()) name = steam::persona(steam::lobby_owner(lobby));
    const PeerVersion v = lobby_version(lobby);
    const std::string ver = v.mod.empty() ? "protocol " + std::to_string(v.protocol) : v.mod;
    const WorldCounts c = lobby_counts(lobby);
    const std::string held = c.held > 0 ? ", " + std::to_string(c.held) + " place(s) held for a group" : "";
    char b[320];
    if (!c.known) {
        std::snprintf(b, sizeof(b), "%s's world (%s; its numbers are not published before 2.0.0)", name.c_str(),
                      ver.c_str());
    } else {
        std::snprintf(b, sizeof(b),
                      "%s's world (%s): %d player(s) in it (%d co-op, %d invader(s)%s), MaxPlayers %d (it holds %d "
                      "now), ExtraInvaders %d",
                      name.c_str(), ver.c_str(), c.players, c.coop, c.invaders, held.c_str(), c.max, c.room,
                      c.extra);
    }
    return b;
}

// Why a found world takes no invader now, from its numbers: its invader limit (its co-op players plus ExtraInvaders)
// or its size (MaxPlayers, or a game in it that holds fewer), or both.
std::string why_full(uint64_t lobby) {
    const WorldCounts c = lobby_counts(lobby);
    if (!c.known) return "no invader places (an older host does not say why)";
    const int limit = c.coop + std::max(1, c.extra);
    const bool by_limit = c.invaders + c.held >= limit;
    const bool by_room = c.players + c.held >= c.room;
    char b[200];
    if (by_room && !by_limit) {
        std::snprintf(b, sizeof(b), "full: %d of the %d players it holds%s", c.players + c.held, c.room,
                      c.room < c.max ? " (a game in it holds fewer than its MaxPlayers)" : "");
    } else if (by_limit && !by_room) {
        std::snprintf(b, sizeof(b), "at its invader limit: %d invader(s)%s, the limit %d (%d co-op + ExtraInvaders %d)",
                      c.invaders + c.held, c.held > 0 ? " with the held places" : "", limit, c.coop,
                      std::max(1, c.extra));
    } else if (by_limit && by_room) {
        std::snprintf(b, sizeof(b), "full (%d of %d players) and at its invader limit (%d of %d)", c.players + c.held,
                      c.room, c.invaders + c.held, limit);
    } else {
        std::snprintf(b, sizeof(b), "no invader places (its numbers had room a moment ago)");
    }
    return b;
}

// The soul levels of our world's co-op players, ours first, for invaders' level matching (1.7.0, kLevelPull):
// "ptdesc_levels" = "45,52". Written when it changes (a level-up, a guest coming or going), checked every second.
void publish_world_levels() {
    static uint64_t lobby = 0;
    static std::string last;
    if (!g_lobby) return;
    const int own = game::soul_level();
    std::string s = own > 0 ? std::to_string(own) : std::string();
    const std::vector<party::Remote> members = party::remotes();
    for (const auto& p : g_peers) {
        if (!coop_member(p, members) || p.soul_level <= 0) continue;
        if (!s.empty()) s += ',';
        s += std::to_string(p.soul_level);
    }
    if (s.empty() || (lobby == g_lobby && s == last)) return;
    lobby = g_lobby;
    last = s;
    steam::set_lobby_data(g_lobby, "ptdesc_levels", s.c_str());
}

// Host: players in the session we have not heard from (see kLostQuiet). The game's own session lets them go by
// itself when Steam gives up on the link; this tells everyone and stops our messages to them.
void drop_quiet_players() {
    if (now() < g_quiet_grace_until) return;
    const std::vector<uint64_t> ids = g_admitted;
    for (uint64_t id : ids) {
        auto it = std::find_if(g_peers.begin(), g_peers.end(), [id](const PeerInfo& q) { return q.id == id; });
        if (it == g_peers.end()) continue;
        const double quiet = now() - it->last_seen;
        const auto f = g_p2p_failed.find(id);
        const bool failed = f != g_p2p_failed.end() && f->second >= it->last_seen;
        if (!(failed && quiet >= kLostQuiet) && quiet < kLostSilent) continue;
        const PeerInfo p = *it;
        LOG_INFO("[coop] %s: nothing heard for %.0f s%s; dropped from the session", p.name.c_str(), quiet,
                 failed ? " and Steam reports the link lost" : "");
        say(fmt(p.invader ? kMsgInvaderLost : kMsgLost, shown_name(p)));
        PlayerEvent e = player_event(kLeft, id, p.invader, utf8(shown_name(p)));
        e.lost = 1;
        broadcast(e, true, id);
        steam::close(id);
        steam::accept(id);  // still take their packets, to tell them (kDropped) if they come back
        g_peers.erase(it);
        set_admitted(id, false);
        g_p2p_failed.erase(id);
        if (!is_lost(id)) g_lost.push_back(id);
    }
}

// A boss gauge is shown in our game or in a co-op guest's (1.1.0 guests report it).
bool boss_fight_in_world() {
    if (world::boss_fight()) return true;
    for (const auto& p : g_peers) {
        if (!p.invader && p.boss_fight && admitted(p.id) && now() - p.last_seen <= 5.0) return true;
    }
    return false;
}

// Where an invader arrives in our world, as the game's own invasions do: the black invasion point of the play
// region we stand in (the collision's PlayRegionID, PlayerIns+0x354, PTDE +0x284; one point per play region in the
// maps' MSBs). Where our play region has none (connecting stretches the multiplayer walls used to close, Firelink
// Shrine, the Undead Asylum), the nearest point of our own map within kNearPoint across and kNearRise up or down;
// with none in reach, false: host_answer then uses our last bonfire if it is in our map, else puts them on us. Until
// 1.3.0 that was any point within 50 m in a straight line: from Firelink, the New Londo Ruins' points below it, and the
// invader stood behind a lift the host had not used yet.
// A blade of the Darkmoon arrives so too; up to 2.8.0 it stood on the host, wherever the host stood. PTDE's game keeps
// the local player's own black invasion point in GameMan+0x24 (0xD6BB50: area/block * 10000 + 4000 + region, set on
// every load); the one join it makes from no sign, type -11 (a dark spirit by 0xEA15B0), is stood there (0xEA1F40,
// through 0xDE2240). Any other summon stands where its sign lay (0xDB4250, the only other writer of the join point).
constexpr float kNearPoint = 30.0f;
constexpr float kNearRise = 6.0f;

bool invader_arrival(game::InvasionPoint* ip, bool blade) {
    const char* who = blade ? "the blade of the Darkmoon" : "the invader";
    game::Vec3 me{};
    const int region = game::play_region();
    const int map = game::map_id();
    if (!game::position(&me, nullptr) || !game::invasion_point(region, me, map, kNearPoint, kNearRise, ip)) {
        LOG_INFO("[coop] No invasion point for play region %d, nor one of map %08X within %.0f m (%.0f m up or down), "
                 "for %s", region, map, kNearPoint, kNearRise, who);
        return false;
    }
    LOG_INFO("[coop] %s arrives at invasion point %d (%s, %.0f m away, map %08X)",
             blade ? "The blade of the Darkmoon" : "The invader", ip->id,
             ip->exact ? "our play region's" : "the nearest", std::sqrt(ip->dist), ip->map);
    return true;
}

void send_world_globals(uint64_t to);
void send_world_flags(uint64_t to);
void send_live_drops(uint64_t to);
void send_bonfires(uint64_t to);
bool guests_know_free_for_all();

// A group invasion (1.6.0) is on its way in: its first player's knock was just let in (host_answer), before any of
// them has arrived. The world is warned, the host and its co-op guests (1.7.0, the user's wish: they are about to be
// invaded by a band, so some shock to it), with the number of invaders the group holds places for. Once per group,
// and only for two or more (a host alone who invades with the orb is a group of one).
void group_coming(uint64_t id) {
    for (auto& g : g_group_holds) {
        if (g.announced || std::find(g.ids.begin(), g.ids.end(), id) == g.ids.end()) continue;
        g.announced = true;
        if (g.size < 2) return;
        LOG_INFO("[coop] %s's group of %d invaders is coming in: the world is warned", steam::persona(g.leader).c_str(),
                 g.size);
        say(fmt(kMsgGroupComing, std::to_wstring(g.size)));
        Simple m{};
        fill_header(&m, kGroupComing);
        m.value = static_cast<uint32_t>(g.size);
        const uint64_t me = steam::self();
        for (const auto& p : g_peers) {
            if (!p.invader && p.id != me && admitted(p.id)) send_to(p.id, m);
        }
        return;
    }
}

// An invader's Death Knell watches us (1.7.0, the user's wish: the co-op players should know they are spied on). Shown
// at most once every kKnellSpyEvery, however many invaders watch: the one watched is not flooded.
void knell_spied(uint64_t by) {
    static double last = -1e9;
    if (now() - last < kKnellSpyEvery) {
        LOG_INFO("[coop] %s's Death Knell watches us (told %.0f s ago)", steam::persona(by).c_str(), now() - last);
        return;
    }
    last = now();
    LOG_INFO("[coop] %s's Death Knell watches us: we are told", steam::persona(by).c_str());
    say(kMsgKnellSpied);
}

const PeerInfo* find_peer(uint64_t id);  // below

// A player of the other edition turned away by our CrossPlay off (the hello, a group's ask): kCrossPlayOff, so their
// game moves on to another world and says why (up to RC2 kVersion, "the host has 2.9.0 ... Please update", which ended
// their search). The host is told at most once a minute per player, as host_answer tells of the others.
void tell_cross_play_off(uint64_t from, bool invade) {
    auto told = g_version_notice.find(from);
    if (told != g_version_notice.end() && now() - told->second < 60.0) return;
    g_version_notice[from] = now();
    const std::wstring other = L"Prepare to Die Edition";
    flash(invade ? L"An evil spirit from " + other + L" can't invade" : L"A " + other + L" player can't join",
          L"Your CrossPlay is off");
}

void host_answer(const Pending& p) {
    Welcome w{};
    fill_header(&w, kWelcome);
    w.status = kOk;
    // The game's limit for guests and invaders together (it keeps three remote players). Steam's lobby has more
    // room (kLobbyRoom), so this is what keeps the count; it used to be the lobby's size. Until 1.1.0 a second
    // check counted every non-invader in g_peers: that held players still knocking, and turned a joiner away as
    // full while there was room.
    // NPC phantoms do not count: four players always fit, with NPCs on top. The party list has four entries, so with
    // four players and an NPC one character has none in each game (no floating health bar for them); a 1.2.0 host's
    // world held four players and an NPC so (2026-10-25).
    // Above the game's four every game in the session needs room for one more (MaxPlayers, players.cpp): one that
    // holds four could not make the fifth player's character, nor the fifth anyone else's.
    // The places held for a group that is coming (1.6.0) count as taken, for co-op guests as for invaders, except the
    // joiner's own: one of that group takes the place held for them, whatever the invader limit says by now.
    int in_session = 1;
    const int room = session_room(p.max_players, p.from, &in_session);
    const int held = held_places(p.from);
    const bool holder = p.invade && holds_place(p.from);
    if (in_session + held >= room) w.status = kFull;
    // The invader limit (1.6.0): our co-op players plus ExtraInvaders.
    const int limit = invader_cap();
    const int invaders = invaders_here(p.from);
    const bool limited = w.status == kOk && p.invade && !holder && invaders + held + 1 > limit;
    if (limited) w.status = kFull;
    if (p.invade && !invaders_allowed()) w.status = kRefused;
    // A blade of the Darkmoon (2.8.0) comes without the password, so only while an invader is here, and only as
    // many as DarkmoonProtectors says.
    if (p.protector && w.status == kOk) {
        if (g_cfg.darkmoon_protectors <= 0 || invaders_here(0) <= 0) {
            w.status = kRefused;
        } else if (protectors_here(p.from) >= g_cfg.darkmoon_protectors) {
            w.status = kFull;
        }
        LOG_INFO("[coop] A blade of the Darkmoon knocked: %s (%d invader(s) here, %d blade(s), DarkmoonProtectors %d)",
                 w.status == kOk ? "let in" : "turned away", invaders_here(0), protectors_here(p.from),
                 g_cfg.darkmoon_protectors);
    }
    // CrossPlay (D72) is each player's choice, and the switch that turns cross-play off for one whom it fails, so it
    // holds for fellow guests as for the host (2.9.0): a player whose hello said CrossPlay off (g_cross_off) never
    // shares our world with a player of the other edition, whichever comes second. Invaders and blades of the Darkmoon
    // try another world; a co-op guest is told why. (A PTDE game older than 2.9.0 never gets this far: protocol 9.)
    std::string mix;
    if (w.status == kOk) {
        auto ptde = [](uint64_t id) {
            const auto it = g_peer_game.find(id);
            return it != g_peer_game.end() && it->second != kGameRemastered;
        };
        auto edition = [](bool is_ptde) {
            return std::wstring(is_ptde ? L"Prepare to Die Edition" : L"Remastered");
        };
        const bool joiner_ptde = ptde(p.from);
        const bool joiner_off = g_cross_off.count(p.from) > 0;
        for (uint64_t id : g_admitted) {
            if (id == p.from || ptde(id) == joiner_ptde || !(joiner_off || g_cross_off.count(id))) continue;
            w.status = kCrossPlayOff;
            const PeerInfo* q = find_peer(id);
            const PeerInfo* j = find_peer(p.from);
            std::wstring line;
            std::wstring middle;
            if (joiner_off) {
                mix = "their CrossPlay is off, while " + steam::persona(id) + " plays " +
                      (joiner_ptde ? "Remastered" : "Prepare to Die Edition");
                // An invader stays an evil spirit (as show_hello_mismatch).
                const std::wstring other = L", and a " + edition(!joiner_ptde) + L" player is here";
                line = p.invade ? L"An evil spirit with CrossPlay off can't invade"
                                : L"A player with CrossPlay off can't join";
                middle = L"Their CrossPlay is off" + other;
                if (!p.invade && j && !j->char_name.empty()) {
                    middle = fit_or(j->char_name + L" has CrossPlay off" + other, middle);
                }
            } else {
                mix = std::string(joiner_ptde ? "Prepare to Die Edition" : "Remastered") + ", while " +
                      steam::persona(id) + " has CrossPlay off";
                const std::wstring rest = L" has CrossPlay off, so no " + edition(joiner_ptde) + L" player can come in";
                line = p.invade ? L"An evil spirit from " + edition(joiner_ptde) + L" can't invade"
                                : L"A " + edition(joiner_ptde) + L" player can't join";
                middle = L"A player here" + rest;
                if (q && !q->char_name.empty()) middle = fit_or(q->char_name + rest, middle);
            }
            auto told = g_version_notice.find(p.from);
            if (told == g_version_notice.end() || now() - told->second >= 60.0) {
                g_version_notice[p.from] = now();
                flash(line, middle);
            }
            break;
        }
    }
    // InvasionCooldown: no invader for a while after an invasion of our world ended. Checked before a boss fight: the
    // wait is the least the invader has to wait in any case.
    uint32_t wait = 0;
    if (w.status == kOk && p.invade && now() < g_invade_open_at) {
        wait = static_cast<uint32_t>(std::ceil(g_invade_open_at - now()));
        w.status = p.knows_refusals ? kCooldown : kRefused;
        LOG_INFO("[coop] An invader knocked during the invasion cooldown (%u s left): refused", wait);
    }
    // Nobody joins a boss fight (ours or a guest's). An invader tries another world. A guest is told to come back
    // after it: one who arrived mid-fight ran the boss's opening in its own game on a boss already fighting (the
    // Asylum Demon's jump from its perch, from wherever it stood, through the floor; 2026-10-17 test). Remastered
    // Seamless Co-op also keeps invaders out of the Undead Asylum and Firelink Shrine; Prepare to Co-op lets them in.
    if (w.status == kOk && boss_fight_in_world()) {
        w.status = p.invade && !p.knows_refusals ? kRefused : kBossFight;
        LOG_INFO("[coop] %s knocked during a boss fight: %s", p.invade ? "An invader" : "A guest",
                 p.invade ? "refused" : "told to come back after it");
    }
    // A test machine lets in only the named test hosts' players (test_knock_refused), answered as a full world.
    if (w.status == kOk && test_knock_refused(p.from)) w.status = kFull;
    // Between maps or at the title screen there is no world to arrive in yet, and none while our death waits
    // (spectating): the joiner asks again. What made us busy goes into the log line below, in words.
    std::string busy;
    if (w.status == kOk && (!game::in_game() || game::loading() || !game::own_world() || world::local_dead())) {
        w.status = kBusy;
        busy = !game::player_game_data() ? "the title screen (no character loaded)"
               : game::loading()         ? "a load (no player in the world)"
               : !game::own_world()      ? "we are not in our own world"
                                         : "our player is down";
    }
    std::vector<uint8_t> inv;
    if (w.status == kOk) {
        // join type: -1 white (co-op, own body kept by the guest's rules), -2 black (invader)
        if (!game::build_invitation(p.invade ? -2 : -1, 0, &inv) || inv.size() > sizeof(w.invitation)) {
            w.status = kBusy;
            busy = inv.size() > sizeof(w.invitation) ? "our game's invitation is too long for the welcome"
                                                     : "our game made no invitation (its session is not hosting)";
        }
    }
    uint8_t arrival = kArrivalPoint;
    if (w.status == kOk) {
        const auto& st = rules::state();
        // Where the joiner stands. A co-op guest: at our last bonfire, where we last rested there, else where their
        // game stands a player at that bonfire (kArrivalBonfire, rules::arm_join_bonfire), in whatever map it is (the
        // README's rule, and where their deaths respawn). That includes the Undead Asylum's bonfire, which can be our
        // last one while we are out (the revisit's ride back to Firelink, event 11810150, keeps it; the first ride,
        // 11810000, makes Firelink's 1022960 the last): a guest rides the crow back as we do (a session lets the ride
        // play in every game: rules.cpp, kEventsNoMultiplay). With no bonfire, or for a 2.8.0 joiner where we have not
        // rested, on us, as 2.8.0 did, which can be inside an object (a PTDE guest put on its host by Firelink Shrine's
        // lever stood inside it, 2026-12-02 20:54). An invader or a blade of the Darkmoon: at a black invasion point
        // (invader_arrival), else at that bonfire only when it is in the map we stand in (they must be able to walk to
        // us), else on us, as 2.8.0 did (the user, 2026-12-03: never refused for want of a point; little risk for those
        // roles).
        // A 2.8.0 joiner (p.arrival false) stands on the welcome's point whatever `arrival` says: for one, that point
        // is always in the welcome's map.
        const int bonfire = game::last_bonfire();
        const int bonfire_map = bonfire >= 0 ? game::bonfire_map(bonfire) : -1;
        const int our_map = static_cast<int>(static_cast<uint32_t>(game::map_id()) & 0xFFFF0000u);
        const bool spirit = p.invade || p.protector;
        const bool use_bonfire = bonfire_map != -1 && (!spirit || bonfire_map == our_map);
        const bool rested = use_bonfire && g_rest.valid && g_rest.bonfire == bonfire;
        const char* who = p.protector ? "The blade of the Darkmoon" : "The invader";
        game::Vec3 pos{};
        float angle = 0;
        game::position(&pos, &angle);
        int map = game::map_id();
        game::InvasionPoint ip;
        if (spirit && invader_arrival(&ip, p.protector)) {
            map = ip.map;
            pos = ip.pos;
            angle = ip.angle;
        } else if (rested) {
            // Where the game stood us at our last rest: that bonfire's point, for a joiner of any version.
            arrival = kArrivalBonfire;
            map = g_rest.map;
            pos = g_rest.pos;
            angle = g_rest.angle;
            if (spirit) LOG_INFO("[coop] %s arrives at our last bonfire %d, where we rested", who, bonfire);
        } else if (use_bonfire && p.arrival) {
            // No rest at that bonfire since our game started (the rest point is not saved): their game stands them
            // there. Our position goes with it as the join point, used only if that placement does not take.
            arrival = kArrivalBonfire;
            map = bonfire_map;
            if (spirit) {
                LOG_INFO("[coop] %s arrives where the game stands a player at our last bonfire %d (map %08X)", who,
                         bonfire, static_cast<uint32_t>(bonfire_map));
            }
        } else if (spirit) {
            LOG_INFO("[coop] %s arrives on us, as up to 2.8.0: %s", who,
                     bonfire_map == -1        ? "no invasion point near us and no bonfire"
                     : bonfire_map != our_map ? "no invasion point near us, and our last bonfire is in another map"
                                              : "no invasion point near us, and their Prepare to Co-op (2.8.0 or "
                                                "older) cannot be stood at our bonfire, where we have not rested");
        }
        w.map = map;
        w.pos[0] = pos.x;
        w.pos[1] = pos.y;
        w.pos[2] = pos.z;
        w.angle = angle;
        w.bonfire = bonfire;
        w.world_rules = static_cast<uint8_t>(st.world_rules);
        w.infection = st.infection ? 1 : 0;
        w.taunt = st.taunt ? 1 : 0;
        // The host, the admitted guests, and a joining guest (admitted just below).
        const int joining = !p.invade && !admitted(p.from) ? 1 : 0;
        w.coop_players = static_cast<uint8_t>(1 + coop_guest_count() + joining);
        w.invitation_size = static_cast<uint32_t>(inv.size());
        std::memcpy(w.invitation, inv.data(), inv.size());
    }
    set_admitted(p.from, w.status == kOk);
    if (w.status == kOk && holder) {
        LOG_INFO("[coop] %s takes the place held for their group", steam::persona(p.from).c_str());
        group_coming(p.from);
        prune_group_holds();
    }
    WelcomeMore2 more2{};
    WelcomeMore& more = more2.more;
    more.w = w;
    more.wait_s = wait;
    more2.game = kGameRemastered;
    more2.arrival = arrival;
    if (w.status == kOk && inv.size() >= 16) {  // game::build_invitation: [i32 join type][i32 flag][u64 lobby]
        std::memcpy(&more2.join_type, inv.data(), 4);
        int32_t flag = 0;
        std::memcpy(&flag, inv.data() + 4, 4);
        more2.join_flag = static_cast<uint8_t>(flag);
        std::memcpy(&more2.game_lobby, inv.data() + 8, 8);
    }
    send_to(p.from, more2);
    // The world's state and its map flags go with the welcome, so the guest's game runs our world's events on them
    // from its first frame here (and again on arrival, for what changed during the load). Until 1.4.0 the map flags
    // came on arrival only, and a guest's game ran our world's events through the load on its copy of our maps as
    // it was: its own progress, or another world it had visited (2026-11-02: Darksim's, at Firelink).
    // An invader too (2.8.0): its game ran our world on its own progress, so a one-time enemy or a boss we had
    // killed stood alive there until our games' report took its health, and a boss's death then ran in the
    // invader's game (2026-11-27, the Deck in kicuch's Darkroot: the halberd Black Knight dropped dead in front of
    // it, then the Moonlight Butterfly's defeat sent it home). It goes into the invader's visited-world store, as a
    // guest's copy does, so nothing of it reaches the invader's own world.
    if (w.status == kOk) {
        send_world_globals(p.from);
        send_world_flags(p.from);
    }
    const PeerInfo* who = nullptr;
    for (const auto& q : g_peers) who = q.id == p.from ? &q : who;
    // Why, in words: an older player's game holds four (1.3.0 and before), so it is told "full" by a session of four
    // players, or of four and an invader (2026-11-01: an invader of 1.3.0 knocked seven times on a session of five,
    // each time answered full and gone from the lobby within a second, as its game then looks for another world).
    char why[320] = "";
    switch (w.status) {
        case kOk: std::snprintf(why, sizeof(why), "welcome"); break;
        case kFull:
            if (limited) {
                std::snprintf(why, sizeof(why), "full: %d invader(s) here and %d place(s) held, the limit is %d (%d "
                              "co-op player(s) + ExtraInvaders %d)", invaders, held, limit, limit - g_cfg.extra_invaders,
                              g_cfg.extra_invaders);
            } else {
                std::snprintf(why, sizeof(why), "full: %d player(s) here and %d place(s) held, room for %d (their game "
                              "holds %d)", in_session, held, room, p.max_players);
            }
            break;
        case kBusy: std::snprintf(why, sizeof(why), "busy (%s)", busy.c_str()); break;
        case kRefused: std::snprintf(why, sizeof(why), "refused"); break;
        case kBossFight: std::snprintf(why, sizeof(why), "a boss fight"); break;
        case kCooldown: std::snprintf(why, sizeof(why), "invasion cooldown, %u s left", wait); break;
        case kCrossPlayOff: std::snprintf(why, sizeof(why), "CrossPlay keeps editions apart: %s", mix.c_str()); break;
        default: break;
    }
    LOG_INFO("[coop] Answered %s (%s, character '%s'): status %u, %s", steam::persona(p.from).c_str(),
             p.invade ? "invader" : "guest", who ? utf8(who->char_name).c_str() : "", w.status, why);
}

// The party counts the game keeps beside the session (PartyMemberInfo +0x14/+0x18, slot +0xB0; PTDE +0x10/+0x14,
// +0x7C). The game
// brings them down itself when a guest's character is taken out of the party. They are only put right here
// when a guest never left and the session had to be ended over them: HasParty would keep Quit grey.
constexpr uintptr_t kPartyCountA = 0x14;    // PTDE 0x10 (HasPartyMembers 0x2EA100 reads it)
constexpr uintptr_t kPartyCountB = 0x18;    // PTDE 0x14 (HavePartyMember 0x4AC270)
constexpr int kPartySlot = 0xB0;            // PTDE 0x7C: the scripted summon's slot (0x2EA0D9)
constexpr uintptr_t kPartyEntries = 0x1C;   // PTDE 0x18: the entries, 0x14 bytes each

void settle_party_counts() {
    const uintptr_t gm = game::game_man();
    uintptr_t party = 0;
    if (!gm || !read_ptr(gm + game::kGmParty, &party) || party < 0x10000) return;
    // An NPC phantom of ours stays summoned when the session ends (the Black Separation Crystal closed our world
    // over Solaire: his health bar went, he stayed, 2026-10-23): the party is put back to one alone with it.
    if (summons::settle_party(party)) return;
    uint32_t n10 = 0, n14 = 0, slot = 0;
    read32(party + kPartyCountA, &n10);
    read32(party + kPartyCountB, &n14);
    read32(party + partylist::field(kPartySlot), &slot);
    if (static_cast<int>(n10) <= 1 && static_cast<int>(n14) <= 1 && static_cast<int>(slot) == -1) return;
    if (static_cast<int>(n10) > 1) *ptr<int>(party + kPartyCountA) = 1;
    if (static_cast<int>(n14) > 1) *ptr<int>(party + kPartyCountB) = 1;
    if (static_cast<int>(slot) != -1) *ptr<int>(party + partylist::field(kPartySlot)) = -1;
    LOG_INFO("[coop] Party counts settled after the session (were %d/%d, slot %d)", static_cast<int>(n10),
             static_cast<int>(n14), static_cast<int>(slot));
}

// Once a session is over (the game session is solo and no other player's character is left in our world) the
// party is put back to a solo game's: counts 1, no slot, no member handle but our own. The game lowers the counts
// as each member's character goes, but not in every way a session ends (a guest's own leave, a host left alone),
// and a party that still counts two keeps HasPartyMembers true: the bonfire is unusable, talk refuses service and
// the menu treats the game as multiplayer. Run for a while after every session (see tick).
void settle_after_session() {
    if (game::session_state() != 0 || game::loading() || !game::remote_player_chrs().empty()) return;
    const uintptr_t gm = game::game_man();
    uintptr_t party = 0;
    if (gm && read_ptr(gm + game::kGmParty, &party) && party > 0x10000 && summons::settle_party(party)) return;
    settle_party_counts();
    if (gm && party > 0x10000) summons::solo_party(party);
}

// ---------------------------------------------------------------- state probe (diagnostics)
// One line with what decides whether the local player can act (interact, rest, answer a dialog) and whether the
// game still counts a party, written whenever it changes (Ctrl+F12 writes it at once). For the reports where
// world objects stop answering and dialogs take no input.
uint32_t peek32(uintptr_t addr);
uint32_t peek8(uintptr_t addr);
uintptr_t peekp(uintptr_t addr);

bool raw_has_party() {
    using Fn = bool (*)();
    // HasPartyMembers (PTDE 0xD2A4B0) reads SessMan ([0x1C7D010]) and GameMan's party ([0x1C74E08] + 0xCC8) without
    // checking them.
    constexpr uintptr_t kHasParty = 0x50BE50;  // PTDE 0xD2A4B0 (-> 0x2EA100(party))
    const uintptr_t gm = game::game_man();
    if (!game::sess_man() || !gm || peekp(gm + game::kGmParty) < 0x10000) return false;
    __try {
        return reinterpret_cast<Fn>(va(kHasParty))();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

uint32_t peek32(uintptr_t addr) {
    uint32_t v = 0xFFFFFFFF;
    read32(addr, &v);
    return v;
}

uint32_t peek8(uintptr_t addr) {
    uint8_t v = 0xFF;
    if (!read8(addr, &v)) return 0xFF;
    return v;
}

uintptr_t peekp(uintptr_t addr) {
    uintptr_t v = 0;
    read_ptr(addr, &v);
    return v;
}

// The party's entries, written whenever they change: which members the count +0x14 (PTDE +0x10) stands for (the
// entry types of PTDE's 0xEA2510: 0 our own character, 1 another player, 2 an NPC). After the second disband of the
// 2026-10-24 test only Solaire's entry was left, so the Black Separation Crystal stayed grey, and the log could not say
// whose entry had gone.
void log_party_entries(uintptr_t party) {
    static std::string previous;
    static int lines = 0;
    std::string s;
    char one[48];
    for (int i = 0; i < partylist::entries(); ++i) {
        const uintptr_t e = party + kPartyEntries + i * 0x14;
        const uint32_t h = peek32(e);
        if (h == 0xFFFFFFFF) continue;
        const uint32_t type = peek32(e + 4);
        _snprintf_s(one, sizeof(one), _TRUNCATE, "%s[%d] %08X %s/%d", s.empty() ? "" : ", ", i, h,
                    type == 0 ? "self" : type == 1 ? "player" : type == 2 ? "NPC" : "?",
                    static_cast<int>(peek32(e + 8)));
        s += one;
    }
    if (s.empty()) s = "none";
    if (s == previous) return;
    previous = s;
    if (++lines > 300) return;
    const uintptr_t me = game::player();
    LOG_INFO("[coop] Party entries: %s (our character %08X)", s.c_str(), me ? peek32(me + kChrHandle) : 0);
}

// Remastered: the menu's request, open menus, dialog and dialog slots (MenuMan +0x60, +0x40.., +0x9E8, +0x9EC), the
// item box globals, PlayerIns' event slot (+0xFC/+0x100 against 0x12E0C64) and the left-joined byte (0x1376EE4) have
// no Remastered twins mapped yet: the line leaves them out.
void probe_state(bool force) {
    static double last = 0;
    static std::string previous;
    static int lines = 0;
    if (!force && now() - last < 0.5) return;
    last = now();
    char text[640];
    int n = 0;
    auto put = [&](const char* fmt, auto... args) {
        if (n < static_cast<int>(sizeof(text))) n += _snprintf_s(text + n, sizeof(text) - n, _TRUNCATE, fmt, args...);
    };
    const auto& st = rules::state();
    put("sess %d step %d mem %d", game::session_state(), game::join_step(), game::member_count());
    const uintptr_t gm = game::game_man();
    const uintptr_t party = gm ? peekp(gm + game::kGmParty) : 0;
    if (party > 0x10000) {
        put(" party %d/%d slot %d", static_cast<int>(peek32(party + kPartyCountA)),
            static_cast<int>(peek32(party + kPartyCountB)), static_cast<int>(peek32(party + partylist::field(kPartySlot))));
        log_party_entries(party);
    }
    put(" hasparty %d remote %d", raw_has_party() ? 1 : 0, static_cast<int>(game::remote_player_chrs().size()));
    put(" rules %s%s%s%s%s", st.active ? "A" : "-", st.host ? "H" : "-", st.guest ? "G" : "-", st.leaving ? "L" : "-",
        st.closing ? "C" : "-");
    char filter[64];
    text::debug_state(filter, sizeof(filter));
    put(" %s", filter);
    const uintptr_t me = game::player();
    if (me) {
        const uintptr_t pgd = game::player_game_data();
        put(" map %08X %s chr %d/%d hp %s", static_cast<uint32_t>(game::map_id()), game::own_world() ? "own" : "visit",
            game::chr_type(), pgd ? static_cast<int>(peek32(pgd + kPgdChrType)) : -1,
            static_cast<int>(peek32(me + kChrHp)) > 0 ? "up" : "down");
        const uintptr_t request = peekp(me + kChrAnimRequest);
        int anim = -1, loop = 0;
        if (request > 0x10000) {
            anim = static_cast<int>(peek32(request + 4));
            loop = static_cast<int>(peek8(request + 8));
        }
        put(" anim %d%s 2A6 %04X", anim, loop ? " loop" : "", peek32(me + kChrFlags + 2) & 0xFFFF);
    } else {
        put(" no character");
    }
    const std::string now_text(text);
    if (!force && now_text == previous) return;
    previous = now_text;
    if (++lines > 800 && !force) return;
    LOG_INFO("[coop] state: %s", text);
}

// The host disbands the way the game ends a session after the Black Separation Crystal's menu: the guests
// leave first (they were told), their characters go out of the party through the game's own member-left code,
// and when the host is the last member the game's own leave closes the session (0xD2B460: leaving, then solo).
// Ending the session over the guests' heads (the earlier builds) left the party and the member list behind.
void host_close_tick() {
    const int state = game::session_state();
    const double waited = now() - g_close_at;
    if (state == 0) {
        if (g_close_forced) settle_party_counts();
        settle_after_session();
        LOG_INFO("[coop] Session disbanded (%.1f s); the host stays in the world", waited);
        world::session_over_blossoms("the host closed the world");
        finish(L"");
        return;
    }
    const int members = game::member_count();
    // Hosting (3): once alone, or when a guest has not left after six seconds (1.5 s when our group leaves to invade:
    // its guests went home the moment they heard, and the knock waits on this close). Still being created or failed
    // (1, 2, 5): after a moment, the same leave clears it. Leaving (7) is the game's own leave in progress.
    const bool group_going = g_group.lead && g_group.phase == GroupPhase::Leaving;
    const bool hosting_done = state == 3 && (members <= 1 || waited > (group_going ? 1.5 : 6.0));
    const bool never_hosted = state != 3 && state != 7 && waited > 3.0;
    if (!g_close_left && (hosting_done || never_hosted)) {
        g_close_left = true;
        g_close_forced = state == 3 && members > 1;
        rules::state().leaving = true;
        LOG_INFO("[coop] Ending the game session (state %d, %d member(s) in it, %.1f s after the request)", state,
                 members, waited);
        game::leave_session();
        return;
    }
    if (waited > 25.0) {
        // The game's leave never finished (no answer from Steam): return the session to solo by hand.
        LOG_ERROR("[coop] The game session did not close (state %d); returned to solo", state);
        rules::state().leaving = true;
        game::abort_session();
        if (game::session_state() != 0) {
            if (const uintptr_t s = game::sess_man()) *ptr<int>(s + game::kSessState) = 0;
        }
        settle_party_counts();
        finish(L"");
    }
}

// A host at the title screen has no world to join, yet its lobby is still found, and every joiner or invader who
// picked it waited through "busy" answers. Once we have had no character for kAwayHide s, the lobby is hidden: Steam
// lists no lobby that cannot be joined, for any version of the mod. It is shown again as soon as we are back in the
// world. Loading screens are shorter than that; one that is not only hides the session for a moment.
constexpr double kAwayHide = 10.0;

void host_hide_while_away() {
    if (game::in_game()) {
        g_away_since = 0;
        if (g_hidden) {
            g_hidden = false;
            steam::set_lobby_joinable(g_lobby, true);
            LOG_INFO("[coop] Back in the world: our session can be found again");
        }
        return;
    }
    if (g_away_since == 0) g_away_since = now();
    if (!g_hidden && now() - g_away_since >= kAwayHide) {
        g_hidden = true;
        steam::set_lobby_joinable(g_lobby, false);
        LOG_INFO("[coop] No character for %.0f s (title screen): our session is hidden from searches", kAwayHide);
    }
}

// Two checks in a row (kLobbyCheck s apart) that find us out of our lobby: we are out of it for good (steam::in_lobby).
constexpr double kLobbyCheck = 5.0;

bool out_of_lobby() {
    static double last = 0;
    static int misses = 0;
    static uint64_t lobby = 0;
    if (lobby != g_lobby) {
        lobby = g_lobby;
        misses = 0;
    }
    if (now() - last < kLobbyCheck) return false;
    last = now();
    if (!g_lobby || !steam::online()) return false;  // nothing to judge until Steam is back
    misses = steam::in_lobby(g_lobby) ? 0 : misses + 1;
    return misses >= 2;
}

// Host: our lobby is how other players find our world and how our messages reach them. A network change or a lost
// connection to Steam takes us out of it, and Steam deletes a lobby its last member has left: the world could no
// longer be found while everything else still said we hosted, and the host had to close it and open it again
// (2026-10-28: the host's game lost its own session at 21:34 and made it again; a search at 21:50 found no world).
// A new lobby is made once we are out of ours, or, while no other player is with us, once Steam is back after a
// loss or the game's own session had to be made again (both cost a lobby nobody is in nothing).
void host_lobby_watch() {
    const char* why = nullptr;
    if (out_of_lobby()) {
        why = "we are no longer in it";
    } else if (steam::online() && (steam::reconnects() != g_lobby_reconnects || g_game_session_lost) &&
               game::session_state() == 3) {
        bool alone = true;
        for (const auto& p : g_peers) alone &= !(admitted(p.id) && now() - p.last_seen <= 10.0);
        if (alone) {
            why = g_game_session_lost ? "the game's own session was lost" : "the connection to Steam was lost";
        } else {
            g_lobby_reconnects = steam::reconnects();  // the players with us still reach us: it is kept
            g_game_session_lost = false;
        }
    }
    if (!why) return;
    LOG_INFO("[coop] Our session's lobby may be gone (%s): a new one is made", why);
    if (g_lobby) steam::leave_lobby(g_lobby);
    g_lobby = 0;
    host_open_lobby();
}

// Invaders' searches skip a world that would refuse them: ptdesc_invade reads "0" while a boss fight is on (and
// with AllowInvaders off). 1.0.0 to 1.2.0 invaders search on that key. From 1.3.0 "ptdesc_boss" reads "1" during the
// fight of a world that takes invaders otherwise: a 1.3.0 invader's search finds every world and tells the invader
// why none could take them (issue_search).
// A world whose own group looks for a world to invade (1.6.0) stays open to invaders all the while, as the user wants:
// only the group's going closes it (group_go).
// 2.8.0, covenants: what the invaders' and the blades' searches read of our world. "ptdesc_map": the map the host
// stands in (hex, area and block); "ptdesc_vow": the host's covenant; "ptdesc_sin": the host has sin; "ptdesc_blue":
// "1" while an invader is here and a blade of the Darkmoon may still come.
int protectors_here(uint64_t except) {
    int n = 0;
    for (const auto& p : g_peers) {
        if (p.protector && p.id != except && admitted(p.id) && now() - p.last_seen <= 10.0) ++n;
    }
    return n;
}

void publish_covenant_data() {
    static uint64_t lobby = 0;
    static std::string last;
    if (!g_lobby || !game::in_game()) return;
    char map[16];
    std::snprintf(map, sizeof(map), "%04X", static_cast<unsigned>(game::map_id()) >> 16);
    const uintptr_t pgd = game::player_game_data();
    int sin = 0;
    if (pgd) sin = *reinterpret_cast<const int*>(pgd + kPgdSin);
    const bool blue = g_cfg.darkmoon_protectors > 0 && invaders_here(0) > 0 && !game::loading() &&
                      protectors_here(0) < g_cfg.darkmoon_protectors;
    const std::string vow = std::to_string(covenant::vow());
    const bool curse = now() >= g_nito_quiet_until && curse_end() <= 0;
    const std::string all = std::string(map) + "/" + vow + "/" + (sin > 0 ? "1" : "0") + "/" + (blue ? "1" : "0") +
                            "/" + (curse ? "1" : "0");
    if (lobby == g_lobby && all == last) return;
    lobby = g_lobby;
    last = all;
    steam::set_lobby_data(g_lobby, "ptdesc_map", map);
    steam::set_lobby_data(g_lobby, "ptdesc_vow", vow.c_str());
    steam::set_lobby_data(g_lobby, "ptdesc_sin", sin > 0 ? "1" : "0");
    steam::set_lobby_data(g_lobby, "ptdesc_blue", blue ? "1" : "0");
    steam::set_lobby_data(g_lobby, "ptdesc_curse", curse ? "1" : "0");
}

// The usage census's view of our world (2.9.0), beside ptdesc_levels and ptdesc_editions; like them checked every
// second and written when it changes. Nothing in them names a player or carries a Steam id; older builds lack them.
// "ptdesc_vows": every player in our world, us first, then the others in their slots' order (party::remotes; one
// without a slot yet after them, in the order we let them in), each a role letter and the covenant id ptdesc_vow
// uses: h the host, c a co-op guest, b a blade of the Darkmoon, i an invader (a Forest Hunter or an indicted invader
// too): "h3,c0,c7,i4". "ptdesc_ng": our NG cycle, 0 the first playthrough. "ptdesc_fights": "<invaders arrived>
// <invaders fallen> <our team's defeats>" since the world opened (g_fights_arrived ...).
std::string world_vows(const std::vector<party::Remote>& members) {
    constexpr int kNoSlot = 1000;
    std::vector<std::pair<int, const PeerInfo*>> others;
    for (uint64_t id : g_admitted) {
        const PeerInfo* p = find_peer(id);
        if (!p) continue;
        int slot = kNoSlot;
        for (const auto& m : members) {
            if (m.steam_id == id) slot = m.slot;
        }
        others.push_back({slot, p});
    }
    std::stable_sort(others.begin(), others.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::string s = "h" + std::to_string(covenant::vow());
    for (const auto& o : others) {
        s += ',';
        s += o.second->invader ? 'i' : o.second->protector ? 'b' : 'c';
        s += std::to_string(o.second->vow);
    }
    return s;
}

// Our team's defeat: every co-op player of our world down, us too (a host alone is a team of one), while an invader
// of it still stands: what the invader's game counts as its victory (coop_team_down there), YOUR TEAM DIED in our
// games when there are several of us. Counted once until we stand again.
void fights_tick(const std::vector<party::Remote>& members) {
    if (!world::local_dead()) {
        g_fights_down = false;
        return;
    }
    if (g_fights_down) return;
    bool invader = false;
    for (const auto& p : g_peers) {
        if (coop_member(p, members) && !p.dead) return;
        if (p.invader && !p.dead && admitted(p.id) && now() - p.last_seen <= 10.0) invader = true;
    }
    if (!invader) return;
    g_fights_down = true;
    ++g_fights_lost;
    LOG_INFO("[coop] Every co-op player of our world has fallen to the invasion (the census: %d)", g_fights_lost);
}

void publish_world_census() {
    static uint64_t lobby = 0;
    static std::string last_vows, last_ng, last_fights;
    if (!g_lobby || !game::in_game()) return;
    const std::vector<party::Remote> members = party::remotes();
    fights_tick(members);
    const std::string vows = world_vows(members);
    const std::string ng = std::to_string(game::ng_cycle());
    char b[48];
    std::snprintf(b, sizeof(b), "%d %d %d", g_fights_arrived, g_fights_fallen, g_fights_lost);
    const std::string fights = b;
    const bool fresh = lobby != g_lobby;
    if (fresh || vows != last_vows) steam::set_lobby_data(g_lobby, "ptdesc_vows", vows.c_str());
    if (fresh || ng != last_ng) steam::set_lobby_data(g_lobby, "ptdesc_ng", ng.c_str());
    if (fresh || fights != last_fights) steam::set_lobby_data(g_lobby, "ptdesc_fights", fights.c_str());
    lobby = g_lobby;
    last_vows = vows;
    last_ng = ng;
    last_fights = fights;
}

void host_invasions_open() {
    static double last = 0;
    if (now() - last < 1.0) return;
    last = now();
    publish_invader_places();
    publish_world_levels();
    publish_covenant_data();
    publish_world_census();
    const bool fight = boss_fight_in_world();
    const bool open = invaders_allowed() && !fight;
    if (open == g_invade_open) return;
    g_invade_open = open;
    steam::set_lobby_data(g_lobby, "ptdesc_invade", open ? "1" : "0");
    steam::set_lobby_data(g_lobby, "ptdesc_boss", invaders_allowed() && fight ? "1" : "0");
    LOG_INFO("[coop] Invaders %s our world now (%s)", open ? "can find" : "cannot find",
             fight ? "a boss fight" : invaders_allowed() ? "no boss fight" : "AllowInvaders off");
}

// ---------------------------------------------------------------- bonfire travel and the host's world
// Host: what our world has, for the co-op guests (kHostWorld), when it changed (checked every 2 s).
void host_world_tick() {
    if (now() - g_world_polled < 2.0 || !game::in_game() || game::loading() || !game::own_world()) return;
    g_world_polled = now();
    HostWorldMsg m{};
    fill_header(&m, kHostWorld);
    m.lordvessel = rules::own_lordvessel() ? 1 : 0;
    m.warps = rules::own_warps();
    const std::vector<int32_t> keys = items::key_items();
    m.keys = static_cast<uint8_t>(std::min<size_t>(keys.size(), kHostKeysMax));
    std::copy(keys.begin(), keys.begin() + m.keys, m.key);
    const auto* bytes = reinterpret_cast<const uint8_t*>(&m);
    if (std::vector<uint8_t>(bytes, bytes + sizeof(m)) == g_world_sent) return;
    g_world_sent.assign(bytes, bytes + sizeof(m));
    // send_msg: a PTDE guest's copy leaves out our warp list's 21st entry, which its list lacks (crossplay.cpp).
    for (uint64_t id : g_admitted) {
        if (!peer_is_invader(id) && !is_lost(id)) send_msg(id, &m, sizeof(m), true);
    }
}

uint64_t bone_missing();

// A refused Homeward Bone names who has none (TravelAnswerMsg); every other answer is the Simple one.
void answer_travel(uint64_t to, uint32_t why) {
    TravelAnswerMsg a{};
    fill_header(&a.simple, kTravelAnswer);
    a.simple.value = why;
    if (why != kTravelNoBone) {
        send_to(to, a.simple);
        return;
    }
    a.who = bone_missing();
    send_to(to, a);
}

// Host: why no trip of the party's can start now (0: one can): a travel, a Homeward Bone's (or the Homeward
// miracle's) or the Darksign's. The Darksign is the way out of anything: a boss fight, an invasion, a teammate who is
// down; only a lost fight's reload, which takes everyone to their bonfires anyway, and our own game's state hold it.
// The Homeward Bone is the way out of a boss fight, as in single player (session::bone_hold). Both still go when we
// are the one who is down (a guest used it): our death goes ahead to our last bonfire, the trip's (homeward_go).
enum TripKind { kTripTravel, kTripBone, kTripDarksign };
uint32_t trip_refusal(TripKind kind) {
    if (!game::in_game() || game::loading() || rules::cutscene_playing() || rules::cutscene_loading()) {
        return kTravelBusy;
    }
    const bool fallen = world::local_dead();
    if (fallen && kind == kTripTravel) return kTravelBusy;
    if (kind == kTripDarksign) return reload_hold() ? kTravelReload : 0;
    int hold = kind == kTripBone ? bone_hold() : travel_hold();
    if (fallen && hold == kHoldNone && !world::boss_fight() && !rules::state().teammate_boss_fight) {
        hold = kHoldMateDown;  // we are the teammate who is down: outside a boss fight the bone waits for our respawn
    }
    switch (hold) {
        case kHoldBossFight: return kTravelBossFight;
        case kHoldInvader: return kTravelInvader;
        case kHoldReload: return kTravelReload;
        case kHoldMateDown: return kTravelMateDown;
        default: break;
    }
    return 0;
}

// Host: why our world cannot travel to that bonfire now (0: it can). A guest's travel is checked against our own
// world, so a guest cannot take the party further than the host's own warp could, and waits as the host's own warp
// does (session::travel_hold). A trip that started a moment ago still has its load ahead: no other goes meanwhile.
uint32_t travel_refusal(int bonfire, bool spot) {
    if (trip_slot_busy()) return kTravelBusy;
    if (const uint32_t why = trip_refusal(kTripTravel)) return why;
    if (!spot && !rules::own_lordvessel()) return kTravelNoVessel;
    if (!rules::warp_destination(bonfire)) return kTravelNotThere;
    return 0;
}

// Host: a guest's travel goes once no menu of ours is open and we are not in a bonfire ceremony (we are taken there
// with everyone). A warp of our own that starts meanwhile (its animation is such a ceremony) replaces it.
void host_travel_tick() {
    if (g_travel_bonfire < 0) return;
    if (!admitted(g_travel_from)) {
        g_travel_bonfire = -1;
        return;
    }
    const std::wstring who = shown_name(*peer(g_travel_from));
    if (const uint32_t why = travel_refusal(g_travel_bonfire, g_travel_spot)) {
        LOG_INFO("[coop] The travel to bonfire %d for %s cannot go any more (%u)", g_travel_bonfire,
                 steam::persona(g_travel_from).c_str(), why);
        answer_travel(g_travel_from, why);
        g_travel_bonfire = -1;
        return;
    }
    const int anim = motion::remote_open_anim(game::player());
    if (anim == 7725) return;  // our own warp is under way (Lua_Warp): it replaces this travel (send_bonfire_warp)
    if (world::menu_open() || anim != 0) {
        if (now() - g_travel_since > kTravelMenu) {
            LOG_INFO("[coop] The travel for %s is dropped: our menu stayed open", steam::persona(g_travel_from).c_str());
            answer_travel(g_travel_from, kTravelTimedOut);
            g_travel_bonfire = -1;
        } else if (now() - g_travel_told >= kTravelNag) {
            if (g_travel_told == 0) answer_travel(g_travel_from, kTravelWaiting);
            g_travel_told = now();
            text::show(fmt(kMsgTravelHostMenu, who), 2);
        }
        return;
    }
    const int bonfire = g_travel_bonfire;
    g_travel_bonfire = -1;
    g_travel_started = now();
    LOG_INFO("[coop] Travelling to bonfire %d for %s; guests follow", bonfire, steam::persona(g_travel_from).c_str());
    say(fmt(kMsgTravelAsked, who));
    BonfireMsg b{};
    fill_header(&b, kBonfireWarp);
    b.bonfire = bonfire;
    broadcast(b);
    rules::remote_bonfire_warp(bonfire);
}

void host_travel_request(uint64_t from, const TravelMsg& m) {
    uint32_t why = travel_refusal(m.bonfire, m.spot != 0);
    if (!why && g_travel_bonfire >= 0 && g_travel_from != from) why = kTravelBusy;  // another guest's goes first
    LOG_INFO("[coop] %s asks to travel to bonfire %d%s: %s (%u)", steam::persona(from).c_str(), m.bonfire,
             m.spot ? " from a warp spot" : "", why ? "refused" : "everyone goes", why);
    if (why) {
        answer_travel(from, why);
        return;
    }
    g_travel_from = from;
    g_travel_bonfire = m.bonfire;
    g_travel_spot = m.spot != 0;
    g_travel_since = now();
    g_travel_told = 0;
    host_travel_tick();
}

std::wstring guest_without_bone();
bool start_homeward(HomewardKind kind, uint64_t by);

const char* homeward_name(HomewardKind kind) {
    return kind == kHomeDarksign ? "Darksign" : kind == kHomeMiracle ? "Homeward miracle" : "Homeward Bone";
}

// Host: our own Homeward Bone's, Darksign's or Homeward miracle's trip cannot go (refused at the use or when it was
// to go). A guest's is answered with the reason instead (kTravelAnswer).
void homeward_refused(uint32_t why, HomewardKind kind) {
    LOG_INFO("[coop] Host %s: no trip (%u)", homeward_name(kind), why);
    switch (why) {
        case kTravelBossFight: say(travel_hold_text(kHoldBossFight)); break;
        case kTravelInvader: say(travel_hold_text(kHoldInvader)); break;
        case kTravelMateDown: say(travel_hold_text(kHoldMateDown)); break;
        case kTravelReload: say(travel_hold_text(kHoldReload)); break;
        case kTravelNoBone: {
            const std::wstring who = guest_without_bone();
            say(who.empty() ? std::wstring(L"Nothing interesting happens") : fmt(kMsgNoBone, who));
            break;
        }
        default: say(kMsgTripBusy); break;
    }
}

// Host: a co-op guest without a Homeward Bone, as they report it, else null. A player of 1.2.0 or older does not report
// their bones: they neither hold the bone back nor pay one.
const PeerInfo* mate_without_bone() {
    const std::vector<party::Remote> members = party::remotes();
    for (const auto& p : g_peers) {
        if (coop_member(p, members) && p.bones == 0) return &p;
    }
    return nullptr;
}

// Host: that guest's name, else empty.
std::wstring guest_without_bone() {
    const PeerInfo* p = mate_without_bone();
    return p ? shown_name(*p) : L"";
}

// Host: the co-op player without a Homeward Bone (their id; ours first), else 0: a bone's trip cannot go.
uint64_t bone_missing() {
    if (items::count(kHomewardBone) < 1) return steam::self();
    const PeerInfo* p = mate_without_bone();
    return p ? p->id : 0;
}

// Host: the Darksign sends every invader home first (message 29; a 1.2.0 invader ignores it and gets the host's
// goodbye 5 s later, which it takes as the session's end). An invader sent home this way neither wins nor loses.
std::vector<std::pair<uint64_t, double>> g_sent_home;  // invaders told to go, and when

void send_invaders_home() {
    Simple m{};
    fill_header(&m, kSentHome);
    int n = 0;
    for (uint64_t id : g_admitted) {
        if (!peer_is_invader(id)) continue;
        send_to(id, m);
        g_sent_home.push_back({id, now()});
        LOG_INFO("[coop] Darksign: %s, the invader, is sent home", steam::persona(id).c_str());
        ++n;
    }
    if (n) say(kMsgDarksignSends);
}

void sent_home_tick() {
    for (auto it = g_sent_home.begin(); it != g_sent_home.end();) {
        if (!admitted(it->first)) {
            it = g_sent_home.erase(it);
        } else if (now() - it->second > 5.0) {
            Simple bye{};
            fill_header(&bye, kBye);
            send_to(it->first, bye);
            LOG_INFO("[coop] The invader %s is still here 5 s after the Darksign: told the session is over for them",
                     steam::persona(it->first).c_str());
            it = g_sent_home.erase(it);
        } else {
            ++it;
        }
    }
}

// Host: the trip of a Homeward Bone, the Darksign or the Homeward miracle goes, unless something now holds the party's
// trips back (the item or spell can be used only when nothing does, but its animation takes a moment). Its cost is
// taken only when the trip goes: the Darksign takes every soul and all humanity from the host and from every guest
// (each game its own), a Homeward Bone one bone from each; the miracle costs only its cast. The game's UseGoods, which
// would use the bone up, is skipped in a session, so a refused bone costs nothing (a refused miracle is cast).
// A guest's (kHomewardAsk) is the same trip, to our last bonfire, at the same costs; on our screen it says whose.

// Host: the waiting trip cannot go. Whoever used it is told why (we on screen, a guest by kTravelAnswer), and so is
// the guest whose travel it replaced.
void homeward_cancel(uint32_t why) {
    const HomewardKind kind = g_homeward_kind;
    const uint64_t by = g_homeward_by, bumped = g_homeward_bumped;
    g_homeward_at = 0;
    g_homeward_kind = kHomeBone;
    g_homeward_by = 0;
    g_homeward_bumped = 0;
    if (by) {
        LOG_INFO("[coop] %s's %s: no trip (%u)", steam::persona(by).c_str(), homeward_name(kind), why);
        if (admitted(by)) answer_travel(by, why);
    } else {
        homeward_refused(why, kind);
    }
    if (bumped && bumped != by && admitted(bumped)) answer_travel(bumped, why == kTravelNoBone ? kTravelBusy : why);
}

void homeward_go(bool ready) {
    const HomewardKind kind = g_homeward_kind;
    const bool darksign = kind == kHomeDarksign, bone = kind == kHomeBone;
    const uint64_t by = g_homeward_by;
    const int bonfire = game::last_bonfire();
    uint32_t why = ready ? trip_refusal(darksign ? kTripDarksign : kTripBone) : kTravelBusy;
    if (!why && bonfire < 0) why = kTravelNotThere;
    if (!why && bone && bone_missing()) why = kTravelNoBone;
    if (why) {
        homeward_cancel(why);
        return;
    }
    g_homeward_at = 0;
    g_homeward_kind = kHomeBone;
    g_homeward_bumped = 0;
    g_homeward_by = 0;
    if (by) {
        const std::wstring who = shown_name(*peer(by));
        say(fmt(darksign ? kMsgDarksignBy : bone ? kMsgBoneBy : kMsgMiracleBy, who));
    }
    if (darksign) {
        send_invaders_home();
        LOG_INFO("[coop] Darksign: %d souls and %d humanity lost", game::souls(), game::humanity());
        game::set_souls(0);
        game::set_humanity(0);
    } else if (bone) {
        const int taken = items::take(kHomewardBone, 1);
        LOG_INFO("[coop] Homeward Bone: %d taken from us (%d left); one goes from every guest", taken,
                 items::count(kHomewardBone));
    }
    g_travel_started = now();
    HomewardMsg m{};
    fill_header(&m, kHomeward);
    m.bonfire = bonfire;
    m.darksign = darksign ? 1 : 0;
    m.bone = bone ? 1 : 0;
    broadcast(m);
    LOG_INFO("[coop] %s %s: everyone goes to bonfire %d", by ? steam::persona(by).c_str() : "Host", homeward_name(kind),
             bonfire);
    if (world::local_dead()) {
        // We are down (a guest's Darksign, or a guest's bone in a boss fight): our held death goes ahead now, as a
        // fallen guest's does. Its respawn is at our last bonfire, the trip's.
        LOG_INFO("[coop] We are down: our death goes ahead, its respawn at that bonfire");
        spectate::trip_release();
        world::trip_release();
        return;
    }
    world::warp_now(game::bonfire_map(bonfire), -1);
}

// Host: a guest's trip goes once no menu of ours is open and we are not in a bonfire animation (sitting, kindling),
// as a guest's travel does (host_travel_tick): we are taken with everyone. It waits up to kTravelMenu.
bool homeward_menu_wait() {
    if (!g_homeward_by) return false;
    const bool ceremony = motion::remote_open_anim(game::player()) != 0;
    if (!ceremony && !world::menu_open()) return false;
    if (now() - g_homeward_at > kTravelMenu) {
        LOG_INFO("[coop] %s's %s is dropped: our menu stayed open", steam::persona(g_homeward_by).c_str(),
                 homeward_name(g_homeward_kind));
        homeward_cancel(kTravelTimedOut);
        return true;
    }
    if (now() - g_homeward_told >= kTravelNag) {
        if (g_homeward_told == 0 && admitted(g_homeward_by)) answer_travel(g_homeward_by, kTravelWaiting);
        g_homeward_told = now();
        text::show(fmt(kMsgHomewardHostMenu, shown_name(*peer(g_homeward_by))), 2);
    }
    return true;
}

void host_tick() {
    if (g_step == Step::Closing) {
        host_close_tick();
        return;
    }
    if (g_step != Step::Hosting) return;
    host_world_tick();
    host_npc_tick();
    sent_home_tick();
    host_travel_tick();
    host_hide_while_away();
    host_invasions_open();
    host_ensure_game_session();
    host_lobby_watch();
    if (g_step != Step::Hosting) return;  // a new lobby is being made
    drop_quiet_players();
    const bool ready = game::session_state() == 3;
    for (size_t i = 0; i < g_pending.size();) {
        if (ready) {
            host_answer(g_pending[i]);
            g_pending.erase(g_pending.begin() + i);
        } else if (now() - g_pending[i].since > kPendingBusy) {
            Welcome w{};
            fill_header(&w, kWelcome);
            w.status = kBusy;
            send_to(g_pending[i].from, w);
            g_pending.erase(g_pending.begin() + i);
        } else {
            ++i;
        }
    }
    // A Homeward Bone or the Darksign in a session (Remastered Seamless Co-op): the host goes to their last
    // bonfire and the guests follow there, once our game can take the trip (within 2 s of the use).
    if (g_homeward_at > 0) {
        const bool ready = game::in_game() && !game::loading();
        if (g_homeward_by && !admitted(g_homeward_by)) {
            // The guest who used it has left (their Bye is read before this tick): no trip and no cost for anyone.
            LOG_INFO("[coop] %s's %s is dropped: they left", steam::persona(g_homeward_by).c_str(),
                     homeward_name(g_homeward_kind));
            homeward_cancel(kTravelBusy);
        } else if (ready && homeward_menu_wait()) {
            // a guest's trip waits for our menu
        } else if (ready || now() - g_homeward_at >= 2.0) {
            homeward_go(ready);
        }
    }
    if (now() - g_last_state > 1.0) {
        g_last_state = now();
        const auto& st = rules::state();
        StateMore6 more6{};
        StateMore5& more5 = more6.more5;
        StateMore4& more4 = more5.more4;
        StateMore3& more3 = more4.more3;
        StateMore2& more2 = more3.more2;
        StateMore& more = more2.more;
        StateMsg& s = more.state;
        fill_header(&s, kState);
        s.map = game::map_id();
        s.bonfire = game::last_bonfire();
        s.players = static_cast<uint8_t>(game::member_count());
        bool invader = g_test_invader > 0;  // diagnostics: invaders that are not there (RemoteControl fakeinvader)
        // Admitted only: an invader that knocked and was refused still broadcasts its status for a moment.
        for (const auto& p : g_peers) invader |= p.invader && admitted(p.id) && now() - p.last_seen <= 10.0;
        const int coop = 1 + coop_guest_count();
        s.invader_present = invader ? 1 : 0;
        s.coop_players = static_cast<uint8_t>(coop);
        s.allow_invaders = invaders_allowed() ? 1 : 0;
        s.world_rules = static_cast<uint8_t>(st.world_rules);
        s.infection = st.infection ? 1 : 0;
        s.taunt = st.taunt ? 1 : 0;
        more.net_rate = static_cast<uint8_t>(g_cfg.net_rate);
        more2.seal_fogs = g_cfg.seal_boss_fogs ? 1 : 0;
        for (int i = 0; i < 6; ++i) {
            more3.scaling[i] = static_cast<int16_t>(std::max(-1000, std::min(1000, g_cfg.scaling[i])));
        }
        more4.guest_homeward = 1;
        more5.bloody = static_cast<uint8_t>(g_bloody);
        more6.vicinity = host_vicinity() ? 1 : 0;
        rules::state().invader_present = invader;
        g_host_coop_players = coop;
        broadcast(more6);
    }
}

// ---------------------------------------------------------------- guest
void guest_send_hello() {
    HelloMore2 more2{};
    more2.game = kGameRemastered;
    more2.xplay = crossplay::kXplay;
    HelloMore& more = more2.more;
    more.max_players = static_cast<uint8_t>(g_cfg.max_players);
    Hello& h = more.hello;
    fill_header(&h, kHello);
    h.protocol = g_protocol;
    h.invade = g_invade ? 1 : 0;
    more.protector = g_protect ? 1 : 0;
    more.forest = g_forest ? 1 : 0;
    more.arrival = 1;
    more2.cross_off = g_cfg.cross_play ? 0 : 1;  // 2.9.0: the host keeps us apart from PTDE players in its world
    h.soul_level = game::soul_level();
    strncpy_s(h.name, utf8(own_name()).c_str(), _TRUNCATE);
    strncpy_s(h.version, g_version.c_str(), _TRUNCATE);
    steam::accept(g_host);
    send_to(g_host, more2);
    ++g_hello_tries;
    set_step(Step::Hello);
}

// The soul levels a world's lobby publishes for its co-op players (1.7.0, "ptdesc_levels"); empty when it publishes
// none (a host before 1.7.0).
std::vector<int> lobby_levels(uint64_t lobby) {
    std::vector<int> out;
    const std::string s = steam::lobby_data(lobby, "ptdesc_levels");
    const char* p = s.c_str();
    while (*p) {
        char* end = nullptr;
        const long v = std::strtol(p, &end, 10);
        if (end == p) break;
        if (v > 0 && v < 1000) out.push_back(static_cast<int>(v));
        p = *end == ',' ? end + 1 : end;
    }
    return out;
}

// How far (in soul levels) the world's closest player is from our level range, 0 inside it; -1 when it publishes no
// levels. The range is the original game's Red Eye Orb's: 10% below our level to 20 + 10% above it.
double level_gap(int sl, const std::vector<int>& levels) {
    if (levels.empty() || sl <= 0) return -1.0;
    const double lo = sl * 0.9, hi = sl * 1.1 + 20.0;
    double best = 1e9;
    for (int v : levels) best = std::min(best, v < lo ? lo - v : v > hi ? v - hi : 0.0);
    return best;
}

// The level matching's weight for a world (kLevelPull inside our range, fading to 1 far outside it).
double level_weight(int sl, double gap) {
    if (gap < 0) return kLevelUnknown;
    const double fade = std::max(kLevelFade, sl * 0.1);
    return 1.0 + (kLevelPull - 1.0) * std::exp(-gap / fade);
}

// The soul level an invasion is matched by: ours, or a group's highest (its members as their games report it).
int invasion_level() {
    int sl = game::soul_level();
    if (g_group.lead) {
        for (uint64_t id : g_group.members) {
            for (const auto& p : g_peers) {
                if (p.id == id && p.soul_level > sl) sl = p.soul_level;
            }
        }
    }
    return sl;
}

// The worlds we invaded lately (the user's request, 2026-11-25): for kRecentInvasion seconds after our invasion of a
// world ends, our invasion searches pass over it while another world can be invaded. Dried Fingers' pull and a host's
// short InvasionCooldown (or none) are kept as they are; a frequent invader only finds a fresh world when there is
// one. With no other world, the one just invaded is invaded again. A world is its host's lobby (kept while the host
// stays in the world), or its owner when Steam tells it.
constexpr double kRecentInvasion = 30.0;
struct RecentInvasion {
    uint64_t lobby = 0;
    uint64_t host = 0;
    double ended = 0;
};
std::vector<RecentInvasion> g_recent_invasions;

// Our invasion of the world we are in is over (an invader leaving it, whatever the reason).
void note_invasion_over() {
    if (!g_invade || !g_lobby || g_step != Step::InWorld) return;
    const double t = now();
    g_recent_invasions.erase(std::remove_if(g_recent_invasions.begin(), g_recent_invasions.end(),
                                            [&](const RecentInvasion& r) {
                                                return t - r.ended > kRecentInvasion || r.lobby == g_lobby;
                                            }),
                             g_recent_invasions.end());
    g_recent_invasions.push_back(RecentInvasion{g_lobby, g_host, t});
}

// Seconds since our last invasion of this lobby's world ended, or -1.
double since_invaded(uint64_t lobby) {
    const uint64_t owner = steam::lobby_owner(lobby);
    for (const auto& r : g_recent_invasions) {
        if (r.lobby == lobby || (owner && r.host == owner)) return now() - r.ended;
    }
    return -1;
}

// A world's host by its lobby's "ptdesc_host" (2.8.0; 0 from an older host).
uint64_t lobby_host(uint64_t lobby) {
    return std::strtoull(steam::lobby_data(lobby, "ptdesc_host").c_str(), nullptr, 10);
}

// An invader's pick among the worlds found: at random, weighed by level matching (level_weight) and Dried Fingers
// (kFingersWeight), after the worlds invaded in the last kRecentInvasion seconds are set aside while others are
// there. A 1.0.0 host with Dried Fingers says so in "ptdesc_taunt", a newer one in "ptdesc_fingers".
uint64_t pick_invade_world(const std::vector<uint64_t>& all) {
    std::vector<uint64_t> found;
    double recent_age = -1;
    for (uint64_t l : all) {
        const double age = since_invaded(l);
        if (age >= 0 && age < kRecentInvasion) {
            recent_age = age;
        } else {
            found.push_back(l);
        }
    }
    if (found.size() < all.size()) {
        if (found.empty()) {
            found = all;
            LOG_INFO("[coop] The world we invaded %.0f s ago is the only one to invade: invading it again", recent_age);
        } else {
            LOG_INFO("[coop] Passing over %zu world(s) invaded in the last %.0f s (ended %.0f s ago): %zu other(s) to "
                     "invade", all.size() - found.size(), kRecentInvasion, recent_age, found.size());
        }
    }
    static std::mt19937_64 rng = [] {
        LARGE_INTEGER t{};
        QueryPerformanceCounter(&t);
        return std::mt19937_64(static_cast<uint64_t>(t.QuadPart) ^ steam::self());
    }();
    const int sl = invasion_level();
    std::vector<double> weight;
    double total = 0;
    int fingers = 0, in_range = 0, unknown = 0, pulled = 0;
    constexpr double kCovenantPull = 4.0;        // a covenant's quarry, against any other world
    constexpr double kWayOfWhiteShelter = 0.5;   // a host in the Way of White
    for (uint64_t l : found) {
        const bool f = steam::lobby_data(l, "ptdesc_fingers") == "1" || steam::lobby_data(l, "ptdesc_taunt") == "1";
        const double gap = level_gap(sl, lobby_levels(l));
        fingers += f ? 1 : 0;
        in_range += gap == 0.0 ? 1 : 0;
        unknown += gap < 0 ? 1 : 0;
        weight.push_back(level_weight(sl, gap) * (f ? kFingersWeight : 1.0));
        // 2.8.0, the covenants: a Forest Hunter is drawn to worlds whose host stands in the Darkroot Garden, a Blade
        // of the Darkmoon to hosts with sin; the Way of White shelters its own (half as likely).
        if (g_cfg.covenant_items) {
            const int vow = covenant::vow();
            const bool forest = steam::lobby_data(l, "ptdesc_map") == "0C00";
            const bool sin = steam::lobby_data(l, "ptdesc_sin") == "1";
            if (vow == covenant::kForest && forest) {
                weight.back() *= kCovenantPull;
                ++pulled;
            }
            if (vow == covenant::kDarkmoon && sin) {
                weight.back() *= kCovenantPull;
                ++pulled;
            }
            if (steam::lobby_data(l, "ptdesc_vow") == "1") weight.back() *= kWayOfWhiteShelter;
        }
        // The Gravelord Servant whose curse lies on our world: found first, as their sign was in the game.
        if (g_curse_by && g_curse_until > now() && lobby_host(l) == g_curse_by) {
            weight.back() *= kCovenantPull * 4.0;
            ++pulled;
        }
        total += weight.back();
    }
    double r = std::uniform_real_distribution<double>(0.0, total)(rng);
    size_t i = 0;
    while (i + 1 < found.size() && r >= weight[i]) r -= weight[i++];
    const bool picked_fingers =
        steam::lobby_data(found[i], "ptdesc_fingers") == "1" || steam::lobby_data(found[i], "ptdesc_taunt") == "1";
    const std::string levels = steam::lobby_data(found[i], "ptdesc_levels");
    const double picked_gap = level_gap(sl, lobby_levels(found[i]));
    if (g_curse_by && g_curse_until > now() && lobby_host(found[i]) == g_curse_by) say(kMsgGravelordFound);
    if (g_cfg.covenant_items) {
        const int vow = covenant::vow();
        if (vow == covenant::kForest && steam::lobby_data(found[i], "ptdesc_map") == "0C00") {
            say(kMsgPullForest);
        } else if (vow == covenant::kDarkmoon && steam::lobby_data(found[i], "ptdesc_sin") == "1") {
            say(kMsgPullSin);
        }
        if (pulled) LOG_INFO("[coop] %d of the worlds draw us (%ls's quarry 4 times as likely, the Gravelord Servant "
                             "who cursed our world 16 times)", pulled, covenant::vow_name(vow));
    }
    LOG_INFO("[coop] %zu world(s) to invade at SL %d: %d with a player in our level range, %d without levels, %d with "
             "Dried Fingers; picked one %s Dried Fingers, levels %s (%s), chance %.0f%%",
             found.size(), sl, in_range, unknown, fingers, picked_fingers ? "with" : "without",
             levels.empty() ? "unknown" : levels.c_str(),
             picked_gap < 0 ? "not published" : picked_gap == 0 ? "in range" : "outside the range",
             total > 0 ? 100.0 * weight[i] / total : 100.0);
    return found[i];
}

// The world we picked cannot take us (full, refused, busy, gone or silent): the next one the search found is
// tried, up to kMaxWorldTries worlds. Not once the host has let us in, and not for a knock that only tells a host
// of another version why we cannot come in.
constexpr int kMaxWorldTries = 5;

bool can_try_another() { return !g_mismatch.active && !g_worlds.empty() && g_world_tries < kMaxWorldTries; }

// How often we knock on one world before trying another: a host answering "busy" (between maps, its player down) gets
// more tries than one that does not answer at all. With no other world to try, 8, and 32 for "busy" (kBusyRetry apart,
// 1.6.0: the 24 s of patience the 8 tries 3 s apart gave, asked four times as often).
int knock_limit(bool busy) { return !can_try_another() ? (busy ? 32 : 8) : busy ? 4 : 2; }

void join_world(uint64_t lobby);

// A world of this search could not take us (`status`, a WelcomeStatus; `wait_s` for kCooldown), counted in `r`.
void note_refusal_to(Refusals& r, uint32_t status, uint32_t wait_s) {
    switch (status) {
        case kCooldown: {
            ++r.cooldown;
            const double at = now() + wait_s;
            if (wait_s > 0 && (r.open_at == 0 || at < r.open_at)) r.open_at = at;
            break;
        }
        case kBossFight: ++r.boss; break;
        case kFull: ++r.full; break;
        case kBusy: ++r.busy; break;
        default: ++r.refused; break;
    }
}

void note_refusal(uint32_t status, uint32_t wait_s) { note_refusal_to(g_refusals, status, wait_s); }

std::wstring minutes_seconds(int s) {
    wchar_t b[16];
    swprintf_s(b, L"%d:%02d", s / 60, s % 60);
    return b;
}

// No world of this search could take us. When the worlds said why (InvasionCooldown, a boss fight, full, a host
// loading or fallen), the player is told that, with the wait until the first world on cooldown opens; else `fallback`.
void finish_search(const wchar_t* fallback) {
    const Refusals r = g_refusals;
    const int worlds = r.cooldown + r.boss + r.full + r.busy + r.refused;
    const int wait = r.cooldown && r.open_at > 0 ? std::max(1, static_cast<int>(std::ceil(r.open_at - now()))) : 0;
    if (worlds > 0) {
        LOG_INFO("[coop] No world could take us: %d invaded recently (the next takes invaders in %d s), %d in a boss "
                 "fight, %d full, %d busy, %d refused", r.cooldown, wait, r.boss, r.full, r.busy, r.refused);
    }
    if (worlds + r.older + r.newer == 0) {
        finish(fallback);
    } else if (worlds == 1 && r.older + r.newer == 0) {
        finish(r.cooldown ? fmt(kMsgCooldown, minutes_seconds(wait))
               : r.boss   ? std::wstring(kMsgBossFight)
               : r.full   ? std::wstring(kMsgWorldFull)
               : r.busy   ? std::wstring(kMsgWorldBusy)
               : g_invade ? std::wstring(kMsgNoInvaders)
                          : std::wstring(fallback));
    } else {
        std::wstring parts;
        auto add = [&parts](int n, const wchar_t* what) {
            if (n > 0) parts += (parts.empty() ? L"" : L", ") + std::to_wstring(n) + L" " + what;
        };
        add(r.cooldown, L"invaded recently");
        add(r.boss, L"in a boss fight");
        add(r.full, L"full");
        add(r.busy, L"loading or fallen");
        const bool invade = g_invade;  // finish clears it
        add(r.refused, invade ? L"closed to invaders" : L"refused");
        add(r.older, L"on an older version");
        add(r.newer, L"on a newer version");
        finish(fmt(invade ? kMsgNoWorldInvade : kMsgNoWorldJoin, parts));
        if (wait) say(fmt(kMsgNextOpens, minutes_seconds(wait)));
    }
}

bool try_next_world(const char* why) {
    if (!can_try_another()) return false;
    LOG_INFO("[coop] %s's world: %s; trying another (%zu more found)", g_host ? steam::persona(g_host).c_str() : "?",
             why, g_worlds.size());
    if (g_lobby) steam::leave_lobby(g_lobby);
    if (g_host) steam::close(g_host);
    for (const auto& p : g_peers) steam::close(p.id);
    g_lobby = 0;
    g_host = 0;
    g_host_heard = 0;
    g_peers.clear();
    say(kMsgTryAnother);
    join_world(g_invade ? pick_invade_world(g_worlds) : g_worlds.front());
    return true;
}

// Enters a world's lobby and knocks (the hello). The world leaves the list of the others to try.
void join_world(uint64_t pick) {
    g_worlds.erase(std::remove(g_worlds.begin(), g_worlds.end(), pick), g_worlds.end());
    ++g_world_tries;
    g_join_retried = false;
    const int gen = ++g_join_gen;
    set_step(Step::LobbyJoin);
    steam::join_lobby(pick, [gen](bool ok, uint64_t lobby) {
        // The answer for a lobby we gave up on: leave it if Steam let us in after all.
        if (gen != g_join_gen || g_step != Step::LobbyJoin) {
            if (ok && lobby && lobby != g_lobby) steam::leave_lobby(lobby);
            return;
        }
        if (!ok) {
            if (g_mismatch.active) {
                end_mismatch(g_mismatch.host);
                return;
            }
            if (!try_next_world("could not enter its lobby")) finish_search(kMsgConnectTimeout);
            return;
        }
        g_lobby = lobby;
        g_host = steam::lobby_owner(lobby);
        g_host_heard = now();
        LOG_INFO("[coop] Entered %s's lobby", steam::persona(g_host).c_str());
        g_hello_tries = 0;
        g_last_busy = false;
        // At once, also into a lobby made a moment ago whose data has not reached us (a group invasion's way back):
        // our hello names our game and speaks protocol 10 to every host, and the host's Welcome names its game. PTDE's
        // hello takes its protocol from the lobby's data, so its knock waits for it there (guest_knock, xc F4).
        guest_send_hello();
    });
}

// The most worlds of one search named in the log (a search returns up to 50).
constexpr int kWorldsLogged = 12;

// What a guest search is, for the test guard's lines (test_worlds, test_search_held).
const char* search_what() {
    if (g_protect) return "A blade's search";
    if (g_invade) return g_forest ? "A Forest Hunter's search" : "An invasion";
    return "A join";
}

void issue_search() {
    const int gen = ++g_search_gen;
    ++g_search_waves;
    std::vector<std::pair<std::string, std::string>> filters;
    if (g_invade) {
        // Every world (each version's lobby says "ptdesc"), not only those with ptdesc_invade "1" as until 1.2.0: a
        // world in a boss fight is found too, so the invader can be told why it cannot take them.
        filters.push_back({"ptdesc", "1"});
    } else if (g_protect) {
        // A world under invasion that takes a blade of the Darkmoon (2.8.0), whatever its password.
        filters.push_back({"ptdesc_blue", "1"});
    } else {
        filters.push_back({"ptdesc_key", g_key});
    }
    g_mismatch = Mismatch{};
    steam::find_lobbies(filters, 50, [gen](std::vector<uint64_t> found) {
        LOG_INFO("[coop] Lobby list returned %zu", found.size());
        // A newer request replaces this one. An older empty answer must not cancel the retry.
        if (gen != g_search_gen || g_step != Step::Searching) return;
        const uint64_t me = steam::self();
        found.erase(std::remove_if(found.begin(), found.end(),
                                   [me](uint64_t l) { return steam::lobby_owner(l) == me; }),
                    found.end());
        // Every world found, in the log (2.0.0): whose, its version and numbers, and what became of it here.
        int described = 0;
        auto note_world = [&described](uint64_t l, const std::string& what) {
            if (++described > kWorldsLogged) return;
            LOG_INFO("[coop] World found: %s: %s", describe_world(l).c_str(), what.c_str());
        };
        // A test machine's search takes the named hosts' worlds only, before anything else: never a stranger's, also
        // not to knock on a world of another version (test_worlds). A join's also needs our password, as always.
        test_worlds(&found, search_what());
        // A world that takes no invaders at all (AllowInvaders off, or an older host's boss fight) is left out.
        if (g_invade) {
            for (uint64_t l : found) {
                if (steam::lobby_data(l, "ptdesc_invade") != "1" && steam::lobby_data(l, "ptdesc_boss") != "1") {
                    note_world(l, "takes no invaders (AllowInvaders off)");
                }
            }
            found.erase(std::remove_if(found.begin(), found.end(),
                                       [](uint64_t l) {
                                           return steam::lobby_data(l, "ptdesc_invade") != "1" &&
                                                  steam::lobby_data(l, "ptdesc_boss") != "1";
                                       }),
                        found.end());
        }
        if (found.empty()) {
            finish(g_protect ? (g_protect_quiet ? L"" : kMsgBladeNone) : kMsgNoOne);
            return;
        }
        if (g_protect) {
            // Another version's world is passed over in silence: its own blades can answer it.
            found.erase(std::remove_if(found.begin(), found.end(),
                                       [](uint64_t l) { return !same_version(lobby_version(l)); }),
                        found.end());
            if (found.empty()) {
                finish(g_protect_quiet ? L"" : kMsgBladeNone);
                return;
            }
            say(kMsgBladeCalled);
        }
        // Sessions of another Prepare to Co-op version cannot be joined or invaded: they are set apart and,
        // when nothing else was found, reported.
        std::vector<uint64_t> other;
        for (uint64_t l : found) {
            if (!same_version(lobby_version(l))) {
                other.push_back(l);
                note_world(l, "another version (its protocol " + std::to_string(lobby_version(l).protocol) +
                                  ", ours " + std::to_string(g_protocol) + ")");
            }
        }
        found.erase(std::remove_if(found.begin(), found.end(),
                                   [](uint64_t l) { return !same_version(lobby_version(l)); }),
                    found.end());
        g_refusals.older = g_refusals.newer = 0;
        for (uint64_t l : other) ++(lobby_version(l).protocol > g_protocol ? g_refusals.newer : g_refusals.older);
        if (found.empty()) {
            // Knock anyway: the host refuses us for the version and learns why we cannot come in. An invader knocks
            // on a world it has not knocked on in this run (g_version_knocked), else only says why.
            uint64_t knock = other.front();
            if (g_invade) {
                knock = 0;
                for (uint64_t l : other) {
                    if (!g_version_knocked.count(l)) {
                        knock = l;
                        break;
                    }
                }
                if (!knock) {
                    finish(L"");
                    show_invade_mismatch(other);
                    return;
                }
                g_version_knocked.insert(knock);
                LOG_INFO("[coop] Knocking on a world of another version (protocol %u, Prepare to Co-op %s) so its host "
                         "learns why invaders cannot come in", lobby_version(knock).protocol,
                         version_text(lobby_version(knock)).c_str());
            }
            g_mismatch.active = true;
            g_mismatch.host = lobby_version(knock);
            found.push_back(knock);
        }
        // A 1.3.0 host's world in a boss fight (ptdesc_boss) or invaded lately (ptdesc_cooldown: until when, in Steam's
        // clock) is passed over without a knock and counted for the line the invader sees when no world can take them,
        // with how long until the first world on cooldown opens. The cooldown goes first, as in host_answer: a world in
        // a boss fight keeps its cooldown running, and that wait is the least the invader still has.
        if (g_invade) {
            const uint32_t t = steam::server_time();
            // A 1.6.0 host's world at its invader limit ("ptdesc_inv_room" 0) is passed over the same way; an older
            // host says nothing of it, and its answer decides.
            std::vector<uint64_t> open;
            int cooling = 0, fighting = 0, full = 0;
            for (uint64_t l : found) {
                const uint32_t until = static_cast<uint32_t>(
                    std::strtoul(steam::lobby_data(l, "ptdesc_cooldown").c_str(), nullptr, 10));
                if (t && until > t) {
                    note_refusal(kCooldown, until - t);
                    ++cooling;
                    note_world(l, "invaded recently (takes invaders again in " + std::to_string(until - t) + " s)");
                } else if (steam::lobby_data(l, "ptdesc_invade") != "1") {
                    note_refusal(kBossFight, 0);
                    ++fighting;
                    note_world(l, "in a boss fight");
                } else if (steam::lobby_data(l, "ptdesc_inv_room") == "0") {
                    note_refusal(kFull, 0);
                    ++full;
                    note_world(l, why_full(l));
                } else {
                    open.push_back(l);
                    const std::string places = steam::lobby_data(l, "ptdesc_inv_room");
                    note_world(l, places.empty() ? std::string("open") : "open (" + places + " invader place(s))");
                }
            }
            if (cooling || fighting || full) {
                LOG_INFO("[coop] Worlds passed over: %d invaded recently (InvasionCooldown), %d in a boss fight, %d with "
                         "as many invaders as they take", cooling, fighting, full);
            }
            if (open.empty()) {
                // None of our version can take us now (2026-11-25: DarKevin's world on cooldown beside Confusion's of
                // 1.2.0): a knock on a world of another version not knocked on in this run tells its host why, and
                // then the invader hears why nobody could take them.
                uint64_t knock = 0;
                for (uint64_t l : other) {
                    if (!g_version_knocked.count(l)) {
                        knock = l;
                        break;
                    }
                }
                if (!knock) {
                    finish_search(kMsgNoOne);
                    return;
                }
                g_version_knocked.insert(knock);
                LOG_INFO("[coop] Knocking on a world of another version (protocol %u, Prepare to Co-op %s) so its host "
                         "learns why invaders cannot come in (no world of ours can take us now)",
                         lobby_version(knock).protocol, version_text(lobby_version(knock)).c_str());
                g_mismatch.active = true;
                g_mismatch.host = lobby_version(knock);
                g_mismatch.no_one = true;
                open.push_back(knock);
            }
            found.swap(open);
        } else {
            for (uint64_t l : found) note_world(l, l == found.front() ? "we knock here" : "found");
        }
        if (g_invade && g_forest) {
            // The Cat Covenant Ring: only a world whose host is in the forest.
            const std::string map = g_forest_map, host = g_forest_host;
            found.erase(std::remove_if(found.begin(), found.end(),
                                       [&map, &host](uint64_t l) {
                                           if (steam::lobby_data(l, "ptdesc_map") != map) return true;
                                           if (host.empty()) return false;
                                           std::string name = steam::lobby_data(l, "ptdesc_name");
                                           for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                                           return name.find(host) == std::string::npos;
                                       }),
                        found.end());
            if (found.empty()) {
                finish(L"");
                return;
            }
            if (g_forest_quiet) {
                g_forest_quiet = false;
                say(kMsgForestCalled);
            }
        }
        const uint64_t pick = g_invade ? pick_invade_world(found) : found.front();
        g_worlds = found;
        g_world_tries = 0;
        join_world(pick);
    });
}

void guest_search() {
    g_search_waves = 0;
    g_refusals = Refusals{};
    set_step(Step::Searching);
    if (test_search_held(search_what())) {
        finish(g_protect_quiet || g_forest_quiet ? L"" : kMsgTestNoHosts);
        return;
    }
    issue_search();
}

const wchar_t* rules_text(int world_rules) {
    return world_rules == 1   ? kMsgRulesHostile
           : world_rules == 2 ? kMsgRulesTeams
           : world_rules == 3 ? kMsgRulesFreeForAll
                              : kMsgRulesNone;
}

void apply_host_rules(int world_rules, bool infection, bool taunt) {
    auto& st = rules::state();
    st.world_rules = world_rules;
    g_host_curse = infection;
    apply_curse();
    st.taunt = taunt;
    // Changes the host makes while we are there (Ominous Tome, Dried Fingers, Cursed Pendant) are shown to guests,
    // and a curse also when the guest arrives in a world that is already cursed.
    if (g_step != Step::InWorld || g_invade) return;
    if (g_seen_rules >= 0 && world_rules != g_seen_rules) say(rules_text(world_rules));
    if (g_seen_taunt == 0 && taunt) say(kMsgTaunt);
    if (g_seen_taunt == 1 && !taunt) say(kMsgTauntOff);
    if (g_seen_infection != 1 && infection) say(kMsgCursed);
    if (g_seen_infection == 1 && !infection) {
        say(kMsgCurseLifted);
        rules::end_disasters(true);  // this game runs the host's world's events too, phantoms included
    }
    g_seen_rules = world_rules;
    g_seen_taunt = taunt ? 1 : 0;
    g_seen_infection = infection ? 1 : 0;
}

// `arrival`: WelcomeMore2.arrival (kArrivalPoint from a host that sends none).
void guest_on_welcome(const Welcome& w, uint32_t wait_s, uint8_t arrival) {
    if (g_step != Step::Hello) return;
    if (w.status == kBusy && g_hello_tries < knock_limit(true)) {
        g_last_busy = true;
        set_step(Step::Hello);
        g_step_since = now() - (kHelloWait - kBusyRetry);  // the next knock in kBusyRetry
        return;
    }
    if (w.status == kBossFight || w.status == kCooldown) {
        if (w.status == kBossFight) {
            LOG_INFO("[coop] The host's world is in a boss fight");
        } else {
            LOG_INFO("[coop] The host's world was invaded recently: it takes invaders again in %u s", wait_s);
        }
        note_refusal(w.status, wait_s);
        if (try_next_world(w.status == kBossFight ? "in a boss fight" : "invaded recently")) return;
        finish_search(kMsgBossFight);
        return;
    }
    if (w.status == kVersion || (w.status != kOk && g_mismatch.active)) {
        LOG_INFO("[coop] The host refused us (status %u: another Prepare to Co-op version)", w.status);
        const PeerVersion host = g_mismatch.active ? g_mismatch.host : lobby_version(g_lobby);
        end_mismatch(host);
        return;
    }
    if (w.status == kEditionMix) {
        // 2.9.0: a PTDE game of 2.8.0 or older is in that world, and it cannot play beside the other edition.
        LOG_INFO("[coop] The host refused us: a player in its world has a Prepare to Co-op older than 2.9.0, which "
                 "cannot play beside the other edition");
        note_refusal(w.status, 0);
        if (try_next_world("a player there cannot play beside the other edition")) return;
        finish_search(kMsgEditionMix);
        return;
    }
    if (w.status == kCrossPlayOff) {
        // 2.9.0: CrossPlay keeps the editions apart in that world, ours (a PTDE player is there) or another player's
        // (they turned it off, and we are of the other edition).
        const char* why = g_cfg.cross_play ? "a player there has CrossPlay off, and we play the other edition"
                                           : "a Prepare to Die Edition player is there, and our CrossPlay is off";
        LOG_INFO("[coop] The host refused us: %s", why);
        note_refusal(w.status, 0);
        if (try_next_world(why)) return;
        finish_search(g_cfg.cross_play ? kMsgCrossPlayOffTheirs : kMsgCrossPlayOffOurs);
        return;
    }
    if (w.status != kOk) {
        LOG_INFO("[coop] The host refused us (status %u)", w.status);
        note_refusal(w.status, 0);
        if (try_next_world(w.status == kFull ? "full" : w.status == kRefused ? "refused" : "busy")) return;
        finish_search(w.status == kFull || w.status == kRefused ? kMsgNoOne : kMsgConnectTimeout);
        return;
    }
    // The invitation's length comes from the host's packet: the game's reader would take it as the buffer's size.
    if (w.invitation_size < 8 || w.invitation_size > sizeof(w.invitation)) {
        LOG_ERROR("[coop] The host's invitation has a bad length (%u bytes); not joining", w.invitation_size);
        finish(kMsgConnectTimeout);
        return;
    }
    if (!game::in_game() || !game::own_world() || game::loading()) {
        finish(kMsgConnectTimeout);
        return;
    }
    const int type = game::chr_type();
    if (type != 0 && type != 8) {
        LOG_INFO("[coop] Joining needs our own body (chr type %d)", type);
        finish(kMsgConnectTimeout);
        return;
    }
    auto& st = rules::state();
    st.active = true;
    st.guest = true;
    st.invader = g_invade;
    st.own_chr_type = type;
    st.protector = g_protect;  // a blade of the Darkmoon arrives as a phantom, not in their own body (rules.cpp)
    apply_host_rules(w.world_rules, w.infection != 0, w.taunt != 0);
    g_host_coop_players = w.coop_players ? w.coop_players : 1;
    g_home_bonfire = game::last_bonfire();
    g_home_map = game::map_id();
    if (g_invade || g_protect) {
        // An invader comes back to where they stood, and so does a blade of the Darkmoon (2.8.0), summoned from
        // wherever they were: not to their bonfire, with the way to do again.
        take_stand(&g_home_stand, g_protect ? "Summoned" : "Invading");
    } else {
        g_home_stand = Stand{};
    }
    g_host_map = w.map;
    st.host_map = w.map;
    g_host_bonfire = w.bonfire;
    // Until the guest rests, a death uses the host's bonfire. Set before the join: the reload can run inside it.
    if (w.bonfire >= 0 && !g_invade) g_guest_bonfire = w.bonfire;
    game::Vec3 pos{w.pos[0], w.pos[1], w.pos[2]};
    int join_map = w.map;
    float join_angle = w.angle;
    // A co-op guest stands where the game stands a player at the host's last bonfire when that is the join's map
    // (rules::arm_join_bonfire), not on the welcome's point. A blade of the Darkmoon and an invader keep theirs, a
    // black invasion point, unless the host had none near it and said kArrivalBonfire: then they stand at that
    // bonfire too.
    const bool at_bonfire = (!g_invade && !g_protect) || arrival == kArrivalBonfire;
    int join_bonfire = at_bonfire && w.bonfire >= 0 &&
                               static_cast<uint32_t>(game::bonfire_map(w.bonfire)) ==
                                   (static_cast<uint32_t>(w.map) & 0xFFFF0000u)
                           ? w.bonfire
                           : -1;
    if (!g_invade && g_group_stand.valid && g_group.phase == GroupPhase::Rejoining && g_host == g_group.leader) {
        // A group invasion's guest coming back: where we stood in this world when the group went, not the host's
        // bonfire (1.9.0).
        join_bonfire = -1;
        join_map = g_group_stand.map;
        pos = g_group_stand.pos;
        join_angle = g_group_stand.angle;
        LOG_INFO("[coop] Group invasion: back in %s's world where we stood when the group went (%.2f, %.2f, %.2f) in "
                 "map %08X, not at the host's bonfire", steam::persona(g_host).c_str(), pos.x, pos.y, pos.z,
                 static_cast<uint32_t>(join_map));
    }
    if (!g_invade) g_group_stand = Stand{};  // once
    // The lone-member timer of the session we left last (game::kSessIdleTimer) would end this join 10 s after that
    // leave, before its load: stopped first.
    if (const float left = game::stop_idle_timer()) {
        LOG_INFO("[coop] The game's timer from our last session had %.1f s left (it would have ended this join): "
                 "stopped", left);
    }
    rules::arm_join_bonfire(join_bonfire);
    if (!game::join_from_invitation(w.invitation, w.invitation_size, join_map, pos, join_angle)) {
        rules::arm_join_bonfire(-1);
        finish(kMsgConnectTimeout);
        return;
    }
    // Deaths in the host's world respawn at the host's last bonfire (until the guest rests at one there). Our game's
    // last bonfire stays our own world's until the join has taken us there (guest_arrived writes it). Written here, a
    // join left before its load kept the host's bonfire as ours, and the trip home and the save took it (xplay14,
    // 2026-12-03: a join stalled at step 2 was left, and 1022960 became the Catacombs' 1302960).
    g_join_seen = false;
    set_step(Step::Joining);
    say(g_invade ? kMsgBreakInStart : kMsgGuestStart);
    LOG_INFO("[coop] Joining %s: map %08X bonfire %d, own type %d, home bonfire %d",
             steam::persona(g_host).c_str(), w.map, w.bonfire, type, g_home_bonfire);
}

// Where we stand now, if it is a spot to come back to: on a floor, alive, out of a load. `what` names it in the log.
bool take_stand(Stand* s, const char* what) {
    *s = Stand{};
    const uintptr_t me = game::player();
    uintptr_t floor = 0;
    game::Vec3 at{};
    float angle = 0;
    if (!me || game::loading() || world::local_dead() || !read_ptr(me + kChrFloor, &floor) || !floor ||
        !game::position(&at, &angle)) {
        LOG_INFO("[coop] %s: we stand on no floor now; the way back goes to the bonfire", what);
        return false;
    }
    s->valid = true;
    s->map = static_cast<int>(static_cast<uint32_t>(game::map_id()) & 0xFFFF0000u);
    s->pos = at;
    s->angle = angle;
    LOG_INFO("[coop] %s: we stand at (%.2f, %.2f, %.2f) in map %08X; the way back comes here", what, at.x, at.y, at.z,
             static_cast<uint32_t>(s->map));
    return true;
}

// The next load into the spot's map stands us there (rules::place_next_load_home).
void arm_home_stand(const char* why) {
    if (!g_home_stand.valid) return;
    rules::place_next_load_home(g_home_stand.map, g_home_stand.pos.x, g_home_stand.pos.y, g_home_stand.pos.z,
                                g_home_stand.angle);
    if (!g_home_stand.armed) {
        g_home_stand.armed = true;
        g_home_stand.loads_at = rules::placements();
        g_home_stand.trip_at = now();
        LOG_INFO("[coop] The way home goes to where we stood (%s)", why);
    }
}

// Home again: true while we are still on the way to where we stood. The game's own way home (its victory's or death's
// load) goes to our bonfire's map; when the spot lies in another block, one more load takes us there.
bool home_stand_pending() {
    Stand& s = g_home_stand;
    if (!s.valid) return false;
    if (!s.armed) arm_home_stand("home");
    if (s.second && (game::loading() || now() - s.second_at < 3.0)) return true;  // that load is on its way
    // The way home's own load first (see kHomeLoadWait): no look at where we are before one has placed us.
    if (!s.second && rules::placements() == s.loads_at) {
        if (now() - s.trip_at < kHomeLoadWait) return true;
        LOG_INFO("[coop] No load home in %.0f s since the way home began", kHomeLoadWait);
    }
    game::Vec3 at{};
    float angle = 0;
    const int map = static_cast<int>(static_cast<uint32_t>(game::map_id()) & 0xFFFF0000u);
    const bool have = game::position(&at, &angle);
    const float dx = at.x - s.pos.x, dy = at.y - s.pos.y, dz = at.z - s.pos.z;
    const float away = have ? std::sqrt(dx * dx + dy * dy + dz * dz) : -1.0f;
    if ((map == s.map && have && away < 3.0f) || s.second) {
        if (map == s.map && have && away < 3.0f) {
            LOG_INFO("[coop] Home where we stood (%.1f m from it)", away);
        } else {
            LOG_INFO("[coop] Home in map %08X, %.1f m from where we stood in map %08X, after one more load: left so",
                     static_cast<uint32_t>(map), away, static_cast<uint32_t>(s.map));
        }
        s = Stand{};
        return false;
    }
    s.second = true;
    s.second_at = now();
    LOG_INFO("[coop] Home in map %08X, %.1f m from where we stood in map %08X: one more load there",
             static_cast<uint32_t>(map), away, static_cast<uint32_t>(s.map));
    arm_home_stand("one more load");
    world::warp_now(s.map, -1);
    return true;
}

void warp_home() {
    g_home_warp_sent = true;
    const uintptr_t gm = game::game_man();
    if (g_home_stand.valid) {
        // An invader: where we stood when the invasion was accepted (1.9.0); our last bonfire stays our respawn.
        LOG_INFO("[coop] Warping home to where we stood (%.2f, %.2f, %.2f) in map %08X (bonfire %d stays our last)",
                 g_home_stand.pos.x, g_home_stand.pos.y, g_home_stand.pos.z, static_cast<uint32_t>(g_home_stand.map),
                 g_home_bonfire);
        if (g_home_bonfire >= 0) *ptr<int>(gm + game::kGmLastBonfire) = g_home_bonfire;
        arm_home_stand("our own warp home");
        world::warp_now(g_home_stand.map, -1);
    } else if (g_home_bonfire >= 0) {
        // The map named is the one the warp goes to, the bonfire's (not g_home_map, where the join began: xplay16).
        const int map = game::bonfire_map(g_home_bonfire);
        LOG_INFO("[coop] Warping home (bonfire %d, map %08X)", g_home_bonfire, static_cast<uint32_t>(map));
        *ptr<int>(gm + game::kGmLastBonfire) = g_home_bonfire;
        world::warp_now(map, -1);
    } else {
        LOG_INFO("[coop] Warping home (bonfire %d, map %08X)", g_home_bonfire, g_home_map);
        world::warp_now(g_home_map, -1);
    }
    const int own = rules::state().own_chr_type;
    if (own >= 0) *ptr<int>(game::game_data_man() + kGdmNextChrType) = own;
}

// ---------------------------------------------------------------- our save keeps our own last bonfire
// The game's save (0x2C61C0, PTDE 0xEBA1F0: rcx GameMan, rdx the buffer, r8d its size, al true when written; its one
// call, 0x2C9E0E, PTDE 0xEBABAC, on the game thread) writes GameMan+0xB34 as it stands (PTDE +0xB04). In someone
// else's world (GameMan+0xB7F 0, PTDE +0xB4F) it saves the map to come back to (0x2C99F0, PTDE 0xEB93A0: +0xB00,
// PTDE +0xAD0) instead of the one we stand in, so the save loads at home. There a co-op guest's or a blade's last
// bonfire is the session's (our respawn in the host's world, guest_arrived), and a quit to the title or any other save
// there gave our own world the host's bonfire. In someone else's world the save gets our own (g_home_bonfire), and the
// game's field is put back once the save has it (unless the save wrote its own default there: it has no map).
constexpr uintptr_t kSaveWorldCall = 0x2C9E0E;  // PTDE 0xEBABAC: call 0x2C61C0
constexpr uintptr_t kSaveWorld = 0x2C61C0;      // PTDE 0xEBA1F0
using SaveWorldFn = uint8_t (*)(uintptr_t, void*, uint32_t);
uintptr_t g_save_world = 0;

uint8_t hk_save_world(uintptr_t game_man, void* buffer, uint32_t size) {
    const uintptr_t gm = game::game_man();
    const bool away = gm && g_role == Role::Guest && !g_invade && g_home_bonfire >= 0 && !game::own_world();
    const int held = away ? *ptr<int>(gm + game::kGmLastBonfire) : -1;
    const bool ours = away && held != g_home_bonfire;
    if (ours) {
        *ptr<int>(gm + game::kGmLastBonfire) = g_home_bonfire;
        static int told = -2;
        if (told != held) {
            told = held;
            LOG_INFO("[coop] A save in the host's world: our own last bonfire %d goes into it, not our respawn here %d",
                     g_home_bonfire, held);
        }
    }
    const uint8_t saved = reinterpret_cast<SaveWorldFn>(g_save_world)(game_man, buffer, size);
    if (ours && *ptr<int>(gm + game::kGmLastBonfire) == g_home_bonfire) *ptr<int>(gm + game::kGmLastBonfire) = held;
    return saved;
}

std::string key_text(const std::vector<int32_t>& v) {
    std::string s;
    for (int32_t id : v) s += (s.empty() ? "" : " ") + std::to_string(id);
    return s.empty() ? "none" : s;
}

bool holds(const std::vector<int32_t>& v, int32_t id) { return std::find(v.begin(), v.end(), id) != v.end(); }

void guest_go_home(const std::wstring& why, const char* reason) {
    LOG_INFO("[coop] Going home (%s; session state %d, step %d)", reason, game::session_state(), game::join_step());
    note_invasion_over();
    knell::left_session("the trip home started");
    g_blossoms_home = true;
    if (!g_invade && g_step == Step::InWorld) {
        const std::vector<int32_t> now_keys = items::key_items();
        g_keys_carried.clear();
        for (int32_t id : now_keys) {
            if (world_key(id) && !holds(g_keys_arrival, id) && !holds(g_keys_lent, id)) g_keys_carried.push_back(id);
        }
        for (int32_t id : g_keys_gained) {
            if (!holds(g_keys_carried, id)) g_keys_carried.push_back(id);  // gone from here after a load
        }
        g_keys_home_at = 0;
        LOG_INFO("[coop] Key items as we leave: %s (gained here: %s)", key_text(now_keys).c_str(),
                 key_text(g_keys_carried).c_str());
        for (int32_t id : g_keys_carried) items::keep_key_for_home(id);  // in case the last poll missed one
        LOG_INFO("[coop] Key range as we leave: %s", items::key_layout().c_str());
    }
    if (!why.empty()) say(why);
    auto& st = rules::state();
    st.leaving = true;
    // Left once the game has asked for its reload into the host's world (kJoinReload): that reload is the game's to
    // finish. The game's own leave below only marks the session's end until the reload is done; setting the step to 0
    // here cut the reload off, and the game went to the title with its improper-quit notice (xplay15b, 2026-12-03: a
    // Remastered guest whose PTDE host closed its game as the reload began). Home then goes from the host's world, as
    // for a guest who is there.
    const bool reload_ahead = game::join_step() == kJoinReload;
    if (game::session_state() != 0) game::leave_session();
    if (!reload_ahead) game::set_join_step(0);
    if (g_lobby) steam::leave_lobby(g_lobby);
    g_lobby = 0;
    if (reload_ahead || game::loading() || !game::own_world()) {
        // Still in the host's world (or in a load, which may be the game's own way out, or with the game's reload
        // into it still to come): the warp home is made once a character is in a map that is not ours (see
        // GoingHome), never on top of a load.
        g_home_warp_sent = false;
        set_step(Step::GoingHome);
        if (game::in_game() && !game::loading() && !game::own_world()) warp_home();
    } else {
        finish(L"");
    }
}

// What guest_on_welcome set up for a join that did not happen, taken back: the join step and the guest's or invader's
// rules. Our own last bonfire it leaves alone (guest_arrived takes the host's into it). Until 1.4.0 a join that ran out
// of time left the host's bonfire as our own last one.
void undo_join_setup() {
    game::set_join_step(0);
    rules::arm_join_bonfire(-1);
    reset_rules();
}

// The game session of our join ended before its load, with us still at home: we knock once more. In the 2026-10-25
// test the first invasion of a world after an invasion of it always fell through this way (the game's own leave,
// 0.5 to 3.5 s into the join), and the player's own retry always got in. Still in the host's lobby, so the hello goes
// at once; the host answers with a new invitation. Once per world (join_world), then home as before.
bool retry_join() {
    if (g_join_retried || !g_host || !g_lobby || game::session_state() != 0 || !game::in_game() || game::loading() ||
        !game::own_world()) {
        return false;
    }
    g_join_retried = true;
    LOG_INFO("[coop] The join fell through before the load (session state 0, join step %d): asking %s again",
             game::join_step(), steam::persona(g_host).c_str());
    // As before the join: guest_on_welcome set the rules that make us a guest or an invader and armed the join's stand
    // at the host's bonfire (our own last bonfire it leaves alone).
    game::set_join_step(0);
    rules::arm_join_bonfire(-1);
    reset_rules();
    g_hello_tries = 0;
    g_last_busy = false;
    say(kMsgJoinRetry);
    guest_send_hello();
    return true;
}

// The tag of a player's game for the arrival lines (kTagPtde): from their hello (a host's view of its joiner) or their
// Info (the others'; a new guest's Info goes to everyone from its join on, long before its arrival), this session.
// Empty while neither has come: no tag rather than a wrong one.
std::wstring edition_tag(uint64_t id) {
    const PeerInfo* p = find_peer(id);
    if (!p || p->game == kGameUnknown) return L"";
    return p->game == kGameRemastered ? kTagRemastered : kTagPtde;
}

// The tag of the world we arrived in: its host's game, from this join's Welcome (a host of 2.8.0 or older sends no
// game: PTDE).
std::wstring host_edition_tag() {
    const auto it = g_peer_game.find(g_host);
    if (!g_host || it == g_peer_game.end()) return L"";
    return it->second == kGameRemastered ? kTagRemastered : kTagPtde;
}

// Our own arrival's line with the world's tag behind its first sentence: "Joined another world! [PTDE]", "Invaded
// another world! [Remastered] Defeat 2 players".
std::wstring tag_first_sentence(std::wstring line, const std::wstring& tag) {
    if (tag.empty()) return line;
    const size_t end = line.find(L'!');
    if (end == std::wstring::npos) return line + tag;
    line.insert(end + 1, tag);
    return line;
}

// An arrival's line that waits for the player's game (edition_tag). A guest hears that a fellow arrived from the host,
// and the fellow's own first Info, which names its game, can come a moment later (xplay21b: 0.1 s later, two games
// whose Steam connection was still being made). The line waits for that Info and shows the moment it came (an older
// game's names no game: no tag), at most kTagWaitS, then with the tag known by then; a player who leaves first gets
// theirs right before the leave's (flush_untagged_arrival). kTagWaitS is how long the game's frames of a player wait
// for its member here (kHoldFor; PTDE's crossplay.cpp kHoldMs): the player's arrival is in our game only once its game
// is in ours, over the same Steam link its Info takes. It was 2 s until xc F2 (2026-12-05): a rejoining player's link
// with ours had to be made again ("P2P ... failed (4)") and its Info came 3.5 s after the host's word, so a Remastered
// guest showed "d1t1 has joined!" with no tag.
struct UntaggedArrival {
    uint64_t who;
    const wchar_t* line;
    std::wstring name;
    double until;
};
std::vector<UntaggedArrival> g_untagged_arrivals;
constexpr double kTagWaitS = 15.0;

void say_arrival(uint64_t who, const wchar_t* line, const std::wstring& name) {
    const PeerInfo* p = find_peer(who);
    if (g_role == Role::Guest && edition_tag(who).empty() && (!p || p->pos_at == 0)) {
        g_untagged_arrivals.push_back({who, line, name, now() + kTagWaitS});
        return;
    }
    say(fmt(line, name + edition_tag(who)));
}

// Every frame: the waiting lines whose player's game came, or whose wait is over (dropped once we left the session).
void untagged_arrivals_tick() {
    if (g_role == Role::None) g_untagged_arrivals.clear();
    for (auto it = g_untagged_arrivals.begin(); it != g_untagged_arrivals.end();) {
        const std::wstring tag = edition_tag(it->who);
        const PeerInfo* p = find_peer(it->who);
        const bool info = p && p->pos_at > 0;  // their Info came (a game older than 2.9.0 names none: no tag)
        if (tag.empty() && !info && now() < it->until) {
            ++it;
            continue;
        }
        say(fmt(it->line, it->name + tag));
        it = g_untagged_arrivals.erase(it);
    }
}

// A player the host says left (kLeft): their arrival's line, if it still waits for their game, goes first.
void flush_untagged_arrival(uint64_t who) {
    for (auto it = g_untagged_arrivals.begin(); it != g_untagged_arrivals.end();) {
        if (it->who != who) {
            ++it;
            continue;
        }
        say(fmt(it->line, it->name + edition_tag(who)));
        it = g_untagged_arrivals.erase(it);
    }
}

// Test (stress "infohold MS"): as a guest, a fellow guest's Info is dropped until MS ms after the host says it arrived,
// so the host's word comes first, as in xplay21b. Set it before the other player joins (a player who was there
// before us never arrives: its Info stays held); 0, the default, holds nothing.
std::atomic<int> g_test_info_hold_ms{0};
std::map<uint64_t, double> g_test_arrived;  // game thread: when the host said each player arrived, while a hold is set
std::set<uint64_t> g_test_held_told;        // the players whose hold was logged (once per stay)

// A player who left (kLeft), or everyone (0, our session ended): their next join is held again (xplay21e: the first
// join's arrival time let the second join's Info through).
void test_forget(uint64_t id) {
    if (!id) {
        g_test_arrived.clear();
        g_test_held_told.clear();
        return;
    }
    g_test_arrived.erase(id);
    g_test_held_told.erase(id);
}

bool test_info_held(uint64_t from) {
    const int ms = g_test_info_hold_ms.load();
    if (ms <= 0 || g_role != Role::Guest || from == g_host) return false;
    const auto it = g_test_arrived.find(from);
    const bool held = it == g_test_arrived.end() || now() < it->second + ms / 1000.0;
    if (held && g_test_held_told.insert(from).second) {
        LOG_INFO("[coop] Test (infohold %d): %s's Info is held back until %d ms after the host says it arrived", ms,
                 steam::persona(from).c_str(), ms);
    }
    return held;
}

void guest_arrived() {
    set_step(Step::InWorld);
    // Our respawn in the host's world: the host's bonfire (or our own rest there), in the game's last bonfire from here
    // on; until now it held our own world's (guest_on_welcome). Our saves here keep our own (hk_save_world).
    if (!g_invade && g_guest_bonfire >= 0) {
        if (const uintptr_t gm = game::game_man()) *ptr<int>(gm + game::kGmLastBonfire) = g_guest_bonfire;
    }
    if (!g_invade) {
        g_keys_arrival = items::key_items();
        g_keys_seen = g_keys_arrival;
        g_keys_gained.clear();
        g_keys_lent.clear();
        g_keys_lent_told = false;
        g_keys_polled = now();
        LOG_INFO("[coop] Key items on arrival: %s", key_text(g_keys_arrival).c_str());
        LOG_INFO("[coop] Key range on arrival: %s", items::key_layout().c_str());
    }
    if (g_invade) {
        const int charges = items::estus_charges();
        if (charges > kInvaderEstus && items::set_estus_charges(kInvaderEstus)) {
            if (g_estus_kept == 0) g_estus_arrival = charges;
            g_estus_kept += charges - kInvaderEstus;
            LOG_INFO("[coop] Estus Flask: %d charges for the invasion, %d set aside until we are home", kInvaderEstus,
                     charges - kInvaderEstus);
        } else if (charges > kInvaderEstus) {
            LOG_ERROR("[coop] Estus Flask: could not set it to %d charges for the invasion (it has %d)", kInvaderEstus,
                      charges);
        }
        int defeat = g_host_coop_players;
        say_on_arrival(tag_first_sentence(
            fmt(g_forest ? kMsgForestMission : kMsgBreakInMission, std::to_wstring(defeat)), host_edition_tag()));
        if (forced_open()) say_on_arrival(fmt(kMsgForcedWaits, minutes_seconds(forced_left())));
    } else {
        say_on_arrival(tag_first_sentence(g_protect ? kMsgBladeMission : kMsgGuestMission, host_edition_tag()));
        g_protect_peace = 0;
        g_protect_met = g_protect_fell = false;
        knell::joined();  // the summon arrival, once we stand (1.5.0)
    }
    if (g_reopen_world) g_reopen_said = true;  // a covenant's summon took us here: our world's reopening is said
    ArrivedMsg e{};
    e.e = player_event(kArrived, steam::self(), g_invade, utf8(own_name()));
    e.role = g_protect ? kRoleBlade : g_forest ? kRoleForest : 0;
    if (g_host) send_to(g_host, e);
    if (!g_invade) {
        g_world_wait = now();
        g_world_ours.clear();
    }
    g_copy_settles_at = now() + kCopyFallback;
}

// Host: the world's map flags for a co-op guest who has just arrived (see rules::world_flag_snapshot).
void send_world_flags(uint64_t to) {
    const std::vector<uint8_t> snap = rules::world_flag_snapshot();
    if (snap.empty()) {
        LOG_ERROR("[coop] Could not read our world's map flags for %s", steam::persona(to).c_str());
        return;
    }
    std::vector<uint8_t> msg(sizeof(Header) + snap.size());
    Header h{kMagic, kWorldFlags};
    std::memcpy(msg.data(), &h, sizeof(h));
    std::memcpy(msg.data() + sizeof(h), snap.data(), snap.size());
    const bool sent = steam::send(to, msg.data(), static_cast<uint32_t>(msg.size()), true);
    uint16_t blocks = 0;
    std::memcpy(&blocks, snap.data(), 2);
    LOG_INFO("[coop] Sent our world's map flags to %s (%u blocks, %u bytes)%s", steam::persona(to).c_str(), blocks,
             static_cast<unsigned>(msg.size()), sent ? "" : ": send failed");
}

// Host: our world's state below the map flags (the bosses killed, the bells, every NPC's state) for a co-op guest,
// with the welcome (before their game loads our world and runs its events) and again on arrival.
void send_world_globals(uint64_t to) {
    const std::vector<uint8_t> snap = rules::world_global_snapshot();
    if (snap.empty()) {
        LOG_ERROR("[coop] Could not read our world's state (flags 0-1999) for %s", steam::persona(to).c_str());
        return;
    }
    std::vector<uint8_t> msg(sizeof(Header) + snap.size());
    Header h{kMagic, kWorldGlobals};
    std::memcpy(msg.data(), &h, sizeof(h));
    std::memcpy(msg.data() + sizeof(h), snap.data(), snap.size());
    if (!steam::send(to, msg.data(), static_cast<uint32_t>(msg.size()), true)) {
        LOG_ERROR("[coop] Could not send our world's state to %s", steam::persona(to).c_str());
    }
}

// Guest: the host's world state replaces what our copy of their world had (see rules::apply_world_globals).
void on_world_globals(const uint8_t* data, uint32_t size) {
    std::string changes;
    const int changed = rules::apply_world_globals(data, size, &changes);
    drops::flags_rewritten();
    world::defeat_rebase();
    if (changed < 0) {
        LOG_ERROR("[coop] The host's world state did not fit (%u bytes); our copy stays as it was", size);
    } else if (changed > 0) {
        LOG_INFO("[coop] Took the host's world state (flags 0-1999): %d differed from our copy (%s%s)", changed,
                 changes.c_str(), changed > 24 ? " ..." : "");
    } else {
        LOG_INFO("[coop] Took the host's world state (flags 0-1999): our copy had it already");
    }
}

// Guest: the host's map flags replace our copy of the host's world (every map, not only the one we joined in).
void on_world_flags(const uint8_t* data, uint32_t size) {
    const int written = rules::apply_world_flag_snapshot(data, size);
    drops::flags_rewritten();
    world::defeat_rebase();
    if (g_step == Step::InWorld && written >= 0) g_copy_settles_at = now() + kCopySettle;
    if (written < 0) {
        LOG_ERROR("[coop] The host's map flags did not fit our copy of their world (%u bytes); kept ours", size);
    } else {
        for (const auto& [id, on] : g_world_ours) rules::apply_remote_flag(id, on);
        LOG_INFO("[coop] Took the host's map flags (%d blocks; %zu flags of ours set again)", written,
                 g_world_ours.size());
    }
    g_world_wait = 0;
    g_world_ours.clear();
}

// A guest in the host's world: the key items that belong in the key array there and are missing from it are
// added (`held`: what it holds now). Keys gained in this world come back after a load emptied the array, and with
// a 1.2.0 host the keys of our own world that the host's world has too come along (items::travel_key only: never
// one an event takes back, which would then be both handed over here and still ours at home).
void guest_carry_keys(const std::vector<int32_t>& held) {
    std::vector<int32_t> want;
    for (int32_t id : g_keys_gained) {
        if (items::travel_key(id)) want.push_back(id);
    }
    if (g_host_world_known) {
        const std::vector<int32_t> own = items::own_key_items();
        for (int32_t id : g_host_keys) {
            if (items::travel_key(id) && holds(own, id) && !holds(want, id)) want.push_back(id);
        }
    }
    bool lent_now = false, given = false;
    for (int32_t id : want) {
        if (holds(held, id)) continue;
        const bool gained = holds(g_keys_gained, id);
        if (!items::give(id, 1)) {
            static int lines = 0;
            if (++lines <= 20) LOG_INFO("[coop] Key item %d could not be put in our inventory here", id);
            continue;
        }
        given = true;
        if (!gained && !holds(g_keys_lent, id)) {
            g_keys_lent.push_back(id);
            lent_now = true;
        }
        LOG_INFO("[coop] Key item %d is with us in the host's world: %s", id,
                 gained ? "gained here, back after a load" : "ours, and the host's world has it too");
    }
    if (lent_now && !g_keys_lent_told) {
        g_keys_lent_told = true;
        say(kMsgKeysLent);
    }
    if (given) g_keys_seen = items::key_items();
}

// A guest follows the host (its travel, its Homeward Bone) once we stand in the world: not under a menu (the bonfire
// menu's shops, the box, the level up) or a bonfire ceremony, not in a cutscene, and alive. A fallen guest respawns
// first, through every wait of a respawn (limbo, the team, the lost fight's reload), and follows once back on their
// feet; the host does not travel while it knows of a fallen teammate. True while the follow waits; a menu or a
// ceremony is pointed out every kTravelNag s.
bool follow_waits() {
    if (!game::in_game() || game::loading() || world::local_dead() || rules::cutscene_playing() ||
        rules::cutscene_loading()) {
        return true;
    }
    const bool ceremony = motion::remote_open_anim(game::player()) != 0;
    if (!ceremony && !world::menu_open()) return false;
    if (now() - g_follow_told >= kTravelNag) {
        if (g_follow_told == 0) LOG_INFO("[coop] Following the host waits for our menu to close");
        g_follow_told = now();
        text::show(ceremony ? kMsgTravelFollowSit : kMsgTravelFollowMenu, 2);
    }
    return true;
}

// A guest: the host's travel (kBonfireWarp), followed as follow_waits allows. Our own warp's request that nobody
// answers came to a host that cannot travel for guests.
void guest_travel_tick() {
    if (g_travel_asked > 0 && now() - g_travel_asked > kTravelWait) {
        g_travel_asked = 0;
        LOG_INFO("[coop] Our travel request got no answer: the host's game does not travel for guests");
        say(kMsgTravelOld);
    }
    if (g_follow_travel < 0 || follow_waits()) return;
    const int bonfire = g_follow_travel;
    g_follow_travel = -1;
    LOG_INFO("[coop] Following the host to bonfire %d", bonfire);
    rules::remote_bonfire_warp(bonfire);
}

void guest_tick() {
    const double in_step = now() - g_step_since;
    say_arrival_lines();
    // A player who falls in their own world while joining (before the game's move into the host's world) never gets
    // there: the death's reload replaces that move. Aimed at the host's bonfire as a guest's death is, it stood them
    // at that bonfire of their OWN world, half in the session, until they left (2026-10-19 19:56). The join is called
    // off at once, before the death's warp, which then takes them to their own last bonfire as any death does.
    if ((g_step == Step::Joining || g_step == Step::Loading) && game::in_game() && !game::loading() &&
        game::own_world() && world::local_dead()) {
        if (g_home_bonfire >= 0) *ptr<int>(game::game_man() + game::kGmLastBonfire) = g_home_bonfire;
        guest_go_home(kMsgFellJoining, "we fell before reaching the other world");
        return;
    }
    // Where we go back to, while the join has not taken us yet: the game's own last bonfire, which nothing of the
    // session's is in before guest_arrived. A rest at home meanwhile is the one we come back to.
    if ((g_step == Step::Joining || g_step == Step::Loading) && game::in_game() && !game::loading() &&
        game::own_world()) {
        g_home_bonfire = game::last_bonfire();
        g_home_map = game::map_id();
    }
    switch (g_step) {
        case Step::Searching:
            // A lobby list that has not come is asked for once more without restarting the wait (steam.cpp
            // sends the search again if it has been out 2 s; one the game's own search cancelled goes again
            // by itself); an empty answer still finishes as "No sessions found".
            if (g_search_waves < 2 && in_step > kSearchRetryAfter) {
                LOG_INFO("[coop] Still searching; asking Steam again");
                issue_search();
            }
            // A blade's search by itself (the ring) says nothing when no list comes, as when the list is empty.
            if (in_step > kSearchGiveUp) {
                finish(g_protect_quiet ? L"" : g_invade ? kMsgBreakInTimeout : kMsgJoinTimeout);
            }
            break;
        case Step::LobbyJoin:
            if (in_step > kLobbyJoinGiveUp && !try_next_world("its lobby could not be entered")) {
                finish_search(g_invade ? kMsgBreakInTimeout : kMsgJoinTimeout);
            }
            break;
        case Step::Hello:
            if (in_step > kHelloWait && g_mismatch.active) {
                end_mismatch(g_mismatch.host);
            } else if (in_step > kHelloWait) {
                if (g_hello_tries < knock_limit(g_last_busy)) {
                    guest_send_hello();
                } else {
                    if (g_last_busy) note_refusal(kBusy, 0);
                    if (!try_next_world(g_last_busy ? "busy" : "no answer")) finish_search(kMsgConnectTimeout);
                }
            }
            break;
        case Step::Joining: {
            const int s = game::session_state();
            if (s != 0) g_join_seen = true;
            if (s == 6) {
                g_join_leave_seen = 0;
                set_step(Step::Loading);
            } else if (s == 0 && g_join_seen) {
                // The game's own join began and ended again before its move into the other world (its idle timer
                // gave up on a host who fell as we came: 2026-11-01, an invasion that then waited out the 40 s below
                // with nothing left to wait for). Ask that world once more (it says if its player is down), else the
                // next world, else we are done.
                LOG_INFO("[coop] The game ended our join before its load (join step %d)", game::join_step());
                if (!retry_join()) {
                    undo_join_setup();
                    if (!try_next_world("the join fell through")) finish(kMsgConnectTimeout);
                }
            } else if (s == 5 || in_step > kJoiningGiveUp) {
                rules::state().leaving = true;
                if (s != 0) game::leave_session();
                undo_join_setup();
                finish(kMsgConnectTimeout);
            }
            break;
        }
        case Step::Loading:
            if (game::session_state() != 6 && in_step > kLoadingGrace) {
                // The game's own leave of our join before its move (still at home: join step 2, the idle timer at
                // 0xD2D0EC) is still going (state 7): the retry needs the session back at 0, so it waits for that
                // (at most 2.5 s; the leave took 0.5 s) instead of giving up at once (2026-11-07 13:33:57, a group's
                // second invader, whose join began 2 s after the first invader's into the same world).
                const bool home = game::in_game() && !game::loading() && game::own_world();
                if (home && !g_join_retried && game::session_state() != 0) {
                    if (g_join_leave_seen == 0) {
                        g_join_leave_seen = now();
                        LOG_INFO("[coop] The game is leaving our join before its load (session state %d); once it is "
                                 "done we knock again", game::session_state());
                    }
                    if (now() - g_join_leave_seen < 2.5) break;
                }
                g_join_leave_seen = 0;
                if (!retry_join()) guest_go_home(kMsgConnectTimeout, "the game session ended while loading");
            } else if (game::join_step() == kJoinInWorld && game::in_game() && !game::own_world()) {
                guest_arrived();
            } else if (in_step > 180.0) {
                guest_go_home(kMsgConnectTimeout, "loading took over 3 minutes");
            }
            break;
        case Step::InWorld:
            // A won invasion: home now, not on the game's own (much later) timer. A fallen invader is taken home by
            // their held death instead (invasion_won).
            if (g_invade && g_invade_won && g_invade_won_at > 0 && !world::local_dead()) {
                const double since = now() - g_invade_won_at;
                const bool reloading = g_won_host_seen && since >= 1.0 && !chr_of_peer(g_host);
                if ((since >= kWonLeaveAfter || reloading) && revenge_hold()) {
                    static double told = 0;
                    if (now() - told >= 5.0) {
                        told = now();
                        LOG_INFO("[coop] The invasion was won: our trip home waits for %zu Revenge Request(s) naming us",
                                 g_revenge_asks.size());
                    }
                } else if (since >= kWonLeaveAfter || reloading) {
                    g_invade_won_at = 0;
                    guest_go_home(L"", reloading ? "the invasion was won and the host's world is reloading"
                                                 : "the invasion was won: every co-op player of this world fell");
                    break;
                }
            }
            if (!g_invade && now() - g_keys_polled >= 2.0 && !game::loading() && game::in_game()) {
                g_keys_polled = now();
                const std::vector<int32_t> k = items::key_items();
                if (k != g_keys_seen && !k.empty()) {
                    LOG_INFO("[coop] Key items here now: %s (on arrival: %s)", key_text(k).c_str(),
                             key_text(g_keys_arrival).c_str());
                    g_keys_seen = k;
                    // A key gained here goes into the own world's key array as well (items::keep_key_for_home).
                    for (int32_t id : k) {
                        if (!world_key(id) || holds(g_keys_arrival, id) || holds(g_keys_lent, id) ||
                            holds(g_keys_gained, id)) {
                            continue;
                        }
                        g_keys_gained.push_back(id);
                        LOG_INFO("[coop] Key item %d, gained here, %s", id,
                                 items::keep_key_for_home(id) ? "is kept for home as well"
                                                              : "could not be kept for home (given back there)");
                    }
                }
                guest_carry_keys(k);
            }
            if (g_host_heard > 0 && now() >= g_quiet_grace_until) {
                const double quiet = now() - g_host_heard;
                const auto f = g_p2p_failed.find(g_host);
                const bool failed = f != g_p2p_failed.end() && f->second >= g_host_heard;
                if ((failed && quiet >= kLostQuiet) || quiet >= kLostSilent) {
                    char why[96];
                    std::snprintf(why, sizeof(why), "nothing heard from the host for %.0f s%s", quiet,
                                  failed ? ", link lost" : "");
                    guest_go_home(kMsgHostLost, why);
                    break;
                }
            }
            // Our own connection to Steam dropped (a network change): we are out of the host's lobby, so the host
            // no longer sends to us. Home now, not after the minute of silence.
            if (out_of_lobby()) {
                guest_go_home(kMsgHostLost, "we are no longer in the host's lobby (our connection to Steam dropped)");
                break;
            }
            if (g_world_wait > 0 && now() - g_world_wait > 30.0) {
                LOG_INFO("[coop] The host's map flags did not come; our copy of their world stays as it is");
                g_world_wait = 0;
                g_world_ours.clear();
            }
            if (game::session_state() != 6 && !game::loading()) {
                if (g_invade) {
                    // The game sends a finished invader home itself (its death or the host's); give it time.
                    rules::state().leaving = true;
                    if (g_lobby) steam::leave_lobby(g_lobby);
                    g_lobby = 0;
                    g_home_warp_sent = true;  // the game's own way home
                    set_step(Step::GoingHome);
                } else {
                    guest_go_home(kMsgReturnHome, "the game session ended");
                }
            }
            if (g_bone_owed && game::in_game() && !game::loading()) {
                g_bone_owed = false;
                const int taken = items::take(kHomewardBone, 1);
                LOG_INFO("[coop] The host's Homeward Bone that came during our load: %d of ours taken (%d left)", taken,
                         items::count(kHomewardBone));
            }
            // The host's Homeward Bone: follow after a moment.
            if (g_follow_bonfire >= 0 && now() >= g_follow_at && !follow_waits()) {
                const int bonfire = g_follow_bonfire;
                g_follow_bonfire = -1;
                g_guest_bonfire = bonfire;
                *ptr<int>(game::game_man() + game::kGmLastBonfire) = bonfire;
                rules::arm_trip_reload();
                world::warp_now(game::bonfire_map(bonfire), -1);
            }
            guest_travel_tick();
            break;
        case Step::GoingHome:
            if (g_invade && in_step > kInvaderHomeWait && game::in_game() && !game::own_world() && !game::loading()) {
                g_invade = false;  // the game did not send us home: do it ourselves
                guest_go_home(L"", "the invasion ended");
                break;
            }
            if (!g_home_warp_sent && game::in_game() && !game::loading() && !game::own_world()) warp_home();
            // At home with the game's reload into the host's world still to come (guest_go_home): that comes first.
            if (game::in_game() && game::own_world() && !game::loading() && game::join_step() != kJoinReload) {
                if (home_stand_pending()) break;
                if (rules::state().own_chr_type >= 0 && game::chr_type() != rules::state().own_chr_type) {
                    LOG_INFO("[coop] Home as chr type %d (was %d before joining)", game::chr_type(),
                             rules::state().own_chr_type);
                    // A blade of the Darkmoon came as a white phantom (2.8.0): never left one at home.
                    if (rules::state().protector && rules::set_player_chr_type(rules::state().own_chr_type)) {
                        LOG_INFO("[coop] Blade of the Darkmoon: our own chr type %d set back at home",
                                 rules::state().own_chr_type);
                    }
                }
                // Home by the game's own load, not our warp_home (a leave as a load began): our own last bonfire
                // back from the session's.
                if (!g_invade && g_home_bonfire >= 0) {
                    *ptr<int>(game::game_man() + game::kGmLastBonfire) = g_home_bonfire;
                }
                finish(L"");
            } else if (in_step > 120.0) {
                if (game::own_world() && game::join_step() == kJoinReload) {
                    // The reload never came: the step back to 0, as before the join, so the game's leave can end.
                    LOG_INFO("[coop] The game's reload into the host's world never came: our join step is set back");
                    game::set_join_step(0);
                }
                finish(L"");
            }
            break;
        default:
            break;
    }
}

// ---------------------------------------------------------------- shared
// The event animation our report gives: the one our character holds (1 held with no id known: still "held", -1 is
// "not reported"), kReportCutscene while a cutscene plays or waits for its map, kReportLoading during a load (still
// kReportCutscene for a load that follows a cutscene), so the others count us as back only once our character stands
// here and reports a real 0.
int32_t reported_event_anim() {
    static bool cutscene = false;  // the last report was a cutscene's
    if (rules::cutscene_playing() || rules::cutscene_loading()) {
        cutscene = true;
        return kReportCutscene;
    }
    if (game::loading()) return cutscene ? kReportCutscene : kReportLoading;
    cutscene = false;
    const uintptr_t me = game::player();
    const int held = me ? motion::held_event_anim(me) : 0;
    return held < 0 ? 1 : held;
}

// Our own floor collision as the report gives it (-1 none).
void own_floor_id(int* map, int* index) {
    *map = -1;
    *index = -1;
    const uintptr_t me = game::player();
    uintptr_t hit = 0;
    if (!me || game::loading() || !read_ptr(me + kChrFloor, &hit) || !hit || !rules::floor_id(hit, map, index)) {
        *map = -1;
        *index = -1;
    }
}

// ---------------------------------------------------------------- how each player is drawn (2.8.0)
// The game draws a phantom by its chr type and, for a dark spirit, the way it came (0xF65E00); the colours the user
// asked for go by role instead (rules.cpp, kLook...): a blade of the Darkmoon blue (it arrives as a white phantom,
// the game's ally type, so that the game takes it for one of the co-op party), a Forest Hunter white and a Dragon
// Spirit dark (both invaders, red by the game's rules), and a host whose world its own Eye of Death opened dark,
// seen so by itself, its co-op players and its invaders. The chr types, teams and health bars stay as they were.
int own_look() {
    if (g_test_look >= 0) return g_test_look;
    if (protecting()) return rules::kLookBlue;
    if (g_role == Role::Guest && g_invade && g_step == Step::InWorld) {
        if (g_forest) return rules::kLookWhite;
        if (g_dragon) return rules::kLookDark;
    }
    if (g_gravelording && forced_open() && g_role != Role::Guest && game::in_game() && game::own_world()) {
        return rules::kLookDark;
    }
    return rules::kLookGame;
}

void set_test_look_impl(int look) {
    g_test_look = look;
    LOG_INFO("[diag] look: our own character's look %d (-1 the role's)", look);
}

double invader_present_for_impl() { return g_invader_since > 0 ? now() - g_invader_since : 0; }

// Every character with a look of its own, for the draw (rules::set_looks), and the time an invader has been here.
// The others' attributes in our game follow what their own games report (InfoMore7): written into each one's player
// data record when they differ, a level-up within a second of their next report.
void peer_attributes_tick() {
    static double last = 0;
    if (now() - last < 0.5) return;
    last = now();
    if (g_peers.empty()) return;
    const std::vector<party::Remote> remotes = party::remotes();
    for (PeerInfo& p : g_peers) {
        if (!p.attrs_known || !p.id) continue;
        for (const party::Remote& r : remotes) {
            if (r.steam_id != p.id || !r.data_ready) continue;
            const uintptr_t rec = party::remote_record(r.slot);
            if (!rec) break;
            std::string changes;
            for (int k = 0; k < 9; ++k) {
                int32_t have = 0;
                if (!read32(rec + kAttrOffsets[k], reinterpret_cast<uint32_t*>(&have)) || have == p.attrs[k]) continue;
                char part[64];
                std::snprintf(part, sizeof(part), "%s%s %d -> %d", changes.empty() ? "" : ", ", kAttrNames[k], have,
                              p.attrs[k]);
                changes += part;
                *ptr<int32_t>(rec + kAttrOffsets[k]) = p.attrs[k];
            }
            if (!changes.empty()) {
                LOG_INFO("[coop] %s's attributes in our game now as their own game has them: %s", p.name.c_str(),
                         changes.c_str());
            }
            break;
        }
    }
}

// Our aimed bullets to everyone in the world (kBulletAim), their reports matched with our copies (aimsync.cpp).
void send_bullet_aim(const aimsync::Aim& a) {
    BulletAimMsg m{};
    fill_header(&m, kBulletAim);
    m.aim = a;
    broadcast(m);
}

// Our list of the session's escaped crystal lizards to the co-op players (kLizards; rules::lizards_tick): when an
// escape is seen here and every kLizardsResend while there are any (a teammate who joins or reloads later gets it).
// Not while we are down or loading: a team wipe starts the world over in every game, and a game still on its way
// there would give the others back the lizards their loads just brought back.
void lizards_tick() {
    const auto& st = rules::state();
    const bool in_session = g_lobby && !g_peers.empty() && (g_step == Step::Hosting || g_step == Step::InWorld) &&
                            st.active && !st.invader && !st.leaving && !g_invade;
    const bool grew = rules::lizards_tick(in_session);
    static double last = 0;
    if (!in_session || world::local_dead() || game::loading()) return;
    const std::vector<int> list = rules::escaped_lizards();
    if (list.empty() || (!grew && now() - last < kLizardsResend)) return;
    last = now();
    LizardsMsg m{};
    fill_header(&m, kLizards);
    m.count = static_cast<uint8_t>((std::min)(list.size(), static_cast<size_t>(32)));
    for (size_t k = 0; k < m.count; ++k) m.entity[k] = list[k];
    broadcast_coop(m);
}

// Host: at a co-op player's rest or death's respawn (one that keeps the world), the escaped lizards that no standing
// player is within sight of come back in every game (the user's rule, 2026-11-29: no camping one at its spot). Every
// game's lizards follow the host's word, so they come back or stay gone together.
void host_lizards_back(const char* why) {
    if (g_role != Role::Host || g_peers.empty() || g_invade) return;
    int kept = 0;
    const std::vector<int> back = rules::lizards_free_to_return(&kept);
    if (back.empty()) return;
    LizardsMsg m{};
    fill_header(&m, kLizardsBack);
    m.count = static_cast<uint8_t>((std::min)(back.size(), static_cast<size_t>(32)));
    for (size_t k = 0; k < m.count; ++k) m.entity[k] = back[k];
    broadcast_coop(m);
    LOG_INFO("[coop] Crystal lizards: %u come back at %s, in every game (%d stay gone: a player within sight)",
             static_cast<unsigned>(m.count), why, kept);
    rules::lizards_return(m.entity, m.count, why);
}

void bullet_aim_tick() {
    const bool active = g_lobby && !g_peers.empty() && (g_step == Step::Hosting || g_step == Step::InWorld) &&
                        !game::loading();
    aimsync::tick(active, &send_bullet_aim);
}

// Host: the vagrants out in our world, to everyone in it (kVagrantShow), on a change and every kVagrantShowResend.
void vagrant_show_tick() {
    static double last = 0;
    static std::string last_sig;
    if (g_role != Role::Host || g_peers.empty()) {
        last_sig.clear();
        return;
    }
    vagrants::Spot spots[8];
    const size_t n = game::loading() ? 0 : vagrants::shown_spots(spots, 8);
    std::string sig;
    for (size_t k = 0; k < n; ++k) sig += std::to_string(spots[k].entity) + "/" + std::to_string(spots[k].flags) + " ";
    if (sig == last_sig && now() - last < kVagrantShowResend) return;
    if (sig != last_sig) {
        LOG_INFO("[net] Vagrants: out in our world now: %s (the others' games are told)", sig.empty() ? "none" : sig.c_str());
    }
    last_sig = sig;
    last = now();
    VagrantShowMsg m{};
    fill_header(&m, kVagrantShow);
    m.count = static_cast<uint8_t>(n);
    for (size_t k = 0; k < n; ++k) {
        m.spots[k].entity = spots[k].entity;
        m.spots[k].flags = spots[k].flags;
    }
    broadcast(m, true);
}

void looks_tick() {
    if (rules::state().invader_present) {
        if (g_invader_since == 0) g_invader_since = now();
    } else {
        g_invader_since = 0;
    }
    std::vector<rules::ChrLook> looks;
    const int mine = own_look();
    if (const uintptr_t me = game::player()) {
        if (mine != rules::kLookGame) looks.push_back({me, static_cast<uint8_t>(mine)});
    }
    for (const auto& p : g_peers) {
        if (p.look == rules::kLookGame) continue;
        if (const uintptr_t chr = chr_of_peer(p.id)) looks.push_back({chr, static_cast<uint8_t>(p.look)});
    }
    rules::set_looks(looks);
    static int last_mine = -1;
    if (mine != last_mine) {
        static const char* const kNames[] = {"the game's own", "blue", "white", "dark"};
        LOG_INFO("[coop] Our character is drawn %s (%s)", mine >= 0 && mine <= 3 ? kNames[mine] : "?",
                 g_test_look >= 0 ? "test" : protecting() ? "a blade of the Darkmoon" : g_forest && g_invade ? "a Forest Hunter"
                 : g_dragon && g_invade ? "a Dragon Spirit" : mine == rules::kLookDark ? "our Eye of Death opened our world"
                 : "no covenant look");
        last_mine = mine;
        g_last_info = 0;  // the others are told at once
    }
}

void send_info() {
    InfoMore7 more7{};
    InfoMore6& more6 = more7.more6;
    InfoMore5& more5 = more6.more5;
    InfoMore4& more4 = more5.more4;
    InfoMore3& more3 = more4.more3;
    InfoMore2& more2 = more3.more2;
    InfoMore& more = more2.more;
    Info& i = more.info;
    fill_header(&i, kInfo);
    i.soul_level = game::soul_level();
    i.deaths = game::death_count();
    i.map = game::map_id();
    game::Vec3 pos{};
    game::position(&pos, nullptr);
    i.pos[0] = pos.x;
    i.pos[1] = pos.y;
    i.pos[2] = pos.z;
    i.ping_ms = g_ping_ms;
    i.invader = g_invade ? 1 : 0;
    // Dead until the respawned character exists (the load after a death has no character at all), so the
    // others rebuild our character only once we are back.
    static bool dead = false;
    if (world::local_dead()) {
        dead = true;
    } else if (game::player() && !game::loading()) {
        dead = false;
        g_respawn = kRespawnNone;
    }
    i.dead = dead ? 1 : 0;
    g_info_dead = dead;
    i.light = world::local_lights();
    strncpy_s(i.name, utf8(own_name()).c_str(), _TRUNCATE);
    wcsncpy_s(i.char_name, party::local_name().c_str(), _TRUNCATE);
    i.ceremony = motion::local_loop_anim();
    more.boss_fight = world::boss_fight() ? 1 : 0;
    more.team_respawn = 1;
    more.respawn = static_cast<uint8_t>(
        dead ? g_respawn | (g_respawn == kRespawnWent && g_respawn_kept ? kRespawnKept : 0) : kRespawnNone);
    more.reset = g_reset;  // not read from 1.1.0 on: kResetPhase carries it, reliably and for its rest
    more.boss = rules::own_gauge_boss();
    const uintptr_t me = game::player();
    more2.event_anim = reported_event_anim();
    g_info_event = more2.event_anim;
    more3.bones = items::count(kHomewardBone);
    more4.disguised = me && !game::loading() && world::has_effect(me, kChameleonEffect) ? 1 : 0;
    more4.max_players = static_cast<uint8_t>(g_cfg.max_players);
    more4.caps = kCapInvaderFriendlyFire;
    more4.vow = static_cast<uint8_t>(covenant::vow());
    own_floor_id(&g_info_floor_map, &g_info_floor_index);
    more5.floor_map = g_info_floor_map;
    more5.floor_index = g_info_floor_index;
    more6.look = static_cast<uint8_t>(own_look());
    more6.game = kGameRemastered;
    if (const uintptr_t pgd = game::player_game_data()) {
        for (int k = 0; k < 9; ++k) {
            int32_t v = 0;
            read32(pgd + kAttrOffsets[k], reinterpret_cast<uint32_t*>(&v));
            more7.attrs[k] = v;
        }
    }
    broadcast(more7, false);
}

// Our floor differs from what our last report said.
bool floor_changed() {
    int map = -1, index = -1;
    own_floor_id(&map, &index);
    return map != g_info_floor_map || index != g_info_floor_index;
}

// What send_info would report now for our death and our event animation differs from what it last sent.
bool info_changed() {
    bool dead = g_info_dead;
    if (world::local_dead()) {
        dead = true;
    } else if (game::player() && !game::loading()) {
        dead = false;
    }
    return dead != g_info_dead || reported_event_anim() != g_info_event;
}

// The player an event is about, by their character's name when we know them (a 1.0.0 player's events carry its
// Steam name), else by the name the event carries.
std::wstring event_name(const PlayerEvent& e) {
    for (const auto& p : g_peers) {
        if (p.id == e.who && !p.char_name.empty()) return p.char_name;
    }
    char name[65];
    std::memcpy(name, e.name, 64);
    name[64] = 0;
    return text::widen(name);
}

// Host: an event passed on to the guests names its player by their character, as far as we know it.
void name_event(PlayerEvent* e) {
    for (const auto& p : g_peers) {
        if (p.id == e->who && !p.char_name.empty()) strncpy_s(e->name, utf8(p.char_name).c_str(), _TRUNCATE);
    }
}

// The character in our world that belongs to a player (0 none), from the last match (update_remote_players).
// Only characters the game still lists are answered: a map load frees them all.
uintptr_t chr_of_peer(uint64_t id) {
    for (const auto& [chr, who] : g_chr_peer) {
        if (who != id) continue;
        for (uintptr_t live : game::remote_player_chrs()) {
            if (live == chr) return chr;
        }
    }
    return 0;
}

// Bonfire animations are passed on as they start and stop. A message can be missed (a character that was
// not built yet, a player who arrived while the other was already sitting), so each player also reports
// the loop they are in once a second, and the character here is brought in line with that: the sit is
// started for a character that is not sitting, and a sit nobody reports any more is stopped.
void reconcile_ceremonies() {
    static double last = 0;
    if (now() - last < 0.5) return;
    last = now();
    if (g_role == Role::None || game::loading()) return;
    static std::map<uint64_t, double> tried;  // one attempt per player every few seconds
    static int lines = 0;
    for (const auto& p : g_peers) {
        if (p.invader || now() - p.last_seen > 3.0 || now() - p.anim_at < 1.5) continue;
        const uintptr_t chr = chr_of_peer(p.id);
        if (!chr) continue;
        const int have = motion::remote_loop_anim(chr);
        if (p.ceremony == have) {
            // Not sitting on either side. A one-shot the game never let go of is cleared once its player
            // has been quiet for longer than any of these animations lasts.
            const int open = have == 0 ? motion::remote_open_anim(chr) : 0;
            if (open == 0 || now() - p.anim_at < 15.0) continue;
            double& tried_at = tried[p.id];
            if (now() - tried_at < 3.0) continue;
            tried_at = now();
            if (motion::play_remote_anim(chr, motion::Anim{1, 0, 0}) && ++lines <= 60) {
                LOG_INFO("[coop] %s's bonfire animation %d was still held on their character: cleared",
                         p.name.c_str(), open);
            }
            continue;
        }
        double& at = tried[p.id];
        if (now() - at < 3.0) continue;
        at = now();
        if (p.ceremony != 0) {
            if (motion::play_remote_anim(chr, motion::Anim{0, p.ceremony, 1}) && ++lines <= 60) {
                LOG_INFO("[coop] %s is sitting at a bonfire (animation %d): shown on their character",
                         p.name.c_str(), p.ceremony);
            }
        } else if (motion::play_remote_anim(chr, motion::Anim{1, 0, 0}) && ++lines <= 60) {
            LOG_INFO("[coop] %s is no longer in bonfire animation %d: stopped on their character", p.name.c_str(),
                     have);
        }
    }
}

// What the game keeps on another player's character here that decides whether it is updated, collides and
// takes animations, for the log: [chr+0x18] is its map entity (+0x10 state, 2 active; +0x20 bit 0 dead or disabled),
// chr+0x2A5 the update flags (bit 0 fixed rate, bit 3 visible), chr+0x164 the update rate, chr+0x370 its floor,
// [[chr+0x68]+0x28] its physics (PTDE: [chr+0xC] +8 / +0x14, chr+0x1FD, +0xF4, +0x29C, [[chr+0x28]+0x1C]). The field
// names (1FD, 1FE, 3C4) stay PTDE's in the log line.
struct CopyLook {
    uint32_t ent_state = 0xFFFFFFFF;  // -1: no entity
    uint32_t ent_flags = 0;
    uint32_t f1fd = 0, f1fe = 0, f3c4 = 0;
    int32_t rate = 0;
    int hp = 0;
    bool floor = false, phys = false;
    int held = 0;  // motion::held_event_anim
    // The fields a change of is logged: not the rate, the visible bit or the HP beyond alive or not.
    uint64_t sig() const {
        uint64_t v = ent_state & 0xFF;
        v = v << 8 | (ent_flags & 0xFF);
        v = v << 8 | (f1fd & 0xE7);
        v = v << 16 | (f1fe & 0xFFFF);
        v = v << 4 | (floor ? 8 : 0) | (phys ? 4 : 0) | (hp > 0 ? 2 : 0) | (held != 0 ? 1 : 0);
        return v ^ (static_cast<uint64_t>(f3c4) << 32);
    }
};

CopyLook look_at(uintptr_t chr) {
    CopyLook c;
    uintptr_t ent = 0, ctrl = 0, phys = 0, floor = 0;
    uint32_t v = 0;
    uint8_t b = 0;
    if (read_ptr(chr + kChrEntity, &ent) && ent && read32(ent + kEntityState, &v)) {
        c.ent_state = v;
        if (read8(ent + kEntityFlags, &b)) c.ent_flags = b;
    }
    if (read8(chr + kChrFlags + 1, &b)) c.f1fd = b;
    if (read32(chr + kChrFlags, &v)) c.f1fe = v >> 16;
    if (read32(chr + kChrFlags2, &v)) c.f3c4 = v;
    if (read32(chr + kChrRate, &v)) c.rate = static_cast<int32_t>(v);
    if (read32(chr + kChrHp, &v)) c.hp = static_cast<int>(v);
    c.floor = read_ptr(chr + kChrFloor, &floor) && floor;
    c.phys = read_ptr(chr + kChrCtrl, &ctrl) && ctrl && read_ptr(ctrl + kCtrlPhysics, &phys) && phys;
    c.held = motion::held_event_anim(chr);
    return c;
}

std::string describe(const CopyLook& c) {
    char buf[200];
    std::snprintf(buf, sizeof(buf),
                  "entity %d/%02X, 1FD %02X, 1FE %04X, 3C4 %08X, rate %d, HP %d, floor %s, physics %s, event animation %d",
                  static_cast<int32_t>(c.ent_state), c.ent_flags, c.f1fd, c.f1fe, c.f3c4, c.rate, c.hp,
                  c.floor ? "yes" : "none", c.phys ? "yes" : "none", c.held);
    return buf;
}

// How another player's character is drawn here, every 15 s, when it looks uneven: the updates taken, the longest gap,
// the "stalls" (an update that came only after the copy had covered the one before, so it stood until it came), the
// smoothing, and whether their gait (walk, run, sprint) is fresh. For the 2026-11-01 report of a guest who rejoined
// after two invasions: on every other screen they walked or ran, stopped and went on, over and over (not the sliding of
// before: their body could not be pushed through).
// The smoothing, and the two things it follows (the jitter, and the late tail: the latest an update came lately),
// with our round trips to the player over the same 15 s: until the 2026-11-02 test the line came only above 60 ms, and
// a minute after the Asylum Demon with the smoothing up on a guest's screen and the ping low left nothing in the log.
// The rate is every update the game took for the character (netrate::taken_updates); the gaps, stalls and smoothing
// are of those it moved to. Until 2026-12-02 the rate counted only those: a player standing still read "0.0 updates a
// second" while 60 came, and the line came every 15 s for as long as they stood, with the smoothing left from their
// last steps (xplay10, both games). A window in which the character never moved is told only when nothing came at all.
void player_net_watch() {
    static double last = 0;
    static int lines = 0;
    if (now() - last < 15.0 || lines >= 150 || g_role == Role::None || game::loading()) return;
    const double window = last > 0 ? now() - last : 0;
    last = now();
    if (window <= 0) return;
    for (const auto& [chr, id] : g_chr_peer) {
        uintptr_t manip = 0;
        if (!read_ptr(chr + kChrManipulator, &manip) || !manip) continue;
        const int taken = netrate::taken_updates(manip);
        netrate::CopyStats st;
        if (!netrate::copy_stats(manip, &st)) continue;
        PeerInfo* p = nullptr;
        for (auto& q : g_peers) p = q.id == id ? &q : p;
        if (!p) continue;
        const int rtt_min = p->rtt_min, rtt_max = p->rtt_max;
        p->rtt_min = p->rtt_max = -1;
        const bool gait_fresh = p->gait >= 0 && now() - p->gait_at < 1.5;
        const double rate = (taken >= 0 ? taken : st.updates) / window;
        const double moved = st.updates / window;
        const bool uneven = (st.updates > 0 ? st.stalls >= 8 || st.smoothing_ms > 35 || st.jitter_ms > 15 ||
                                                  st.max_gap_ms > 250
                                            : taken == 0) ||
                            (!gait_fresh && p->gait_at > 0);
        if (!uneven) continue;
        ++lines;
        char rtt[48] = "none answered";
        if (rtt_min > 0) std::snprintf(rtt, sizeof(rtt), "%d to %d ms", rtt_min, rtt_max);
        LOG_INFO("[coop] %s's character here, last %.0f s: %.1f updates a second (%.1f moved it: mean gap %d ms, "
                 "longest %d ms), %d stalls (%d in a slow frame of ours), smoothing %d ms (jitter %d ms, late tail %d "
                 "ms), round trip %s, gait %d %s", p->name.c_str(), window, rate, moved, st.gap_ms, st.max_gap_ms,
                 st.stalls, st.stalls_slow, st.smoothing_ms, st.jitter_ms, st.tail_ms, rtt, p->gait,
                 gait_fresh ? "(fresh)" : p->gait_at > 0 ? "(stale: the game's own guess)" : "(never heard)");
    }
}

// A player's character here far from where their own game has them (their Info, every second), in our map, for a
// while: on 2026-11-02 the laptop host in New Londo could not see mmamun, whose character there was made and alive
// all along, after he rode the Firelink lift down while the host's game left its lift where it was (rules.cpp,
// kCrossLifts). Logged once each time it begins, with where the character stands and where they are.
void stray_copy_watch() {
    struct Stray {
        double since = 0;
        bool told = false;
    };
    static std::map<uint64_t, Stray> strays;
    static double last = 0;
    static int lines = 0;
    if (now() - last < 1.0) return;
    last = now();
    if (g_role == Role::None || game::loading()) {
        strays.clear();
        return;
    }
    constexpr float kFar = 30.0f;
    constexpr double kFor = 6.0;
    const int here = game::map_id();
    std::map<uint64_t, Stray> seen;
    for (const auto& [chr, id] : g_chr_peer) {
        const PeerInfo* p = nullptr;
        for (const auto& q : g_peers) p = q.id == id ? &q : p;
        game::Vec3 at{};
        if (!p || p->dead || p->map != here || now() - p->pos_at > 2.0 || !game::chr_position(chr, &at)) continue;
        const float dx = at.x - p->pos[0], dy = at.y - p->pos[1], dz = at.z - p->pos[2];
        const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (d < kFar) continue;
        Stray s = strays.count(id) ? strays[id] : Stray{};
        if (s.since == 0) s.since = now();
        if (!s.told && now() - s.since >= kFor && lines < 40) {
            s.told = true;
            ++lines;
            LOG_INFO("[coop] %s's character here stands %.0f m from where their game has them, for %.0f s now: at "
                     "(%.1f, %.1f, %.1f), they are at (%.1f, %.1f, %.1f) in map %08X", p->name.c_str(), d,
                     now() - s.since, at.x, at.y, at.z, p->pos[0], p->pos[1], p->pos[2], static_cast<uint32_t>(here));
        }
        seen[id] = s;
    }
    strays.swap(seen);
}

// Guarded copies for copy_nan_watch (a function that holds containers cannot use __try itself).
bool nan_read(void* dst, uintptr_t src, size_t n) {
    __try {
        std::memcpy(dst, reinterpret_cast<const void*>(src), n);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

bool nan_write(uintptr_t dst, const void* src, size_t n) {
    __try {
        std::memcpy(reinterpret_cast<void*>(dst), src, n);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

bool finite3(const float* v) { return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]); }

// The copies of an other player's character's position (2026-11-27, read from a healthy copy beside one put at NaN):
// its body's +0x10, +0x20, +0x90, +0xA0 and +0xF0 (x y z 1 each), and its network move's +0x2A0 (x y z 1, where its
// step toward the last update starts) and +0x260 (x y z). Each that is not a number is given `p` (w 1).
// Remastered: only the body's +0x10 is known (likely: the floor finder 0x3CEC40 casts from it); its other copies and
// the network move's have no twins mapped yet, so the warp after the mend has to take the rest along.
constexpr uint32_t kBodyPositions[] = {0x10};
constexpr uint32_t kMovePositions[] = {0};
constexpr size_t kMovePositionCount = 0;

int mend_positions(uintptr_t base, const uint32_t* at, size_t n, const float* p) {
    int mended = 0;
    for (size_t i = 0; i < n; ++i) {
        float v[4] = {};
        if (!nan_read(v, base + at[i], sizeof(v))) continue;
        if (finite3(v)) continue;
        const float fix[4] = {p[0], p[1], p[2], std::isfinite(v[3]) ? v[3] : 1.0f};
        if (nan_write(base + at[i], fix, sizeof(fix))) ++mended;
    }
    return mended;
}

// "Warp Character and Copy Floor" (2004[42]) on an other player's character: its vtable +0x628 (PTDE +0x30C;
// (chr, &pos x y z 1, &rotation 0 angle 0 0, 1)), +0x2A5 bit 1 (PTDE +0x1FD), then the set floor 0x326B50 (chr, floor)
// (PTDE 0xE6E580) when a floor is known, as the Death Knell's warp (knell.cpp do_warp). The warp starts the body's
// move over: writing the position alone did not hold, as the body's other states and its network move were not
// numbers too and took it back the next frame.
bool warp_copy(uintptr_t chr, const float* p, uintptr_t floor) {
    constexpr uintptr_t kWarpSlot = 0x628;     // PTDE 0x30C (warp core 0x480080 calls it)
    constexpr uintptr_t kSetFloor = 0x326B50;  // PTDE 0x00E6E580
    uintptr_t vt = 0, fn = 0;
    if (!read_ptr(chr, &vt) || !read_ptr(vt + kWarpSlot, &fn) || !fn) return false;
    alignas(16) float pos[4] = {p[0], p[1], p[2], 1.0f};
    alignas(16) float rot[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    __try {
        reinterpret_cast<void (*)(uintptr_t, const float*, const float*, uint8_t)>(fn)(chr, pos, rot, 1);
        *ptr<uint8_t>(chr + kChrFlags + 1) |= 2;
        if (floor) reinterpret_cast<void (*)(uintptr_t, uintptr_t)>(va(kSetFloor))(chr, floor);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

// The offsets in [base, base + size) whose 32 bits read as a float that is not a number or infinite (all exponent
// bits set). Not every such word is a float (a pointer can look like one): a hint for the log, nothing is changed.
std::string nonfinite_fields(uintptr_t base, size_t size) {
    uint8_t buf[0x400];
    if (!base || size > sizeof(buf) || !nan_read(buf, base, size)) return " (unreadable)";
    std::string out;
    int n = 0;
    for (size_t at = 0; at + 4 <= size; at += 4) {
        uint32_t bits = 0;
        std::memcpy(&bits, buf + at, 4);
        if ((bits & 0x7F800000u) != 0x7F800000u) continue;
        if (n++ < 16) {
            char b[16];
            std::snprintf(b, sizeof(b), " +0x%X", static_cast<unsigned>(at));
            out += b;
        }
    }
    if (n > 16) out += " ...";
    return n ? out : " none";
}

// A player's character here whose position is not a number (2.8.0; the Deck, 2026-11-27: Rikimaru TM's copy in an
// invaded Undead Burg stood at (nan, nan, nan) from 3 s after it was made to the end of the invasion: drawn nowhere
// while their own game hit us, and the Death Knell's camera stayed on the player it showed before). The copy's move
// steps from where its body stands toward the last position received, so a body at NaN never comes back by itself.
// It is warped where their own game has them (their Info, every second), onto the floor they report, and the first
// time the fields of its body, its network move and the character that are not numbers are logged, to find where it
// came from.
void copy_nan_watch() {
    static std::set<uint64_t> told, put, waiting;
    static std::map<uint64_t, double> warped;  // when each was last warped: at most twice a second
    static int lines = 0;
    if (g_role == Role::None || game::loading()) {
        told.clear();
        put.clear();
        waiting.clear();
        warped.clear();
        return;
    }
    const int here = game::map_id();
    for (const auto& [chr, id] : g_chr_peer) {
        game::Vec3 at{};
        if (!game::chr_position(chr, &at)) continue;
        const float v[3] = {at.x, at.y, at.z};
        if (finite3(v)) continue;
        const PeerInfo* p = nullptr;
        for (const auto& q : g_peers) p = q.id == id ? &q : p;
        const char* name = p ? p->name.c_str() : "a player";
        uintptr_t ctrl = 0, phys = 0, manip = 0;
        if (!read_ptr(chr + kChrCtrl, &ctrl) || !ctrl || !read_ptr(ctrl + kCtrlPhysics, &phys) || !phys) continue;
        read_ptr(chr + kChrManipulator, &manip);
        if (!told.count(id) && lines < 40) {
            told.insert(id);
            ++lines;
            LOG_INFO("[coop] %s's character %08X here stands at (%f, %f, %f): not numbers in its body %08X:%s; its "
                     "network move %08X:%s; the character:%s", name, chr, at.x, at.y, at.z, phys,
                     nonfinite_fields(phys, 0x200).c_str(), manip, nonfinite_fields(manip, 0x300).c_str(),
                     nonfinite_fields(chr, 0x400).c_str());
        }
        // During a cutscene or a load their position and map do not go together (the crow's flight reports
        // Firelink's landing with the Asylum's map), as the Death Knell and the group invasions know: no warp then.
        const bool away = p && (p->event_anim == kReportCutscene || p->event_anim == kReportLoading);
        if (!p || p->dead || away || p->map != here || now() - p->pos_at > 2.0 || !finite3(p->pos)) {
            if (!waiting.count(id) && lines < 40) {
                waiting.insert(id);
                ++lines;
                LOG_INFO("[coop] %s's character waits for a position from their game (none fresh in this map)", name);
            }
            continue;
        }
        if (warped.count(id) && now() - warped[id] < 0.5) continue;
        warped[id] = now();
        // Their floor only when it is a collision of this map that is loaded here; else the warp alone.
        uintptr_t floor = 0;
        if (p->floor_map >= 0 && p->floor_index >= 0 && now() - p->floor_at <= 3.0 &&
            (static_cast<uint32_t>(p->floor_map) & 0xFFFF0000u) == (static_cast<uint32_t>(here) & 0xFFFF0000u)) {
            floor = rules::floor_by_id(p->floor_map, p->floor_index);
            if (floor && !rules::floor_ready(floor)) floor = 0;
        }
        // Every copy of the position first (the warp alone did not always hold: a copy left at NaN in the body or
        // its network move took it back the next frame), then the warp, which starts the body's move over.
        const int mended = mend_positions(phys, kBodyPositions, sizeof(kBodyPositions) / sizeof(kBodyPositions[0]),
                                          p->pos) +
                           (manip ? mend_positions(manip, kMovePositions, kMovePositionCount, p->pos) : 0);
        const bool ok = warp_copy(chr, p->pos, floor);
        if (!put.count(id) && lines < 40) {
            put.insert(id);
            ++lines;
            LOG_INFO("[coop] %s's character warped where their game has them, (%.1f, %.1f, %.1f) in map %08X%s, %d "
                     "copies of its position mended%s",
                     name, p->pos[0], p->pos[1], p->pos[2], static_cast<uint32_t>(here),
                     floor ? ", onto their floor" : ", no floor known", mended, ok ? "" : "; the warp failed");
        }
    }
}

// The other players' characters are updated every frame wherever they stand, as the event command "Set Network
// Update Rate: Always" (2004[34], 0xD6D780) does for the Hellkite: chr+0x1FD bit 0 fixes the rate chr+0xF4 at 0.
// Otherwise WorldChrMan's update (0xE3F7D7..0xE3F8D7) gives a character off screen a lower rate and one whose state
// object is not active ([chr+0xC]+8 != 2) none at all (-1): no update, so an event animation it was playing never
// reaches its end (the auto stop 0xE6B180 runs in the update). Vanilla never needed more: a phantom stays in the
// host's area. Across the Firelink / Undead Burg seam the host's event animation 7520 (20:10:28, the guest still in
// Firelink) was left open on the guest's copy of the host, which then had no collision and showed no attacks after
// both stood together again (2026-10-19 test). Such a copy (any event animation, not only the bonfire ones above) is
// also cleared once its player reports holding none (InfoMore2), or after 30 s for a player who does not report it.
// The rate is fixed only on a character made 2 s ago or more: the game sets a new one up in its first frames
// (its entity not active yet, rate -1), as it would without us. (A copy made while its player still got up at their
// bonfire was the one with no collision, both times: party.cpp now waits for that.)
// Each character's state is written to the log when it is first seen and when it changes, and a character we stand
// inside of (it should push us away) is pointed out with it.
std::map<uintptr_t, double> g_copy_seen_at;  // another player's character here -> when it was first seen (the upkeep's)

// A character made just now is set up by the game in its first frames (its entity not active, rate -1 for about
// 0.1 s): its update rate is fixed once its entity is active and it has its physics, kCopyBuilt after it was first
// seen, or after kCopyRateFallback whatever it shows (1.5.0; until then 2 s for every character, and the copy of a
// player who just came back moved in jerks until then, at the game's rate 5).
constexpr double kCopyBuilt = 0.5;
constexpr double kCopyRateFallback = 2.0;

void remote_characters_upkeep() {
    static double last = 0;
    if (now() - last < 0.25) return;
    last = now();
    struct Watch {
        double first = 0;
        bool told = false;       // its first line written (once we know whose it is, or after 1.5 s)
        uint64_t sig = 0;
        int inside = 0;          // checks in a row we stood inside it
        double told_inside = -100;
    };
    static std::map<uintptr_t, Watch> watch;
    if (g_role == Role::None || game::loading()) {
        watch.clear();  // a load makes every character anew, maybe at the same address
        g_copy_seen_at.clear();
        return;
    }
    static int rate_lines = 0, look_lines = 0, inside_lines = 0;
    std::map<uintptr_t, Watch> seen;
    const uintptr_t me = game::player();
    game::Vec3 at{};
    float angle = 0;
    const bool me_free = me && !world::local_dead() && motion::held_event_anim(me) == 0 && game::position(&at, &angle);
    for (uintptr_t chr : game::remote_player_chrs()) {
        const PeerInfo* p = peer_by_chr(chr);
        const std::string who = p ? p->name : "another player";
        const auto it = watch.find(chr);
        Watch w = it == watch.end() ? Watch{} : it->second;
        CopyLook c = look_at(chr);
        if (it == watch.end()) w.first = now();
        if (!w.told && (p || now() - w.first >= 1.5)) {
            w.told = true;
            w.sig = c.sig();
            if (++look_lines <= 300) {
                char state[96] = "their state not known";
                if (p) {
                    std::snprintf(state, sizeof(state), "%s, up %.1f s, event animation %d", p->dead ? "dead" : "alive",
                                  !p->dead && p->alive_since > 0 ? now() - p->alive_since : 0.0, p->event_anim);
                }
                LOG_INFO("[coop] %s's character %08X is here (made %.1f s ago; %s): %s", who.c_str(), chr,
                         now() - w.first, state, describe(c).c_str());
            }
        } else if (w.told && c.sig() != w.sig) {
            w.sig = c.sig();
            if (++look_lines <= 300) {
                LOG_INFO("[coop] %s's character %08X now: %s", who.c_str(), chr, describe(c).c_str());
            }
        }
        const double age = now() - w.first;
        const bool built = age >= kCopyBuilt && c.ent_state == 2 && c.phys;
        if ((built || age >= kCopyRateFallback) && !((c.f1fd & 1) && c.rate == 0)) {
            *ptr<uint8_t>(chr + kChrFlags + 1) = static_cast<uint8_t>(c.f1fd | 1);
            *ptr<int32_t>(chr + kChrRate) = 0;
            if (++rate_lines <= 20) {
                LOG_INFO("[coop] %s's character %08X is updated every frame from now on (its rate was %d)", who.c_str(),
                         chr, c.rate);
            }
        }
        // Two characters that collide stand 0.5 m or more apart (their capsules).
        game::Vec3 pos{};
        if (me_free && p && !p->dead && p->ceremony == 0 && p->event_anim <= 0 && c.held == 0 && c.hp > 0 &&
            game::chr_position(chr, &pos)) {
            const float dx = pos.x - at.x, dz = pos.z - at.z;
            const float apart = std::sqrt(dx * dx + dz * dz);
            w.inside = apart < 0.3f && std::fabs(pos.y - at.y) < 1.0f ? w.inside + 1 : 0;
            if (w.inside >= 2 && now() - w.told_inside > 20.0 && ++inside_lines <= 20) {
                w.told_inside = now();
                LOG_INFO("[coop] We stand inside %s's character %08X (%.2f m apart), made %.0f s ago: it may not "
                         "collide; %s", who.c_str(), chr, apart, now() - w.first, describe(c).c_str());
            }
        } else {
            w.inside = 0;
        }
        seen[chr] = w;
    }
    watch.swap(seen);
    g_copy_seen_at.clear();
    for (const auto& [chr, w] : watch) g_copy_seen_at[chr] = w.first;
    static std::map<uintptr_t, double> held_since;  // characters seen holding an event animation, since when
    static std::map<uintptr_t, double> cleared_at;
    static int lines = 0;
    std::map<uintptr_t, double> held_now;
    for (const auto& p : g_peers) {
        if (p.dead || now() - p.last_seen > 3.0 || now() - p.anim_at < 3.0) continue;
        const uintptr_t chr = chr_of_peer(p.id);
        if (!chr) continue;
        const int held = motion::held_event_anim(chr);
        if (held == 0 || (p.ceremony != 0 && held == p.ceremony)) continue;
        const auto it = held_since.find(chr);
        const double since = it == held_since.end() ? now() : it->second;
        held_now[chr] = since;
        const double held_for = now() - since;
        const bool stuck = p.event_anim >= 0
                               ? p.event_anim == 0 && p.event_free_since > 0 && now() - p.event_free_since >= 3.0 &&
                                     held_for >= 3.0
                               : p.ceremony == 0 && held_for >= 30.0;
        if (!stuck || now() - cleared_at[chr] < 5.0) continue;
        cleared_at[chr] = now();
        if (motion::play_remote_anim(chr, motion::Anim{1, 0, 0}) && ++lines <= 60) {
            LOG_INFO("[coop] %s's character still held event animation %d for %.0f s (%s): cleared", p.name.c_str(), held,
                     held_for, p.event_anim >= 0 ? "they hold none" : "they do not report theirs");
        }
    }
    held_since.swap(held_now);
}

// ---------------------------------------------------------------- summon signs (1.5.0)
// A co-op player's Vigil Soapstone, in a session, leaves a summon sign where they stand, one per player (a new one
// replaces the last); the Death Knell can take anyone else there (knell.cpp). Each player sends their own on a change
// and every kSignResend, through the host as the other world news, so a player who joins later has them within that;
// one not heard of for kSignLapse is gone (its owner left), and the end of the session takes them all.
constexpr double kSignResend = 5.0;
constexpr double kSignLapse = 16.0;
struct SignInfo {
    uint32_t serial = 0;
    int map = -1;  // -1: none
    float pos[3] = {};
    float angle = 0;
    double heard = 0;
    int floor_map = -1;  // the floor its owner stood on (-1 not known)
    int floor_index = -1;
};
SignInfo g_my_sign;
double g_my_sign_sent = 0;
std::map<uint64_t, SignInfo> g_signs;  // the others', by owner
// Each sign is drawn with the game's own summon sign effect (rules::effect_at, id 100, as the game's signs are) in
// every game where its block is in use, ours as well; the game makes no sign of its own (the Vigil Soapstone is our
// item: the White Sign Soapstone's sign, its UseGoods effect, would offer us to the game's own summoning, and that
// soapstone stays the game's). Its handle is the game's and must not move while the effect lasts: the map's nodes do
// not.
constexpr int kSignEffect = 100;
// The sign the Death Knell's view shows glows gold here, with the Warrior of Sunlight's sign effect (118), so its
// player can see which sign it is and where (1.5.0: the view's prompt never showed during the ring's held crouch, and
// the camera stays with the player for a sign).
constexpr int kKnellSignEffect = 118;
struct SignFx {
    alignas(16) uint8_t handle[rules::kEffectHandleBytes] = {};  // Remastered 0x30 (PTDE 0x18), D62
    bool on = false;
    uint32_t serial = 0;
    int effect = 0;  // the effect it was drawn with
};
std::map<uint64_t, SignFx> g_sign_fx;  // by owner (ours under our own id)
uint64_t g_knell_sign = 0;             // the sign the Death Knell's view shows (0 none)
bool g_sign_fx_now = false;            // redraw at once (the view's sign changed)

bool coop_in_world() {
    return (g_role == Role::Host && (g_step == Step::Hosting || g_step == Step::Closing)) ||
           (g_role == Role::Guest && !g_invade && g_step == Step::InWorld);
}

// We invade, standing in the host's world (1.5.0: the co-op players' summon signs are ours to see and to go to with the
// Death Knell, the user's design).
bool invader_in_world() { return g_role == Role::Guest && g_invade && g_step == Step::InWorld; }

// To the invaders in our world (the host's game): the co-op players' summon signs.
template <typename T>
void send_to_invaders(T& msg, uint64_t except = 0) {
    if (!g_lobby) return;
    const uint64_t me = steam::self();
    for (uint64_t m : steam::lobby_members(g_lobby)) {
        if (m != me && m != except && !is_lost(m) && peer_is_invader(m)) send_msg(m, &msg, sizeof(msg), true);
    }
}

// ---------------------------------------------------------------- enemy scaling by vicinity (1.5.0)
// With the host's VicinityScaling each enemy is scaled for the co-op players whose games run it (world.cpp, the
// scaling by vicinity). Every game must give an enemy the same max HP, so each co-op player's game tells every other
// game, the invaders' too, which enemies it runs (kNear: their net handles, in a PTDE player's numbering for one;
// send_msg), and each game counts the same lists. Sent straight to everyone, as kInfo is. A list not heard again for
// kNearLapse (a player who left or lost the link) counts for nothing; a load sends an empty one.
constexpr double kNearResend = 2.0;  // our list again this often, changed or not
constexpr double kNearGap = 0.5;     // a changed list goes no sooner than this after the last one
constexpr double kNearLapse = 6.0;
constexpr size_t kNearMax = 1024;
struct NearList {
    std::vector<uint16_t> handles;  // sorted
    double heard = 0;
};
std::map<uint64_t, NearList> g_near;  // the other co-op players' lists
std::vector<uint16_t> g_near_sent;    // ours, as last sent
double g_near_sent_at = 0;

// Host: VicinityScaling for our session. On while every other player's game counts the lists (1.5.0 or later): an
// older game scales every enemy for the whole session, and the games would part on the enemies' health. An invader's
// too (Grok review 064550aa): it is never counted, but an older one still scales every enemy for all the co-op
// players, and its copies, hit by the same numbers, outlive the others' where the host's HP report does not reach.
// Protocol 9 keeps every older version out of the session; this stays for a game that says otherwise (TestVersion).
bool host_vicinity() {
    if (!g_cfg.vicinity_scaling) return false;
    for (const auto& p : g_peers) {
        if (!admitted(p.id) || now() - p.last_seen > 10.0) continue;
        if (compare_versions(p.mod, "1.5.0") < 0) return false;
    }
    return true;
}

void send_near(const std::vector<uint16_t>& list) {
    std::vector<uint8_t> msg(sizeof(Header) + 2 + list.size() * 2);
    const Header h{kMagic, kNear};
    std::memcpy(msg.data(), &h, sizeof(h));
    const uint16_t n = static_cast<uint16_t>(list.size());
    std::memcpy(msg.data() + sizeof(h), &n, 2);
    if (n) std::memcpy(msg.data() + sizeof(h) + 2, list.data(), list.size() * 2);
    broadcast_raw(msg.data(), static_cast<uint32_t>(msg.size()));
    g_near_sent = list;
    g_near_sent_at = now();
}

void near_tick() {
    const bool invader_here = g_role == Role::Guest && g_invade && g_step == Step::InWorld;
    if (!coop_in_world() && !invader_here) {
        g_near.clear();
        g_near_sent.clear();
        g_near_sent_at = 0;
        return;
    }
    if (invader_here) return;  // an invader's game counts the co-op players' lists and sends none
    std::vector<uint16_t> list;
    world::near_handles(&list);  // empty while we load
    if (list.size() > kNearMax) list.resize(kNearMax);
    const double t = now();
    if (t - g_near_sent_at >= kNearResend || (list != g_near_sent && t - g_near_sent_at >= kNearGap)) send_near(list);
}

void on_near(uint64_t from, const uint8_t* data, uint32_t size) {
    uint16_t n = 0;
    if (size < sizeof(Header) + 2) return;
    std::memcpy(&n, data + sizeof(Header), 2);
    if (size < sizeof(Header) + 2 + n * 2u) return;
    NearList& l = g_near[from];
    const bool first = l.heard == 0;
    l.handles.resize(n);
    if (n) std::memcpy(l.handles.data(), data + sizeof(Header) + 2, n * 2u);
    std::sort(l.handles.begin(), l.handles.end());
    l.heard = now();
    if (first) {
        LOG_INFO("[coop] Scaling by vicinity: %s's game runs %d enemies (its first list)", steam::persona(from).c_str(),
                 static_cast<int>(n));
    }
}

void send_sign() {
    SignFloorMsg x{};
    SignMsg& m = x.m;
    fill_header(&m, kSign);
    m.owner = steam::self();
    m.serial = g_my_sign.serial;
    m.map = g_my_sign.map;
    std::copy(std::begin(g_my_sign.pos), std::end(g_my_sign.pos), m.pos);
    m.angle = g_my_sign.angle;
    m.active = g_my_sign.map != -1 ? 1 : 0;
    x.floor_map = g_my_sign.floor_map;
    x.floor_index = g_my_sign.floor_index;
    x.tag = kSignFloorTag;
    if (g_role == Role::Host) {
        broadcast_coop(x);
        send_to_invaders(x);
    } else if (g_host) {
        send_to(g_host, x);
    }
    g_my_sign_sent = now();
}

void sign_fx_end(SignFx& fx) {
    if (fx.on) rules::effect_end(fx.handle);
    fx.on = false;
}

// The effects follow the signs, twice a second; a load ends them all (they are made again where their block is in use).
void sign_fx_tick() {
    static double last = 0;
    if (now() - last < 0.5 && !game::loading() && !g_sign_fx_now) return;
    last = now();
    g_sign_fx_now = false;
    const bool show = (coop_in_world() || invader_in_world()) && game::in_game() && !game::loading() && game::player();
    std::map<uint64_t, const SignInfo*> want;
    if (show) {
        if (g_my_sign.map != -1) want[steam::self()] = &g_my_sign;
        for (const auto& [owner, sign] : g_signs) want[owner] = &sign;
    }
    for (auto it = g_sign_fx.begin(); it != g_sign_fx.end();) {
        const auto w = want.find(it->first);
        const bool keep = w != want.end() && rules::map_in_use(w->second->map);
        const int effect = it->first == g_knell_sign ? kKnellSignEffect : kSignEffect;
        if (!keep || it->second.serial != (w == want.end() ? 0 : w->second->serial) ||
            (it->second.on && it->second.effect != effect)) {
            sign_fx_end(it->second);
        }
        if (w == want.end()) {
            it = g_sign_fx.erase(it);
        } else {
            ++it;
        }
    }
    for (const auto& [owner, sign] : want) {
        SignFx& fx = g_sign_fx[owner];
        if (fx.on || !rules::map_in_use(sign->map)) continue;
        const float at[3] = {sign->pos[0], sign->pos[1] + 0.05f, sign->pos[2]};
        fx.effect = owner == g_knell_sign ? kKnellSignEffect : kSignEffect;
        fx.on = rules::effect_at(fx.handle, fx.effect, at);
        if (!fx.on && fx.effect != kSignEffect) {
            static int gold_lines = 0;
            if (++gold_lines <= 5) LOG_INFO("[coop] Summon sign: the gold effect %d was not made; white", fx.effect);
            fx.effect = kSignEffect;
            fx.on = rules::effect_at(fx.handle, fx.effect, at);
        }
        fx.serial = sign->serial;
        static int lines = 0;
        if (++lines <= 60) {
            LOG_INFO("[coop] Summon sign of %s %s at (%.1f, %.1f, %.1f)%s",
                     owner == steam::self() ? "ours" : steam::persona(owner).c_str(), fx.on ? "drawn" : "NOT drawn",
                     at[0], at[1], at[2], fx.effect == kKnellSignEffect ? " in gold (the Death Knell shows it)" : "");
        }
    }
}

void signs_tick() {
    sign_fx_tick();
    if (!coop_in_world() && !invader_in_world()) {
        if (g_my_sign.map != -1 || !g_signs.empty()) {
            LOG_INFO("[coop] Summon signs: ours and %d of the others' gone (the session ended)",
                     static_cast<int>(g_signs.size()));
        }
        g_my_sign = SignInfo{};
        g_signs.clear();
        return;
    }
    if (g_my_sign.map != -1 && now() - g_my_sign_sent >= kSignResend) send_sign();
    for (auto it = g_signs.begin(); it != g_signs.end();) {
        if (now() - it->second.heard > kSignLapse) {
            LOG_INFO("[coop] Summon sign of %s gone (not heard of for %.0f s)", steam::persona(it->first).c_str(),
                     kSignLapse);
            it = g_signs.erase(it);
        } else {
            ++it;
        }
    }
}

void on_sign(uint64_t from, const SignMsg& m, int floor_map, int floor_index) {
    if (m.owner == steam::self()) return;
    const std::string who = steam::persona(m.owner);
    if (!m.active) {
        if (g_signs.erase(m.owner)) LOG_INFO("[coop] %s's summon sign is gone", who.c_str());
        return;
    }
    SignInfo& s = g_signs[m.owner];
    const bool fresh = s.serial != m.serial || s.map != m.map;
    s.serial = m.serial;
    s.map = m.map;
    std::copy(std::begin(m.pos), std::end(m.pos), s.pos);
    s.angle = m.angle;
    s.heard = now();
    s.floor_map = floor_map;
    s.floor_index = floor_index;
    if (fresh) {
        LOG_INFO("[coop] %s's summon sign at (%.1f, %.1f, %.1f) in map %08X%s", who.c_str(), m.pos[0], m.pos[1],
                 m.pos[2], static_cast<uint32_t>(m.map), from != m.owner ? " (through the host)" : "");
    }
}

// ---------------------------------------------------------------- the Death Knell's animations on others' characters
// A summon arrival (a join's, or the Death Knell's; knell.cpp) and the knell's price are started on the player's
// character here when it can take them. A joining player's character is made here a moment after their game plays the
// arrival (0.2 s after the message in the 2026-11-03 test: "their character is not here"), and a character made a
// moment ago is not updated yet (entity not active, rate -1 or 5 until remote_characters_upkeep fixes it 2 s on), so
// an event animation started on it then is not played, or never ends (no collision, no attacks; see above). So the
// animation waits for the character: active, with its physics, and given kKnellCopyBuilt more to be built when it was
// made just now (its age as the upkeep or this wait first saw it); its update rate is then fixed as the upkeep does,
// and the animation started. A character that was here already takes it at once. One started late ends when its
// player's does (their report, sent the moment it changes), and one not started before theirs would be over is let
// go: a late arrival would hold their character in place while they walk away.
// The Death Knell's arrival comes the moment its player warped, before their next position does (2026-11-05: started
// on a character still 230 m back where they rang it): the arrival's effect (the white glow, the Praise the Sun light)
// was made there and the character then jumped to them without it ("the animation will play but not the effect").
// An arrival on a character that was here already waits for it to jump (kKnellJump from where it stood when the
// message came), at most kKnellJumpWait; a joining player's is made where they arrive.
// A looped one whose player's report says they no longer hold it is not started (a stop that came before their
// character here was ready).
struct KnellAnimWait {
    int anim = 0;
    double came = 0;          // the message
    uint8_t loop = 0;
    uintptr_t chr = 0;         // the character we first saw for them while waiting
    double chr_seen_at = 0;   // when (the upkeep's own first sight is only four times a second)
    bool from_set = false;    // where that character stood when the message came (it was here already)
    game::Vec3 from{};
};
constexpr double kKnellJump = 2.0;       // m: a warp, not a step
// The knell animations that come with a warp (the arrivals), as against the price's stagger and the ring's crouch.
bool knell_warp_anim(int anim) { return anim == 6950 || anim == 6951 || anim == 6952; }
constexpr double kKnellJumpWait = 0.4;   // s: a warp too short to tell
std::map<uint64_t, KnellAnimWait> g_knell_waits;
// A character is built a moment after it is first seen (its entity active, its physics there): 0.1 s more before an
// event animation goes on it (1.5.0 first gave it 0.5 s, which showed as lag on a join).
constexpr double kKnellCopyBuilt = 0.1;
// An arrival started late on a character made after it came: it ends when its player's does (their report says they
// hold no event animation any more), so the character does not stand there after them.
struct KnellLate {
    uintptr_t chr = 0;
    int anim = 0;
    double started = 0;
    bool seen_held = false;  // their report showed an event animation since: a 0 after that is the end of theirs
};
std::map<uint64_t, KnellLate> g_knell_late;
constexpr double kKnellLateAfter = 0.25;
constexpr int kStaggerAnim = 2010;  // the knell's price: never late enough to matter, and it ends by itself
// The Death Knell's crouch (motion kHold / kRelease, 1.5.0): while its player's view is open their character here is
// held where its animation is, as theirs is (motion::hold_anims), so the others see them down in the ring's crouch. Let
// go by their release, or kKnellHoldLimit after the hold (their view's own limit is two minutes), or when their
// character here is another (made again). A release that comes while their character is missing here for a moment
// waits for it (`release`): dropping the record then left the character held for good once it was back.
struct KnellHeld {
    uintptr_t chr = 0;
    double at = 0;
    bool release = false;
};
std::map<uint64_t, KnellHeld> g_knell_held;
constexpr double kKnellHoldLimit = 130.0;
void knell_held_tick() {
    static int lines = 0;
    for (auto it = g_knell_held.begin(); it != g_knell_held.end();) {
        const uintptr_t chr = chr_of_peer(it->first);
        // Not in this world this frame: keep the record. Their character is often missing for a frame, and writing
        // the old one after it was freed is not safe. A new character is another object, and was never held.
        if (!chr) {
            if (now() - it->second.at > kKnellHoldLimit) it = g_knell_held.erase(it);
            else ++it;
            continue;
        }
        if (chr != it->second.chr) {
            it = g_knell_held.erase(it);
            continue;
        }
        if (it->second.release) {
            const bool done = motion::hold_anims(chr, false);
            if (++lines <= 30) {
                LOG_INFO("[coop] Knell hold on %08X let go: their release came while the character was not here%s", chr,
                         done ? "" : " (FAILED)");
            }
            it = g_knell_held.erase(it);
            continue;
        }
        if (now() - it->second.at > kKnellHoldLimit) {
            motion::hold_anims(chr, false);
            if (++lines <= 30) LOG_INFO("[coop] Knell hold on %08X let go: no release came in %.0f s", chr, kKnellHoldLimit);
            it = g_knell_held.erase(it);
            continue;
        }
        // The sender's own game holds the speed again whenever the game sets it back (knell.cpp hold_tick). One
        // write here does not last when the same thing happens to their character in this game.
        if (!motion::anims_held(chr)) {
            motion::hold_anims(chr, true);
            if (++lines <= 30) {
                LOG_INFO("[coop] Knell hold on %08X: the game set the speed back; held again", chr);
            }
        }
        ++it;
    }
}

void knell_late_tick() {
    static int lines = 0;
    for (auto it = g_knell_late.begin(); it != g_knell_late.end();) {
        KnellLate& l = it->second;
        const PeerInfo* p = nullptr;
        for (const auto& q : g_peers) {
            if (q.id == it->first) p = &q;
        }
        if (!p || chr_of_peer(it->first) != l.chr || motion::held_event_anim(l.chr) != l.anim ||
            now() - l.started > motion::knell_anim_seconds(l.anim) + 2.0) {
            it = g_knell_late.erase(it);
            continue;
        }
        if (p->event_anim != 0) {
            l.seen_held = true;
        } else if (l.seen_held && now() - l.started > 0.3) {
            if (motion::play_remote_anim(l.chr, motion::Anim{1, 0, 0}) && ++lines <= 60) {
                LOG_INFO("[coop] %s: knell animation %d ended with theirs (%.2f s after it started here)",
                         p->name.c_str(), l.anim, now() - l.started);
            }
            it = g_knell_late.erase(it);
            continue;
        }
        ++it;
    }
}

void knell_anims_tick() {
    if (g_role == Role::None || game::loading()) {
        g_knell_waits.clear();
        g_knell_late.clear();
        // A load frees the characters. The session ending does not: let a character that is still here walk again.
        if (!game::loading()) {
            for (const auto& kv : g_knell_held) {
                const uintptr_t chr = chr_of_peer(kv.first);
                if (chr && chr == kv.second.chr) motion::hold_anims(chr, false);
            }
        }
        g_knell_held.clear();
        if (game::loading()) motion::forget_held();
        return;
    }
    if (!g_knell_held.empty()) knell_held_tick();
    if (!g_knell_late.empty()) knell_late_tick();
    if (g_knell_waits.empty()) return;
    static int lines = 0;
    for (auto it = g_knell_waits.begin(); it != g_knell_waits.end();) {
        KnellAnimWait& w = it->second;
        PeerInfo* p = nullptr;
        for (auto& q : g_peers) {
            if (q.id == it->first) p = &q;
        }
        const char* name = p ? p->name.c_str() : "another player";
        const double age = now() - w.came;
        if (w.loop && p && age > 2.0 && p->event_anim >= 0 && p->event_anim != w.anim) {
            if (++lines <= 60) {
                LOG_INFO("[coop] %s: knell animation %d not shown (they no longer hold it; their character here was not "
                         "ready in %.1f s)", name, w.anim, age);
            }
            it = g_knell_waits.erase(it);
            continue;
        }
        if (!p || age > motion::knell_anim_seconds(w.anim) + 0.5) {
            if (++lines <= 60) {
                LOG_INFO("[coop] %s: knell animation %d not shown (their character here was not ready in %.1f s)", name,
                         w.anim, age);
            }
            it = g_knell_waits.erase(it);
            continue;
        }
        const uintptr_t chr = chr_of_peer(it->first);
        if (chr != w.chr) {
            w.chr = chr;
            w.chr_seen_at = now();
        }
        const CopyLook c = chr ? look_at(chr) : CopyLook{};
        if (!chr || c.ent_state != 2 || c.hp <= 0 || !c.phys) {
            ++it;
            continue;
        }
        const auto seen = g_copy_seen_at.find(chr);
        const double copy_age = std::max(seen == g_copy_seen_at.end() ? 0.0 : now() - seen->second, now() - w.chr_seen_at);
        const bool fixed = (c.f1fd & 1) && c.rate == 0;  // here a while: the upkeep fixed its rate
        if (!fixed && copy_age < kKnellCopyBuilt) {
            ++it;
            continue;
        }
        if (!fixed) {
            *ptr<uint8_t>(chr + kChrFlags + 1) = static_cast<uint8_t>(c.f1fd | 1);
            *ptr<int32_t>(chr + kChrRate) = 0;
        }
        // A Death Knell arrival on a character that was here when it came: once it has jumped to where they arrived.
        bool jumped = true;
        if (w.from_set && knell_warp_anim(w.anim) && age < kKnellJumpWait) {
            game::Vec3 at{};
            jumped = game::chr_position(chr, &at) && (at.x - w.from.x) * (at.x - w.from.x) +
                                                             (at.y - w.from.y) * (at.y - w.from.y) +
                                                             (at.z - w.from.z) * (at.z - w.from.z) >
                                                         kKnellJump * kKnellJump;
        }
        if (!jumped) {
            ++it;
            continue;
        }
        if (!motion::play_remote_anim(chr, motion::Anim{0, w.anim, w.loop})) {
            ++it;
            continue;
        }
        p->anim_at = now();  // the stuck-animation clean-up above leaves it be for a while
        if (age > kKnellLateAfter && w.anim != kStaggerAnim) {
            g_knell_late[it->first] = KnellLate{chr, w.anim, now(), p->event_anim != 0};
        }
        if (++lines <= 60) {
            LOG_INFO("[coop] %s: knell animation %d shown on their character %08X (%.2f s after it came%s)", name,
                     w.anim, chr, age,
                     !fixed       ? "; the character was just made"
                     : w.from_set ? (age < kKnellJumpWait ? "; once it jumped to where they arrived"
                                                          : "; it did not jump: a short warp, or none")
                                  : "");
        }
        it = g_knell_waits.erase(it);
    }
}

void knell_anim_came(uint64_t from, int anim, uint8_t loop) {
    g_knell_late.erase(from);  // a new one of theirs replaces a late one still playing
    KnellAnimWait w{anim, now(), loop};
    // Their character here already (a Death Knell's arrival): where it stands now.
    const uintptr_t chr = chr_of_peer(from);
    if (chr && knell_warp_anim(anim) && game::chr_position(chr, &w.from)) w.from_set = true;
    g_knell_waits[from] = w;
    knell_anims_tick();
}

// ---------------------------------------------------------------- group invasions (1.6.0)
// The user's design: a host with its world open, with co-op guests or alone, uses the Chaos Eye Orb (Ctrl+F4) and the
// whole party invades another world together. The world stays open while the search runs, to co-op players and
// invaders alike (the user's design: a search is no shelter from invasion), and an invasion of it comes first: an
// invader let in, or another group on its way in (places our world holds for it), calls the search off, and keeps a
// new one from starting while it lasts. A co-op player who comes in meanwhile stays out of the group.
//
// The search lists the worlds an invader's search finds and keeps those whose host is of 1.6.0 or later (it keeps the
// invader limit; an older one takes any number) and has room for the whole group by its lobby's "ptdesc_inv_room".
// Each is asked in turn: our game enters its lobby beside our own and asks its host (kGroupAsk), who checks what it
// checks for a knock, with its invader limit and MaxPlayers for the whole group, and holds the group's places for
// kGroupHoldFor (45 s; a place not taken by then is anyone's again) or says why not (kGroupAnswer). Once one says yes
// (and still no invader is in our world) our world stops taking invaders and closes: its guests are told first (kGroupGo:
// the world and the group) and go home, as a join leaves from one's own world, and the host's close then finds them
// gone. Each knocks there as an evil spirit, the host as soon as its world is closed, a guest once it stands at home,
// and takes the place held for it; there they invade as one team (an invasion has one outcome for all its invaders,
// 1.3.0). Back home, the host opens its world again and sends its new lobby to each of the others (kGroupBack, straight
// to them: no lobby joins them any more), and each joins it as a co-op guest once it stands at home. A knock of the
// host's that does not get it there calls the invasion off for those not let in yet (kGroupOff), and the party gathers
// again the same way.

const char* group_phase_name(GroupPhase p) {
    switch (p) {
        case GroupPhase::None: return "none";
        case GroupPhase::Searching: return "searching";
        case GroupPhase::Leaving: return "leaving";
        case GroupPhase::Joining: return "joining";
        case GroupPhase::Invading: return "invading";
        case GroupPhase::Returning: return "returning";
        case GroupPhase::Rejoining: return "rejoining";
    }
    return "?";
}

void set_group_phase(GroupPhase p, const char* why) {
    if (g_group.phase == p) return;
    LOG_INFO("[coop] Group invasion: %s -> %s (%s)", group_phase_name(g_group.phase), group_phase_name(p), why);
    if (p == GroupPhase::None) {
        if (g_group.asking) steam::leave_lobby(g_group.asking);
        g_group = Group{};
        return;
    }
    g_group.phase = p;
    g_group.since = now();
    g_group.ready_since = 0;
    g_group.told = false;
}

bool in_group(uint64_t id) {
    return std::find(g_group.members.begin(), g_group.members.end(), id) != g_group.members.end();
}

// To the group's players but us (reliable).
template <typename T>
void send_group(T& msg) {
    const uint64_t me = steam::self();
    for (uint64_t id : g_group.members) {
        if (id != me) send_to(id, msg);
    }
}

const PeerInfo* find_peer(uint64_t id) {
    for (const auto& p : g_peers) {
        if (p.id == id) return &p;
    }
    return nullptr;
}

std::string group_names() {
    std::string s;
    for (uint64_t id : g_group.members) s += (s.empty() ? "" : ", ") + steam::persona(id);
    return s;
}

// Why our party cannot invade together now (empty: it can); `guests` gets the co-op guests who go along. Before the
// search (no group yet) every co-op guest must be able to go: of 1.6.0, arrived, standing, not in a load. Once the
// search runs only the group's own are checked: a co-op player who comes in meanwhile is no reason to stop it (they
// stay out of the group and are sent home by the close as any guest is), and one of the group who left is let go.
// Our world stays open to invaders while the search runs (the user's design: a search is no shelter from invasion),
// and an invasion of it comes first (the user's: two parties after a fight should have it): an invader let into our
// world, or places our world holds for another group on its way (kGroupAsk), keeps the search from starting and calls
// a running one off, so no invasion of ours is ever cut short by our group leaving.
std::wstring group_refusal(std::vector<uint64_t>* guests) {
    if (!hosting() || !game::in_game() || game::loading() || !game::own_world() || !game::player()) {
        return kMsgGroupNotNow;
    }
    const bool everyone = g_group.phase == GroupPhase::None;
    if (world::local_dead()) return kMsgGroupFallen;
    if (rules::state().invader_present || !g_invaders_in.empty() || invaders_here(0) > 0) return kMsgGroupInvader;
    if (held_places(0) > 0) return kMsgGroupIncoming;
    if (boss_fight_in_world()) return kMsgGroupBoss;
    if (trip_slot_busy() || g_travel_bonfire >= 0) return kMsgGroupTravel;
    int size = 1;
    for (uint64_t id : g_admitted) {
        const PeerInfo* p = find_peer(id);
        if (!p || p->invader || now() - p->last_seen > 10.0) continue;
        if (!everyone && !in_group(id)) continue;
        if (compare_versions(p->mod, kGroupVersion) < 0) return fmt(kMsgGroupOld, shown_name(*p));
        if (p->arrived_at == 0 || p->dead || p->event_anim == kReportLoading || p->event_anim == kReportCutscene) {
            return fmt(kMsgGroupWait, shown_name(*p));
        }
        ++size;
        if (guests) guests->push_back(id);
    }
    // The group messages hold eight players (kGroupMax, their layout since 1.6.0, which older games read): above eight
    // (MaxPlayers, 2.7.0) the ninth and on were left out of the ask and the go, and sent home when our world closed.
    if (size > kGroupMax) return fmt(kMsgGroupTooMany, std::to_wstring(size));
    return L"";
}

// The least any game of the group holds: the world we invade needs room in every one of them.
int group_max_players() {
    int least = g_cfg.max_players;
    for (uint64_t id : g_group.members) {
        if (id == steam::self()) continue;
        const PeerInfo* p = find_peer(id);
        least = std::min(least, p && p->max_players > 0 ? p->max_players : 4);
    }
    return least;
}

// What the worlds found said, as finish_search puts it for one invader.
std::wstring group_none_line() {
    const Refusals& r = g_group.refusals;
    const bool solo = g_group.members.size() <= 1;
    std::wstring parts;
    auto add = [&parts](int n, const wchar_t* what) {
        if (n > 0) parts += (parts.empty() ? L"" : L", ") + std::to_wstring(n) + L" " + what;
    };
    add(r.cooldown, L"invaded recently");
    add(r.boss, L"in a boss fight");
    add(r.full, solo ? L"full" : L"without room for you all");
    add(r.busy, L"loading or fallen");
    add(r.quiet, L"not answering");
    add(r.refused, L"closed to invaders");
    add(g_group.older, L"on an older version");
    if (parts.empty()) return solo ? kMsgGroupNoneSolo : kMsgGroupNone;
    return fmt(solo ? kMsgGroupNoneSoloWhy : kMsgGroupNoneWhy, parts);
}

// The search is over without a world, or called off: the others hear it, and our world takes invaders again
// (host_invasions_open, within a second).
void group_search_over(const std::wstring& line, const char* why) {
    GroupSearchMsg m{};
    fill_header(&m, kGroupSearch);
    m.searching = 0;
    m.size = static_cast<uint8_t>(g_group.members.size());
    send_group(m);
    const Refusals r = g_group.refusals;
    set_group_phase(GroupPhase::None, why);
    if (!line.empty()) say(line);
    if (r.cooldown && r.open_at > 0) {
        say(fmt(kMsgNextOpens, minutes_seconds(std::max(1, static_cast<int>(std::ceil(r.open_at - now()))))));
    }
}

// Something in our world calls the running search off (`why`, group_refusal's line): an invasion of it, in words of
// its own; anything else after "called off".
void group_call_off(const std::wstring& why) {
    if (why == kMsgGroupInvader) {
        group_search_over(kMsgGroupOffInvader, "an invader came into our world");
    } else if (why == kMsgGroupIncoming) {
        group_search_over(kMsgGroupOffIncoming, "another group is on its way into our world");
    } else {
        say(kMsgGroupCalledOff);
        group_search_over(why, "our world changed");
    }
}

void group_ask_next();

void group_list() {
    const int gen = ++g_group.gen;
    ++g_group.waves;
    g_group.listing = true;
    g_group.listed_at = now();
    steam::find_lobbies({{"ptdesc", "1"}}, 50, [gen](std::vector<uint64_t> found) {
        if (gen != g_group.gen || !g_group.lead || g_group.phase != GroupPhase::Searching) return;
        g_group.listing = false;
        const uint64_t me = steam::self();
        const int size = static_cast<int>(g_group.members.size());
        const uint32_t t = steam::server_time();
        std::vector<uint64_t> open;
        int closed = 0;
        // A test machine's group invasion (an orb, or coopinvade HOST while hosting) asks the named hosts' worlds
        // only, as its own invasion: never a stranger's (test_worlds).
        test_worlds(&found, "Group invasion");
        for (uint64_t l : found) {
            if (l == g_lobby || steam::lobby_owner(l) == me) continue;
            const bool takes = steam::lobby_data(l, "ptdesc_invade") == "1";
            if (!takes && steam::lobby_data(l, "ptdesc_boss") != "1") {
                ++closed;  // takes no invaders at all (AllowInvaders off, or an older host's boss fight)
                continue;
            }
            const PeerVersion v = lobby_version(l);
            if (!same_version(v) || compare_versions(v.mod, kGroupVersion) < 0) {
                ++g_group.older;
                continue;
            }
            const uint32_t until =
                static_cast<uint32_t>(std::strtoul(steam::lobby_data(l, "ptdesc_cooldown").c_str(), nullptr, 10));
            if (t && until > t) {
                note_refusal_to(g_group.refusals, kCooldown, until - t);
            } else if (!takes) {
                note_refusal_to(g_group.refusals, kBossFight, 0);
            } else if (std::atoi(steam::lobby_data(l, "ptdesc_inv_room").c_str()) < size) {
                note_refusal_to(g_group.refusals, kFull, 0);
            } else {
                open.push_back(l);
            }
        }
        const Refusals& r = g_group.refusals;
        LOG_INFO("[coop] Group invasion: %zu world(s) found, %zu with room for our %d; passed over %d of an older "
                 "version, %d invaded recently, %d in a boss fight, %d without room, %d that take no invaders",
                 found.size(), open.size(), size, g_group.older, r.cooldown, r.boss, r.full, closed);
        if (open.empty()) {
            group_search_over(group_none_line(), "no world has room for us");
            return;
        }
        g_group.worlds = open;
        group_ask_next();
    });
}

void group_ask_next() {
    if (g_group.asking) {
        steam::leave_lobby(g_group.asking);
        g_group.asking = 0;
        g_group.asking_host = 0;
    }
    g_group.ask_pending = false;
    if (g_group.worlds.empty() || g_group.asks >= kMaxWorldTries) {
        group_search_over(group_none_line(), "no world said yes");
        return;
    }
    const uint64_t pick = pick_invade_world(g_group.worlds);
    g_group.worlds.erase(std::remove(g_group.worlds.begin(), g_group.worlds.end(), pick), g_group.worlds.end());
    ++g_group.asks;
    const int gen = ++g_group.gen;
    g_group.ask_pending = true;
    g_group.asked_at = now();
    steam::join_lobby(pick, [gen](bool ok, uint64_t lobby) {
        if (gen != g_group.gen || !g_group.lead || g_group.phase != GroupPhase::Searching) {
            if (ok && lobby && lobby != g_lobby) steam::leave_lobby(lobby);
            return;
        }
        if (!ok) {
            LOG_INFO("[coop] Group invasion: could not enter that world's lobby to ask; the next");
            note_refusal_to(g_group.refusals, kBusy, 0);
            group_ask_next();
            return;
        }
        g_group.asking = lobby;
        g_group.asking_host = steam::lobby_owner(lobby);
        g_group.asked_at = now();
        // 2.9.0: the group's editions behind the ask (GroupAskMore), so a PTDE host answers it as each of our hellos.
        // Up to 2.9.0's test builds it took our protocol 10 for another version (answer 4).
        GroupAskMore more{};
        GroupAskMsg& m = more.ask;
        fill_header(&m, kGroupAsk);
        m.protocol = g_protocol;
        strncpy_s(m.version, g_version.c_str(), _TRUNCATE);
        m.max_players = static_cast<uint8_t>(group_max_players());
        m.count = static_cast<uint8_t>(std::min<size_t>(g_group.members.size(), kGroupMax));
        more.game = kGameRemastered;
        for (int i = 0; i < m.count; ++i) {
            const uint64_t id = g_group.members[i];
            m.ids[i] = id;
            const uint8_t bit = static_cast<uint8_t>(1u << i);
            const auto it = g_peer_game.find(id);
            if (id == steam::self() || it == g_peer_game.end() || it->second == kGameRemastered) more.remastered |= bit;
            if (id == steam::self() ? !g_cfg.cross_play : g_cross_off.count(id) > 0) more.apart |= bit;
        }
        steam::accept(g_group.asking_host);
        send_to(g_group.asking_host, more);
        LOG_INFO("[coop] Group invasion: asked %s for %u invader place(s)", steam::persona(g_group.asking_host).c_str(),
                 m.count);
    });
}

// Host: the Chaos Eye Orb (Ctrl+F4) while our world is open.
void group_invade() {
    if (g_group.lead && g_group.phase == GroupPhase::Searching) {
        group_search_over(kMsgGroupCalledOff, "the Chaos Eye Orb again");
        return;
    }
    if (g_group.phase != GroupPhase::None || !hosting()) {
        LOG_INFO("[coop] Invade request ignored (%s)", g_group.phase != GroupPhase::None
                                                             ? "a group invasion of ours is under way"
                                                             : "our world is not open yet");
        if (g_group.lead && g_group.phase == GroupPhase::Rejoining) say(kMsgGroupGathering);
        return;
    }
    std::vector<uint64_t> guests;
    const std::wstring why = group_refusal(&guests);
    if (!why.empty()) {
        say(why);
        LOG_INFO("[coop] Group invasion: not now (%s)", utf8(why).c_str());
        return;
    }
    if (test_search_held("Group invasion")) {
        say(kMsgTestNoHosts);
        return;
    }
    g_group = Group{};
    g_group.lead = true;
    g_group.leader = steam::self();
    g_group.leader_name = own_name();
    g_group.members.push_back(steam::self());
    g_group.members.insert(g_group.members.end(), guests.begin(), guests.end());
    // The Dragon Eye goes this way too, as in PTDE 2.8.0: its user goes as a Dragon Spirit (g_dragon outlasts this
    // world's finish while the group goes; own_look), the group's others as they would with the orb.
    set_group_phase(GroupPhase::Searching, g_dragon ? "the Dragon Eye while hosting: we go as a Dragon Spirit"
                                                    : "the Chaos Eye Orb while hosting");
    const int size = static_cast<int>(g_group.members.size());
    say(size > 1 ? fmt(kMsgGroupSearch, std::to_wstring(size)) : std::wstring(kMsgGroupSearchSolo));
    GroupSearchMsg m{};
    fill_header(&m, kGroupSearch);
    m.searching = 1;
    m.size = static_cast<uint8_t>(size);
    send_group(m);
    LOG_INFO("[coop] Group invasion: looking for a world for our %d player(s): %s", size, group_names().c_str());
    group_list();
}

// A world said yes: our world closes and the group goes.
void group_go() {
    std::vector<uint64_t> guests;
    const std::wstring why = group_refusal(&guests);
    if (!why.empty()) {
        // Our world changed while the world was asked (an invader came in, a boss fight, a guest who fell): the places
        // held there lapse by themselves.
        group_call_off(why);
        return;
    }
    // Those the places are held for who can still go; one who came in during the search after the ask stays out.
    std::vector<uint64_t> going{steam::self()};
    for (uint64_t id : guests) {
        if (in_group(id)) going.push_back(id);
    }
    g_group.members = going;
    g_group.target = g_group.asking;
    const uint64_t target_host = g_group.asking_host;
    steam::leave_lobby(g_group.asking);  // we knock there again once our world is closed
    g_group.asking = 0;
    g_group.asking_host = 0;
    g_group.ask_pending = false;
    GroupGoMsg m{};
    fill_header(&m, kGroupGo);
    m.lobby = g_group.target;
    m.count = static_cast<uint8_t>(std::min<size_t>(going.size(), kGroupMax));
    for (int i = 0; i < m.count; ++i) m.ids[i] = going[i];
    m.host = target_host;
    send_group(m);
    LOG_INFO("[coop] Group invasion: %s's world holds our %zu place(s); our world closes and we go (%s)",
             steam::persona(target_host).c_str(), going.size(), group_names().c_str());
    say(going.size() > 1 ? kMsgGroupGoLeader : kMsgGroupGoSolo);
    // Only now does our world stop taking invaders: the close below hides its lobby and answers no knock (a knock
    // waiting for its answer is dropped). No invader is in it (group_refusal just said so).
    set_group_phase(GroupPhase::Leaving, "a world holds our places");
    g_leave_to_invade = true;  // a world that must stay open goes invading too (2.8.0)
    leave();  // our close: the Bye, then our game session ends once the guests are gone (host_close_tick)
    g_leave_to_invade = false;
}

void group_on_answer(uint64_t from, const GroupAnswerMsg& m) {
    if (!g_group.lead || g_group.phase != GroupPhase::Searching || !g_group.asking || from != g_group.asking_host) {
        return;
    }
    LOG_INFO("[coop] Group invasion: %s answered %u (%u invader place(s) open before ours%s)",
             steam::persona(from).c_str(), m.status, m.places, m.status == kCooldown ? ", invaded recently" : "");
    if (m.status == kOk) {
        group_go();
        return;
    }
    if (m.status == kVersion) {
        ++g_group.older;
    } else {
        note_refusal_to(g_group.refusals, m.status, m.wait_s);
    }
    group_ask_next();
}

// The group's editions against our world (2.9.0), as the hello and host_answer answer each of its players: one from
// PTDE while our CrossPlay is off is refused (kCrossPlayOff, tell_cross_play_off); one that keeps apart from the other
// edition (its CrossPlay off) cannot come into a world that holds that edition, ours or a player's, nor one of the
// other edition where a player here keeps apart (kCrossPlayOff).
uint32_t group_editions(const GroupAskMore& m) {
    auto ptde = [](uint64_t id) {
        const auto it = g_peer_game.find(id);
        return it != g_peer_game.end() && it->second != kGameRemastered;
    };
    const int count = std::max(1, std::min<int>(m.ask.count, kGroupMax));
    for (int i = 0; i < count; ++i) {
        if (!m.ask.ids[i]) continue;
        const bool is_ptde = !((m.remastered >> i) & 1);
        const bool apart = (m.apart >> i) & 1;
        if (is_ptde && !g_cfg.cross_play) {
            tell_cross_play_off(m.ask.ids[i], true);
            return kCrossPlayOff;
        }
        if (is_ptde && apart) return kCrossPlayOff;
        for (uint64_t id : g_admitted) {
            if (ptde(id) == is_ptde) continue;
            if (apart || g_cross_off.count(id)) return kCrossPlayOff;
        }
    }
    return kOk;
}

// Host: another world's group asks for places (kGroupAsk). The same checks as a knock (host_answer), with the invader
// limit and MaxPlayers for the whole group; a yes holds the places for kGroupHoldFor. No answer while we cannot say
// (no session): the asker's wait runs out.
void group_on_ask(uint64_t from, const GroupAskMore& more) {
    if (g_role != Role::Host || g_step != Step::Hosting) return;
    const GroupAskMsg& m = more.ask;
    char v[sizeof(m.version) + 1] = {};
    std::memcpy(v, m.version, sizeof(m.version));
    PeerVersion them;
    them.protocol = m.protocol;
    them.mod = v;
    const int count = std::max(1, std::min<int>(m.count, kGroupMax));
    GroupAnswerMsg a{};
    fill_header(&a, kGroupAnswer);
    a.status = kOk;
    // A world whose own group is searching takes invaders and groups too: the places a yes holds call its own search
    // off (group_refusal), so the group coming in finds it there.
    const uint32_t editions = group_editions(more);
    if (!same_version(them) || compare_versions(them.mod, kGroupVersion) < 0) {
        a.status = kVersion;
    } else if (editions != kOk) {
        a.status = editions;
    } else if (!invaders_allowed()) {
        a.status = kRefused;
    } else if (now() < g_invade_open_at) {
        a.status = kCooldown;
        a.wait_s = static_cast<uint32_t>(std::ceil(g_invade_open_at - now()));
    } else if (boss_fight_in_world()) {
        a.status = kBossFight;
    } else if (!game::in_game() || game::loading() || !game::own_world() || world::local_dead()) {
        a.status = kBusy;
    }
    // A group that asks again (its first answer lost, or a new search) gives up the places it held.
    g_group_holds.erase(std::remove_if(g_group_holds.begin(), g_group_holds.end(),
                                       [from](const GroupHold& g) { return g.leader == from; }),
                        g_group_holds.end());
    int in_session = 1;
    const int room = session_room(std::max(4, static_cast<int>(m.max_players)), 0, &in_session);
    const int held = held_places(0);
    const int limit = invader_cap();
    const int invaders = invaders_here(0);
    const int places = std::max(0, std::min(limit - invaders - held, room - in_session - held));
    a.places = static_cast<uint8_t>(std::min(places, 255));
    if (a.status == kOk && count > places) a.status = kFull;
    if (a.status == kOk) {
        GroupHold hold;
        hold.leader = from;
        hold.until = now() + kGroupHoldFor;
        for (int i = 0; i < count; ++i) {
            if (!m.ids[i]) continue;
            hold.ids.push_back(m.ids[i]);
            // Each of them is accepted now, while they are on their way: a knock whose session request comes before
            // Steam says they entered our lobby is let through at once, not 3.4 s later. Accepted only, nothing sent:
            // with bbc197f's no-op sent to them as well (here and at every lobby entry), every ask of the 2026-11-07
            // 15:58-18:03 tests went unanswered and Steam's link to the asked host timed out.
            steam::accept(m.ids[i]);
        }
        hold.size = static_cast<int>(hold.ids.size());
        g_group_holds.push_back(hold);
    }
    send_to(from, a);
    int from_remastered = 0;
    for (int i = 0; i < count; ++i) from_remastered += (more.remastered >> i) & 1;
    LOG_INFO("[coop] %s asked for %d invader place(s) for their group (%s, %d from Remastered): %s, answer %u (%d "
             "co-op player(s), %d invader(s) here, %d place(s) held, limit %d, %d of room %d in use)",
             steam::persona(from).c_str(), count, more.game == kGameRemastered ? "Remastered" : "PTDE", from_remastered,
             a.status == kOk ? "held" : "refused", a.status, 1 + coop_guest_count(), invaders, held, limit, in_session,
             room);
}

// A co-op guest: our host's group invades another world (kGroupGo). Only a guest who stands in the world goes along.
void group_on_go(uint64_t from, const GroupGoMsg& m) {
    if (g_role != Role::Guest || g_invade || from != g_host || g_step != Step::InWorld || !m.lobby) return;
    const int count = std::max(0, std::min<int>(m.count, kGroupMax));
    const std::vector<uint64_t> ids(m.ids, m.ids + count);
    if (std::find(ids.begin(), ids.end(), steam::self()) == ids.end()) return;
    g_group = Group{};
    g_group.leader = from;
    g_group.leader_name = shown_name(*peer(from));
    g_group.members = ids;
    g_group.target = m.lobby;
    set_group_phase(GroupPhase::Leaving, "our host's group invades another world");
    LOG_INFO("[coop] Group invasion: our host's group invades another world (lobby %016llx, %s's): %s",
             static_cast<unsigned long long>(m.lobby), m.host ? steam::persona(m.host).c_str() : "?",
             group_names().c_str());
    take_stand(&g_group_stand, "Group invasion (in our host's world)");
    guest_go_home(kMsgGroupGoMember, "our host's group invades another world");
    // That world's host is accepted on our way home (it accepted us at the ask), for anything of theirs that comes first.
    if (m.host) steam::accept(m.host);
}

// The group's host: our knock did not get us there; the others stop theirs.
void group_send_off() {
    Simple m{};
    fill_header(&m, kGroupOff);
    send_group(m);
    LOG_INFO("[coop] Group invasion: our knock did not get us there; the group is told");
}

// A guest: the host's knock did not get it there (kGroupOff). Not yet let in, we do not knock any more; one let in
// already invades on.
void group_on_off() {
    LOG_INFO("[coop] Group invasion: %s's knock did not get them there", utf8(g_group.leader_name).c_str());
    if (g_group.phase == GroupPhase::Leaving) {
        say(kMsgGroupOff);
        set_group_phase(GroupPhase::Returning, "our host's knock failed");
    } else if (g_group.phase == GroupPhase::Joining && g_role == Role::Guest &&
               (g_step == Step::Searching || g_step == Step::LobbyJoin || g_step == Step::Hello)) {
        say(kMsgGroupOff);
        leave();  // the phase follows once our part of that session is over (group_tick)
    }
}

// Home and standing: we knock on the world the group invades, as an evil spirit, on the place held for us.
void group_knock() {
    LOG_INFO("[coop] Group invasion: knocking on the world we invade (lobby %016llx)",
             static_cast<unsigned long long>(g_group.target));
    g_role = Role::Guest;
    g_invade = true;
    g_refusals = Refusals{};
    g_worlds.clear();
    g_world_tries = 0;
    g_mismatch = Mismatch{};
    if (!g_group.lead) say(kMsgGroupJoining);
    set_group_phase(GroupPhase::Joining, "home and standing");
    join_world(g_group.target);
}

// Every frame while a group invasion of ours is under way.
void group_tick() {
    if (g_group.phase == GroupPhase::None) return;
    const double in_phase = now() - g_group.since;
    // Home and standing. The rise at the bonfire after the trip home (6950) is no reason to wait: a join leaves from
    // wherever we stand in our own world, and the load replaces the character. The rise's end resets the summon type
    // when we have no party (AliveMotion_End); a join begun before then keeps its type (rules.cpp, ResetSummonParam).
    const bool home = g_role == Role::None && game::in_game() && !game::loading() && game::own_world() &&
                      game::player() && !world::local_dead();
    if (!home) {
        g_group.ready_since = 0;
    } else if (g_group.ready_since == 0) {
        g_group.ready_since = now();
    }
    const double standing = home ? now() - g_group.ready_since : 0;
    // A guest of the group: the host's messages reach us outside any lobby we share once we are home (every session's
    // end closes the channels to its players).
    if (!g_group.lead && g_group.leader) {
        static double accepted = 0;
        if (now() - accepted >= 2.0) {
            accepted = now();
            steam::accept(g_group.leader);
        }
    }
    // While out, each side says so every kGroupBeat (see kGroupQuietFor): the host until its world is open again (then
    // its kGroupBack carries the lobby), a guest until it is on its way back into the host's world.
    const bool out = g_group.phase == GroupPhase::Joining || g_group.phase == GroupPhase::Invading ||
                     g_group.phase == GroupPhase::Returning || (!g_group.lead && g_group.phase == GroupPhase::Leaving);
    if (out && now() - g_group.beat_sent >= kGroupBeat) {
        g_group.beat_sent = now();
        if (g_group.lead) {
            GroupBackMsg m{};
            fill_header(&m, kGroupBack);
            m.lobby = 0;
            send_group(m);
        } else if (g_group.leader) {
            Simple m{};
            fill_header(&m, kGroupHere);
            send_to(g_group.leader, m);
        }
    }
    switch (g_group.phase) {
        case GroupPhase::Searching: {
            if (!g_group.lead || !hosting()) {
                set_group_phase(GroupPhase::None, "our world closed");
                break;
            }
            static double checked = 0;
            if (now() - checked >= 1.0) {
                checked = now();
                const std::wstring why = group_refusal(nullptr);
                if (!why.empty()) {
                    group_call_off(why);
                    break;
                }
            }
            if (g_group.listing && now() - g_group.listed_at > kSearchRetryAfter) {
                if (g_group.waves < 2) {
                    LOG_INFO("[coop] Group invasion: no lobby list yet; asking Steam again");
                    group_list();
                } else {
                    group_search_over(kMsgBreakInTimeout, "the lobby list never came");
                }
                break;
            }
            if (g_group.ask_pending && now() - g_group.asked_at > kGroupAskWait) {
                LOG_INFO("[coop] Group invasion: no answer from %s within %.0f s; the next world",
                         g_group.asking_host ? steam::persona(g_group.asking_host).c_str() : "a world", kGroupAskWait);
                ++g_group.refusals.quiet;
                ++g_group.gen;  // a late lobby join is stale
                group_ask_next();
            }
            break;
        }
        case GroupPhase::Leaving:
            if (g_group.lead && g_role == Role::Host && g_step == Step::Closing) break;  // our world closes
            if (!g_group.lead && g_role == Role::Guest && g_step == Step::GoingHome) break;  // on our way home
            if (g_role != Role::None) {
                set_group_phase(GroupPhase::None, "we started something else");
                break;
            }
            if (in_phase > kGroupLeaveFor) {
                if (g_group.lead) group_send_off();
                say(kMsgGroupOff);
                set_group_phase(GroupPhase::Returning, "we were not home and standing in time to knock");
                break;
            }
            if (standing >= (g_group.lead ? kGroupLeadKnockAfter : kGroupKnockAfter)) group_knock();
            break;
        case GroupPhase::Joining:
            if (g_role == Role::Guest && g_invade && g_step == Step::InWorld) {
                set_group_phase(GroupPhase::Invading, "we arrived");
            } else if (g_role == Role::None) {
                if (g_group.lead) group_send_off();
                set_group_phase(GroupPhase::Returning, "our knock or join did not get us there");
            } else if (g_role == Role::Host || !g_invade) {
                set_group_phase(GroupPhase::None, "we started something else");
            }
            break;
        case GroupPhase::Invading:
            if (g_role == Role::None) {
                set_group_phase(GroupPhase::Returning, "the invasion is over");
            } else if (g_role == Role::Host || !g_invade) {
                set_group_phase(GroupPhase::None, "we started something else");
            }
            break;
        case GroupPhase::Returning:
            if (g_role == Role::Guest && g_step == Step::GoingHome) break;  // still on our way home
            if (g_role != Role::None) {
                set_group_phase(GroupPhase::None, "we started something else");
                break;
            }
            if (g_group.lead) {
                if (standing < kGroupLeadReopenAfter) break;
                LOG_INFO("[coop] Group invasion: home again; our world opens for the group");
                g_role = Role::Host;
                set_group_phase(GroupPhase::Rejoining, "home again");
                host_open_lobby();
                break;
            }
            if (home && !g_group.told) {
                g_group.told = true;
                if (!g_group.back) say(fmt(kMsgGroupWaiting, g_group.leader_name));
            }
            if (g_group.back && standing >= kGroupRejoinAfter) {
                g_role = Role::Guest;
                g_invade = false;
                g_refusals = Refusals{};
                g_worlds.clear();
                g_world_tries = 0;
                g_mismatch = Mismatch{};
                say(fmt(kMsgGroupReturning, g_group.leader_name));
                const uint64_t lobby = g_group.back;
                set_group_phase(GroupPhase::Rejoining, "the host's world is open again");
                join_world(lobby);
                break;
            }
            // The host may still be out (it invades on): we wait as long as it keeps saying so, and give up only after
            // kGroupQuietFor without a word from it, counted from our own return at the earliest.
            if (now() - std::max(g_group.since, g_group.heard_at) > kGroupQuietFor) {
                say(fmt(kMsgGroupNotBack, g_group.leader_name));
                set_group_phase(GroupPhase::None, "nothing heard from the host for too long");
            }
            break;
        case GroupPhase::Rejoining:
            if (!g_group.lead) {
                if (g_role == Role::Guest && !g_invade && g_step == Step::InWorld) {
                    set_group_phase(GroupPhase::None, "back in the host's world");
                } else if (g_role == Role::None) {
                    set_group_phase(GroupPhase::None, "the way back did not get us there");
                } else if (g_role == Role::Host || g_invade) {
                    set_group_phase(GroupPhase::None, "we started something else");
                }
                break;
            }
            if (g_role != Role::Host) {
                set_group_phase(GroupPhase::None, "our world closed again");
                break;
            }
            if (!hosting()) break;  // our lobby is being made
            if (!g_group.told) {
                g_group.told = true;
                say(g_group.members.size() > 1 ? kMsgGroupBack : kMsgGroupBackSolo);
            }
            {
                // Each player not back yet gets our lobby every kGroupBackResend (0.75 s) for as long as they keep
                // saying they are out (one
                // still invading after we came home waits on), and is let go after kGroupQuietFor without a word from
                // them, counted from our world's opening at the earliest.
                // Back is arrived in our world (their kArrived, "has joined!"), as their own side says "back in the
                // host's world" only there; one let in is loading in and waited for. One in our lobby is knocking: it
                // has our lobby, and is let go only for silence, as one still out (their kGroupHere ends as they head
                // back). Up to 2.9.0's test builds one in our lobby counted as back: a knock we refused ended the
                // gathering at the refusal (xc F4, 2026-12-05: "the whole group is back in our world" as a Remastered
                // host refused its PTDE guest), and each knock we let in ended it about 5 s before the player arrived.
                const std::vector<uint64_t> in_lobby = steam::lobby_members(g_lobby);
                const bool resend = now() - g_group.back_sent >= kGroupBackResend;
                if (resend) g_group.back_sent = now();
                int waiting = 0, lost = 0;
                for (uint64_t id : g_group.members) {
                    if (id == steam::self()) continue;
                    if (admitted(id)) {
                        const PeerInfo* p = find_peer(id);
                        if (!p || p->arrived_at == 0) ++waiting;  // loading in (else back)
                        continue;
                    }
                    const bool knocking = std::find(in_lobby.begin(), in_lobby.end(), id) != in_lobby.end();
                    const auto heard = g_group.member_heard.find(id);
                    const double last = std::max(g_group.since, heard != g_group.member_heard.end() ? heard->second : 0.0);
                    if (now() - last > kGroupQuietFor) {
                        ++lost;
                        continue;
                    }
                    ++waiting;
                    if (resend && !knocking) {
                        GroupBackMsg m{};
                        fill_header(&m, kGroupBack);
                        m.lobby = g_lobby;
                        send_to(id, m);
                    }
                }
                if (waiting == 0) {
                    set_group_phase(GroupPhase::None, lost ? "everyone still heard from is back in our world"
                                                           : "the whole group is back in our world");
                }
            }
            break;
        case GroupPhase::None:
            break;
    }
}


// The router (steam.cpp's tunnel, whichever thread the game sends on): one DLNR packet of our game for `to`.
bool route_game_frame(uint64_t to, const uint8_t* data, uint32_t size, bool reliable) {
    if (!data || !size || size > kGameFrameMax) return true;
    uint8_t game = 0xFF;
    AcquireSRWLockShared(&g_route_lock);
    const auto it = g_route.find(to);
    if (it != g_route.end()) game = it->second;
    ReleaseSRWLockShared(&g_route_lock);
    const uint8_t kind = data[0] & 7;
    const uint8_t sub = (data[0] >> 3) & 7;
    if (kind == 0) {
        uint8_t none = 0xFF;
        if (g_ptde_sub.compare_exchange_strong(none, sub)) {
            LOG_INFO("[coop] The game's session data goes on DLNR sub-channel %u (PTDE players' frames go in there)",
                     sub);
        }
    }
    if (game == 0xFF) {
        // Not a player we let in: dropped, and the game sees the send as done (as Steam would take it).
        if (g_route_dropped.fetch_add(1) < 20) {
            LOG_INFO("[coop] The game's frame (kind %u, %u bytes) for %016llx dropped: not a player of our session", kind,
                     size, static_cast<unsigned long long>(to));
        }
        return true;
    }
    if (game != kGameRemastered) {
        // A PTDE player: only session data crosses, translated by cross on the game thread (D2). Control frames are
        // answered here for them, the way a Remastered game would (the synthetic member's fake peer, 13.3); voice
        // stays here; a frame the game encrypted cannot be translated (D70: logged with the session's keys).
        if (kind == 2 || (data[0] & 0x40) != 0) {
            if (g_route_dropped.fetch_add(1) < 20) {
                LOG_INFO("[coop] The game's frame (kind %u%s) for a PTDE player dropped", kind,
                         (data[0] & 0x40) ? ", encrypted" : "");
            }
            return true;
        }
        AcquireSRWLockExclusive(&g_route_lock);
        if (kind == 0) {
            g_to_ptde.push_back({to, std::vector<uint8_t>(data + 1, data + size)});
        } else {
            g_control_out.push_back({to, data[0], std::vector<uint8_t>(data + 1, data + size)});
        }
        ReleaseSRWLockExclusive(&g_route_lock);
        return true;
    }
    std::vector<uint8_t> buf(sizeof(GameFrameMsg) + size);
    GameFrameMsg m{};
    fill_header(&m, static_cast<MsgType>(kGameFrame));
    m.game = kGameRemastered;
    m.kind = kind;
    m.sub = sub;
    // Steam carries at most 1200 bytes unreliable: a packet our header takes past that goes reliable.
    if (!reliable && buf.size() > 1200) {
        reliable = true;
        if (g_route_promoted.fetch_add(1) < 10) {
            LOG_INFO("[coop] An unreliable frame of the game (%u bytes) went reliable: with our header it is over "
                     "Steam's 1200", size);
        }
    }
    m.flags = reliable ? kFrameReliable : 0;
    m.size = size;
    std::memcpy(buf.data(), &m, sizeof(m));
    std::memcpy(buf.data() + sizeof(m), data, size);
    return steam::send_from_any_thread(to, buf.data(), static_cast<uint32_t>(buf.size()), reliable);
}

// cross's sender (crossplay::set_frame_sender): one canonical frame for a PTDE player, kind 0, sub 1 reliable / 0 not.
bool send_ptde_frame(uint64_t to, const uint8_t* frame, uint32_t size, bool reliable) {
    if (!frame || !size || size > kGameFrameMax) return false;
    std::vector<uint8_t> buf(sizeof(GameFrameMsg) + size);
    GameFrameMsg m{};
    fill_header(&m, static_cast<MsgType>(kGameFrame));
    m.game = kGameRemastered;
    m.kind = 0;
    m.sub = reliable ? 1 : 0;
    m.flags = reliable ? kFrameReliable : 0;
    m.size = size;
    std::memcpy(buf.data(), &m, sizeof(m));
    std::memcpy(buf.data() + sizeof(m), frame, size);
    return steam::send_from_any_thread(to, buf.data(), static_cast<uint32_t>(buf.size()), reliable || buf.size() > 1200);
}

uint8_t game_of_peer(uint64_t id);

// ---------------------------------------------------------------- frames held for a member to be (game thread)
// A player's game can send to ours before ours holds it as a member, and our game drops what a non-member sends: a
// PTDE host runs member-joined (types 5, 23, 51, 14, 15) right behind its Welcome, long before our game has entered
// its lobby; a fellow guest's game sends once the host's kArrived relay told it of us. Those frames are held here, in
// order, until our game holds the player (a PTDE player: our game sent it session data, which it does as the member
// joins; a Remastered fellow guest under a PTDE host: a frame after sync_synthetic made it a member), for at most
// kHoldFor seconds (PTDE's crossplay.cpp holds the same way).
struct HeldFrame {
    double at;
    std::vector<uint8_t> packet;  // the DLNR packet for steam::game_frame_in
};
std::map<uint64_t, std::deque<HeldFrame>> g_held;
std::set<uint64_t> g_ptde_ready;            // PTDE players our game has sent session data to
std::map<uint64_t, uint64_t> g_synth_pump;  // a synthetic member: the pump it was made in
uint64_t g_pump = 0;                        // pump_game_frames calls
constexpr double kHoldFor = 15.0;
constexpr size_t kHoldMax = 512;

bool member_ready(uint64_t id, bool ptde) {
    if (ptde) return g_ptde_ready.count(id) && g_ptde_sub.load() != 0xFF;
    const auto it = g_synth_pump.find(id);
    return it != g_synth_pump.end() && it->second < g_pump;
}

// A Remastered player's frames and our game's members (2026-12-02, found's Remastered <-> Remastered runs). Our game's
// session takes a frame (kinds 0, 1 and 3) only from a member, the one whose Steam id (+0xC8) sent it, and drops the
// rest (0x10B8750 over the members at +0x70 .. +0x78, which 0x10B7850 pushes). Each side's member task sends its
// connect (0xC) once and waits for the answer (0x24 sets the member's +0xE8, 0x10B8380). With Steam's P2P the game
// lets a player's packets in only after it accepted their session (0x10B6CE0: only a member of its lobby), and Steam
// keeps them until then; through our channel (D1) a frame could come before our game made the player a member (its
// lobby's word on Steam's callbacks is later than the frame on our channel), and the game dropped it: a host whose
// connect was lost waited 30 s and put the guest out (the guest held at step 2), a guest whose connect was lost said
// "Failed to connect" after 12 s (its host went on after the 5 s ticket wait). So, until our game holds the player as
// a member for the first time since they came into the route, their frames wait (the held frames, kHoldFor). Once it
// has, their frames go straight in again, as before.
constexpr uintptr_t kLightMembers = 0x70, kLightMembersEnd = 0x78, kMemberSteamId = 0xC8;
uintptr_t dlnr_session();  // below
std::set<uint64_t> g_member_seen;  // Remastered players our game has held as a member since they came into the route

// 1 when our game's session holds `id` as a member, 0 when not, -1 when there is no session object this build knows.
int game_member(uint64_t id) {
    const uintptr_t light = dlnr_session();
    uintptr_t b = 0, e = 0;
    if (!light || !read_ptr(light + kLightMembers, &b) || !read_ptr(light + kLightMembersEnd, &e) || e < b ||
        (e - b) / sizeof(uintptr_t) > 256) {
        return -1;
    }
    for (uintptr_t at = b; at < e; at += sizeof(uintptr_t)) {
        uintptr_t member = 0;
        uint64_t sid = 0;
        if (read_ptr(at, &member) && member && read(member + kMemberSteamId, &sid) && sid == id) return 1;
    }
    return 0;
}

// Whether a Remastered player's frames may go into our game now (a fellow guest under a PTDE host also waits for
// sync_synthetic, 13.6).
bool remastered_frames_go(uint64_t id) {
    if (g_role == Role::Guest && id != g_host && steam::synthetic_lobby() && !member_ready(id, false)) return false;
    if (g_member_seen.count(id)) return true;
    const int held = game_member(id);
    if (held == 0) return false;
    if (held == 1) g_member_seen.insert(id);
    return true;
}

void hold_frame(uint64_t from, std::vector<uint8_t> packet) {
    auto& q = g_held[from];
    if (q.empty()) {
        LOG_INFO("[coop] %s's game sent to ours before ours holds it as a member: its frames wait (up to %.0f s)",
                 steam::persona(from).c_str(), kHoldFor);
    }
    if (q.size() >= kHoldMax) {
        if (g_route_dropped.fetch_add(1) < 20) LOG_INFO("[coop] A held frame dropped: %zu wait already", q.size());
        return;
    }
    q.push_back({now(), std::move(packet)});
}

void flush_held(uint64_t from) {
    const auto it = g_held.find(from);
    if (it == g_held.end()) return;
    LOG_INFO("[coop] %s is a member of our game's session: its %zu held frame(s) go in", steam::persona(from).c_str(),
             it->second.size());
    const uint8_t sub = g_ptde_sub.load();
    for (auto& f : it->second) {
        // A PTDE player's frame: on the sub-channel our game uses for its session data (known once it sent some).
        if (game_of_peer(from) != kGameRemastered && sub != 0xFF) f.packet[0] = static_cast<uint8_t>(sub << 3);
        steam::game_frame_in(from, f.packet.data(), static_cast<uint32_t>(f.packet.size()));
    }
    g_held.erase(it);
}

// Every frame: the held frames of players who are members now go in; those that waited too long are dropped.
void release_held() {
    const double t = now();
    for (auto it = g_held.begin(); it != g_held.end();) {
        const uint64_t id = it->first;
        const bool ptde = game_of_peer(id) != kGameRemastered;
        if (ptde ? member_ready(id, true) : remastered_frames_go(id)) {
            ++it;
            flush_held(id);
            continue;
        }
        auto& q = it->second;
        size_t old = 0;
        while (!q.empty() && t - q.front().at > kHoldFor) {
            q.pop_front();
            ++old;
        }
        if (old) {
            LOG_INFO("[coop] %zu frame(s) from %s dropped: our game did not hold it as a member within %.0f s", old,
                     steam::persona(id).c_str(), kHoldFor);
        }
        it = q.empty() ? g_held.erase(it) : std::next(it);
    }
}

// A frame for our game as a DLNR packet from `from` (kind 0 on the sub-channel our game uses for its session data).
void frame_to_game(uint64_t from, const uint8_t* frame, uint32_t size) {
    if (!frame || !size || size + 1 > kGameFrameMax) return;
    const uint8_t sub = g_ptde_sub.load();
    std::vector<uint8_t> packet(size + 1);
    packet[0] = static_cast<uint8_t>((sub == 0xFF ? 0 : sub) << 3);
    std::memcpy(packet.data() + 1, frame, size);
    if (!member_ready(from, true)) {
        hold_frame(from, std::move(packet));
        return;
    }
    flush_held(from);
    steam::game_frame_in(from, packet.data(), static_cast<uint32_t>(packet.size()));
}

// ---------------------------------------------------------------- synthetic members (D2, session-design 13)
// A PTDE player has no DLNR of Remastered's to shake hands with, so our game's session (SteamSessionLight) is told of
// them as Steam would tell it of a lobby member, and their side of the handshake is answered here:
//  * in: a LobbyChatUpdate record "entered" (0x10B6B80, the session's own callback, which only queues the record
//    under the session's lock +0x4D8) for each PTDE player of our PTC session. The session's pump (slot 35, 0x10B9F10)
//    makes the member (0x10B7850: initial 0, host flag from GetLobbyOwner of the session's lobby +0x3F0) and starts
//    its task: our game sends it 0xC (connect), then 0xD (its auth ticket), and waits for 0x24 and for the ticket
//    check of theirs, or 5 s;
//  * the fake peer: our game's control frames for a PTDE player come to route_game_frame (kinds 1 and 3) and are
//    answered on the game thread, as a Remastered game answers them: 0xC -> 0x24 (no nonce: the session has no keys,
//    D70), 0xF (leaving) -> 0x26, and for 0xD the ticket check's result is given as Steam gives it
//    (ValidateAuthTicketResponse, 0x10B6E20: OK), so the member is connected at once. Then the game posts "member
//    joined" (event 0xE) and its session manager gives the player a slot; its world sync goes to cross as kind 0;
//  * out: a LobbyChatUpdate record "left" (change 2): the member gets the error 0x8001101F00000002 and leaves (event
//    0xF, the game's member-left handler 0x50CA90 as in vanilla). The game's CloseP2PSessionWithUser is steam.cpp's
//    no-op (D1).
//  * not needed: a joiner's join-complete control 0x31, which never reaches us from a PTDE guest (its build keeps it
//    from Steam; its game sees the send succeed). It only sets the member's +0xB1 (dispatcher 0x14108B76A), which
//    the member connecting sets too (0x1410A2980, unless session +0x2C9 and the member's check 0x1410666A0 fail), and
//    whose one reader is the member list the host sends its guests (control 0xA, 0x14108DC60, when session +0x2CF).
//    The game's own frames (types 5, 23, 14) follow "member joined" (event 0xE), not it.
// A Remastered guest of a Remastered host makes the host's PTDE players its members the same way (the game's sessions
// are a full mesh): each player's Info says its game (InfoMore6.game). A PTDE host (13.6) is not joined yet.
constexpr uintptr_t kSessDlnr = 0x8;                   // SessMan: the DLNR session holder {object, lock} (PTDE +4)
constexpr uintptr_t kSteamSessionLightVt = 0x15D86F8;  // DLNRD::SteamSessionLight
constexpr uintptr_t kLightKeyA = 0x4B8, kLightKeyB = 0x4C0;
constexpr uintptr_t kLightLobby = 0x3F0;               // the session's Steam lobby (the game's own)
constexpr uintptr_t kLobbyChatUpdate = 0x10B6B80;      // (session, LobbyChatUpdate_t*): queues record kind 1
constexpr uintptr_t kAuthResponse = 0x10B6E20;         // (session, ValidateAuthTicketResponse_t*): queues record kind 4
constexpr uintptr_t kLobbyEntered = 0x10B8220;         // (session, LobbyEnter_t*): JoinLobby's call result (13.6)
constexpr uintptr_t kLightState = 0xE8;                // u32: 2 once the session is established (0x108CEF0)
constexpr uint8_t kCtlProperties = 0x04, kCtlPropertyList = 0x18;
constexpr uint8_t kCtlConnect = 0x0C, kCtlConnectAnswer = 0x24, kCtlTicket = 0x0D, kCtlLeave = 0x0F,
                  kCtlLeaveAnswer = 0x26;
// A control frame: "NXRV", the version 0x0584 (big-endian), the code (13.1).
const uint8_t kControlHead[6] = {0x4E, 0x58, 0x52, 0x56, 0x05, 0x84};

#pragma pack(push, 8)
struct LobbyChatUpdateRec {  // Steam's LobbyChatUpdate_t, as 0x10B6B80 reads it
    uint64_t lobby;
    uint64_t user;
    uint64_t making;
    uint32_t change;  // 1 entered, 2 left
};
struct AuthResponseRec {  // Steam's ValidateAuthTicketResponse_t
    uint64_t id;
    int32_t response;  // 0 k_EAuthSessionResponseOK
    uint64_t owner;
};
struct LobbyEnterRec {  // Steam's LobbyEnter_t, as 0x10B8220 copies it (+0x420 .. +0x437)
    uint64_t lobby;
    uint32_t permissions;
    uint32_t locked;
    uint32_t response;  // 1 k_EChatRoomEnterResponseSuccess
    uint32_t pad;
};
#pragma pack(pop)

// Our game's session object, 0 when none (or not the class this build knows).
uintptr_t dlnr_session() {
    const uintptr_t sess = game::sess_man();
    uintptr_t light = 0, vt = 0;
    if (!sess || !read_ptr(sess + kSessDlnr, &light) || !light || !read_ptr(light, &vt)) return 0;
    return vt == va(kSteamSessionLightVt) ? light : 0;
}

bool lobby_chat_update(uintptr_t light, uint64_t lobby, uint64_t user, uint32_t change) {
    LobbyChatUpdateRec r{lobby, user, user, change};
    __try {
        reinterpret_cast<void (*)(uintptr_t, LobbyChatUpdateRec*)>(va(kLobbyChatUpdate))(light, &r);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

bool auth_ok(uintptr_t light, uint64_t user) {
    AuthResponseRec r{user, 0, user};
    __try {
        reinterpret_cast<void (*)(uintptr_t, AuthResponseRec*)>(va(kAuthResponse))(light, &r);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

// The fake peer's answer: a control frame of `code` (and its payload) from `from`, on the kind and sub-channel the
// question came on.
void control_answer(uint64_t from, uint8_t header, uint8_t code, const std::vector<uint8_t>& payload = {}) {
    std::vector<uint8_t> packet(1 + sizeof(kControlHead) + 1 + payload.size());
    packet[0] = static_cast<uint8_t>(header & 0x3F);  // never the encrypted bit
    std::memcpy(packet.data() + 1, kControlHead, sizeof(kControlHead));
    packet[1 + sizeof(kControlHead)] = code;
    if (!payload.empty()) std::memcpy(packet.data() + 2 + sizeof(kControlHead), payload.data(), payload.size());
    steam::game_frame_in(from, packet.data(), static_cast<uint32_t>(packet.size()));
}

// A PTDE host's session properties (0x18, the answer to 4), as Remastered's Create (0x50A740) publishes them: u8 count,
// then {u32 id, u8 type 1 (u32), u8 flag, u32 value}, big-endian (13.1, 13.3): the most members, two zeros, and the
// eight slots' 10005 .. 80005. Their ids are Remastered's 0..7 (a PTDE host and its invitation have 1..8): our own
// game reads this list, and it reads only 0x80000006 / 0x80000009 / 0x8000000C (0x14108B0E0 / 0x14108B060 /
// 0x141088D00, over the list at session +0xD0); no reader of the slots' ids was found (2026-12-02).
std::vector<uint8_t> host_properties() {
    std::vector<uint8_t> out;
    auto put = [&out](uint32_t id, uint32_t value) {
        for (int k = 3; k >= 0; --k) out.push_back(static_cast<uint8_t>(id >> (8 * k)));
        out.push_back(1);
        out.push_back(0);
        for (int k = 3; k >= 0; --k) out.push_back(static_cast<uint8_t>(value >> (8 * k)));
    };
    int32_t most = 0;
    const uintptr_t sm = game::sess_man();
    if (!sm || !read(sm + game::kSessMaxMembers, &most)) most = 6;
    out.push_back(11);
    put(0x80000001u, static_cast<uint32_t>(most > 0 ? most : 6));
    put(0x80000002u, 0);
    put(0x80000006u, 0);
    for (uint32_t i = 0; i < 8; ++i) put(i, (i + 1) * 10000 + 5);
    return out;
}

void answer_control(const ControlOut& c) {
    const uintptr_t light = dlnr_session();
    if (c.frame.size() < sizeof(kControlHead) + 1 || std::memcmp(c.frame.data(), kControlHead, sizeof(kControlHead))) {
        static int told = 0;
        if (++told <= 10) {
            LOG_INFO("[coop] A control frame of the game's for a PTDE player is not one this build knows (%u bytes): "
                     "dropped", static_cast<unsigned>(c.frame.size()));
        }
        return;
    }
    const uint8_t code = c.frame[sizeof(kControlHead)];
    switch (code) {
        case kCtlConnect:
            control_answer(c.to, c.header, kCtlConnectAnswer);
            break;
        case kCtlTicket:
            if (!light || !auth_ok(light, c.to)) {
                LOG_ERROR("[coop] Could not give the game the ticket check of PTDE player %016llX (the member goes on "
                          "after the game's own 5 s)", static_cast<unsigned long long>(c.to));
            }
            break;
        case kCtlLeave:
            control_answer(c.to, c.header, kCtlLeaveAnswer);
            break;
        case kCtlProperties:  // to a PTDE host (13.6): its session's properties
            control_answer(c.to, c.header, kCtlPropertyList, host_properties());
            LOG_INFO("[coop] Gave our game the PTDE host's session properties");
            break;
        default: {
            static uint32_t told[8] = {};  // one line per code
            if (!(told[code >> 5] & (1u << (code & 31)))) {
                told[code >> 5] |= 1u << (code & 31);
                LOG_INFO("[coop] The game sent control code 0x%02X to a PTDE player: no answer (a Remastered game's "
                         "is not needed for a PTDE member)", code);
            }
            break;
        }
    }
}

// Fellow guests whose games joined our host's world (a guest): the host's kArrived relay named them, or their game
// sent ours a frame. Only they become members of our game's session (a player still knocking at our host's lobby, or
// refused, never does: PTDE's crossplay.cpp keeps the same rule, and the relay breaks any wait).
std::set<uint64_t> g_joined;

// The PTDE players our game's session holds as synthetic members, for the session object and lobby they were made in.
std::set<uint64_t> g_synth;
uintptr_t g_synth_light = 0;
uint64_t g_synth_lobby = 0;

// Every frame: the session's members follow the route's PTDE players.
void sync_synthetic(const std::map<uint64_t, uint8_t>& route) {
    const uintptr_t light = dlnr_session();
    const int state = game::session_state();
    uint64_t lobby = 0;
    const bool ready = light && (state == 3 || state == 4 || state == 6) && read(light + kLightLobby, &lobby) && lobby;
    if (!ready || light != g_synth_light || lobby != g_synth_lobby) {
        if (!g_synth.empty()) {
            LOG_INFO("[coop] The game's session ended or changed: its %d PTDE member(s) went with it",
                     static_cast<int>(g_synth.size()));
        }
        g_synth.clear();
        g_synth_pump.clear();
        g_ptde_ready.clear();
        g_synth_light = ready ? light : 0;
        g_synth_lobby = ready ? lobby : 0;
        if (!ready) return;
    }
    // A guest of a PTDE host (13.6): no Steam lobby tells our game of anyone, so every player of the route is made a
    // member, once the join (whose roster made the members of that moment, steam.cpp) is through.
    const bool synth = lobby == steam::synthetic_lobby();
    uint32_t light_state = 0;
    if (synth && (!read32(light + kLightState, &light_state) || light_state != 2)) return;
    for (auto it = g_synth.begin(); it != g_synth.end();) {
        const auto r = route.find(*it);
        if (r != route.end() && (synth || r->second != kGameRemastered)) {
            ++it;
            continue;
        }
        lobby_chat_update(light, lobby, *it, 2);
        LOG_INFO("[coop] %s left our game's session (synthetic member)", steam::persona(*it).c_str());
        g_synth_pump.erase(*it);
        g_ptde_ready.erase(*it);
        it = g_synth.erase(it);
    }
    for (const auto& [id, game] : route) {
        if ((!synth && game == kGameRemastered) || g_synth.count(id)) continue;
        if (!lobby_chat_update(light, lobby, id, 1)) {
            static int told = 0;
            if (++told <= 10) LOG_ERROR("[coop] Could not tell the game's session of player %016llX", id);
            continue;
        }
        g_synth.insert(id);
        g_synth_pump[id] = g_pump;
        LOG_INFO("[coop] %s (%s) is a member of our game's session now (synthetic, lobby %016llX)",
                 steam::persona(id).c_str(), game == kGameRemastered ? "Remastered" : "Prepare to Die Edition",
                 static_cast<unsigned long long>(lobby));
    }
}

// A guest of a PTDE host (13.6): Steam's matchmaking answers for the host's game lobby from steam.cpp (its members:
// the host, the players of the host's PTC lobby, us), and the game's JoinLobby is answered here with the LobbyEnter
// result Steam would have given (0x10B8220, which takes the session's lock itself), on the frame after it asked.
bool g_lobby_enter_due = false;

bool lobby_entered(uintptr_t light, uint64_t lobby) {
    LobbyEnterRec r{lobby, 0, 0, 1, 0};
    __try {
        reinterpret_cast<void (*)(uintptr_t, LobbyEnterRec*, bool)>(va(kLobbyEntered))(light, &r, false);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

void synthetic_join_tick(const std::map<uint64_t, uint8_t>& route) {
    const uint64_t lobby = steam::synthetic_lobby();
    if (!lobby) {
        g_lobby_enter_due = false;
        return;
    }
    const auto host = g_peer_game.find(g_host);
    if (g_role != Role::Guest || !g_host || host == g_peer_game.end() || host->second == kGameRemastered) {
        steam::set_synthetic_lobby(0, 0);
        g_lobby_enter_due = false;
        LOG_INFO("[coop] The PTDE host's game lobby is ours no more");
        return;
    }
    std::vector<uint64_t> members{g_host};
    for (const auto& [id, game] : route) {
        if (id != g_host) members.push_back(id);
    }
    members.push_back(steam::self());
    steam::set_synthetic_members(members);
    if (steam::take_synthetic_join()) g_lobby_enter_due = true;
    if (!g_lobby_enter_due) return;
    const uintptr_t light = dlnr_session();
    uint64_t joining = 0;
    if (!light || !read(light + kLightLobby, &joining) || joining != lobby) return;  // not yet: the next frame
    if (!lobby_entered(light, lobby)) LOG_ERROR("[coop] Could not give the game the PTDE host's lobby entry");
    g_lobby_enter_due = false;
    LOG_INFO("[coop] Our game entered the PTDE host's game lobby %016llx with %d member(s)",
             static_cast<unsigned long long>(lobby), static_cast<int>(members.size()));
}

// D70: once per game session, whether it encrypts its frames: SteamSessionLight's keys (+0x4B8 / +0x4C0, set by
// 0x10B6ED0) at the moment it first has another member. Without keys the frames for PTDE players are plaintext at the
// tunnel; with them cross-play needs the pre-encryption send (0x10BD6D0) for PTDE players.
void log_session_keys() {
    static uintptr_t told = 0;
    const uintptr_t light = dlnr_session();
    uintptr_t a = 0, b = 0;
    if (!light || light == told || game::member_count() < 2) return;
    told = light;
    read_ptr(light + kLightKeyA, &a);
    read_ptr(light + kLightKeyB, &b);
    LOG_INFO("[coop] The game's session %s its frames (keys %s)", a && b ? "encrypts" : "does not encrypt",
             a && b ? "set" : "not set");
}

// ---------------------------------------------------------------- the online extras (D4, online-extras-design.md)
// Remastered hands four of its network databases' items to FromSoftware's server to relay (the multiplayer events,
// bonfire kindling, resonance rings, vagrants): each sender (0x7AB620 events, 0x7A3440 bonfires, 0x7B0CE0 resonance,
// 0x7AC740 / 0x7ACC30 vagrants) builds a request { u32 a, u32 kind, vector<u8> [kind][2][payload][CRC32] } and queues
// it with 0x0FF550([[0x1C8B038] + 0x58], &req), then kicks the send (0x7F82F0). The server is cut off (D50), so the
// queue's one entry point is detoured: a request of kind 0..3 is taken by Prepare to Co-op and never queued. The items
// go to the games we are linked with (linked_nodes) as NetExtra, in PTDE's layout where PTDE has the database (D2):
//  * events (kind 0, payload the u32 id): to every linked game, passed on twice (hops 2); a PTDE player gets
//    bells::canonical_id's id, a Remastered one ours (D30);
//  * vagrants (kind 3, payload Remastered's 0x24 bytes): to one linked game (hops 0), as PTDE's 32 bytes
//    (vagrants::to_ptde); with no linked game it waits (at most kVagrantsHeld) for one;
//  * bonfire kindling (1) and resonance rings (2): their payload layouts are not compared with PTDE's yet, so they go
//    to Remastered games only, as the relay's own bytes (kind | kExtraRaw).
// What comes in goes to the log first (netlog::extra, which also rings the bells); then a vagrant to the game's list
// (vagrants::received), a raw bonfire or resonance item to its database's push handler as the server's push does
// (0x7F96D0: handler(db, &{0, vector}) with the db at [0x1C8A9A0] + 0xB68 / 0xB88).
// The pull databases (pulldb.cpp; online-extras-design.md section 3), whose items the game asked the server for:
//  * messages: our own (the game's list of those we wrote, pulldb::own_messages, read once a second) go to every
//    linked game, PTDE's layout with our Steam id as the author (pullitems.h), passed on twice (hops 2), and to each
//    game linked later; a linked game's message, checked (pullitems::message_ok: its author is its origin), is kept
//    for the game's next list (pulldb::message_received, pulldb::tick) and passed on as an event is. The list of our
//    own messages' ids (pullitems::kOwnListKind) goes too, when it changes and every 120 s while a character is
//    loaded (send_own_list); a linked game's list ends our keeping of its messages it no longer names
//    (pulldb::messages_listed), as the server's list rounds left out an erased one, and is passed on.
//  * bloodstains: our own (the game's own list holds the last, pulldb::own_stain, read once a second) go as messages
//    do, with the replay in PTDE's form (pullitems.h); a linked game's, checked whole (pullitems::stain_ok), is kept
//    for the game's next list (pulldb::stain_received) and passed on.
//  * wandering ghosts: our newest (the game adds one every 25 s, pulldb::own_ghost) goes as a bloodstain does; a
//    linked game's, checked whole (pullitems::ghost_ok), goes into the game's list at once when it has no area (a
//    ghost lasts 40 s), else at the game's ghost list round while we stand in its area (pulldb::ghost_received), and
//    is passed on.
//  * curse statues: ours (pulldb::own_statues) go as our messages do; a linked game's, checked (pullitems::statue_ok),
//    is kept for the game's list rounds (pulldb::statue_received) and passed on.
constexpr uintptr_t kRelayQueue = 0x0FF550;   // (queue, request*)
constexpr uintptr_t kNetMgrVar = 0x1C8B038;   // its +0x58 is the relay queue
constexpr uintptr_t kNetDbsVar = 0x1C8A9A0;   // the network databases' owner
constexpr uintptr_t kBonfirePush = 0x7A4C30, kResonancePush = 0x7B1540;
constexpr uintptr_t kBonfireDb = 0xB68, kResonanceDb = 0xB88;
static const uint8_t kRelayQueueCode[15] = {0x40, 0x57, 0x48, 0x83, 0xEC, 0x30, 0x48, 0xC7,
                                            0x44, 0x24, 0x20, 0xFE, 0xFF, 0xFF, 0xFF};
constexpr uint8_t kRelayEvent = 0, kRelayBonfire = 1, kRelayResonance = 2, kRelayVagrant = 3;
constexpr uint8_t kPtdeKindEvent = 0, kPtdeKindVagrant = 2;  // FrpgNetDbPacket +4 on PTDE
constexpr uint8_t kExtraRaw = 0x80;  // NetExtraMsg.kind: Remastered's relay bytes, not PTDE's layout
constexpr size_t kVagrantsHeld = 16;

struct RelayRequest {
    uint32_t a;
    uint32_t kind;
    uint8_t* begin;
    uint8_t* end;
    uint8_t* cap;
};
struct RelayVector {  // a push entry as 0x7F96D0 hands it: { object, vector<u8> }
    void* obj;
    const uint8_t* begin;
    const uint8_t* end;
    const uint8_t* cap;
};

using RelayQueueFn = void (*)(uintptr_t, RelayRequest*);
RelayQueueFn g_relay_queue_orig = nullptr;
SRWLOCK g_extra_lock = SRWLOCK_INIT;
std::vector<std::vector<uint8_t>> g_relay_out;  // under g_extra_lock: our game's relay bytes, for the game thread
std::deque<std::vector<uint8_t>> g_vagrants_held;  // game thread: vagrants (PTDE layout) waiting for a linked game
// The first seq of this run: the seconds since 2026-01-01 times 16, so a game's seqs keep rising across its restarts
// (while it makes fewer than 16 items a second on average). Up to 2026-12-03 they began at 1 in every run, and a
// restarted game's first items had the (origin, seq) of items the other games had seen from its last run: their
// extra_seen took them for copies and dropped them.
uint32_t first_extra_seq() {
    const long long s = static_cast<long long>(std::time(nullptr)) - 1767225600LL;  // 2026-01-01 00:00 UTC
    return s > 0 ? static_cast<uint32_t>(s) * 16u : 0u;
}
uint32_t g_extra_seq = first_extra_seq();
std::set<std::pair<uint64_t, uint32_t>> g_extra_seen;  // (origin, seq) of the last kExtraSeen items
std::deque<std::pair<uint64_t, uint32_t>> g_extra_order;
constexpr size_t kExtraSeen = 1024;
size_t g_vagrant_next = 0;  // round robin over the linked games

void hk_relay_queue(uintptr_t queue, RelayRequest* req) {
    uintptr_t mgr = 0, ours = 0;
    const bool relay = read_ptr(va(kNetMgrVar), &mgr) && mgr && read_ptr(mgr + 0x58, &ours) && queue == ours;
    if (!relay || !req || req->kind > kRelayVagrant || !req->begin || req->end <= req->begin ||
        req->end - req->begin > kNetExtraMax) {
        g_relay_queue_orig(queue, req);
        return;
    }
    AcquireSRWLockExclusive(&g_extra_lock);
    if (g_relay_out.size() < 64) g_relay_out.emplace_back(req->begin, req->end);
    ReleaseSRWLockExclusive(&g_extra_lock);
}

bool install_extras() {
    pulldb::install();
    void* orig =
        detour(kRelayQueue, kRelayQueueCode, sizeof(kRelayQueueCode), reinterpret_cast<void*>(&hk_relay_queue));
    if (!orig) {
        LOG_ERROR("[coop] Online extras: the game's relay queue (0x%llX) does not match this build (%s); events, "
                  "vagrants, bonfires and resonance rings stay in this game",
                  static_cast<unsigned long long>(kRelayQueue), last_error());
        return false;
    }
    g_relay_queue_orig = reinterpret_cast<RelayQueueFn>(orig);
    LOG_INFO("[coop] Online extras: the game's relayed items (multiplayer events, vagrants, bonfire kindling, "
             "resonance rings) go to the Prepare to Co-op games we are linked with");
    return true;
}

// One NetExtra for `to`.
void send_extra(uint64_t to, uint8_t db, uint8_t kind, uint64_t origin, uint8_t game, uint32_t seq, uint8_t hops,
                const uint8_t* data, size_t size) {
    std::vector<uint8_t> buf(sizeof(NetExtraMsg) + size);
    NetExtraMsg m{};
    fill_header(&m, static_cast<MsgType>(kNetExtra));
    m.db = db;
    m.kind = kind;
    m.size = static_cast<uint16_t>(size);
    m.origin = origin;
    m.seq = seq;
    m.hops = hops;
    m.game = game;
    std::memcpy(buf.data(), &m, sizeof(m));
    if (size) std::memcpy(buf.data() + sizeof(m), data, size);
    steam::send(to, buf.data(), static_cast<uint32_t>(buf.size()), true);
}

// ---------------------------------------------------------------- linked nodes (D31)
// PTDE's games each link with a few others (its node network's neighbours) and pass the online extras along those
// links. Remastered's stand-in: our session's players, plus up to kLinksOut other Prepare to Co-op games found by our
// own lobby search (any edition whose build takes links: its lobby has kLobbyKeyLinks; hosts, and from 2.9.0 games
// alone with an extras-only lobby), re-chosen every kLinkPick seconds as PTDE's neighbours are. Our choice is
// published in our lobby (kLobbyKeyLinks): our world's while we host, else our extras-only lobby (extras_lobby_tick),
// so a game alone with its world closed gets the others' extras too. A link is mutual: a game accepts the P2P session
// of the games it chose and of those whose lobby names it (at most kLinksIn), and takes only NetExtra from them.
constexpr double kLinkPick = 60.0;
constexpr size_t kLinksOut = 3, kLinksIn = 8;
SRWLOCK g_link_lock = SRWLOCK_INIT;
std::vector<uint64_t> g_links_out;             // under g_link_lock: the hosts we chose
std::set<uint64_t> g_links_in;                 // under g_link_lock: the hosts that chose us (accepted)
std::map<uint64_t, std::string> g_link_names;  // under g_link_lock: owner -> its lobby's links, last search
std::map<uint64_t, uint8_t> g_link_game;       // under g_link_lock: owner -> its Game (its lobby's edition)
double g_link_picked = -1e9;
int g_link_gen = 0;
// The runs of our links: a game's run is new (a number not given before) each time it comes into our links
// (note_link_runs: linked_nodes) and each time a link search finds its lobby other than the one before (pick_links:
// its game restarted, or its world's lobby opened or closed). Our own items go to a game again in each new run
// (own_due): a game that restarted has none of them, and one that was out of our links dropped those that came while
// it did not know the link (on_extra). A game that has an item drops the copy (extra_seen). Up to 2026-12-04 each
// item went to a game once for good (xplay22i: the 6700k's and Warpage's PTDE games sent theirs once; this game,
// restarted at 04:04, got none of what they had sent before; PTDE's twin).
std::map<uint64_t, uint32_t> g_link_runs;     // under g_link_lock: by game
std::map<uint64_t, uint64_t> g_link_lobbies;  // under g_link_lock: owner -> its lobby, last search
uint32_t g_link_run_next = 0;                 // under g_link_lock

uint32_t link_run(uint64_t peer) {
    AcquireSRWLockShared(&g_link_lock);
    const auto it = g_link_runs.find(peer);
    const uint32_t run = it == g_link_runs.end() ? 0 : it->second;
    ReleaseSRWLockShared(&g_link_lock);
    return run;
}

// Game thread, every frame (before our items go: carry_messages and the others): a game new in our links begins a run.
void note_link_runs() {
    static std::set<uint64_t> before;
    const std::vector<uint64_t> links = linked_nodes();
    std::set<uint64_t> linked(links.begin(), links.end());
    AcquireSRWLockExclusive(&g_link_lock);
    for (uint64_t id : linked) {
        if (!before.count(id)) g_link_runs[id] = ++g_link_run_next;
    }
    if (g_link_runs.size() > 256) {
        for (auto it = g_link_runs.begin(); it != g_link_runs.end();) {
            it = linked.count(it->first) ? std::next(it) : g_link_runs.erase(it);
        }
    }
    ReleaseSRWLockExclusive(&g_link_lock);
    before = std::move(linked);
}

bool in_route(uint64_t id) {
    AcquireSRWLockShared(&g_route_lock);
    const bool ok = g_route.count(id) > 0;
    ReleaseSRWLockShared(&g_route_lock);
    return ok;
}

bool lobby_member(uint64_t id) {
    if (!g_lobby) return false;
    const std::vector<uint64_t> members = steam::lobby_members(g_lobby);
    return std::find(members.begin(), members.end(), id) != members.end();
}

bool names_us(const std::string& links) {
    const std::string me = std::to_string(steam::self());
    size_t at = 0;
    while (at <= links.size()) {
        const size_t end = std::min(links.find(',', at), links.size());
        if (links.compare(at, end - at, me) == 0) return true;
        at = end + 1;
    }
    return false;
}

// Any thread (Steam's session request): a link's session is let in.
bool link_accepts(uint64_t peer) {
    AcquireSRWLockExclusive(&g_link_lock);
    bool ok = std::find(g_links_out.begin(), g_links_out.end(), peer) != g_links_out.end() || g_links_in.count(peer);
    if (!ok) {
        const auto it = g_link_names.find(peer);
        if (it != g_link_names.end() && g_links_in.size() < kLinksIn && names_us(it->second)) {
            g_links_in.insert(peer);
            ok = true;
        }
    }
    ReleaseSRWLockExclusive(&g_link_lock);
    return ok;
}

bool is_link(uint64_t peer) {
    AcquireSRWLockShared(&g_link_lock);
    const bool ok =
        std::find(g_links_out.begin(), g_links_out.end(), peer) != g_links_out.end() || g_links_in.count(peer);
    ReleaseSRWLockShared(&g_link_lock);
    return ok;
}

void publish_links();  // below

// Steam lost the session (its P2P failure). One we chose leaves our lobby's links at once: up to 2026-12-04 our lobby
// named it until our next pick, so its game took our link as known (knows_us) while we dropped what it sent (PTDE's
// twin; xplay22a: the 6700k's link with this game failed at 02:51:55 and its lobby still named this game, whose items
// of 02:52:02, dropped there, never went again).
void drop_link(uint64_t peer) {
    AcquireSRWLockExclusive(&g_link_lock);
    const auto it = std::find(g_links_out.begin(), g_links_out.end(), peer);
    const bool out = it != g_links_out.end();
    if (out) g_links_out.erase(it);
    const bool in = g_links_in.erase(peer) > 0;
    ReleaseSRWLockExclusive(&g_link_lock);
    if (out || in) LOG_INFO("[coop] Online extras: the link with %s is gone", steam::persona(peer).c_str());
    if (out) publish_links();
}

// 2.9.0, the extras-only lobby (kLobbyKeyExtras): alone in our own world with it closed, our links live in a lobby of
// their own, with the link keys, our edition and our version, never "ptdesc" nor "ptdesc_key", so no join, invasion,
// covenant, group or node search finds it as a world. It links as our world's lobby does (pick_links). It gives way
// to our world's lobby when the world opens, and goes when we join or invade another world (from the game session's
// join on: a search, or a world that turns us down, keeps it) and once we have had no character for kAwayHide s (the
// title screen), as a host's lobby is hidden then.
// The PTDE build's twin (its session.cpp) keeps one only with CrossPlay on; ours links with both editions.
constexpr int kExtrasRoom = 2;  // its owner and a free place (Steam's lobby search may leave a full lobby out)
uint64_t g_extras_lobby = 0;
bool g_extras_making = false;
double g_extras_retry = 0;
// Since when we have had no character, 0 while we have one; -1: none since the game started (the title screen). Up to
// 2026-12-04 a lobby was made at the start-up title screen and closed kAwayHide s later, which ended the links it had
// just made (xplay22i: 04:04:57 to 04:05:07).
double g_extras_away = -1;

// Why we keep no extras-only lobby now; nullptr: we keep one.
const char* extras_off() {
    if (g_role == Role::Host) return "our world's lobby carries our links";
    if (g_role == Role::Guest && g_step != Step::Searching && g_step != Step::LobbyJoin && g_step != Step::Hello) {
        return "we go into another world";
    }
    if (!game::own_world()) return "we are in another world";
    if (g_extras_away < 0 || (g_extras_away > 0 && now() - g_extras_away >= kAwayHide)) {
        return "no character: the title screen";
    }
    if (!steam::online()) return "Steam is offline";
    return nullptr;
}

// Game thread, every frame (once a second): the extras-only lobby is made, kept and left.
void extras_lobby_tick() {
    static double last = 0;
    static double checked = 0;
    static int misses = 0;
    if (now() - last < 1.0) return;
    last = now();
    if (game::in_game()) {
        g_extras_away = 0;
    } else if (g_extras_away == 0) {
        g_extras_away = now();
    }
    if (const char* why = extras_off()) {
        misses = 0;
        if (!g_extras_lobby) return;
        steam::leave_lobby(g_extras_lobby);
        g_extras_lobby = 0;
        LOG_INFO("[coop] Online extras: our extras-only lobby is closed (%s)", why);
        return;
    }
    if (g_extras_lobby) {
        // Out of it twice in a row (a network change; Steam deletes a lobby its last member left): made again.
        if (now() - checked < kLobbyCheck) return;
        checked = now();
        misses = steam::in_lobby(g_extras_lobby) ? 0 : misses + 1;
        if (misses < 2) return;
        misses = 0;
        steam::leave_lobby(g_extras_lobby);
        g_extras_lobby = 0;
        LOG_INFO("[coop] Online extras: we are no longer in our extras-only lobby; a new one is made");
    }
    if (g_extras_making || now() < g_extras_retry) return;
    g_extras_making = true;
    steam::create_lobby(kExtrasRoom, [](bool ok, uint64_t lobby) {
        g_extras_making = false;
        if (!ok) {
            g_extras_retry = now() + kLinkPick;
            return;
        }
        if (extras_off()) {  // things changed while it was made
            steam::leave_lobby(lobby);
            return;
        }
        // Each key's SetLobbyData result, logged once for the lobby: a key Steam did not take leaves the lobby out of
        // the searches that filter on it (xplay21b: a PTDE extras-only lobby no search returned for 15 minutes).
        std::string refused;
        const auto put = [lobby, &refused](const char* key, const std::string& value) {
            if (steam::set_lobby_data(lobby, key, value.c_str())) return;
            refused += (refused.empty() ? "" : ", ") + std::string(key);
        };
        put(kLobbyKeyExtras, "1");
        // Our Steam id, as our world's lobby carries it: Steam tells a lobby's owner only to its members, so the link
        // searches know whose lobby it is by this.
        put("ptdesc_host", std::to_string(steam::self()));
        put("ptdesc_proto", std::to_string(g_protocol));
        put("ptdesc_mod", g_version);
        put(kLobbyKeyEdition, kEditionRemastered);
        put(kLobbyKeyCrossProtocol, std::to_string(kProtocolCrossPlay));
        steam::set_lobby_joinable(lobby, true);
        g_extras_lobby = lobby;
        const std::string keys = refused.empty() ? std::string("Steam took its 6 keys") : "Steam refused " + refused;
        LOG_INFO("[coop] Online extras: alone with our world closed, our links go into an extras-only lobby (%016llx; "
                 "%s)", static_cast<unsigned long long>(lobby), keys.c_str());
    });
}

// The lobby that carries our links: our world's while we host, else our extras-only lobby; 0 none.
uint64_t link_lobby() { return hosting() ? g_lobby : g_extras_lobby; }

void publish_links() {
    std::string text;
    AcquireSRWLockShared(&g_link_lock);
    for (uint64_t id : g_links_out) text += (text.empty() ? "" : ",") + std::to_string(id);
    ReleaseSRWLockShared(&g_link_lock);
    // "0": takes links, chose none
    const uint64_t lobby = link_lobby();
    const bool ok = steam::set_lobby_data(lobby, kLobbyKeyLinks, text.empty() ? "0" : text.c_str());
    // Its result, logged once for each lobby, and once more if Steam refuses it there later.
    static uint64_t logged = 0, refused = 0;
    if (lobby && (lobby != logged || (!ok && lobby != refused))) {
        logged = lobby;
        if (!ok) refused = lobby;
        LOG_INFO("[coop] Online extras: %s = \"%s\" %s in our lobby %016llx", kLobbyKeyLinks,
                 text.empty() ? "0" : text.c_str(), ok ? "is set" : "was refused by Steam",
                 static_cast<unsigned long long>(lobby));
    }
}

// A game we do not know as linked asked for a session, or sent an online extra (game thread). It may have chosen ours
// after our last link search, up to kLinkPick s before, and Steam gives its sends up about 15 s after its first
// request unless we accept it (xplay22a: the 6700k chose this game at 02:51:39 and its "P2P with ... failed (4)" came
// at 02:51:55; PTDE's twin). So our links are looked for again soon (pick_links), kLinkLookGap s after the last
// search at the soonest, while such a game is within kLinkLookFor s of its first request since it was quiet for
// kLinkPick s (a stranger's game, of other players of app 480, can ask every 20 s for hours), and its waiting request
// is accepted once a search finds its lobby naming ours (steam::accept_waiting, link_accepts).
constexpr double kLinkLookGap = 4.0, kLinkLookFor = 12.0;
struct LinkAsker {
    double first = 0, last = -1e9;
};
std::map<uint64_t, LinkAsker> g_link_askers;  // game thread
bool g_link_look = false;                     // game thread

void link_look(uint64_t peer) {
    if (!link_lobby()) return;
    LinkAsker& a = g_link_askers[peer];
    if (now() - a.last >= kLinkPick) a.first = now();
    a.last = now();
    if (now() - a.first < kLinkLookFor) g_link_look = true;
    if (g_link_askers.size() > 256) {
        for (auto it = g_link_askers.begin(); it != g_link_askers.end();) {
            it = now() - it->second.last >= kLinkPick ? g_link_askers.erase(it) : std::next(it);
        }
    }
}

// Game thread, every frame: while a lobby of ours carries links, our links are chosen again every kLinkPick seconds,
// and at once in a new lobby (our world opens: the links go on in its lobby). While a lobby of ours is on its way
// (our world's, or the extras-only one we keep) the links wait for it.
void pick_links() {
    static uint64_t picked_for = 0;
    const uint64_t lobby = link_lobby();
    if (!lobby && ((g_role == Role::Host && g_step == Step::HostLobby) || !extras_off())) return;
    if (!lobby) {
        AcquireSRWLockExclusive(&g_link_lock);
        const bool had = !g_links_out.empty() || !g_links_in.empty();
        g_links_out.clear();
        g_links_in.clear();
        g_link_names.clear();
        g_link_game.clear();
        ReleaseSRWLockExclusive(&g_link_lock);
        if (had) LOG_INFO("[coop] Online extras: our links with other worlds end (no lobby of ours carries them)");
        g_link_picked = -1e9;
        picked_for = 0;
        return;
    }
    if (lobby != picked_for) {
        picked_for = lobby;
        g_link_picked = -1e9;
    }
    const bool look = g_link_look && now() - g_link_picked >= kLinkLookGap;  // link_look
    if (now() - g_link_picked < kLinkPick && !look) return;
    g_link_look = false;
    if (g_link_picked < 0) publish_links();  // our lobby says it takes links from the start
    g_link_picked = now();
    const int gen = ++g_link_gen;
    // Every lobby of protocol 10 (steam.cpp's filter; Remastered only with CrossPlay off): hosts' and extras-only ones.
    steam::find_lobbies({}, 50, [gen](std::vector<uint64_t> found) {
        if (gen != g_link_gen || !link_lobby()) return;
        const uint64_t me = steam::self();
        std::map<uint64_t, std::string> names;
        std::map<uint64_t, uint64_t> lobbies;
        std::map<uint64_t, uint8_t> games;
        std::vector<uint64_t> candidates;
        for (uint64_t l : found) {
            // Whose lobby by its "ptdesc_host" (a world's and an extras-only one carry it): Steam gives a lobby's
            // owner only to its members, and 0 for the lobbies a search finds.
            const uint64_t owner = lobby_host(l);
            if (l == link_lobby() || !owner || owner == me || !same_version(lobby_version(l))) continue;
            const std::string links = steam::lobby_data(l, kLobbyKeyLinks);
            if (links.empty()) continue;  // a build that takes no links (a PTDE one: no carrier for them, D77)
            names[owner] = links;
            lobbies[owner] = l;
            const bool ptde = steam::lobby_data(l, kLobbyKeyEdition) == kEditionPtde;
            games[owner] = static_cast<uint8_t>(ptde ? kGamePtde : kGameRemastered);
            if (!in_route(owner)) candidates.push_back(owner);
        }
        static std::mt19937_64 rng(static_cast<uint64_t>(GetTickCount64()) ^ me);
        std::shuffle(candidates.begin(), candidates.end(), rng);
        AcquireSRWLockExclusive(&g_link_lock);
        // The hosts we chose that are still there stay; the rest of our places go to others found.
        std::vector<uint64_t> out;
        for (uint64_t id : g_links_out) {
            if (names.count(id) && std::find(candidates.begin(), candidates.end(), id) != candidates.end()) {
                out.push_back(id);
            }
        }
        for (uint64_t id : candidates) {
            if (out.size() >= kLinksOut) break;
            if (std::find(out.begin(), out.end(), id) == out.end()) out.push_back(id);
        }
        const bool changed = out != g_links_out;
        g_links_out = out;
        // Those that chose us stay linked while their lobby still names us.
        for (auto it = g_links_in.begin(); it != g_links_in.end();) {
            const auto n = names.find(*it);
            it = n != names.end() && names_us(n->second) ? std::next(it) : g_links_in.erase(it);
        }
        g_link_names = std::move(names);
        g_link_game = std::move(games);
        for (const auto& [owner, l] : lobbies) {  // a new lobby: a new run (g_link_runs)
            const auto was = g_link_lobbies.find(owner);
            if (was != g_link_lobbies.end() && was->second != l && g_link_runs.count(owner)) {
                g_link_runs[owner] = ++g_link_run_next;
            }
        }
        g_link_lobbies = std::move(lobbies);
        const size_t in = g_links_in.size();
        ReleaseSRWLockExclusive(&g_link_lock);
        if (changed) {
            publish_links();
            LOG_INFO("[coop] Online extras: linked with %zu other world(s) we chose, %zu that chose us (%zu found)",
                     out.size(), in, found.size());
        }
        steam::accept_waiting();  // a game whose lobby names ours now (link_look)
    });
}

uint8_t game_of_peer(uint64_t id) {
    const auto it = g_peer_game.find(id);
    if (it != g_peer_game.end()) return it->second;
    AcquireSRWLockShared(&g_link_lock);
    const auto l = g_link_game.find(id);
    const uint8_t game = l == g_link_game.end() ? static_cast<uint8_t>(kGameRemastered) : l->second;
    ReleaseSRWLockShared(&g_link_lock);
    return game;
}

bool extra_seen(uint64_t origin, uint32_t seq) {
    if (!g_extra_seen.insert({origin, seq}).second) return true;
    g_extra_order.push_back({origin, seq});
    if (g_extra_order.size() > kExtraSeen) {
        g_extra_seen.erase(g_extra_order.front());
        g_extra_order.pop_front();
    }
    return false;
}

// An event to every linked game but `except`. Its id is PTDE's numbering (bells::canonical_id, taken where it was
// rung: only the ringer's game knows which bell its 10010 was; bells::received takes either). A PTDE game's own event
// already went over PTDE's node network: it goes to Remastered games only (D77).
void spread_event(int32_t id, uint64_t origin, uint8_t game, uint32_t seq, uint8_t hops, uint64_t except) {
    for (uint64_t to : linked_nodes()) {
        if (to == except || to == origin) continue;
        if (game != kGameRemastered && game_of_peer(to) != kGameRemastered) continue;
        send_extra(to, kDbEventMeddle, kPtdeKindEvent, origin, game, seq, hops, reinterpret_cast<const uint8_t*>(&id),
                   4);
    }
}

// A pull database's item (PTDE's layout) to every linked game but `except`; a PTDE game's own item already went over
// PTDE's node network to the PTDE games: to Remastered games only (D77).
void spread_item(uint8_t db, uint8_t kind, const uint8_t* data, size_t size, uint64_t origin, uint8_t game,
                 uint32_t seq, uint8_t hops, uint64_t except) {
    for (uint64_t to : linked_nodes()) {
        if (to == except || to == origin) continue;
        if (game != kGameRemastered && game_of_peer(to) != kGameRemastered) continue;
        send_extra(to, db, kind, origin, game, seq, hops, data, size);
    }
}

void spread_raw(uint8_t db, uint8_t relay_kind, const std::vector<uint8_t>& bytes, uint64_t origin, uint32_t seq,
                uint8_t hops, uint64_t except) {
    for (uint64_t to : linked_nodes()) {
        if (to == except || to == origin || game_of_peer(to) != kGameRemastered) continue;
        send_extra(to, db, static_cast<uint8_t>(relay_kind | kExtraRaw), origin, kGameRemastered, seq, hops,
                   bytes.data(), bytes.size());
    }
}

// Game thread: our game's captured items out, and the held vagrants to a linked game once there is one.
void carry_extras() {
    std::vector<std::vector<uint8_t>> out;
    AcquireSRWLockExclusive(&g_extra_lock);
    out.swap(g_relay_out);
    ReleaseSRWLockExclusive(&g_extra_lock);
    const uint64_t me = steam::self();
    for (const auto& bytes : out) {
        // [kind][2][payload][CRC32]
        if (bytes.size() < 6) continue;
        const uint8_t kind = bytes[0];
        const uint8_t* payload = bytes.data() + 2;
        const size_t size = bytes.size() - 6;
        const uint32_t seq = ++g_extra_seq;
        if (kind == kRelayEvent && size >= 4) {
            int32_t id = 0;
            std::memcpy(&id, payload, 4);
            netlog::extra(true, kDbEventMeddle, kPtdeKindEvent, reinterpret_cast<const uint8_t*>(&id), 4, 0);
            spread_event(bells::canonical_id(id), me, kGameRemastered, seq, 2, 0);
        } else if (kind == kRelayVagrant && size >= vagrants::kDataSize) {
            std::vector<uint8_t> ptde(vagrants::kPtdeDataSize);
            vagrants::to_ptde(payload, ptde.data());
            vagrants::handed_off(payload);
            netlog::extra(true, kDbItemVagrant, kPtdeKindVagrant, ptde.data(), ptde.size(), 0);
            if (g_vagrants_held.size() < kVagrantsHeld) {
                g_vagrants_held.push_back(std::move(ptde));
            } else {
                LOG_INFO("[coop] Online extras: %zu vagrants already wait for a linked game; this one is lost",
                         g_vagrants_held.size());
            }
        } else if (kind == kRelayBonfire || kind == kRelayResonance) {
            const uint8_t db = kind == kRelayBonfire ? kDbBonfire : kDbResonanceMagic;
            netlog::extra(true, db, kind | kExtraRaw, bytes.data(), bytes.size(), 0);
            spread_raw(db, kind, bytes, me, seq, 2, 0);
        }
    }
    if (g_vagrants_held.empty()) return;
    const std::vector<uint64_t> links = linked_nodes();
    if (links.empty()) return;
    while (!g_vagrants_held.empty()) {
        const uint64_t to = links[g_vagrant_next++ % links.size()];
        send_extra(to, kDbItemVagrant, kPtdeKindVagrant, me, kGameRemastered, ++g_extra_seq, 0,
                   g_vagrants_held.front().data(), g_vagrants_held.front().size());
        LOG_INFO("[coop] Online extras: a vagrant went to %s", steam::persona(to).c_str());
        g_vagrants_held.pop_front();
    }
}

// Whether `to` takes our extras now: a player of our session's route, or a game whose lobby names us (it chose us). A
// game we chose learns that from our lobby at its next link search (kLinkPick).
bool knows_us(uint64_t to) {
    if (in_route(to)) return true;
    AcquireSRWLockShared(&g_link_lock);
    const auto it = g_link_names.find(to);
    const bool named = it != g_link_names.end() && names_us(it->second);
    ReleaseSRWLockShared(&g_link_lock);
    return named;
}

// Our own items go to each linked game with one seq for each item, so a game that has it (passed on, or sent before)
// drops another copy (extra_seen). A game takes extras only from games it knows are linked with it (on_extra), and one
// we chose knows it only from its next link search: until it is known to have linked back (knows_us), an item goes to
// it again 30, 90 and 180 s after the first send. Up to 2026-12-03 an item went once, and one that came before the
// game knew was lost (49ca870's run: two of Warpage's messages at 21:15:11, dropped by Chimpkusha's game; PTDE's
// twin). All of it begins again in each new run of the link (link_run).
struct OwnSend {
    int sends = 0;
    double at = 0;
    uint32_t run = 0;  // the link's run it went in
};
struct OwnItem {
    uint32_t seq = 0;
    std::map<uint64_t, OwnSend> sent;  // by target
};
constexpr double kOwnAgain[3] = {30.0, 60.0, 90.0};  // the waits before the sends again

// 1: the item's first send to `to`; 2: a send again; 0: none now.
int own_due(OwnItem& o, uint64_t to) {
    OwnSend& s = o.sent[to];
    const uint32_t run = link_run(to);
    if (s.run != run) s = OwnSend{0, 0, run};
    if (!s.sends) {
        s.sends = 1;
        s.at = now();
        return 1;
    }
    if (s.sends > 3 || now() - s.at < kOwnAgain[s.sends - 1]) return 0;
    if (knows_us(to)) {
        s.sends = 4;
        return 0;
    }
    ++s.sends;
    s.at = now();
    return 2;
}

// The ids of our own messages (pullitems::kOwnListKind) to every linked game when they change and every
// kOwnListEvery seconds, with a new seq each time: a game keeps for its lists only those of ours the newest list names.
// One we erase (0x798040, which asked the server to remove it: 0x79D760), or the oldest when a seventh is written
// (0x7979A0), leaves our game's list: a Remastered game keeps it no longer, as the server's rounds left it out, and a
// PTDE game hands it to its game no more (its copy goes at its own time, as when a PTDE writer erases one). Up to
// 2026-12-03 a Remastered game put an erased one back at each list round (49ca870's run: Warpage's "Here!", erased at
// 21:19:51). Only while a character is loaded: the list is the character's, from its save. A game newly linked gets
// it at once, so one we erased while it was away is not kept by it until the next round.
void send_own_list(const std::vector<uint64_t>& links, const std::set<uint64_t>& ids) {
    static std::set<uint64_t> sent_ids, told;  // told: the links the list as it is went to
    static double sent_at = -1e9;
    static bool sent = false;
    if (links.empty()) return;
    const bool round = !sent || ids != sent_ids || now() - sent_at >= pullitems::kOwnListEvery;
    std::vector<uint64_t> to_send;
    for (uint64_t to : links) {
        if (round || !told.count(to)) to_send.push_back(to);
    }
    if (to_send.empty()) return;
    const std::vector<uint64_t> v(ids.begin(), ids.end());
    uint8_t body[8 + 8 * pullitems::kOwnListMax];
    const size_t size = pullitems::own_list_make(v.data(), v.size(), body);
    const uint32_t seq = ++g_extra_seq;
    const uint64_t me = steam::self();
    for (uint64_t to : to_send) {
        send_extra(to, kDbBloodMessage, pullitems::kOwnListKind, me, kGameRemastered, seq, 2, body, size);
    }
    if (sent && ids != sent_ids) {
        LOG_INFO("[coop] Online extras: our own messages: %zu in our game's list now (%zu before); the list went to "
                 "%zu linked game(s), which keep no longer the ones it does not name", ids.size(), sent_ids.size(),
                 links.size());
    }
    if (round) {
        told = std::set<uint64_t>(links.begin(), links.end());
        sent = true;
        sent_ids = ids;
        sent_at = now();
    } else {
        told.insert(to_send.begin(), to_send.end());
    }
}

// Our own items wait while we have no character (a load): one that shows in its list then (a fall's bloodstain, made
// as the death's reload begins) gets its area when the load is over (pulldb's own areas) and goes with it. Up to
// 2026-12-04 it went at once with none (xplay22i: three stains of falls, 04:12 to 04:13).
bool own_items_wait() { return !game::in_game() || game::loading(); }

// Our own messages, once a second: each to every linked game (own_due). A message gone from the game's list (a
// seventh written, or erased) goes no more.
std::map<uint64_t, OwnItem> g_own_messages;  // game thread: by the message's id

void carry_messages() {
    static double last = 0;
    if (now() - last < 1.0) return;
    last = now();
    if (own_items_wait()) return;
    bool listed = false;
    const std::vector<std::vector<uint8_t>> own = pulldb::own_messages(&listed);
    std::set<uint64_t> ids;
    const std::vector<uint64_t> links = linked_nodes();
    const uint64_t me = steam::self();
    for (const auto& m : own) {
        uint64_t id = 0;
        std::memcpy(&id, m.data() + pullitems::kIdAt, sizeof(id));
        ids.insert(id);
        OwnItem& o = g_own_messages[id];
        uint32_t map = 0;
        std::memcpy(&map, m.data() + pullitems::kMapAt, sizeof(map));
        if (!o.seq) {
            o.seq = ++g_extra_seq;
            netlog::extra(true, kDbBloodMessage, pullitems::kMessageKind, m.data(), m.size(), 0);
            LOG_INFO("[coop] Online extras: our message in m%02u_%02u is in our game's list of our own (%zu linked "
                     "game(s) now)", map >> 24, (map >> 16) & 0xFF, links.size());
        }
        size_t n = 0, again = 0;
        for (uint64_t to : links) {
            const int due = own_due(o, to);
            if (!due) continue;
            send_extra(to, kDbBloodMessage, pullitems::kMessageKind, me, kGameRemastered, o.seq, 2, m.data(), m.size());
            ++(due == 1 ? n : again);
        }
        if (n) {
            LOG_INFO("[coop] Online extras: our message in m%02u_%02u went to %zu linked game(s)", map >> 24,
                     (map >> 16) & 0xFF, n);
        }
        if (again) {
            LOG_INFO("[coop] Online extras: our message in m%02u_%02u went again to %zu linked game(s) that may not "
                     "know our link yet", map >> 24, (map >> 16) & 0xFF, again);
        }
    }
    for (auto it = g_own_messages.begin(); it != g_own_messages.end();) {
        it = ids.count(it->first) ? std::next(it) : g_own_messages.erase(it);
    }
    if (listed && game::in_game() && !game::loading()) send_own_list(links, ids);
}

// Our own bloodstain, once a second, as our messages: to every linked game (own_due). A new death's replaces it.
OwnItem g_own_stain;
uint64_t g_own_stain_id = 0;

void carry_stains() {
    static double last = 0;
    if (now() - last < 1.0) return;
    last = now();
    if (own_items_wait()) return;
    const std::vector<uint8_t> s = pulldb::own_stain();
    if (s.empty()) return;
    uint64_t id = 0;
    uint32_t map = 0;
    std::memcpy(&id, s.data() + pullitems::kIdAt, sizeof(id));
    std::memcpy(&map, s.data() + pullitems::kMapAt, sizeof(map));
    const std::vector<uint64_t> links = linked_nodes();
    if (id != g_own_stain_id) {
        g_own_stain_id = id;
        g_own_stain = OwnItem{};
        g_own_stain.seq = ++g_extra_seq;
        netlog::extra(true, kDbBloodStain, pullitems::kStainKind, s.data(), s.size(), 0);
        LOG_INFO("[coop] Online extras: our bloodstain in m%02u_%02u is in our game's list of our own (%zu bytes with "
                 "its replay; %zu linked game(s) now)", map >> 24, (map >> 16) & 0xFF, s.size(), links.size());
    }
    const uint64_t me = steam::self();
    size_t n = 0, again = 0;
    for (uint64_t to : links) {
        const int due = own_due(g_own_stain, to);
        if (!due) continue;
        send_extra(to, kDbBloodStain, pullitems::kStainKind, me, kGameRemastered, g_own_stain.seq, 2, s.data(),
                   s.size());
        ++(due == 1 ? n : again);
    }
    if (n) {
        LOG_INFO("[coop] Online extras: our bloodstain in m%02u_%02u went to %zu linked game(s)", map >> 24,
                 (map >> 16) & 0xFF, n);
    }
    if (again) {
        LOG_INFO("[coop] Online extras: our bloodstain in m%02u_%02u went again to %zu linked game(s) that may not "
                 "know our link yet", map >> 24, (map >> 16) & 0xFF, again);
    }
}

// Our curse statues, once a second, as our messages: each to every linked game (own_due).
std::map<uint64_t, OwnItem> g_own_statues;  // game thread: by the statue's id

void carry_statues() {
    static double last = 0;
    if (now() - last < 1.0) return;
    last = now();
    if (own_items_wait()) return;
    const uint64_t me = steam::self();
    for (const std::vector<uint8_t>& s : pulldb::own_statues()) {
        uint64_t id = 0;
        std::memcpy(&id, s.data() + pullitems::kIdAt, sizeof(id));
        OwnItem& own = g_own_statues[id];
        if (!own.seq) {
            own.seq = ++g_extra_seq;
            netlog::extra(true, kDbSpiritualStatue, pullitems::kStatueKind, s.data(), s.size(), 0);
        }
        size_t n = 0, again = 0;
        for (uint64_t to : linked_nodes()) {
            const int due = own_due(own, to);
            if (!due) continue;
            send_extra(to, kDbSpiritualStatue, pullitems::kStatueKind, me, kGameRemastered, own.seq, 2, s.data(),
                       s.size());
            ++(due == 1 ? n : again);
        }
        uint32_t map = 0;
        std::memcpy(&map, s.data() + pullitems::kMapAt, sizeof(map));
        if (n) {
            LOG_INFO("[coop] Online extras: our curse statue in m%02u_%02u went to %zu linked game(s)", map >> 24,
                     (map >> 16) & 0xFF, n);
        }
        if (again) {
            LOG_INFO("[coop] Online extras: our curse statue in m%02u_%02u went again to %zu linked game(s) that may "
                     "not know our link yet", map >> 24, (map >> 16) & 0xFF, again);
        }
    }
}

// A wandering ghost's look for a line, when it differs from the last one logged for `who` (at most 12 lines in all):
// Remastered games showed PTDE players' ghosts without their armour, with their weapons (49ca870's run), and the
// sender's and the receiver's lines compare the looks.
void ghost_look_line(const std::string& what, uint64_t who, const uint8_t* item, size_t size) {
    static std::map<uint64_t, std::string> last;
    static int lines = 0;
    if (lines >= 12) return;
    char t[512];
    pullitems::look_text(item, size, t, sizeof(t));
    if (!t[0] || last[who] == t) return;
    last[who] = t;
    ++lines;
    LOG_INFO("[coop] Online extras: the look of %s: %s", what.c_str(), t);
}

// Our newest wandering ghost, once a second: to every linked game it has not gone to yet in the link's run
// (link_run), once. The next one (25 s on) replaces it.
OwnItem g_own_ghost;
uint64_t g_own_ghost_id = 0;

void carry_ghosts() {
    static double last = 0;
    if (now() - last < 1.0) return;
    last = now();
    if (own_items_wait()) return;
    const std::vector<uint8_t> g = pulldb::own_ghost();
    if (g.empty()) return;
    uint64_t id = 0;
    std::memcpy(&id, g.data() + pullitems::kIdAt, sizeof(id));
    if (id != g_own_ghost_id) {
        g_own_ghost_id = id;
        g_own_ghost = OwnItem{};
        g_own_ghost.seq = ++g_extra_seq;
        netlog::extra(true, kDbWanderingGhost, pullitems::kGhostKind, g.data(), g.size(), 0);
        ghost_look_line("our wandering ghost", steam::self(), g.data(), g.size());
    }
    const uint64_t me = steam::self();
    size_t n = 0;
    for (uint64_t to : linked_nodes()) {
        OwnSend& s = g_own_ghost.sent[to];
        const uint32_t run = link_run(to);
        if (s.sends && s.run == run) continue;
        s = OwnSend{1, now(), run};
        send_extra(to, kDbWanderingGhost, pullitems::kGhostKind, me, kGameRemastered, g_own_ghost.seq, 2, g.data(),
                   g.size());
        ++n;
    }
    // A line for each of the first 20, then their count every 5 minutes (the game makes one every 25 s): up to
    // 2026-12-03 nothing followed the 20th line and the sends looked stopped (PTDE's twin, xplay21i).
    static int lines = 0;
    static size_t more = 0, more_sends = 0;
    static double told = 0;
    uint32_t map = 0;
    std::memcpy(&map, g.data() + pullitems::kMapAt, sizeof(map));
    if (n && ++lines <= 20) {
        LOG_INFO("[coop] Online extras: our wandering ghost in m%02u_%02u went to %zu linked game(s) (%zu bytes with "
                 "its replay)", map >> 24, (map >> 16) & 0xFF, n, g.size());
        told = now();
    } else if (n) {
        ++more;
        more_sends += n;
    }
    if (more && now() - told >= 300.0) {
        LOG_INFO("[coop] Online extras: our wandering ghosts: %zu more went to linked games in the last %.0f s (%zu "
                 "sends), the newest in m%02u_%02u", more, now() - told, more_sends, map >> 24, (map >> 16) & 0xFF);
        told = now();
        more = more_sends = 0;
    }
}

bool push_raw(uintptr_t handler, uintptr_t db_at, const std::vector<uint8_t>& bytes) {
    uintptr_t dbs = 0, db = 0;
    if (!read_ptr(va(kNetDbsVar), &dbs) || !dbs || !read_ptr(dbs + db_at, &db) || !db) return false;
    RelayVector e{nullptr, bytes.data(), bytes.data() + bytes.size(), bytes.data() + bytes.size()};
    __try {
        reinterpret_cast<void (*)(uintptr_t, RelayVector*)>(va(handler))(db, &e);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

// Who an online extra is from, for a log line: its origin by the name Steam knows it by (else by its id), with its id
// and edition, and "via <name>" when another game passed it on to us. Up to 2026-12-03 the lines named the game it
// came through with the origin's id and edition (xplay21j: the Deck's bloodstain read "from Zofrea2 (<the Deck's id>,
// Remastered)").
std::string extra_from(uint64_t origin, uint64_t from, uint8_t game) {
    const auto name = [](uint64_t id) {
        const std::string n = steam::persona(id);
        return n.empty() || n == "?" || n == "[unknown]" ? std::string() : n;
    };
    char id[48];
    std::snprintf(id, sizeof(id), "%016llx, %s", static_cast<unsigned long long>(origin),
                  game == kGamePtde ? "PTDE" : game == kGameRemastered ? "Remastered" : "?");
    const std::string known = name(origin);
    std::string who = known.empty() ? std::string(id, 16) + " (" + (id + 18) + ")" : known + " (" + id + ")";
    if (from != origin) {
        const std::string relay = name(from);
        char hex[20];
        std::snprintf(hex, sizeof(hex), "%016llx", static_cast<unsigned long long>(from));
        who += " via " + (relay.empty() ? std::string(hex) : relay);
    }
    return who;
}

// An online extra from a game we do not know as linked with ours: dropped, with one line for each such game.
void dropped_before_link(uint64_t from) {
    link_look(from);
    static std::set<uint64_t> told;
    if (told.size() >= 64 || !told.insert(from).second) return;
    LOG_INFO("[coop] Online extras: an online extra from %s (%016llx) came before we knew its game linked with ours: "
             "dropped (a game sends its own items again for a few minutes)", steam::persona(from).c_str(),
             static_cast<unsigned long long>(from));
}

// A NetExtra from a linked game (game thread). Only from a player of our session's route or a game we are linked with:
// one we chose, or one whose lobby names us (link_accepts reads the last link search's lobbies, as for its P2P
// session), never another.
void on_extra(uint64_t from, const uint8_t* data, uint32_t size) {
    NetExtraMsg m{};
    if (size < sizeof(m)) return;
    if (!is_link(from) && !in_route(from) && !link_accepts(from)) {
        dropped_before_link(from);
        return;
    }
    std::memcpy(&m, data, sizeof(m));
    if (m.size > kNetExtraMax || size < sizeof(m) + m.size || !m.origin || m.origin == steam::self()) return;
    if (extra_seen(m.origin, m.seq)) return;
    const uint8_t* body = data + sizeof(m);
    if (m.db == kDbBloodMessage && m.kind == pullitems::kOwnListKind) {  // a writer's list of its own messages
        uint64_t ids[pullitems::kOwnListMax];
        const int n = pullitems::own_list_read(body, m.size, ids);
        if (n < 0) {
            static int lines = 0;
            if (++lines <= 20) {
                LOG_INFO("[coop] Online extras: a malformed list of messages (%u bytes) from %s was dropped",
                         static_cast<unsigned>(m.size), extra_from(m.origin, from, m.game).c_str());
            }
            return;
        }
        pulldb::messages_listed(m.origin, m.seq, ids, n);
        if (m.hops > 0) {
            spread_item(m.db, m.kind, body, m.size, m.origin, m.game, m.seq, static_cast<uint8_t>(m.hops - 1), from);
        }
        return;
    }
    // A malformed message, or one not its origin's own, is dropped here (netsafe), never kept nor passed on.
    if (m.db == kDbBloodMessage && !pullitems::message_ok(body, m.size, m.origin)) {
        static int lines = 0;
        if (++lines <= 20) {
            LOG_INFO("[coop] Online extras: a malformed message from %s was dropped",
                     extra_from(m.origin, from, m.game).c_str());
        }
        return;
    }
    if (m.db == kDbWanderingGhost &&
        (m.kind != pullitems::kGhostKind || !pullitems::ghost_ok(body, m.size, m.origin))) {
        static int lines = 0;
        if (++lines <= 20) {
            LOG_INFO("[coop] Online extras: a malformed wandering ghost (%u bytes) from %s was dropped",
                     static_cast<unsigned>(m.size), extra_from(m.origin, from, m.game).c_str());
        }
        return;
    }
    if (m.db == kDbSpiritualStatue &&
        (m.kind != pullitems::kStatueKind || !pullitems::statue_ok(body, m.size, m.origin))) {
        static int lines = 0;
        if (++lines <= 20) {
            LOG_INFO("[coop] Online extras: a malformed curse statue (%u bytes) from %s was dropped",
                     static_cast<unsigned>(m.size), extra_from(m.origin, from, m.game).c_str());
        }
        return;
    }
    if (m.db == kDbBloodStain && (m.kind != pullitems::kStainKind || !pullitems::stain_ok(body, m.size, m.origin))) {
        static int lines = 0;
        if (++lines <= 20) {
            LOG_INFO("[coop] Online extras: a malformed bloodstain (%u bytes) from %s was dropped",
                     static_cast<unsigned>(m.size), extra_from(m.origin, from, m.game).c_str());
        }
        return;
    }
    if (!netlog::extra(false, m.db, m.kind, body, m.size, m.origin)) return;
    if (m.db == kDbEventMeddle && m.kind == kPtdeKindEvent && m.size >= 4) {
        int32_t id = 0;
        std::memcpy(&id, body, 4);  // netlog::extra rang the bells (bells::received)
        if (m.hops > 0) spread_event(id, m.origin, m.game, m.seq, static_cast<uint8_t>(m.hops - 1), from);
    } else if (m.db == kDbItemVagrant && m.kind == kPtdeKindVagrant && m.size >= vagrants::kPtdeDataSize) {
        if (!vagrants::received(body)) LOG_INFO("[coop] Online extras: the game turned down a vagrant from %s",
                                                extra_from(m.origin, from, m.game).c_str());
    } else if (m.db == kDbBloodMessage && m.kind == pullitems::kMessageKind) {
        pulldb::message_received(body, m.size, m.seq);
        if (m.hops > 0) {  // as it came, the area behind it too
            spread_item(m.db, m.kind, body, m.size, m.origin, m.game, m.seq, static_cast<uint8_t>(m.hops - 1), from);
        }
    } else if (m.db == kDbSpiritualStatue) {
        pulldb::statue_received(body, m.size);
        static int lines = 0;
        if (++lines <= 40) {
            uint32_t map = 0;
            std::memcpy(&map, body + pullitems::kMapAt, sizeof(map));
            LOG_INFO("[coop] Online extras: a curse statue from %s for m%02u_%02u is kept for our game's next list",
                     extra_from(m.origin, from, m.game).c_str(), map >> 24, (map >> 16) & 0xFF);
        }
        if (m.hops > 0) {
            spread_item(m.db, m.kind, body, m.size, m.origin, m.game, m.seq, static_cast<uint8_t>(m.hops - 1), from);
        }
    } else if (m.db == kDbWanderingGhost) {
        // A player of our session's too: the game's list reply (0x792FD0) and add (0x791BE0) test the header, the
        // place range, the seconds and the same author and id, and nothing turns away a co-op partner's. (On
        // 2026-12-04, 589a767 refused those for a while: it took [[0x1C8B038] +0x20] +0xD0 for a session's state. That
        // is QuickMatchManager's, the arena's quick match: 0 IDLE, 1 MATCHING, 2 STARTED, 3 CANCEL_IN_PROGRESS.)
        const pulldb::GhostFate fate = pulldb::ghost_received(body, m.size);
        ghost_look_line("a wandering ghost from " + extra_from(m.origin, from, m.game), m.origin, body, m.size);
        static int lines = 0;
        if (++lines <= 40) {
            uint32_t map = 0;
            std::memcpy(&map, body + pullitems::kMapAt, sizeof(map));
            const int32_t area = static_cast<int32_t>(pullitems::stain_area(body, m.size));
            LOG_INFO("[coop] Online extras: a wandering ghost from %s for m%02u_%02u (area %d): %s",
                     extra_from(m.origin, from, m.game).c_str(), map >> 24, (map >> 16) & 0xFF, area,
                     fate == pulldb::GhostFate::kIn       ? "in our game's list"
                     : fate == pulldb::GhostFate::kWaits ? "waits for our game's ghost list round"
                                                         : "turned down by our game");
        }
        if (m.hops > 0) {
            spread_item(m.db, m.kind, body, m.size, m.origin, m.game, m.seq, static_cast<uint8_t>(m.hops - 1), from);
        }
    } else if (m.db == kDbBloodStain) {
        pulldb::stain_received(body, m.size);
        static int lines = 0;
        if (++lines <= 40) {
            uint32_t map = 0;
            std::memcpy(&map, body + pullitems::kMapAt, sizeof(map));
            LOG_INFO("[coop] Online extras: a bloodstain from %s for m%02u_%02u is kept for our game's next list",
                     extra_from(m.origin, from, m.game).c_str(), map >> 24, (map >> 16) & 0xFF);
        }
        if (m.hops > 0) {
            spread_item(m.db, m.kind, body, m.size, m.origin, m.game, m.seq, static_cast<uint8_t>(m.hops - 1), from);
        }
    } else if ((m.kind & kExtraRaw) && (m.db == kDbBonfire || m.db == kDbResonanceMagic)) {
        const std::vector<uint8_t> bytes(body, body + m.size);
        const bool bonfire = m.db == kDbBonfire;
        if (!push_raw(bonfire ? kBonfirePush : kResonancePush, bonfire ? kBonfireDb : kResonanceDb, bytes)) {
            LOG_ERROR("[coop] Online extras: could not give the game a %s",
                      bonfire ? "bonfire kindling" : "resonance ring");
        }
        if (m.hops > 0) {
            spread_raw(m.db, static_cast<uint8_t>(m.kind & ~kExtraRaw), bytes, m.origin, m.seq,
                       static_cast<uint8_t>(m.hops - 1), from);
        }
    }
}

// ---------------------------------------------------------------- Remastered-only rules a session of PTC's leaves out
// PTDE is the master: a Remastered-only rule of the game must not end a session that PTDE allows.
//  * Packet 9, a member's character type (its PlayerGameData +0xA4), is taken by 0x506980. At 0x506A69 Remastered
//    checks it: above 13, or a zero in the table for the sender's side, and it is refused. The host's table is
//    0x1A2B220 (types 0 and 13; the sender is the host by 0x50CE20), a guest's 0x1A2B230 (types 1, 2, 12 and 13). A
//    refused type goes to 0x506B48: the member is reported to the network library (0x50F720 -> 0x1071C80: put out
//    with 0xFF000019) and, when it is the host, we leave (0x50B420). PTDE's twin (0xD2FD80..0xD2FE73) has no check: it
//    sets the type (0x455FC0), the state bit 0x10 and the character's +0x70. In PTC a host is often hollow (8) and a
//    guest keeps its own type, so every Remastered guest of a hollow host left 75 ms after arriving, and the host put
//    out a guest that kept its type, never setting its record's +0x611 / +0xA4 (found's run, 2026-12-02). As on PTDE,
//    the check jumps to the accepted path (0x506ACC). The two tables have no other reader, 0x50F720 no other caller.
constexpr uintptr_t kChrTypeCheck = 0x506A69;  // cmp dword ptr [rsp+0A8h], 0Dh ; ja 0x506B48 (refused)
static const uint8_t kChrTypeCheckCode[8] = {0x83, 0xBC, 0x24, 0xA8, 0x00, 0x00, 0x00, 0x0D};
static const uint8_t kChrTypeAccept[2] = {0xEB, 0x61};  // jmp 0x506ACC
//  * Packet 6, a member's character data (0x120 bytes), is taken by 0x505EE0, which first runs 0x506CE0 on it. PTDE's
//    receiver has no such check. Among its tests (the sender's number in 1..0x7FFE and not ours, stats 1..99, level,
//    name, +0x50..+0x52, +0x90: all kept) one compares the frame's +0x58 (the sender's PlayerGameData +0x1B8, written by
//    0x505910 at 0x505A38) with our own server object's [0x1C8B038]+0xB0 (0x7F6500) and refuses an equal one: a frame
//    that carries our own online id. Offline, with FromSoftware's server cut off, both are 0 in every game, so every
//    member's type 6 was refused, its record stayed at 0x1D ("packet 6 missing") and no game made the other's
//    character (found's R<->R run, 2026-12-02). As on PTDE, that one test is off: the je at 0x506D21 becomes two nops.
constexpr uintptr_t kChrDataIdTest = 0x506D1E;  // cmp [rbx+58h], eax ; je 0x506CF5 (refused)
static const uint8_t kChrDataIdTestCode[5] = {0x39, 0x43, 0x58, 0x74, 0xD2};
static const uint8_t kChrDataIdJe[2] = {0x74, 0xD2};
static const uint8_t kChrDataIdNop[2] = {0x90, 0x90};
//  * Packets 9 and 6 are taken once per member and session. 0x506980 sets the record's +0x611 when it takes a type 9
//    (0x506AE7) and skips every later one while it is set (0x506ACC: the jump above lands there); only the record reset
//    0x755820 (session create, join, abort, member left) clears it. 0x505EE0 asks 0x50D430 for the member list entry's
//    +0x58 and skips a type 6 once it is set (0x50601A); 0x50D4B0 sets it after the first one. PTDE's twins
//    (0xD2FD80, 0xD30380) take every frame, and PTDE sends both again when a player's character type changes
//    (0xEFEDFA -> 0xD31D00, which broadcasts type 6 too, 0xD31640). A vanilla Remastered session never needed a second
//    one (a phantom keeps its type, and the host's death ends the session), but in a session of PTC's the other games
//    kept a player's first type and data for good: hollowing, its reversal, a level-up or a new humanity count never
//    reached them. As on PTDE, both skips are off: the jne after each test becomes nops.
constexpr uintptr_t kChrTypeOnce = 0x506ACC;  // cmp byte ptr [rdi+611h], 0 ; jne 0x506B83 (skipped)
static const uint8_t kChrTypeOnceCode[13] = {0x80, 0xBF, 0x11, 0x06, 0x00, 0x00, 0x00, 0x0F, 0x85, 0xAA, 0x00, 0x00, 0x00};
static const uint8_t kChrTypeOnceJne[6] = {0x0F, 0x85, 0xAA, 0x00, 0x00, 0x00};
static const uint8_t kChrTypeOnceNop[6] = {0x90, 0x90, 0x90, 0x90, 0x90, 0x90};
constexpr uintptr_t kChrDataOnce = 0x506013;  // call 0x50D430 ; test al, al ; jne 0x505FC0 (skipped)
static const uint8_t kChrDataOnceCode[9] = {0xE8, 0x18, 0x74, 0x00, 0x00, 0x84, 0xC0, 0x75, 0xA4};
static const uint8_t kChrDataOnceJne[2] = {0x75, 0xA4};
static const uint8_t kChrDataOnceNop[2] = {0x90, 0x90};
//  * Packet 41, the animation states of a map's objects (levers, doors, lifts), is read by 0x30C400 only in a joined
//    game: 0x50CE80 (session state 6) at 0x30C469, so a Remastered host drops every 41 its guests send. PTDE's reader
//    (0xE90A60 -> 0xE91D20) has no such test, and a PTDE guest does send 41 for the objects it works: an object's
//    state change is queued (0xE9B9F0 -> 0xE925A0, from the state setters 0xE97DA0 / 0xE9BA70 and the object update
//    0xE98D65) and the map update sends the queue (0xE91A90 -> 0xE945D0), all without a role test. PTC lets a guest
//    work levers and lifts, so as on PTDE the host takes them too: the je after the test becomes nops.
constexpr uintptr_t kObjStateGuestTest = 0x30C469;  // call 0x50CE80 ; test al, al ; je 0x30C4A5 (dropped)
static const uint8_t kObjStateGuestTestCode[9] = {0xE8, 0x12, 0x0A, 0x20, 0x00, 0x84, 0xC0, 0x74, 0x33};
static const uint8_t kObjStateGuestJe[2] = {0x74, 0x33};
static const uint8_t kObjStateGuestNop[2] = {0x90, 0x90};

void install_chr_type_rule() {
    if (bytes_match(kChrTypeCheck, kChrTypeCheckCode, sizeof(kChrTypeCheckCode)) &&
        patch(kChrTypeCheck, kChrTypeCheckCode, kChrTypeAccept, sizeof(kChrTypeAccept))) {
        LOG_INFO("[coop] Players of any character type stay in a session (Remastered's own check of packet 9 is off, "
                 "as PTDE has none)");
    } else {
        LOG_ERROR("[coop] Remastered's character type check of packet 9 does not match this build (%s): a hollow "
                  "host's guests may be put out", last_error());
    }
    if (bytes_match(kChrDataIdTest, kChrDataIdTestCode, sizeof(kChrDataIdTestCode)) &&
        patch(kChrDataIdTest + 3, kChrDataIdJe, kChrDataIdNop, sizeof(kChrDataIdNop))) {
        LOG_INFO("[coop] Every member's character data is taken offline (Remastered's own online id test of packet 6 "
                 "is off, as PTDE has none)");
    } else {
        LOG_ERROR("[coop] Remastered's online id test of packet 6 does not match this build (%s): offline, no other "
                  "player's character can be made", last_error());
    }
    if (bytes_match(kChrTypeOnce, kChrTypeOnceCode, sizeof(kChrTypeOnceCode)) &&
        patch(kChrTypeOnce + 7, kChrTypeOnceJne, kChrTypeOnceNop, sizeof(kChrTypeOnceNop))) {
        LOG_INFO("[coop] Every packet 9 is taken: a player's character type follows it through the session "
                 "(Remastered's once-per-member rule is off, as PTDE has none)");
    } else {
        LOG_ERROR("[coop] Remastered's once-per-member rule of packet 9 does not match this build (%s): a player's "
                  "hollowing or its reversal may not reach the other games", last_error());
    }
    if (bytes_match(kChrDataOnce, kChrDataOnceCode, sizeof(kChrDataOnceCode)) &&
        patch(kChrDataOnce + 7, kChrDataOnceJne, kChrDataOnceNop, sizeof(kChrDataOnceNop))) {
        LOG_INFO("[coop] Every packet 6 is taken: a player's level, stats and humanity follow it through the session "
                 "(Remastered's once-per-member rule is off, as PTDE has none)");
    } else {
        LOG_ERROR("[coop] Remastered's once-per-member rule of packet 6 does not match this build (%s): a player's "
                  "level-up may not reach the other games", last_error());
    }
    if (bytes_match(kObjStateGuestTest, kObjStateGuestTestCode, sizeof(kObjStateGuestTestCode)) &&
        patch(kObjStateGuestTest + 7, kObjStateGuestJe, kObjStateGuestNop, sizeof(kObjStateGuestNop))) {
        LOG_INFO("[coop] A host takes its guests' object states (Remastered's joined-only test of packet 41 is off, "
                 "as PTDE has none)");
    } else {
        LOG_ERROR("[coop] Remastered's joined-only test of packet 41 does not match this build (%s): a host may not "
                  "see the levers and doors its guests work", last_error());
    }
}

// The game thread, every frame: who the game's frames may go to and come from (the host: the players it let in; a
// guest or invader: its host and the players in its host's lobby), the PTDE players' frames both ways, and the
// players gone since the last frame.
void pump_game_frames() {
    ++g_pump;
    static bool tunnel = false;
    if (!tunnel) {
        tunnel = true;
        steam::tunnel_game_frames(&route_game_frame);
        crossplay::set_frame_sender(&send_ptde_frame);
        install_extras();
        install_chr_type_rule();
    }
    std::map<uint64_t, uint8_t> next;
    auto game_of = [](uint64_t id) {
        const auto it = g_peer_game.find(id);
        return it == g_peer_game.end() ? static_cast<uint8_t>(kGameRemastered) : it->second;
    };
    const uint64_t me = steam::self();
    if (g_role == Role::Host) {
        for (uint64_t id : g_admitted) next[id] = game_of(id);
    } else if (g_role == Role::Guest && g_host) {
        next[g_host] = game_of(g_host);
        if (g_lobby) {
            for (uint64_t id : steam::lobby_members(g_lobby)) {
                if (id != me && !is_lost(id)) next.emplace(id, game_of(id));
            }
        }
    }
    static std::map<uint64_t, uint8_t> before;
    for (const auto& [id, game] : before) {
        if (next.count(id)) continue;
        crossplay::peer_gone(id);
        g_peer_game.erase(id);
        g_joined.erase(id);
        g_held.erase(id);
        g_member_seen.erase(id);
    }
    if (g_role != Role::Guest) g_joined.clear();
    // Who may be a member of our game's session: the host's admitted players; a guest's host and the fellow guests
    // whose games joined (g_joined) and whose game we know (their Info, note_fellow_game). Until a fellow's Info came,
    // game_of says Remastered: under a PTDE host a PTDE fellow was then made a member at once, and our game's first
    // frames for it (its connect among them) went untranslated, which its game drops. The host's word that it
    // arrived can come before that Info (xplay21b, seen from the PTDE side).
    std::map<uint64_t, uint8_t> members;
    for (const auto& [id, game] : next) {
        const bool fellow_known = g_joined.count(id) && g_peer_game.count(id);
        if (g_role != Role::Guest || id == g_host || fellow_known) members.emplace(id, game);
    }
    std::vector<PtdeFrameOut> out;
    std::vector<ControlOut> control;
    AcquireSRWLockExclusive(&g_route_lock);
    if (next != g_route) g_route = next;
    out.swap(g_to_ptde);
    control.swap(g_control_out);
    ReleaseSRWLockExclusive(&g_route_lock);
    synthetic_join_tick(members);
    sync_synthetic(members);
    before = std::move(next);
    for (const auto& c : control) answer_control(c);
    for (const auto& f : out) {
        g_ptde_ready.insert(f.to);
        crossplay::from_game(f.to, f.frame.data(), static_cast<uint32_t>(f.frame.size()), &frame_to_game);
    }
    crossplay::drain_to_game(&frame_to_game);
    release_held();
    crossplay::tick();
    extras_lobby_tick();
    pick_links();
    note_link_runs();
    carry_extras();
    carry_messages();
    carry_stains();
    carry_ghosts();
    carry_statues();
    pulldb::tick();
    log_session_keys();
}

// A player's game, in the route at once when a message tells it (pump_game_frames sets the route only once a frame).
// A PTDE host's first game frames come right behind its Welcome, in the same batch of messages; with the route still
// holding the host as Remastered (game_of's default while we knock) they were ignored as "not the game they said".
// Those are the join's own frames (types 23, 51 and 14, sent once): xplay14's two joins to a PTDE host in the
// Catacombs lost 17 frames there and stalled at step 2.
void route_game_now(uint64_t id, uint8_t game) {
    AcquireSRWLockExclusive(&g_route_lock);
    g_route[id] = game;
    ReleaseSRWLockExclusive(&g_route_lock);
}

bool game_frame_peer(uint64_t from, uint8_t* game) {
    AcquireSRWLockShared(&g_route_lock);
    const auto it = g_route.find(from);
    const bool ok = it != g_route.end();
    if (ok) *game = it->second;
    ReleaseSRWLockShared(&g_route_lock);
    return ok;
}

// Protocol 10: the game of a fellow guest, from its InfoMore6 (on_message).
void note_fellow_game(uint64_t from, uint8_t game) {
    const auto known = g_peer_game.find(from);
    if (known != g_peer_game.end() && known->second == game) return;
    g_peer_game[from] = game;
    crossplay::peer_game(from, game);
    if (in_route(from)) route_game_now(from, game);  // a lobby member: in the route with game_of's default
    if (game != kGameRemastered) {
        LOG_INFO("[coop] %s plays Dark Souls: Prepare to Die Edition", steam::persona(from).c_str());
    }
}

void on_message(uint64_t from, const uint8_t* data, uint32_t size) {
    if (size < sizeof(Header)) return;
    Header h;
    std::memcpy(&h, data, sizeof(h));
    if (h.magic != kMagic) return;
    auto as = [&](auto* out) {
        if (size < sizeof(*out)) return false;
        std::memcpy(out, data, sizeof(*out));
        return true;
    };
    // A game linked with ours only for the online extras (D31) is heard only for them, and for what heard_across names
    // (up to 2.9.0's test builds the answer of a world our Eye of Death knocked on was lost here: xplay21m).
    knock_heard(from);
    if (h.type != kNetExtra && is_link(from) && !in_route(from) && !lobby_member(from) &&
        !heard_across(from, h.type, data, size)) {
        return;
    }
    // Protocol 10: a fellow guest's game comes in its Info (InfoMore6; the host's comes with Welcome, a joiner's with
    // Hello), taken here so that this very Info is read in our numbering below. Its first Info is the first message a
    // new guest sends to everyone (every second from its join on, its load too), so nothing of its that names enemies
    // or floors comes before it.
    if (h.type == kInfo && test_info_held(from)) return;
    if (h.type == kInfo && g_role == Role::Guest && from != g_host) {
        InfoMore6 more6{};
        if (as(&more6)) note_fellow_game(from, more6.game);
    }
    // A PTDE player's enemies and floors in our game's numbering (send_msg), before anything reads or passes it on.
    std::vector<uint8_t> ours;
    if (crossplay::Translator::ptc_remaps(h.type) && crossplay::is_ptde_peer(from)) {
        ours.assign(data, data + size);
        if (!crossplay::ptc_message(from, false, &ours)) return;
        data = ours.data();
        size = static_cast<uint32_t>(ours.size());
    }
    // A kPong only shows the host's game is running, not that it still has us in its session.
    if (g_role == Role::Guest && from == g_host && h.type != kPong) g_host_heard = now();
    // A player we dropped for silence is still playing in our world as far as they know (a machine woken from
    // sleep): tell them to go home.
    if (g_role == Role::Host && h.type != kHello && is_lost(from)) {
        static std::map<uint64_t, double> told;
        if (now() - told[from] >= 2.0) {
            told[from] = now();
            Simple d{};
            fill_header(&d, kDropped);
            send_to(from, d);
            LOG_INFO("[coop] %s is talking again after being dropped: told them to go home", steam::persona(from).c_str());
        }
        return;
    }
    // The host takes a Hello, Bye or Ping from anyone in the lobby and the rest only from the players it let in:
    // Steam passes on packets from every lobby member, also ones refused or not answered yet. Group invasions (1.6.0):
    // a group's ask comes from a player not in our session (in our lobby only to ask), its answer to our own ask from
    // the host of another world, and a player of our group still out says so while not in our session (each checks who
    // it is from).
    if (g_role == Role::Host && h.type != kHello && h.type != kBye && h.type != kPing && h.type != kGroupAsk &&
        h.type != kGroupAnswer && h.type != kGroupHere && h.type != kCurse && h.type != kNetExtra && !admitted(from)) {
        static int lines = 0;
        // a joiner's status, gait and animations are sent before the answer comes
        if (h.type != kInfo && h.type != kGait && h.type != kAnim && ++lines <= 50) {
            LOG_INFO("[coop] Message %u from %s ignored: they were not let into the session", h.type,
                     steam::persona(from).c_str());
        }
        return;
    }
    switch (h.type) {
        case kNetExtra:
            on_extra(from, data, size);
            break;
        case kGameFrame: {
            // The game's own session (D1): only from a player of ours, whose game it says.
            GameFrameMsg m{};
            uint8_t game = 0;
            if (!as(&m) || !m.size || m.size > kGameFrameMax || size < sizeof(m) + m.size) return;
            if (g_role == Role::Guest && from != g_host && m.game == kGamePtde && !g_peer_game.count(from) &&
                in_route(from)) {
                // A fellow guest's frame before its Info said which game it runs (the host's word that it arrived can
                // come first, xplay21b): the frame says so, as a PTDE guest takes its host's.
                note_fellow_game(from, m.game);
            }
            if (!game_frame_peer(from, &game) || game != m.game) {
                static int lines = 0;
                if (++lines <= 20) {
                    LOG_INFO("[coop] A frame of the game's session from %s ignored: not a player of ours (or not the "
                             "game they said)", steam::persona(from).c_str());
                }
                return;
            }
            const uint8_t* body = data + sizeof(m);
            if (g_role == Role::Guest && from != g_host && g_joined.insert(from).second) {
                LOG_INFO("[coop] %s's game is in our host's world (its first frame came)",
                         steam::persona(from).c_str());
            }
            if (game == kGameRemastered) {
                // Until our game holds the player as a member, its frames wait (remastered_frames_go: a joiner's
                // connect is sent once; a fellow guest under a PTDE host is a synthetic member, 13.6).
                if (!remastered_frames_go(from)) {
                    hold_frame(from, std::vector<uint8_t>(body, body + m.size));
                    break;
                }
                flush_held(from);
                steam::game_frame_in(from, body, m.size);
            } else {
                crossplay::on_game_frame(from, m.game, m.kind, m.sub, m.flags, body, m.size);
            }
            break;
        }
        case kHello: {
            Hello m{};
            if (size < kHelloV1Size || g_role != Role::Host || g_step != Step::Hosting) return;
            std::memcpy(&m, data, size < sizeof(m) ? size : sizeof(m));
            const PeerVersion them = hello_version(m, size >= sizeof(m));
            // Protocol 10 (D3): the joiner's game. A PTDE player joins as a synthetic member of our game's session
            // (session-design 13.5, sync_synthetic); its build echoes our translation tables' version (D48), and one
            // that names other tables is refused.
            uint8_t game = kGamePtde;
            uint16_t xplay = 0;
            bool cross_off = false;  // 2.9.0: the joiner's CrossPlay is off
            if (size >= sizeof(HelloMore2)) {
                HelloMore2 more2{};
                std::memcpy(&more2, data, sizeof(more2));
                game = more2.game;
                xplay = more2.xplay;
                cross_off = more2.cross_off == 1;
            }
            // Every game let in here speaks protocol 10, so knows cross-play: a PTDE game of 2.8.0 or older (protocol
            // 9) is refused here, with its own "Can't join: the host has Prepare to Co-op 2.9.0". So a Remastered
            // host never holds both editions with an older game, and needs no kEditionMix (PTDE's host_answer does).
            if (!same_version(them)) {
                // A PTDE game of kCrossPlayVersion or newer speaks protocol 10 with us; protocol 9 from it means its
                // knock went as on a PTDE host: its CrossPlay is off (kCrossPlayOff, its own line says so), or our
                // lobby's data, which names our game, had not reached it yet. xc F4 (2026-12-05): a group invasion's
                // way back entered our new lobby 0.19 s after its making, and both games said "please update" with
                // 2.9.0 on both. Refused, but judged by the cross-play rules: no update notice here, and its game
                // knocks again with protocol 10 once our lobby's data is in (PTDE guest_knock, guest_on_welcome).
                const bool knows_cross = game != kGameRemastered && them.protocol == kProtocol &&
                                         compare_versions(them.mod, kCrossPlayVersion) >= 0;
                Welcome w{};
                fill_header(&w, kWelcome);
                w.status = knows_cross && cross_off ? kCrossPlayOff : kVersion;
                send_to(from, w);
                if (knows_cross) {
                    char name[sizeof(m.name) + 1] = {};
                    std::memcpy(name, m.name, sizeof(m.name));
                    LOG_INFO("[coop] %s (%s) knocked from Dark Souls: Prepare to Die Edition with protocol %u as on a "
                             "PTDE host (Prepare to Co-op %s speaks %u with us): %s; refused without an update notice",
                             name, m.invade ? "invader" : "guest", them.protocol, version_text(them).c_str(),
                             kProtocolCrossPlay,
                             cross_off ? "its CrossPlay is off" : "our lobby's data had not reached its game yet");
                    return;
                }
                show_hello_mismatch(from, m, them);
                return;
            }
            if (game != kGameRemastered && (!g_cfg.cross_play || xplay != crossplay::kXplay)) {
                // Our tables, our CrossPlay off: kCrossPlayOff (tell_cross_play_off); other tables: another version.
                const bool apart = xplay == crossplay::kXplay;
                Welcome w{};
                fill_header(&w, kWelcome);
                w.status = apart ? kCrossPlayOff : kVersion;
                send_to(from, w);
                if (apart) tell_cross_play_off(from, m.invade != 0);
                static int told = 0;
                if (++told <= 20 && !g_cfg.cross_play) {
                    LOG_INFO("[coop] %s knocked from Dark Souls: Prepare to Die Edition: refused (CrossPlay is off)",
                             steam::persona(from).c_str());
                } else if (told <= 20) {
                    LOG_INFO("[coop] %s knocked from Dark Souls: Prepare to Die Edition with translation tables %u (ours "
                             "%u): refused", steam::persona(from).c_str(), xplay, crossplay::kXplay);
                }
                return;
            }
            crossplay::peer_game(from, game);
            g_peer_game[from] = game;
            if (game != kGameRemastered) {
                LOG_INFO("[coop] %s knocks from Dark Souls: Prepare to Die Edition (translation tables %u)",
                         steam::persona(from).c_str(), xplay);
            }
            steam::accept(from);
            unmark_lost(from);  // asking again
            PeerInfo* p = peer(from);
            p->game = game;
            m.name[sizeof(m.name) - 1] = 0;
            // From 1.1.0 on the hello names the character (PeerInfo.name keeps the Steam name); 1.0.0's names the
            // Steam account.
            if (size >= sizeof(m)) {
                if (p->char_name.empty()) p->char_name = text::widen(m.name);
            } else {
                p->name = m.name;
            }
            p->soul_level = m.soul_level;
            p->invader = m.invade != 0;
            p->mod = them.mod;
            p->last_seen = now();
            g_pending.erase(std::remove_if(g_pending.begin(), g_pending.end(),
                                           [from](const Pending& q) { return q.from == from; }),
                            g_pending.end());
            Pending pending{from, m.invade != 0, now(), compare_versions(them.mod, kRefusalsVersion) >= 0};
            if (size >= sizeof(HelloMore)) {
                HelloMore more{};
                std::memcpy(&more, data, sizeof(more));
                if (more.max_players >= 4) pending.max_players = more.max_players;
                pending.protector = more.protector != 0 && !pending.invade;
                pending.forest = more.forest == 1 && pending.invade;
                pending.arrival = more.arrival == 1;
            }
            p->protector = pending.protector;
            p->forest = pending.forest;
            p->max_players = pending.max_players;
            if (cross_off) {
                g_cross_off.insert(from);
            } else {
                g_cross_off.erase(from);
            }
            g_pending.push_back(pending);
            break;
        }
        case kWelcome: {
            WelcomeMore m{};
            if (from != g_host) return;
            // Protocol 10 (D3): the host's game. A PTDE host's invitation is its game's own; ours joins the host's game
            // lobby (WelcomeMore2.game_lobby) as a synthetic lobby instead (session-design 13.6): the invitation is
            // made here in game::build_invitation's layout, [i32 join type][i32 flag][u64 lobby].
            WelcomeMore2 m2{};
            const uint8_t host_game = as(&m2) ? m2.game : static_cast<uint8_t>(kGamePtde);
            const uint8_t arrival = as(&m2) ? m2.arrival : kArrivalPoint;
            // The translator's host (a PTDE host's number is 1 before its type 6 says so; the empty type 68 after its
            // type 5). Never set until 2026-12-02: every PTDE host's own-player SpEffects (type 34) before its first
            // type 6 were dropped, 73 in xplay7's three joins, one in xplay8's.
            crossplay::set_ptde_host(host_game != kGameRemastered ? from : 0);
            crossplay::peer_game(from, host_game);
            g_peer_game[from] = host_game;
            route_game_now(from, host_game);  // its game frames that came behind this Welcome (route_game_now)
            if (host_game != kGameRemastered && as(&m) && m.w.status == kOk) {
                if (!as(&m2) || !m2.game_lobby) {
                    LOG_INFO("[coop] %s hosts in Dark Souls: Prepare to Die Edition but named no game lobby: not joining",
                             steam::persona(from).c_str());
                    m.w.status = kVersion;
                    m.w.invitation_size = 0;
                    guest_on_welcome(m.w, 0, kArrivalPoint);
                    break;
                }
                const int32_t type = m2.join_type ? m2.join_type : (g_invade ? -2 : -1);
                const int32_t flag = m2.join_flag;
                std::memset(m.w.invitation, 0, sizeof(m.w.invitation));
                std::memcpy(m.w.invitation, &type, 4);
                std::memcpy(m.w.invitation + 4, &flag, 4);
                std::memcpy(m.w.invitation + 8, &m2.game_lobby, 8);
                m.w.invitation_size = 16;
                steam::set_synthetic_lobby(m2.game_lobby, from);
                LOG_INFO("[coop] %s hosts in Dark Souls: Prepare to Die Edition: joining its game lobby %016llx (type "
                         "%d)", steam::persona(from).c_str(), static_cast<unsigned long long>(m2.game_lobby), type);
                guest_on_welcome(m.w, m.wait_s, arrival);
                break;
            }
            if (as(&m)) {
                guest_on_welcome(m.w, m.wait_s, arrival);
            } else if (as(&m.w)) {
                guest_on_welcome(m.w, 0, kArrivalPoint);  // a host of 1.2.0 or older
            }
            break;
        }
        case kState: {
            StateMsg m;
            if (from != g_host || !as(&m)) return;
            g_host_map = m.map;
            if (m.map != -1) rules::state().host_map = m.map;
            if (m.bonfire >= 0) g_host_bonfire = m.bonfire;
            rules::state().invader_present = m.invader_present != 0;
            g_host_coop_players = m.coop_players ? m.coop_players : 1;
            apply_host_rules(m.world_rules, m.infection != 0, m.taunt != 0);
            StateMore more{};
            if (as(&more) && more.net_rate != g_host_net_rate) {
                g_host_net_rate = more.net_rate;
                LOG_INFO("[coop] The host's network rate: %d updates a second", g_host_net_rate);
            }
            StateMore2 more2{};
            const bool seal = as(&more2) && more2.seal_fogs != 0;
            if (seal != g_host_seal_fogs) {
                g_host_seal_fogs = seal;
                LOG_INFO("[coop] The host's boss fogs %s while an invader is in the world (SealBossFogsDuringInvasions)",
                         g_host_seal_fogs ? "stay shut" : "stay open");
            }
            StateMore3 more3{};
            if (as(&more3)) {
                const int scaling[6] = {more3.scaling[0], more3.scaling[1], more3.scaling[2],
                                        more3.scaling[3], more3.scaling[4], more3.scaling[5]};
                world::set_host_scaling(scaling);
                g_host_scaling = true;
            }
            StateMore6 more6{};
            const bool vicinity = as(&more6) && more6.vicinity != 0;
            if (vicinity != g_host_vicinity) {
                g_host_vicinity = vicinity;
                LOG_INFO("[coop] The host's enemy scaling: %s", vicinity ? "by vicinity (VicinityScaling)"
                                                                          : "for the whole session");
            }
            StateMore5 more5{};
            const int bloody = as(&more5) ? std::min<int>(more5.bloody, kMaxBloody) : 0;
            if (bloody != g_host_bloody) {
                LOG_INFO("[coop] The host's Bloody Marys: %d -> %d", g_host_bloody, bloody);
                g_host_bloody = bloody;
            }
            StateMore4 more4{};
            const bool takes = as(&more4) && more4.guest_homeward != 0;
            if (takes != g_host_homeward) {
                g_host_homeward = takes;
                LOG_INFO("[coop] The host's game %s our Homeward Bones, Darksign and Homeward miracle",
                         takes ? "takes" : "does not take");
            }
            break;
        }
        case kBulletAim: {
            BulletAimMsg m{};
            if (!as(&m)) return;
            aimsync::on_aim(from, m.aim);
            break;
        }
        case kLizardsBack: {
            constexpr size_t kAt = sizeof(Header) + 1;
            if (g_invade || g_role != Role::Guest || from != g_host || size < kAt) return;
            LizardsMsg m{};
            std::memcpy(&m, data, (std::min)(static_cast<size_t>(size), sizeof(m)));
            const size_t n = (std::min)({static_cast<size_t>(m.count), static_cast<size_t>(32), (size - kAt) / 4});
            rules::lizards_return(m.entity, n, "the host's word: a rest or a respawn with no one within sight");
            break;
        }
        case kLizards: {
            constexpr size_t kAt = sizeof(Header) + 1;
            if (g_invade || peer_is_invader(from) || size < kAt || world::local_dead() || game::loading()) return;
            LizardsMsg m{};
            std::memcpy(&m, data, (std::min)(static_cast<size_t>(size), sizeof(m)));
            const size_t n = (std::min)({static_cast<size_t>(m.count), static_cast<size_t>(32), (size - kAt) / 4});
            const PeerInfo* p = find_peer(from);
            rules::note_escaped_lizards(m.entity, n, p ? p->name.c_str() : "another player");
            break;
        }
        case kVagrantShow: {
            VagrantShowMsg m{};
            if (size < sizeof(Header) + 1 || from != g_host || g_role == Role::Host) return;
            std::memcpy(&m, data, (std::min)(static_cast<size_t>(size), sizeof(m)));
            vagrants::Spot list[8];
            size_t n = 0;
            for (size_t k = 0; k < m.count && k < 8; ++k) {
                if (sizeof(Header) + 1 + (k + 1) * 6 > size) break;
                list[n].entity = m.spots[k].entity;
                list[n].flags = m.spots[k].flags;
                ++n;
            }
            vagrants::set_host_spots(list, n);
            break;
        }
        case kInfo: {
            Info m;
            if (!as(&m)) return;
            PeerInfo* p = peer(from);
            m.name[sizeof(m.name) - 1] = 0;
            m.char_name[16] = 0;
            // 1.0.0 sends its Steam name here, 1.1.0 on the character name again; PeerInfo.name is the Steam name.
            if (text::widen(m.name) != m.char_name) p->name = m.name;
            p->soul_level = m.soul_level;
            p->deaths = m.deaths;
            p->map = m.map;
            std::memcpy(p->pos, m.pos, sizeof(p->pos));
            p->pos_at = now();
            p->ping_ms = m.ping_ms;
            p->invader = m.invader != 0;
            const bool dead = m.dead != 0;
            if (!dead && (p->dead || p->alive_since == 0)) p->alive_since = now();
            if (dead && !p->dead) {  // a death we had not heard of
                p->respawn = kRespawnNone;
                p->went_kept = false;
            }
            p->dead = dead;
            p->light = m.light;
            p->char_name = m.char_name;
            p->ceremony = motion::synced_anim(m.ceremony) ? m.ceremony : 0;
            InfoMore more{};
            const bool more_ok = as(&more);
            InfoMore2 more2{};
            if (as(&more2)) {
                if (more2.event_anim != 0) {
                    p->event_free_since = 0;
                } else if (p->event_anim != 0 || p->event_free_since == 0) {
                    p->event_free_since = now();
                }
                if (more2.event_anim == kReportLoading) {
                    if (p->away_since == 0) p->away_since = now();
                } else {
                    p->away_since = 0;
                }
                p->event_anim = more2.event_anim;
            }
            InfoMore3 more3{};
            p->bones = as(&more3) ? more3.bones : -1;
            InfoMore4 more4{};
            p->disguised = as(&more4) && more4.disguised != 0;
            if (as(&more4) && more4.max_players >= 4) p->max_players = more4.max_players;
            p->caps = as(&more4) ? more4.caps : 0;
            p->vow = as(&more4) ? more4.vow : 0;
            InfoMore6 more6{};
            p->look = as(&more6) ? more6.look : 0;
            // (A fellow guest's game, more6.game, was taken at the top: note_fellow_game.)
            if (as(&more6)) p->game = more6.game == kGameRemastered ? kGameRemastered : kGamePtde;  // edition_tag
            InfoMore7 more7{};
            if (as(&more7)) {
                bool sane = true;
                for (int k = 0; k < 8; ++k) sane = sane && more7.attrs[k] >= 1 && more7.attrs[k] <= 99;
                sane = sane && more7.attrs[8] >= 1 && more7.attrs[8] <= 802;
                if (sane) {
                    std::memcpy(p->attrs, more7.attrs, sizeof(p->attrs));
                    p->attrs_known = true;
                }
            }
            InfoMore5 more5{};
            if (as(&more5)) {
                p->floor_map = more5.floor_map;
                p->floor_index = more5.floor_index;
                p->floor_at = now();
            }
            p->boss_fight = more_ok && more.boss_fight != 0;
            p->team_respawn = more_ok && more.team_respawn != 0;
            if (more_ok && (more.respawn & kRespawnPhase) == kRespawnWent && g_role == Role::Guest && from == g_host) {
                g_host_went_at = now();
            }
            if (!dead) {
                p->respawn = kRespawnNone;
                p->went_kept = false;
            }
            if (more_ok) note_peer_respawn(p, more.respawn);
            // The reload phase (more.reset) is not taken from here: this report is unreliable, so one from before a
            // rest can come after it (kResetPhase).
            // A fallen player's gauge can outlast our own reload: only a standing teammate's fight is news here.
            if (more_ok && more.boss && !p->invader && !dead && !game::loading()) rules::note_teammate_boss(more.boss);
            p->last_seen = now();
            break;
        }
        case kArrived: {
            PlayerEvent m;
            if (!as(&m)) return;
            uint8_t role = size >= sizeof(ArrivedMsg) ? data[sizeof(PlayerEvent)] : 0;
            if (g_role == Role::Host) {
                if (m.who != from) return;
                name_event(&m);
                if (const PeerInfo* q = find_peer(from)) role = q->protector ? kRoleBlade : q->forest ? kRoleForest : 0;
                ArrivedMsg relay{};
                relay.e = m;
                relay.role = role;
                broadcast(relay, true, from);  // tell the other guests
                peer(from)->arrived_at = now();
                if (m.invader) {
                    // Our world's state for an invader too (2.8.0), as for a guest: what changed during its load.
                    send_world_globals(from);
                    send_world_flags(from);
                }
                if (!m.invader) {
                    send_world_globals(from);
                    send_world_flags(from);
                    send_live_drops(from);
                    send_bonfires(from);
                    // A guest of a version before free for all came into a world with it: back to no rules for all.
                    if (rules::state().world_rules == 3 && !guests_know_free_for_all()) {
                        rules::state().world_rules = 0;
                        say(kMsgRulesNeedsNew);
                        say(rules_text(0));
                        LOG_INFO("[coop] World rules back to 0: a guest who does not know free for all arrived");
                        g_last_state = 0;
                    }
                    g_world_sent.clear();  // what our world has, to the newcomer (and again to the others)
                    g_world_polled = 0;
                } else if (std::find(g_invaders_in.begin(), g_invaders_in.end(), from) == g_invaders_in.end()) {
                    g_invaders_in.push_back(from);  // its leave starts InvasionCooldown
                    ++g_fights_arrived;
                }
                g_npc_sent.clear();  // our NPC phantoms, to the newcomer at once
            } else if (from != g_host) {
                return;
            }
            if (m.who == steam::self()) return;
            if (g_role == Role::Guest && g_test_info_hold_ms.load() > 0) g_test_arrived[m.who] = now();
            if (g_role == Role::Guest && g_joined.insert(m.who).second) {
                LOG_INFO("[coop] The host says %s arrived: a member of our game's session once it is ours",
                         steam::persona(m.who).c_str());
            }
            unmark_lost(m.who);
            {
                // 2.8.0: the covenants' arrivals are named (the host knows them from the hello, the others from the
                // host's role byte): a blade comes to the co-op side's aid and hunts the invaders; a Forest Hunter
                // invades trespassers; the host whose world our Eye of Death cursed comes for vengeance.
                const PeerInfo* who = find_peer(m.who);
                const bool blade = (who && who->protector) || role == kRoleBlade;
                const bool forest = (who && who->forest) || role == kRoleForest;
                const auto cursed = g_cursed_by_us.find(m.who);
                const bool vengeance = m.invader && g_role == Role::Host && cursed != g_cursed_by_us.end() &&
                                       now() < cursed->second;
                const wchar_t* line = m.invader ? (vengeance ? kMsgVengeance : forest ? kMsgForestInvaded : kMsgInvaded)
                                      : blade   ? (g_invade ? kMsgBladeHunts : kMsgBladeCame)
                                                : kMsgJoined;
                say_arrival(m.who, line, event_name(m));  // "Zofrea2 [Remastered] has joined!" (say_arrival)
            }
            break;
        }
        case kWorldFlags: {
            // With the welcome (before the load) and on arrival; an invader's too (2.8.0: see host_answer).
            if (from != g_host || g_role != Role::Guest) return;
            if (g_step != Step::InWorld && g_step != Step::Joining && g_step != Step::Loading) return;
            on_world_flags(data + sizeof(Header), size - static_cast<uint32_t>(sizeof(Header)));
            break;
        }
        case kWorldGlobals: {
            if (from != g_host || g_role != Role::Guest) return;
            on_world_globals(data + sizeof(Header), size - static_cast<uint32_t>(sizeof(Header)));
            break;
        }
        case kDeadList: {
            if (g_invade || size <= sizeof(Header)) return;
            const bool from_host = g_role == Role::Guest && from == g_host;
            if (from_host || (g_role == Role::Host && !peer_is_invader(from))) {
                deadlist::note_list(from, from_host, data + sizeof(Header), size - sizeof(Header));
            }
            break;
        }
        case kHurtList: {
            if (g_invade || size <= sizeof(Header)) return;
            const bool from_host = g_role == Role::Guest && from == g_host;
            if (from_host || (g_role == Role::Host && !peer_is_invader(from))) {
                deadlist::note_hurt(from, from_host, data + sizeof(Header), size - sizeof(Header));
            }
            break;
        }
        case kNpcPhantoms: {
            if (g_role != Role::Guest || from != g_host || size < sizeof(Header) + 1) return;
            on_npc_phantoms(data, size);
            break;
        }
        case kNpcSummons: {
            if (g_role != Role::Host || peer_is_invader(from) || size < sizeof(Header) + 1) return;
            g_guest_npcs[from] = npc_list(data, size);
            summons::set_guest_summons(guests_npcs());
            break;
        }
        case kRest: {
            Simple m{};
            if (g_role == Role::None || !as(&m)) return;
            if (g_role == Role::Host) {
                // a guest rested: reset here and tell the other guests (with the rest's id)
                bloody_reset("a guest rested");
                host_lizards_back("a guest's rest");
                Simple r{};
                fill_header(&r, kRest);
                r.value = m.value;
                broadcast(r, true, from);
            } else if (from != g_host) {
                return;
            }
            g_rest_id = m.value;
            world::remote_rest();
            break;
        }
        case kResetPhase: {
            ResetPhase m{};
            if (!as(&m) || g_invade) return;
            PeerInfo* p = peer(from);
            p->reset = m.phase <= kResetReady ? m.phase : kResetNone;
            p->reset_rest = m.rest;
            break;
        }
        case kFlags: {
            if (size < sizeof(Header) + 2) return;
            FlagsMsg m{};
            std::memcpy(&m, data, std::min<size_t>(size, sizeof(m)));
            const int n = std::min<int>(m.count, kFlagsPerMsg);
            const bool from_guest = g_role == Role::Host;
            if (!from_guest && from != g_host) return;
            // An older guest's first seconds in our world: what its game set then it judged on its own copy, not yet
            // ours. A guest of 1.4.0 holds that back itself and lets go 2 s after our map flags reached it: its first
            // real flags come about 2 s and a round trip after we sent them, inside these 3 s, so they are not
            // dropped here (Grok d6d05cb9). An unknown version counts as older.
            if (from_guest) {
                const PeerInfo* p = nullptr;
                for (const auto& q : g_peers) p = q.id == from ? &q : p;
                if (p && p->arrived_at > 0 && now() - p->arrived_at < 3.0 &&
                    compare_versions(p->mod, kHoldsCopyVersion) < 0) {
                    static int early = 0;
                    if (++early <= 20) {
                        LOG_INFO("[coop] %d flag change(s) from %s not taken: sent in their first 3 s in our world",
                                 n, steam::persona(from).c_str());
                    }
                    return;
                }
            }
            static int flag_lines = 0;
            for (int i = 0; i < n; ++i) {
                if (++flag_lines <= 300) {
                    LOG_INFO("[coop] flag %d %s: from %s", m.f[i].id, m.f[i].on ? "on" : "off",
                             steam::persona(from).c_str());
                }
                // A bell rung or a boss defeated in another player's game while we are in the session: its
                // achievement for us too, wherever we stand (not as an invader: achievements.cpp witnessed).
                const bool award = m.f[i].on && !g_invade && achievements::witnessed_award(m.f[i].id) &&
                                   !game::flag(m.f[i].id);
                rules::apply_remote_flag(m.f[i].id, m.f[i].on != 0);
                if (award && game::flag(m.f[i].id)) {
                    achievements::witnessed(m.f[i].id, steam::persona(from).c_str());
                }
            }
            if (from_guest) broadcast_raw(data, size, true, from);  // pass a guest's progress on
            break;
        }
        case kDead: {
            PlayerEvent m;
            if (!as(&m)) return;
            if (g_role == Role::Host) {
                if (m.who != from) return;
                name_event(&m);
                broadcast(m, true, from);
            } else if (from != g_host) {
                return;
            }
            // A fallen invader's team lost after their fall (invasion_team_lost): the outcome only.
            if (m.invader && m.lost == kLostLater) {
                if (!g_invade && g_cfg.invasion_rewards) {
                    LOG_INFO("[coop] The invasion of %s is repelled (they had fallen before): a reward for us",
                             utf8(event_name(m)).c_str());
                    ++g_repelled;
                    g_repelled_at = now();
                }
                break;
            }
            if (g_role == Role::Host && m.invader) ++g_fights_fallen;  // the census (ptdesc_fights)
            // A blade of the Darkmoon who falls gives the world no Bloody Mary (2.8.0, the user's rule): it came to
            // help, and goes home once it stands again (protect_tick).
            const PeerInfo* fallen = find_peer(m.who);
            if (g_role == Role::Host && !m.invader) {
                if (fallen && fallen->protector) {
                    LOG_INFO("[coop] %s fell as a blade of the Darkmoon: no Bloody Mary for the world",
                             utf8(event_name(m)).c_str());
                } else {
                    bloody_add(utf8(event_name(m)).c_str());
                }
            }
            if (PeerInfo* p = peer(m.who)) {
                p->dead = true;
                p->respawn = kRespawnNone;  // a new death: its respawn has not reached the warp yet
                p->went_kept = false;
                ++p->death_events;  // their character here gets rebuilt (party::tick)
            }
            say(fmt(m.invader ? kMsgInvaderDied : kMsgDied, event_name(m)));
            // We invade and the last co-op player fell (the host alone is not enough while a guest stands).
            if (invasion_undecided() && coop_team_down()) invasion_won();
            // An invader's death that lost its invasion (its game decides): the co-op team won, fallen players too.
            if (m.invader && m.lost && !g_invade && g_cfg.invasion_rewards) {
                LOG_INFO("[coop] The invasion of %s is repelled: a reward for us", utf8(event_name(m)).c_str());
                ++g_repelled;
                g_repelled_at = now();
            }
            break;
        }
        case kTeamRespawn: {
            Simple m;
            if (!as(&m) || g_invade || (g_role == Role::Guest && from != g_host)) return;
            // Every death's warp says it went (note_respawn_went); only a wipe waits on it.
            if (g_role == Role::Guest && (m.value & kRespawnPhase) == kRespawnWent) g_host_went_at = now();
            PeerInfo* p = peer(from);
            const uint32_t was = p->respawn;
            note_peer_respawn(p, m.value);
            if (p->respawn != was && (p->respawn == kRespawnWaiting || g_respawn_waiting)) {
                LOG_INFO("[coop] %s: %s's respawn %s",
                         g_reset != kResetNone || g_reset_hold ? "Lost boss fight" : "Team wipe",
                         steam::persona(from).c_str(), p->respawn == kRespawnWaiting ? "waits" : "went");
            }
            break;
        }
        case kBonfireWarp: {
            BonfireMsg m;
            if (from != g_host || !as(&m) || g_step != Step::InWorld || g_invade || m.bonfire < 0) return;
            g_travel_asked = 0;
            g_homeward_asked = 0;   // the host's warp goes instead of any Homeward trip of ours
            g_follow_bonfire = -1;  // the host's latest trip is the one followed
            g_follow_travel = m.bonfire;
            g_follow_told = 0;
            guest_travel_tick();
            break;
        }
        case kTravel: {
            TravelMsg m{};
            if (g_role != Role::Host || g_step != Step::Hosting || !as(&m) || peer_is_invader(from)) return;
            host_travel_request(from, m);
            break;
        }
        case kHomewardAsk: {
            Simple m{};
            if (g_role != Role::Host || g_step != Step::Hosting || !as(&m) || peer_is_invader(from) || !admitted(from) ||
                m.value > kHomeMiracle) {
                return;
            }
            start_homeward(static_cast<HomewardKind>(m.value), from);
            break;
        }
        case kTravelAnswer: {
            Simple m{};
            if (g_role != Role::Guest || from != g_host || g_invade || !as(&m)) return;
            g_travel_asked = 0;
            // Our Homeward ask stays open while its trip waits for the host's menu; any other answer closes it.
            if (m.value == kTravelWaiting) {
                g_homeward_waits = g_homeward_asked > 0;
            } else {
                g_homeward_asked = 0;
            }
            const std::wstring host_name = shown_name(*peer(g_host));
            LOG_INFO("[coop] The host answered our travel or Homeward request: %u", m.value);
            switch (m.value) {
                case kTravelNoBone: {
                    // The host names who has none (TravelAnswerMsg). When it names us, its count of our bones is out of
                    // date: the rule is said without a name.
                    TravelAnswerMsg full{};
                    std::wstring who;
                    if (as(&full) && full.who != steam::self()) {
                        for (const auto& p : g_peers) {
                            if (p.id == full.who) who = shown_name(p);
                        }
                    }
                    say(who.empty() ? std::wstring(kMsgNoBoneAnyone) : fmt(kMsgNoBone, who));
                    break;
                }
                case kTravelWaiting: say(fmt(kMsgTravelWaiting, host_name)); break;
                case kTravelBossFight: say(travel_hold_text(kHoldBossFight)); break;
                case kTravelNoVessel: say(kMsgTravelNoVessel); break;
                case kTravelNotThere: say(kMsgTravelNotThere); break;
                case kTravelTimedOut: say(kMsgTravelTimedOut); break;
                case kTravelInvader: say(travel_hold_text(kHoldInvader)); break;
                case kTravelMateDown: say(travel_hold_text(kHoldMateDown)); break;
                case kTravelReload: say(travel_hold_text(kHoldReload)); break;
                default: say(kMsgTravelBusy); break;
            }
            break;
        }
        case kHostWorld: {
            if (g_role != Role::Guest || from != g_host || g_invade || size < offsetof(HostWorldMsg, key)) return;
            HostWorldMsg m{};
            std::memcpy(&m, data, std::min<size_t>(size, sizeof(m)));
            const size_t fit = (size - offsetof(HostWorldMsg, key)) / sizeof(int32_t);
            const size_t n = std::min<size_t>({m.keys, fit, static_cast<size_t>(kHostKeysMax)});
            std::vector<int32_t> keys(m.key, m.key + n);
            if (!g_host_world_known || keys != g_host_keys) {
                LOG_INFO("[coop] The host's world: key items %s, Lordvessel %s, warp bonfires %05X", key_text(keys).c_str(),
                         m.lordvessel ? "yes" : "no", m.warps);
            }
            g_host_world_known = true;
            g_host_keys = keys;
            rules::set_host_world(true, m.lordvessel != 0, m.warps);
            g_keys_polled = 0;  // carry the keys at the next look
            break;
        }
        case kHomeward: {
            HomewardMsg m{};  // a 1.2.0 host sends the BonfireMsg part only: its bone, at no cost to us
            if (size < sizeof(BonfireMsg)) return;
            std::memcpy(&m, data, std::min<size_t>(size, sizeof(m)));
            if (from != g_host || g_step != Step::InWorld || g_invade || m.bonfire < 0) return;
            const bool miracle = size >= sizeof(HomewardMsg) && !m.darksign && !m.bone;
            if (m.darksign) {
                LOG_INFO("[coop] The host's Darksign: %d souls and %d humanity lost", game::souls(), game::humanity());
                game::set_souls(0);
                game::set_humanity(0);
            } else if (m.bone && !game::in_game()) {
                g_bone_owed = true;
                LOG_INFO("[coop] The host's Homeward Bone came while we load: ours is taken once we stand");
            } else if (m.bone) {
                const int taken = items::take(kHomewardBone, 1);
                LOG_INFO("[coop] The host's Homeward Bone: %d of ours taken (%d left)", taken,
                         items::count(kHomewardBone));
            }
            // A fallen guest follows once back on their feet. A death held for a boss fight would wait for a fight
            // that our own body keeps on screen (the gauge stays while we lie in the arena): it goes ahead now.
            if (world::local_dead() || spectate::holding() || world::in_limbo()) {
                spectate::trip_release();
                world::trip_release();
            }
            say(m.darksign ? kMsgDarksignOut : miracle ? kMsgMiracleOut : kMsgHostWarpOut);
            g_travel_asked = 0;    // our own travel request is answered by this trip
            g_homeward_asked = 0;  // and so is our Homeward ask
            g_follow_travel = -1;  // the host's latest trip is the one followed
            g_follow_told = 0;
            g_follow_bonfire = m.bonfire;
            g_follow_at = now() + 3.0;
            break;
        }
        case kBonfires: {
            if (from != g_host || g_role != Role::Guest || g_invade) return;
            world::set_host_bonfires(data + sizeof(Header), size - static_cast<uint32_t>(sizeof(Header)));
            break;
        }
        case kBossSouls: {
            BossSoulsMsg m;
            if (!as(&m) || g_invade) return;
            if (g_role == Role::Host) {
                if (peer_is_invader(from)) return;
                broadcast_coop(m, from);
            } else if (from != g_host) {
                return;
            }
            LOG_INFO("[coop] %s's game paid boss %d's %u souls", steam::persona(from).c_str(), m.flag, m.souls);
            world::remote_boss_souls(static_cast<int>(m.souls), m.flag);
            boss_felled(m.flag);
            break;
        }
        case kBonfireKindle: {
            BonfireMsg m;
            if (!as(&m) || g_role != Role::Host || peer_is_invader(from)) return;
            LOG_INFO("[coop] %s kindled bonfire %d of our world", peer(from)->name.c_str(), m.bonfire);
            world::kindle_for_guest(m.bonfire);
            break;
        }
        case kBonfireLit: {
            BonfireMsg m;
            if (!as(&m)) return;
            if (g_role == Role::Host) {
                if (peer_is_invader(from)) return;
                broadcast_coop(m, from);
            } else if (from != g_host || g_invade) {
                return;
            }
            rules::remote_bonfire_lit(m.bonfire);
            break;
        }
        case kAnimDone: {
            AnimDoneMsg m;
            if (!as(&m) || peer(from)->invader) return;
            if (g_role == Role::Host) {
                broadcast(m, true, from);
            } else if (from != g_host) {
                return;
            }
            if (!g_invade) rules::remote_anim_done(m.entity, m.anim);
            break;
        }
        case kItemDrop: {
            ItemDropMsg m;
            if (!as(&m) || peer(from)->invader || g_invade) return;
            if (g_role == Role::Host) {
                if (m.origin != from || !admitted(from)) return;
                broadcast(m, true, from);
            } else if (from != g_host || g_step != Step::InWorld) {
                return;
            }
            itemshare::Drop d;
            d.origin = m.origin;
            d.seq = m.seq;
            d.map = m.map;
            std::memcpy(d.entry, m.entry, sizeof(d.entry));
            itemshare::remote_drop(d);
            break;
        }
        case kItemClaim: {
            ItemKeyMsg m;
            if (!as(&m) || g_role != Role::Host || peer(from)->invader || !admitted(from)) return;
            itemshare::remote_claim(from, m.origin, m.seq);
            break;
        }
        case kItemTaken: {
            ItemTakenMsg m;
            if (!as(&m) || g_role != Role::Guest || from != g_host || g_invade) return;
            itemshare::remote_taken(m.origin, m.seq, m.taker);
            break;
        }
        case kEventLead: {
            EventLeadMsg m;
            if (!as(&m) || peer(from)->invader) return;
            if (g_role == Role::Host) {
                m.leader = from;
                broadcast(m, true, from);
            } else if (from != g_host) {
                return;
            }
            if (!g_invade) rules::remote_event_lead(m.handle, m.entity, m.anim, m.start != 0, m.leader);
            break;
        }
        case kNpcTalk: {
            NpcTalkMsg m;
            if (!as(&m)) return;
            if (g_role == Role::Host) {
                broadcast(m, true, from);
            } else if (from != g_host || g_step != Step::InWorld) {
                return;
            }
            if (m.kind > talk::kStart) return;
            talk::remote(m.talk, m.line, m.row, m.a2, m.a3, static_cast<talk::Kind>(m.kind));
            break;
        }
        case kCutFollow: {
            CutFollowMsg m;
            if (!as(&m) || peer(from)->invader) return;
            if (g_role == Role::Host) {
                broadcast(m, true, from);
            } else if (from != g_host) {
                return;
            }
            if (g_invade || (g_role == Role::Guest && g_step != Step::InWorld)) return;
            {
                const uint32_t here = static_cast<uint32_t>(game::map_id()) & 0xFFFF0000u;
                if (m.from != -1 && here != static_cast<uint32_t>(m.from)) {
                    LOG_INFO("[coop] %s arrived in map %08X by cutscene from map %08X; we are in %08X and stay",
                             steam::persona(from).c_str(), m.map, m.from, here);
                    return;
                }
            }
            LOG_INFO("[coop] %s arrived in map %08X by cutscene (point %d, bonfire %d): we follow",
                     steam::persona(from).c_str(), m.map, m.point, m.bonfire);
            g_cut_follow_map = m.map;
            g_cut_follow_point = m.point;
            g_cut_follow_bonfire = m.bonfire;
            g_cut_hint_map = m.map;
            g_cut_hint_bonfire = m.bonfire;
            // Our own copy of the cutscene may still bring us (the host's game ran the crow's warp on itself once,
            // a second behind the guest): give it a few seconds. The next time it only played the guest's flight
            // and never moved the host (2026-10-13 13:42), so it does not get the last word.
            g_cut_follow_at = now() + (g_cut_map == m.map ? 5.0 : 1.0);
            g_cut_end_told = false;
            break;
        }
        case kBye: {
            if (from == g_host && g_role == Role::Guest) {
                // Already on the way home (1.6.0: the host's group invades, and its kGroupGo came just before): the
                // trip goes on as it is, with its own line, not a second one.
                if (g_step != Step::GoingHome) guest_go_home(kMsgHostClosed, "the host closed the session");
            } else if (g_role == Role::Host && find_peer(from)) {
                // Only from a player who knocked or came in: in another world's lobby to ask for a group's places
                // (1.6.0), our game hears that world's players leave it too.
                steam::close(from);
                const PeerInfo* p = peer(from);
                PlayerEvent e = player_event(kLeft, from, p->invader, utf8(shown_name(*p)));
                broadcast(e, true, from);
                say(fmt(p->invader ? kMsgInvaderLeft : kMsgLeft, shown_name(*p)));
                g_peers.erase(std::remove_if(g_peers.begin(), g_peers.end(),
                                             [from](const PeerInfo& q) { return q.id == from; }),
                              g_peers.end());
                set_admitted(from, false);
            }
            break;
        }
        case kSign: {
            SignFloorMsg x{};
            if (!as(&x.m) || g_role == Role::None) return;
            const SignMsg& m = x.m;
            if (!as(&x) || x.tag != kSignFloorTag) {
                x.floor_map = -1;
                x.floor_index = -1;
                x.tag = kSignFloorTag;  // passed on with the floor unknown
            }
            if (g_role == Role::Host) {
                if (peer_is_invader(from) || m.owner != from) return;
                broadcast_coop(x, from);
                send_to_invaders(x, from);  // an invader's Death Knell may go to it too (1.5.0)
            } else if (from != g_host) {
                return;
            }
            on_sign(from, m, x.floor_map, x.floor_index);
            break;
        }
        case kNear: {
            if (from == steam::self() || peer_is_invader(from)) return;
            on_near(from, data, size);
            break;
        }
        case kKnellPrice: {
            KnellPriceMsg m;
            if (!as(&m) || g_role != Role::Host || peer_is_invader(from)) return;
            const PeerInfo* p = peer(from);
            const std::string who = p && !p->char_name.empty() ? utf8(p->char_name) : steam::persona(from);
            bloody_add(who.c_str(), m.sign ? "rang the Death Knell to a summon sign" : "rang the Death Knell", true);
            break;
        }
        case kLeft: {
            PlayerEvent m;
            if (from != g_host || g_role != Role::Guest || !as(&m) || m.who == steam::self()) return;
            flush_untagged_arrival(m.who);
            say(fmt(m.lost ? (m.invader ? kMsgInvaderLost : kMsgLost) : (m.invader ? kMsgInvaderLeft : kMsgLeft),
                    event_name(m)));
            const uint64_t who = m.who;
            g_peers.erase(std::remove_if(g_peers.begin(), g_peers.end(),
                                         [who](const PeerInfo& q) { return q.id == who; }),
                          g_peers.end());
            test_forget(who);
            // Steam keeps a lost player in the lobby for a while: stop sending to them as the host does.
            if (m.lost && !is_lost(who)) g_lost.push_back(who);
            break;
        }
        case kGait: {
            // An older version's message has the gait alone.
            if (size < kGaitMsgOldSize || g_role == Role::None) return;
            GaitMsg m{};
            std::memcpy(&m, data, size < sizeof(m) ? kGaitMsgOldSize : sizeof(m));
            PeerInfo* p = peer(from);
            p->gait = m.gait;
            p->walk_stick = size < sizeof(m) ? -1 : m.walk_stick;
            p->gait_at = now();
            // A PTDE player's update (type 1) has no movement class: the translator takes it from here (D37; every
            // game sends its gait at least twice a second, so one the translator took on late has it within 0.5 s).
            crossplay::peer_gait(from, m.gait);
            break;
        }
        case kAnim: {
            AnimMsg m;
            if (!as(&m) || g_role == Role::None || game::loading()) return;
            PeerInfo* p = peer(from);
            p->anim_at = now();
            if (m.kind == motion::kHold || m.kind == motion::kRelease) {
                const uintptr_t chr = chr_of_peer(from);
                const bool on = m.kind == motion::kHold;
                const bool done = chr && motion::hold_anims(chr, on);
                const auto held = g_knell_held.find(from);
                if (on && done) {
                    g_knell_held[from] = KnellHeld{chr, now()};
                } else if (!on && !chr && held != g_knell_held.end()) {
                    held->second.release = true;  // let go once their character is here again (knell_held_tick)
                } else if (chr && held != g_knell_held.end()) {
                    g_knell_held.erase(held);  // let go on their character, or a hold that failed on it
                }
                static int lines = 0;
                if (++lines <= 120) {
                    LOG_INFO("[coop] %s: knell crouch %s%s", p->name.c_str(), on ? "held" : "let go",
                             done ? " on their character" : chr ? " (FAILED on their character)" : " (their character is not here)");
                }
                break;
            }
            if (m.kind == 0) {
                if (!motion::synced_anim(m.anim) && !motion::knell_arrival_anim(m.anim)) return;
                p->ceremony = m.loop && motion::synced_anim(m.anim) ? m.anim : 0;
            } else {
                p->ceremony = 0;
            }
            const uintptr_t chr = chr_of_peer(from);
            const bool knell = m.kind == 0 && !motion::synced_anim(m.anim) && motion::knell_arrival_anim(m.anim);
            static int lines = 0;
            if (++lines <= 200) {
                LOG_INFO("[coop] %s: %s animation %s %d%s%s", p->name.c_str(), knell ? "knell" : "bonfire",
                         m.kind == 0 ? "start" : "stop", m.kind == 0 ? m.anim : 0, m.kind == 0 && m.loop ? " (loop)" : "",
                         chr ? "" : knell ? " (waiting for their character here)" : " (their character is not here)");
            }
            if (knell) {
                knell_anim_came(from, m.anim, m.loop);  // once their character here can take it
                break;
            }
            g_knell_waits.erase(from);  // a bonfire animation of theirs comes after it
            if (chr) motion::play_remote_anim(chr, motion::Anim{m.kind, m.anim, m.loop});
            break;
        }
        case kPing: {
            Simple m;
            // Only for players in the session: answering everyone kept a player woken from sleep in a world that had
            // dropped them (2026-10-14).
            if (!as(&m) || (g_role == Role::Host && !admitted(from))) return;
            m.h.type = kPong;
            send_to(from, m, false);
            break;
        }
        case kSentHome: {
            if (from != g_host || g_role != Role::Guest || !g_invade) return;
            if (world::local_dead()) {
                // Fallen and spectating another invader: the death goes ahead and takes us home, and the invasion has
                // no outcome (no "failed", no Humanity for the co-op team).
                g_invade_lost = true;
                spectate::trip_release();
                say(kMsgDarksignInvader);
                LOG_INFO("[coop] The host's Darksign while we were down: our death goes ahead and takes us home");
                break;
            }
            guest_go_home(kMsgDarksignInvader, "the host's Darksign sent us home");
            break;
        }
        case kDropped: {
            if (from != g_host || g_role != Role::Guest || (g_step != Step::InWorld && g_step != Step::Loading)) return;
            guest_go_home(kMsgHostLost, "the host dropped us after our connection went quiet");
            break;
        }
        case kPong: {
            Simple m;
            if (!as(&m) || m.value == 0) return;
            PingOut& out = g_pings[m.value % kPingSlots];
            if (out.seq != m.value || out.to != from) return;  // not ours, or answered already
            // Timed with the performance counter: GetTickCount jumps by about 15 ms, so a fast reply read as 0.
            LARGE_INTEGER now_q{}, freq{};
            QueryPerformanceCounter(&now_q);
            QueryPerformanceFrequency(&freq);
            const int64_t delta = now_q.QuadPart - out.qpc;
            out = PingOut{};
            if (delta <= 0 || freq.QuadPart <= 0) return;
            const int64_t ms64 = (delta * 1000) / freq.QuadPart;
            if (ms64 >= 10000) return;
            const int ms = ms64 < 1 ? 1 : static_cast<int>(ms64);
            if (g_role == Role::Guest && from == g_host) g_ping_ms = ms;
            for (auto& p : g_peers) {
                if (p.id != from) continue;
                p.rtt_ms = ms;
                p.rtt_at = now();
                if (p.rtt_min < 0 || ms < p.rtt_min) p.rtt_min = ms;
                if (ms > p.rtt_max) p.rtt_max = ms;
            }
            break;
        }
        // Group invasions (1.6.0).
        case kGroupAsk: {
            // From 2.9.0 GroupAskMore. An older ask with our protocol came from a test build of ours: Remastered only.
            GroupAskMore m{};
            if (size < sizeof(m.ask)) return;
            std::memcpy(&m, data, size < sizeof(m) ? size : sizeof(m));
            if (size < sizeof(m)) {
                m.game = kGameRemastered;
                m.remastered = 0xFF;
            }
            group_on_ask(from, m);
            break;
        }
        case kGroupAnswer: {
            GroupAnswerMsg m{};
            if (!as(&m)) return;
            group_on_answer(from, m);
            break;
        }
        case kKnellSpy: {
            KnellSpyMsg m{};
            if (!as(&m) || g_invade) return;
            // The invaded host is on Step::Hosting (Step::InWorld is a guest's step): it shows the notice when it is
            // the one watched, or passes it to the watched guest.
            if (g_role == Role::Host && g_step == Step::Hosting) {
                const PeerInfo* by = peer(from);
                if (!by || !by->invader || !admitted(from)) return;
                if (m.target == steam::self()) {
                    knell_spied(from);
                } else if (const PeerInfo* t = peer(m.target); t && !t->invader && admitted(m.target)) {
                    m.watcher = from;
                    send_to(m.target, m);
                }
            } else if (g_role == Role::Guest && g_step == Step::InWorld && from == g_host && m.target == steam::self()) {
                knell_spied(m.watcher);
            }
            break;
        }
        case kPraise: {
            PraiseMsg m{};
            if (!as(&m) || g_invade || m.who == steam::self()) return;
            if (g_role == Role::Host) {
                if (m.who != from || peer_is_invader(from) || !admitted(from)) return;
                broadcast_coop(m, from);
            } else if (g_role != Role::Guest || from != g_host || g_step != Step::InWorld) {
                return;
            }
            const PeerInfo* p = peer(m.who);
            jolly::remote_praise(m.who, chr_of_peer(m.who), p ? shown_name(*p) : std::wstring());
            break;
        }
        case kLoopPhase: {
            LoopPhaseMsg m{};
            if (!as(&m) || m.count > 8 || !game::in_game() || game::loading()) return;
            const int here = game::map_id();
            if (here == -1 || (static_cast<uint32_t>(here) & 0xFFFF0000u) != m.map || map_leader(m.map) != from) return;
            const PeerInfo* by = find_peer(from);
            // The time it took to get here: half our round trip to them (an older measure counts as 50 ms).
            const double late = by && by->rtt_ms >= 0 && now() - by->rtt_at < 60.0 ? by->rtt_ms / 2000.0 : 0.05;
            const std::string who = by ? by->name : steam::persona(from);
            for (int i = 0; i < m.count; ++i) {
                rules::set_loop_phase(m.e[i].entity, m.e[i].time + static_cast<float>(late), m.e[i].duration,
                                      who.c_str());
            }
            break;
        }
        case kLiftLever: {
            LiftLeverMsg m{};
            if (!as(&m) || g_invade || !peer_is_invader(from)) return;
            LOG_INFO("[coop] %s pulled lever %d", steam::persona(from).c_str(), static_cast<int>(m.objact));
            rules::invader_pulled_lever(m.objact);
            break;
        }
        case kRevenge: {
            RevengeMsg m{};
            if (!as(&m) || !g_invade || g_role != Role::Guest) return;
            const PeerInfo* by = find_peer(from);
            if (!by || by->invader) return;
            const std::string who = utf8(shown_name(*by));
            if (m.state == kRevengeAsking) {
                g_revenge_asks[from] = now();
                LOG_INFO("[coop] %s's Revenge Request asks whether to indict us: a trip home waits for the answer "
                         "(%.0f s at most)",
                         who.c_str(), kRevengeWait);
            } else if (m.state == kRevengeIndicted || m.state == kRevengeNotIndicted) {
                g_revenge_asks.erase(from);
                if (m.state == kRevengeIndicted) {
                    indicted(shown_name(*by));
                } else {
                    LOG_INFO("[coop] %s did not indict us", who.c_str());
                }
            }
            break;
        }
        case kCurse: {
            CurseMsg m{};
            if (!as(&m)) return;
            // The answer to our own Eye of Death's knock (we host; that world's host is not in our session), on time
            // or after we moved on (2.9.0): minutes 0, refused. The first world cursed keeps ours open (force_open).
            if (knock_answer(from, m.minutes)) break;
            if (m.who == steam::self() && !admitted(from)) {
                // An answer names us (a knock names its sender): never a knock on our own world.
                LOG_INFO("[coop] Eye of Death: an answer from %s's world, which we no longer wait for (%u minute(s))",
                         steam::persona(from).c_str(), m.minutes);
                break;
            }
            if (g_role == Role::Host) {
                // A Gravelord Servant's knock (in our lobby only to curse): our world is cursed, and everyone in it
                // is told. Our own guests' eyes curse other worlds now, from their own open world (2.8.0 test builds
                // sent theirs here: refused).
                const bool member = admitted(from);
                const PeerInfo* by = find_peer(from);
                const std::wstring name = member && by ? shown_name(*by) : text::widen(steam::persona(from));
                // A refusal is answered too (minutes 0): the one who used the eye keeps it, and does not wait.
                const auto refuse = [&]() {
                    m.minutes = 0;
                    m.who = from;
                    if (!member) steam::accept(from);
                    send_to(from, m);
                };
                if (member || g_step != Step::Hosting) {
                    LOG_INFO("[coop] %s used an Eye of Death on this world: refused (%s)", utf8(name).c_str(),
                             member ? "one of our session" : "not hosting");
                    refuse();
                    break;
                }
                // The same Gravelord Servant knocking again (2.9.0: its session failed before our answer got there,
                // and its knock came again once the session was back): the curse it laid is the answer still, not a
                // refusal that gives its eye back while our world stays cursed.
                if (from == g_curse_by && g_curse_until > now()) {
                    m.minutes = static_cast<uint8_t>(std::max(1.0, std::ceil((g_curse_until - now()) / 60.0)));
                    m.who = from;
                    LOG_INFO("[coop] %s's Eye of Death knocked again: our world is cursed by it, %u minute(s) still",
                             utf8(name).c_str(), m.minutes);
                    steam::accept(from);
                    send_to(from, m);
                    break;
                }
                // One curse at a time, and none for as long again after it has passed.
                if (now() < g_nito_quiet_until || curse_end() > 0) {
                    LOG_INFO("[coop] %s's Eye of Death knocked: this world was cursed lately, not again yet",
                             utf8(name).c_str());
                    refuse();
                    break;
                }
                g_nito_quiet_until = now() + 2.0 * 60.0 * kCurseMinutes;
                curse_for(60.0 * kCurseMinutes, name, false);
                g_curse_by = from;
                penalties_save();
                m.minutes = static_cast<uint8_t>(kCurseMinutes);
                m.who = from;
                broadcast(m);
                steam::accept(from);
                send_to(from, m);  // the answer: cursed, for so long
            } else if (from == g_host && m.minutes) {
                // The host's world, where we stand, is cursed (its state says so too).
                say(kMsgCurseFarHost);
                say(fmt(kMsgCurseLasts, std::to_wstring(m.minutes)));
            }
            break;
        }
        case kGroupComing: {
            Simple m{};
            if (!as(&m) || g_role != Role::Guest || g_invade || from != g_host || g_step != Step::InWorld) return;
            const int n = static_cast<int>(std::min<uint32_t>(m.value, 255));
            LOG_INFO("[coop] Our host warns: a group of %d invaders is coming in", n);
            if (n >= 2) say(fmt(kMsgGroupComing, std::to_wstring(n)));
            break;
        }
        case kGroupSearch: {
            GroupSearchMsg m{};
            if (!as(&m) || g_role != Role::Guest || g_invade || from != g_host || g_step != Step::InWorld) return;
            const PeerInfo* p = peer(from);
            say(fmt(m.searching ? kMsgGroupSearchMate : kMsgGroupNoneMate, shown_name(*p)));
            LOG_INFO("[coop] Our host's search for a world our group of %u can invade %s", m.size,
                     m.searching ? "began" : "found none");
            break;
        }
        case kGroupGo: {
            GroupGoMsg m{};
            if (!as(&m)) return;
            group_on_go(from, m);
            break;
        }
        case kGroupOff: {
            if (g_group.phase == GroupPhase::None || g_group.lead || from != g_group.leader) return;
            g_group.heard_at = now();
            group_on_off();
            break;
        }
        case kGroupBack: {
            GroupBackMsg m{};
            if (!as(&m) || g_group.phase == GroupPhase::None || g_group.lead || from != g_group.leader) return;
            g_group.heard_at = now();  // lobby 0: the host is still out, and we wait on
            if (!m.lobby) return;
            if (g_group.back != m.lobby) {
                LOG_INFO("[coop] Group invasion: %s's world is open again (lobby %016llx)",
                         steam::persona(from).c_str(), static_cast<unsigned long long>(m.lobby));
            }
            g_group.back = m.lobby;
            break;
        }
        case kGroupHere: {
            if (!g_group.lead || g_group.phase == GroupPhase::None || !in_group(from)) return;
            g_group.member_heard[from] = now();
            break;
        }
        default:
            break;
    }
}

void send_rest() {
    if (g_role == Role::Host) {
        bloody_reset("we rested");
        host_lizards_back("our rest");
    }
    if (g_role == Role::None || !g_lobby) return;
    static uint32_t n = 0;
    g_rest_id = static_cast<uint32_t>(GetTickCount64()) * 2654435761u ^ static_cast<uint32_t>(steam::self()) ^ ++n;
    if (!g_rest_id) g_rest_id = 1;
    Simple r{};
    fill_header(&r, kRest);
    r.value = g_rest_id;
    if (g_role == Role::Host) {
        broadcast(r);
    } else if (g_host && g_step == Step::InWorld && !g_invade) {
        send_to(g_host, r);
    }
}

void send_death() {
    g_respawn = kRespawnNone;
    if (g_role == Role::Host && !g_invade) bloody_add("we");
    if (g_role == Role::Host && forced_open() && invaders_here(0) > 0) penalties_served();
    if (g_role == Role::None || !g_lobby) return;
    const bool undecided = invasion_undecided();
    const bool team_waits = undecided && team_invasion_host() && invader_teammate_standing();
    const bool lost_invasion = undecided && !team_waits;
    if (lost_invasion) {
        g_invade_lost = true;
        LOG_INFO("[coop] We fell while invading: invasion failed");
        say(kMsgBreakInFailed);
    } else if (team_waits) {
        g_team_fell = true;
        LOG_INFO("[coop] We fell while invading; another invader stands: the invasion is not decided yet");
    }
    // The death debuff (Remastered Seamless Co-op): a Crimson Blossom per death in a session, up to five. It is given
    // when the respawn warp goes and the reload keeps the world (world::keep_dead_on_reload).
    PlayerEvent e = player_event(kDead, steam::self(), g_invade, utf8(own_name()));
    e.lost = lost_invasion ? 1 : 0;
    if (g_role == Role::Host) {
        broadcast(e);
    } else if (g_host) {
        send_to(g_host, e);
    }
}

void send_bonfire_warp(int bonfire) {
    if (g_role == Role::Guest) {
        if (g_invade || g_step != Step::InWorld || !g_host) return;
        TravelMsg t{};
        fill_header(&t, kTravel);
        t.bonfire = bonfire;
        t.spot = game::flag(717) && !game::flag(710) ? 1 : 0;
        send_to(g_host, t);
        g_travel_asked = now();
        return;
    }
    if (g_role != Role::Host) return;
    if (g_travel_bonfire >= 0) {
        LOG_INFO("[coop] Our own warp goes instead of %s's travel to bonfire %d", steam::persona(g_travel_from).c_str(),
                 g_travel_bonfire);
        g_travel_bonfire = -1;  // they are taken along to ours
    }
    if (g_homeward_at > 0 && g_homeward_by) {
        LOG_INFO("[coop] Our own warp goes instead of %s's %s", steam::persona(g_homeward_by).c_str(),
                 homeward_name(g_homeward_kind));
        g_homeward_at = 0;  // everyone is taken along to ours, at no cost
        g_homeward_by = 0;
        g_homeward_bumped = 0;
        g_homeward_kind = kHomeBone;
    }
    g_travel_started = now();
    BonfireMsg m{};
    fill_header(&m, kBonfireWarp);
    m.bonfire = bonfire;
    broadcast(m);
}

// The host: our bonfires' kindling, to one co-op guest (to = 0: to everyone; invaders' games leave it). Through
// send_msg: a PTDE guest's copy leaves out our own Catacombs bonfire (crossplay::ptc_message).
void send_bonfires(uint64_t to) {
    const std::vector<uint8_t> pts = world::bonfire_points();
    std::vector<uint8_t> msg(sizeof(Header) + pts.size());
    Header h{kMagic, kBonfires};
    std::memcpy(msg.data(), &h, sizeof(h));
    if (!pts.empty()) std::memcpy(msg.data() + sizeof(h), pts.data(), pts.size());
    if (to) {
        send_msg(to, msg.data(), static_cast<uint32_t>(msg.size()), true);
    } else {
        broadcast_raw(msg.data(), static_cast<uint32_t>(msg.size()), true);
    }
}

// A co-op guest: our Kindle in the host's world, for the host's game to add.
void send_bonfire_kindle(int bonfire) {
    if (g_role != Role::Guest || !g_host || g_invade || g_step != Step::InWorld) return;
    BonfireMsg m{};
    fill_header(&m, kBonfireKindle);
    m.bonfire = bonfire;
    send_to(g_host, m);
}

void send_bonfire_lit(int bonfire) {
    BonfireMsg m{};
    fill_header(&m, kBonfireLit);
    m.bonfire = bonfire;
    if (g_role == Role::Host) {
        broadcast_coop(m);
    } else if (g_host && g_step == Step::InWorld && !g_invade) {
        send_to(g_host, m);
    }
}

void send_anim_done(int entity, int anim) {
    if (g_role == Role::None || !g_lobby) return;
    AnimDoneMsg m{};
    fill_header(&m, kAnimDone);
    m.entity = entity;
    m.anim = anim;
    if (g_role == Role::Host) {
        broadcast(m);
    } else if (g_host && g_step == Step::InWorld && !g_invade) {
        send_to(g_host, m);
    }
}

void send_event_lead(uint32_t handle, int entity, int anim, bool start) {
    if (g_role == Role::None || !g_lobby) return;
    EventLeadMsg m{};
    fill_header(&m, kEventLead);
    m.handle = handle;
    m.entity = entity;
    m.anim = anim;
    m.start = start ? 1 : 0;
    m.leader = steam::self();
    if (g_role == Role::Host) {
        broadcast(m);
    } else if (g_host && g_step == Step::InWorld && !g_invade) {
        send_to(g_host, m);
    }
}

// ---------------------------------------------------------------- shared drops (itemshare.cpp)
// A drop of ours, or one the host passes on (relayed in on_message): through the host, as the other world news.
void send_item_drop(const itemshare::Drop& d) {
    if (g_role == Role::None || !g_lobby || g_invade) return;
    ItemDropMsg m{};
    fill_header(&m, kItemDrop);
    m.origin = d.origin;
    m.seq = d.seq;
    m.map = d.map;
    std::memcpy(m.entry, d.entry, sizeof(m.entry));
    if (g_role == Role::Host) {
        broadcast(m);
    } else if (g_host && g_step == Step::InWorld) {
        send_to(g_host, m);
    }
}

void send_item_claim(uint64_t origin, uint32_t seq) {
    if (g_role != Role::Guest || !g_host || g_step != Step::InWorld || g_invade) return;
    ItemKeyMsg m{};
    fill_header(&m, kItemClaim);
    m.origin = origin;
    m.seq = seq;
    send_to(g_host, m);
}

void send_item_taken(uint64_t origin, uint32_t seq, uint64_t taker) {
    if (g_role != Role::Host || !g_lobby) return;
    ItemTakenMsg m{};
    fill_header(&m, kItemTaken);
    m.origin = origin;
    m.seq = seq;
    m.taker = taker;
    broadcast(m);
}

// The host: what still lies on the floor, to a co-op guest who arrived.
void send_live_drops(uint64_t to) {
    for (const itemshare::Drop& d : itemshare::live()) {
        ItemDropMsg m{};
        fill_header(&m, kItemDrop);
        m.origin = d.origin;
        m.seq = d.seq;
        m.map = d.map;
        std::memcpy(m.entry, d.entry, sizeof(m.entry));
        send_to(to, m);
    }
}

// Whether we share drops now: a host in its own session, or a co-op guest in the world of a host whose lobby says it
// shares them (ptdesc_items; a host before 1.4.0, or with ShareDroppedItems off, would never answer a request).
void itemshare_tick() {
    static double asked = 0;
    static bool host_shares = false;
    if (g_role == Role::Guest && g_lobby && now() - asked >= 2.0) {
        asked = now();
        host_shares = steam::lobby_data(g_lobby, "ptdesc_items") == "1";
    }
    const bool host = g_role == Role::Host && g_lobby && g_cfg.share_items;
    const bool guest = g_role == Role::Guest && g_lobby && g_step == Step::InWorld && !g_invade && host_shares;
    itemshare::set_session(host || guest, host, steam::self());
    itemshare::tick();
}

// An NPC's line in our game, for the players near that NPC in theirs (talk.cpp). Invaders hear them too.
void send_npc_talk(int talk, int line, int row, int a2, int a3, talk::Kind kind) {
    if (g_role == Role::None || !g_lobby) return;
    NpcTalkMsg m{};
    fill_header(&m, kNpcTalk);
    m.talk = talk;
    m.line = line;
    m.row = row;
    m.a2 = a2;
    m.a3 = a3;
    m.kind = static_cast<uint8_t>(kind);
    if (g_role == Role::Host) {
        broadcast(m);
    } else if (g_host && g_step == Step::InWorld) {
        send_to(g_host, m);
    }
}

// Our game paid its player a boss's souls (rules.cpp hk_clear_bonus): the amount, for a player whose game did not
// run the boss's defeat (world.cpp). Invaders take no boss souls and tell nobody.
void send_boss_souls(int souls, int flag) {
    if (g_role == Role::None || !g_lobby || g_invade || souls <= 0) return;
    boss_felled(flag);
    BossSoulsMsg m{};
    fill_header(&m, kBossSouls);
    m.souls = static_cast<uint32_t>(souls);
    m.flag = flag;
    if (g_role == Role::Host) {
        broadcast_coop(m);
    } else if (g_host && g_step == Step::InWorld) {
        send_to(g_host, m);
    }
}

void queue_flag(int id, bool on) {
    if (g_role == Role::None || !g_lobby) return;
    if (g_role == Role::Guest && (g_step != Step::InWorld || g_invade)) return;
    if (g_role == Role::Guest && g_copy_hold) {
        // Judged on a copy of the host's world that is not the host's yet: not the host world's progress, and not
        // set again once the host's map flags came (on_world_flags' "flags of ours", which this keeps empty).
        if (++g_held_flags <= 20) LOG_INFO("[coop] flag %d %s: not sent (our copy of the host's world is not the host's yet)", id, on ? "on" : "off");
        return;
    }
    if (g_flag_queue.size() < 4096) g_flag_queue.push_back({id, on});
    static int lines = 0;
    if (++lines <= 300) LOG_INFO("[coop] flag %d %s: sent", id, on ? "on" : "off");
}

// Guest: our runs and flags held back while our copy of the host's world is not the host's (g_copy_settles_at).
void copy_hold_tick() {
    const bool joining = g_role == Role::Guest && !g_invade &&
                         (g_step == Step::Joining || g_step == Step::Loading || g_step == Step::InWorld);
    const bool settled = g_step == Step::InWorld && g_copy_settles_at > 0 && now() >= g_copy_settles_at;
    const bool hold = joining && !settled;
    if (!joining) g_copy_settles_at = 0;
    if (hold == g_copy_hold) return;
    g_copy_hold = hold;
    rules::hold_event_runs(hold);
    const uint32_t runs = rules::take_held_runs();
    if (hold) {
        g_held_flags = 0;
        LOG_INFO("[coop] Our game's event runs and flags are held back until our copy of the host's world is the "
                 "host's");
    } else {
        LOG_INFO("[coop] Our copy of the host's world is the host's%s: our game's runs and flags go out again (held "
                 "back: %u run(s), %d flag change(s))", joining ? "" : " no longer needed (we left)", runs,
                 g_held_flags);
    }
}

void flush_flags() {
    while (!g_flag_queue.empty()) {
        FlagsMsg m{};
        fill_header(&m, kFlags);
        const size_t n = std::min<size_t>(g_flag_queue.size(), kFlagsPerMsg);
        m.count = static_cast<uint16_t>(n);
        for (size_t i = 0; i < n; ++i) {
            m.f[i].id = g_flag_queue[i].first;
            m.f[i].on = g_flag_queue[i].second ? 1 : 0;
        }
        g_flag_queue.erase(g_flag_queue.begin(), g_flag_queue.begin() + n);
        const uint32_t bytes = static_cast<uint32_t>(sizeof(Header) + 2 + n * 5);
        if (g_role == Role::Host) {
            const uint64_t me = steam::self();
            for (uint64_t member : steam::lobby_members(g_lobby)) {
                if (member != me && !peer_is_invader(member) && !is_lost(member)) steam::send(member, &m, bytes, true);
            }
        } else if (g_host) {
            steam::send(g_host, &m, bytes, true);
        }
    }
}

// ---------------------------------------------------------------- characters of the other players
const PeerInfo* peer_by_char_name(const std::wstring& name) {
    if (name.empty()) return nullptr;
    for (const auto& p : g_peers) {
        if (p.char_name == name && now() - p.last_seen <= 10.0) return &p;
    }
    return nullptr;
}

const PeerInfo* peer_by_chr(uintptr_t chr) {
    auto it = g_chr_peer.find(chr);
    if (it == g_chr_peer.end()) return nullptr;
    for (const auto& p : g_peers) {
        if (p.id == it->second) return &p;
    }
    return nullptr;
}

// The player with this Steam id (a session member's, party::Remote::steam_id), however long ago heard from: who an
// id belongs to does not go stale. Null for 0 or an id none of our players has.
const PeerInfo* peer_with_id(uint64_t id) {
    if (!id) return nullptr;
    for (const auto& p : g_peers) {
        if (p.id == id) return &p;
    }
    return nullptr;
}

// A session member's record holds the Steam name, cut to 16 characters (see coop_member): a member whose character
// is missing is known only by that.
const PeerInfo* peer_by_member_name(const std::wstring& name) {
    if (name.empty()) return nullptr;
    for (const auto& p : g_peers) {
        if (now() - p.last_seen > 10.0) continue;
        const std::wstring steam_name = text::widen(p.name);
        if (name == steam_name || (name.size() >= 16 && steam_name.compare(0, name.size(), name) == 0)) return &p;
    }
    return nullptr;
}

// The one player a session member record's name (a Steam name, cut to 16 characters) can be; null when none or more
// than one player has that name.
const PeerInfo* peer_by_member_record(const std::wstring& name) {
    if (name.empty()) return nullptr;
    const PeerInfo* found = nullptr;
    for (const auto& p : g_peers) {
        if (now() - p.last_seen > 10.0) continue;
        const std::wstring steam_name = text::widen(p.name);
        if (!(name == steam_name || (name.size() >= 16 && steam_name.compare(0, name.size(), name) == 0))) continue;
        if (found) return nullptr;
        found = &p;
    }
    return found;
}

// A player counts as back once they have reported standing for kPeerAliveFor, and as up once they have reported no
// event animation for kPeerEventFreeFor (1.5.0; until then 2 s and 1 s, over a report once a second). Their report
// now goes out as soon as either changes (send_info_if_changed), so these are margins over the network only. The
// rise after a respawn (6950) starts up to 0.6 s after the player stands (2026-11-03 test): kPeerAliveFor stays
// above that, so the rise is in their report before they count as back, and their character is never made during it
// (party.cpp: a character made then could be walked through, 2026-10-19).
constexpr double kPeerAliveFor = 1.0;
constexpr double kPeerEventFreeFor = 0.3;

// party::tick asks with a member record's character, name and Steam id, which the game pairs itself
// (update_remote_players): a Steam id one of our players has is the answer; else the record's name and the rest.
party::PeerState peer_state(uintptr_t chr, const std::wstring& name, uint64_t steam_id) {
    party::PeerState s;
    const PeerInfo* p = peer_with_id(steam_id);
    if (!p) p = peer_by_member_record(name);
    if (!p && chr) p = peer_by_chr(chr);
    if (!p) p = peer_by_char_name(name);
    if (!p) p = peer_by_member_name(name);
    if (!p) return s;
    s.known = true;
    s.id = p->id;
    s.invader = p->invader;
    s.alive = !p->dead && p->alive_since > 0 && now() - p->alive_since >= kPeerAliveFor && now() - p->last_seen <= 5.0;
    s.dead = p->dead;
    s.deaths = p->deaths;
    s.death_events = p->death_events;
    s.map = p->map;
    s.up_for = !p->dead && p->alive_since > 0 ? now() - p->alive_since : 0;
    s.event_anim = p->event_anim;
    s.away = p->event_anim == kReportLoading || p->event_anim == kReportCutscene;
    // Up: out of every event animation for a second (sitting at a bonfire aside, which is shown on the character),
    // or, for a player who does not report theirs, standing for 6 s (the rise after a respawn takes about 3 s).
    if (p->event_anim < 0) {
        s.settled = s.alive && s.up_for >= 6.0;
    } else if (p->event_anim == 0) {
        s.settled = s.alive && p->event_free_since > 0 && now() - p->event_free_since >= kPeerEventFreeFor;
    } else {
        s.settled = s.alive && p->ceremony != 0;
    }
    return s;
}

// Which character in our world belongs to which player, for the host's world rules (teams).
// Between update_remote_players' matches (every 0.5 s) g_chr_peer keeps only characters the game still lists. The
// game frees a character outside a load too: party.cpp rebuilds a player's who died, and copy_nan_watch (every frame)
// then read the freed body through the old match, faulting (first-chance, caught) at least 11 times from 40 ms after a
// guest's death rebuild (PTDE 37244f3 in xplay8, 2026-12-02, XINPUT1_3+0xB5058 in chr_position). Had the freed memory
// read as not a number, it would have warped the character, writing into freed memory. The same here as on PTDE.
void drop_freed_matches() {
    if (g_chr_peer.empty()) return;
    if (game::loading()) {
        g_chr_peer.clear();  // a map load frees every character
        return;
    }
    const std::vector<uintptr_t> live = game::remote_player_chrs();
    for (auto it = g_chr_peer.begin(); it != g_chr_peer.end();) {
        if (std::find(live.begin(), live.end(), it->first) == live.end()) {
            it = g_chr_peer.erase(it);
        } else {
            ++it;
        }
    }
}

void update_remote_players() {
    static double last = 0;
    if (now() - last < 0.5) return;
    last = now();
    std::vector<rules::RemotePlayer> out;
    if (g_role == Role::None || game::loading()) {
        rules::set_remote_players(out);
        return;
    }
    // Every other player's character in our world (WorldChrMan's player slots), then who it belongs to. First the
    // game's own pairing: the character the game made for a session member (party::remotes: 0xE3D930, by the member
    // id on the character) and that member's Steam id (the member id's SteamPlayerData, party.cpp), which is the id
    // our messages come from: exact, whatever the names. Where the id cannot be read, the member's record (its slot's
    // player data, which holds the member's Steam name, cut to 16 characters; a name two players share names no one).
    // Then, for a character neither names: a match made earlier, the record's name
    // as a character name, the position each player reports every second, and elimination (one character and one
    // player left). Until 1.4.0 the records were compared with character names only, and a match made earlier went
    // first, so after a load every character was matched by position, and five players who came back at one bonfire
    // were paired up wrongly in three of the five games (2026-10-31, after a reload for a lost boss fight). The host's
    // character for 6700k carried spambrion's name: when 6700k fell, the host's game took the dead character for a
    // living spambrion's, rebuilt it while 6700k still lay dead and spectated, and with no character for 6700k the
    // host handed 6700k's game no more enemies, so it kept the Asylum Demon it moved while three other games took it
    // in turn. Two players who fell later followed a character named for the last one standing that was another
    // fallen player's: "waiting for the fight to be decided" with no one to watch.
    struct Match {
        uintptr_t chr;
        const PeerInfo* peer;
        const char* how;
        uint64_t id;  // the Steam id of the member the game made this character for, when one of our players has it
    };
    std::vector<Match> chrs;
    for (uintptr_t chr : game::remote_player_chrs()) chrs.push_back({chr, nullptr, "none", 0});
    const std::vector<party::Remote> members = party::remotes();
    // The ids the game gave its members that are our players' too. Those players are matched by them and nothing
    // else: every guess below is only for a character with no such id, and only of a player whose id names no member.
    // An id none of our players has (a game that holds another kind of id there) is no help, and the names go on.
    std::set<uint64_t> claimed;
    for (const auto& r : members) {
        if (peer_with_id(r.steam_id)) claimed.insert(r.steam_id);
    }
    auto taken = [&](const PeerInfo* p) {
        for (const auto& m : chrs) {
            if (m.peer == p) return true;
        }
        return false;
    };
    auto open = [&](const Match& m, const PeerInfo* p) {
        return p && !m.peer && !m.id && !claimed.count(p->id) && !taken(p);
    };
    for (auto& m : chrs) {
        for (const auto& r : members) {
            if (!r.chr || r.chr != m.chr || !claimed.count(r.steam_id)) continue;
            m.id = r.steam_id;
            m.peer = peer_with_id(r.steam_id);
            m.how = "steam id";
        }
    }
    for (auto& m : chrs) {
        for (const auto& r : members) {
            if (!r.chr || r.chr != m.chr) continue;
            const PeerInfo* p = peer_by_member_record(r.name);
            if (open(m, p)) {
                m.peer = p;
                m.how = "member";
            }
        }
    }
    // A match made earlier stays (the position match is only good to a few metres and flip-flopped).
    for (auto& m : chrs) {
        if (const PeerInfo* p = peer_by_chr(m.chr); open(m, p)) {
            m.peer = p;
            m.how = "kept";
        }
    }
    for (auto& m : chrs) {
        for (const auto& r : members) {
            if (r.chr != m.chr) continue;
            if (const PeerInfo* p = peer_by_char_name(r.name); open(m, p)) {
                m.peer = p;
                m.how = "name";
            }
        }
    }
    for (auto& m : chrs) {
        if (m.peer || m.id) continue;
        game::Vec3 pos{};
        if (!game::chr_position(m.chr, &pos)) continue;
        const PeerInfo* best = nullptr;
        float best_d = 12.0f * 12.0f;  // a second's run, and some
        float next_d = 3.4e38f;        // the second nearest player (any distance)
        for (const auto& p : g_peers) {
            if (now() - p.last_seen > 5.0 || !open(m, &p)) continue;
            const float dx = pos.x - p.pos[0], dy = pos.y - p.pos[1], dz = pos.z - p.pos[2];
            const float d = dx * dx + dy * dy + dz * dz;
            if (d < best_d) {
                // Only a player takes second place: the 12 m radius is no one (it refused a lone player 9 to 12 m off).
                if (best) next_d = best_d;
                best_d = d;
                best = &p;
            } else if (d < next_d) {
                next_d = d;
            }
        }
        // Two players a few metres apart (a bonfire after a load) cannot be told apart by the second-old positions:
        // no match then, until one walks off or another way finds it.
        if (best && std::sqrt(next_d) - std::sqrt(best_d) < 3.0f) best = nullptr;
        if (best) {
            m.peer = best;
            m.how = "position";
        }
    }
    {
        int open_chrs = 0, open_peers = 0;
        Match* last_open = nullptr;
        const PeerInfo* last_peer = nullptr;
        for (auto& m : chrs) {
            if (!m.peer && !m.id) {
                ++open_chrs;
                last_open = &m;
            }
        }
        for (const auto& p : g_peers) {
            if (now() - p.last_seen <= 10.0 && !taken(&p) && !claimed.count(p.id)) {
                ++open_peers;
                last_peer = &p;
            }
        }
        if (open_chrs == 1 && open_peers == 1) {
            last_open->peer = last_peer;
            last_open->how = "elimination";
        }
    }
    std::string report, key;
    std::map<uintptr_t, uint64_t> matched;
    for (const auto& m : chrs) {
        rules::RemotePlayer rp;
        rp.chr = m.chr;
        if (m.peer) {
            rp.known = true;
            rp.invader = m.peer->invader;
            rp.friendly_fire = (m.peer->caps & kCapInvaderFriendlyFire) != 0;
            rp.host = m.peer->id == g_host && g_role == Role::Guest;
            rp.map = m.peer->map;
            matched[m.chr] = m.peer->id;
        }
        out.push_back(rp);
        char line[160];
        std::snprintf(line, sizeof(line), "%s%llX=%s(%s%s)", report.empty() ? "" : ", ",
                      static_cast<unsigned long long>(m.chr),
                      m.peer ? m.peer->name.c_str() : "?", m.how, rp.host ? ", host" : rp.invader ? ", invader" : "");
        report += line;
        std::snprintf(line, sizeof(line), "%llX=%s;", static_cast<unsigned long long>(m.chr), m.peer ? m.peer->name.c_str() : "?");
        key += line;
    }
    // A character new here (party.cpp makes another player's only once they stand in the world after their load, so
    // their game has made its enemy copies again): those copies sit in their map's starting animations until the
    // enemies' states change, unless the states of those we move go to them again.
    for (const auto& [chr, id] : matched) {
        if (!g_chr_peer.count(chr)) {
            g_resend_states_at = now() + 1.0;
            break;
        }
    }
    // D81: a player arriving in another map index here has the states of the enemies we move in it sent once more.
    // Two signs of an arrival, whichever comes first: their character's floor here (HitIns' map index) turns to that
    // block, or their own game's map (Info.map: their player's own, once a second) does. Our copy's floor can lag,
    // keep the old block after a teleport or have none (xplay15b: a copy in the Burg room on the border with Firelink
    // kept Firelink's block for 45 s, while the player's own map turned to the Burg's at once). The map index taken as
    // their arrival (g_peer_arrived) keeps the other sign of the same arrival from sending again. Standing on it,
    // their game has the block loaded and, we expect, its copies made (the arriving game measures it: "We entered map
    // index"). Not for a character new here (its block is only noted: the whole resend above covers every map index)
    // nor while that one is due, so no record goes out twice at once; the copies' own re-take when they wake (netrate)
    // sends nothing. Nor while the player is dead here: Info.dead, or our copy of them at HP 0. Info.dead alone is too
    // short: it clears as soon as their new character exists after the load, in the Info that brings the respawn's
    // map, while we hold their old copy at HP 0 until we make it again (xplay17: the pass still ran 0.9-1.5 s before
    // that). The whole resend covers them once their new copy is here (xplay16: a death sent twice, 4.5 s apart).
    // Each sign is still noted, so neither fires for it afterwards.
    std::map<uint64_t, int> floors, maps, arrived;
    auto known = [](const std::map<uint64_t, int>& from, uint64_t id) {
        const auto it = from.find(id);
        return it != from.end() ? it->second : -1;
    };
    for (const auto& m : chrs) {
        if (!m.peer) continue;
        const uint64_t id = m.peer->id;
        const int was_floor = known(g_peer_block, id), was_map = known(g_peer_map, id), was = known(g_peer_arrived, id);
        uintptr_t hit = 0;
        uint8_t b = 0xFF;
        // The floor chr+0x370 (PTDE 0x29C), its map index HitIns+0x1B (PTDE 0xF).
        const int floor = read_ptr(m.chr + 0x370, &hit) && hit && read8(hit + 0x1B, &b) && b < 0x20 ? b : -1;
        const int map = m.peer->map != -1 && m.peer->map != 0 ? rules::map_index(m.peer->map) : -1;
        floors[id] = floor >= 0 ? floor : was_floor;
        maps[id] = map >= 0 ? map : was_map;
        int at = -1;
        if (floor >= 0 && was_floor >= 0 && floor != was_floor) {
            at = floor;
        } else if (map >= 0 && was_map >= 0 && map != was_map) {
            at = map;
        }
        if (!g_chr_peer.count(m.chr)) {  // new here: only noted
            arrived[id] = floor >= 0 ? floor : map >= 0 ? map : was;
            continue;
        }
        arrived[id] = at >= 0 ? at : was >= 0 ? was : floor >= 0 ? floor : map;
        uint32_t life = 1;
        const bool down = m.peer->dead || (read32(m.chr + kChrHp, &life) && static_cast<int>(life) <= 0);
        if (at < 0 || at == was || was < 0 || g_resend_states_at > 0 || down) continue;
        netrate::resend_block_states(at, m.peer->name.c_str());
    }
    g_peer_block = floors;
    g_peer_map = maps;
    g_peer_arrived = arrived;
    g_chr_peer = matched;
    g_member_names.clear();
    for (const auto& r : members) {
        const auto it = r.chr ? matched.find(r.chr) : matched.end();
        if (it != matched.end() && !r.name.empty()) g_member_names.emplace_back(r.name, it->second);
    }
    static std::string last_key;
    static int reports = 0;
    if (key != last_key && reports < 100) {
        ++reports;
        last_key = key;
        LOG_INFO("[coop] Other players' characters here: %s (%zu session member record(s))",
                 report.empty() ? "none" : report.c_str(), members.size());
        // Why the name match fails (it never matched in the 2026-10-07 test): the names on both sides.
        std::string names;
        for (const auto& r : members) {
            char n8[64] = "";
            WideCharToMultiByte(CP_UTF8, 0, r.name.c_str(), -1, n8, sizeof(n8), nullptr, nullptr);
            names += std::string(" member[") + std::to_string(r.slot) + "]='" + n8 + "'";
            // Whose Steam id the member's is (not the id itself: logs get shared).
            const PeerInfo* by_id = peer_with_id(r.steam_id);
            names += !r.steam_id ? " (no Steam id)" : by_id ? " (Steam id of " + by_id->name + ")" : " (Steam id of no one here)";
        }
        for (const auto& p : g_peers) {
            char n8[64] = "";
            WideCharToMultiByte(CP_UTF8, 0, p.char_name.c_str(), -1, n8, sizeof(n8), nullptr, nullptr);
            names += " " + p.name + "='" + n8 + "'";
        }
        LOG_INFO("[coop] Character names:%s", names.c_str());
    }
    rules::set_remote_players(out);
}

// The Demon Ruins lift moves for one game at a time (rules::set_lift_driver): of the players standing in its map, the
// host's, else a co-op guest's (the lowest Steam id), else an invader's. Every game ranks the same players from the
// maps they report (kInfo, every second), so the games agree within a second of anyone coming or going. A player alone
// in that map is the one, also a guest whose host is elsewhere.
// The game that leads in a map for the looping objects there (rules.cpp kLoopObjects): of the session's players
// standing in it, the host first, then the co-op players, then the invaders, the lowest Steam id within each; 0 none.
// Every game picks the same one from the same reports.
uint64_t map_leader(uint32_t map) {
    const uint64_t self = steam::self();
    bool any = false;
    uint64_t best = 0;
    int best_rank = 0;
    auto consider = [&](uint64_t id, int rank) {
        if (!any || rank < best_rank || (rank == best_rank && id < best)) {
            any = true;
            best_rank = rank;
            best = id;
        }
    };
    const int here = game::map_id();
    if (!game::loading() && here != -1 && (static_cast<uint32_t>(here) & 0xFFFF0000u) == map) {
        consider(self, g_role == Role::Host ? 0 : g_invade ? 2 : 1);
    }
    for (const auto& p : g_peers) {
        if (p.id == self || p.map == -1 || now() - p.last_seen > 5.0) continue;
        if ((static_cast<uint32_t>(p.map) & 0xFFFF0000u) != map) continue;
        consider(p.id, g_role == Role::Guest && p.id == g_host ? 0 : p.invader ? 2 : 1);
    }
    return any ? best : 0;
}

// The leading game sends its looping objects' times every 2 s (kLoopPhase).
void loop_phase_tick() {
    static double last = 0;
    if (now() - last < 2.0) return;
    last = now();
    if (g_role == Role::None || !(g_step == Step::Hosting || g_step == Step::InWorld) || g_peers.empty() ||
        !game::in_game() || game::loading()) {
        return;
    }
    const int here = game::map_id();
    if (here == -1) return;
    const uint32_t map = static_cast<uint32_t>(here) & 0xFFFF0000u;
    if (!rules::loop_map(map) || map_leader(map) != steam::self()) return;
    const std::vector<rules::LoopPhase> phases = rules::loop_phases(map);
    if (phases.empty()) return;
    LoopPhaseMsg m{};
    fill_header(&m, kLoopPhase);
    m.map = map;
    for (const rules::LoopPhase& ph : phases) {
        if (m.count >= 8) break;
        m.e[m.count].entity = ph.entity;
        m.e[m.count].time = ph.time;
        m.e[m.count].duration = ph.duration;
        ++m.count;
    }
    broadcast(m, false);
    static int lines = 0;
    if (++lines <= 5) {
        LOG_INFO("[coop] Looping objects of map %08X: we lead; sent their times (%d object(s), the first at %.2f s)", map,
                 m.count, m.e[0].time);
    }
}

void lift_driver_tick() {
    static double last = 0;
    if (now() - last < 0.25) return;
    last = now();
    const uint32_t map = rules::driven_lift_map();
    const uint64_t self = steam::self();
    bool someone = false;
    uint64_t best = 0;
    int best_rank = 0;
    auto consider = [&](uint64_t id, int rank) {
        if (!someone || rank < best_rank || (rank == best_rank && id < best)) {
            someone = true;
            best_rank = rank;
            best = id;
        }
    };
    if (g_role != Role::None && (g_step == Step::Hosting || g_step == Step::InWorld) && !game::loading()) {
        const int here = game::map_id();
        if (here != -1 && (static_cast<uint32_t>(here) & 0xFFFF0000) == map) {
            consider(self, g_role == Role::Host ? 0 : g_invade ? 2 : 1);
        }
        const std::vector<party::Remote> members = party::remotes();
        for (const auto& p : g_peers) {
            if (p.id == self || p.map == -1 || now() - p.last_seen > 5.0) continue;
            if ((static_cast<uint32_t>(p.map) & 0xFFFF0000) != map) continue;
            if (!coop_member(p, members) && !invader_teammate(p, members)) continue;
            consider(p.id, g_role == Role::Guest && p.id == g_host ? 0 : p.invader ? 2 : 1);
        }
    }
    const bool ours = someone && best == self;
    std::string who;
    if (someone && !ours) {
        for (const auto& p : g_peers) {
            if (p.id == best) who = p.name;
        }
    }
    rules::set_lift_driver(someone, ours, someone && !ours ? chr_of_peer(best) : 0, who);

    // The lifts an invader may call (rules.cpp kInvaderLifts): of the co-op players standing in either of a lift's
    // maps, the host first, else the guest of the lowest id, calls it for the invaders. Every co-op game picks the
    // same one from the same reports; an invader's game picks none.
    size_t n = 0;
    const rules::InvaderLift* lifts = rules::invader_lifts(&n);
    const bool coop_game = (g_role == Role::Host && g_step == Step::Hosting) ||
                           (g_role == Role::Guest && !g_invade && g_step == Step::InWorld);
    const std::vector<party::Remote> members = party::remotes();
    for (size_t i = 0; i < n; ++i) {
        const rules::InvaderLift& l = lifts[i];
        auto at_lift = [&l](int m) {
            const uint32_t mm = static_cast<uint32_t>(m) & 0xFFFF0000u;
            return m != -1 && (mm == l.map || mm == l.other_map);
        };
        bool any = false;
        uint64_t pick = 0;
        int pick_rank = 0;
        auto take = [&](uint64_t id, int rank) {
            if (!any || rank < pick_rank || (rank == pick_rank && id < pick)) {
                any = true;
                pick_rank = rank;
                pick = id;
            }
        };
        if (coop_game && !game::loading()) {
            if (at_lift(game::map_id())) take(self, g_role == Role::Host ? 0 : 1);
            for (const auto& p : g_peers) {
                if (p.id == self || !at_lift(p.map) || !coop_member(p, members)) continue;
                take(p.id, g_role == Role::Guest && p.id == g_host ? 0 : 1);
            }
        }
        rules::set_invader_lift_caller(l.event, any && pick == self);
    }
}

// Diagnostic for animation sync (bonfire rests not seen by the others): our animations and whether an override
// manipulator drives us (the network recorder belongs to our own PadManipulator), and for each other player's
// character the animations its NetworkManipulator last received (+0x1EC/+0x1F0) and what it plays. Logged when
// something changes, a limited number of lines per game.
void anim_sync_log() {
    static double last = 0;
    static std::string last_line;
    static int lines = 0;
    if (lines >= 1500 || now() - last < 0.2 || game::loading()) return;
    last = now();
    const uintptr_t me = game::player();
    if (!me) return;
    auto id = [](uint32_t packed) { return packed == 0xFFFFFFFF ? -1 : static_cast<int>(packed & 0xFFFF); };
    char buf[512];
    int n = std::snprintf(buf, sizeof(buf), "me %d/%d%s", id(game::anim_state(me, 0)), id(game::anim_state(me, 1)),
                          game::override_manipulator(me) ? " (override)" : "");
    for (uintptr_t chr : game::remote_player_chrs()) {
        const uintptr_t m = game::manipulator(chr);
        uint32_t r0 = 0xFFFFFFFF, r1 = 0xFFFFFFFF;
        (void)m;  // Remastered: the manipulator's received animations (PTDE +0x1EC / +0x1F0) are not mapped yet
        n += std::snprintf(buf + n, sizeof(buf) - n, " | %llX got %d/%d plays %d/%d%s",
                           static_cast<unsigned long long>(chr), id(r0), id(r1),
                           id(game::anim_state(chr, 0)), id(game::anim_state(chr, 1)),
                           game::override_manipulator(chr) ? " (override)" : "");
        if (n >= static_cast<int>(sizeof(buf)) - 64) break;
    }
    if (last_line == buf) return;
    last_line = buf;
    ++lines;
    LOG_INFO("[coop] anim %s", buf);
}

// A cutscene that moves us into another map (the Undead Asylum's crow, the Painted World): once we are there the
// other players are told and warped after us. They go to our respawn bonfire when the event put one in that map
// (the crow sets Firelink Shrine's), else to the cutscene's own point.
void on_cutscene(int map, int point) {
    if (g_role == Role::None || g_invade) return;
    g_cut_map = map;
    g_cut_point = point;
    g_cut_from = static_cast<int>(static_cast<uint32_t>(game::map_id()) & 0xFFFF0000u);
    g_cut_at = now();
    g_cut_arrived_at = 0;
}

// Warps our player to `map` by its bonfire `bonfire` (a respawn point there). Never by the cutscene's point: a warp
// point is the map's player start part (MSB Player, 0xDE2690), and a region of that name is not one, so the game
// put the host at its first block's default start, outside the loaded map, and the host fell through the world
// (2026-10-13 15:45 test). Returns false when the bonfire is not in that map.
bool cutscene_warp(int map, int bonfire, const char* why) {
    if (bonfire < 0 || game::bonfire_map(bonfire) != map) return false;
    LOG_INFO("[coop] %s: to bonfire %d (map %08X)", why, bonfire, map);
    if (g_role == Role::Guest) note_guest_respawn(bonfire);
    *ptr<int>(game::game_man() + game::kGmLastBonfire) = bonfire;
    world::warp_now(map, -1);
    return true;
}

// A bonfire of `map` to arrive at: our own respawn when the event put it there (the crow sets Firelink's), else
// the one the other player reported on arriving (kCutFollow), else -1.
int cutscene_bonfire(int map) {
    const int own = game::last_bonfire();
    if (game::bonfire_map(own) == map) return own;
    if (g_cut_hint_map == map && game::bonfire_map(g_cut_hint_bonfire) == map) return g_cut_hint_bonfire;
    return -1;
}

void cutscene_tick() {
    if (g_role == Role::None || g_invade) {
        g_cut_map = -1;
        g_cut_own_map = -1;
        g_cut_follow_map = -1;
        int map = 0, point = 0;
        rules::take_failed_cutscene(&map, &point);
        return;
    }
    const bool settled = game::in_game() && !game::loading();
    const uint32_t here = static_cast<uint32_t>(game::map_id()) & 0xFFFF0000u;
    const int world_map = rules::world_map();
    // In `map` already: by our map id, or by the world's, which a cutscene's in-place move sets first.
    auto in_map = [&](int map) { return here == static_cast<uint32_t>(map) || (world_map != -1 && world_map == map); };
    {
        int map = -1, point = -1;
        if (rules::take_failed_cutscene(&map, &point)) {
            g_cut_own_map = map;
            g_cut_own_point = point;
            g_cut_own_at = now();
            if (g_cut_map == map) g_cut_map = -1;  // it will not bring us: nothing to announce
        }
    }
    const uintptr_t me = game::player();
    uint32_t hp = 0;
    const bool alive = me && read32(me + kChrHp, &hp) && static_cast<int>(hp) > 0;
    const bool in_cutscene = rules::cutscene_loading() || rules::cutscene_playing();
    if (in_cutscene) g_cut_busy_at = now();
    if (g_cut_own_map != -1 && settled) {
        // Our copy of the cutscene could not take us. Once it is over the event goes on and usually sets our respawn
        // in the new map (the crow: Firelink's bonfire); give it 3 s, then go there, or to the bonfire the other
        // player reports on arriving. Without either we stay: a warp without a bonfire lands outside the map.
        if (in_map(g_cut_own_map)) {
            g_cut_own_map = -1;
        } else if (alive && !in_cutscene && now() - g_cut_own_at >= 3.0) {
            const int map = g_cut_own_map;
            const int bonfire = cutscene_bonfire(map);
            if (bonfire >= 0) {
                g_cut_own_map = -1;
                if (g_cut_follow_map == map) g_cut_follow_map = -1;
                cutscene_warp(map, bonfire, "Our cutscene could not take us, we go ourselves");
                return;
            }
            if (now() - g_cut_own_at > 120.0) {
                LOG_INFO("[coop] No bonfire of map %08X is known here: we stay where we are", map);
                g_cut_own_map = -1;
            }
        }
    }
    if (g_cut_map != -1) {
        if (now() - g_cut_at > 120.0) {
            LOG_INFO("[coop] The cutscene into map %08X never brought us there; nobody follows", g_cut_map);
            g_cut_map = -1;
        } else if (!settled || here != static_cast<uint32_t>(g_cut_map)) {
            g_cut_arrived_at = 0;
        } else if (g_cut_arrived_at == 0) {
            g_cut_arrived_at = now();
        } else if (now() - g_cut_arrived_at >= 1.5) {
            CutFollowMsg m{};
            fill_header(&m, kCutFollow);
            m.map = g_cut_map;
            m.point = g_cut_point;
            m.bonfire = game::last_bonfire();
            m.from = g_cut_from;
            broadcast(m);
            LOG_INFO("[coop] Arrived in map %08X by cutscene: the others follow (point %d, bonfire %d)", m.map,
                     m.point, m.bonfire);
            g_cut_map = -1;
        }
    }
    if (g_cut_follow_map == -1 || now() < g_cut_follow_at || !settled) return;
    if (!alive) {
        if (now() - g_cut_follow_at > 60.0) g_cut_follow_map = -1;
        return;
    }
    const int map = g_cut_follow_map;
    if (in_map(map)) {
        if (g_cut_end_told) {
            LOG_INFO("[coop] Already in map %08X (our cutscene's own move, %.1f s after it ended): no need to follow",
                     map, now() - g_cut_busy_at);
        } else {
            LOG_INFO("[coop] Already in map %08X: no need to follow", map);
        }
        g_cut_follow_map = -1;
        return;
    }
    if (g_cut_own_map == map) {
        LOG_INFO("[coop] We go to map %08X ourselves once our cutscene is over", map);
        g_cut_follow_map = -1;
        return;
    }
    if (in_cutscene) {
        // Our own copy is loading the map or playing (the crow's flight, then its arrival): it takes us itself.
        if (now() - g_cut_follow_at < 120.0) return;
        LOG_INFO("[coop] Our cutscene into map %08X is still not over after 2 minutes: following anyway", map);
    } else if (g_cut_map == map && now() - g_cut_busy_at < kCutMoveGrace) {
        if (!g_cut_end_told) {
            g_cut_end_told = true;
            LOG_INFO("[coop] Our cutscene into map %08X is over: its own move has %.0f s before we follow", map,
                     kCutMoveGrace);
        }
        return;
    }
    g_cut_follow_map = -1;
    if (g_cut_map == map) {
        LOG_INFO("[coop] Our own cutscene into map %08X did not bring us there (%.1f s after it ended): following "
                 "instead", map, now() - g_cut_busy_at);
        g_cut_map = -1;
    }
    const int bonfire = game::bonfire_map(g_cut_follow_bonfire) == map ? g_cut_follow_bonfire : cutscene_bonfire(map);
    if (!cutscene_warp(map, bonfire, "Following the cutscene")) {
        LOG_INFO("[coop] No bonfire of map %08X is known here (the other player's is %d): we stay where we are", map,
                 g_cut_follow_bonfire);
    }
}

// rules.cpp: our player (an invader) pulled a lever of a lift a co-op game calls for us.
void send_lift_lever(int objact) {
    if (!g_invade || g_role != Role::Guest) return;
    LiftLeverMsg m{};
    fill_header(&m, kLiftLever);
    m.objact = objact;
    broadcast(m);
}

void set_callbacks() {
    if (g_callbacks_set) return;
    g_callbacks_set = true;
    world::set_rest_handler(&send_rest);
    world::set_death_handler(&send_death);
    rules::set_flag_listener(&queue_flag);
    rules::set_lever_listener(&send_lift_lever);
    world::set_boss_souls_listener(&send_boss_souls);
    rules::set_bonfire_warp_listener(&send_bonfire_warp);
    rules::set_bonfire_lit_listener(&send_bonfire_lit);
    rules::set_bonfire_kindle_listener(&send_bonfire_kindle);
    rules::set_anim_done_listener(&send_anim_done);
    rules::set_event_lead_listener(&send_event_lead);
    talk::set_listener(&send_npc_talk);
    itemshare::set_out(&send_item_drop, &send_item_claim, &send_item_taken);
    rules::set_cutscene_listener(&on_cutscene);
    rules::set_separation_listener([](bool host) { g_separation = host ? 2 : 1; });
    steam::on_lobby_member([](uint64_t lobby, uint64_t user, bool entered) {
        if (lobby != g_lobby) return;
        if (entered) {
            steam::accept(user);  // nothing sent: see group_on_ask
            if (g_role == Role::Host) LOG_INFO("[coop] %s entered the lobby", steam::persona(user).c_str());
            return;
        }
        if (g_role == Role::Guest && user == g_host) {
            if (g_step == Step::Hello && try_next_world("the host left its lobby")) return;
            guest_go_home(kMsgReturnHome, "the host left the lobby");
        } else if (g_role == Role::Host) {
            const bool member = admitted(user);
            // Our group's guests going home before it invades (1.6.0): they leave with the group, not on their own.
            const bool group = g_group.lead && g_group.phase == GroupPhase::Leaving && in_group(user);
            for (const auto& p : g_peers) {
                if (p.id != user || group) continue;
                say(fmt(p.invader ? kMsgInvaderLeft : kMsgLeft, shown_name(p)));
                if (member) {
                    // The guests see it too (an invader sent home by the game leaves without a Bye).
                    PlayerEvent e = player_event(kLeft, user, p.invader, utf8(shown_name(p)));
                    broadcast(e, true, user);
                }
            }
            g_peers.erase(std::remove_if(g_peers.begin(), g_peers.end(),
                                         [user](const PeerInfo& q) { return q.id == user; }),
                          g_peers.end());
            set_admitted(user, false);
            g_p2p_failed.erase(user);
            // A dropped player stays marked: woken from sleep, they still talk to us as if in the session. A group's
            // player whose place we hold (its host, done asking) comes back to knock: their session stays accepted.
            if (is_lost(user) || holds_place(user)) {
                steam::accept(user);
            } else {
                steam::close(user);
            }
        }
    });
    // A session request from a member of our lobby (or a group's player whose place we hold) is let in when it comes,
    // also before Steam's word that they entered (on_lobby_member, which accepts them too).
    steam::set_accept_check([](uint64_t peer) {
        if (g_role == Role::Host && holds_place(peer)) return true;
        if (link_accepts(peer)) return true;  // D31: a game linked with ours for the online extras
        if (!g_lobby) return false;
        const std::vector<uint64_t> members = steam::lobby_members(g_lobby);
        return std::find(members.begin(), members.end(), peer) != members.end();
    });
    steam::on_request_waits([](uint64_t peer) { link_look(peer); });
    steam::on_p2p_failed([](uint64_t peer_id, int error) {
        LOG_INFO("[coop] P2P with %016llx failed (%d)", static_cast<unsigned long long>(peer_id), error);
        drop_link(peer_id);
        steam::close(peer_id);
        g_p2p_failed[peer_id] = now();
        // A player in the session stays until drop_quiet_players finds them quiet: the link often comes back.
        if (g_role != Role::Host || admitted(peer_id)) return;
        const auto keep = std::remove_if(g_peers.begin(), g_peers.end(),
                                         [peer_id](const PeerInfo& q) { return q.id == peer_id; });
        if (keep != g_peers.end()) g_peers.erase(keep, g_peers.end());
    });
}

}  // namespace

// 1.9.0: one tag for every Prepare to Co-op player, whatever the password: the game's own lobbies carry its ghosts,
// messages and bloodstains, which every player of the mod now shares. Its summon signs and invasions, which ride on
// the same lobbies, are off (vanillamp.cpp). Up to 1.8.0 the tag was "g" + the password's key, so those builds and
// this one never share these lobbies (no older build can summon or invade a newer one through the game's own way).
// Remastered: its game lobbies get their own tag, so a PTDE game's node search ("open1") never finds a Remastered
// game's lobby (the online extras cross through Prepare to Co-op's own messages, D4).
std::string game_tag() { return "dsr1"; }

std::mutex g_reconfig_lock;
Config g_reconfig;
bool g_reconfig_pending = false;

void reconfigure(const Config& cfg) {
    std::lock_guard<std::mutex> lock(g_reconfig_lock);
    g_reconfig = cfg;
    g_reconfig_pending = true;
}

// The game thread: the settings page's changes.
void reconfigure_tick() {
    Config cfg;
    {
        std::lock_guard<std::mutex> lock(g_reconfig_lock);
        if (!g_reconfig_pending) return;
        cfg = g_reconfig;
        if (g_cfg.overhead_display != cfg.overhead_display) {
            g_cfg.overhead_display = cfg.overhead_display;
            LOG_INFO("[coop] Settings page: companion health bars now show option %d", cfg.overhead_display);
        }
        if (g_cfg.covenant_summons != cfg.covenant_summons) {
            g_cfg.covenant_summons = cfg.covenant_summons;
            LOG_INFO("[coop] Settings page: covenant summons %s", cfg.covenant_summons ? "on" : "off");
            if (!cfg.covenant_summons) {
                // At once: a lobby list still out is not answered. A summon whose world is still closing keeps
                // g_cov_go: covenant_summons_tick calls it off once the world has closed (the switch is off by then),
                // and that keeps g_reopen_world, so the world opens again. Zeroed here (up to Grok review 5d8b2b56),
                // the tick took the closing world for an open one and dropped the reopening: the world stayed shut.
                ++g_cov_probe_gen;
                g_cov_probing = false;
            }
        }
        if (in_session()) return;  // the rest when the session ends
        g_reconfig_pending = false;
    }
    configure(cfg);
    LOG_INFO("[coop] Settings page: in use now (password %s, invaders %s, max %d players, %d updates a second)",
             g_cfg.password.empty() ? "EMPTY" : "set", g_cfg.allow_invaders ? "allowed" : "off", g_cfg.max_players,
             g_cfg.net_rate);
}

void configure(const Config& cfg) {
    g_cfg = cfg;
    g_bloody_on = cfg.bloody_mary;
    g_cfg.max_players = std::max(2, std::min(kMaxSessionPlayers, g_cfg.max_players));
    g_cfg.net_rate = std::max(netrate::kVanilla, std::min(netrate::kMax, g_cfg.net_rate));
    g_cfg.invasion_cooldown_s = std::max(0, std::min(10 * 60, g_cfg.invasion_cooldown_s));
    g_cfg.extra_invaders = std::max(1, std::min(kMaxSessionPlayers, g_cfg.extra_invaders));
    g_key = password_key(g_cfg.password);
    if (cfg.test_protocol > 0) g_protocol = static_cast<uint32_t>(cfg.test_protocol);
    if (!cfg.test_version.empty()) g_version = cfg.test_version;
    if (g_protocol != kProtocolCrossPlay || g_version != PREPARE_TO_COOP_VERSION) {
        LOG_INFO("[coop] TEST: speaking protocol %u as Prepare to Co-op %s (TestProtocol / TestVersion)", g_protocol,
                 g_version.c_str());
    }
}

namespace {
std::mutex g_test_say_lock;
std::vector<std::wstring> g_test_say;
}  // namespace

void test_info_hold(int ms) { g_test_info_hold_ms = ms > 0 ? ms : 0; }

void test_say(const std::string& utf8) {
    std::lock_guard<std::mutex> lock(g_test_say_lock);
    g_test_say.push_back(text::widen(utf8));
}

void protect_tick();           // below (2.8.0, blades of the Darkmoon)
void curse_knock_tick();       // below (2.8.0, the Eye of Death)
void covenant_summons_tick();  // below (2.8.0, Forest Hunters and blades of the Darkmoon)

// The title screen ends a session for a guest, an invader and a blade of the Darkmoon (2.8.0). The game's own leave
// as the in-game step ends (0xEE2A97) is skipped in a seamless session, as every map load ends that step too, so a
// return to the title kept the session: a blade whose game went to the title as it arrived stayed in the host's
// session with no character (the host saw it come, could not see it, and spectated it when it fell), and the next
// character loaded at the title went straight into the host's world, its own world's flags with it (2026-11-27). The
// title movie opening is the title screen's start (title.cpp). A host keeps its session (its lobby is hidden while
// it has no character: host_hide_while_away). Without the movie hook, a guest with no character for 90 s ends it.
void title_tick() {
    static unsigned seen = title_entries();
    static double away_from = 0;
    const unsigned entries = title_entries();
    const bool title = entries != seen;
    seen = entries;
    if (g_role != Role::Guest) {
        away_from = 0;
        return;
    }
    bool end = title;
    if (!title_watched()) {
        if (game::player()) {
            away_from = 0;
        } else if (away_from == 0) {
            away_from = now();
        } else if (now() - away_from > 90.0) {
            end = true;
        }
    }
    if (!end) return;
    away_from = 0;
    LOG_INFO("[coop] The title screen: the session ends here (%s; step %d, game session %d)",
             g_invade ? "we invaded" : g_protect ? "a blade of the Darkmoon" : g_forest ? "a Forest Hunter" : "a guest",
             static_cast<int>(g_step), game::session_state());
    Simple bye{};
    fill_header(&bye, kBye);
    broadcast(bye);
    rules::state().leaving = true;
    if (game::session_state() != 0) game::leave_session();
    finish(L"");
}

void tick() {
    title_tick();
    {
        std::vector<std::wstring> lines;
        {
            std::lock_guard<std::mutex> lock(g_test_say_lock);
            lines.swap(g_test_say);
        }
        for (const auto& l : lines) say(l);
    }
    reconfigure_tick();
    flash_tick();
    reward_tick();
    share_dead_lists();
    // The first time a character stands at home (after the game starts or another character is loaded): the time
    // left on the last one's curse and forced opening is written down, this one's is taken up (2.8.0,
    // PTDE-Coop-Curses.txt; up to 2.8.0's first review a curse was dropped with the character or the game), and
    // disasters still on in the saved flags with no curse left (the game was closed while the world was cursed) end,
    // as the phantoms would otherwise roam for up to 600 s more in each such map.
    if (game::in_game() && !game::loading() && game::own_world() && g_role != Role::Guest) {
        const std::wstring name = party::local_name();
        if (!name.empty() && name != g_curse_owner) {
            penalties_save();
            g_own_curse = false;
            g_curse_end_owed = false;
            g_curse_owner = name;
            penalties_take(name);
            apply_curse();
            LOG_INFO("[coop] Key items of this character: %s", key_text(items::key_items()).c_str());
            LOG_INFO("[coop] Key range of this character: %s", items::key_layout().c_str());
            if (curse_end() <= 0 && rules::disasters_active() && rules::end_disasters(false) > 0) say(kMsgCurseFaded);
        }
    }
    apply_curse();
    {
        static bool f12_down = false;
        const bool down = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0 && (GetAsyncKeyState(VK_F12) & 0x8000) != 0;
        probe_state(down && !f12_down);
        f12_down = down;
        if (g_role == Role::None && g_settle_until > 0 && now() < g_settle_until) {
            static double last_settle = 0;
            if (now() - last_settle >= 1.0) {
                last_settle = now();
                settle_after_session();
            }
        }
    }
    if (!steam::ready()) return;
    {
        static double last_tick = 0;
        static ULONGLONG last_wall = 0;
        const double t = now();
        FILETIME ft{};
        GetSystemTimeAsFileTime(&ft);
        const ULONGLONG wall = (static_cast<ULONGLONG>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
        double away = last_tick > 0 ? t - last_tick : 0;
        if (last_wall && wall > last_wall) away = std::max(away, static_cast<double>(wall - last_wall) / 1e7);
        if (away > 3.0 && g_role != Role::None) {
            g_quiet_grace_until = t + kLostQuiet + 5.0;
            static int lines = 0;
            if (++lines <= 20) {
                LOG_INFO("[coop] This game did not run for %.0f s; no one is dropped for silence for %.0f s", away,
                         kLostQuiet + 5.0);
            }
            // Longer than the host waits for a quiet player: it has dropped us already.
            if (g_role == Role::Guest && g_step == Step::InWorld && away >= kLostSilent + 5.0) {
                char why[96];
                std::snprintf(why, sizeof(why), "this game did not run for %.0f s (asleep)", away);
                guest_go_home(kMsgHostLost, why);
            }
        }
        last_tick = t;
        last_wall = wall;
    }
    set_callbacks();
    steam::poll(on_message);
    pump_game_frames();
    untagged_arrivals_tick();
    if (g_separation) {
        const int what = g_separation;
        g_separation = 0;
        if (what == 2 && g_role == Role::Host) {
            close_world();
        } else if (what == 1 && g_role == Role::Guest) {
            leave();
        }
    }
    if (g_role == Role::Host) host_tick();
    if (g_role == Role::Guest) guest_tick();
    group_tick();
    text::set_seamless_active(g_role != Role::None);
    if (g_blossoms_home && g_role == Role::None && game::in_game() && !game::loading() && game::own_world() &&
        game::player()) {
        g_blossoms_home = false;
        world::session_over_blossoms("back home after the session");
    }
    // Back home with keys gained in the host's world: three seconds in, any of them that is gone is given back.
    if (!g_keys_carried.empty() && g_role == Role::None && game::in_game() && !game::loading() && game::own_world()) {
        if (g_keys_home_at == 0) {
            g_keys_home_at = now();
            LOG_INFO("[coop] Key range on the first frame home: %s", items::key_layout().c_str());
        }
        if (now() - g_keys_home_at >= 3.0) {
            const std::vector<int32_t> k = items::key_items();
            LOG_INFO("[coop] Key items back home: %s", key_text(k).c_str());
            LOG_INFO("[coop] Key range back home: %s", items::key_layout().c_str());
            for (int32_t id : g_keys_carried) {
                if (holds(k, id)) continue;
                items::give(id, 1);
                LOG_INFO("[coop] Key item %d, gained in the host's world, was gone after the trip home: given back (%s)",
                         id, items::count(id) > 0 ? "now held" : "could not be given");
            }
            g_keys_carried.clear();
            g_keys_home_at = 0;
        }
    }
    // Back home from an invasion: the Estus charges set aside on arrival come back on top of what is left, up to what
    // the flask held on arrival (a refill by the game's own way home above that stays as it is).
    if (g_estus_kept > 0 && g_role == Role::None && game::in_game() && !game::loading() && game::own_world()) {
        const int left = items::estus_charges();
        const int kept = g_estus_kept;
        const int arrival = g_estus_arrival;
        g_estus_kept = 0;
        g_estus_arrival = 0;
        if (left < 0) {
            LOG_INFO("[coop] Estus Flask: no flask to give the %d set-aside charges back to", kept);
        } else {
            const int want = std::min(left + kept, std::max(left, arrival));
            const bool ok = want == left || items::set_estus_charges(want);
            LOG_INFO("[coop] Estus Flask: %d set-aside charges back after the invasion (%d left, %d on arrival) -> %d%s%s",
                     kept, left, arrival, items::estus_charges(),
                     left + kept > want ? (left >= arrival ? " (refilled on the way home: kept as it is)"
                                                           : " (up to what it held on arrival)")
                                        : "",
                     ok ? "" : " (not taken)");
        }
    }
    g_invader_bars = g_role == Role::Guest && g_invade && g_step == Step::InWorld ? 1 : 0;
    text::tick();
    // Characters of the other players: rebuilt after loads and after a death. An invader's game too: a co-op
    // guest who fell and came back stayed an invisible, untouchable dead copy there with only their health bar
    // showing (2026-10-16 invasions; the game never sees a player come back within one session).
    party::tick(g_step == Step::Hosting || g_step == Step::InWorld, &peer_state);
    // NPC phantoms of the host's party: ours turned into the same phantoms (also after our own loads).
    summons::tick(g_role == Role::Guest && g_step == Step::InWorld);
    if (g_role == Role::Guest && !g_invade && g_step == Step::InWorld) guest_npc_tick();
    if (g_role != Role::Host) {
        g_guest_npcs.clear();
        summons::set_guest_summons({});
    }
    if (g_step == Step::Hosting || g_step == Step::InWorld) cutscene_tick();
    update_remote_players();
    drop_freed_matches();
    if (g_resend_states_at > 0 && now() >= g_resend_states_at) {
        g_resend_states_at = 0;
        netrate::resend_enemy_states();
    }
    {
        std::vector<rules::PeerSpot> spots;
        if (g_step == Step::Hosting || g_step == Step::InWorld) {
            for (const auto& p : g_peers) {
                if (p.map == -1 || now() - p.last_seen > 3.0) continue;
                rules::PeerSpot s;
                std::memcpy(s.pos, p.pos, sizeof(s.pos));
                s.map = p.map;
                s.dead = p.dead;
                s.invader = p.invader;
                spots.push_back(s);
            }
        }
        rules::set_peer_spots(spots);
    }
    lift_driver_tick();
    loop_phase_tick();
    looks_tick();
    peer_attributes_tick();
    vagrant_show_tick();
    bullet_aim_tick();
    lizards_tick();
    medal_tick();
    curse_tick();
    curse_knock_tick();
    covenant_summons_tick();
    protect_tick();
    revenge_tick();
    friendly_fire_tick();
    // Jolly cooperation: our Praise the Sun goes to the co-op players (jolly.cpp).
    if (jolly::tick() && g_role != Role::None && g_lobby && !g_invade) {
        PraiseMsg m{};
        fill_header(&m, kPraise);
        m.who = steam::self();
        if (g_role == Role::Host) {
            broadcast_coop(m);
        } else if (g_host && g_step == Step::InWorld) {
            send_to(g_host, m);
        }
    }
    if (g_role != Role::None && g_anim_log) anim_sync_log();
    // Motion sync: our gait and event animations out; the others' gaits onto their characters here.
    {
        const int gait = motion::local_gait();
        const std::vector<motion::Anim> anims = motion::take_local_anims();
        // Our gait goes to every player in the lobby, invaders and the players they invade included (1.4.0). Until
        // then invasions were left out with the rest of the world rules ("invaders keep the game's own rules", round
        // 5), and their characters walked, ran and sprinted by the receiving game's guess from their speed: a walk
        // showed as a run, a roll as a sprint, and an uneven link switched between them. The gait is only the
        // animation the copy plays; positions, attacks and rolls come as before.
        const int walk_stick = motion::local_walk_stick();
        // A walk's tilt that changed by more than a little goes out too (at most ten times a second).
        const bool stick_moved = gait == motion::kWalk && std::abs(walk_stick - g_sent_walk_stick) > 2 &&
                                 now() - g_last_gait > 0.1;
        if (g_role != Role::None && g_lobby && (gait != g_sent_gait || stick_moved || now() - g_last_gait > 0.5)) {
            g_sent_gait = gait;
            g_sent_walk_stick = walk_stick;
            g_last_gait = now();
            GaitMsg m{};
            fill_header(&m, kGait);
            m.gait = static_cast<int8_t>(gait);
            m.walk_stick = static_cast<uint8_t>(walk_stick);
            broadcast(m, false);
        }
        if (g_role != Role::None && g_lobby) {
            for (const motion::Anim& a : anims) {
                // An invader's game sends the Death Knell's only (its crouch, the rings, the arrival), not the
                // bonfire ceremonies (1.5.0).
                const bool knell_anim = a.kind == motion::kHold || a.kind == motion::kRelease ||
                                        (a.kind == 0 && !motion::synced_anim(a.anim) && motion::knell_arrival_anim(a.anim));
                if (g_invade && !knell_anim) continue;
                AnimMsg m{};
                fill_header(&m, kAnim);
                m.kind = a.kind;
                m.anim = a.anim;
                m.loop = a.loop;
                broadcast(m);
                static int lines = 0;
                if (++lines <= 200) {
                    if (a.kind == motion::kHold || a.kind == motion::kRelease) {
                        LOG_INFO("[coop] Our knell crouch %s: told the others", a.kind == motion::kHold ? "held" : "let go");
                    } else {
                        LOG_INFO("[coop] Our %s animation %s %d%s: told the others",
                                 a.kind == 0 && !motion::synced_anim(a.anim) ? "knell" : "bonfire",
                                 a.kind == 0 ? "start" : "stop", a.anim, a.loop ? " (loop)" : "");
                    }
                }
            }
        }
        motion::clear_remote_gaits();
        // A map load frees every character: the matches made before it point at freed memory.
        if (game::loading()) g_chr_peer.clear();
        if (g_role != Role::None && !game::loading()) {
            const std::vector<uintptr_t> live = game::remote_player_chrs();
            for (const auto& [chr, id] : g_chr_peer) {
                if (std::find(live.begin(), live.end(), chr) == live.end()) continue;
                for (const auto& p : g_peers) {
                    if (p.id != id) continue;  // (an invader's too: see the gait above)
                    const bool fresh = p.gait >= 0 && now() - p.gait_at < 1.5;
                    motion::set_remote_gait(chr, fresh ? static_cast<motion::Gait>(p.gait) : motion::kUnknown,
                                            fresh ? p.walk_stick : -1);
                }
            }
        }
    }
    reconcile_ceremonies();
    signs_tick();
    near_tick();
    remote_characters_upkeep();
    knell_anims_tick();
    player_net_watch();
    stray_copy_watch();
    copy_nan_watch();
    itemshare_tick();
    // The host: our bonfires' kindling to the guests whenever it changes (a light, a Kindle, a guest's Kindle).
    if (world::bonfires_changed() && g_role == Role::Host && g_lobby) send_bonfires(0);
    rules::tick();
    {
        const auto& st = rules::state();
        world::set_session(st.active, st.invader, st.invader_present);
        int coop = 1;
        if (g_role == Role::Host || (g_role == Role::Guest && g_step == Step::InWorld)) coop = g_host_coop_players;
        world::set_players(coop);
        bool vicinity = false;
        if (g_role == Role::Host) vicinity = host_vicinity();
        if (g_role == Role::Guest && g_step == Step::InWorld) vicinity = g_host_vicinity;
        world::set_vicinity(vicinity);
        // The other co-op players, five times a second (the list asks the game for each member's character).
        static double team_at = 0;
        if (now() - team_at >= 0.2) {
            team_at = now();
            std::vector<spectate::Teammate> team;
            std::vector<spectate::Teammate> targets;  // we invade: the co-op players, for the Death Knell's view
            bool all_dead = true;
            const PeerInfo* boss_mate = nullptr;  // a living teammate with a boss gauge up (rules: bonfires wait)
            if (g_invade && g_step == Step::InWorld && !game::loading()) {
                // We invade: our teammates are the other invaders of this world.
                const std::vector<party::Remote> members = party::remotes();
                for (const auto& p : g_peers) {
                    if (!invader_teammate(p, members)) continue;
                    spectate::Teammate t;
                    t.id = p.id;
                    t.name = shown_name(p);
                    t.chr = chr_of_peer(p.id);
                    t.alive = !p.dead;
                    t.map = p.map;
                    std::copy(std::begin(p.pos), std::end(p.pos), t.pos);
                    t.pos_at = p.pos_at;
                    t.boss_fight = p.boss_fight && now() - p.last_seen <= 5.0;
                    t.cutscene = p.event_anim == kReportCutscene && now() - p.last_seen <= 5.0;
                    t.loading = p.event_anim == kReportLoading && now() - p.last_seen <= 5.0;
                    if (p.floor_at > 0 && now() - p.floor_at <= 3.0) {
                        t.floor_map = p.floor_map;
                        t.floor_index = p.floor_index;
                    }
                    team.push_back(t);
                }
                for (const auto& p : g_peers) {
                    if (!coop_member(p, members)) continue;
                    spectate::Teammate t;
                    t.id = p.id;
                    t.name = shown_name(p);
                    t.chr = chr_of_peer(p.id);
                    t.alive = !p.dead;
                    t.map = p.map;
                    std::copy(std::begin(p.pos), std::end(p.pos), t.pos);
                    t.pos_at = p.pos_at;
                    t.boss_fight = p.boss_fight && now() - p.last_seen <= 5.0;
                    t.cutscene = p.event_anim == kReportCutscene && now() - p.last_seen <= 5.0;
                    t.loading = p.event_anim == kReportLoading && now() - p.last_seen <= 5.0;
                    if (p.floor_at > 0 && now() - p.floor_at <= 3.0) {
                        t.floor_map = p.floor_map;
                        t.floor_index = p.floor_index;
                    }
                    targets.push_back(t);
                }
                all_dead = false;  // the co-op team's wipe rules are not ours
            } else if (g_role != Role::None && !g_invade && !game::loading()) {
                const std::vector<party::Remote> members = party::remotes();
                for (const auto& p : g_peers) {
                    if (!coop_member(p, members)) continue;
                    // A teammate whose game has had no character for longer than any load (back at the title
                    // screen) does not stand: a host's death waited on a blade whose game had gone to the title,
                    // and spectated a character that was not there (the Deck, 2026-11-27).
                    const bool gone = p.away_since > 0 && now() - p.away_since > kTeammateAwayMax;
                    all_dead &= p.dead || gone;
                    if (!boss_mate && !p.dead && p.boss_fight && now() - p.last_seen <= 5.0) boss_mate = &p;
                    spectate::Teammate t;
                    t.id = p.id;
                    t.name = shown_name(p);
                    t.chr = chr_of_peer(p.id);
                    t.alive = !p.dead && !gone;
                    t.map = p.map;
                    std::copy(std::begin(p.pos), std::end(p.pos), t.pos);
                    t.pos_at = p.pos_at;
                    t.boss_fight = p.boss_fight && now() - p.last_seen <= 5.0;
                    t.cutscene = p.event_anim == kReportCutscene && now() - p.last_seen <= 5.0;
                    t.loading = p.event_anim == kReportLoading && now() - p.last_seen <= 5.0;
                    if (p.floor_at > 0 && now() - p.floor_at <= 3.0) {
                        t.floor_map = p.floor_map;
                        t.floor_index = p.floor_index;
                    }
                    team.push_back(t);
                }
            }
            spectate::set_teammates(team);
            spectate::set_targets(targets);
            world::set_everyone_dead(!team.empty() && all_dead);
            // A team wipe takes every Bloody Mary away (the host's count; its guests follow).
            if (g_role == Role::Host && g_bloody > 0 && world::local_dead() && (team.empty() || all_dead)) {
                bloody_reset("the whole team fell");
            }
            int bloody = 0;
            if (g_role == Role::Host) bloody = g_bloody;
            if (g_role == Role::Guest && !g_invade && g_step == Step::InWorld) bloody = g_host_bloody;
            world::set_bloody(bloody);
            if (!game::loading()) {
                auto& st = rules::state();
                if (boss_mate && !st.teammate_boss_fight) {
                    LOG_INFO("[coop] %s is in a boss fight: bonfires wait until it is decided", boss_mate->name.c_str());
                    if (!world::local_dead() && !world::boss_fight()) say(fmt(kMsgMateBossFight, shown_name(*boss_mate)));
                } else if (!boss_mate && st.teammate_boss_fight) {
                    LOG_INFO("[coop] No teammate is in a boss fight any more: bonfires can be used");
                }
                st.teammate_boss_fight = boss_mate != nullptr;
            }
        }
        if (invasion_undecided()) {
            static double last_down = 0;
            if (now() - last_down > 0.5) {
                last_down = now();
                if (coop_team_down()) {
                    invasion_won();  // also a last guest who left instead of falling
                } else if (g_team_fell && !invader_teammate_standing()) {
                    invasion_team_lost();
                }
            }
        }
        rules::state().team_invasion = invasion_undecided() && team_invasion_host() && invader_teammate_standing();
        static double last_light = 0;
        if (g_role != Role::None && now() - last_light > 0.5 && !game::loading()) {
            last_light = now();
            std::vector<world::RemoteLight> lights;
            for (const auto& [chr, id] : g_chr_peer) {
                for (const auto& p : g_peers) {
                    if (p.id != id || now() - p.last_seen > 5.0 || p.light <= 0) continue;
                    lights.push_back({chr, p.light});
                }
            }
            world::share_lights(lights);
        }
    }
    copy_hold_tick();
    if (!g_flag_queue.empty()) flush_flags();
    if (g_role != Role::None && g_lobby) {
        const bool changed = now() - g_last_info > 0.1 && info_changed();
        const bool floor = now() - g_last_info > kFloorReportGap && floor_changed();
        if (changed || floor || now() - g_last_info > 1.0 || (g_info_again_at > 0 && now() >= g_info_again_at)) {
            g_info_again_at = changed ? now() + 0.15 : 0;
            g_last_info = now();
            send_info();
        }
        if (now() - g_last_ping >= kPingEvery) {
            g_last_ping = now();
            LARGE_INTEGER qpc{};
            QueryPerformanceCounter(&qpc);
            const uint64_t me = steam::self();
            for (uint64_t to : steam::lobby_members(g_lobby)) {
                // (A host answers only the players it let in, and so times only those.)
                if (to == me || is_lost(to) || (g_role == Role::Host && !admitted(to))) continue;
                if (++g_ping_seq == 0) ++g_ping_seq;  // 0 is no ping
                g_pings[g_ping_seq % kPingSlots] = PingOut{g_ping_seq, to, qpc.QuadPart};
                Simple p{};
                fill_header(&p, kPing);
                p.value = g_ping_seq;
                send_to(to, p, false);
            }
        }
    }
}

void host() {
    if (g_role != Role::None) {
        LOG_INFO("[coop] Host request ignored (already %s)", g_role == Role::Host ? "hosting" : "joining");
        return;
    }
    if (!game::in_game() || !game::own_world()) {
        LOG_INFO("[coop] Host request ignored (not in our own world)");
        return;
    }
    g_role = Role::Host;
    host_open_lobby();
}

// 2.8.0, a blade of the Darkmoon: to the aid of a world under invasion. It is found by its lobby's "ptdesc_blue"
// (no password), joined as a co-op guest who arrives beside the host, and left when no invader remains (protect_tick).
void protect_search(bool quiet) {
    if (g_role != Role::None || !game::in_game() || !game::own_world()) return;
    g_role = Role::Guest;
    g_invade = false;
    g_protect = true;
    g_protect_quiet = quiet;
    if (!quiet) {
        say(kMsgBladeSearch);
        LOG_INFO("[coop] Searching for a world under invasion (a blade of the Darkmoon)");
    }
    guest_search();
}

void close_for_covenant(int what);  // below
bool alone_at_home();               // below

void protect() {
    if (refuse_while_forced()) return;
    if (test_search_held("The Blue Eye Orb")) {  // before our world closes for it
        say(kMsgTestNoHosts);
        return;
    }
    if (g_role == Role::Host && alone_at_home()) {
        close_for_covenant(2);  // our open, empty world closes; the search begins once it has
        return;
    }
    protect_search(false);
}

bool protecting() { return g_protect && g_role == Role::Guest && g_step == Step::InWorld; }
void set_test_look(int look) { set_test_look_impl(look); }
double invader_present_for() { return invader_present_for_impl(); }

// 2.8.0: alone in our own world, for the covenants' summons: no session, or our world open with nobody in it (no
// guest, no invader, nobody knocking or joining, no group invasion of ours, no Eye of Death knocking from it).
bool alone_at_home() {
    if (!game::in_game() || game::loading() || !game::own_world() || !game::player()) return false;
    if (g_knock.searching || g_knock.joining || g_knock.lobby || !g_knock.worlds.empty()) return false;
    if (g_role == Role::None) return true;
    if (g_role != Role::Host || g_step != Step::Hosting || !g_lobby) return false;
    if (!g_pending.empty() || g_group.phase != GroupPhase::None) return false;
    for (const auto& q : g_peers) {
        if (now() - q.last_seen <= 10.0) return false;
    }
    return steam::lobby_members(g_lobby).size() <= 1;
}


void start_forest_search() {
    g_role = Role::Guest;
    g_invade = true;
    g_protect = false;
    g_forest = true;
    g_forest_quiet = true;
    LOG_INFO("[coop] Forest Hunter (covenant summons): looking for a trespasser's world");
    guest_search();
}

void close_for_covenant(int what) {
    LOG_INFO("[coop] %s: our world, open with nobody in it, closes for it and opens again when we are home",
             what == 1 ? "A Forest Hunter's summon" : what == 2 ? "The Blue Eye Orb" : "A blade's summon");
    g_cov_go = what;
    g_cov_go_at = now();
    g_reopen_world = true;
    g_reopen_said = false;
    g_leave_to_invade = what == 1;  // a Forest Hunter's summon invades: it goes from a world that must stay open too
    leave();
    g_leave_to_invade = false;
}

// Our world is open: a world that calls for our covenant is looked for first, without closing ours (a lobby list);
// only when there is one does our world close for the summon.
void covenant_probe(int what) {
    if (test_search_held(what == 1 ? "A Forest Hunter's summons" : "A blade's summons")) return;
    g_cov_probing = true;
    const int gen = ++g_cov_probe_gen;
    std::vector<std::pair<std::string, std::string>> filters;
    if (what == 1) {
        filters = {{"ptdesc_invade", "1"}, {"ptdesc_map", g_forest_map}};
    } else {
        filters = {{"ptdesc_blue", "1"}};
    }
    steam::find_lobbies(filters, 20, [gen, what](std::vector<uint64_t> found) {
        if (gen != g_cov_probe_gen) return;
        g_cov_probing = false;
        const std::string me = std::to_string(steam::self());
        size_t calls = 0;
        test_worlds(&found, "Covenant summons");  // a test machine's: the named hosts' worlds only
        for (uint64_t l : found) {
            if (l == g_lobby || steam::lobby_data(l, "ptdesc_host") == me || !same_version(lobby_version(l))) continue;
            if (what == 1 && !g_forest_host.empty()) {
                std::string name = steam::lobby_data(l, "ptdesc_name");
                for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                if (name.find(g_forest_host) == std::string::npos) continue;  // diagnostics: that host only
            }
            ++calls;
        }
        LOG_INFO("[coop] Covenant summons (our world open): %zu world(s) call for us", calls);
        if (calls == 0 || !g_cfg.covenant_summons || g_role != Role::Host || !alone_at_home() ||
            (forced_open() && what != 1) ||
            world::local_dead() || world::boss_fight() || knell::viewing()) {
            return;
        }
        close_for_covenant(what);
    });
}

// The covenant summons (CovenantSummons, the settings page's "Covenant summons"): in the Forest Hunter or the Blade of
// the Darkmoon covenant, alone in our own world (alone_at_home: closed, or open with nobody in it), standing and out
// of a boss fight, every 20 s: a Forest Hunter invades a world whose host is in the Darkroot Garden, a blade answers a
// world under invasion, as the covenant's ring did when worn in the game (2.8.0 test builds asked for the ring, worn,
// then carried). Nothing is shown until a world is found. Not while our world must stay open (force_open), nor while
// the Death Knell's view is open (a search's end takes that view's loads for ours).
// Each try asks Steam for a lobby list (a quiet search, or the probe of an open world); nothing shows when none calls.
// 20 s (2.8.0 test builds: 40 s; the user, 2026-11-28: summons should come sooner).
constexpr double kCovenantSummonEvery = 20.0;

void covenant_summons_tick() {
    // A summon that closes our open world: its search, once the world has closed.
    if (g_cov_go) {
        if (g_role == Role::Host) {
            if (now() - g_cov_go_at > 30.0) {
                LOG_INFO("[coop] Covenant summons: our world did not close; the summon is called off");
                g_cov_go = 0;
            }
            return;
        }
        const int what = g_cov_go;
        g_cov_go = 0;
        if (g_role != Role::None || !game::in_game() || !game::own_world() ||
            (what != 2 && !g_cfg.covenant_summons)) {
            LOG_INFO("[coop] Covenant summons: called off (%s)", what != 2 && !g_cfg.covenant_summons
                                                                    ? "switched off" : "something else began");
            return;  // a world closed for it opens again (g_reopen_world)
        }
        if (what == 1) {
            start_forest_search();
        } else {
            protect_search(what == 3);
        }
        return;
    }
    // Home again after a summon that closed our world: it opens again (quietly when it never left). Open already (a
    // forced opening came first): nothing more to open, and a later close of ours stays a close.
    // A world still closing (Step::Closing keeps Role::Host until the game session has ended) is not open.
    if (g_reopen_world && g_role == Role::Host && g_step != Step::Closing) {
        g_reopen_world = false;
        LOG_INFO("[coop] Home after a covenant's summon: our world is open already");
    }
    if (g_reopen_world && g_role == Role::None && game::in_game() && !game::loading() && game::own_world() &&
        game::player() && !world::local_dead()) {
        g_reopen_world = false;
        LOG_INFO("[coop] Home after a covenant's summon: our world opens again");
        g_open_quiet = !g_reopen_said;
        host();
        return;
    }
    if (!g_cfg.covenant_summons || g_cov_probing || now() < g_cov_next) return;
    const int vow = covenant::vow();
    const bool forest = vow == covenant::kForest;
    if (!forest && vow != covenant::kDarkmoon) return;
    if (now() < (forest ? g_forest_next : g_protect_next)) return;
    g_cov_next = now() + kCovenantSummonEvery;
    // A world that must stay open may still be left to invade (a Forest Hunter), not to join (a blade).
    if ((forced_open() && !forest) || world::local_dead() || world::boss_fight() || knell::viewing() ||
        !alone_at_home()) {
        return;
    }
    if (g_role == Role::Host) {
        covenant_probe(forest ? 1 : 3);
    } else if (forest) {
        start_forest_search();
    } else {
        protect_search(true);
    }
}

bool alone_in_open_world() { return g_role == Role::Host && alone_at_home(); }

void test_forest(const char* map, const char* host, int ring) {
    if (map && map[0]) g_forest_map = map;
    g_forest_host = host ? host : "";
    for (char& c : g_forest_host) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (ring != 0) game::test_wear_ring(ring);
    g_forest_next = 0;
    g_protect_next = 0;
    g_cov_next = 0;
    LOG_INFO("[diag] forest: the summon goes to hosts in map %s named like '%s'; covenant %d, covenant summons %s",
             g_forest_map.c_str(), g_forest_host.c_str(), covenant::vow(), g_cfg.covenant_summons ? "on" : "off");
}

// A blade of the Darkmoon in the world it protects (the summon itself: covenant_summons_tick).
void protect_tick() {
    if (!protecting() || game::loading() || !game::player()) return;
    if (world::local_dead()) {
        g_protect_fell = true;
        return;
    }
    if (g_protect_fell) {
        LOG_INFO("[coop] Blade of the Darkmoon: we fell in the world we protect; going home");
        say(kMsgBladeFell);
        leave();
        return;
    }
    if (rules::state().invader_present) {
        g_protect_met = true;
        g_protect_peace = 0;
        return;
    }
    if (g_protect_peace <= 0) g_protect_peace = now();
    // The last invader has gone (their defeat is paid a moment later, with the team's), or none was left when we
    // arrived.
    if (now() - g_protect_peace >= (g_protect_met ? 8.0 : 25.0)) {
        LOG_INFO("[coop] Blade of the Darkmoon: no invader is left in the world we protect (%s); going home",
                 g_protect_met ? "one was here" : "none was here when we came");
        say(kMsgBladeDone);
        leave();
    }
}

void join() {
    if (refuse_while_forced()) return;
    if (g_role != Role::None) {
        LOG_INFO("[coop] Join request ignored (already in a session)");
        return;
    }
    if (!game::in_game() || !game::own_world()) {
        LOG_INFO("[coop] Join request ignored (not in our own world)");
        return;
    }
    g_role = Role::Guest;
    g_invade = false;
    g_protect = false;
    LOG_INFO("[coop] Searching for a session");
    guest_search();
}

// The Dragon Eye invades as the Chaos Eye Orb does, as a Dragon Spirit (2.8.0): drawn dark in every game (own_look).
void invade_dragon() {
    g_dragon_asked = true;
    invade();
    g_dragon_asked = false;
}

void invade() {
    g_dragon = g_dragon_asked;
    // A world that must stay open (2.8.0) may still invade: the search runs with the world open (group_invade), and
    // the time waits while we are away (penalties_tick).
    // Hosting (1.6.0): the whole party invades another world together, or the orb calls our search off.
    if (g_role == Role::Host) {
        group_invade();
        return;
    }
    if (g_role != Role::None) {
        LOG_INFO("[coop] Invade request ignored (already in a session)");
        return;
    }
    if (!game::in_game() || !game::own_world()) {
        LOG_INFO("[coop] Invade request ignored (not in our own world)");
        return;
    }
    g_role = Role::Guest;
    g_invade = true;
    g_protect = false;
    LOG_INFO("[coop] Searching for a world to invade");
    guest_search();
}

void leave() {
    if (g_role == Role::None) {
        LOG_INFO("[coop] Leave request ignored (not in a session)");
        return;
    }
    if (g_role == Role::Host && g_step == Step::Closing) {
        LOG_INFO("[coop] Leave request ignored (the session is already closing)");
        return;
    }
    if (g_role == Role::Host && !g_leave_to_invade && refuse_while_forced()) return;
    Simple bye{};
    fill_header(&bye, kBye);
    broadcast(bye);
    if (g_role == Role::Host) {
        if (g_step != Step::Hosting) {
            // The lobby was still being made: nothing to end in the game.
            finish(L"");
            return;
        }
        // See host_close_tick. The guests go first; the host's own game session ends when it is alone.
        // Earlier builds ended the game session right here, with the guests still in it.
        if (g_lobby) steam::set_lobby_joinable(g_lobby, false);
        g_pending.clear();
        g_close_at = now();
        g_close_left = false;
        g_close_forced = false;
        rules::state().closing = true;
        set_step(Step::Closing);
        LOG_INFO("[coop] Disbanding: %zu guest(s) told to leave (game session %d, %d member(s))", g_peers.size(),
                 game::session_state(), game::member_count());
        return;
    }
    if (g_step == Step::InWorld || g_step == Step::Loading) {
        guest_go_home(kMsgReturnHome, "we left");
    } else {
        rules::state().leaving = true;
        if (game::session_state() != 0) game::leave_session();
        finish(L"");
    }
}

void close_world() {
    if (g_role != Role::Host || refuse_while_forced()) return;
    LOG_INFO("[coop] The host closes the world (%zu other player(s))", g_peers.size());
    say(kMsgWorldClosed);
    leave();
}

namespace {

// Every co-op guest in our lobby knows free for all. An older guest's game would take it for no rules at all: its
// player could neither hurt nor lock on to the others, while their games would let them hurt that player.
bool guests_know_free_for_all() {
    if (!g_lobby) return true;
    const uint64_t me = steam::self();
    for (uint64_t m : steam::lobby_members(g_lobby)) {
        if (m == me) continue;
        const PeerInfo* p = peer(m);
        if (p->invader) continue;
        if (compare_versions(p->mod, kFreeForAllVersion) < 0) {
            LOG_INFO("[coop] Free for all left out: %s has Prepare to Co-op %s", p->name.c_str(),
                     p->mod.empty() ? "1.0.0" : p->mod.c_str());
            return false;
        }
    }
    return true;
}

}  // namespace

// The Ominous Tome: no rules, allies hostile (friendly fire without lock-on), the host against the guests, free for
// all (1.4.0: friendly fire with lock-on on everyone), and round again.
void cycle_rules() {
    if (!hosting()) return;
    auto& st = rules::state();
    st.world_rules = (st.world_rules + 1) % 4;
    if (st.world_rules == 3 && !guests_know_free_for_all()) {
        say(kMsgRulesNeedsNew);
        st.world_rules = 0;
    }
    LOG_INFO("[coop] World rules now %d (0 none, 1 allies hostile, 2 teams, 3 free for all)", st.world_rules);
    say(rules_text(st.world_rules));
    g_last_state = 0;  // tell the guests now
}

// 2.8.0: the Eye of Death of a Gravelord Servant. Our world must be open (we host, alone or with guests): to curse
// other players' worlds is to be open to them. Up to kCurseWorlds other worlds that take curses now are picked at
// random and knocked on, one after the other, while our world stays open: we enter the world's lobby, send its host a
// kCurse, wait for the answer (the curse's minutes, 0: refused) and leave again. The first world cursed keeps our own
// world open to invaders for kForcedOpen (force_open), and its host's invasions find our world first. One eye is
// taken, as the game's own use takes one, and given back if no world was cursed. Up to the first review of 2.8.0 the
// eye was used in a session to curse the session's own world, and out of one with our world closed.
bool knock_active() {
    return g_knock.searching || g_knock.joining || g_knock.lobby || !g_knock.worlds.empty() || g_knock.tried > 0;
}

// Tests (2.9.0): a machine whose remote control is on (test_eye_guard, from stress.cpp; never in a release build, whose
// remote control is a stub or off) takes from a search only the worlds of the hosts a test named, and makes none while
// none is named: every invasion (the Chaos Eye Orb's, the Red Eye Orbs', the Dragon Eye's, alone or a host's group
// invasion), every blade of the Darkmoon's and Forest Hunter's search (the Blue Eye Orb, the covenant summons), the
// Eye of Death's knocks, and every co-op join (the Crystal Eye Orb, coopjoin). None of the others has a password, and a
// join's is empty unless set, so a test machine could invade, ask, curse or join any world: a stranger's (a 2.9.0 PTDE
// build speaks protocol 9 with 2.8.0's worlds; xplay21: a menu orb's group search counted strangers' worlds with room)
// or the user's Deck when it hosts. A join still needs our password too. The hosts: `testhosts HOST[,HOST]` (or
// `eyehosts`, `eye HOST`, test_eye_hosts), kept until named again; `coopinvade HOST` / `coopjoin HOST` take that host
// alone, for that invasion or join (g_test_target). Nothing is used up by a search held: the orbs never are, the Eye of
// Death is taken after.
namespace {
bool g_test_eye_guard = false;
std::string g_test_eye_hosts;  // lower case, comma-separated parts of host names

// The name the host's lobby gives (a stranger's persona may not be known), lower case.
std::string lobby_host_lower(uint64_t lobby) {
    std::string name = steam::lobby_data(lobby, "ptdesc_name");
    if (name.empty()) name = steam::persona(steam::lobby_owner(lobby));
    for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return name;
}

bool test_named(const std::string& name) {  // `name` in lower case
    size_t at = 0;
    while (at < g_test_eye_hosts.size()) {
        const size_t end = std::min(g_test_eye_hosts.find(',', at), g_test_eye_hosts.size());
        const std::string part = g_test_eye_hosts.substr(at, end - at);
        if (!part.empty() && !name.empty() && name.find(part) != std::string::npos) return true;
        at = end + 1;
    }
    return false;
}

bool test_eye_host(uint64_t lobby) { return test_named(lobby_host_lower(lobby)); }
}  // namespace

void test_eye_guard() {
    if (g_test_eye_guard) return;
    g_test_eye_guard = true;
    LOG_INFO("[diag] A test machine (the remote control is on): joins, invasions, group invasions, blades, Forest "
             "Hunters and the Eye of Death take only the worlds of the hosts `testhosts HOST[,HOST]` names, none while "
             "none is, and our world lets in only their players");
}

void test_eye_hosts(const char* hosts) {
    g_test_eye_hosts = hosts ? hosts : "";
    for (char& c : g_test_eye_hosts) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    LOG_INFO("[diag] Test hosts: this machine's searches take only the worlds of hosts named like '%s'",
             g_test_eye_hosts.c_str());
}

bool test_eye_named() { return !g_test_eye_hosts.empty(); }

bool test_search_held(const char* what) {
    if (!g_test_eye_guard || test_eye_named() || !g_test_target.empty()) return false;
    static int lines = 0;
    if (++lines <= 30) {
        LOG_INFO("[diag] %s: a test machine with no test host named (testhosts HOST[,HOST]): nothing searched", what);
    }
    return true;
}

// A knock on our world (a co-op guest, an invader, a group's member, a blade, a Forest Hunter) on a test machine: only
// from a player whose persona the test hosts name, none while none is (2.9.0, xplay24b: a test host with AllowInvaders
// on let a stranger's invader in; invasions carry no password). It is answered as a full world, so their game moves on.
bool test_knock_refused(uint64_t from) {
    if (!g_test_eye_guard) return false;
    const std::string persona = steam::persona(from);
    std::string name = persona;
    for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (test_named(name)) return false;
    static int lines = 0;
    if (++lines <= 30) {
        LOG_INFO("[diag] %s knocked: answered as a full world (a test machine lets in only players named like '%s')",
                 persona.c_str(), g_test_eye_hosts.c_str());
    }
    return true;
}

void test_worlds(std::vector<uint64_t>* found, const char* what) {
    if (!g_test_eye_guard && g_test_target.empty()) return;
    const size_t all = found->size();
    const std::string want = g_test_target;  // coopinvade / coopjoin HOST: that host alone
    found->erase(std::remove_if(found->begin(), found->end(),
                                [&want](uint64_t l) {
                                    return want.empty() ? !test_eye_host(l)
                                                        : lobby_host_lower(l).find(want) == std::string::npos;
                                }),
                 found->end());
    LOG_INFO("[diag] %s (a test): %zu of %zu world(s) are of a host named like '%s'", what, found->size(), all,
             want.empty() ? g_test_eye_hosts.c_str() : want.c_str());
}

bool gravelord_curse() {
    if (!hosting()) {
        say(kMsgEyeNeedsOpen);
        LOG_INFO("[coop] Eye of Death: our world is not open");
        return true;
    }
    if (knock_active() || g_group.phase != GroupPhase::None) {
        say(kMsgEyeBusy);
        return true;
    }
    if (!game::in_game() || !game::own_world()) return true;
    if (test_search_held("Eye of Death")) {  // the eye is kept
        say(kMsgTestNoHosts);
        return true;
    }
    if (items::take(covenant::kEyeOfDeath, 1) < 1) return true;
    g_knock = CurseKnock{};
    g_knock.searching = true;
    say(kMsgEyeSeeks);
    LOG_INFO("[coop] Eye of Death: looking for worlds to curse (ours stays open)");
    const int gen = ++g_knock_gen;
    steam::find_lobbies({{"ptdesc", "1"}}, 50, [gen](std::vector<uint64_t> found) {
        if (gen != g_knock_gen) return;
        g_knock.searching = false;
        const uint64_t me = steam::self();
        const std::string me_text = std::to_string(me);
        const size_t all = found.size();
        found.erase(std::remove_if(found.begin(), found.end(),
                                   [me, &me_text](uint64_t l) {
                                       return l == g_lobby || steam::lobby_owner(l) == me ||
                                              steam::lobby_data(l, "ptdesc_host") == me_text ||
                                              !same_version(lobby_version(l)) ||
                                              steam::lobby_data(l, "ptdesc_curse") != "1";
                                   }),
                    found.end());
        test_worlds(&found, "Eye of Death");  // of those that take a curse
        static std::mt19937_64 rng(static_cast<uint64_t>(GetTickCount64()) ^ me);
        std::shuffle(found.begin(), found.end(), rng);
        if (found.size() > kCurseWorlds) found.resize(kCurseWorlds);
        LOG_INFO("[coop] Eye of Death: %zu world(s) found, %zu take a curse now", all, found.size());
        if (found.empty()) {
            say(kMsgEyeNone);
            items::give(covenant::kEyeOfDeath, 1);  // nothing was cursed: the eye is kept
            return;
        }
        g_knock.worlds = found;
        g_knock.tried = 0;
    });
    return true;
}

// A knocked world's session ends, unless its player is with us now (we joined that world meanwhile).
void knock_close(uint64_t owner) {
    if (owner && owner != g_host && !admitted(owner)) steam::close(owner);
}

// The world we stand in now: left; its answer is still awaited if it has not come (2.9.0).
void knock_leave() {
    if (g_knock.lobby != g_lobby) steam::leave_lobby(g_knock.lobby);
    if (g_knock.answered) {
        knock_close(g_knock.owner);
    } else {
        g_knock.waiting.emplace_back(g_knock.owner, g_knock.since + kCurseAnswerWait);
    }
    g_knock.lobby = 0;
    g_knock.owner = 0;
}

// The answer of a world we knocked on: the one we stand in, or one we moved on from whose answer is awaited (a late
// answer counts as an answer in time would: the host is cursed either way). False: not an answer to our knocks.
bool knock_answer(uint64_t from, unsigned minutes) {
    bool late = false;
    if (g_knock.lobby && from == g_knock.owner) {
        if (g_knock.answered) return true;
        g_knock.answered = true;
    } else {
        const auto it = std::find_if(g_knock.waiting.begin(), g_knock.waiting.end(),
                                     [from](const std::pair<uint64_t, double>& w) { return w.first == from; });
        if (it == g_knock.waiting.end()) return false;
        g_knock.waiting.erase(it);
        knock_close(from);
        late = true;
    }
    const char* when = late ? " (its answer came after we moved on)" : "";
    if (minutes) {
        ++g_knock.cursed;
        g_cursed_by_us[from] = now() + 4.0 * 60.0 * minutes;
        LOG_INFO("[coop] Eye of Death: %s's world is cursed for %u minute(s)%s", steam::persona(from).c_str(), minutes,
                 when);
        if (g_knock.cursed == 1) {
            force_open(kMsgEyeMarked);
            g_gravelording = true;  // drawn as a dark spirit at home while it lasts (own_look)
            penalties_save();
        }
    } else {
        LOG_INFO("[coop] Eye of Death: %s's world takes no curse now%s", steam::persona(from).c_str(), when);
    }
    return true;
}

// A world whose answer to our knock is still awaited: the one we stand in, or one we moved on from.
bool knock_awaits(uint64_t from) {
    if (g_knock.lobby && from == g_knock.owner) return true;
    return std::any_of(g_knock.waiting.begin(), g_knock.waiting.end(),
                       [from](const std::pair<uint64_t, double>& w) { return w.first == from; });
}

// Anything from a knocked world whose answer is awaited, after Steam said its session failed since our knock: the knock
// went with that session (xplay21m: the first use's session failed both ways at once, Steam took the world's next
// request 2 s later, and nothing went again, so the eye came back for nothing). Now it goes again, once, as a vanilla
// invitation is tried again, and the answer is awaited at least kCurseKnockWait more.
void knock_heard(uint64_t from) {
    if (!from || !knock_awaits(from)) return;
    if (std::find(g_knock.resent.begin(), g_knock.resent.end(), from) != g_knock.resent.end()) return;
    const auto it = std::find_if(g_knock.waiting.begin(), g_knock.waiting.end(),
                                 [from](const std::pair<uint64_t, double>& w) { return w.first == from; });
    const bool standing = it == g_knock.waiting.end();
    const double since = standing ? g_knock.since : it->second - kCurseAnswerWait;
    const auto failed = g_p2p_failed.find(from);
    if (failed == g_p2p_failed.end() || failed->second < since) return;
    g_knock.resent.push_back(from);
    if (!standing) it->second = std::max(it->second, now() + kCurseKnockWait);
    steam::accept(from);
    CurseMsg m{};
    fill_header(&m, kCurse);
    m.who = steam::self();
    send_to(from, m);
    LOG_INFO("[coop] Eye of Death: %s's world is heard again after its session failed %.1f s after our knock: knocked "
             "again (%.0f s after the first)", steam::persona(from).c_str(), failed->second - since, now() - since);
}

bool heard_across(uint64_t from, uint8_t type, const uint8_t* data, uint32_t size) {
    switch (type) {
        case kCurse: {
            // The answer of a world our Eye of Death knocked on, while it is awaited: we stand (or stood) in its lobby,
            // it is not in ours (xplay21m: that host cursed, the eye given back).
            if (knock_awaits(from)) return true;
            // A Gravelord Servant's knock on our world that comes after it left our lobby again (it waits there
            // kCurseKnockWait; a knock sent again, knock_heard): a knock names its sender.
            CurseMsg m{};
            if (g_role != Role::Host || size < sizeof(m)) return false;
            std::memcpy(&m, data, sizeof(m));
            return m.who == from && m.minutes == 0;
        }
        case kGroupAnswer:
            // The answer of the world our group asks for places (we stand in its lobby beside our own).
            return g_group.lead && g_group.phase == GroupPhase::Searching && g_group.asking &&
                   from == g_group.asking_host;
        case kGroupOff:
        case kGroupBack:
            // Our group's host while we are out of its session (home alone, our links in an extras-only lobby).
            return !g_group.lead && g_group.phase != GroupPhase::None && from == g_group.leader;
        case kGroupHere:
            // A player of our group still out, until back in our world.
            return g_group.lead && g_group.phase != GroupPhase::None && in_group(from);
        case kHello:
        case kGroupAsk:
            // A knock on our open world (a join or an invasion, a blade's or a Forest Hunter's: each is a hello) and a
            // group's ask for places, while we host. From a game linked with ours for the online extras they come
            // before Steam's word that it entered our lobby: the link's session is open already, where a stranger's
            // waits for that word (steam.cpp). xplay21p: the PTDE host dropped a Remastered group's ask (it goes once)
            // that came 25 ms before "entered the lobby", and lost each cross invader's first hello the same way (it
            // was heard when sent again, kHelloWait later). Both handlers check the version, edition and CrossPlay.
            return hosting();
        default:
            return false;
    }
}

void curse_knock_tick() {
    if (!knock_active()) return;
    if (!hosting() && !g_knock.stopped) {
        // Our world closed (or we left it): no more worlds are knocked on. The answers of those knocked on are still
        // awaited, and the eye is kept only if none of them cursed its world (as when the knocks run out; up to the
        // first review of 2.8.0 it was lost here, up to 2.9.0 an answer still on its way was).
        g_knock.stopped = true;
        ++g_knock_gen;  // a search or a join under way ends there
        g_knock.searching = false;
        g_knock.joining = false;
        g_knock.worlds.clear();
        if (g_knock.lobby) knock_leave();
        LOG_INFO("[coop] Eye of Death: the knocking stops, our world is closed (%d world(s) cursed, %zu answer(s) "
                 "awaited)", g_knock.cursed, g_knock.waiting.size());
    }
    if (g_knock.lobby) {
        if (!g_knock.answered && now() - g_knock.since < kCurseKnockWait) return;
        knock_leave();
    }
    for (auto it = g_knock.waiting.begin(); it != g_knock.waiting.end();) {
        if (now() < it->second) {
            ++it;
            continue;
        }
        LOG_INFO("[coop] Eye of Death: no answer from %s's world in %.0f s", steam::persona(it->first).c_str(),
                 kCurseAnswerWait);
        knock_close(it->first);
        it = g_knock.waiting.erase(it);
    }
    if (g_knock.searching || g_knock.joining) return;
    if (g_knock.worlds.empty()) {
        if (!g_knock.waiting.empty()) return;  // the eye's outcome waits for their answers
        // An eye given back goes to the character that used it: not at the title screen or in a load, where the
        // inventory takes none (it waits for the game; a closed world's late answers can end there).
        if (g_knock.cursed == 0 && (!game::in_game() || game::loading())) return;
        if (g_knock.stopped && g_knock.tried == 0) {
            LOG_INFO("[coop] Eye of Death: no world was knocked on; the eye is kept");
            items::give(covenant::kEyeOfDeath, 1);
            g_knock = CurseKnock{};
            return;
        }
        if (g_knock.tried > 0) {
            LOG_INFO("[coop] Eye of Death: %d of %d world(s) knocked on are cursed", g_knock.cursed, g_knock.tried);
            if (g_knock.cursed > 0) {
                say(fmt(kMsgEyeCursed, std::to_wstring(g_knock.cursed)));
            } else {
                say(kMsgEyeNone);
                items::give(covenant::kEyeOfDeath, 1);
            }
            g_knock = CurseKnock{};
        }
        return;
    }
    const uint64_t next = g_knock.worlds.back();
    g_knock.worlds.pop_back();
    g_knock.joining = true;
    ++g_knock.tried;
    const int gen = g_knock_gen;
    steam::join_lobby(next, [gen](bool ok, uint64_t lobby) {
        if (gen != g_knock_gen) {
            if (ok && lobby && lobby != g_lobby) steam::leave_lobby(lobby);
            return;
        }
        g_knock.joining = false;
        if (!ok || !lobby) return;
        g_knock.lobby = lobby;
        g_knock.owner = steam::lobby_owner(lobby);
        g_knock.since = now();
        g_knock.answered = false;
        steam::accept(g_knock.owner);
        CurseMsg m{};
        fill_header(&m, kCurse);
        m.who = steam::self();
        send_to(g_knock.owner, m);
        LOG_INFO("[coop] Eye of Death: knocked on %s's world", steam::persona(g_knock.owner).c_str());
    });
}

void gravelord_invitation() { g_nito_seen.fetch_add(1); }

std::vector<uint64_t> linked_nodes() {
    // D31: the players of our PTC session (the game's frames' route), of either game, and the worlds our host's game
    // linked with (pick_links).
    std::vector<uint64_t> out;
    AcquireSRWLockShared(&g_route_lock);
    for (const auto& [id, game] : g_route) out.push_back(id);
    ReleaseSRWLockShared(&g_route_lock);
    AcquireSRWLockShared(&g_link_lock);
    for (uint64_t id : g_links_out) out.push_back(id);
    for (uint64_t id : g_links_in) out.push_back(id);
    ReleaseSRWLockShared(&g_link_lock);
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    out.erase(std::remove(out.begin(), out.end(), steam::self()), out.end());
    return out;
}

void test_deed(int deed, int units, bool forest) {
    if (units < 1) units = 1;
    if (deed == 2) {
        g_medal_flag = -1;
        g_medal_at = now() - kMedalWait;
        g_medal_before = items::count(covenant::kSunlightMedal);
        g_medal_units = units;
        return;
    }
    if (deed == 0) {
        g_won += units;
        ++g_won_count;
        g_won_at = now() - kRewardGather;
        g_won_home = false;
        g_won_forest = forest;
    } else {
        g_repelled += units;
        g_repelled_at = now() - kRewardGather;
    }
}

void test_curse(int seconds) { curse_for(seconds, L"a test", false); }

void test_indicted() { indicted(L"a test"); }

void test_invade(const char* host) {
    g_test_target = host ? host : "";
    for (char& c : g_test_target) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    invade();
}

void test_join(const char* host) {
    g_test_target = host ? host : "";
    for (char& c : g_test_target) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    join();
}

// The 32-bit words of [base + from, base + to) as floats where they read as ordinary numbers, for the log.
std::string float_fields(uintptr_t base, uint32_t from, uint32_t to) {
    uint8_t buf[0x400];
    if (!base || to <= from || to - from > sizeof(buf) || !nan_read(buf, base + from, to - from)) return " (unreadable)";
    std::string out;
    for (uint32_t at = 0; at + 4 <= to - from; at += 4) {
        float f = 0;
        std::memcpy(&f, buf + at, 4);
        if (!std::isfinite(f) || f == 0.0f || std::fabs(f) < 1e-6f || std::fabs(f) > 1e7f) continue;
        char b[40];
        std::snprintf(b, sizeof(b), " +%X=%.3g", static_cast<unsigned>(from + at), f);
        out += b;
    }
    return out;
}

void test_nan_copy() {
    for (const auto& [chr, id] : g_chr_peer) {
        uintptr_t ctrl = 0, phys = 0, manip = 0;
        if (!read_ptr(chr + kChrCtrl, &ctrl) || !ctrl || !read_ptr(ctrl + kCtrlPhysics, &phys) || !phys) continue;
        read_ptr(chr + kChrManipulator, &manip);
        LOG_INFO("[diag] nancopy: before: body %08X:%s", phys, float_fields(phys, 0, 0x200).c_str());
        LOG_INFO("[diag] nancopy: before: network move %08X:%s", manip, float_fields(manip, 0, 0x2C0).c_str());
        LOG_INFO("[diag] nancopy: before: not numbers in the body:%s; the network move:%s",
                 nonfinite_fields(phys, 0x200).c_str(), nonfinite_fields(manip, 0x300).c_str());
        const float nan3[3] = {std::nanf(""), std::nanf(""), std::nanf("")};
        const bool ok = nan_write(phys + 0x10, nan3, sizeof(nan3));
        LOG_INFO("[diag] nancopy: %s's character %08X put at (nan, nan, nan)%s", steam::persona(id).c_str(), chr,
                 ok ? "" : ": the write failed");
        return;
    }
    LOG_INFO("[diag] nancopy: no other player's character here");
}

void test_invader(int n) {
    g_test_invader = std::max(0, std::min(kMaxSessionPlayers, n));
    g_last_state = 0;
    LOG_INFO("[diag] fakeinvader %d: the host counts that many invaders that are not there", g_test_invader);
}

void taunt() {
    if (!hosting()) return;
    // Used again, the fingers stop the taunt (2.8.0, the user): invaders find the world as often as any other, and
    // InvasionCooldown holds again for the invasions that end from now on.
    if (rules::state().taunt) {
        rules::state().taunt = false;
        steam::set_lobby_data(g_lobby, "ptdesc_fingers", "0");
        LOG_INFO("[coop] Invaders are no longer taunted into this world (Dried Fingers used again)");
        say(kMsgTauntOff);
        g_last_state = 0;
        return;
    }
    rules::state().taunt = true;
    steam::set_lobby_data(g_lobby, "ptdesc_fingers", "1");  // not ptdesc_taunt: see kFingersWeight
    // No InvasionCooldown while the fingers are in effect: one that is running ends now (invasion_over starts none).
    const bool cooling = now() < g_invade_open_at;
    g_invade_open_at = 0;
    publish_cooldown();
    LOG_INFO("[coop] Invaders are taunted into this world; no invasion cooldown until the session ends%s",
             cooling ? " (the one running is lifted)" : "");
    say(kMsgTaunt);
    g_last_state = 0;
}

// The Cursed Pendant curses our own world, offline or hosting, and lifts the curse when used again. It cannot be
// used in another player's world, nor while joining one (coop.cpp can_use).
void curse_world() {
    if (!game::own_world() || g_role == Role::Guest) return;
    g_own_curse = !g_own_curse;
    g_curse_owner = party::local_name();
    apply_curse();
    if (g_own_curse) {
        LOG_INFO("[coop] The world is cursed (pure black World Tendency, %s)", hosting() ? "hosting" : "no session");
        say(kMsgCursed);
    } else if (curse_end() > now()) {
        // The pendant lifts only its own curse: one another player laid (an Eye of Death, an indictment) holds, and
        // its phantoms stay (2.8.0 after the first review: up to then this ended them).
        LOG_INFO("[coop] The pendant's curse is lifted; the one laid on our world holds (%.0f s left)",
                 curse_end() - now());
        say(fmt(kMsgCurseHolds, minutes_seconds(static_cast<int>(std::ceil(curse_end() - now())))));
    } else {
        LOG_INFO("[coop] The curse on the world is lifted");
        say(kMsgCurseLifted);
        rules::end_disasters(false);
    }
    g_last_state = 0;
}

namespace {
// Host: a Homeward trip of the party's, used by us (`by` 0) or by a co-op guest (kHomewardAsk).
bool start_homeward(HomewardKind kind, uint64_t by) {
    uint32_t why = trip_slot_busy() ? kTravelBusy : trip_refusal(kind == kHomeDarksign ? kTripDarksign : kTripBone);
    if (!why && kind == kHomeBone && bone_missing()) why = kTravelNoBone;
    if (why) {
        if (by) {
            LOG_INFO("[coop] %s used a %s: refused (%u)", steam::persona(by).c_str(), homeward_name(kind), why);
            answer_travel(by, why);
        } else {
            homeward_refused(why, kind);
        }
        return false;
    }
    if (by) LOG_INFO("[coop] %s used a %s: the party's trip home", steam::persona(by).c_str(), homeward_name(kind));
    // The trip takes the travel slot now: a guest's travel asked for in the same tick (the messages are read
    // before host_tick) would warp us a second time. A guest's travel waiting for our menu comes along to ours.
    g_homeward_bumped = 0;
    if (g_travel_bonfire >= 0) {
        LOG_INFO("[coop] The %s goes instead of %s's travel to bonfire %d", homeward_name(kind),
                 steam::persona(g_travel_from).c_str(), g_travel_bonfire);
        g_homeward_bumped = g_travel_from;
        g_travel_bonfire = -1;
    }
    g_homeward_at = now();
    g_homeward_kind = kind;
    g_homeward_by = by;
    g_homeward_told = 0;
    g_travel_started = now();
    return true;
}

// Guest: our Homeward ask is open. The host's game answers it at once, or starts the trip within 2 s (and gives up
// then if its own game is not ready); an ask nobody answers stays open for kTravelWait (5 s), one the host said waits
// for its menu for kTravelMenu + kTravelWait.
bool homeward_asked() {
    if (g_homeward_asked <= 0) return false;
    return now() - g_homeward_asked < (g_homeward_waits ? kTravelMenu + kTravelWait : kTravelWait);
}
}  // namespace

bool homeward_open() {
    if (hosting()) return true;
    return g_role == Role::Guest && g_step == Step::InWorld && !g_invade && g_host_homeward;
}

bool homeward(HomewardKind kind) {
    if (hosting()) return start_homeward(kind, 0);
    if (!homeward_open() || !g_host) return false;
    // One ask at a time: a use while the host's game still has ours is the same trip. Its answer (other than "waiting")
    // or the trip itself closes the ask, so a refused one can be tried again at once.
    if (homeward_asked()) {
        if (g_homeward_waits) say(fmt(kMsgTravelWaiting, shown_name(*peer(g_host))));
        return true;
    }
    g_homeward_asked = now();
    g_homeward_waits = false;
    Simple m{};
    fill_header(&m, kHomewardAsk);
    m.value = kind;
    send_to(g_host, m);
    LOG_INFO("[coop] Our %s: the host's game is asked to take everyone to its last bonfire", homeward_name(kind));
    return true;
}

uint64_t world_owner() { return game::own_world() ? steam::self() : g_host; }

bool in_session() {
    if (g_role == Role::Host) return g_step == Step::Hosting || g_step == Step::Closing;
    if (g_role == Role::Guest) {
        return g_step == Step::Hello || g_step == Step::Joining || g_step == Step::Loading || g_step == Step::InWorld;
    }
    return false;
}

bool hosting() { return g_role == Role::Host && g_step == Step::Hosting && g_lobby != 0; }

bool group_invade_open() { return hosting() && !rules::state().invader_present; }

std::vector<SummonSign> summon_signs() {
    std::vector<SummonSign> out;
    if (!coop_in_world() && !invader_in_world()) return out;
    for (const auto& [owner, sign] : g_signs) {
        const PeerInfo* p = nullptr;
        for (const auto& q : g_peers) p = q.id == owner ? &q : p;
        if (!p || p->invader) continue;  // not one of our co-op players (any more)
        SummonSign o;
        o.owner = owner;
        o.name = shown_name(*p);
        o.map = sign.map;
        std::copy(std::begin(sign.pos), std::end(sign.pos), o.pos);
        o.angle = sign.angle;
        o.floor_map = sign.floor_map;
        o.floor_index = sign.floor_index;
        out.push_back(o);
    }
    return out;
}

void set_knell_sign(uint64_t owner) {
    if (owner == g_knell_sign) return;
    g_knell_sign = owner;
    g_sign_fx_now = true;  // sign_fx_tick redraws it (and the one before) on the next frame
}

const char* sign_refusal() {
    if (!coop_in_world() || !g_lobby) return "Only in a co-operative session";
    if (!game::player() || game::loading()) return "Not while loading";
    if (world::local_dead()) return "Not while fallen";
    if (world::boss_fight()) return "Not in a boss fight";
    if (rules::cutscene_playing() || rules::cutscene_loading()) return "Not during a cutscene";
    return nullptr;
}

const char* place_summon_sign() {
    if (const char* why = sign_refusal()) return why;
    game::Vec3 at{};
    float angle = 0;
    if (!game::position(&at, &angle) || !std::isfinite(at.x) || !std::isfinite(at.y) || !std::isfinite(at.z)) {
        return "Not here";
    }
    const int world = rules::world_map();
    const int map = static_cast<int>(static_cast<uint32_t>(world != -1 ? world : game::map_id()) & 0xFFFF0000u);
    const bool moved = g_my_sign.map != -1;
    g_my_sign.serial = static_cast<uint32_t>(GetTickCount64() & 0xFFFFFFFF) | 1;
    g_my_sign.map = map;
    g_my_sign.pos[0] = at.x;
    g_my_sign.pos[1] = at.y;
    g_my_sign.pos[2] = at.z;
    g_my_sign.angle = angle;
    // The floor we stand on, for the others' view of the sign (SignFloorMsg).
    uintptr_t hit = 0;
    g_my_sign.floor_map = -1;
    g_my_sign.floor_index = -1;
    if (game::player() && read_ptr(game::player() + kChrFloor, &hit) && hit) {
        rules::floor_id(hit, &g_my_sign.floor_map, &g_my_sign.floor_index);
    }
    send_sign();
    LOG_INFO("[coop] Our summon sign %s (%.1f, %.1f, %.1f) in map %08X (on collision %d of map %08X)",
             moved ? "moved to" : "placed at", at.x, at.y, at.z, static_cast<uint32_t>(map), g_my_sign.floor_index,
             static_cast<uint32_t>(g_my_sign.floor_map));
    return nullptr;
}

KnellMary knell_bloody_mary(bool sign) {
    const char* what = sign ? "rang the Death Knell to a summon sign" : "rang the Death Knell";
    if (g_role == Role::Host) return bloody_add("we", what, true) ? KnellMary::Added : KnellMary::None;
    if (g_role == Role::Guest && !g_invade && g_host) {
        KnellPriceMsg m{};
        fill_header(&m, kKnellPrice);
        m.sign = sign ? 1 : 0;
        send_to(g_host, m);
        g_knell_mary_at = now();
        g_knell_mary_from = g_host_bloody;
        LOG_INFO("[coop] Death Knell: the host's game is told of our price (a Bloody Mary for the session)");
        return KnellMary::Asked;
    }
    return KnellMary::None;
}

int near_count(uint32_t handle) {
    if (handle > 0xFFFF || g_near.empty()) return 0;
    const uint16_t h = static_cast<uint16_t>(handle);
    const double t = now();
    int n = 0;
    for (const auto& [id, l] : g_near) {
        if (t - l.heard > kNearLapse) continue;
        bool coop = false;
        for (const auto& p : g_peers) {
            if (p.id == id) coop = !p.invader && t - p.last_seen <= 10.0;
        }
        if (coop && std::binary_search(l.handles.begin(), l.handles.end(), h)) ++n;
    }
    return n;
}

int knell_bloody_mary_answer() {
    if (g_knell_mary_at <= 0) return -1;
    if (g_host_bloody > g_knell_mary_from) {
        g_knell_mary_at = 0;
        return 1;
    }
    if (now() - g_knell_mary_at < kKnellMaryWait && g_role == Role::Guest) return 0;
    g_knell_mary_at = 0;
    return -1;
}

bool trip_slot_busy() { return now() - g_travel_started < kTravelGap || g_homeward_at > 0 || homeward_asked(); }

// A guest or an invader takes the host's rate once it stands in the host's world: during the join its game sends the
// game's own six a second, as every older build did (the joins that fell through in the 2026-10-25 test were all at
// thirty; see retry_join).
int net_rate() {
    if (g_role == Role::Host) return g_cfg.net_rate;
    if (g_role == Role::Guest && g_step == Step::InWorld && g_host_net_rate > 0) return g_host_net_rate;
    return netrate::kVanilla;
}

bool seal_boss_fogs() {
    if (g_role == Role::Host) return g_cfg.seal_boss_fogs;
    return g_role == Role::Guest && g_host_seal_fogs;
}

bool guest() { return g_role == Role::Guest; }

bool host_ptde() { return g_role == Role::Guest && g_host != 0 && game_of_peer(g_host) != kGameRemastered; }
bool coop_guest_in_world() {
    return g_role == Role::Guest && g_step == Step::InWorld && !g_invade && !game::own_world();
}
bool active() { return g_role != Role::None; }
bool idle() { return g_role == Role::None; }
bool invader() { return g_role == Role::Guest && g_invade; }

void knell_watching(uint64_t target) {
    if (!g_invade || g_step != Step::InWorld || !g_host || !target) return;
    static std::map<uint64_t, double> sent;
    const auto it = sent.find(target);
    if (it != sent.end() && now() - it->second < kKnellSpyEvery) return;
    sent[target] = now();
    KnellSpyMsg m{};
    fill_header(&m, kKnellSpy);
    m.target = target;
    m.watcher = steam::self();
    send_to(g_host, m);
    LOG_INFO("[coop] Death Knell: watching %s, who is told", steam::persona(target).c_str());
}
const std::vector<PeerInfo>& peers() { return g_peers; }

int remote_player_down(uintptr_t chr, std::string* name) {
    const PeerInfo* p = chr && g_role != Role::None ? peer_by_chr(chr) : nullptr;
    if (!p) return -1;
    if (name) *name = p->name;
    return p->dead ? 1 : 0;
}

bool host_number(int number) {
    if (g_role == Role::None || !g_host) return true;
    constexpr uintptr_t kChrPgd = 0x578;    // PlayerIns -> its PlayerGameData (a remote player's record)
    constexpr uintptr_t kPgdNumber = 0x10;  // the player number (party.cpp)
    bool other = false;
    for (const auto& [chr, id] : g_chr_peer) {
        uintptr_t pgd = 0;
        uint32_t n = 0;
        if (!read_ptr(chr + kChrPgd, &pgd) || !pgd || !read32(pgd + kPgdNumber, &n)) continue;
        if (static_cast<int>(n) != number) continue;
        if (id == g_host) return true;
        other = true;
    }
    return !other && number == 1;
}

void remember_rest_point() {
    if (!game::in_game() || !game::own_world()) return;
    RestPoint r;
    if (!game::position(&r.pos, &r.angle)) return;
    r.map = game::map_id();
    r.bonfire = game::last_bonfire();
    r.valid = r.map != -1;
    g_rest = r;
}

void note_guest_respawn(int bonfire) {
    if (g_role != Role::Guest || g_invade || bonfire < 0) return;
    g_guest_bonfire = bonfire;
    if (const uintptr_t gm = game::game_man()) *ptr<int>(gm + game::kGmLastBonfire) = bonfire;
}

void note_guest_rest(int object_id) {
    if (g_role != Role::Guest || g_invade) return;
    // Only a rest in the host's world: a rest at home while the join loads is our own world's (2026-11-01: a guest who
    // sat down at the Undead Asylum's bonfire as the join went through had that bonfire as their respawn in the
    // host's world, and their next death took them to the host's Asylum).
    if (g_step != Step::InWorld || game::own_world()) {
        LOG_INFO("[coop] Rest at object %d outside the host's world (our own, while joining): the respawn there is "
                 "unchanged", object_id);
        return;
    }
    if (object_id <= 100000 || object_id >= 30000000) {
        LOG_INFO("[coop] Rest object %d is not a bonfire; respawn unchanged", object_id);
        return;
    }
    note_guest_respawn(object_id + 1000);
    LOG_INFO("[coop] Guest respawn bonfire is now %d (rested at object %d)", object_id + 1000, object_id);
}

int guest_respawn_bonfire() { return (g_role == Role::Guest && !g_invade) ? g_guest_bonfire : -1; }

void invader_leaving() {
    // Not the leaves of the join itself: the join's load into the host's world must keep its invasion point.
    if (g_invade && (g_step == Step::InWorld || g_step == Step::GoingHome)) arm_home_stand("the game's own way home");
}

const PeerInfo* host_peer() {
    for (const auto& p : g_peers) {
        if (p.id == g_host) return &p;
    }
    return nullptr;
}

bool team_respawn_wait() {
    if (g_role == Role::None || g_invade || !g_lobby) return false;
    const PeerInfo* mate = resetting_mate(kResetWaiting);
    if (mate && (g_role == Role::Host || g_step == Step::InWorld)) {
        respawn_signal(kRespawnWaiting);
        g_respawn_waiting = true;
        g_reset_hold = true;
        g_respawn_since = now();
        LOG_INFO("[coop] %s's world reloads after the lost boss fight: our respawn waits for it, so that every game "
                 "reloads at once", utf8(shown_name(*mate)).c_str());
        say(kMsgTeamRespawn);
        return true;
    }
    if (!team_wiped()) return false;
    if (g_role == Role::Guest) {
        if (g_step != Step::InWorld) return false;
        const PeerInfo* host = host_peer();
        if (!host || !host->team_respawn) return false;  // a host from before 1.1.0 would never answer
        if (host->respawn == kRespawnWent) {
            LOG_INFO("[coop] Team wipe: the host's game already reloads; ours follows at once");
            return false;
        }
        respawn_signal(kRespawnWaiting);
        LOG_INFO("[coop] Team wipe: our respawn waits for the host's, so that every game reloads at once");
    } else {
        int fallen = 0;
        std::vector<const PeerInfo*> not_ready;
        respawn_guests(&fallen, &not_ready);
        if (!fallen) return false;  // nobody to wait for: guests from before 1.1.0, or their warps already went
        if (not_ready.empty()) {
            LOG_INFO("[coop] Team wipe: every player's respawn already waits; every game reloads now");
            return false;
        }
        respawn_signal(kRespawnWaiting);
        LOG_INFO("[coop] Team wipe: our respawn waits for %u player(s), so that every game reloads at once",
                 static_cast<unsigned>(not_ready.size()));
    }
    g_respawn_waiting = true;
    g_respawn_since = now();
    say(kMsgTeamRespawn);
    return true;
}

bool team_respawn_go() {
    if (!g_respawn_waiting) return true;
    const double waited = now() - g_respawn_since;
    if (g_reset_hold) {
        const char* why = nullptr;
        if (g_role == Role::None || !g_lobby) {
            why = "the session ended";
        } else if (!resetting_mate(kResetWaiting)) {
            why = "no teammate's reload is pending any more";
        }
        if (!why) return false;
        g_respawn_waiting = false;
        g_reset_hold = false;
        LOG_INFO("[coop] Lost boss fight: our world reloads after %.1f s (%s)", waited, why);
        return true;
    }
    std::string why;
    if (g_role == Role::None || !g_lobby) {
        why = "the session ended";
    } else if (g_role == Role::Host) {
        int fallen = 0;
        std::vector<const PeerInfo*> not_ready;
        respawn_guests(&fallen, &not_ready);
        if (not_ready.empty()) {
            why = "every player's respawn waits";
        } else if (waited >= kHostWait) {
            why = "no word from";
            for (const PeerInfo* p : not_ready) why += " " + utf8(shown_name(*p));
        }
    } else {
        // Only the host's warp lets ours go (another guest up again says nothing about it): its "went", or the host
        // standing again since our wait began, which it cannot do before its warp has gone.
        const PeerInfo* host = host_peer();
        if (!host) {
            why = "the host is gone";
        } else if (host->respawn == kRespawnWent || g_host_went_at >= g_respawn_since) {
            why = "the host's game reloads";
        } else if (!host->dead && host->alive_since >= g_respawn_since) {
            why = "the host is up again (its warp went)";
        } else if (waited >= kGuestWait) {
            why = "no word from the host";
        } else if (now() - g_respawn_told >= 1.0) {
            respawn_signal(kRespawnWaiting);  // again, in case it was missed
        }
    }
    if (why.empty()) return false;
    g_respawn_waiting = false;
    LOG_INFO("[coop] Team wipe: our world reloads after %.1f s (%s)", waited, why.c_str());
    return true;
}

void report_reset_phase() {
    if (g_role == Role::None || !g_lobby || g_invade) return;
    ResetPhase m{};
    fill_header(&m, kResetPhase);
    m.rest = g_rest_id;
    m.phase = g_reset;
    broadcast(m);
}

void set_reset_phase(uint8_t phase) {
    if (g_reset == phase) return;
    g_reset = phase;
    report_reset_phase();  // at once: the others' reloads or warps may be waiting on it
}

bool resets_ready() {
    const std::vector<party::Remote> members = party::remotes();
    for (const auto& p : g_peers) {
        if (coop_member(p, members) && !p.dead && p.reset == kResetWaiting) return false;
    }
    return true;
}

std::string reset_phase_missing() {
    const std::vector<party::Remote> members = party::remotes();
    for (const auto& p : g_peers) {
        if (coop_member(p, members) && p.team_respawn && p.reset_rest != g_rest_id) return utf8(shown_name(p));
    }
    return {};
}

bool invader_team_fell() { return invaders_all_fell(); }

bool wipe_reload(double fell_at) {
    const std::vector<party::Remote> members = party::remotes();
    int n = 0;
    for (const auto& p : g_peers) {
        if (!coop_member(p, members)) continue;
        ++n;
        if (p.dead && p.respawn == kRespawnWent) {
            if (p.went_kept) return false;  // their reload kept the world: ours keeps it too
            continue;                       // their reload started it over: part of the wipe
        }
        if (p.dead) continue;  // down, not gone yet
        if (p.went_over_at > 0 && p.went_over_at >= fell_at) continue;  // up again from the wipe's reload
        return false;  // standing
    }
    return n > 0;
}

bool others_wait_on_reset() {
    const std::vector<party::Remote> members = party::remotes();
    for (const auto& p : g_peers) {
        if (!coop_member(p, members)) continue;
        if (p.dead ? p.team_respawn && p.respawn == kRespawnWaiting : p.reset == kResetReady) return true;
    }
    return false;
}

// A lost boss fight's reload is pending: ours, or a living co-op teammate's.
bool reload_hold() {
    if (g_role == Role::None || g_invade) return false;
    if (world::reset_pending()) return true;
    const std::vector<party::Remote> members = party::remotes();
    for (const auto& p : g_peers) {
        if (coop_member(p, members) && !p.dead && (p.reset == kResetWaiting || p.reset == kResetReady)) return true;
    }
    return false;
}

bool darksign_held() { return reload_hold(); }

int bone_hold() {
    if (g_role == Role::None || g_invade) return kHoldNone;
    const auto& st = rules::state();
    if (st.invader_present) return kHoldInvader;
    if (reload_hold()) return kHoldReload;
    // In a boss fight (ours, or a standing teammate's anywhere) the bone takes everyone out of it, a teammate who
    // fell in it too: their held death goes ahead once the fight is gone, and they follow once back on their feet.
    if (world::boss_fight() || st.teammate_boss_fight) return kHoldNone;
    const std::vector<party::Remote> members = party::remotes();
    for (const auto& p : g_peers) {
        if (coop_member(p, members) && p.dead) return kHoldMateDown;
    }
    return kHoldNone;
}

int travel_hold() {
    if (g_role == Role::None || g_invade) return kHoldNone;
    const auto& st = rules::state();
    if (world::boss_fight() || st.teammate_boss_fight) return kHoldBossFight;
    if (st.invader_present) return kHoldInvader;
    if (world::reset_pending()) return kHoldReload;
    const std::vector<party::Remote> members = party::remotes();
    int hold = kHoldNone;
    for (const auto& p : g_peers) {
        if (!coop_member(p, members)) continue;
        if (!p.dead && (p.reset == kResetWaiting || p.reset == kResetReady)) return kHoldReload;
        if (p.dead) hold = kHoldMateDown;
    }
    return hold;
}

const wchar_t* travel_hold_text(int hold) {
    switch (hold) {
        case kHoldBossFight: return L"No travel while a boss fight is on";
        case kHoldInvader: return L"No travel while an invader is in the world";
        case kHoldReload: return L"No travel while the world starts over after a lost boss fight";
        default: return L"No travel while a teammate is down";
    }
}

bool fallen_at_respawn() {
    const std::vector<party::Remote> members = party::remotes();
    for (const auto& p : g_peers) {
        if (coop_member(p, members) && p.team_respawn && p.dead && p.respawn == kRespawnNone) return false;
    }
    return true;
}

void note_respawn_went(bool kept) {
    if (g_role == Role::None || g_invade || !g_lobby || g_respawn == kRespawnWent) return;
    if (g_role == Role::Guest && g_step != Step::InWorld) return;
    // A reload that starts the world over (a team wipe; the host alone) sends every NPC phantom home, before the
    // load, the game's own way: every other game gets packet 49, and our emptied list goes out at once (we send
    // none while loading; one the others still held would bring the phantoms back there, also onto a fresh copy
    // after their own reload). Any other death's reload keeps them summoned.
    if (g_role == Role::Host && !kept) {
        summons::dismiss_all("Team wipe");
        publish_npc_list(true);
    }
    g_respawn_kept = kept;
    respawn_signal(kRespawnWent);
}

// PTDE: FrpgMenuDlgFloatingPCGauge::update (0xFA8C90, vtable 0x011CAFEC) reads the companion's name from the menu
// slot and sets it on both name widgets (0xFA8BAB and 0xFA8BDF call 0x789050); those two calls were retargeted to
// nameplate_for. The name itself is 16 wide characters; the longer line lives in our buffers.
// Remastered (2026-12-02): the gauge (vtable 0x13C8928) updates its bar in 0x6F5D80 (PTDE 0xFA89C0), called from its
// update 0x6F5B10 (vtable slot 16, PTDE 0xFA8C90). Its slot's record is [0x1C88D98] + 0x908 + 0x28 * slot (0x71C780;
// PTDE MenuMan+0x8F4 + 0x20 * slot), seven of them, filled by 0x670010 (PTDE 0x1012C30) from party entry `slot`: +0x10
// the name, +0x20 the remote dark spirit's flag (PTDE +0x1C). The name goes to the gauge's two text widgets (+0x220,
// +0x228) by 0xEDBD90 at 0x6F6089 and 0x6F60BE (PTDE 0x789050 at 0xFA8BAB / 0xFA8BDF), with rdx the text and rsi the
// record: mid-hooks there hand nameplate_for both.
constexpr uintptr_t kBarMenuVar = 0x1C88D98;  // PTDE MenuMan
constexpr uintptr_t kBarRecords = 0x908;      // PTDE 0x8F4
constexpr uintptr_t kBarRecordSize = 0x28;    // PTDE 0x20
constexpr uintptr_t kBarRecordCount = 7;
constexpr uintptr_t kBarRecDark = 0x20;       // PTDE 0x1C
constexpr uintptr_t kNameSetA = 0x6F6089;     // PTDE 0x00FA8BAB
constexpr uintptr_t kNameSetB = 0x6F60BE;     // PTDE 0x00FA8BDF
// Three buffers per companion. One update sets two widgets, and a setter that keeps the pointer must see a
// different buffer on the next update or the soul level and ping stay at whatever the first frame copied.
wchar_t g_nameplate[kMaxSessionPlayers][3][96] = {};
int g_nameplate_n[kMaxSessionPlayers] = {};

bool read_shown_name(const wchar_t* at, wchar_t* out, int cap) {
    if (!at || cap < 2) return false;
    const uintptr_t base = reinterpret_cast<uintptr_t>(at);
    for (int i = 0; i < cap - 1; ++i) {
        uint16_t word = 0;
        if (!read(base + static_cast<uintptr_t>(i) * 2, &word)) return false;
        out[i] = static_cast<wchar_t>(word & 0xFFFF);
        if (!out[i]) return i > 0;
    }
    out[cap - 1] = 0;
    return true;
}

bool utf8_is(const wchar_t* shown, const std::string& utf8) {
    if (utf8.empty() || utf8.size() > 48) return false;
    wchar_t buf[49];
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, buf, 49);
    return n > 1 && wcscmp(shown, buf) == 0;
}

// The slot of a floating bar's record: players.cpp's (its own array with more bars), else the game's array's.
int bar_slot_of(uintptr_t rec) {
    const int slot = players::bar_slot(rec);
    if (slot >= 0) return slot;
    uintptr_t menu = 0;
    if (!read_ptr(va(kBarMenuVar), &menu) || !menu || rec < menu + kBarRecords) return -1;
    const uintptr_t d = rec - (menu + kBarRecords);
    return d % kBarRecordSize == 0 && d / kBarRecordSize < kBarRecordCount ? static_cast<int>(d / kBarRecordSize) : -1;
}

// The character of a floating bar's slot record (MenuMan+0x8F4 + 0x20 * slot, or players.cpp's own array with more
// bars; filled by 0x1012C30 from PartyMemberInfo entry `slot`, or from players::bar_list), or 0.
uintptr_t chr_of_bar(uintptr_t rec) {
    uintptr_t gm = game::game_man(), party = 0;
    uint32_t handle = 0xFFFFFFFF;
    const int slot = bar_slot_of(rec);
    if (slot < 0) return 0;
    // With more players the bars are fed from every other player's character (players.cpp), not party entry `slot`.
    if (players::bars_fed()) return players::bar_chr(slot);
    if (slot >= partylist::entries() || !gm || !read_ptr(gm + game::kGmParty, &party) || party < 0x10000 ||
        !read32(party + kPartyEntries + slot * 0x14, &handle)) {
        return 0;
    }
    return rules::chr_of_handle(handle);
}

// The smoothing our game draws a character with (netrate, DynamicSmoothing), -1 none: its network manipulator.
int chr_smoothing(uintptr_t chr) {
    uintptr_t manip = 0;
    return chr && read_ptr(chr + kChrManipulator, &manip) ? netrate::smoothing_ms(manip) : -1;
}

// The round trip shown for player `p`: our own to them, when one came in the last 3 s; else (a player whose answers do
// not come) a guest's own to its host, or the one `p` reports, theirs to their host.
int shown_ping(const PeerInfo& p) {
    if (p.rtt_ms > 0 && now() - p.rtt_at < 3.0) return p.rtt_ms;
    if (g_role == Role::Guest && p.id == g_host) return g_ping_ms;
    return p.ping_ms;
}

// The text for player `p`'s floating bar; `mine` picks its buffers, `chr` is their character here (0 unknown).
const wchar_t* plate_text(const PeerInfo& p, int mine, uintptr_t chr) {
    const int mode = g_cfg.overhead_display;
    const std::wstring shown_as = shown_name(p).substr(0, 16);
    const wchar_t* who = shown_as.c_str();
    const int ping = shown_ping(p);
    wchar_t ms[16] = L"--ms";
    if (ping > 0) swprintf_s(ms, L"%dms", ping);
    const int side = g_nameplate_n[mine] % 3;
    g_nameplate_n[mine] = side + 1;
    wchar_t* out = g_nameplate[mine][side];
    constexpr size_t kCap = sizeof(g_nameplate[0][0]) / sizeof(wchar_t);
    switch (mode) {
        case 0: swprintf_s(out, kCap, L"%ls", who); break;
        case 1: swprintf_s(out, kCap, L"(%ls, %ls)", who, ms); break;
        case 2: swprintf_s(out, kCap, L"(%ls, SL: %d)", who, p.soul_level); break;
        case 3: swprintf_s(out, kCap, L"(%ls, deaths: %d)", who, p.deaths); break;
        case 4: swprintf_s(out, kCap, L"(%ls, SL: %d, %ls)", who, p.soul_level, ms); break;
        default: {
            // The smoothing ("lerp", as the shooters' net graphs call their interpolation delay).
            const int lerp = chr_smoothing(chr);
            if (lerp >= 0) {
                swprintf_s(out, kCap, L"(%ls, SL: %d, %ls, lerp %dms)", who, p.soul_level, ms, lerp);
            } else {
                swprintf_s(out, kCap, L"(%ls, SL: %d, %ls)", who, p.soul_level, ms);
            }
            break;
        }
    }
    return out;
}

// The bar's current name, or null when this bar is not a companion we know. The game writes the player's Steam
// name there (its member record, member[n] in the "Character names" log line); the bar shows the character's name.
// A record can hold no name: an invader saw a 1.2.0 guest's bar in the Kiln of the First Flame with no name, soul
// level or ping (a Steam name of 22 characters, member[1]='', 2026-10-29). A bar whose name names no one is known by
// its slot (`rec`, the caller's ebp): the slot's character, matched to its player as the world rules match them.
const wchar_t* nameplate_for(const wchar_t* shown, uintptr_t rec) {
    if (g_role == Role::None) return nullptr;
    // Which of the HUD's bars draw (for sessions of more than four: players.cpp feeds them all), each the first time.
    static bool drawn[players::kMaxBars] = {};
    static int drawn_count = 0;
    const int bar = bar_slot_of(rec);
    if (bar >= 0 && bar < players::kMaxBars && !drawn[bar]) {
        drawn[bar] = true;
        ++drawn_count;
        LOG_INFO("[coop] Floating health bar %d draws (%d bars seen so far)", bar, drawn_count);
    }
    wchar_t name[24] = {};
    const bool named = read_shown_name(shown, name, 24) && wcslen(name) <= 16;
    auto member_is = [&](uint64_t id) {
        for (const auto& [member_name, who] : g_member_names) {
            if (who == id && member_name == name) return true;
        }
        return false;
    };
    auto by_name = [&](const PeerInfo& p) {
        return named && (utf8_is(name, p.name) || (!p.char_name.empty() && wcscmp(name, p.char_name.c_str()) == 0) ||
                         member_is(p.id));
    };
    // The players heard from lately, in order: the index picks the buffers.
    const PeerInfo* live[kMaxSessionPlayers] = {};
    int n = 0;
    for (const auto& p : g_peers) {
        if (n >= kMaxSessionPlayers) break;
        if (now() - p.last_seen <= 10.0) live[n++] = &p;
    }
    const uintptr_t bar_chr = chr_of_bar(rec);
    for (int i = 0; i < n; ++i) {
        if (by_name(*live[i])) return plate_text(*live[i], i, bar_chr);
    }
    const auto it = g_chr_peer.find(bar_chr);
    if (it == g_chr_peer.end()) return nullptr;
    for (int i = 0; i < n; ++i) {
        if (live[i]->id == it->second) return plate_text(*live[i], i, bar_chr);
    }
    return nullptr;
}

// rdx is the name's text, rsi the bar's slot record (PTDE: the one stack argument, and ebp).
void hk_floating_name(Regs& r) {
    const wchar_t* text = nameplate_for(reinterpret_cast<const wchar_t*>(r.rdx), r.rsi);
    if (text) r.rdx = reinterpret_cast<uintptr_t>(text);
}

bool install_nameplate() {
    // call 0xEDBD90 (the text widget's set), at each of the two
    static const uint8_t kA[5] = {0xE8, 0x02, 0x5D, 0x7E, 0x00};
    static const uint8_t kB[5] = {0xE8, 0xCD, 0x5C, 0x7E, 0x00};
    const bool a = mid_hook(kNameSetA, kA, sizeof(kA), &hk_floating_name);
    const bool b = mid_hook(kNameSetB, kB, sizeof(kB), &hk_floating_name);
    if (!a || !b) return false;
    LOG_INFO("[coop] Companion names on the floating health bar can show more (OverheadPlayerDisplay)");
    return true;
}

// The floating health bars of the other players (0xFA89C0, one widget per slot, data at MenuMan+0x8F4 + 0x20 *
// slot, filled by 0x1012C30) are hidden while our own character is a dark spirit (chr type 2, or 0xC): vanilla
// invaders see no bars at all. The host and its guests see each other's, so an invader now sees theirs too: the
// test at 0xFA8A11 skips the hide while we invade. A remote dark spirit's bar stays hidden (the slot's own flag at
// +0x1C), as in vanilla.
// Remastered: the test is 0x6F5E28 (`cmp eax, 2 ; jz` on our chr type, then the same for 0xC; the hide at 0x6F5E3A).
constexpr uintptr_t kBarTypeTest = 0x6F5E28;  // PTDE 0x00FA8A11
constexpr uintptr_t kBarTypeHide = 0x6F5E3A;  // PTDE 0x00FA8A1E: xor r15b, r15b (no bars)
constexpr uintptr_t kBarTypeNext = 0x6F5E3D;  // PTDE 0x00FA8A24: the next test (chr type 0xD)

// An invader's floating bar (with its name, soul level and ping): vanilla hides it from the host and the guests (the
// slot's +0x1C, set for a remote dark spirit, tested at 0xFA89E8). Everyone sees everyone's bar now, invaders
// included. A player under Chameleon has none on anyone's screen: their own report (InfoMore4.disguised) or the
// effect on their character here says so. Slot i is the party's entry i (0x1012C30 fills it from PartyMemberInfo).
// Remastered: the slot test is 0x6F5DE0 (`cmp [rax+20h], bl ; jz`, rax the record, bl 0).
constexpr uintptr_t kBarDarkTest = 0x6F5DE0;  // PTDE 0x00FA89E8
constexpr uintptr_t kBarDarkOn = 0x6F5DED;    // PTDE 0x00FA8A00: the bar goes on to the game's other tests
constexpr uintptr_t kBarDarkOff = 0x6F5DE5;   // PTDE 0x00FA8AC0: no bar

// 0 the game's own answer, 1 shown, 2 hidden.
int bar_answer(uintptr_t rec) {
    // During a load a bar's character may already be freed (its effect list read faulted, 2026-10-31).
    if (g_role == Role::None || game::loading()) return 0;
    const uintptr_t chr = chr_of_bar(rec);
    if (!chr) return 0;
    const auto it = g_chr_peer.find(chr);
    if (it != g_chr_peer.end()) {
        for (const auto& p : g_peers) {
            if (p.id == it->second && p.disguised) return 2;
        }
    }
    // A character just made holds anything where its effect list goes until its first updates: each frame's look
    // into it faulted (first-chance, handled) hundreds of times as players came back after a load (2026-11-01, every
    // game, XINPUT1_3+0x1F36D from find_effect). Its effects are read from its second second on.
    // (No bars are asked for during a load: a gap in the calls starts the list over, as a load frees every character.)
    static std::map<uintptr_t, double> first_seen;
    static double last_call = 0;
    if (now() - last_call > 0.5 || first_seen.size() > 64) first_seen.clear();
    last_call = now();
    const auto seen = first_seen.emplace(chr, now()).first;
    if (now() - seen->second < 1.0) return 0;
    if (world::has_effect(chr, kChameleonEffect)) return 2;
    uint8_t dark = 0;
    return read8(rec + kBarRecDark, &dark) && dark ? 1 : 0;
}

void hk_bar_dark(Regs& r) {
    const int answer = bar_answer(r.rax);
    uint8_t dark = 0;
    const bool off = answer == 2 || (answer == 0 && read8(r.rax + kBarRecDark, &dark) && dark);
    jump_rva(r, off ? kBarDarkOff : kBarDarkOn);
}

// eax is our own character's type (the game asks again for 0xC; the answer is the same).
void hk_bar_type(Regs& r) {
    const uint32_t type = static_cast<uint32_t>(r.rax);
    const bool dark = type == 2 || type == 0xC;
    jump_rva(r, dark && !g_invader_bars ? kBarTypeHide : kBarTypeNext);
}

bool install_save_world() {
    if (!redirect_call(kSaveWorldCall, kSaveWorld, reinterpret_cast<const void*>(&hk_save_world), &g_save_world)) {
        return false;
    }
    LOG_INFO("[coop] A save made in the host's world keeps our own last bonfire");
    return true;
}

bool install_invader_bars() {
    static const uint8_t kDark[5] = {0x38, 0x58, 0x20, 0x74, 0x08};  // cmp [rax+20h], bl ; jz +8
    if (mid_hook(kBarDarkTest, kDark, sizeof(kDark), &hk_bar_dark)) {
        LOG_INFO("[coop] The host and guests see invaders' health bars; Chameleon hides anyone's");
    } else {
        LOG_ERROR("[coop] Invaders' health bars stay hidden from the host and guests (code does not match this build: "
                  "%s)", last_error());
    }
    static const uint8_t kType[5] = {0x83, 0xF8, 0x02, 0x74, 0x0D};  // cmp eax, 2 ; jz +0Dh
    if (!mid_hook(kBarTypeTest, kType, sizeof(kType), &hk_bar_type)) return false;
    LOG_INFO("[coop] Invaders see the host's and guests' health bars");
    return true;
}

std::vector<std::wstring> panel_lines(int mode) {
    std::vector<std::wstring> out;
    if (g_role == Role::None) return out;
    std::wstring head;
    if (g_role == Role::Host) {
        head = g_step == Step::Hosting   ? L"Prepare to Co-op: hosting"
               : g_step == Step::Closing ? L"Prepare to Co-op: closing..."
                                         : L"Prepare to Co-op: creating session...";
    } else if (g_step == Step::InWorld) {
        std::wstring host_name = text::widen(steam::persona(g_host));
        for (const auto& p : g_peers) host_name = p.id == g_host ? shown_name(p) : host_name;
        head = (g_invade ? L"Invading " : L"In ") + host_name + L"'s world";
    } else if (g_step == Step::GoingHome) {
        head = L"Returning home...";
    } else {
        head = g_invade ? L"Prepare to Co-op: invading..." : L"Prepare to Co-op: joining...";
    }
    if (world::in_limbo()) head += L"  (limbo)";
    if (spectate::holding()) head += L"  (spectating)";
    out.push_back(head);
    const auto& st = rules::state();
    if (st.active && (st.world_rules || st.infection || st.taunt)) {
        std::wstring rules_line = L"  ";
        if (st.world_rules == 1) rules_line += L"Allies hostile  ";
        if (st.world_rules == 2) rules_line += L"Allies in teams  ";
        if (st.world_rules == 3) rules_line += L"Free for all  ";
        if (st.infection) rules_line += L"Cursed world  ";
        if (st.taunt) rules_line += L"Invaders taunted";
        out.push_back(rules_line);
    }
    auto detail = [mode](int sl, int deaths, int ping) {
        wchar_t b[96] = L"";
        const std::wstring p = ping < 0 ? L"--" : std::to_wstring(ping);
        switch (mode) {
            case 1: swprintf_s(b, L"  %ls ms", p.c_str()); break;
            case 2: swprintf_s(b, L"  SL %d", sl); break;
            case 3: swprintf_s(b, L"  deaths %d", deaths); break;
            case 4: swprintf_s(b, L"  SL %d  %ls ms", sl, p.c_str()); break;
            default: break;
        }
        return std::wstring(b);
    };
    out.push_back(L"You" + detail(game::soul_level(), game::death_count(), g_role == Role::Host ? 0 : g_ping_ms));
    for (const auto& p : g_peers) {
        if (now() - p.last_seen > 10.0) continue;
        std::wstring line = shown_name(p);
        if (p.invader) line += L" (invader)";
        if (p.dead) line += L" (dead)";
        line += detail(p.soul_level, p.deaths, shown_ping(p));
        out.push_back(line);
    }
    return out;
}

}  // namespace coop::session
