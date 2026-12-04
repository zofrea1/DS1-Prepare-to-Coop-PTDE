// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#pragma once

// Prepare to Co-op's wire format: the messages on our Steam channel (steam::kChannel) and the lobby keys' values,
// shared by the PTDE build (src/coop/session.cpp) and the Remastered build (src/dsr/coop/session.cpp), so the two
// cannot drift apart. Moved out of session.cpp unchanged (2026-12-01); the comments are the history of each field.
//
// Rules for everything here: fixed-width fields only (no pointer, size_t, long or bool), packed to 1, little-endian
// (both games are x86/x64), a size check for each message. A new field goes behind the last one (a "More" struct
// behind the old one): older games read the part they know. wchar_t is 2 bytes in both builds (MSVC, Windows).
// What is game-specific inside a message (a game value with another meaning in the other game) is marked
// "cross-play:"; agent "cross" converts it in the Remastered build (D2).

#include <cstddef>
#include <cstdint>

namespace coop::protocol {

static_assert(sizeof(wchar_t) == 2, "Info.char_name is UTF-16 on the wire");

// ---------------------------------------------------------------- wire format
constexpr uint32_t kMagic = 0x31435350;  // "PSC1"
// Players of the same protocol play together (see same_version). 1.0.0 to 1.4.0 all speak 8 and play together: the
// messages are the same, 1.1.0's hello only adds its version at the end. Bump it when a release can no longer play
// with the older ones; the version notices then tell the players why they cannot connect. 1.5.0 speaks 9: its
// scaling by vicinity, the Bloody Mary and the Death Knell's price need every game of the session to have them, so
// every player updates (the user's decision, 2026-11-06). 1.1.0 to 1.4.0 compare only the protocol (their
// kRequireSameVersion is false too): an older invader that finds only 1.5.0 worlds is told "Can't invade: these
// worlds have Prepare to Co-op 1.5.0" without knocking, an older guest is refused (kVersion) and told "Can't join",
// and the host is told who tried. 1.0.0 knocks (it finds us by "ptdesc_ver") and only says "Failed to connect".
constexpr uint32_t kProtocol = 9;
// Whether players also need the same Prepare to Co-op version, not only the same protocol. Off for now, so 1.0.0
// and 1.1.0 players meet; the version is still published and sent, for a later release to compare.
constexpr bool kRequireSameVersion = false;
// Lobby data. "ptdesc_ver" with 8 is what Prepare to Co-op 1.0.0 searches for, so every host keeps publishing it:
// after a protocol bump a 1.0.0 player still finds a newer host, is refused, and the host is told who tried. The
// protocol a host really speaks is "ptdesc_proto" and its Prepare to Co-op version "ptdesc_mod" (both from 1.1.0 on;
// a lobby without them is 1.0.0's, protocol 8). Searches do not filter by version, so a session of another version is
// reported to the player instead of being hidden.
constexpr const char* kLegacyProtocol = "8";
// Steam's room in our lobby: more than the game's four players, so that lobby members who never join (players of
// other games that use Spacewar, or knocks that fail) cannot fill it. The game's own limit is kept by host_answer.
// Above eight players the room is MaxPlayers and as many again as eight leaves spare (kLobbySpare), up to Steam's 250.
constexpr int kLobbyRoom = 16;
constexpr int kLobbySpare = 8;

enum MsgType : uint8_t {
    kHello = 1,        // guest/invader -> host: please let me in
    kWelcome = 2,      // host -> joiner: the session invitation, where to appear, the world rules
    kState = 3,        // host -> all, every second (players, world rules)
    kInfo = 4,         // everyone -> everyone, every second (player panel, light sharing)
    kBonfireWarp = 5,  // host -> guests: I warped to this bonfire, follow
    kRest = 6,         // anyone -> all: rested at a bonfire, the world resets
    kBye = 7,          // leaving the session
    kPing = 8,
    kPong = 9,
    kDead = 10,        // anyone -> all: died
    kFlags = 11,       // event flags changed in the session's world (guest -> host -> guests)
    kHomeward = 12,    // host -> guests: I used a Homeward Bone, come to my last bonfire
    kBonfireLit = 13,  // a bonfire was lit for the first time (guest -> host -> guests)
    kArrived = 14,     // guest/invader -> host -> all: arrived in the host's world
    kLeft = 15,        // host -> guests: another player left
    kGait = 16,        // everyone -> everyone: our walk/run/sprint (on change and twice a second)
    kAnim = 17,        // everyone -> everyone: a bonfire event animation of ours started or stopped
    kWorldFlags = 18,  // host -> a guest who arrived: the map flags of the host's world (rules::world_flag_snapshot)
    kCutFollow = 19,   // anyone -> all (through the host): a cutscene took me into this map, follow me there
    kDropped = 20,     // host -> a player it dropped for silence who is talking again: go home
    kTeamRespawn = 21, // a team wipe (1.1.0): where my respawn is (guest -> host, host -> guests)
    kDeadList = 22,    // 1.1.0: my world's dead characters, to a fallen teammate (host -> guest, guest -> host)
    kResetPhase = 23,  // 1.1.0, everyone -> everyone: my reload after a lost boss fight, for this rest (ResetPhase)
    kHostWorld = 24,   // 1.2.0, host -> co-op guests: what the host's world has (key items, Lordvessel, warp bonfires)
    kTravel = 25,      // 1.2.0, guest -> host: my bonfire warp, take everyone to this bonfire (TravelMsg)
    kTravelAnswer = 26,  // 1.2.0, host -> that guest: the travel waits for the host's menu, or why it cannot go
    kNpcPhantoms = 27,   // 1.3.0, host -> guests and invaders: the NPC phantoms in the host's party (summons.cpp)
    kHurtList = 28,      // 1.3.0: my world's hurt enemies, to a fallen teammate (as kDeadList; deadlist.cpp)
    kSentHome = 29,      // 1.3.0, host -> an invader: the host's Darksign sends you home (no outcome)
    kWorldGlobals = 30,  // 1.3.0, host -> a co-op guest: the host's world state below the map flags (flags 0-1999)
    kAnimDone = 31,      // 1.3.0, anyone -> all (through the host): an event's animation on a character I move ended
    kHomewardAsk = 32,   // 1.3.0, co-op guest -> host: my Homeward Bone, Darksign or Homeward miracle (Simple: its
                         // HomewardKind); the host's trip takes everyone (a host whose StateMore4 says it takes them)
    kNpcTalk = 33,       // 1.3.0, anyone -> all (through the host): an NPC says a line in my game, or stops (talk.cpp)
    kEventLead = 34,     // 1.4.0, anyone -> all (through the host): my game moves this character through an event's
                         // animation until it ends (EventLeadMsg; rules.cpp, lead_event_anim)
    kNpcSummons = 35,    // 1.4.0, co-op guest -> host: the NPC phantoms my own game summoned (NpcPhantomsMsg); the
                         // host takes each into its party as its own (the world's) once that NPC is in its world, and
                         // names them in its list (kNpcPhantoms) meanwhile
    kItemDrop = 36,      // 1.4.0, co-op player -> all (through the host): an item I dropped lies on your floor too
                         // (ItemDropMsg; itemshare.cpp), and the host's list to a guest who arrives
    kItemClaim = 37,     // 1.4.0, co-op guest -> host: I would pick up this shared drop (ItemKeyMsg)
    kItemTaken = 38,     // 1.4.0, host -> co-op guests: this shared drop is that player's (ItemTakenMsg); off the floor
    kBonfires = 39,      // 1.4.0, host -> co-op guests: our bonfires' kindling (world::BonfirePoints each), to a guest
                         // who arrived and to all whenever it changes; a guest's game takes it while in our world
    kBonfireKindle = 40, // 1.4.0, co-op guest -> host: I kindled this bonfire of your world (BonfireMsg)
    kBossSouls = 41,     // 1.4.0, co-op player -> all (through the host): my game paid a boss's souls
                         // (BossSoulsMsg), for a player whose game did not run the boss's defeat (world.cpp)
    kSign = 42,          // 1.5.0, co-op player -> all (through the host): my summon sign (SignMsg), on a change and
                         // every kSignResend; one not heard of for kSignLapse is gone
    kKnellPrice = 43,    // 1.5.0, co-op guest -> host: my Death Knell's price, a Bloody Mary for the session
    kNear = 44,          // 1.5.0, co-op player -> everyone: the enemies my game runs (VicinityScaling; a u16 count, then
                         // that many net handles), on a change and every kNearResend; one not heard again for
                         // kNearLapse counts for nothing
    // 1.6.0, group invasions (the section "group invasions" below). Older games ignore them: a group goes only with
    // players of 1.6.0 or later, and only into the world of a host of 1.6.0 or later (which keeps the invader limit).
    kGroupSearch = 45,   // a host -> its co-op guests: our search for a world the whole party can invade began or
                         // ended without one (GroupSearchMsg)
    kGroupAsk = 46,      // a group's host, in another world's lobby beside its own -> that world's host: are there places
                         // for these invaders? (GroupAskMsg)
    kGroupAnswer = 47,   // that host -> the asker: a WelcomeStatus (GroupAnswerMsg); kOk holds the places kGroupHoldFor
    kGroupGo = 48,       // the group's host -> its co-op guests: we invade that world together; home first (GroupGoMsg)
    kGroupOff = 49,      // the group's host -> the group: its own knock failed, the invasion is off; we gather again
    kGroupBack = 50,     // the group's host -> the group, home again: our world is open, this lobby (GroupBackMsg); lobby 0
                         // while the host is still out (joining, invading, on its way home): keep waiting
    kGroupHere = 51,     // a player of the group -> its host, until back in the host's world: still out, keep sending
    kGroupComing = 52,   // 1.7.0, host -> its co-op guests: a group of `value` invaders is coming in (kMsgGroupComing)
    kKnellSpy = 53,      // 1.7.0, an invader -> the host (-> that guest): my Death Knell watches you (KnellSpyMsg)
    kPraise = 54,        // 1.9.0, co-op player -> co-op players (through the host): I began Praise the Sun (PraiseMsg;
                         // jolly.cpp)
    kRevenge = 55,       // 2.8.0, co-op player -> each invader its Revenge Request names (directly): it asks to indict
                         // you, then its answer (RevengeMsg; indict.cpp)
    kCurse = 56,         // 2.8.0, a Gravelord Servant in the session used an Eye of Death: guest or invader -> host,
                         // host -> all (CurseMsg): the host's world is cursed for its CurseMinutes
    kLiftLever = 57,     // 2.8.0, invader -> all (LiftLeverMsg): it pulled a lever of a lift a co-op game calls for it
    kLoopPhase = 58,     // 2.8.0, the game that leads in a map -> all (LoopPhaseMsg): its looping objects' times
    kVagrantShow = 59,   // 2.8.0, host -> all: the vagrants out in our world (VagrantShowMsg; vagrants::shown_spots),
                         // on a change and every kVagrantShowResend; the others' games wake their copies
    kBulletAim = 60,     // 2.8.0, a player -> all: how one of their locked-on bullets left and its target
                         // (BulletAimMsg; aimsync.cpp), for their copies of it in our game
    kLizards = 61,       // 2.8.0, a co-op player -> the co-op players: the crystal lizards that escaped in the session
                         // (LizardsMsg; rules::escaped_lizards), on a change and every kLizardsResend while any
    kLizardsBack = 62,   // 2.8.0, host -> the co-op players: these escaped lizards come back now (LizardsMsg), at a
                         // rest or a respawn with no standing player within their sight (rules::lizards_free_to_return)
};
// Older games ignore message types they do not know: a 1.1.0 host never answers a travel request (the guest is
// told after kTravelWait), and a 1.1.0 guest neither gets the host's keys nor asks to travel.

// kBossFight (1.1.0): a co-op guest waits for the host's or a guest's boss fight to end (1.0.0 takes it as a refusal);
// from 1.3.0 an invader of 1.3.0 or later gets it too (older invaders get kRefused). kCooldown (1.3.0, invaders of
// 1.3.0 or later): the world was invaded lately (InvasionCooldown), WelcomeMore says for how long still.
// kEditionMix (2.9.0, to a Remastered joiner only): a PTDE game of 2.8.0 or older is in the world, and it cannot play
// beside the other edition (host_answer). An older PTDE joiner is never sent it: a co-op guest of 2.8.0 or older gets
// kVersion when a Remastered player is in the world, an invader or a blade kRefused.
// kCrossPlayOff (2.9.0): CrossPlay (D72) keeps the two editions apart in that world. Either the joiner turned it off
// (HelloMore2.cross_off) and a player of the other edition is in the world, or the joiner is of the other edition
// and a player in the world turned it off. Every joiner it can reach knows cross-play, so is 2.9.0 or later; its own
// CrossPlay setting tells it which of the two it was.
enum WelcomeStatus : uint32_t {
    kOk = 0,
    kFull = 1,
    kBusy = 2,
    kRefused = 3,
    kVersion = 4,
    kBossFight = 5,
    kCooldown = 6,
    kEditionMix = 7,
    kCrossPlayOff = 8,
};
// The first version whose invaders know kBossFight and kCooldown.
constexpr const char* kRefusalsVersion = "1.3.0";
// From 1.4.0 a co-op guest holds back its own flags until its copy of our world is ours (copy_hold_tick).
constexpr const char* kHoldsCopyVersion = "1.4.0";
// The first version that knows free for all (world rules 3): an older game takes it for no rules at all.
constexpr const char* kFreeForAllVersion = "1.4.0";

// The item manager's entry for a floor item (the object's +0x10) as ItemDropMsg carries it: PTDE's layout
// (itemshare::kEntryBytes; cross-play: the Remastered build converts its own entry to this one).
constexpr int kItemEntryBytes = 0x90;

#pragma pack(push, 1)
struct Header {
    uint32_t magic;
    uint8_t type;
};
struct Hello {
    Header h;
    uint32_t protocol;
    uint32_t invade;
    int32_t soul_level;
    char name[64];     // the sender's character name (UTF-8) from 1.1.0 on; 1.0.0 sends its Steam name
    char version[16];  // the sender's Prepare to Co-op version (from 1.1.0 on; 1.0.0's hello ends before it)
};
struct Welcome {
    Header h;
    uint32_t status;
    int32_t map;
    float pos[3];
    float angle;
    int32_t bonfire;
    uint8_t world_rules;
    uint8_t infection;
    uint8_t taunt;
    uint8_t coop_players;
    uint32_t invitation_size;
    uint8_t invitation[512];
};
// 1.3.0, behind Welcome as StateMore is behind StateMsg: an older joiner reads the Welcome part, and an older host's
// Welcome leaves wait_s 0.
struct WelcomeMore {
    Welcome w;
    uint32_t wait_s;  // kCooldown: the seconds until the world takes invaders again
};
struct StateMsg {
    Header h;
    int32_t map;
    int32_t bonfire;
    uint8_t invader_present;
    uint8_t players;       // session members (the game's count)
    uint8_t coop_players;  // host + co-op guests (enemy scaling)
    uint8_t allow_invaders;
    uint8_t world_rules;
    uint8_t infection;
    uint8_t taunt;
};
// 1.3.0, behind StateMsg as InfoMore is behind Info: an older guest reads the StateMsg part.
struct StateMore {
    StateMsg state;
    uint8_t net_rate;  // the host's NetworkTickRate: the updates a second every game of the session sends
};
// Behind StateMore the same way: a guest of an earlier 1.3.0 reads StateMore, and such a host's StateMore leaves the
// fogs open.
struct StateMore2 {
    StateMore more;
    uint8_t seal_fogs;  // the host's SealBossFogsDuringInvasions: 1 the boss fogs stay shut while an invader is here
};
// And behind StateMore2: the host's enemy and boss scaling (EnemyHealthScaling ... BossPostureScaling), which its
// guests use in its world. A host without it leaves each guest its own.
struct StateMore3 {
    StateMore2 more2;
    int16_t scaling[6];
};
// And behind StateMore3: the host takes its co-op guests' Homeward Bones, Darksign and Homeward miracle (kHomewardAsk).
struct StateMore4 {
    StateMore3 more3;
    uint8_t guest_homeward;
};
// 1.5.0, behind StateMore4: the session's Bloody Marys (0..5), the host's count. An older host leaves it 0.
struct StateMore5 {
    StateMore4 more4;
    uint8_t bloody;
};
// 1.5.0, behind StateMore5: 1 while the host's VicinityScaling is on for its session (host_vicinity): each enemy is
// scaled for the co-op players whose games run it (kNear). An older host leaves it 0: every enemy for the session.
struct StateMore6 {
    StateMore5 more5;
    uint8_t vicinity;
};
struct Info {
    Header h;
    int32_t soul_level;
    int32_t deaths;
    int32_t map;
    float pos[3];
    int32_t ping_ms;
    uint8_t invader;
    uint8_t dead;
    int32_t light;  // the player's own light (world::local_lights: 0x08 Cast Light / Sunlight Maggot, 0x10 lantern)
    char name[64];          // as in Hello: the character name from 1.1.0 on, 1.0.0's Steam name
    wchar_t char_name[17];  // character name: matches the player to their character in our world
    int32_t ceremony;       // the bonfire animation the player is looping (the sit), 0 none
};
// Added in 1.1.0 behind Info, which keeps protocol 8: an older player reads the Info part and ignores the rest,
// and an older player's shorter Info leaves these at their defaults. InfoMore2 (1.2.0) adds to it the same way: a
// 1.1.0 player reads InfoMore, and a 1.1.0 player's InfoMore leaves event_anim unknown.
struct InfoMore {
    Info info;
    uint8_t boss_fight;    // a boss gauge is shown in this player's game (the host keeps invaders out meanwhile)
    uint8_t team_respawn;  // this player's respawn after a team wipe waits for the others' (kTeamRespawn)
    uint8_t respawn;       // where that respawn is for the death this player reports (kRespawnNone ...)
    uint8_t reset;         // this player's world's reload after a lost boss fight (kResetNone ..., world.cpp)
    int32_t boss;          // the boss on this player's gauge (its entity), 0 none: its fight began in every game
                           // that holds it, also where the fight's own runs stop short (rules::note_teammate_boss)
};
struct InfoMore2 {
    InfoMore more;
    int32_t event_anim;  // the event animation the sender's own character holds (motion::held_event_anim), 0 none
};
// event_anim 2 (no animation of the game's): the sender is in a cutscene (1.5.0). Their position and map do not go
// together meanwhile: the crow's flight out of the Asylum put the player at Firelink's landing point 26 s before
// their map changed, and a Death Knell to them loaded into the Asylum there and fell through it (2026-11-04). Older
// players take it for an event animation they hold, as they should.
constexpr int32_t kReportCutscene = 2;
// event_anim 3 (none of the game's either): the sender is in a load and has no character (1.5.0). It used to report
// 0 then, and a living load (a Homeward Bone, bonfire travel, the load after the crow's flight) counted as standing
// with no event animation: 0.3 s into it the others' games took the sender for settled and made their missing
// character during the load, one that was then kept (Grok dcb9359e). Older players take it for a held event animation.
constexpr int32_t kReportLoading = 3;
// 1.3.0, behind InfoMore2 the same way.
struct InfoMore3 {
    InfoMore2 more2;
    int32_t bones;  // the Homeward Bones the sender holds (each one the host uses takes one from every player)
};
struct InfoMore4 {
    InfoMore3 more3;
    uint8_t disguised;  // Chameleon is on the sender (SpEffect 1500): the others hide their floating health bar
    uint8_t max_players;  // 1.4.0: the players the sender's game can hold (MaxPlayers, players.cpp); 0 = the game's 4
    uint8_t caps;         // 2.8.0: what the sender's game does (kCap...); older games send 0
    uint8_t vow;          // 2.8.0: the sender's covenant (covenant.h; the spare byte before, 0 from older games)
};
// InfoMore4.caps: invaders in one world are on the invader team in each other's games too, so they can harm each
// other (2.8.0, rules.cpp wanted_team). An invader's game puts another invader on it only when both games do: with
// one of them older, one game would take the other invader for an enemy and the other for an ally (2.7.1: a backstab
// began but did no damage).
constexpr uint8_t kCapInvaderFriendlyFire = 0x01;
// 1.5.0, behind InfoMore4 the same way: the floor collision the sender's game has them on, as its map and its place
// among that map's collisions (rules::floor_id; the same in every game, which loads the same map file). A game that
// spectates them across a map boundary has no floor of its own for their character there (its physics never touched
// that map's collisions, which were not loaded): with this it draws and streams the world from where they stand.
struct InfoMore5 {
    InfoMore4 more4;
    int32_t floor_map;    // -1 none
    int32_t floor_index;
};
// 2.8.0: how the sender's own character is drawn in every game (rules::kLook...): a blade of the Darkmoon blue, a
// Forest Hunter white, a Dragon Spirit and a Gravelord Servant whose Eye of Death opened its world dark; 0 the game's.
struct InfoMore6 {
    InfoMore5 more5;
    uint8_t look;
    uint8_t game;  // protocol 10: the sender's Game (D2: who of the others makes it a synthetic member); every older
                   // game sends 0, which is right for them (PTDE)
    uint8_t spare[2];
};
// 2.8.0, behind InfoMore6 the same way: the sender's attributes as its game has them now. A game holds the others'
// attributes (their PlayerGameData in GameDataMan+0xC, party::remote_record) as they came with the player's data when
// they joined or their character was last made, and the game never sends them again: a co-op player who levelled up
// at a bonfire kept their old strength and dexterity in the others' games until a reload, so a weapon they could now
// wield still fell short of its requirements there, and their hits showed small damage numbers in the others' games
// (user report 2026-11-28; the damage itself is their own game's). Each game now writes these into the sender's
// record when they differ (peer_attributes_tick).
struct InfoMore7 {
    InfoMore6 more6;
    int32_t attrs[9];  // vitality, attunement, endurance, strength, dexterity, intelligence, faith, resistance, soul level
};
struct BonfireMsg {
    Header h;
    int32_t bonfire;
};
// kVagrantShow: up to eight spot enemies (entity, the spot record's flags); count 0: none out.
struct VagrantShowMsg {
    Header h;
    uint8_t count;
    struct {
        int32_t entity;
        uint16_t flags;
    } spots[8];
};
// kLizards: the escaped crystal lizards' entity ids.
struct LizardsMsg {
    Header h;
    uint8_t count;
    int32_t entity[32];
};
// kHomeward: BonfireMsg (all that 1.2.0 reads and sends) and what the trip costs every guest (1.3.0).
struct HomewardMsg {
    Header h;
    int32_t bonfire;
    uint8_t darksign;  // the Darksign's trip: every soul and all humanity are lost
    uint8_t bone;      // a Homeward Bone's trip: one bone goes from every player
};
struct Simple {
    Header h;
    uint32_t value;
};
// kBossSouls: the souls my game paid, and the defeat flag of the boss they were for.
struct BossSoulsMsg {
    Header h;
    uint32_t souls;
    int32_t flag;
};
struct SignMsg {
    Header h;
    uint64_t owner;
    uint32_t serial;   // a new one for each sign the owner places
    int32_t map;       // area << 24 | block << 16
    float pos[3];
    float angle;
    uint8_t active;    // 0: the owner has no sign any more
};
// 1.5.0 (the Death Knell's view on a summon sign): the floor its owner stood on, named as kInfoMore5 names a floor (map
// and place among that map's collisions), so a game that loads the sign's map for the view finds the floor under it
// as it finds a far teammate's. After the whole of SignMsg: a game before reads that and no more; one without these
// fields (a shorter message, or no tag) has none.
constexpr uint32_t kSignFloorTag = 0x524C4653;  // "SFLR"
struct SignFloorMsg {
    SignMsg m;
    int32_t floor_map;    // -1 none
    int32_t floor_index;
    uint32_t tag;         // kSignFloorTag
};
struct KnellPriceMsg {
    Header h;
    uint8_t sign;  // the bell took them to a summon sign
};
// kRest's value is the rest's id (1.1.0: random, set by the one who rests and passed on by the host; 1.0.0: their
// bonfire, or 0 passed on by a 1.0.0 host). Each player's reload phase is sent for the rest it answers.
struct ResetPhase {
    Header h;
    uint32_t rest;
    uint8_t phase;
};
// kHostWorld: what the host's world has, sent when it changes and to each co-op guest who arrives. A guest carries
// there the key items of their own that the host holds too (items::travel_key), and its warp list offers the
// bonfires of the host's world.
constexpr int kHostKeysMax = 64;  // the inventory's key range holds 64
struct HostWorldMsg {
    Header h;
    uint8_t lordvessel;  // the host owns the Lordvessel (flag 710): bonfire travel is open in that world
    uint32_t warps;      // bit i: the host has rested at the warp list's i-th bonfire (rules::own_warps)
    uint8_t keys;
    int32_t key[kHostKeysMax];
};
// kNpcPhantoms: sent when the host's NPC phantoms change and every few seconds while there are any (a player who
// comes in later gets them too). Each is named by its entity id, which every game shares.
constexpr int kNpcPhantomsMax = 4;
struct NpcPhantomsMsg {
    Header h;
    uint8_t count;
    struct {
        int32_t entity;
        uint32_t handle;  // its character handle in the host's game (packet 48 names it so)
        int32_t kind;     // its character type as a phantom
        int32_t f1, f2;   // its party entry's data
    } p[kNpcPhantomsMax];
};
struct TravelMsg {
    Header h;
    int32_t bonfire;  // the warp's point (WarpNextStage_Bonfire's argument)
    uint8_t spot;     // the guest's Warp row was that of a place that travels without the Lordvessel (flag 717)
};
enum TravelAnswer : uint32_t {
    kTravelWaiting = 1,    // the host has a menu open: the travel goes when it closes
    kTravelBossFight = 2,  // someone is fighting a boss
    kTravelNoVessel = 3,   // the host's world has no Lordvessel yet
    kTravelNotThere = 4,   // the host has not rested at that bonfire
    kTravelBusy = 5,       // the host is loading, has fallen or is away
    kTravelTimedOut = 6,   // the host's menu stayed open
    kTravelInvader = 7,    // an invader is in the world (bonfires are out of use)
    kTravelMateDown = 8,   // a teammate is down: their respawn goes first
    kTravelReload = 9,     // a game reloads after a lost boss fight
    kTravelNoBone = 10,    // (1.3.0, to a guest's Homeward Bone) a co-op player holds no Homeward Bone
};
// kTravelAnswer with kTravelNoBone (1.3.0): the answer and the co-op player who holds no Homeward Bone (the host's own
// id when it is the host), so that the guest's screen names them.
struct TravelAnswerMsg {
    Simple simple;
    uint64_t who;
};
struct PlayerEvent {
    Header h;
    uint64_t who;
    uint8_t invader;
    char name[64];  // the name to show: a character name from 1.1.0 on (1.0.0 puts Steam names here)
    uint8_t lost;  // kLeft: the host dropped them after their connection went quiet; kDead of an invader (1.1.0):
                   // this death lost the invasion (the co-op team's reward)
};
// kArrived from 2.8.0: the arriving player's covenant role after the event; older games read the event alone (and a
// shorter one from them has no role).
struct ArrivedMsg {
    PlayerEvent e;
    uint8_t role;  // kRoleBlade, kRoleForest, 0
};
constexpr uint8_t kRoleBlade = 1, kRoleForest = 2;
struct GaitMsg {
    Header h;
    int8_t gait;
    uint8_t walk_stick;  // since 2026-11-21 (motion::local_walk_stick); older versions send the gait alone
};
constexpr size_t kGaitMsgOldSize = sizeof(Header) + 1;
struct AnimMsg {
    Header h;
    uint8_t kind;  // 0 start, 1 stop
    int32_t anim;
    uint8_t loop;
};
struct AnimDoneMsg {
    Header h;
    int32_t entity;  // the character's entity id
    int32_t anim;    // the animation the event waited for (rules.cpp, follow_wait)
};
struct EventLeadMsg {
    Header h;
    uint32_t handle;  // the character's net handle (chr+0x78); a Remastered game renumbers its place for a PTDE
                      // player where the games' places differ (crossplay::ptc_message)
    int32_t entity;   // its entity id if the sender knows it, else -1 (log)
    int32_t anim;
    uint8_t start;    // 1 the move began, 0 it is over
    uint64_t leader;  // the game that moves it (Steam id); the host relays it
};
struct ItemDropMsg {
    Header h;
    uint64_t origin;  // who dropped it: the drop is (origin, seq) in every game
    uint32_t seq;
    int32_t map;      // where it lies (area << 24 | block << 16)
    uint8_t entry[kItemEntryBytes];  // the item manager's entry (the item, its count and durability, the spot)
};
struct ItemKeyMsg {
    Header h;
    uint64_t origin;
    uint32_t seq;
};
struct ItemTakenMsg {
    Header h;
    uint64_t origin;
    uint32_t seq;
    uint64_t taker;  // the player who has it now
};
struct NpcTalkMsg {
    Header h;
    int32_t talk;    // the NPC's talk id (its MSB part's; not its entity id)
    int32_t line;    // the TalkParam row the line began with
    int32_t row;     // the TalkParam row it says now (the line, or a later page of it)
    int32_t a2;      // TalkToPlayer's other two arguments
    int32_t a3;
    uint8_t kind;    // talk::Kind: a page, the line cut short, or a line begun
};
struct CutFollowMsg {
    Header h;
    int32_t map;      // where the cutscene took the sender
    int32_t point;    // the cutscene's point entity there
    int32_t bonfire;  // the sender's respawn point on arrival (the event usually sets one there)
    int32_t from;     // the map the sender was in when the cutscene began: only players there follow
};
constexpr int kFlagsPerMsg = 96;
struct FlagsMsg {
    Header h;
    uint16_t count;
    struct {
        int32_t id;
        uint8_t on;
    } f[kFlagsPerMsg];
};
// 1.4.0, behind Hello: an older host copies the Hello part and ignores the rest.
struct HelloMore {
    Hello hello;
    uint8_t max_players;  // the players the joiner's game can hold (MaxPlayers); an older joiner's game holds 4
    uint8_t protector;    // 2.8.0: the joiner comes as a blade of the Darkmoon, to a world under invasion (no password)
    uint8_t forest;       // 2.8.0: the invader is a Forest Hunter summoned by the covenant (0 from older games)
    uint8_t arrival;      // after 2.8.0: 1, the joiner can be stood at the host's bonfire (WelcomeMore2.arrival); a
                          // 2.8.0 joiner (0) stands on the welcome's point, so that point must be in the welcome's map.
                          // A 2.9.0 PTDE host also reads 0 as a game without cross-play (g_pre_cross, kEditionMix),
                          // so every later hello, whatever the joiner's role, must keep setting it to 1.
};
// 1.6.0, group invasions.
// The group messages' fixed room (their layout: older games read the fields after it at the same place).
constexpr int kGroupMax = 8;
struct GroupSearchMsg {
    Header h;
    uint8_t searching;  // 1 the search began, 0 it ended without a world
    uint8_t size;       // the group's players
};
struct GroupAskMsg {
    Header h;
    uint32_t protocol;
    char version[16];
    uint8_t max_players;      // the least any game of the group holds (MaxPlayers)
    uint8_t count;
    uint64_t ids[kGroupMax];  // the group's players, its host first
};
// kKnellSpy: the co-op player an invader's Death Knell view shows.
struct KnellSpyMsg {
    Header h;
    uint64_t target;
    uint64_t watcher;  // the invader (the host passes it on as it came)
};
struct PraiseMsg {
    Header h;
    uint64_t who;  // the player who began the gesture (the host passes it on as it came)
};
// kRevenge (2.8.0): from a co-op player whose Revenge Request (the game's Indictment dialog after a death while
// invaded) names the invader it goes to.
enum RevengeState : uint8_t { kRevengeAsking = 1, kRevengeIndicted = 2, kRevengeNotIndicted = 3 };
struct RevengeMsg {
    Header h;
    uint8_t state;  // RevengeState
};
// kLoopPhase (2.8.0): the map (high 16 bits) and up to eight looping objects' times there (rules.cpp kLoopObjects).
struct LoopPhaseMsg {
    Header h;
    uint32_t map;
    uint8_t count;
    uint8_t spare[3];
    struct {
        int32_t entity;
        float time;
        float duration;
    } e[8];
};
// kLiftLever (2.8.0): the ObjAct id of the lever (rules.cpp kInvaderLevers).
struct LiftLeverMsg {
    Header h;
    int32_t objact;
};
// kCurse (2.8.0): the Eye of Death, used in a session.
struct CurseMsg {
    Header h;
    uint8_t minutes;  // host -> all: how long the curse lasts (the host's CurseMinutes); 0 from a guest
    uint8_t spare[3];
    uint64_t who;     // the Gravelord Servant (the host passes it on)
};
struct GroupAnswerMsg {
    Header h;
    uint32_t status;  // a WelcomeStatus
    uint32_t wait_s;  // kCooldown: the seconds until the world takes invaders again
    uint8_t places;   // the invaders the world took before this answer held any
};
struct GroupGoMsg {
    Header h;
    uint64_t lobby;  // the world the group invades (its host holds a place for each of `ids`)
    uint8_t count;
    uint64_t ids[kGroupMax];
    uint64_t host;   // that world's host: each of the group accepts their session at once (steam::accept)
};
struct GroupBackMsg {
    Header h;
    uint64_t lobby;  // the group's host's world, open again
};
#pragma pack(pop)
// How much of a hello 1.0.0 sends: a host reads at least this much, and the version only when it is there.
constexpr size_t kHelloV1Size = offsetof(Hello, version);

// kBulletAim carries the sender's aimsync::Aim (aimsync.h, packed to 1; both builds declare it alike): BulletAimMsg is
// therefore declared in session.cpp, which checks the size against this one.
constexpr size_t kAimBytes = 82;
// kBonfires carries world::BonfirePoints (world.h, both builds) one after another: i32 object, i16 a, i16 b, u8 level,
// u8 pad[3].
constexpr size_t kBonfirePointsBytes = 12;

// ---------------------------------------------------------------- cross-play (protocol 10; D1-D3, D48, D49)
// Declared ahead of the release that speaks them: no build sends them while kProtocol is 9. The protocol becomes 10
// with the first cross-play release (that release's own decision); older protocols are then refused by the version
// check, so none of this needs an older-game path.
constexpr uint32_t kProtocolCrossPlay = 10;

// Which game a player runs: Hello's `game`, Welcome's, GameFrame's. 0 is what every game before cross-play means.
enum Game : uint8_t { kGamePtde = 0, kGameRemastered = 1 };
// Lobby key and values (D3): every lobby of ours says which game its host runs, so a search can tell before Hello.
constexpr const char* kLobbyKeyEdition = "ptdesc_edition";
constexpr const char* kEditionPtde = "ptde";
constexpr const char* kEditionRemastered = "dsr";
// The protocol a host speaks with a player of the other game (a PTDE build keeps kProtocol 9 towards PTDE players and
// says "10" here; absent: no joins across the games).
constexpr const char* kLobbyKeyCrossProtocol = "ptdesc_xproto";
// A Remastered host's translation tables' version (D48, crossplay::kXplay), which a PTDE joiner echoes in HelloMore2.
constexpr const char* kLobbyKeyXplay = "ptdesc_xplay";
// D31: the Steam ids (decimal, comma-separated) of the games a host's game chose to link with for the online extras
// (NetExtra, D4), "0" when it chose none; absent when the build takes no links. A game accepts a link's P2P session
// from the games it chose and from those whose lobby names it here. 2.9.0: a game alone in its own world with the
// world closed publishes its links in an extras-only lobby, which says kLobbyKeyExtras "1".
constexpr const char* kLobbyKeyLinks = "ptdesc_links";
// 2.9.0: "1" on an extras-only lobby. It carries kLobbyKeyLinks, kLobbyKeyEdition, kLobbyKeyCrossProtocol,
// "ptdesc_proto" and "ptdesc_mod", never "ptdesc" nor "ptdesc_key": the link searches and the usage census find it,
// no search for a world to join or invade does.
constexpr const char* kLobbyKeyExtras = "ptdesc_extras";

// Message types, after kLizardsBack (62). D49: cross assumed 63 for GameFrame.
constexpr uint8_t kGameFrame = 63;  // GameFrameMsg: one frame of the game's own session, on our channel (D1)
constexpr uint8_t kNetExtra = 64;   // NetExtraMsg: an item of the game's network databases (D4, online extras)

#pragma pack(push, 1)
// kGameFrame. `data` follows the struct (size bytes).
// - Between two Remastered games (D1): the game's DLNR packet as Steam would have carried it (taken at the game's
//   ISteamNetworking, steam.cpp): [header byte: kind bits 0-2, sub-channel bits 3-5, 0x40 encrypted when the
//   session has keys][frame]; `kind` and `sub` repeat the header's.
// - Across games (cross, D2): kind 0, sub 1 reliable / 0 unreliable (what the sending game asked for), data one
//   canonical PTDE session frame: [u32 type][u32 size][PTDE-layout payload], size + 8 <= 0x800.
// Sent reliable exactly when the game asked for reliable (flags kFrameReliable).
struct GameFrameMsg {
    Header h;
    uint8_t game;   // the sender's Game
    uint8_t kind;   // DLNR packet kind: 0 data, 1 / 3 control, 2 voice
    uint8_t sub;    // DLNR sub-channel (cross-game frames: reliable)
    uint8_t flags;  // kFrameReliable
    uint32_t size;  // bytes of data behind this struct
};
constexpr uint8_t kFrameReliable = 0x01;
constexpr uint32_t kGameFrameMax = 0x10000;  // a frame's data at most: what Remastered's session pump reads
                                             // (0x10B9F10); unreliable ones stay under Steam's 1200 bytes

// kNetExtra (online-extras-design.md section 4). `data` follows the struct, in canonical PTDE layout (D2).
struct NetExtraMsg {
    Header h;
    uint8_t db;      // NetDb: which database
    uint8_t kind;    // the item's kind within it, PTDE's (FrpgNetDbPacket +4: EventMeddle 0 an event, its i32 id;
                     // ItemVagrant 2 a vagrant, 32 bytes); 0x80 | Remastered's relay kind (1 bonfire, 2 resonance):
                     // Remastered's own relay bytes, for Remastered games only
    uint16_t size;   // bytes of data behind this struct, at most kNetExtraMax
    uint64_t origin; // the Steam id of the game the item came from
    uint32_t seq;    // the origin's counter: (origin, seq) names the item everywhere
    uint8_t hops;    // passed on this many more times (0: not passed on; vagrants always 0)
    uint8_t game;    // the origin's Game (D77): a PTDE game's items already went over PTDE's own node network, so
                     // they are never passed on to a PTDE game
    uint8_t pad[2];
};
constexpr uint16_t kNetExtraMax = 0x400;
// NetExtraMsg.db: PTDE's network databases in its FrpgNetManImp order (online-extras-design.md table 1).
enum NetDb : uint8_t {
    kDbSos = 0,
    kDbConnect = 1,
    kDbWanderingGhost = 2,
    kDbBloodMessage = 3,
    kDbBloodStain = 4,
    kDbBonfire = 5,
    kDbSpiritualStatue = 6,
    kDbEventMeddle = 7,
    kDbItemVagrant = 8,
    kDbResonanceMagic = 9,
    kDbRanking = 10,
    kDbNitoInvitation = 11,
    kDbColiseumEntrant = 12,
};

// Hello from protocol 10, behind HelloMore (an older host copies the part it knows). After 2.8.0 a PTDE joiner whose
// CrossPlay is off sends it to a PTDE host too, for `cross_off` (game kGamePtde, xplay 0); with CrossPlay on it sends
// that host HelloMore, as 2.8.0 did. A 2.8.0 host reads the HelloMore part.
struct HelloMore2 {
    HelloMore more;
    uint8_t game;       // the joiner's Game
    uint8_t cross_off;  // 2.9.0: 1, the joiner's CrossPlay (D72) is off: it never shares a world with a player of the
                        // other edition, fellow guests included (host_answer, kCrossPlayOff)
    uint16_t xplay;     // D48: the Remastered build's translation tables' version (a PTDE build echoes its peer's)
};
// Welcome from protocol 10, behind WelcomeMore (D3). After 2.8.0 a PTDE host sends it to PTDE joiners too, for
// `arrival` (a 2.8.0 joiner reads the WelcomeMore part).
// Where the joiner stands: kArrivalPoint, on the welcome's point (map, pos, angle); kArrivalBonfire, where its game
// stands a player at Welcome.bonfire, by the game's own bonfire placement, the welcome's point only if that does
// not take. A co-op guest is always stood at the bonfire when the welcome's map is that bonfire's (2026-12-02);
// kArrivalBonfire says so for an invader or a blade of the Darkmoon, whose point is otherwise a black invasion point:
// the host had none near it, and its last bonfire, in the host's map, stands in for one (else the host's own spot,
// as up to 2.8.0).
constexpr uint8_t kArrivalPoint = 0;
constexpr uint8_t kArrivalBonfire = 1;
struct WelcomeMore2 {
    WelcomeMore more;
    uint8_t game;         // the host's Game
    uint8_t join_flag;    // Remastered host -> Remastered guest: the join's flag
    uint8_t arrival;      // kArrivalPoint or kArrivalBonfire (after 2.8.0; 0 before)
    uint8_t spare;
    int32_t join_type;    // ... and its type (-1 white, -2 black: session-design 13.8)
    uint64_t game_lobby;  // the host's game-lobby Steam id: a Remastered host's session lobby, or for a Remastered
                          // guest of a PTDE host the PTDE game lobby used as the synthetic lobby id (session-design
                          // 13.6; Welcome.invitation stays PTDE's blob for PTDE guests)
};
// kGroupAsk from 2.9.0, behind GroupAskMsg (an older host reads the part it knows): the group's editions, so the asked
// host answers as host_answer would each of its players' hellos (group_on_ask). `ask.protocol` is the one the asked
// host speaks with the asker, as in Hello: a PTDE asker says kProtocolCrossPlay to a Remastered host. An ask without
// it comes from a game older than 2.9.0, as a hello without `arrival` does.
struct GroupAskMore {
    GroupAskMsg ask;
    uint8_t game;        // the asker's Game
    uint8_t remastered;  // bit i: ask.ids[i] plays Dark Souls Remastered
    uint8_t apart;       // bit i: ask.ids[i] never shares a world with the other edition: its CrossPlay is off, or it
                         // is a PTDE game older than 2.9.0 (a host's g_cross_off, PTDE's g_pre_cross)
};
#pragma pack(pop)

// ---------------------------------------------------------------- sizes (the wire must never change by accident)
static_assert(sizeof(Header) == 5, "Header");
static_assert(sizeof(Hello) == 97, "Hello");
static_assert(kHelloV1Size == 81, "Hello 1.0.0");
static_assert(sizeof(HelloMore) == 101, "HelloMore");
static_assert(sizeof(HelloMore2) == 105, "HelloMore2");
static_assert(sizeof(GroupAskMore) == 94, "GroupAskMore");
static_assert(sizeof(Welcome) == 553, "Welcome");
static_assert(sizeof(WelcomeMore) == 557, "WelcomeMore");
static_assert(sizeof(WelcomeMore2) == 573, "WelcomeMore2");
static_assert(sizeof(StateMsg) == 20, "StateMsg");
static_assert(sizeof(StateMore6) == 37, "StateMore6");
static_assert(sizeof(Info) == 141, "Info");
static_assert(sizeof(InfoMore) == 149, "InfoMore");
static_assert(sizeof(InfoMore2) == 153, "InfoMore2");
static_assert(sizeof(InfoMore3) == 157, "InfoMore3");
static_assert(sizeof(InfoMore4) == 161, "InfoMore4");
static_assert(sizeof(InfoMore5) == 169, "InfoMore5");
static_assert(sizeof(InfoMore6) == 173, "InfoMore6");
static_assert(sizeof(InfoMore7) == 209, "InfoMore7");
static_assert(sizeof(BonfireMsg) == 9, "BonfireMsg");
static_assert(sizeof(VagrantShowMsg) == 54, "VagrantShowMsg");
static_assert(sizeof(LizardsMsg) == 134, "LizardsMsg");
static_assert(sizeof(HomewardMsg) == 11, "HomewardMsg");
static_assert(sizeof(Simple) == 9, "Simple");
static_assert(sizeof(BossSoulsMsg) == 13, "BossSoulsMsg");
static_assert(sizeof(SignMsg) == 38, "SignMsg");
static_assert(sizeof(SignFloorMsg) == 50, "SignFloorMsg");
static_assert(sizeof(KnellPriceMsg) == 6, "KnellPriceMsg");
static_assert(sizeof(ResetPhase) == 10, "ResetPhase");
static_assert(sizeof(HostWorldMsg) == 267, "HostWorldMsg");
static_assert(sizeof(NpcPhantomsMsg) == 86, "NpcPhantomsMsg");
static_assert(sizeof(TravelMsg) == 10, "TravelMsg");
static_assert(sizeof(TravelAnswerMsg) == 17, "TravelAnswerMsg");
static_assert(sizeof(PlayerEvent) == 79, "PlayerEvent");
static_assert(sizeof(ArrivedMsg) == 80, "ArrivedMsg");
static_assert(sizeof(GaitMsg) == 7, "GaitMsg");
static_assert(kGaitMsgOldSize == 6, "GaitMsg before 2026-11-21");
static_assert(sizeof(AnimMsg) == 11, "AnimMsg");
static_assert(sizeof(AnimDoneMsg) == 13, "AnimDoneMsg");
static_assert(sizeof(EventLeadMsg) == 26, "EventLeadMsg");
static_assert(sizeof(ItemDropMsg) == 165, "ItemDropMsg");
static_assert(sizeof(ItemKeyMsg) == 17, "ItemKeyMsg");
static_assert(sizeof(ItemTakenMsg) == 25, "ItemTakenMsg");
static_assert(sizeof(NpcTalkMsg) == 26, "NpcTalkMsg");
static_assert(sizeof(CutFollowMsg) == 21, "CutFollowMsg");
static_assert(sizeof(FlagsMsg) == 487, "FlagsMsg");
static_assert(sizeof(GroupSearchMsg) == 7, "GroupSearchMsg");
static_assert(sizeof(GroupAskMsg) == 91, "GroupAskMsg");
static_assert(sizeof(KnellSpyMsg) == 21, "KnellSpyMsg");
static_assert(sizeof(PraiseMsg) == 13, "PraiseMsg");
static_assert(sizeof(RevengeMsg) == 6, "RevengeMsg");
static_assert(sizeof(LoopPhaseMsg) == 109, "LoopPhaseMsg");
static_assert(sizeof(LiftLeverMsg) == 9, "LiftLeverMsg");
static_assert(sizeof(CurseMsg) == 17, "CurseMsg");
static_assert(sizeof(GroupAnswerMsg) == 14, "GroupAnswerMsg");
static_assert(sizeof(GroupGoMsg) == 86, "GroupGoMsg");
static_assert(sizeof(GroupBackMsg) == 13, "GroupBackMsg");
static_assert(sizeof(GameFrameMsg) == 13, "GameFrameMsg");
static_assert(sizeof(NetExtraMsg) == 25, "NetExtraMsg");

}  // namespace coop::protocol
