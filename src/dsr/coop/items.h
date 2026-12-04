// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#pragma once

// The seamless co-op items (goods 389000-389008), as in Remastered Seamless Co-op, and Prepare to Co-op's own (1.5.0:
// the Death Knell, knell.cpp; the Bloody Mary; the Vigil Soapstone): extra EquipParamGoods rows
// served by the goods param getter, their texts through the FMG hook, whether they can be used decided in the
// game's own item check (0xEADCA0), and their effect caught in PlayerIns::UseGoods. They behave like any other
// item: equipped to a quick slot, used with the item animation, refused (greyed out) when not usable.

#include <cstdint>
#include <string>
#include <vector>

namespace coop::items {

enum Id : int32_t {
    kHost = 389000,       // Blessed Eye Orb: create a session
    kJoin = 389001,       // Crystal Eye Orb: join a session
    kInvade = 389002,     // Chaos Eye Orb: invade a session
    kLeave = 389003,      // Abyssal Eye Orb: leave (guest) or disband (host)
    kRules = 389004,      // Ominous Tome: host changes the world rules
    kTaunt = 389005,      // Dried Fingers: host taunts invaders into joining
    kInfection = 389006,  // Cursed Pendant: curses one's own world (offline or hosting)
    kBlossom = 389007,    // Crimson Blossom: death debuff counter (key item, never used)
    kParchment = 389008,  // Parchment of Deliverance: retired (see retired_tick); its row stays for saves holding one
    kKnell = 389009,      // Death Knell (1.5.0): go to another co-op player, for a soul level (knell.cpp)
    kBloody = 389010,     // Bloody Mary (1.5.0): the session's deaths strengthen its enemies (key item, never used)
    kVigil = 389011,      // Vigil Soapstone (1.5.0): a summon sign where one stands, for the others' Death Knells
    kFirst = kHost,
    kLast = kVigil,
};

// The Parchment's yes/no dialog (event text FMG id), kept in its row; the item is no longer usable.
constexpr uint32_t kParchmentDialog = 93129700;

bool install();

// Inventory (the local player's).
int count(int32_t goods_id);
// The key items held (goods in the inventory's key range, ids in slot order).
std::vector<int32_t> key_items();
// The key items in the own world's key array: the same as key_items() at home; in another player's world, the
// keys of our own world, which the game keeps apart (see keep_key_for_home).
std::vector<int32_t> own_key_items();
// The key items in use are another world's: the inventory reads the visit key array (+0x11C), which MoveMapStep
// switches in for a load in another player's world (0x51C520 with clear 1), not the own world's (+0x114). False at
// home and without a player.
bool keys_are_visit();
// A key item a co-op guest may carry in the host's world when the host's world has it too: one that opens the way
// and that no event takes back (the keys, the Master Key, the Peculiar Doll, the boxes, the Rite of Kindling).
// Not the Embers, Lord Souls or the Lordvessel, which the world takes from the player who hands them over.
bool travel_key(int32_t goods_id);
// The inventory's key-range header and the ids in the own-world key array, for the log (diagnostic).
std::string key_layout();
// In another player's world: writes a key item into the own world's key array too, so the trip home keeps it.
// True when it is there (already or now); false at home (nothing to do) or when it could not be added.
bool keep_key_for_home(int32_t goods_id);
// Straight into the inventory, without the "items obtained" box (see kInventoryAdd). False when nothing was added
// (no character, or the inventory refused the stack).
bool give(int32_t goods_id, int n);
// The game's own item-get window (the one its awards and pickups use: category 0 weapon, 0x10000000 armor,
// 0x20000000 ring, 0x40000000 goods), with the pickup sound. Only shows the item; give it first. False when the
// window's queue is not there (no character loaded).
bool show_obtained(uint32_t category, int32_t id, int n);
// The same, once the player stands in the world with no menu or dialog open (a rest's gifts, a death's Crimson
// Blossom, an invasion's reward). Game thread.
void announce(uint32_t category, int32_t id, int n);
constexpr uint32_t kGoodsCategory = 0x40000000;
// The Estus Flask's charges: the full flask's count, 0 for the empty flask, -1 without one.
int estus_charges();
// Gives the flask exactly this many charges (1 up to its maximum), the empty flask turned into the full one as the
// bonfire's refill does. False when there is no flask or the game did not take it.
bool set_estus_charges(int charges);
void remove_all(int32_t goods_id);
// Takes `n` of an item (not a key item) out of the carried inventory: the stack's quantity goes down by n, as the
// game's own use takes one, and the slot goes only with the last of them. Returns how many went (0 when none was
// held).
int take(int32_t goods_id, int n);
// A spell's "usable in multiplayer" (MagicParam enable_multi, which the game's spell check 0xEAD7C0 reads). Lives in
// the loaded params only: the game's own value comes back with the next start. False when the row is not found.
bool set_magic_multi(int32_t magic_id, bool on);
// A bonfire rest: every co-op item except the Crimson Blossom, the Bloody Mary and the retired Parchment that is not
// in the inventory (one each). Checked at every rest, so a character brought over from an earlier save gets them too.
void grant_missing();
// Per frame, game thread: once the player stands in the world again, shows what announce() was given; and takes the
// retired Parchment of Deliverance out of the carried inventory (retired_tick).
void tick();

// Decides use for the local player: -1 the game's own rules, 0 refused, 1 allowed, 2 allowed if the game's
// own rules allow it too, 3 the game's own rules without the goods row's disable_offline bit (Remastered: the game runs
// offline, D64; for the items Prepare to Co-op gives a use), 4 as 3 and also without their multiplayer test (the row
// read with enable_multi set: every other rule of the row stands).
void set_can_use(int (*fn)(int32_t goods_id));
// Runs a used item's effect for the local player. Return true to skip the game's own effect.
void set_use_handler(bool (*fn)(int32_t goods_id));
// Diagnostics: the co-op's part of an item's use (the use handler), without the game's own.
bool test_use(int32_t goods_id);
// Diagnostics: the item check as the game makes it for the player's quick item, through our hook (the co-op's answer
// and the game's own rule): 1 usable, 0 not, -1 no character.
int test_can_use(int32_t goods_id);
// Text of the Parchment dialog.
void set_dialog_text(const wchar_t* (*fn)());

}  // namespace coop::items
