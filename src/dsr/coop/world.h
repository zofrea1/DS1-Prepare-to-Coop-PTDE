// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#pragma once

// World rules of seamless co-op that are not about the session itself: bonfire rests (the world resets for
// every player), limbo (when spectate.cpp cannot hold a death during a boss fight or an invasion, the respawn
// waits for the fight to end), the respawn after a team wipe (it waits until every game can reload at once:
// session::team_respawn_wait), enemy scaling per player and the optional death debuff (Crimson Blossoms). The
// SpEffects these use are Remastered Seamless Co-op's extra SpEffectParam rows, served by the SpEffect param getter.

#include <cstdint>
#include <vector>

namespace coop::world {

struct Config {
    bool death_debuffs = false;
    int enemy_health = 50, enemy_damage = 0, enemy_posture = 35;
    int boss_health = 150, boss_damage = 0, boss_posture = 40;
};

bool install();
void configure(const Config& cfg);
// The Bloody Marys of the session (0..5; the host's count, session.cpp): each raises the enemies' health by a third of
// the per-player enemy health scaling, the bosses' by an eighth of the boss scaling, on top of the players' scaling.
void set_bloody(int count);
int bloody();
// A guest in a host's world scales the enemies with the host's settings (null: our own INI's again). The six are
// enemy health, damage, posture, then boss health, damage, posture, in percent per extra player.
void set_host_scaling(const int* scaling);
void tick();
// A boss's defeat flag (every common event 970's first parameter).
bool boss_defeat_flag(int id);
// What goes home with a co-op guest who was in the session when it happened (world.cpp: bosses, the named world
// events, a map's world flags; not the Firelink Altar and the Kiln, the NPCs' questlines or event state).
bool goes_home_witnessed(int id);
// A map's own world flag that goes home when witnessed (doors, gates, lifts, shortcuts, one-time enemies).
bool world_progress_flag(int id);
// A named world event (the bells, Sen's gate, New Londo's drain, Anor Londo's darkness, the Firekeepers' deaths), and
// its name for the log (null for any other flag).
bool world_event_flag(int id);
const char* world_event_name(int id);
// An NPC's death among them: the state range [lo, hi] cleared at home before the dead flag is set.
bool world_event_clears(int id, int* lo, int* hi);
// An NPC's dead flag (each map's death events); its state range (either may be null).
bool npc_death_flag(int id, int* lo, int* hi);
// What a world event needs in a world that takes it home (set there too); their count.
struct WorldEventNeed {
    int flag;
    int clear_lo, clear_hi;  // an NPC's state flags cleared before `flag` is set (0: none)
};
struct WorldEventNeeds {
    int flag;
    WorldEventNeed needs[4];
    int count;
};
int world_event_needs(int id, const WorldEventNeed** needs);
// Our game's scripts handle the defeat of the boss whose entity is `entity` (Handle Boss Defeat, 2003[12]): the souls
// our game pays next are that boss's (own_boss_souls).
void boss_defeat_handled(int entity);
// Our game is about to pay a boss's souls (its clear bonus, rules.cpp clear_bonus_goes). False: that boss's souls
// were paid here from another player's game already (this is our game's late payment of them): skip it.
bool own_boss_souls(int souls);
// Another player's game paid the souls of the boss whose defeat flag is `flag` (kBossSouls): ours if our game does
// not pay them itself.
void remote_boss_souls(int souls, int flag);
// Our game paid a boss's souls: tell the others (session.cpp), with the boss's defeat flag.
void set_boss_souls_listener(void (*fn)(int souls, int flag));
// The host's world state was written in at once: the defeat flags read next are a new baseline.
void defeat_rebase();

// Session state the rules depend on.
void set_session(bool active, bool invader, bool invader_present);
void set_players(int coop_players);       // players sharing the host's world, invaders not counted
// VicinityScaling (1.5.0, the host's decides): each enemy is scaled for the co-op players whose games run it (the
// others' lists, session::near_count, and ours), not for everyone in the session.
void set_vicinity(bool on);
// Our list for the others' vicinity scaling: the net handles of the living enemies our game ran in the last 10 s, or,
// while our death waits (spectate::holding), the ones it ran when the view began. Sorted. Empty while we load, invade,
// or play outside a session.
void near_handles(std::vector<uint16_t>* out);
void set_everyone_dead(bool all_dead);    // every other player is dead too
// A local rest at a bonfire: `before` runs before the game's own rest (items), `fn` after it (tell the others).
void set_rest_handler(void (*fn)());
void set_before_rest_handler(void (*fn)());
// The local player died (in a session).
void set_death_handler(void (*fn)());
// How many Crimson Blossoms the player carries (the death debuff's strength).
void set_blossom_counter(int (*fn)());
// Takes every Crimson Blossom out of the inventory: besides our own rest, another player's rest and a death whose
// reload starts the world over (a team wipe) wither them, and the health the debuff took comes back.
void set_blossom_wither(void (*fn)());
// Adds one Crimson Blossom (up to five; coop.cpp): true when one was added. A death that keeps the world costs one,
// when its respawn warp goes (keep_dead_on_reload).
void set_blossom_give(bool (*fn)());
// The Death Knell's price (1.5.0): one Crimson Blossom more, as a death gives one (with DeathDebuffs off too; not for
// an invader). True when one was added.
bool give_knell_blossom();
// The Crimson Blossoms we hold (with the ones a load in another world took, which come back).
int blossoms_held();
// A bonfire rest: take off every death-debuff effect immediately. The inventory clear is separate.
void clear_death_debuff();
// Another player rested: reset this world (enemies respawn), wither the Crimson Blossoms, end limbo.
void remote_rest();
// The session is over for us (a guest back home, a host who closed the world): the Crimson Blossoms wither at once,
// or as soon as we have a character again.
void session_over_blossoms(const char* why);

// Bonfire kindling shared from the host's world (see world.cpp, "our own world's bonfires").
struct BonfirePoints {
    int32_t object;
    int16_t a, b;   // the entry's points (+8) and the network's (+0xA)
    uint8_t level;  // its level (+0xE)
    uint8_t pad[3];
};
constexpr uint32_t kBonfireBytes = sizeof(BonfirePoints);
constexpr uint32_t kMaxBonfires = 100;
// The host: our table, BonfirePoints each.
std::vector<uint8_t> bonfire_points();
// The host: our table changed since the last call (a light, a Kindle, a rest's reset).
bool bonfires_changed();
// A co-op guest: the host's table (its kindling is ours while we are in its world; ours comes back at home).
void set_host_bonfires(const uint8_t* data, uint32_t size);
// This bonfire is lit in our game (any points or level).
bool bonfire_lit(int object);
// A bonfire lit during this visit (by us, or by another player for everyone): lit at home too, unkindled.
void note_lit_here(int object);
// A guest: we kindled this bonfire in the host's world (our game added its points; the host's answer follows).
void note_own_kindle(int object);
// The host: a co-op guest kindled this bonfire of our world (their humanity): 10 points here, in our game's limits.
bool kindle_for_guest(int object);

bool boss_fight();
// The co-op scaling of this enemy's health is in place in this game (or none is wanted): its max HP is the scaled
// one, so health given as a share of it comes out right.
bool scale_ready(uintptr_t chr);
bool local_dead();
// The special effect `id` is on the character.
bool has_effect(uintptr_t chr, int id);
// The death we are in is part of a team wipe: every co-op player fell and the world starts over (session::wipe_reload),
// or we invade and every invader of the world fell, at least two of us (session::invader_team_fell, 1.7.0).
bool team_wipe_death();
// A menu or dialog is open (the bonfire menu and its shops included). The game never starts a load under one: our
// own loads wait for it to close.
bool menu_open();
// This game reloads after a lost boss fight (a rest while its boss was awake) and is waiting to do it.
bool reset_pending();
bool in_limbo();
// The host's trip home reached us while we are down: a respawn waiting in limbo goes now, and limbo does not hold
// again until we live (spectate::trip_release for a held death).
void trip_release();
// Shared light: the local player's own light (0x08 Cast Light or the Sunlight Maggot, 0x10 the Skull Lantern;
// 1.0.0 sent bits 0 to 2, which are ignored), and showing the other players' lights on their characters here.
struct RemoteLight {
    uintptr_t chr;  // the player's character in our world (the session's match)
    int mask;
};
int local_lights();
void share_lights(const std::vector<RemoteLight>& peers);
// PlayerLights ([PrepareToCoop], on by default, the Co-op page): every other player's character (co-operators and
// invaders, not NPC summons) drawn as a human or hollow keeps the plain player light the game gives only ours, live.
void set_player_lights(bool on);
bool player_lights();
// PhantomLights (2.8.0, on by default, the Co-op page): the same for another player drawn as a phantom (white, gold,
// blue, red, black or dark), live.
void set_phantom_lights(bool on);
bool phantom_lights();
// Diagnostics: the plain light on every character but ours (stress test of the light's cost).
void set_lights_everyone(bool on);
// Diagnostics (`plights own 0|1`): our own light put out under Chameleon (on) or left to the game (off).
void set_own_chameleon_light(bool on);
bool own_chameleon_light();
// Diagnostics: lights refreshed on other characters since the last call.
long take_lights_given();

// Our character's return-to-bonfire state (stateInfo 16: the Homeward Bone's, the Darksign's and the Homeward
// miracle's effects) is about to send us to our last bonfire. `fn` returns true to stop the game's own warp. False
// when that call could not be hooked (`fn` is never asked).
bool set_homeward_state_handler(bool (*fn)());

// Warps that must not wait in limbo (going home, following the host).
void warp_now(int map, int point);
void bypass_limbo(bool on);

// Puts SpEffectParam row `id` on a character as this game's own effect (not sent to the other players; see apply in
// world.cpp). False when the game refused it.
bool apply_own_effect(uintptr_t chr, int id);

}  // namespace coop::world
