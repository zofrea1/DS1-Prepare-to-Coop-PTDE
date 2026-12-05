// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#include "party.h"

#include "game.h"
#include "crossplay.h"
#include "partylist.h"
#include "hook.h"
#include "log.h"
#include "players.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace coop::party {

namespace {

// Session members (FrpgSessionManagerImp; PTDE +0x12C / +0x118): +0x248 the list of {next, prev, member at +0x10,
// slot at +0x50} (the slot lookup 0x50D3B0 walks it); +0x230 the list of members waiting for their character
// ({next, prev, member at +0x10}; push 0x50D0A0, pop 0x50D130 at join step 5 once the slot is complete, count +0x238).
constexpr uintptr_t kSlotList = 0x248;   // PTDE 0x12C
constexpr uintptr_t kWaitList = 0x230;   // PTDE 0x118
constexpr uintptr_t kNodeMember = 0x10;  // PTDE 8
constexpr uintptr_t kNodeSlot = 0x50;    // PTDE 0x2C
// Remote player data (PTDE GameDataMan+0xC, 0x4C0 per slot): [GameDataMan+0x18], 0x660 per slot (the slot reset
// 0x755820), each a PlayerGameData of the game's own layout: +0x10 -1 unused (PTDE +8), +0xA8 character name (PTDE
// +0xA0). Its completeness (PTDE GameDataMan+0x10): [GameDataMan+0x28], one byte per slot, 0x1F once every part
// arrived (0x755940).
constexpr uintptr_t kRemoteData = 0x18;   // PTDE 0xC
constexpr uintptr_t kRemoteState = 0x28;  // PTDE 0x10
constexpr uintptr_t kRemoteSize = 0x660;  // PTDE 0x4C0
constexpr uintptr_t kRemoteUsed = 0x10;   // PTDE 8
constexpr uintptr_t kNameOffset = 0xA8;   // PTDE 0xA0
constexpr int kNameChars = 16;

// The other players' slots: the game's five (PTDE three), or more with MaxPlayers (players.cpp).
int remote_slots() { return players::max_players() - 1; }

// The most nodes a session's member list holds: the network library's pool has a member object for MaxPlayers people
// and one to spare (players.cpp), at most players::kMaxPlayers + 1. A walk of the slot or waiting list ends where it
// comes back to its head; this bound only stops one that never does. Up to 2026-12-05 both walks stopped after 16
// nodes, so with MaxPlayers above 16 a member past the 16th was not seen: its character was not made again when
// missing, its data not asked for again, and it did not count as waiting (Grok review, 2026-12-04; PTDE's twin).
constexpr int kListMost = players::kMaxPlayers + 1;

// A member id is a counted handle to the player's DLNRD::SteamPlayerData: {the player data, its lock (a
// DLLifecycleAdapter<DLPlainLightMutex>)}, 0x40 bytes with the game's own copies (PTDE a 0x24-byte record). Functions
// that take one by value get a copy (0x1065DB0) and release it themselves (0x1066010).
constexpr size_t kMemberBytes = 0x40;
constexpr uintptr_t kMemberCopy = 0x1065DB0;   // PTDE 0x006F80F0: (rcx dst, rdx const src*) -> dst
constexpr uintptr_t kMemberEqual = 0x10660C0;  // PTDE 0x006F8250: (rcx a*, rdx b*) -> bool
constexpr uintptr_t kFindPlayer = 0x371D90;    // PTDE 0x00E3D930: (rcx WorldChrMan, rdx member*) -> PlayerIns or 0;
                                               // the player's own member id is at PlayerIns+0x590 (0x359D60)
constexpr uintptr_t kWaitPush = 0x50D0A0;      // PTDE 0x00D2AFD0: (rcx SessMan, rdx member by value)
// Removing a member's character, as the session's end (0x50C1D0, PTDE 0xD2B060's twin) does for each member: the
// entry is a jump into code Arxan moved (0x142A531CF), called as the game calls it.
constexpr uintptr_t kChrRemove = 0x371FB0;     // PTDE 0x00E3E600: (rcx WorldChrMan, rdx PlayerIns)
// The character of a handle (summons.cpp's kChrByHandle; PTDE party.cpp read WorldChrMan+0x240 itself).
constexpr uintptr_t kChrByHandle = 0x3714B0;   // PTDE 0x00E3E340: (rcx WorldChrMan, edx handle) -> character or 0

// The join step of a guest's game in the host's world: Remastered's 5 (PTDE 4; game.h kSessJoinStep).
constexpr int kJoinInWorld = 5;

double now() { return GetTickCount64() / 1000.0; }

uintptr_t sess_man() { return game::sess_man(); }

uintptr_t world_chr_man() {
    uintptr_t v = 0;
    return read_ptr(va(game::kWorldChrManVar), &v) ? v : 0;
}

using MemberCopyFn = uintptr_t (*)(void* dst, uintptr_t src);
using MemberEqualFn = bool (*)(uintptr_t a, uintptr_t b);
using FindPlayerFn = uintptr_t (*)(uintptr_t wcm, uintptr_t member);
using ByValueFn = void (*)(uintptr_t self, void* member);
using ChrRemoveFn = void (*)(uintptr_t wcm, uintptr_t chr);
using ChrByHandleFn = uintptr_t (*)(uintptr_t wcm, uint32_t handle);

uintptr_t find_player(uintptr_t member) {
    const uintptr_t wcm = world_chr_man();
    if (!wcm) return 0;
    __try {
        return reinterpret_cast<FindPlayerFn>(va(kFindPlayer))(wcm, member);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

bool members_equal(uintptr_t a, uintptr_t b) {
    __try {
        return reinterpret_cast<MemberEqualFn>(va(kMemberEqual))(a, b);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// A game function that takes a member id by value: a copy made as the game makes one, which `fn` releases.
bool call_with_member(uintptr_t fn, uintptr_t self, uintptr_t member) {
    alignas(16) uint8_t copy[kMemberBytes] = {};
    __try {
        reinterpret_cast<MemberCopyFn>(va(kMemberCopy))(copy, member);
        reinterpret_cast<ByValueFn>(va(fn))(self, copy);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

bool waiting(uintptr_t member) {
    const uintptr_t sm = sess_man();
    uintptr_t head = 0, node = 0;
    if (!sm || !read_ptr(sm + kWaitList, &head) || !head || !read_ptr(head, &node)) return false;
    for (int guard = 0; node && node != head && guard < kListMost; ++guard) {
        if (members_equal(node + kNodeMember, member)) return true;
        if (!read_ptr(node, &node)) return false;
    }
    return false;
}

bool push_waiting(uintptr_t member) {
    const uintptr_t sm = sess_man();
    return sm && call_with_member(kWaitPush, sm, member);
}

// Our player number in the game session, PlayerGameData+0x10 (PTDE +8). The host's is 1, set when its session starts
// (0x50BE70; PTDE 0xD299D7); a guest's comes from the host (packet 5, read by 0x504D00; PTDE 0xD3010A); the session's
// end (0x50C1D0; PTDE 0xD2B060) sets 0. A joining player's
// game asks each member it waits for (packet 8: 0xD31190, after each of its loads), and the member answers with its
// character data (0xD31D60): packets 9 and 11 always, but 6 and 10 (0xD31200, 0xD30E80) only while its own number is
// above 0. Without those two the joiner's record of that member stops at state 0x19 instead of 0x1F, the member stays
// on its waiting list, and its character is never made in the joiner's game. The number is part of the character's
// save (the 4 bytes before its HP in DRAKS0005.co2), and a host keeps its session through the title screen
// (host_hide_while_away): a character loaded into that session brings the number of its last save, 0 when it was saved
// outside a session, a guest's 2 or more when it was saved as one. On 2026-11-30 the host went to the title as Warpage
// after an invasion, loaded Chubster (saved solo: 0), and the next invader never saw the host: his Death Knell found
// nobody to watch, neither could hurt the other, and the host's backstab snapped the invader back. Setting it to 1 on
// the host made the invader's game make the host at once. A host is always 1 (the session start's rule); a guest's
// number, the host's word, is only put back when it reads 0.
constexpr uintptr_t kPgdNumber = 0x10;  // PTDE 0x8
// Packet 8, "send me your data": (rcx [SessMan+0x100], rdx member by value), as the game's own sweep after each load
// (0x50E9F0) calls it. PTDE 0x00D31190 (stdcall, member by value).
constexpr uintptr_t kAskData = 0x5063C0;
constexpr uintptr_t kSessAskSelf = 0x100;
int g_number = 0;           // our number in this session, once seen above 0
double g_number_seen = 0;   // when it was last seen above 0
int g_number_lines = 0;

void keep_number() {
    const int state = game::session_state();
    const bool host = state == 3;
    const bool joined = state == 6 && game::join_step() == kJoinInWorld;
    if (!host && !joined) {
        if (state != 6) g_number = 0;  // a new session gives a new number (a Death Knell load stays in state 6)
        return;
    }
    const uintptr_t pgd = game::player_game_data();
    uint32_t n = 0;
    if (!pgd || !read32(pgd + kPgdNumber, &n)) return;
    if (host ? n == 1 : static_cast<int>(n) > 0) {
        g_number = static_cast<int>(n);
        g_number_seen = now();
        return;
    }
    const int want = host ? 1 : g_number;
    if (want <= 0) return;
    *ptr<int>(pgd + kPgdNumber) = want;
    if (++g_number_lines <= 20) {
        LOG_INFO("[coop] Our player number in the game session was %d while %s (it was %d %.1f s before; a character "
                 "loaded into the session brings its save's): set to %d, as the session's start sets it",
                 static_cast<int>(n), host ? "hosting" : "in the host's world", g_number,
                 g_number_seen > 0 ? now() - g_number_seen : -1.0, want);
    }
}

bool ask_data(uintptr_t member) {
    const uintptr_t sm = sess_man();
    uintptr_t self = 0;
    return sm && read_ptr(sm + kSessAskSelf, &self) && self && call_with_member(kAskData, self, member);
}

// Only the character goes; the player's PartyMemberInfo entry stays. Taking the entry out (PTDE 0xEA2A10, as the
// member-left handler 0xD2E5C0 does; Remastered 0x50CA90) is the game's "a player left" path: for the host on a
// guest's side it shows "Disconnected from master of world" and five seconds later warps the guest home (the
// 2026-10-07 fall loop).
// The rebuilt character takes the freed player slot again, so its handle (slot | map << 14) matches the entry.
bool remove_character(uintptr_t chr) {
    const uintptr_t wcm = world_chr_man();
    if (!wcm) return false;
    __try {
        reinterpret_cast<ChrRemoveFn>(va(kChrRemove))(wcm, chr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

// A member id's player: +0 a DLNRD::SteamPlayerData (vtable 0x15D5120, PTDE 0x10FB604; the id's compare 0x10660C0
// calls its slot 10, IsEqual 0x10A0F20). Its Steam id (slot 15, 0x10A12B0, under the lock at +0x20): +0x18 a
// DLNRD::SteamOnlineIDData (vtable 0x15D6410, PTDE 0x10FD7FC; PTDE +0xC), whose +0x48 is the 64-bit Steam id
// (0x10A9A60, under the lock at +0x10; PTDE +0x28). Read as the game reads it, without the locks: the id is set when the member
// joins and never changes after. 0 when the objects are not what this build should hold.
constexpr uintptr_t kSteamPlayerDataVt = 0x15D5120;  // PTDE 0x010FB604
constexpr uintptr_t kSteamOnlineIdVt = 0x15D6410;    // PTDE 0x010FD7FC
constexpr uintptr_t kPlayerOnlineId = 0x18;          // PTDE 0xC
constexpr uintptr_t kOnlineIdSteamId = 0x48;         // PTDE 0x28

uint64_t member_steam_id(uintptr_t member) {
    uintptr_t pd = 0, vt = 0, oid = 0;
    uint64_t id = 0;
    if (!read_ptr(member, &pd) || !pd || !read_ptr(pd, &vt)) return 0;
    static bool told = false;
    if (vt != va(kSteamPlayerDataVt)) {
        if (!told) {
            told = true;
            LOG_INFO("[coop] A session member's player is not a SteamPlayerData (vtable %llX): players are matched by "
                     "name", static_cast<unsigned long long>(vt));
        }
        return 0;
    }
    if (!read_ptr(pd + kPlayerOnlineId, &oid) || !oid || !read_ptr(oid, &vt)) return 0;
    if (vt != va(kSteamOnlineIdVt)) {
        if (!told) {
            told = true;
            LOG_INFO("[coop] A session member's online id is not a SteamOnlineIDData (vtable %llX): players are "
                     "matched by name", static_cast<unsigned long long>(vt));
        }
        return 0;
    }
    return read(oid + kOnlineIdSteamId, &id) ? id : 0;
}

std::wstring read_name(uintptr_t at) {
    std::wstring s;
    for (int i = 0; i < kNameChars; ++i) {
        uint32_t w = 0;
        if (!read32(at + i * 2, &w)) break;
        const wchar_t c = static_cast<wchar_t>(w & 0xFFFF);
        if (!c) break;
        s.push_back(c);
    }
    return s;
}

int hp(uintptr_t chr) {
    uint32_t v = 0;
    return read32(chr + 0x3E8, &v) ? static_cast<int>(v) : 0;  // PTDE 0x2D4
}

// PTDE chr+0x1FF bit 0x10; Remastered's flags word +0x2A4 (PTDE +0x1FC), so the byte is +0x2A7 (map-rules2).
bool being_removed(uintptr_t chr) {
    uint8_t f = 0;
    return read8(chr + 0x2A7, &f) && (f & 0x10);
}

struct Node {
    uintptr_t member;  // address of the member id inside the session's list
    int slot;
};

std::vector<Node> slot_nodes() {
    std::vector<Node> out;
    const uintptr_t sm = sess_man();
    uintptr_t head = 0, node = 0;
    if (!sm || !read_ptr(sm + kSlotList, &head) || !head || !read_ptr(head, &node)) return out;
    for (int guard = 0; node && node != head && guard < kListMost; ++guard) {
        uint32_t slot = 0;
        if (read32(node + kNodeSlot, &slot) && static_cast<int>(slot) >= 0 && static_cast<int>(slot) < remote_slots()) {
            out.push_back({node + kNodeMember, static_cast<int>(slot)});
        }
        if (!read_ptr(node, &node)) break;
    }
    return out;
}

// Per player slot: the other players, players::kMaxPlayers - 1 of them (remote_slots() in use).
constexpr int kSlots = players::kMaxPlayers - 1;
double g_queued_at[kSlots];
const bool g_queued_at_set = [] {
    for (double& t : g_queued_at) t = -100;
    return true;
}();
int g_deferred[kSlots] = {};  // a missing character waits: 1 for its player to be in the world, 2 to be up (logged once)
bool g_was_loading = true;
double g_loaded_at = 0;
double g_last_check = 0;
// How soon the characters are looked at, and how often (1.5.0; until then 3 s after a load and once a second). Each
// wait added to the time before a player was seen again after a death, theirs or ours: the others' characters came
// 3.4 s after our own respawn, and ours in their games 5.3 s after we stood (2026-11-03 test). A request still goes
// only for a member whose data is complete and who is not waiting already, so asking sooner asks nothing twice.
constexpr double kAfterLoad = 0.5;
constexpr double kCheckEvery = 0.25;
constexpr double kRequestGap = 1.25;  // a slot's next request, when the last one brought no character (was 5 s)
// The character we asked the game to remove from each player slot, and when (it lingers for a frame or two). The
// slot's next character can be made at the same address: on 2026-10-28 the host's rebuilt copy on the guest took
// the old one's, was taken for the old one on its way out, and so was never checked again. It lived through two
// more deaths of the host unrebuilt, invisible but for its health bar, until a team wipe reloaded the guest's world.
// The record is dropped once the slot is seen empty, or after kRemoveLinger s.
constexpr double kRemoveLinger = 5.0;
uintptr_t g_removed[kSlots] = {};
double g_removed_at[kSlots] = {};
// A member whose character data stays incomplete while it waits for its character (its record's state has the
// joined bit, not all of 0x1F): asked again (packet 8), as our game asks only after each of our own loads. Its answer
// completes the record once its number is right (keep_number on its side). The record's bits by packet: 0x2 packet
// 6, 0x4 packet 10, 0x8 packet 11, 0x10 packet 9 (PTDE 0xD30661, 0xD2FB8D, 0xD31C90, 0xD2FE16; Remastered's receivers
// 0x505EE0, 0x507490, 0x5078B0, 0x506980, their bit stores not pinned: taken as PTDE's); 0x1 the member joined.
struct Stuck {
    double since = 0, asked = 0;
    int asks = 0;
    bool told = false;
};
Stuck g_stuck[kSlots];
// The game itself completes a joiner's record about 4 s into the join (when the joiner stands in the world: a member
// answers a request only in the host's world, PTDE's join step 4 at 0xD31EA0, Remastered's 5). 3 s raced that on
// every join (2026-11-30 rc28 test); the stuck record of the invisible host never completed at all.
constexpr double kStuckFor = 15.0;
constexpr double kAskEvery = 4.0;
constexpr int kMaxAsks = 15;
// A member of the other edition is made in our game's session later than one of ours: PTDE makes a Remastered
// player one when PTC hears it is in our session (PTDE crossplay.cpp manage_members), Remastered a PTDE player when
// its first game frame comes. Arriving in a world after it, our game asked the members it had at the end of its load
// (packet 8; PTDE 0xD2DED0, Remastered 0x50E9F0) before this one was among them, and its own game asks only after its
// own loads: its data came only with the 15 s request, in both directions (xplay21m, 2026-12-03: every arrival of a
// PTDE invader beside a Remastered one, and back). While we are in the host's world as a guest or an invader, such a
// member is asked 1 s after its record is seen incomplete and every 2 s after; its game answers once it stands in the
// world itself (a newcomer still loading does not), for up to a minute. A member of our own edition keeps the 15 s
// wait.
constexpr double kCrossAskAfter = 1.0;
constexpr double kCrossAskEvery = 2.0;
constexpr int kMaxCrossAsks = 30;

std::string missing_parts(uint8_t st) {
    std::string s;
    const struct {
        uint8_t bit;
        const char* packet;
    } kParts[] = {{0x2, "6"}, {0x4, "10"}, {0x8, "11"}, {0x10, "9"}};
    for (const auto& p : kParts) {
        if (st & p.bit) continue;
        if (!s.empty()) s += ", ";
        s += p.packet;
    }
    return s;
}

void ask_stuck(const std::vector<Node>& nodes, bool joined) {
    const uintptr_t gdm = game::game_data_man();
    uintptr_t state = 0;
    if (!gdm || !read_ptr(gdm + kRemoteState, &state) || !state) return;
    bool seen[kSlots] = {};
    for (const Node& n : nodes) {
        if (n.slot < 0 || n.slot >= remote_slots()) continue;
        uint8_t st = 0;
        if (!read8(state + n.slot, &st)) continue;
        Stuck& s = g_stuck[n.slot];
        seen[n.slot] = true;
        if (!(st & 1) || st == 0x1F || !waiting(n.member)) {
            if (s.told && st == 0x1F) {
                LOG_INFO("[coop] Player slot %d (Steam id %016llX): their character data is complete after %d request(s) "
                         "of ours", n.slot, static_cast<unsigned long long>(member_steam_id(n.member)), s.asks);
            }
            s = Stuck{};
            continue;
        }
        const double t = now();
        if (s.since == 0) s.since = t;
        const bool cross = joined && crossplay::is_ptde_peer(member_steam_id(n.member));
        const double wait = cross ? kCrossAskAfter : kStuckFor;
        const double every = cross ? kCrossAskEvery : kAskEvery;
        const int most = cross ? kMaxCrossAsks : kMaxAsks;
        if (t - s.since < wait || t - s.asked < every || s.asks >= most || !ask_data(n.member)) continue;
        s.asked = t;
        ++s.asks;
        if (!s.told && cross) {
            s.told = true;
            LOG_INFO("[coop] Player slot %d (Steam id %016llX, PTDE): their character data is incomplete %.1f s after "
                     "it began (state %02X: packet(s) %s missing); a member of the other edition, made after our load, "
                     "so asked their game at once",
                     n.slot, static_cast<unsigned long long>(member_steam_id(n.member)), t - s.since, st,
                     missing_parts(st).c_str());
        } else if (!s.told) {
            s.told = true;
            LOG_INFO("[coop] Player slot %d (Steam id %016llX): their character data is incomplete %.1f s after it began "
                     "(state %02X: packet(s) %s missing), so their character cannot be made here: asked their game again",
                     n.slot, static_cast<unsigned long long>(member_steam_id(n.member)), t - s.since, st,
                     missing_parts(st).c_str());
        } else if (s.asks == most) {
            LOG_INFO("[coop] Player slot %d: their character data is still incomplete after %d requests (state %02X): "
                     "their game does not send the rest (its own player number is 0: a build without keep_number)",
                     n.slot, s.asks, st);
        }
    }
    for (int i = 0; i < kSlots; ++i) {
        if (!seen[i]) g_stuck[i] = Stuck{};
    }
}
// What each player slot's character was made with: a death since then leaves it stale. The host died in the
// Undead Asylum and came back in Firelink Shrine, where the guest already was; the guest's character of the host
// had its health back from the network at once and was never rebuilt, so only its health bar showed (2026-10-13
// test). A rebuild after a jump into our map (respawn, warp) was tried as well and crashed the host: see
// party_reads_character.
// Kept per slot and per character, and for the player it was made for: a slot's next player can get a character
// at the same address (2026-10-14: the guest's character took the one of a player who had left, the record kept
// that player's death count, and the guest's death went unseen, so their dead copy stayed pushable on the host).
struct Made {
    uintptr_t chr = 0;
    uint64_t peer = 0;  // the player's Steam id, 0 not known yet
    int deaths = -1;
    int death_events = -1;
    bool seen_dead = false;
    // The party entry's state when we began watching this character: a dead entry (2, 5) counts for a death only once it
    // has gone dead while we watched. A character made again keeps its entry's state 5 (the game does not set it back),
    // and counted then, it was made again every 1.5 s, the host's and a guest's characters in an invader's game after a
    // team wipe, until the invader left (2026-11-07 14:43:25).
    int entry_state = -1;
    bool entry_seen = false;  // entry_state was read
};

// PartyMemberInfo ([GameMan+0xCC8]; PTDE [GameMan+0xBEC]) keeps its members (six: partylist.cpp) from +0x1C (PTDE
// +0x18), 0x14 bytes each: +0 character handle (-1 none), +4 kind, +8 state. Its update (PTDE 0xEA2FD0) reads the
// member's character with no null check in states 1, 3 (alive in the world) and 4 (dying); 2, 5 (dead), 6 and 7 do
// not, or check. Only the character goes in a rebuild (see remove_character), so a member in state 1, 3 or 4 must keep
// it: the host took out a living guest's character right after the crow's flight and crashed at 0xEA3107 reading its
// HP (2026-10-13 test, PTDE; Remastered's update is not mapped, the rule is kept).
constexpr uintptr_t kPartyEntries = 0x1C;  // PTDE 0x18
constexpr uintptr_t kPartyEntrySize = 0x14;
constexpr uintptr_t kEntryState = 8;

uintptr_t chr_of_handle(uint32_t handle) {
    const uintptr_t wcm = world_chr_man();
    if (!wcm || handle == 0xFFFFFFFF) return 0;
    __try {
        return reinterpret_cast<ChrByHandleFn>(va(kChrByHandle))(wcm, handle);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

uintptr_t party_info() {
    const uintptr_t gm = game::game_man();
    uintptr_t pmi = 0;
    return gm && read_ptr(gm + game::kGmParty, &pmi) && pmi ? pmi : 0;
}

// The state of the party entry that holds this character (1, 3 alive; 4 dying; 2, 5 dead; 6, 7), -1 none.
int party_state_of(uintptr_t chr) {
    const uintptr_t pmi = party_info();
    if (!pmi) return -1;
    for (int i = 0; i < partylist::entries(); ++i) {
        uint32_t handle = 0, state = 0;
        const uintptr_t e = pmi + kPartyEntries + i * kPartyEntrySize;
        if (!read32(e, &handle) || !read32(e + kEntryState, &state)) return -1;
        if (handle != 0xFFFFFFFF && chr_of_handle(handle) == chr) return static_cast<int>(state);
    }
    return -1;
}

bool party_reads_character(uintptr_t chr) {
    const uintptr_t pmi = party_info();
    if (!pmi) return true;
    for (int i = 0; i < partylist::entries(); ++i) {
        uint32_t handle = 0, state = 0;
        const uintptr_t e = pmi + kPartyEntries + i * kPartyEntrySize;
        if (!read32(e, &handle) || !read32(e + kEntryState, &state)) return true;
        if (handle == 0xFFFFFFFF || chr_of_handle(handle) != chr) continue;
        if (state == 1 || state == 3 || state == 4) return true;
    }
    return false;
}
Made g_made[kSlots];

}  // namespace

std::wstring local_name() {
    const uintptr_t pgd = game::player_game_data();
    return pgd ? read_name(pgd + kNameOffset) : std::wstring();
}

uintptr_t remote_record(int slot) {
    const uintptr_t gdm = game::game_data_man();
    uintptr_t data = 0;
    if (slot < 0 || slot >= remote_slots() || !gdm || !read_ptr(gdm + kRemoteData, &data) || !data) return 0;
    return data + static_cast<uintptr_t>(slot) * kRemoteSize;
}

std::vector<Remote> remotes() {
    std::vector<Remote> out;
    const uintptr_t gdm = game::game_data_man();
    uintptr_t data = 0, state = 0;
    if (!gdm || !read_ptr(gdm + kRemoteData, &data) || !data || !read_ptr(gdm + kRemoteState, &state) || !state) {
        return out;
    }
    for (const Node& n : slot_nodes()) {
        Remote r;
        r.slot = n.slot;
        const uintptr_t rec = data + n.slot * kRemoteSize;
        uint32_t used = 0;
        if (!read32(rec + kRemoteUsed, &used) || used == 0xFFFFFFFF) continue;
        r.name = read_name(rec + kNameOffset);
        uint8_t st = 0;
        r.data_ready = read8(state + n.slot, &st) && st == 0x1F;
        r.chr = find_player(n.member);
        r.steam_id = member_steam_id(n.member);
        out.push_back(r);
    }
    return out;
}

void tick(bool active, PeerState (*peer)(uintptr_t chr, const std::wstring& name, uint64_t steam_id)) {
    const bool loading = game::loading() || !game::in_game();
    if (loading) {
        g_was_loading = true;
        for (uintptr_t& c : g_removed) c = 0;
        for (Made& m : g_made) m = Made{};
        for (int& d : g_deferred) d = 0;
        for (Stuck& s : g_stuck) s = Stuck{};
        return;
    }
    if (g_was_loading) {
        g_was_loading = false;
        g_loaded_at = now();
    }
    if (active) keep_number();  // every frame: a joiner's request can come at any moment
    if (!active || now() - g_loaded_at < kAfterLoad || now() - g_last_check < kCheckEvery) return;
    g_last_check = now();
    const int state = game::session_state();
    if (!(state == 3 || (state == 6 && game::join_step() == kJoinInWorld))) return;

    const std::vector<Node> nodes = slot_nodes();
    ask_stuck(nodes, state == 6);
    const std::vector<Remote> list = remotes();
    // A slot with no player record (its player left) starts over: the same player back with another character can get
    // the same address, and the old record's death counts then made it a dead copy to rebuild. On 2026-11-30 damn_vix
    // left as "mr" and came back 24 s later as "Zofrea" at 0CADE700 again: "still in use by the party: not rebuilt"
    // ten times in 2.5 s (held off only because the party was reading the character).
    {
        bool present[kSlots] = {};
        for (const Remote& r : list) {
            if (r.slot >= 0 && r.slot < kSlots) present[r.slot] = true;
        }
        for (int s = 0; s < kSlots; ++s) {
            if (!present[s]) g_made[s] = Made{};
        }
    }
    for (const Remote& r : list) {
        if (!r.data_ready || r.slot < 0 || r.slot >= remote_slots()) continue;
        if (now() - g_queued_at[r.slot] < kRequestGap) continue;
        uintptr_t member = 0;
        for (const Node& n : nodes) {
            if (n.slot == r.slot) member = n.member;
        }
        if (!member) continue;
        const PeerState ps = peer ? peer(r.chr, r.name, r.steam_id) : PeerState{};
        char name[64];
        WideCharToMultiByte(CP_UTF8, 0, r.name.c_str(), -1, name, sizeof(name), nullptr, nullptr);
        if (g_removed[r.slot] && (!r.chr || now() - g_removed_at[r.slot] >= kRemoveLinger)) g_removed[r.slot] = 0;
        if (!r.chr || r.chr == g_removed[r.slot] || being_removed(r.chr)) {
            if (r.chr) continue;  // the old character is on its way out
            if (waiting(member)) continue;
            // Only once they stand in the world again. After a team wipe the guest's game asked for the host's
            // character while the host was still loading after its own death: it came out invisible and could be
            // walked through, and stayed so after the host was back (2026-10-17 test). A living load (a Homeward Bone,
            // bonfire travel) or a cutscene is waited out the same way: they report it (1.5.0, Grok dcb9359e), and
            // no time limit applies, as no character of theirs stands anywhere meanwhile.
            if (ps.known && !ps.invader && (!ps.alive || ps.away)) {
                const int why = ps.alive ? 3 : 1;
                if (g_deferred[r.slot] != why) {
                    g_deferred[r.slot] = why;
                    if (ps.alive) {
                        LOG_INFO("[coop] %s's character is missing: it is created once they are back in the world "
                                 "(they load or watch a cutscene: event animation %d)", name, ps.event_anim);
                    } else {
                        LOG_INFO("[coop] %s's character is missing: it is created once they are back in the world", name);
                    }
                }
                continue;
            }
            // Nor while they still get up at their bonfire (event animation 6950 after a respawn) or hold another
            // event animation: the character made then could be walked through and showed none of their attacks
            // for as long as it lived (the host's copy on the guest, made 2.3 s after the host stood again,
            // 2026-10-19 twice). Made anyway 20 s after they stood, an event animation or not.
            if (ps.known && !ps.invader && !ps.settled && ps.up_for < 20.0) {
                if (g_deferred[r.slot] != 2) {
                    g_deferred[r.slot] = 2;
                    LOG_INFO("[coop] %s's character is missing: it is created once they are up (event animation %d)",
                             name, ps.event_anim);
                }
                continue;
            }
            if (g_deferred[r.slot] == 2) {
                LOG_INFO("[coop] %s is up %.1f s after standing again (event animation %d)", name, ps.up_for,
                         ps.event_anim);
            }
            g_deferred[r.slot] = 0;
            if (push_waiting(member)) {
                g_queued_at[r.slot] = now();
                LOG_INFO("[coop] %s's character is missing: asked the game to create it again", name);
            }
            continue;
        }
        // An invader's character missing after our own load (we died and respawned) is asked for like anyone's:
        // the host and the guests saw no invader after their respawn (2026-10-16/17 invasions, 1.0.0 players).
        Made& made = g_made[r.slot];
        if (made.chr != r.chr || (ps.known && made.peer != ps.id)) {
            made = Made{};
            made.chr = r.chr;
            made.peer = ps.known ? ps.id : 0;
            made.deaths = ps.deaths;
            made.death_events = ps.death_events;
            // Made while its player was dead or loading, it shows them as they were then: rebuilt once they are
            // back, as after a death.
            made.seen_dead = ps.known && ps.dead;
        }
        if (hp(r.chr) <= 0) made.seen_dead = true;
        // The party can hold the character dead (state 2 or 5) after its HP came back from a moment at 0 between two
        // of these checks: an invader's Death Knell to a summon sign by a load (their game frees its character and
        // makes it again) showed 0 HP here for half a second, the party entry went to 5 and stayed there, and the
        // invader was a dead copy without their phantom glow, gone from sight, for the rest of the invasion while
        // alive in their own game (2026-11-07 13:31, host and guest).
        const int state = party_state_of(r.chr);
        if (!made.entry_seen) {
            made.entry_seen = true;
            made.entry_state = state;
        }
        const bool entry_dead = state == 2 || state == 5;
        const bool was_dead = made.entry_state == 2 || made.entry_state == 5;
        if (entry_dead && !was_dead) made.seen_dead = true;
        if (!entry_dead) made.entry_state = state;  // alive again: a later dead entry counts
        // A death shows as 0 HP here, a dead party entry, a higher death count, or the player's own death message (the
        // copy's HP is not always seen at 0 in the 1 s checks).
        const bool counted = (ps.known && made.deaths >= 0 && ps.deaths > made.deaths) ||
                             (ps.known && made.death_events >= 0 && ps.death_events > made.death_events);
        const bool died = made.seen_dead || counted;
        if (made.deaths < 0) made.deaths = ps.deaths;
        if (made.death_events < 0) made.death_events = ps.death_events;
        if (!died) continue;
        // An invader who really dies goes home (or spectates a standing invader, still dead to us): no rebuild for
        // them. A copy held dead while its invader never died is their own load (above): rebuilt as a co-op player's.
        if (ps.invader && counted) continue;
        // Their character here died. Rebuild it once that player reports being alive (they respawned) and the
        // party is done with it; a character no player can be matched to stays as it is. The old character goes
        // first; a later check finds the slot empty and asks for the new one, which then takes the same slot.
        if (!ps.known || !ps.alive || ps.away) continue;
        if (party_reads_character(r.chr)) {
            static int told = 0;
            if (++told <= 10) LOG_INFO("[coop] %s's character is still in use by the party: not rebuilt", name);
            continue;
        }
        if (remove_character(r.chr)) {
            g_removed[r.slot] = r.chr;
            g_removed_at[r.slot] = now();
            made = Made{};
            g_queued_at[r.slot] = now() - kRequestGap;  // the new character on the first check that finds the slot empty
            LOG_INFO("[coop] %s is back after %s: their character is created again", name,
                     ps.invader ? "a load (an invader's copy held dead)" : counted ? "dying" : "being held dead");
        }
    }
}

}  // namespace coop::party
