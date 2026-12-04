// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#pragma once

// Cross-play, the Remastered half (ds1sc-re/remastered-port/crossplay-design.md, decisions D1-D3, D36-D49): every
// conversion between PTDE's and Remastered's session frames happens here. Only canonical frames cross between the
// games: one PTDE session frame [u32 type][u32 size][PTDE-layout payload], plaintext, in a GameFrame (protocol.h).
//
// Two parts:
//  * Translator: pure functions over bytes (no game memory), per type: pass, convert, remap, drop (counted and
//    logged), synthesise. What it needs of the world comes through World; tests/dsr/crossplay_test.cpp runs it.
//  * The runtime (this build only): the API session.cpp calls (peer_game, peer_gone, on_game_frame,
//    set_frame_sender, from_game, drain_to_game) and the game-side values the Translator asks for.

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace coop::crossplay {

// The version of this build's translation tables (Hello `xplay`, D48). Bump when crossplay_tables.inc or a
// conversion changes what crosses.
constexpr uint16_t kXplay = 2;  // 2: type 18 converted (D36)

// A session frame of either game: its type and payload.
struct Frame {
    uint32_t type = 0;
    std::vector<uint8_t> data;
};

// What the translation needs of this game's world; the runtime fills it, tests fake it.
struct World {
    // Map id (area << 24 | block << 16) of world block `block` (the world's block list: net handles carry it,
    // (handle >> 11) & 0x1F), or 0 when unknown or not a map block. Null: unknown for every block.
    std::function<uint32_t(int block)> map_of_block;
};

// What the Remastered build keeps per PTDE peer.
struct Peer {
    bool host = false;      // this PTDE peer hosts the game session we are in
    int gait = -1;          // PTC kGait (0..3) of its player, -1 not seen yet (type 1 +0x18, D37)
    int number = -1;        // its player number (PlayerIns +0x410 on its game; section 6.4), for type 34 <-> 76
    bool number_given = false;  // the number came in the type 5 our host sent it (its type 6 then does not override it)
    int pgd111 = -1;        // its PlayerGameData +0x111 / +0x112 carried by PTC (type 6 +0x50/+0x51, D38); -1 unknown
    int pgd112 = -1;
    bool sent_68 = false;   // the synthesized type 68 went to our game (section 4.1)
    uint32_t pickup = 0xFFFFFFFFu;  // type 42 subtype 5: the floor item our game asked this host for
    // Type 58/59 toward PTDE: held until every entry the 58 announced arrived, to drop Remastered-only SpEffects and
    // keep the count right.
    bool sp_holding = false;
    uint32_t sp_count = 0, sp_time = 0, sp_seen = 0;
    std::vector<uint32_t> sp_entries;
};

// The local Remastered player's values for Remastered-only fields a PTDE frame lacks (D38: never blind zeros).
struct Local {
    int number = -1;          // our player number (PlayerGameData +0x10), for type 76 -> 34
    uint8_t pgd119 = 0, pgd11a = 0;   // fallback for type 6 +0x50/+0x51 while the peer's are unknown
    uint32_t pgd11c = 0;      // type 6 +0x54
    uint8_t b5c = 0;          // type 6 +0x5C
};

enum class Verdict { Ok, Drop };

// One translation's result: frames for the destination, and frames answered here as if the other side sent them
// (a 74 for our game's 75 to a PTDE peer).
struct Out {
    std::vector<Frame> frames;
    std::vector<Frame> replies;
};

class Translator {
public:
    explicit Translator(World world = {}) : world_(std::move(world)) {}
    void set_world(World world) { world_ = std::move(world); }

    // A frame our Remastered game sends to the PTDE peer `peer` -> canonical PTDE frames.
    Verdict to_ptde(const Frame& in, Peer& peer, const Local& local, Out& out, const char** why);
    // A canonical PTDE frame from the PTDE peer `peer` -> Remastered frames for our game.
    Verdict to_dsr(const Frame& in, Peer& peer, const Local& local, Out& out, const char** why);

    // Index maps (crossplay_tables.inc). kind 0 enemy place, 1 object index, 2 collision index; -1: no such part.
    static int remap_index(uint32_t map_id, int kind, int index, bool to_dsr);
    // A net handle ((block & 0x1F) << 11 | place) in place; false: the character does not exist in the other game.
    bool remap_net(uint32_t* handle, bool to_dsr) const;
    // A character handle (0x10000000 | block << 14 | place) in place; false as above.
    bool remap_chr(uint32_t* handle, bool to_dsr) const;
    // Type 47 PC of `event` (D39): the other game's PC, or -1 (drop).
    static int map_pc(uint32_t event, int pc, bool to_dsr);
    static bool speffect_in_ptde(uint32_t id);
    static bool bullet_in_ptde(uint32_t id);
    // An entity id PTDE's maps have too (false for the parts only Remastered's MSBs hold; negative ids: none).
    static bool entity_in_ptde(int32_t id);
    // Type 35 toward Remastered: the request's source its receiver checks (section 3.6).
    struct Sp35From {
        int32_t atk, bullet, slot;
    };
    static Sp35From sp35_source(uint32_t id);

    // PTC's own messages that name enemies by their place in their block or floors by their place among its
    // collisions (crossplay-design.md section 8): kNear, kHurtList, kDeadList, kEventLead, kNpcPhantoms, kNpcSummons,
    // kBulletAim, the floor of kInfo (InfoMore5), kSign (SignFloorMsg) and kItemDrop (its entry's), and the ones that
    // name a part or a bullet only Remastered has (kAnimDone, kEventLead, the NPC lists, kBulletAim), and those that
    // name a bonfire or the warp list (kState: ptde_bonfire; kBonfireLit, kBonfireKindle and kBonfires by its object:
    // left out; kHostWorld: its warp list's 21st entry left out; kWelcome, kHomeward, kCutFollow, kBonfireWarp and
    // kTravel pass as they are: the PTDE build stands its player at Remastered's own bonfire, crossplay.cpp).
    // ptc_remaps: the message type is one. ptc_message: `msg`
    // (the whole message, protocol.h Header first) rewritten in place for the other game; a list leaves out the
    // enemies (or bonfires) that game lacks (counted in `left_out`), a floor it lacks becomes none. Drop: the
    // message's one enemy, bullet or bonfire is one the other game lacks, or the message does not read.
    static bool ptc_remaps(uint8_t type);
    // A bonfire (warp id) as a PTDE game knows it: Remastered's own Catacombs bonfire 1302962 is named as 1302960
    // (ptc_message does this toward PTDE in kState, the host's last bonfire); any other id is returned.
    static int32_t ptde_bonfire(int32_t bonfire);
    Verdict ptc_message(std::vector<uint8_t>& msg, bool to_dsr, const char** why, int* left_out = nullptr) const;

    // Floor item entries seen (type 42 subtypes 3/4) by handle: the PTDE layout's 0x90 bytes and Remastered's 12 more.
    struct Entry {
        uint8_t ptde[0x90];
        uint8_t extra[12];
        bool has_extra;
    };

private:
    Verdict handles_u32(Frame& f, uint32_t first, uint32_t stride, bool to_dsr, const char** why) const;
    Verdict handle_u16(Frame& f, uint32_t at, bool to_dsr, bool required, const char** why) const;
    uint32_t floor_item_id(uint32_t id, bool to_dsr) const;
    Verdict control_list(Frame& f, bool to_dsr, const char** why) const;
    Verdict npc_summon(Frame& f, bool to_dsr, const char** why) const;
    Verdict type53(Frame& f, bool to_dsr, const char** why) const;
    Verdict type15(Frame& f, bool to_dsr, const char** why) const;
    Verdict type40(Frame& f, bool to_dsr, const char** why) const;
    Verdict type41(Frame& f, bool to_dsr, const char** why) const;
    Verdict type42(const Frame& in, Peer& peer, Out& out, bool to_dsr, const char** why);
    Verdict type47(Frame& f, bool to_dsr, const char** why) const;
    Verdict sp_hold(const Frame& in, Peer& peer, Out& out, const char** why) const;

    World world_;
    std::map<uint32_t, Entry> entries_;
};

// Drops, counted per (direction, type, reason) for the log.
struct DropCount {
    bool to_ptde;
    uint32_t type;
    std::string why;
    uint64_t count;
};
void note_drop(bool to_ptde, uint32_t type, const char* why);
std::vector<DropCount> drop_counts();

// ---------------------------------------------------------------- runtime (session.cpp calls these)
// How a GameFrame leaves: session.cpp wraps `frame` (one canonical frame) in GameFrameMsg{game, kind 0, sub, flags}.
using FrameSender = bool (*)(uint64_t to, const uint8_t* frame, uint32_t size, bool reliable);
void set_frame_sender(FrameSender fn);
// Hello seen (protocol.h Game), and a peer gone from the session (left, dropped, or removed).
void peer_game(uint64_t peer, uint8_t game);
void peer_gone(uint64_t peer);
// The PTDE peer that hosts our game session (Welcome's game kind), or 0.
void set_ptde_host(uint64_t peer);
// A kGameFrame from a PTDE peer (any thread): data = one canonical frame. Queued for drain_to_game.
void on_game_frame(uint64_t from, uint8_t game, uint8_t kind, uint8_t sub, uint8_t flags, const uint8_t* data,
                   uint32_t size);
// Game thread (sess's pump): every queued frame translated, handed to `deliver` as one Remastered session frame from
// `from` (kind 0 data), in arrival order; replies first.
void drain_to_game(const std::function<void(uint64_t from, const uint8_t* frame, uint32_t size)>& deliver);
// Game thread (sess's send detour, kind 0 to a PTDE peer): our game's frame translated and sent. Answers made here
// for our game (a 74 for a 75) go to `reply` as frames from `to`. True when the game should see the send as done.
bool from_game(uint64_t to, const uint8_t* frame, uint32_t size,
               const std::function<void(uint64_t from, const uint8_t* frame, uint32_t size)>& reply);
// PTC's kGait and PlayerGameData bytes of a PTDE peer (session.cpp, from its Info), for type 1 and type 6.
void peer_gait(uint64_t peer, int gait);
void peer_pgd(uint64_t peer, uint8_t b111, uint8_t b112);
void peer_number(uint64_t peer, int number);
// The world's block -> map lookup for net handles. The runtime starts with our game's (WorldRes's block list and
// block states, rules.h block_map_id / map_in_use); set_world replaces it.
void set_world(World world);
// session.cpp: PTC's own message to (`to_ptde`) or from the player `peer` (Translator::ptc_message), only when that
// player runs PTDE: rewritten in place for the receiving game. False: nothing of it is for that game (not sent, or
// not taken). Players of our own game get and give every message as it is.
bool ptc_message(uint64_t peer, bool to_ptde, std::vector<uint8_t>* msg);
// Per frame on the game thread: drop counts to the log once a minute.
void tick();
bool is_ptde_peer(uint64_t peer);

}  // namespace coop::crossplay
