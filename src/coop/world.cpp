// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#include "world.h"

#include "deadlist.h"
#include "farenemies.h"
#include "game.h"
#include "hook.h"
#include "log.h"
#include "netrate.h"
#include "motion.h"
#include "rules.h"
#include "session.h"
#include "spectate.h"
#include "text.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace coop::world {

static void reset_after_rest(const char* who);  // a rest after a lost boss fight (below)

namespace {

// ---------------------------------------------------------------- addresses
constexpr uint32_t kSpEffectGetter = 0x00D1B650;  // edi = id, push out {id, row}; ret 4
constexpr uint32_t kRequestRegene = 0x00D5D820;   // Lua Util_RequestRegene(bonfire): a rest; stdcall
constexpr uint32_t kWarpKick = 0x00D62930;        // Lua WarpNextStageKick: performs a requested warp
constexpr uint32_t kRemoveEffectNode = 0x00DC0960;  // eax = node, push 1, push controller; ret 8
constexpr uint32_t kWorldChrManVar = 0x0137D644;
constexpr uint32_t kWorldReset = 0x2CC;            // WorldChrMan: 0 -> 1 respawns the world's enemies
constexpr uint32_t kMenuManVar = 0x013786D0;       // boss gauges: handles at +0xF64 and +0xF78 (-1 none)
constexpr uint32_t kEnemyVtable = 0x0118979C;      // EnemyIns
constexpr int kApplySlot = 125;                     // ChrIns::ApplySpEffect(id, source, 0, 1,1,1, own)
constexpr uint32_t kPoiseSum = 0x00DBF700;         // eax = a character's SpecialEffect: the poise they add (xmm0)
constexpr uint32_t kOwnPoiseSlot = 0x160;           // ChrIns vtable: own poise (EnemyIns: NpcParam +0x118), x87

// ---------------------------------------------------------------- our SpEffect rows
// Remastered Seamless Co-op's rows and ids: enemy and boss scaling for 1..5 extra players, and the death debuff
// for 1..5 Crimson Blossoms. SpEffectParam has the same 0x170-byte layout in both games. Sessions of more than six
// (MaxPlayers, players.cpp) go on with ids of our own for 6 and 7 extra players, and since 2.7.0 (64 players) for 8
// to 63 (kScaleEnemy3, kScaleBoss3).
constexpr int kScaleEnemy = 2147418000;   // + (players - 1), 0..4
constexpr int kScaleBoss = 2147418005;    // + (players - 1), 0..4
constexpr int kScaleEnemy2 = 2147418010;  // + (players - 7), 0..1
constexpr int kScaleBoss2 = 2147418012;   // + (players - 7), 0..1
constexpr int kScaleEnemy3 = 2147418100;  // + (players - 9), 0..55
constexpr int kScaleBoss3 = 2147418200;   // + (players - 9), 0..55
constexpr int kLevels3 = 56;              // extra players 8 .. 63
constexpr int kDebuff = 2147419000;       // + (blossoms - 1), 0..4
// 1.5.0: no other co-op player in the world but Bloody Marys held (only their part of the health).
constexpr int kScaleEnemy0 = 2147418014;
constexpr int kScaleBoss0 = 2147418015;
constexpr int kRow = 0x170;               // SP_EFFECT_PARAM_ST
constexpr int kMaxLevel = 63;             // extra players (players::kMaxPlayers - 1)
constexpr int kRows = 21 + 2 * kLevels3;  // 21..76 enemies at 8..63 extra players, 77..132 bosses
constexpr int kMaxBloody = 5;

Config g_cfg;
// One set of rows for each Bloody Mary count (0..5, see below): the rows of a count never change with the count, so an
// effect keeps the health it was given until we point it at another count's row (follow_count).
uint8_t g_row_sets[kMaxBloody + 1][kRows][kRow];
bool g_rows_ready = false;
void* g_fx_orig = nullptr;

int row_index(int id) {
    if (id >= kScaleEnemy && id < kScaleEnemy + 10) return id - kScaleEnemy;
    if (id >= kDebuff && id < kDebuff + 5) return 10 + (id - kDebuff);
    if (id >= kScaleEnemy2 && id < kScaleEnemy2 + 4) return 15 + (id - kScaleEnemy2);
    if (id == kScaleEnemy0) return 19;
    if (id == kScaleBoss0) return 20;
    if (id >= kScaleEnemy3 && id < kScaleEnemy3 + kLevels3) return 21 + (id - kScaleEnemy3);
    if (id >= kScaleBoss3 && id < kScaleBoss3 + kLevels3) return 21 + kLevels3 + (id - kScaleBoss3);
    return -1;
}

// The scaling effect for `level` extra players (1..kMaxLevel).
int scale_id(int level, bool boss) {
    if (level <= 5) return (boss ? kScaleBoss : kScaleEnemy) + level - 1;
    if (level <= 7) return (boss ? kScaleBoss2 : kScaleEnemy2) + level - 6;
    return (boss ? kScaleBoss3 : kScaleEnemy3) + level - 8;
}

// ---------------------------------------------------------------- the Bloody Mary (1.5.0)
// The second death debuff: every co-op player's death in the session gives everyone a Bloody Mary (up to five; the
// host counts them and tells its guests, session.cpp), and each raises the health of the world's enemies by a third
// of the per-player enemy health scaling and the bosses' by an eighth of the per-player boss scaling, on top of the
// scaling for the players present. It is part of our scaling rows' maxHpRate (1 + players x scaling + Marys x share),
// so it reaches every enemy as the scaling does.
//
// The game works a living character's max HP out every frame (its update, vtable +0x70, 0xE7E120 -> 0xE6C850, only
// while its HP is above 0): the base max times the maxHpRate of every effect in force, read from the effects' rows as
// they are then (0x468030). Beside it, +0x2F4 keeps the same product without the rows marked +0x160 bit 1; when that
// grows, the growth is added to the health (0xE688E0), and a smaller max cuts the health down to it (0x46DC20). So a
// count change only has to point a living enemy's effect at the row of the new count (node +0x2C): the game adds the
// growth to the health it has, a buff and not a heal, as an enemy the game does not update gets it when it updates it
// again. The first build applied each enemy's row again instead (2026-11-03 test): a new effect is not in force in its
// first frame (node +0x14 & 0x800C0003), so for a frame the enemy stood at its own max, its health cut down to it, and
// the next frame the whole scaling grew back onto it: a boss above its own max HP came back whole, and as the games did
// it at different moments their numbers parted; the host's HP report (0xE40FE0, SetHP with no death test) then gave a
// copy that had died in another player's game its health back, and it stood up again, without the weapons its death
// had put away. An enemy at 0 HP or whose death has run (chr+0x1FF bit 5; the revive at 0xE80470 clears it) keeps the
// row it has, so a count change touches no corpse's health in any game. Any rest or a team wipe takes the Marys away.
int g_bloody = 0;
// A guest's game takes an enemy's health from the host's report as the host's changes, cut to its own max: a report
// with the host's growth that came before this game's own growth was cut, and then the growth went on top of it (up
// to twice the growth). For a few seconds after a count change the health of such an enemy comes back down to the
// host's number, by no more than its growth. Only a report the host's game made after its own count change has its
// growth: one from before (the host's game had not grown its copy yet: far from the host, the host dying or about to
// load) cut whole enemies back by the growth, "70/70, the host's 53" and "2330/2330, the host's 1998" in the
// 2026-12-02 cross-play test. The host's count change comes after our last call of set_bloody that kept the count
// (session.cpp's team pass), so a report still the same as then is older than it, and it is left alone, as is any
// report while the host's game loads (its copies are made again).
struct Regrow {
    int max = 0;  // its max HP when we pointed it at the new count's row
    double at = 0;
    bool count = false;    // a Bloody Mary count change (else a player count change: retarget)
    int before = -1;       // count: the host's report at our last call of set_bloody before it (-1 none)
    bool known = false;    // ... and that report was read
};
std::map<uint32_t, Regrow> g_regrow;
// A guest: the host's report of each living enemy at our latest call of set_bloody that kept the count, and at the one
// before the count changed.
std::map<uint32_t, int> g_reports_now, g_reports_before;

// ---------------------------------------------------------------- state
bool g_active = false, g_invader = false, g_invader_present = false;
int g_players = 1;

// ---------------------------------------------------------------- scaling by vicinity (1.5.0)
// With the host's VicinityScaling an enemy is scaled for the co-op players whose games run it, not for everyone in the
// session: two players in the Undead Burg and two in the Catacombs each fight enemies scaled for two, where the whole
// world was scaled for four. "Runs it" is the test a kill's souls use (rules.cpp kill_reward_here): its update rate
// (chr+0xF4) is not -1, the rate WorldChrMan's pass gives a character whose map entity is not active. So an enemy
// around a player counts for that player, and one far away in a map their game still has loaded does not. Every game
// must give an enemy the same max HP (its health goes between the games as a number, and a share of a different max
// would part), so each co-op player's game sends every other game the list of the enemies it runs (session.cpp
// kNear, net handles: the same enemy in every game) and each game counts the same lists. The enemy's level (extra
// players) is the number of co-op players running it, ours included, less one, never above the session's. An
// invader's game counts the co-op players' lists and is never counted. A level change is made in place, as a player
// joining or leaving makes it (retarget, keep_share): the enemy keeps its share of health.
// An enemy we stop running stays on our list for kNearKeep, so one at the edge of what our game runs does not change
// its scaling as we step back and forth. While our death waits WorldChrMan's pass takes the teammate's character for
// ours, and what runs here is around them: our list stays as the view found it, where our body is. The Death Knell's
// view leaves the pass to our standing character: the list keeps following what runs around it. An enemy whose rate
// is fixed here only to be shown (around the teammate that view shows, spectate::view_pinned; around another player,
// EnemiesNearOtherPlayers' farenemies::shown_only) is updated here but not run here: never on our list (Grok review
// 2026-11-22: the fight the kneeling player watched was scaled for them too).
constexpr double kNearKeep = 10.0;
bool g_vicinity = false;
std::map<uint16_t, double> g_ran;  // net handle -> when our game last ran that living enemy
bool g_ran_frozen = false;         // we spectate: g_ran stays as the view found it

bool net_handle(uint32_t chr, uint16_t* out);
int enemy_level(uint32_t chr);
bool g_everyone_dead = false;
bool g_was_alive = true;
void (*g_rest_fn)() = nullptr;
void (*g_death_fn)() = nullptr;
void (*g_before_rest_fn)() = nullptr;
int (*g_blossom_count_fn)() = nullptr;
void* g_regene_orig = nullptr;
using CharFn = char(__cdecl*)();
CharFn g_warp_orig = nullptr;
bool g_bypass = false;
bool g_limbo = false;
bool g_team_hold = false;   // a team wipe or a lost fight's reload: our respawn waits for the others' (session)
bool g_reward_hold = false; // our respawn waits for a boss's rewards to come in this game (reward_pending)
const char* reward_pending();
bool g_team_asked = false;  // asked once per death: a second warp of the same death does not wait again
double g_death_at = 0;          // our death, or the end of its wait (spectating, limbo, the team); 0 while we live
double g_fell_at = 0;           // when we fell, for the death we are in
bool g_death_warp = false;      // this death's respawn warp was asked for
bool g_death_finished = false;  // finish_death ran for this death
bool g_return_cleared = false;  // finish_death cleared a stale return to the title for this death
bool g_rest_heard = false;
double g_limbo_since = 0;
bool g_trip_release = false;  // the host's trip home came while we were down (trip_release): no limbo until we live
std::map<uint32_t, int> g_scaled;  // EnemyIns -> applied effect id
// An enemy whose scaling changed, until the game has worked out its new max HP (scale_tick, keep_share).
struct Fill {
    int hp = 0, max = 0;  // its health and max HP before the change
    double at = 0;
    bool count = false;   // a player count change made in place (retarget), not a first scaling
};
std::map<uint32_t, Fill> g_fill_hp;
std::map<uint32_t, int> g_base_max;     // EnemyIns -> its max HP before our scaling (when first applied)
std::map<uint32_t, double> g_scaled_at; // EnemyIns -> when our scaling was first applied
std::map<uint32_t, int> g_forced_max;   // EnemyIns -> the max HP we wrote while the game did not update it
// An enemy whose max HP settle_max raised while our effect on it was not counted yet, until the game has updated it
// with the effect counted (first_update_tick).
struct FirstUpdate {
    int max = 0;  // the max HP we wrote
    int hp = 0;   // its health as last seen at that max
};
std::map<uint32_t, FirstUpdate> g_first_update;
double g_last_scale = 0;
int g_debuff_applied = 0;          // debuff effect id on the local player (0 none)
void (*g_wither_fn)() = nullptr;   // the Crimson Blossoms leave the inventory (coop.cpp)
bool (*g_blossom_give_fn)() = nullptr;  // one more Crimson Blossom (coop.cpp)
double g_no_session_since = 0;     // in the world without a session since then (the blossoms go)
const char* g_wither_pending = nullptr;  // they are to wither once we have a character again (why)
bool g_wither_tell = false;
// The health the death debuff took, given back once our max HP is whole again (wither_blossoms). A load can come in
// between: a guest's Blossoms wither as the trip home begins (the game takes the world for its own a moment before
// its load), and the refill was dropped there, so the guest stood at home with the health the Blossoms had taken
// (2026-10-29). After a load the share is given on top of the health the character has once back.
struct Refill {
    int blossoms = 0;   // the debuff's strength when it came off; 0 nothing to give back
    int hp = 0, max = 0;  // our health and max HP then
    bool grow = false;  // the effect was on: the game raises the max first
    double until = 0;
    double load_at = 0;  // a load (no character) began then; 0 none
    double back_at = 0;  // our character is back from it since then
} g_refill;
constexpr double kRefillLoadMax = 60.0;  // a load longer than this (the title, another character) drops the refill

double now() { return GetTickCount64() / 1000.0; }

void put_f(uint8_t* r, int off, float v) { std::memcpy(r + off, &v, 4); }
void put_i(uint8_t* r, int off, int32_t v) { std::memcpy(r + off, &v, 4); }
void put_s(uint8_t* r, int off, int16_t v) { std::memcpy(r + off, &v, 2); }

// Builds a row the way Remastered Seamless Co-op does (its field writes, in its order).
void base_row(uint8_t* r) {
    std::memset(r, 0, kRow);
    put_i(r, 0x00, -1);                                  // iconId
    put_f(r, 0x04, -1.0f);                               // conditionHp
    put_f(r, 0x08, -1.0f);                               // effectEndurance: until removed
    for (int off = 0x14; off <= 0x34; off += 4) put_f(r, off, 1.0f);  // max MP/stamina, damage cut rates
    for (int off = 0x68; off <= 0x74; off += 4) put_f(r, off, 1.0f);
    put_f(r, 0x8C, -1.0f);
    put_f(r, 0x90, -1.0f);
    put_i(r, 0x98, -1);
    put_f(r, 0xC8, 1.0f);
    put_f(r, 0xDC, 1.0f);
    put_f(r, 0xE0, 1.0f);
    put_f(r, 0xE4, 1.0f);
    put_f(r, 0xE8, 1.0f);
    put_f(r, 0xF4, 1.0f);
    put_f(r, 0x104, 1.0f);
    put_f(r, 0x118, 1.0f);
    put_f(r, 0x11C, 1.0f);
    put_f(r, 0x120, 1.0f);
    put_i(r, 0x124, -1);
    put_i(r, 0x128, -1);
    put_i(r, 0x12C, -1);
    put_f(r, 0x130, 1.0f);
    put_f(r, 0x134, 1.0f);
    put_s(r, 0x138, -1);
    r[0x141] = 0xFF;                                     // saveCategory
    r[0x147] = 100;                                      // bloodDamageRate
    r[0x15B] = 0xFF;
    r[0x15D] = 0x7F;
    put_s(r, 0x163, -1);
}

void scale_row(uint8_t* r, int n, int health, int damage, int posture, int bloody, int bloody_share) {
    base_row(r);
    // The Bloody Marys' part: `bloody_share` is the divisor of the per-player health percent (3 enemies, 8 bosses).
    const float hp = n * (health / 100.0f) + 1.0f + bloody * (health / 100.0f) / bloody_share;
    const float dmg = n * (damage / 100.0f) + 1.0f;
    put_f(r, 0x10, hp);                                  // maxHpRate
    for (int off = 0x38; off <= 0x44; off += 4) put_f(r, off, dmg);   // physics/magic/fire/thunder attack rate
    for (int off = 0x48; off <= 0x54; off += 4) put_f(r, off, 1.0f);  // attack power rates
    const float resist = n * (health / 100.0f) + 1.0f;  // the players' part only
    for (int off = 0x108; off <= 0x114; off += 4) put_f(r, off, resist);  // poison/toxic/bleed/curse resist rate
    // changeSuperArmorPoint as Remastered writes it; unread with stateInfo 0 (the posture is poise_sum's, below).
    put_s(r, 0x13A, static_cast<int16_t>(static_cast<int>(n * (posture / 100.0f) + 1.0f)));
}

void debuff_row(uint8_t* r, int n) {
    base_row(r);
    const float rate = n * -0.1f + 1.0f;
    for (int off = 0x34; off <= 0x54; off += 4) put_f(r, off, 1.0f);
    put_f(r, 0x10, rate);                                // maxHpRate
    for (int off = 0x108; off <= 0x114; off += 4) put_f(r, off, rate);
}

void build_rows() {
    for (int b = 0; b <= kMaxBloody; ++b) {
        auto& rows = g_row_sets[b];
        for (int k = 0; k < 5; ++k) {
            scale_row(rows[k], k + 1, g_cfg.enemy_health, g_cfg.enemy_damage, g_cfg.enemy_posture, b, 3);
            scale_row(rows[5 + k], k + 1, g_cfg.boss_health, g_cfg.boss_damage, g_cfg.boss_posture, b, 8);
            debuff_row(rows[10 + k], k + 1);
        }
        for (int k = 0; k < 2; ++k) {
            scale_row(rows[15 + k], 6 + k, g_cfg.enemy_health, g_cfg.enemy_damage, g_cfg.enemy_posture, b, 3);
            scale_row(rows[17 + k], 6 + k, g_cfg.boss_health, g_cfg.boss_damage, g_cfg.boss_posture, b, 8);
        }
        scale_row(rows[19], 0, g_cfg.enemy_health, 0, 0, b, 3);
        scale_row(rows[20], 0, g_cfg.boss_health, 0, 0, b, 8);
        for (int k = 0; k < kLevels3; ++k) {
            scale_row(rows[21 + k], 8 + k, g_cfg.enemy_health, g_cfg.enemy_damage, g_cfg.enemy_posture, b, 3);
            scale_row(rows[21 + kLevels3 + k], 8 + k, g_cfg.boss_health, g_cfg.boss_damage, g_cfg.boss_posture, b, 8);
        }
    }
    g_rows_ready = true;
}

// The rows of the count in force.
uint8_t (&rows_now())[kRows][kRow] { return g_row_sets[g_bloody]; }

// The index (0..kRows-1) of one of our rows at any count and that count; -1 for any other row.
int our_row(uint32_t row, int* count) {
    const auto* r = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(row));
    const auto* first = &g_row_sets[0][0][0];
    if (r < first || r >= first + sizeof(g_row_sets)) return -1;
    const int n = static_cast<int>((r - first) / kRow);
    if (count) *count = n / kRows;
    return n % kRows;
}

// ---------------------------------------------------------------- poise
// A character's poise is its own (vtable +0x160) plus what 0xDBF700 sums over its active effects: the
// changeSuperArmorPoint (+0x13A, int16 points) of each one whose stateInfo (+0x156) is 155, the Wolf Ring's type.
// Our scaling rows are stateInfo 0, as in Remastered Seamless Co-op, so their field was never read, and as
// (short)(1 + n * percent) it would only have added a point or two. 0xDBF700 is replaced: the game's sum is kept,
// and our enemy and boss rows add their posture percent of the character's own poise for each extra player.

// The posture rate of one of our scaling rows (n * percent / 100), 0 for any other row.
float posture_rate(uint32_t row) {
    const int i = our_row(row, nullptr);
    if (i < 0) return 0;
    // The enemy rows 0..4 (levels 1..5), 15..16 (6..7) and 21..76 (8..63), the boss rows 5..9, 17..18 and 77..132;
    // 10..14 are the debuff's, 19..20 the Bloody Marys' alone (no extra player: no posture).
    if ((i >= 10 && i < 15) || i == 19 || i == 20) return 0;
    const bool boss = (i >= 5 && i < 10) || (i >= 17 && i < 19) || i >= 21 + kLevels3;
    const int level = i < 10 ? i % 5 + 1 : i < 19 ? 6 + (i - 15) % 2 : 8 + (i - 21) % kLevels3;
    const int percent = boss ? g_cfg.boss_posture : g_cfg.enemy_posture;
    const float rate = level * (percent / 100.0f);
    return rate < -1.0f ? -1.0f : rate;
}

float __stdcall poise_sum(uint32_t effects) {
    using OwnPoiseFn = float(__thiscall*)(uint32_t chr);
    const uint32_t flags = *ptr<uint32_t>(effects + 0x14);
    float sum = 0, rate = 0;
    for (uint32_t node = *ptr<uint32_t>(effects + 4); node; node = *ptr<uint32_t>(node + 0x30)) {
        const uint32_t row = *ptr<uint32_t>(node + 0x2C);
        if ((*ptr<uint32_t>(node + 0x14) & 0x800C0003) != 0 || !row) continue;  // ending or not in effect
        if ((flags & 0xE00) != 0 && *ptr<uint8_t>(row + 0x156) == 155) sum += *ptr<int16_t>(row + 0x13A);
        rate += posture_rate(row);
    }
    const uint32_t chr = *ptr<uint32_t>(effects + 0x10);  // set by the character when it makes its SpecialEffect
    if (rate != 0 && chr && *ptr<uint32_t>(chr) == kEnemyVtable) {
        const auto own = reinterpret_cast<OwnPoiseFn>(*ptr<uint32_t>(kEnemyVtable + kOwnPoiseSlot));
        sum += own(chr) * rate;
    }
    return sum;
}

// eax = the SpecialEffect; returns in xmm0. Callers keep values in other xmm registers (the status screen's own
// poise in xmm3) and on the x87 stack (the others' own poise) across the call.
__declspec(naked) void hk_poise_sum() {
    __asm {
        push ecx
        push edx
        sub esp, 0x70
        movups [esp], xmm1
        movups [esp + 0x10], xmm2
        movups [esp + 0x20], xmm3
        movups [esp + 0x30], xmm4
        movups [esp + 0x40], xmm5
        movups [esp + 0x50], xmm6
        movups [esp + 0x60], xmm7
        push eax
        call poise_sum
        push eax
        fstp dword ptr [esp]
        movss xmm0, dword ptr [esp]
        add esp, 4
        movups xmm1, [esp]
        movups xmm2, [esp + 0x10]
        movups xmm3, [esp + 0x20]
        movups xmm4, [esp + 0x30]
        movups xmm5, [esp + 0x40]
        movups xmm6, [esp + 0x50]
        movups xmm7, [esp + 0x60]
        add esp, 0x70
        pop edx
        pop ecx
        ret
    }
}

void* __stdcall our_fx_row(int32_t id) {
    const int i = row_index(id);
    if (i < 0) return nullptr;
    if (!g_rows_ready) build_rows();
    return rows_now()[i];
}

__declspec(naked) void hk_fx_row() {
    __asm {
        cmp edi, 2147418000
        jl orig
        cmp edi, 2147419004
        jg orig
        push edi
        call our_fx_row
        test eax, eax
        jz orig
        mov ecx, [esp + 4]
        mov [ecx], edi
        mov [ecx + 4], eax
        ret 4
    orig:
        jmp g_fx_orig
    }
}

// ---------------------------------------------------------------- effects on characters
// ChrIns::ApplySpEffect (0xE7E950, vtable slot 125): its last argument says the effect is this game's own. With
// 0 a guest's game (session state 6) refuses an effect on an enemy whose AI another game runs at that moment
// (0xE3E250 on its handle chr+0x78), and an applied effect is sent to the other players (0xE7E850) with its id
// cut to 17 bits, which turns ours (2147418000 + n) into 66448 + n. The guest's copy of an enemy the host was
// controlling kept its own max HP, while the host's HP sync (0xE40FE0: the host's HP every frame, SetHP on the
// guest) carried the scaled HP: clamped to the unscaled max, the bar stayed full until the host's HP fell below
// it, and a hit showed only until the next sync. Each game scales the enemies itself, so the scaling and the
// death debuff are applied as this game's own (1): no refusal and nothing sent. The game's answer is returned,
// so a refusal is tried again.
using ApplyFn = char(__fastcall*)(uint32_t chr, void*, int id, uint32_t src, int a, float f1, float f2, float f3, int own);

bool apply(uint32_t chr, int id) {
    uint32_t vt = 0, fn = 0;
    if (!chr || !read32(chr, &vt) || !read32(vt + kApplySlot * 4, &fn)) return false;
    __try {
        return reinterpret_cast<ApplyFn>(fn)(chr, nullptr, id, chr, 0, 1.0f, 1.0f, 1.0f, 1) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// A character's effects: chr+0x1E0 a NS_FRPG::SpecialEffect (vtable 0x11932B8, made at 0xE74FC6), +4 the first node.
// A character being made or freed in a load holds anything there (1.0f, 0xCCCCCCCC: the first-chance faults of the
// 2026-10-31 and 2026-11-01 tests: our own character's checks, the Crimson Blossoms' debuff and Chameleon, in its
// first frames, before any other player's character was back): only the game's own object is read.
constexpr uint32_t kSpecialEffectVtable = 0x011932B8;
// That vtable test still reads the pointer there, and in the first frames after a load it pointed at freed memory: the
// guarded read faulted (first-chance, handled) hundreds of times in every game of the 2026-11-01 test. The checks
// that run on their own (the debuff, Chameleon) wait until 1.5 s after a load (tick).
double g_settled_at = 0;  // when the last load ended (0 while loading)
bool settled() { return g_settled_at > 0 && now() - g_settled_at >= 1.5; }

uint32_t find_effect(uint32_t chr, int id, uint32_t* ctrl_out) {
    uint32_t ctrl = 0, node = 0, vt = 0;
    if (!chr || !read32(chr + 0x1E0, &ctrl) || ctrl < 0x10000 || !read32(ctrl, &vt) || vt != kSpecialEffectVtable ||
        !read32(ctrl + 4, &node)) {
        return 0;
    }
    for (int guard = 0; node && guard < 512; ++guard) {
        uint32_t nid = 0;
        if (!read32(node + 0x28, &nid)) return 0;
        if (static_cast<int>(nid) == id) {
            if (ctrl_out) *ctrl_out = ctrl;
            return node;
        }
        if (!read32(node + 0x30, &node)) return 0;
    }
    return 0;
}

// The game counts the effect in the character's sums (the node's flags +0x14, as 0xDBF700 tests them): not ending, and
// not new. An effect given to a character the game does not update stays new until the game next updates it.
constexpr uint32_t kFxNotCounted = 0x800C0003;
bool counted(uint32_t node) {
    uint32_t flags = 0;
    return node && read32(node + 0x14, &flags) && (flags & kFxNotCounted) == 0;
}

void remove(uint32_t chr, int id) {
    uint32_t ctrl = 0;
    const uint32_t node = find_effect(chr, id, &ctrl);
    if (!node) return;
    __try {
        __asm {
            push 1
            push ctrl
            mov eax, node
            mov ecx, kRemoveEffectNode
            call ecx
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

int hp(uint32_t chr) {
    uint32_t v = 0;
    return read32(chr + 0x2D4, &v) ? static_cast<int>(v) : 0;
}
int max_hp(uint32_t chr) {
    uint32_t v = 0;
    return read32(chr + 0x2D8, &v) ? static_cast<int>(v) : 0;
}

// ---------------------------------------------------------------- rests
// A guest's rest in the host's world and the host's NPCs. A rest's world reset gives the human NPCs it does not
// rebuild (NpcParam+0x148 bit 1) SpEffect 110, a full heal (0xE64070), and the rest restarts events such as the
// Undead Asylum's 11815010, which puts Oscar back into his dying state with SpEffect 5492 (99.9 % of his HP: 400
// -> 1). In vanilla only a player alone in their world can rest, and the heal comes first. In a guest's game the
// event came first: 1 HP minus 99.9 % left him at 0 (2026-10-13 test: "HP 0/400" 58 ms after the guest's rest), a
// body without collision with his drop lying in it, though he could still be talked to. So right before a guest
// rests, the host's NPCs (teams 8 Ally and 9 Hostile Ally) that are alive in the guest's game get their health
// back first, as the reset would give them.
void heal_host_npcs() {
    uint32_t wcm = 0, sets_info = 0, nsets = 0;
    if (!read32(kWorldChrManVar, &wcm) || !wcm || !read32(wcm + 0x10, &sets_info) || !sets_info ||
        !read32(sets_info + 0xC, &nsets)) {
        return;
    }
    int healed = 0;
    for (uint32_t k = 0; k < nsets + 2 && k < 64; ++k) {
        uint32_t set = 0, n = 0, entries = 0;
        if (!read32(wcm + 0x240 + k * 4, &set) || !set || !read32(set, &n) || !read32(set + 4, &entries)) continue;
        for (uint32_t i = 0; i < n && i < 4096; ++i) {
            uint32_t chr = 0, team = 0, hp = 0, max = 0;
            if (!read32(entries + i * 0x20, &chr) || !chr || !read32(chr + 0x74, &team) || (team != 8 && team != 9) ||
                !read32(chr + 0x2D4, &hp) || !read32(chr + 0x2D8, &max)) {
                continue;
            }
            if (static_cast<int>(hp) <= 0 || static_cast<int>(max) <= 0 || hp >= max) continue;
            *ptr<uint32_t>(chr + 0x2D4) = max;
            ++healed;
        }
    }
    if (healed) LOG_INFO("[coop] %d of the host's NPCs healed before our rest, as the rest would heal them", healed);
}

// Util_RequestRegene (the rest that respawns the world). As in Remastered Seamless Co-op the co-op items the
// player lacks are given and every Crimson Blossom withers before the game's own rest; afterwards the other
// players are told (their worlds reset too).
void __stdcall before_rest(int object_id) {
    LOG_INFO("[coop] Rested at a bonfire (object %d)", object_id);
    rules::note_world_reset();
    const auto& st = rules::state();
    if (st.active && st.guest && !st.invader && !st.leaving && !game::own_world()) heal_host_npcs();
    // The guest's sit timer never writes GameMan+0xB04, so a death kept using the bonfire from the join
    // (Firelink, in the test). The respawn id is the object id plus 1000.
    session::note_guest_rest(object_id);
    if (g_before_rest_fn) g_before_rest_fn();
}

void __stdcall after_rest() {
    if (g_rest_fn && g_active && !g_invader) g_rest_fn();
    deadlist::note_rest();
    reset_after_rest("We");
    session::report_reset_phase();  // for this rest, whether our world reloads or not
}

__declspec(naked) void hk_regene() {
    __asm {
        pushad
        push dword ptr [esp + 36]  // stdcall arg: was [esp+4], pushad added 32
        call before_rest
        popad
        push dword ptr [esp + 4]
        call g_regene_orig
        pushad
        call after_rest
        popad
        ret 4
    }
}

// ---------------------------------------------------------------- the return to the bonfire
// PlayerIns's effect update (0xE51100) asks 0xDC2A40 every frame whether an effect with stateInfo 16 (row +0x156) is
// on the character; for the local player it then calls 0xD76390(1) (esi = [0x137D790]), which clears the summon
// state and kicks WarpNextStageKick (0xD62930) to the last bonfire. The call site, `push edi ; call 0xD76390`:
constexpr uint32_t kHomewardStateCall = 0x00E5143C;
constexpr uint32_t kHomewardWarp = 0x00D76390;
uint32_t g_homeward_warp = kHomewardWarp;
bool g_homeward_hooked = false;
bool (*g_homeward_state)() = nullptr;
uint8_t g_homeward_skip = 0;

void __cdecl homeward_state_decide() { g_homeward_skip = g_homeward_state && g_homeward_state() ? 1 : 0; }

__declspec(naked) void hk_homeward_state() {
    __asm {
        pushad
        call homeward_state_decide
        popad
        cmp byte ptr [g_homeward_skip], 0
        jne skip
        jmp dword ptr [g_homeward_warp]
    skip:
        ret 4
    }
}

// ---------------------------------------------------------------- limbo
// The respawn warp waits instead of the death itself: only when the death event cannot be held (spectate.cpp).
bool limbo_wanted() {
    return g_active && !g_invader && !g_trip_release && local_dead() && g_players >= 2 && !g_everyone_dead &&
           (boss_fight() || rules::state().teammate_boss_fight || g_invader_present);
}

bool debuff_on(uint32_t me) {
    for (int id = kDebuff; id < kDebuff + 5; ++id) {
        if (find_effect(me, id, nullptr)) return true;
    }
    return false;
}

// The Crimson Blossoms wither outside our own rest (before_rest withers them there, and the rest heals): another
// player's rest, or a death whose reload starts the world over (a team wipe, or no teammate to keep the world for).
// The debuff is the price of a death that keeps the world; once the world's enemies are back, it goes. While we
// live, the health it took comes back with the bar (a reload starts at full health anyway).
// `tell` (another player's rest): our player is told that the enemies are back, Blossoms or not. Without it the
// world reset of a teammate's rest came unannounced unless one held a Blossom, and the enemies seemed to come back
// with nobody resting (a player's report on 2.7.x, 2026-11-30, from the host whose guest rested).
void wither_blossoms(const char* why, bool tell) {
    const uint32_t me = game::player();
    if (!me || game::loading()) {
        g_wither_pending = why;
        g_wither_tell = tell;
        return;
    }
    g_wither_pending = nullptr;
    if (!g_wither_fn) {
        if (tell) text::show(L"Another player rested at a bonfire: the enemies are back");
        return;
    }
    const int held = g_blossom_count_fn ? g_blossom_count_fn() : 0;
    if (tell) {
        text::show(held > 0 ? L"Another player rested at a bonfire: the enemies are back, your Crimson Blossoms withered"
                            : L"Another player rested at a bonfire: the enemies are back");
    }
    if (held > 0) {
        LOG_INFO("[coop] %d Crimson Blossom(s) wither: %s", held, why);
        if (hp(me) > 0) {
            g_refill.blossoms = std::min(5, held);
            g_refill.hp = hp(me);
            g_refill.max = max_hp(me);
            g_refill.grow = debuff_on(me);
            g_refill.until = now() + 3.0;
        }
        g_wither_fn();
    }
    clear_death_debuff();
}

// Our death's respawn warp goes. In a session with a co-op teammate the reload keeps the world's dead characters
// dead, as they are in the other games (deadlist.cpp): a death costs a Crimson Blossom, not the world. A team wipe
// starts the world over in every game, and so does a rest (deadlist::note_rest). Decided now, when the warp goes,
// after any wait: the teammates whose respawn went before ours say how theirs went, and ours follows them
// (session::wipe_reload). True when the reload keeps the world (the others are told with our "went"). When it
// does not, the Crimson Blossoms wither, as at a rest, and the other games' enemy positions from before are dropped.
void arm_pos_drain();
void give_death_blossom();
bool keep_dead_on_reload() {
    if (!g_active || g_invader || !local_dead()) return false;
    bool keep = false;
    if (g_players < 2) {
        wither_blossoms("our reload starts the world over (no teammate)", false);
    } else if (session::wipe_reload(g_fell_at)) {
        LOG_INFO("[coop] Team wipe: our reload starts the world over");
        wither_blossoms("team wipe", false);
    } else if (g_trip_release) {
        // A trip (Homeward Bone, Darksign, Homeward) came while we were down, and our death's respawn is our part of
        // it. Everyone else's trip is the game's warp, which brings the world's enemies back as the game's own bone
        // does (no list of the dead goes with it): a host that kept its dead here stood apart from every guest, the
        // enemies they saw standing dead in the host's game (as the Death Knell's load did the other way, 2026-11-18).
        LOG_INFO("[coop] Our death goes ahead with the trip: our reload brings the world's enemies back, as everyone's");
    } else {
        keep = deadlist::arm(game::own_world());
        if (!keep) wither_blossoms("our reload starts the world over", false);
    }
    if (!keep) arm_pos_drain();
    if (keep) give_death_blossom();
    return keep;
}

// The game's own ways of sending a summoned player home (the host left or died, the room is gone, a kick) end
// with SetSosSignWarp (GameMan+0xB00 = 1: go back to where the sign was, in the player's own world),
// SetDefaultMapUid(-1) and this warp. A co-op guest stays in the host's world (our session code sends it home
// when the session really ends): the warp becomes a respawn at its bonfire in the host's world, instead of a
// drop at the sign's coordinates into the host's map (the endless fall of the 2026-10-07 test).
void keep_guest_in_world() {
    const auto& st = rules::state();
    const uint32_t gm = game::game_man();
    uint8_t sign_warp = 0;
    if (!st.active || !st.guest || st.invader || st.leaving || !gm || !read8(gm + 0xB00, &sign_warp) || !sign_warp) {
        return;
    }
    *ptr<uint8_t>(gm + 0xB00) = 0;
    const int bonfire = game::last_bonfire();
    const int map = game::bonfire_map(bonfire);
    if (map != -1) {
        *ptr<int>(gm + game::kGmWarpMap) = map;
        *ptr<int>(gm + game::kGmWarpPoint) = -1;
        *ptr<uint8_t>(gm + game::kGmUseBonfire) = 1;
    }
    LOG_INFO("[coop] The game tried to send us home; respawning at bonfire %d in the host's world instead", bonfire);
}

// SetSosSignWarp (0xD5E070, GameMan+0xB00 = 1): the next SetDefaultMapUid then picks the map the player was
// summoned from (GameMan+0xAD0) instead of their bonfire. In one's own world nobody was summoned from anywhere:
// that map was never filled in, and loading it ends at the title screen with a save that has no floor. The
// request is dropped there, so whatever asked for it gets an ordinary reload at the last bonfire.
constexpr uint32_t kSetSignWarp = 0x00D5E070;
using VoidFn = void(__cdecl*)();
VoidFn g_sign_warp_orig = nullptr;

void __cdecl hk_sign_warp() {
    if (game::own_world()) {
        static int lines = 0;
        if (++lines <= 20) LOG_INFO("[coop] A return to the summon sign was asked for in our own world; not set");
        return;
    }
    g_sign_warp_orig();
}

char __cdecl hk_warp_kick() {
    if (local_dead()) g_death_warp = true;
    if (!g_bypass) keep_guest_in_world();
    if (!g_bypass && !g_limbo && !spectate::installed() && limbo_wanted()) {
        g_limbo = true;
        g_rest_heard = false;
        g_limbo_since = now();
        LOG_INFO("[coop] Limbo: the respawn waits until the fight ends, everyone falls or someone rests");
        return 1;
    }
    // Every co-op player has fallen: the respawn waits until every game can reload at once (released in tick).
    if (!g_bypass && g_team_hold) return 1;
    if (!g_bypass && !g_limbo && !g_team_asked && g_active && !g_invader && local_dead()) {
        g_team_asked = true;
        if (session::team_respawn_wait()) {
            g_team_hold = true;
            return 1;
        }
    }
    // A boss's rewards still to come in this game (reward_pending): released in tick, which asks for the team's
    // barrier again (a teammate may fall meanwhile).
    if (!g_bypass && g_reward_hold) return 1;
    if (!g_bypass && g_active && !g_invader && local_dead()) {
        if (const char* why = reward_pending()) {
            g_reward_hold = true;
            LOG_INFO("[coop] Our respawn waits for %s", why);
            return 1;
        }
    }
    // Before the original body sets the warp request. A death is aimed at the bonfire; the empty map is not loaded.
    if (!g_bypass && rules::prepare_warp_kick(local_dead())) return 1;
    if (!g_bypass && local_dead()) {
        if (g_active) {
            session::note_respawn_went(keep_dead_on_reload());
        } else {
            wither_blossoms("our death's reload starts the world over", false);
        }
    }
    return g_warp_orig();
}

// ---------------------------------------------------------------- boss fogs sealed while an invader is here
// A boss fog's entry is an EMEVD "Action Button - Boss Room" (3[19]); its test (EcTestActionButton 0xBBD7E0) greys
// the button out for the game's own reasons (state effect 185, a Gravelord or Path of the Dragon phantom in the
// party: invade types 7 and 10). Any other invader leaves it open, the invader cannot follow (the fog takes
// living players and white phantoms), and the host's entry sends the invader home (the boss room notification,
// 2009[06]: Lua 4068 ReportBossArea -> Failed_BossAreaMission, and 0xEA2C80 drops black phantoms from the party).
// With SealBossFogsDuringInvasions (the host's; off by default) the fog stays shut for the host and the guests while
// an invader is in the world, so a fight with an invader cannot be ended by walking into a boss: our answer joins the
// game's at 0xBBD86C. Off, the fogs work as in vanilla.
constexpr uint32_t kBossFogTest = 0x00BBD86C;   // mov ecx,[0137D644h] ; xor eax,eax (the boss-room checks begin)
constexpr uint32_t kBossFogShut = 0x00BBD8AB;   // mov byte [esp+10h],0: the button greyed out
uint32_t g_fog_shut_at = kBossFogShut;
bool g_fog_told = false;

bool __cdecl boss_fog_sealed() {
    const bool sealed = g_active && !g_invader && g_invader_present && session::seal_boss_fogs();
    if (sealed) {
        static double told = -100;
        if (now() - told > 60.0) {
            told = now();
            LOG_INFO("[coop] A boss fog stays shut: an invader is in the world");
        }
    }
    return sealed;
}

__declspec(naked) void hk_boss_fog() {
    __asm {
        pushad
        call boss_fog_sealed
        test al, al
        popad
        jnz shut
        mov ecx, 0x0137D644
        mov ecx, [ecx]
        xor eax, eax
        ret
    shut:
        add esp, 4  // our return address: the game's frame as at 0xBBD86C
        jmp g_fog_shut_at
    }
}

bool install_boss_fog() {
    static const uint8_t k[8] = {0x8B, 0x0D, 0x44, 0xD6, 0x37, 0x01, 0x33, 0xC0};
    uint8_t code[8] = {0xE8, 0, 0, 0, 0, 0x90, 0x90, 0x90};
    const int32_t rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(&hk_boss_fog) - (kBossFogTest + 5));
    std::memcpy(code + 1, &rel, 4);
    return patch(kBossFogTest, k, code, sizeof(code));
}

// ---------------------------------------------------------------- enemy updates from before a reload
// The other games' enemy updates wait in the session's queues until our game takes them: one queue a member (the list
// [SessMan+0xA8], nodes {next, prev, queue}, which 0xD29620 walks for a member's; a queue keeps a list a packet type at
// +0x2C). The net update (0xE57850, stdcall(table, dt, frame), once a frame from the WorldChrMan update at 0xE41B51)
// takes their enemy positions (packet 3, 0xE556F0), a joiner's first positions (0x27, 0xE57390), actions (0x21,
// 0xE555E0), the host's health reports (4, 0xE55A30), the guests' bids (0x14) and the host's hand-outs (0x15); the HP
// sync takes the guests' damage (0x13, 0xD2F8E0). Each comes out through 0xD2A9B0, which leaves a member's packets of
// these types in its queue while 0xE3D930 finds no character of that member in our world (0xD293E0: the type needs
// one). Net handles are the same in every load of a map, so whatever another game sent in its last moments of the old
// world went to our new copy of that enemy once we took it. After a team wipe the Taurus Demon stood where a guest's
// game had moved it when the team fell, its AI off by its event (11015382) and moved by no game, and its entrance leap
// from there took it off the bridge to its death (2026-10-25).
// The first answer dropped the new positions the table took in our first 1.5 s after a load that starts the world over
// in every game (a team wipe, a lost boss fight). It had none to drop: they were still in the queue, held for the
// sender's character, which our session makes again only once that player stands in the new world (2.7 to 3.7 s after
// our load), and the first net update after that took them all. In the four-PC test of 2026-12-05 (PTDE host,
// Remastered guests) the host's demon stayed where the last fight left it in 2 of 3 wipes: each time a Remastered
// guest's game moved it in the 0.76 to 0.94 s its world went on after the host's word, every game logged "0 enemy
// position(s) dropped", and the mover's character came back in the host's world 1.2 and 2.2 s after the drain ended;
// the host's copy then stood at the mover's last position from the old world ((28.5, 15.8, -120.2), on the bridge).
// The second answer threw every member's queued packets of these types away each frame before the net update, from the
// start of such a load until 1.5 s after its end. It held on the host and on a fast guest, but the net update runs
// only while our world runs: the in-game step (0xEFD2F0) calls the WorldChrMan update (0xEFD1C0, 0xE41A80) only when
// it lets the world go on, and after a load it does so from about when our character first stands on its floor: 0.6 s
// after the load's end on the PTDE host, 1.1 s on one Remastered guest, but 1.6 to 1.8 s on the other (a 5600X3D at 24
// to 31 FPS). There the time was over before the first net update came, and in all five wipes of 2026-12-05 it
// dropped nothing, not even the host's health reports, of which the faster guest dropped 35 to 37 each time. The
// packets were in its queues all along: when the other guest's character came back there, 0.5 and 0.7 s after that
// time, the net update took that game's last position of the demon from the old world, on the bridge, and the demon's
// entrance leap threw it off (flag 11010901 on, its 3000 souls paid in every game with no fight).
// So now each member's queue is emptied of these types in every net update from the start of such a load until that
// member's character is back in our world, that frame included, for at most kPosDrainMost after our world first runs
// again. The game takes nothing of these types from a member it has no character of (0xD2A9B0), so all that is
// dropped is what it would have taken at once when the character came: the old world's last updates, and the new
// world's few from before the character (the player's rise at the bonfire; positions, health and lists come again many
// times a second). From the frame its character is back the game takes a member's updates as they come, as before.
// The enemies stay where the map makes them and go to the games that bid for them in the new world.
constexpr uint32_t kNetUpdateCall = 0x00E41B51;
constexpr uint32_t kNetUpdate = 0x00E57850;
constexpr uint32_t kQueuePop = 0x00D28270;     // eax = the type, stdcall(queue, buffer, size) -> size (0: none fits)
constexpr uint32_t kMemberCopy = 0x006F80F0;   // thiscall(dst, const src*), ret 4: a member id, as the game copies one
constexpr uint32_t kMemberQueue = 0x00D29620;  // stdcall(SessMan, member by value) -> its queue or 0, ret 0x28
constexpr uint32_t kFindPlayer = 0x00E3D930;   // stdcall(WorldChrMan, member by value) -> PlayerIns or 0, ret 0x28
constexpr uint32_t kMemberSize = 0x24;         // the session's member ids, [SessMan+0x100, +0x104)
constexpr double kPosDrainMost = 15.0;         // after our world first runs again after the load
constexpr double kPosDrainNoRun = 60.0;        // our world did not run again after the load (back at the title)
constexpr double kPosNameWait = 1.0;           // a member's line waits this long for its character's player
constexpr int kPosMembers = 80;                // more than a session holds (MaxPlayers 64 and one to spare)
// Positions, first positions, actions, health reports, damage, bids, hand-outs.
constexpr uint32_t kOldWorldTypes[] = {3, 0x27, 0x21, 4, 0x13, 0x14, 0x15};
constexpr int kOldWorldKinds = static_cast<int>(sizeof(kOldWorldTypes) / sizeof(kOldWorldTypes[0]));
struct PosMember {
    uint32_t queue = 0;   // the member's queue
    uint32_t chr = 0;     // its character back in our world (0: not yet)
    double back_at = 0;
    int dropped = 0;      // its updates dropped
    bool told = false;
};
bool g_pos_drain_armed = false;    // the next load starts the world over in every game
bool g_pos_drain_loading = false;  // ... and it has begun
double g_pos_drain_armed_at = 0;
bool g_pos_draining = false;       // from that load's start until every member's character is back here
double g_pos_load_end = 0;         // when our load ended (0: not yet)
double g_pos_first_run = 0;        // our world's first net update after it (0: none yet)
double g_pos_last_drop = 0;        // when the last packet was dropped
int g_pos_waiting = -1;            // members with no character here at the last net update after our load
int g_pos_dropped[kOldWorldKinds] = {};
int g_pos_dropped_late = 0;        // ... of them after our load
PosMember g_pos_members[kPosMembers];
int g_pos_member_count = 0;
uint8_t g_pos_buf[0x1000];         // the size the game's own pops of these types allow at most

uint32_t pop_queued(uint32_t queue, uint32_t kind) {
    const uint32_t fn = kQueuePop;
    void* to = g_pos_buf;
    const uint32_t cap = sizeof(g_pos_buf);
    uint32_t got = 0;
    __asm {
        push cap
        push to
        push queue
        mov eax, kind
        call fn
        mov got, eax
    }
    return got;
}

// A game function of (object, member by value): the member id copied as the game copies one; the callee destroys it.
uint32_t call_with_member(uint32_t fn, uint32_t object, uint32_t member) {
    uint32_t result = 0;
    __asm {
        sub esp, 0x24
        mov ecx, esp
        push member
        mov eax, kMemberCopy
        call eax
        push object
        mov eax, fn
        call eax
        mov result, eax
    }
    return result;
}

PosMember* pos_member(uint32_t queue) {
    for (int i = 0; i < g_pos_member_count; ++i) {
        if (g_pos_members[i].queue == queue) return &g_pos_members[i];
    }
    if (g_pos_member_count >= kPosMembers) return nullptr;
    PosMember& m = g_pos_members[g_pos_member_count++];
    m = PosMember{};
    m.queue = queue;
    return &m;
}

int drop_queue(uint32_t queue) {
    int dropped = 0;
    for (int k = 0; k < kOldWorldKinds; ++k) {
        for (int i = 0; i < 4096 && pop_queued(queue, kOldWorldTypes[k]); ++i) {
            ++g_pos_dropped[k];
            ++dropped;
        }
    }
    return dropped;
}

void drop_old_world_packets() {
    const uint32_t sess = game::sess_man();
    uint32_t b = 0, e = 0, wcm = 0;
    if (!sess || !read32(sess + game::kSessMembersBegin, &b) || !read32(sess + game::kSessMembersEnd, &e) || e < b) {
        return;
    }
    read32(kWorldChrManVar, &wcm);
    const double t = now();
    const bool loaded = g_pos_load_end != 0;
    if (loaded && g_pos_first_run == 0) g_pos_first_run = t;
    int dropped = 0, waiting = 0;
    for (uint32_t m = b; m < e && (m - b) / kMemberSize < kPosMembers; m += kMemberSize) {
        const uint32_t queue = call_with_member(kMemberQueue, sess, m);
        PosMember* pm = queue ? pos_member(queue) : nullptr;
        if (!pm || pm->chr) continue;
        const uint32_t chr = wcm ? call_with_member(kFindPlayer, wcm, m) : 0;
        const int n = drop_queue(queue);
        pm->dropped += n;
        dropped += n;
        if (chr && loaded) {
            pm->chr = chr;
            pm->back_at = t;
        } else {
            ++waiting;
        }
    }
    if (loaded) g_pos_waiting = waiting;
    if (dropped) {
        g_pos_last_drop = t;
        if (loaded) g_pos_dropped_late += dropped;
    }
}

void __stdcall hk_net_update(uint32_t table, float dt, uint32_t frame) {
    if (g_pos_draining) {
        __try {
            drop_old_world_packets();
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    reinterpret_cast<void(__stdcall*)(uint32_t, float, uint32_t)>(kNetUpdate)(table, dt, frame);
}

void arm_pos_drain() {
    g_pos_drain_armed = true;
    g_pos_drain_loading = false;
    g_pos_drain_armed_at = now();
}

// Each member's line once its character is back (with its player's name once the session has matched it), then the
// whole drop's when every member is back, our world ran kPosDrainMost without one, or it did not run again at all.
void pos_drain_tell(double t) {
    bool told_all = true;
    for (int i = 0; i < g_pos_member_count; ++i) {
        PosMember& m = g_pos_members[i];
        if (!m.chr || m.told) continue;
        std::string name;
        if (session::remote_player_down(m.chr, &name) < 0 && t - m.back_at < kPosNameWait) {
            told_all = false;
            continue;
        }
        m.told = true;
        char who[96];
        if (name.empty()) {
            std::snprintf(who, sizeof(who), "the character %08X", m.chr);
        } else {
            std::snprintf(who, sizeof(who), "%s's character", name.c_str());
        }
        LOG_INFO("[coop] The world started over: %s is back here %.1f s after our load; %d of that player's enemy "
                 "update(s) dropped until then, none from now on",
                 who, m.back_at - g_pos_load_end, m.dropped);
    }
    const bool all_back = g_pos_first_run != 0 && g_pos_waiting == 0 && told_all;
    const bool most = g_pos_first_run != 0 && t - g_pos_first_run >= kPosDrainMost;
    const bool no_run = g_pos_first_run == 0 && t - g_pos_load_end >= kPosDrainNoRun;
    if (!all_back && !most && !no_run) return;
    const int* d = g_pos_dropped;
    int total = 0;
    for (int k = 0; k < kOldWorldKinds; ++k) total += d[k];
    char ran[96] = "";
    if (g_pos_first_run != 0) {
        const int n = std::snprintf(ran, sizeof(ran), "; our world ran again %.1f s after our load",
                                    g_pos_first_run - g_pos_load_end);
        if (g_pos_dropped_late && n > 0 && n < static_cast<int>(sizeof(ran))) {
            std::snprintf(ran + n, sizeof(ran) - n, ", the last drop %.1f s after it",
                          g_pos_last_drop - g_pos_load_end);
        }
    }
    char end[128];
    if (all_back) {
        std::snprintf(end, sizeof(end), "every other player's character is back");
    } else if (most) {
        std::snprintf(end, sizeof(end), "%d member(s) still had no character here %.0f s after it: their updates are "
                      "taken as they come", g_pos_waiting, kPosDrainMost);
    } else {
        std::snprintf(end, sizeof(end), "our world did not run again within %.0f s", kPosDrainNoRun);
    }
    LOG_INFO("[coop] The world started over: %d enemy update(s) from before our reload dropped (positions %d, first "
             "positions %d, actions %d, health %d, damage %d, bids %d, hand-outs %d; %d after our load)%s; %s",
             total, d[0], d[1], d[2], d[3], d[4], d[5], d[6], g_pos_dropped_late, ran, end);
    g_pos_draining = false;
}

void pos_drain_tick() {
    const double t = now();
    if (g_pos_draining && g_pos_load_end != 0) pos_drain_tell(t);
    if (!g_pos_drain_armed) return;
    if (game::loading()) {
        if (!g_pos_drain_loading) {
            for (int& n : g_pos_dropped) n = 0;
            g_pos_dropped_late = 0;
            g_pos_load_end = 0;
            g_pos_first_run = 0;
            g_pos_last_drop = 0;
            g_pos_waiting = -1;
            g_pos_member_count = 0;
            g_pos_draining = true;
        }
        g_pos_drain_loading = true;
    } else if (g_pos_drain_loading && game::player()) {
        g_pos_drain_armed = false;
        g_pos_drain_loading = false;
        g_pos_load_end = t;
    } else if (!g_pos_drain_loading && t - g_pos_drain_armed_at > 30.0) {
        g_pos_drain_armed = false;  // no load came
    } else if (g_pos_drain_loading && t - g_pos_drain_armed_at > 120.0) {
        // The load ended with no character of ours (back at the title): nothing is left to drop. Without this the
        // drop went on in the next run's net updates, with no load end to count a member's character back from.
        g_pos_drain_armed = false;
        g_pos_drain_loading = false;
        g_pos_draining = false;
    }
}

// ---------------------------------------------------------------- a boss's rewards for a fallen player
// Every boss's rewards come from common event 970(defeat flag, lot 1, lot 2, lot 3): when the flag turns on it awards
// lot 1 to every player (2003[36]), then 5 s later lots 2 and 3; its first line ends it if the flag is already on
// when it starts, so a load in between loses the rest for good. On 2026-10-26 the host, spectating the guest's Asylum
// Demon fight, respawned 4 s after flag 16 came: it got the Big Pilgrim's Key (lot 2660) but not the Humanity (lot
// 9000). A fallen player's respawn waits for a boss's rewards: until 7 s after a defeat flag turned on in this game
// (the last reward goes into the inventory 5 s after the flag; its box may still be up when the load starts, the item
// is in already), and, after a boss fight we fell in was won (our gauge up, its boss dead) with no flag yet (a long
// death animation), up to 10 s. The flags are every 970's first parameter in the common events. (9 s and 12 s until
// 2026-10-28: the waits are shortened so a fallen player does not stand at the respawn longer than it takes.)
constexpr int kBossDefeatFlags[] = {2,        3,        4,        5,        6,        7,        9,        10,
                                    11,       13,       14,       15,       16,       17,       11010901, 11010902,
                                    11200900, 11210000, 11210001, 11210004, 11410410, 11410900, 11410901, 11510900,
                                    11510902, 11510903, 11810900};
constexpr double kRewardAfterFlag = 7.0;
constexpr double kRewardWait = 10.0;
uint32_t g_defeat_on = 0;        // bit i: kBossDefeatFlags[i] read on lately
bool g_defeat_known = false;     // g_defeat_on holds this load's values
uint32_t g_defeat_store = 0;     // the flag store they were read from (EventFlagMan+0x10C)
double g_defeat_at = 0;          // when a defeat flag last turned on in this game (0 never)
double g_fight_over_at = 0;      // a boss fight ended while we were down (0 none)
bool g_was_fight = false;

uint32_t boss_handle(int slot);

// ---------------------------------------------------------------- a boss's souls, wherever we stood
// A boss's souls are its area's clear bonus (GameAreaParam, through SetClearBonus 0xD5F3D0 into PlayerGameData+0xF0),
// paid by the scripts (GetClearBonus, GetSoloClearBonus or AddBlockClearBonus, rules.cpp) after the boss's event
// handles the defeat (Handle Boss Defeat, 2003[12]: the Lua event 4050 for the boss): only in a game that runs that
// event, one whose player is in the boss's map. A boss that dies while we are in the world is dead for us wherever
// we stood, and its items come (common event 970 on the flag, drops.cpp); its souls come too: the game that paid
// tells the others the amount (kBossSouls), and a game whose defeat flag came on without a payment of its own pays
// that amount, once its player stands (a fallen player waits for the respawn). Whichever of the two comes first
// pays: our game's own late payment of a boss already paid from another game's amount is skipped (rules.cpp
// clear_bonus_goes, own_boss_souls). Each defeat is matched by its flag: the amount comes with it (BossSoulsMsg).
constexpr double kSoulsWait = 8.0;      // after the flag, for our own game's payment
constexpr double kSoulsHeard = 60.0;    // how long a defeat waits for another game's amount
constexpr double kSoulsKeep = 60.0;     // a paid defeat is kept this long (our game's late payment of it is skipped)
constexpr double kHandledWait = 10.0;   // a Handle Boss Defeat of our scripts waits this long for its payment
constexpr double kSoulsGiveUp = 180.0;  // a fallen player's catch-up waits this long for the respawn
// The boss each Handle Boss Defeat of the maps' scripts names, and its defeat flag: the flag its event sets, or the
// event's own end (m10_00..m18_01). Ornstein and Smough's event names whichever of the two died last. Our payment
// goes with the defeat our scripts handled, not with the defeat flag that came on last (Grok 825a68bd: the Gargoyles'
// and the Asylum Demon's flags have no map, and Taurus and Capra share one, so any of them could take another
// boss's payment: told to everyone for the wrong boss, or skipped as already paid).
struct BossEntity {
    int entity;
    int flag;
};
constexpr BossEntity kBossEntities[] = {
    {1000800, 2},        {1010800, 3},        {1010700, 11010901}, {1010750, 11010902}, {1100160, 4},
    {1200800, 5},        {1200801, 11200900}, {1210800, 11210000}, {1210820, 11210001}, {1210840, 17},
    {1210401, 11210004}, {1300800, 6},        {1310800, 7},        {1400800, 9},        {1410800, 10},
    {1410600, 11410900}, {1410700, 11410901}, {1410400, 11410410}, {1500800, 11},       {1510650, 11510900},
    {1510801, 11510902}, {1510811, 11510903}, {1600800, 13},       {1700800, 14},       {1800800, 15},
    {1810800, 16},       {1810810, 11810900}};
struct DefeatHandled {
    int flag;  // 0: a boss with no defeat flag of ours
    double at;
};
std::vector<DefeatHandled> g_handled;  // our scripts' Handle Boss Defeat, oldest first, until its payment
// One entry per defeat (its flag), each matched on its own (Grok d6d05cb9: one slot for every boss let a second
// defeat in the wait go unowed, paid one boss's souls for another, and skipped any payment of ours for 60 s after a
// catch-up, a boss our game alone ran included).
struct BossSouls {
    int flag = 0;
    double on_at = 0;     // the flag came on in our game (0: not yet; another game's amount came first)
    double heard_at = 0;  // another player's game paid it: its amount
    int heard = 0;
    bool own = false;     // our game paid it
    double own_at = 0;    // when (it can come before the flag)
    bool given = false;   // we paid the amount heard
    bool told = false;    // "no amount came" logged
};
std::vector<BossSouls> g_souls;
void (*g_souls_fn)(int souls, int flag) = nullptr;

BossSouls* souls_entry(int flag, bool make) {
    for (auto& e : g_souls) {
        if (e.flag == flag) return &e;
    }
    if (!make || g_souls.size() >= 32) return nullptr;
    g_souls.push_back(BossSouls{});
    g_souls.back().flag = flag;
    return &g_souls.back();
}

void tell_souls(int souls, int flag) {
    if (g_souls_fn && souls > 0) g_souls_fn(souls, flag);
}

void give_souls(uint32_t me, int souls) {
    uint32_t vt = 0, fn = 0;
    if (!me || !read32(me, &vt) || !vt || !read32(vt + 0x1EC, &fn) || !fn) return;
    __asm {
        push 1
        push 0
        push souls
        mov ecx, me
        mov eax, fn
        call eax
    }
}

// A defeat flag came on in our game (defeat_tick).
void souls_flag_on(int flag, double t) {
    if (!g_active || g_invader) return;
    BossSouls* e = souls_entry(flag, true);
    if (!e || e->on_at > 0) return;
    e->on_at = t;
}

void boss_souls_tick() {
    const double t = now();
    if (!g_active || g_invader) {
        g_souls.clear();
        g_handled.clear();
        return;
    }
    while (!g_handled.empty() && t - g_handled.front().at > kHandledWait) {
        if (g_handled.front().flag) {
            LOG_INFO("[coop] Boss %d: our game's scripts handled its defeat, and no payment of its souls came here",
                     g_handled.front().flag);
        }
        g_handled.erase(g_handled.begin());
    }
    const uint32_t me = game::player();
    const bool can_take = !game::loading() && me && !local_dead();
    for (auto it = g_souls.begin(); it != g_souls.end();) {
        BossSouls& e = *it;
        bool drop = false;
        if (e.on_at <= 0) {
            // An amount for a defeat our game never saw, or our payment before the flag.
            drop = t - std::max(e.heard_at, e.own_at) > kSoulsHeard;
        } else if (e.own || e.given) {
            drop = t - e.on_at > kSoulsKeep;
        } else if (t - e.on_at >= kSoulsWait) {
            if (e.heard > 0) {
                if (can_take) {
                    give_souls(me, e.heard);
                    LOG_INFO("[coop] Boss %d: its %d souls from another player's game (our game did not run its "
                             "defeat: we were elsewhere)", e.flag, e.heard);
                    e.given = true;
                } else {
                    drop = t - e.on_at > kSoulsGiveUp;
                }
            } else if (t - e.on_at > kSoulsHeard) {
                if (!e.told) LOG_INFO("[coop] Boss %d died in the world, but no player's game told us its souls", e.flag);
                drop = true;
            }
        }
        it = drop ? g_souls.erase(it) : it + 1;
    }
}

}  // namespace

void boss_defeat_handled(int entity) {
    if (!g_active || g_invader) return;
    int flag = 0;
    for (const BossEntity& b : kBossEntities) {
        if (b.entity == entity) flag = b.flag;
    }
    if (g_handled.size() >= 8) g_handled.erase(g_handled.begin());
    g_handled.push_back(DefeatHandled{flag, now()});
}

bool own_boss_souls(int souls) {
    const double t = now();
    if (!g_active || g_invader || souls <= 0) return true;
    // The defeat this payment is for: the oldest our scripts handled that has had none yet. Its flag can come after
    // (an event that sets it at its end); the payment stays with that flag's entry until then.
    while (!g_handled.empty() && t - g_handled.front().at > kHandledWait) g_handled.erase(g_handled.begin());
    const int flag = g_handled.empty() ? 0 : g_handled.front().flag;
    if (!g_handled.empty()) g_handled.erase(g_handled.begin());
    BossSouls* e = flag ? souls_entry(flag, true) : nullptr;
    if (!e) {
        LOG_INFO("[coop] Our game paid %d souls with no boss defeat of ours to go with them: not told", souls);
        return true;
    }
    if (e->given) {
        e->own = true;
        LOG_INFO("[coop] Boss %d: our game's payment of its %d souls skipped (paid from another player's game already)",
                 flag, souls);
        return false;
    }
    if (e->own) return true;  // a second payment for one defeat: the others were told the first
    e->own = true;
    e->own_at = t;
    LOG_INFO("[coop] Boss %d: our game paid its %d souls (the others are told)", flag, souls);
    tell_souls(souls, flag);
    return true;
}

void remote_boss_souls(int souls, int flag) {
    if (souls <= 0 || flag <= 0 || g_invader || !g_active || !boss_defeat_flag(flag)) return;
    BossSouls* e = souls_entry(flag, true);
    if (!e || e->heard > 0) return;
    e->heard = souls;
    e->heard_at = now();
}

void set_boss_souls_listener(void (*fn)(int souls, int flag)) { g_souls_fn = fn; }

void defeat_rebase() { g_defeat_known = false; }

bool boss_defeat_flag(int id) {
    return std::find(std::begin(kBossDefeatFlags), std::end(kBossDefeatFlags), id) != std::end(kBossDefeatFlags);
}

// What goes home with a co-op guest who was in the session when it happened (the user's rule, 2026-11-25, in place of
// 1.4.0's "only what our own game did": being in the session counts as witnessing it, wherever in the host's world one
// stands). A change another player's game made and sent us (apply_remote_flag) is written into our own world too when
// it is world progress (goes_home_witnessed): a boss's defeat, the named world events below, and a map's own world flag
// (doors, gates, levers, lifts, ladders, shortcuts, one-time enemies, the cutscene events that open a way, a key door
// opened without our having the key). The host's world as it was before we came never comes home (it reaches us as a
// copy at the join, not through the flag setter). Left out, by the user's choice:
//  * the Firelink Altar and the Kiln of the First Flame (m18_00, 1180xxxx): the Lordvessel placed, the Lord Souls, the
//    Kiln's opening; they gate the endgame, and each player places their own (quick when they were there for it, a trek
//    through what they missed when they were not)
//  * the maps' NPC events (xxxx05xx); an NPC's own states (1000-1999) follow their own rules: a step goes home when the
//    NPC stood on the same step at home as in the host's world (rules.cpp, npc_alignment), whoever's game made it, and
//    an NPC's death always does (kNpcDeaths), with the NPC's other states cleared (the user's choice, 2026-11-25)
//  * the maps' event-state flags (xxxx5xxx: a fight's phase, an event's own working flags): no progress.
// A world event can bring what it stands on in that world (kWorldEventNeeds): only that, never the bosses on the way.
struct WorldEvent {
    int flag;
    const char* name;
    int clear_lo, clear_hi;  // an NPC's state flags, all cleared at home before `flag` is set (0: none)
};
constexpr WorldEvent kWorldEvents[] = {
    {11010700, "the Undead Parish's Bell of Awakening rung", 0, 0},  // its lever's ObjAct flag and its event's end
    {11400200, "the Bell of Awakening in Quelaag's Domain rung", 0, 0},  // its event sets it at its end
    {11500200, "both bells rung: Sen's Fortress's gate open", 0, 0},  // the second bell's event sets it
    {11600100, "New Londo's water drained", 0, 0},
    {11510400, "Anor Londo darkened: Gwynevere is gone", 0, 0},
    {590, "the door between the Depths and Blighttown opened", 0, 0},  // a global flag (m10_00 event 11000110)
    // The Firekeepers. Anastacia of Astora (Firelink's 6060, states 1140-1169) cannot be killed by a player (event
    // 11020110's immortality); her death is Lautrec's murder (m10_02 event 11020555: both bells rung or Sen's gate open,
    // Lautrec free and alive: 1140 -> 1141). The other two die by the NPC death events (kNpcDeaths).
    {1141, "Anastacia of Astora, Firelink Shrine's Firekeeper, murdered by Lautrec", 1140, 1169},
    {1034, "the Darkmoon Knightess, Anor Londo's Firekeeper, is dead", 0, 0},
    {1272, "the Daughter of Chaos, Quelaag's Domain's Firekeeper, is dead", 0, 0},
};

// Every NPC's death as the game's own death events make it (each map's xxxx0520 and Firelink's 11020530, started with
// the NPC's entity, its state range and its dead flag: IF HP 0 -> the range cleared, the dead flag set). The range is
// the widest the game clears for that NPC in any map. Generated from the PTDE map scripts, 2026-11-25.
struct NpcDeath {
    int16_t dead, lo, hi;
};
constexpr NpcDeath kNpcDeaths[] = {
    {1005, 1000, 1029},  // entities 6001, 6002, 6003
    {1034, 1030, 1036},  // 6010 (the Darkmoon Knightess)
    {1073, 1060, 1074},  // 6023
    {1097, 1090, 1109},  // 6030, 6031, 6032, 6033
    {1115, 1110, 1119},  // 6040, 6041, 6043
    {1125, 1120, 1139},  // 6050, 6051
    {1177, 1170, 1189},  // 6070, 6073
    {1214, 1210, 1219},  // 6090, 6091
    {1224, 1220, 1229},  // 6100, 6101
    {1232, 1230, 1239},  // 1510600 (Gwynevere)
    {1242, 1240, 1249},  // 1510650
    {1254, 1250, 1259},  // 6130, 6131, 6132
    {1272, 1270, 1279},  // 1400700 (the Daughter of Chaos)
    {1284, 1280, 1289},  // 6160
    {1295, 1290, 1309},  // 6170
    {1315, 1310, 1319},  // 6180, 6181
    {1322, 1320, 1339},  // 6190
    {1342, 1340, 1343},  // 6200
    {1362, 1360, 1363},  // 6210
    {1382, 1380, 1399},  // 6220
    {1402, 1400, 1409},  // 6230
    {1412, 1410, 1413},  // 6240
    {1422, 1420, 1429},  // 6250
    {1462, 1460, 1489},  // 6270, 6271
    {1513, 1490, 1539},  // 6280, 6282, 6283, 6287
    {1548, 1540, 1569},  // 6290, 6291, 6292
    {1575, 1570, 1599},  // 6300, 6301 (Lautrec)
    {1604, 1600, 1619},  // 6310, 6311
    {1628, 1620, 1629},  // 6322
    {1702, 1700, 1709},  // 6370
    {1764, 1760, 1769},  // 6420, 6421
    {1823, 1820, 1839},  // 6720
    {1842, 1840, 1859},  // 6730
    {1864, 1860, 1869},  // 6740
    {1872, 1870, 1889},  // 6750
};

bool npc_death_flag(int id, int* lo, int* hi) {
    for (const auto& d : kNpcDeaths) {
        if (d.dead == id) {
            if (lo) *lo = d.lo;
            if (hi) *hi = d.hi;
            return true;
        }
    }
    return false;
}

const WorldEvent* world_event(int id) {
    for (const auto& e : kWorldEvents) {
        if (e.flag == id) return &e;
    }
    return nullptr;
}

bool world_event_flag(int id) { return world_event(id) != nullptr; }

const char* world_event_name(int id) {
    const WorldEvent* e = world_event(id);
    return e ? e->name : nullptr;
}

bool world_event_clears(int id, int* lo, int* hi) {
    const WorldEvent* e = world_event(id);
    if (e && e->clear_lo) {
        *lo = e->clear_lo;
        *hi = e->clear_hi;
        return true;
    }
    return npc_death_flag(id, lo, hi);
}

bool world_progress_flag(int id) {
    if (id < 10000000 || id >= 20000000) return false;
    if (id >= 11800000 && id <= 11809999) return false;  // the Firelink Altar and the Kiln: the endgame stays
    const int local = id % 10000;
    if (local >= 500 && local <= 599) return false;  // the maps' NPC events
    if (local >= 5000 && local <= 5999) return false;  // event state, no progress
    return true;
}

bool goes_home_witnessed(int id) {
    return boss_defeat_flag(id) || world_event_flag(id) || world_progress_flag(id) || npc_death_flag(id, nullptr, nullptr);
}

// What a world event stands on in a world that takes it home: set there too when still off, and only that (the user's
// rule: nothing that leaves that world inconsistent, nothing taken in bulk). Sen's Fortress's gate opens on both bells,
// so a guest who saw the second bell gets the first at home, even rung before they came, but not the Bell Gargoyles or
// Quelaag. The drain stands on its seal, the lifts below the water line on the drain, Anor Londo's darkness on
// Gwynevere's death (her states 1230-1239 cleared, 1232 set: m15_01 event 11510520 slot 2). The flags the game sets
// beside a death or a boss's defeat, read by talk scripts and menus only, come with them: the Daughter of Chaos's
// 140 and her chamber opening (m14_00 event 11400800), the Darkmoon Knightess's 151 (m15_01 11510533), Ornstein and
// Smough's 12 and 120 (m15_01 11510001 / 11510900), the DLC boss's 121 (m12_01 11210001). Not 402 (Bed of Chaos
// before the Lordvessel: the endgame) nor the endings 20 and 21.
constexpr WorldEventNeeds kWorldEventNeeds[] = {
    {11500200, {{11010700, 0, 0}, {11400200, 0, 0}}, 2},
    {11600100, {{11600101, 0, 0}}, 1},
    {11600211, {{11600100, 0, 0}}, 1},
    {11600221, {{11600100, 0, 0}}, 1},
    {11510400, {{1232, 1230, 1239}}, 1},
    {1272, {{11400800, 0, 0}, {140, 0, 0}}, 2},
    // Anastacia murdered: Lautrec has gone to Anor Londo with her soul (1578), where it can be won back.
    {1141, {{1578, 1570, 1599}}, 1},
    {1034, {{151, 0, 0}}, 1},
    {11510900, {{12, 0, 0}, {120, 0, 0}}, 2},
    {11510902, {{12, 0, 0}, {120, 0, 0}}, 2},
    {11510903, {{12, 0, 0}, {120, 0, 0}}, 2},
    {11210001, {{121, 0, 0}}, 1},
};

int world_event_needs(int id, const WorldEventNeed** needs) {
    for (const auto& e : kWorldEventNeeds) {
        if (e.flag == id) {
            *needs = e.needs;
            return e.count;
        }
    }
    return 0;
}

namespace {

void defeat_tick() {
    const uint32_t me = game::player();
    if (game::loading() || !me) {
        g_defeat_known = false;
        return;
    }
    // A session's end switches the flags read from the visited world's store to our own before the load home, where
    // a boss beaten in one world and not the other would look defeated. A switch of store starts the comparison over.
    // (The Moonlight Butterfly's 11200900 at the end of an invasion, 2026-10-26, was no such switch: it really died in
    // the invaded world, which is what sent the invader home.)
    uint32_t efm = 0, store = 0;
    if (read32(0x0137D7D4, &efm) && efm && read32(efm + 0x10C, &store) && store != g_defeat_store) {
        g_defeat_store = store;
        g_defeat_known = false;
    }
    uint32_t on = 0;
    for (size_t i = 0; i < sizeof(kBossDefeatFlags) / sizeof(kBossDefeatFlags[0]); ++i) {
        if (game::flag(kBossDefeatFlags[i])) on |= 1u << i;
    }
    if (g_defeat_known && (on & ~g_defeat_on)) {
        g_defeat_at = now();
        for (size_t i = 0; i < sizeof(kBossDefeatFlags) / sizeof(kBossDefeatFlags[0]); ++i) {
            if ((on & ~g_defeat_on) & (1u << i)) {
                LOG_INFO("[coop] Boss defeat flag %d is on: its rewards come over the next 5 s", kBossDefeatFlags[i]);
                souls_flag_on(kBossDefeatFlags[i], g_defeat_at);
            }
        }
    }
    g_defeat_on = on;
    g_defeat_known = true;
    boss_souls_tick();
    const bool fight = boss_fight() || rules::state().teammate_boss_fight;
    if (!local_dead()) {
        g_fight_over_at = 0;
    } else if (g_was_fight && !fight) {
        // Won: our gauge is still up with its boss dead (it comes down 10 s later). A lost fight or a rest is not
        // waited for here.
        for (int slot = 0; slot < 2; ++slot) {
            const uint32_t h = boss_handle(slot);
            if (h != 0xFFFFFFFF && rules::gauge_boss_dead(h)) g_fight_over_at = now();
        }
    }
    g_was_fight = fight;
}

const char* reward_pending() {
    const double t = now();
    if (g_defeat_at > 0 && t - g_defeat_at < kRewardAfterFlag) return "a boss's later rewards";
    if (g_fight_over_at > 0 && t - g_fight_over_at < kRewardWait && g_defeat_at < g_fight_over_at - 2.0) {
        return "a boss's defeat (its rewards)";
    }
    return nullptr;
}

// Our death keeps the world: it costs a Crimson Blossom, unless the team defeated a boss while we were down (the
// fight we fell in was won). Shown on screen, as the game's own item boxes are not (items.cpp).
void give_death_blossom() {
    if (!g_cfg.death_debuffs || g_invader || !g_blossom_give_fn) return;
    if (g_fell_at > 0 && g_defeat_at >= g_fell_at) {
        LOG_INFO("[coop] No Crimson Blossom for this death: the team defeated a boss while we were down");
        return;
    }
    if (!g_blossom_give_fn()) return;
    const int n = g_blossom_count_fn ? g_blossom_count_fn() : 1;
    LOG_INFO("[coop] A Crimson Blossom for this death (%d held)", n);
    text::show(L"Crimson Blossom received: maximum HP lowered until anyone rests");
}

}  // namespace

// The Death Knell's price (knell.cpp, 1.5.0): a Crimson Blossom, as a death gives one, with DeathDebuffs off too (the
// setting is about deaths; the knell's price is its own).
int blossoms_held() { return g_blossom_count_fn ? g_blossom_count_fn() : 0; }

bool give_knell_blossom() {
    if (g_invader || !g_blossom_give_fn) return false;
    if (!g_blossom_give_fn()) return false;
    const int n = g_blossom_count_fn ? g_blossom_count_fn() : 1;
    LOG_INFO("[coop] A Crimson Blossom for the Death Knell (%d held)", n);
    return true;
}

namespace {

// The respawn warp that waited (limbo, a team wipe) goes ahead.
void respawn_now() {
    if (rules::prepare_warp_kick(local_dead())) return;
    if (g_active) session::note_respawn_went(keep_dead_on_reload());
    g_bypass = true;
    g_warp_orig();
    g_bypass = false;
}

// Limbo's respawn goes ahead; after a team wipe it waits for the team's at the barrier like any other.
void release_limbo(const char* why, bool wipe = false) {
    if (!g_limbo) return;
    g_limbo = false;
    LOG_INFO("[coop] Limbo ends (%s)", why);
    if (wipe && !g_team_asked && local_dead()) {
        g_team_asked = true;
        if (session::team_respawn_wait()) {
            g_team_hold = true;
            return;
        }
    }
    respawn_now();
}

// Boss gauges on screen (limbo waits for a boss fight to end).
uint32_t boss_handle(int slot) {
    uint32_t mm = 0, h = 0xFFFFFFFF;
    if (!read32(kMenuManVar, &mm) || !mm) return 0xFFFFFFFF;
    read32(mm + (slot ? 0xF78 : 0xF64), &h);
    return h;
}

// ---------------------------------------------------------------- scaling
// Every enemy gets the scaling row for the number of other co-op players in the session (1..5); bosses get the boss
// row, as in Remastered Seamless Co-op: characters on team 7, and every boss with a health bar (rules::gauge_boss_chrs),
// since some are on the enemies' team 6: the Bell Gargoyles had the enemy row (2026-10-25: the second one died at
// 1799 max HP, 999 x 1.8, against the boss row's 3097, and Solaire seemed to cut through it).
constexpr int kBossTeam = 7;

// The game's own boss buff for co-op (EMEVD 2009[04] Activate Multiplayer-dependant Buffs, at almost every boss fight's
// start: 0xD77620, edx = the event proxy, stdcall(entity), runs the script Lua_MultiDoping) came on top of the boss row:
// the first gargoyle's 2698 max HP was 999 x 1.8 x 1.5. Remastered Seamless Co-op makes its ApplyMultiDoping do
// nothing; so do the two calls here (0xBC0189, 0xBC01A0) while Prepare to Co-op is on.
constexpr uint32_t kMultiDoping = 0x00D77620;
constexpr uint32_t kMultiDopingSites[] = {0x00BC0189, 0x00BC01A0};

void __stdcall no_multi_doping(int entity) {
    static std::set<int> logged;
    if (logged.size() < 40 && logged.insert(entity).second) {
        LOG_INFO("[coop] Boss %d: the game's own co-op buff left out (BossHealthScaling does it)", entity);
    }
}

template <typename F>
void each_enemy(F&& fn) {
    uint32_t wcm = 0, sets_info = 0, nsets = 0;
    if (!read32(kWorldChrManVar, &wcm) || !wcm || !read32(wcm + 0x10, &sets_info) || !sets_info ||
        !read32(sets_info + 0xC, &nsets)) {
        return;
    }
    for (uint32_t k = 0; k < nsets + 2 && k < 64; ++k) {
        uint32_t set = 0, n = 0, entries = 0;
        if (!read32(wcm + 0x240 + k * 4, &set) || !set || !read32(set, &n) || !read32(set + 4, &entries)) continue;
        for (uint32_t i = 0; i < n && i < 4096; ++i) {
            uint32_t chr = 0, vt = 0;
            if (!read32(entries + i * 0x20, &chr) || !chr || !read32(chr, &vt)) continue;
            if (vt == kEnemyVtable) fn(chr);
        }
    }
}

// An enemy's net handle (chr+0x78: block << 11 | place, the same in every game), as the kNear lists carry it.
bool net_handle(uint32_t chr, uint16_t* out) {
    uint32_t h = 0;
    if (!read32(chr + 0x78, &h) || static_cast<int>(h) < 0 || h > 0xFFFF) return false;
    *out = static_cast<uint16_t>(h);
    return true;
}

// Our game runs it (the kill souls' test): WorldChrMan's pass gives it an update rate, not -1.
bool runs_here(uint32_t chr) {
    uint32_t rate = 0;
    return read32(chr + 0xF4, &rate) && rate != 0xFFFFFFFF;
}

bool on_our_list(uint16_t handle) {
    const auto it = g_ran.find(handle);
    return it != g_ran.end() && (g_ran_frozen || now() - it->second <= kNearKeep);
}

// The scaling level of this enemy (extra co-op players for it): the session's, or with VicinityScaling the co-op
// players whose games run it less one (see the scaling by vicinity above).
int enemy_level(uint32_t chr) {
    if (!g_active) return 0;
    const int session_level = std::max(0, std::min(kMaxLevel, g_players - 1));
    uint16_t handle = 0;
    if (!g_vicinity || !session_level || !net_handle(chr, &handle)) return session_level;
    int n = session::near_count(handle);
    if (!g_invader && on_our_list(handle)) ++n;
    return std::max(0, std::min(session_level, n - 1));
}

// Diagnostic for the 2026-10-13 report (an enemy the guest hit died with health left on the guest's bar): every
// 0.1 s the hurt enemies' health is sampled, and a death that came while this game last showed more than 10 % is
// logged with both numbers, in both games. Each game's scaling level is logged when it changes.
std::map<uint32_t, std::pair<int, int>> g_enemy_hp;  // EnemyIns -> last HP, max HP while hurt
int g_logged_level = -1;
int g_hp_left_logs = 0;

// The 2026-11-01 report: an enemy whose health was gone in two players' games fought on, then stood idle, never died
// and was there until a rest. An enemy whose health reads 1 or less for 4 s while it still attacks (an animation of
// 3000-4999, as the 20 s holds of attack 3040 then: a corpse attacks nothing), or that reads 0 with no death begun
// (chr+0x1FF bit 5), is logged once with what decides it.
struct LowHp {
    double since = 0;
    int action = -2;
    double action_at = 0;
    bool told = false;
};
std::map<uint32_t, LowHp> g_low_hp;
int g_low_hp_lines = 0;
std::set<uint32_t> g_seen_up;  // enemies seen alive (above 0 HP) since the last load

// An enemy that keeps changing hands between games: its AI starts over in each, so it turns, stops and walks off again.
// For the 2026-11-01 report of a hollow that moved oddly near the Undead Burg's bonfire while two players stood there
// for a long while. Logged once per enemy when it changed hands six times within 30 s, with how far we are from it.
struct Hands {
    int mover = -1;
    std::vector<double> changes;
    bool told = false;
};
std::map<uint32_t, Hands> g_hands;
int g_hands_lines = 0;

// The Undead Burg's first hollows, for the 2026-11-01 reports of an ambusher that hung back for seconds and then
// fought without its jump: the four armored hollows by the sewer from Firelink Shrine (no entity id, so no event of
// theirs: the jump is their AI's, think 254002 / 254006 / 254007) and the one behind the crates (1010102, event
// 11015110). Each is taken by where it stands after a load; while we are within 15 m of it, who moves it, its AI, the
// animation it plays and our bid are logged when they change.
struct Spot {
    float x, y, z;
    const char* name;
};
constexpr Spot kWatchedSpots[] = {{-53.1f, -22.7f, -24.0f, "sewer hollow A"},
                                  {-47.3f, -22.7f, -28.0f, "sewer hollow B"},
                                  {-57.0f, -22.8f, -31.0f, "sewer hollow C"},
                                  {-62.6f, -23.3f, -28.6f, "sewer hollow D"},
                                  {-28.7f, -19.8f, -74.6f, "crate hollow 1010102"}};
constexpr int kBurg = 0x0A010000;
struct SpotWatch {
    int spot = -1;
    int mover = -1;
    int ai = -1;
    int anim = -2;
    bool close = false;
};
std::map<uint32_t, SpotWatch> g_spot_watch;
int g_spot_lines = 0;

void watch_spot(uint32_t chr) {
    if (g_spot_lines >= 200) return;
    game::Vec3 at{}, me{};
    if (!game::chr_position(chr, &at) || !game::position(&me, nullptr)) return;
    auto it = g_spot_watch.find(chr);
    if (it == g_spot_watch.end()) {
        if (g_spot_watch.size() > 512) return;
        SpotWatch w;
        for (int i = 0; i < static_cast<int>(std::size(kWatchedSpots)); ++i) {
            const Spot& s = kWatchedSpots[i];
            const float dx = at.x - s.x, dy = at.y - s.y, dz = at.z - s.z;
            if (dx * dx + dy * dy + dz * dz < 1.5f * 1.5f && game::map_id() >> 24 == kBurg >> 24) w.spot = i;
        }
        it = g_spot_watch.emplace(chr, w).first;
    }
    SpotWatch& w = it->second;
    if (w.spot < 0) return;
    const float dx = at.x - me.x, dy = at.y - me.y, dz = at.z - me.z;
    const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
    const bool is_close = d <= 15.0f;
    uint32_t current = 0, own_ai = 0, net_ai = 0, ctrl = 0, anim = 0xFFFFFFFF;
    read32(chr + 0x2C, &current);
    read32(chr + 0x410, &own_ai);
    read32(chr + 0x414, &net_ai);
    if (read32(chr + 0x28, &ctrl) && ctrl) anim = static_cast<uint32_t>(game::chr_action(chr));
    const int mover = current && current == own_ai ? 1 : current && current == net_ai ? 2 : 0;
    const int ai = rules::enemy_ai_off(chr) ? 0 : 1;
    const int a = static_cast<int>(anim);
    if (is_close && (!w.close || mover != w.mover || ai != w.ai || a != w.anim)) {
        ++g_spot_lines;
        int32_t rate = 0;
        read32(chr + 0xF4, reinterpret_cast<uint32_t*>(&rate));
        LOG_INFO("[coop] %s (%08X): %.1f m from us, moved by %s, AI %s, animation %d, rate %d, our bid %u%s",
                 kWatchedSpots[w.spot].name, chr, d,
                 mover == 1 ? "this game" : mover == 2 ? "another game" : "neither", ai ? "on" : "off", a,
                 static_cast<int>(rate), rules::bid_for(chr), w.close ? "" : " (we came near)");
    } else if (!is_close && w.close && ++g_spot_lines <= 200) {
        LOG_INFO("[coop] %s: we are past it (%.0f m)", kWatchedSpots[w.spot].name, d);
    }
    w.close = is_close;
    w.mover = mover;
    w.ai = ai;
    w.anim = a;
}

void watch_hands(uint32_t chr) {
    uint32_t current = 0, own_ai = 0, net_ai = 0;
    if (!read32(chr + 0x2C, &current) || !read32(chr + 0x410, &own_ai) || !read32(chr + 0x414, &net_ai)) return;
    const int mover = current && current == own_ai ? 1 : current && current == net_ai ? 2 : 0;
    if (g_hands.size() > 1024) g_hands.clear();
    Hands& h = g_hands[chr];
    if (h.mover == mover) return;
    const bool first = h.mover < 0;
    h.mover = mover;
    if (first || h.told) return;
    const double t = now();
    h.changes.push_back(t);
    h.changes.erase(std::remove_if(h.changes.begin(), h.changes.end(), [t](double c) { return t - c > 30.0; }),
                    h.changes.end());
    if (h.changes.size() < 6 || g_hands_lines >= 30) return;
    h.told = true;
    ++g_hands_lines;
    uint32_t entity = 0;
    read32(chr + 0x208, &entity);
    game::Vec3 at{}, me{};
    const bool where = game::chr_position(chr, &at) && game::position(&me, nullptr);
    const float dx = at.x - me.x, dy = at.y - me.y, dz = at.z - me.z;
    LOG_INFO("[coop] Enemy %08X (entity %d) changed hands %zu times in 30 s here (now moved by %s); at (%.1f, %.1f, "
             "%.1f), %.0f m from us; our bid now %u", chr, static_cast<int>(entity), h.changes.size(),
             mover == 1 ? "this game" : mover == 2 ? "another game" : "neither", at.x, at.y, at.z,
             where ? std::sqrt(dx * dx + dy * dy + dz * dz) : -1.0f, rules::bid_for(chr));
}

bool group_active(uint32_t chr);

// `was_up`: we saw it alive (above 0 HP) at the last look. One already dead when we first saw it (the dead of a load,
// inactive here: rate -1) is not watched: in the 2026-11-01 test such enemies used up each game's 20 lines.
// Watched from 0 HP, where the game's death is: a living enemy can stand at 1 HP and fight on (the scaling keeps a
// living enemy's share at 1 at least: xplay13 on 2026-12-02, a guest's hit took one from 136 to 2, the scaling made it
// 1/256, and both games logged that it "still attacks" at 1 HP, as the watch did from 1 HP then).
void watch_low_hp(uint32_t chr, int h, int m, bool was_up) {
    if (h > 0 || m <= 0) {
        g_low_hp.erase(chr);
        return;
    }
    const double t = now();
    uint32_t ctrl = 0, action = 0xFFFFFFFF;
    if (read32(chr + 0x28, &ctrl) && ctrl) action = static_cast<uint32_t>(game::chr_action(chr));
    LowHp& w = g_low_hp[chr];
    if (w.since == 0) w = LowHp{t, static_cast<int>(action), t, !was_up};
    if (static_cast<int>(action) != w.action) {
        w.action = static_cast<int>(action);
        w.action_at = t;
    }
    // A death begun: asked (0x1FF bit 5) or run (bit 7, set by its last step 0xE78A40 at 0xE78B31 on every death
    // path; its drops set bits 6 and 0), as zombie_check reads it. The game clears bit 5 again while the character's
    // group reads inactive here (0xE80790 at 0xE8083A), so bit 5 alone took dead enemies lying in their death
    // animation (2200, 2205, then 2250, 2255) for ones whose death had not begun (xplay8, xplay10, xplay11: 1FF C1).
    // A death runs in the character's update, so one this game does not update (WorldChrMan's rate -1: its map part
    // not active here, as runs_here reads it) cannot begin it here. The map events' Force Character Death (0xD799E0:
    // SetHP 0, then the death asked) keeps such enemies dead at every load and rest, and their death stays asked
    // (death state 2) with no bit left (xplay12: 14 lines at the Remastered host's reload, 1FF 00, rate -1). Such an
    // enemy is left alone until this game updates it.
    uint8_t f1ff = 0;
    read8(chr + 0x1FF, &f1ff);
    const bool acting = w.action >= 3000 && w.action < 5000;
    const bool no_death = h <= 0 && !(f1ff & 0xA0) && runs_here(chr);
    if (w.told || t - w.since < 4.0 || !(acting || no_death) || g_low_hp_lines >= 20) return;
    w.told = true;
    ++g_low_hp_lines;
    uint32_t entity = 0, f1fc = 0, rate = 0, current = 0, own = 0, net = 0, team = 0, manip = 0, death = 0xFFFFFFFF;
    uint32_t part = 0;
    uint8_t ai = 0, part_flags = 0;
    const bool has_part = read32(chr + 0xC, &part) && part && read8(part + 0x14, &part_flags);  // bit 0: disabled
    read32(chr + 0x208, &entity);
    read32(chr + 0x1FC, &f1fc);
    read32(chr + 0xF4, &rate);
    read32(chr + 0x2C, &current);
    read32(chr + 0x410, &own);
    read32(chr + 0x414, &net);
    read32(chr + 0x74, &team);
    if (ctrl) read8(ctrl + 0xC0, &ai);
    if (ctrl && read32(ctrl + 0x2C, &manip) && manip) read32(manip + 0x1C4, &death);  // 2: a death asked (0xE80790)
    LOG_INFO("[coop] Enemy %08X (entity %d, team %u): its health has read %d/%d for %.0f s but it %s (animation %d, "
             "moved by %s, AI %s, host's report %d, flags 1FC %08X, rate %d, death state %d, group %s, disabled %s)",
             chr, static_cast<int>(entity), team, h, m, t - w.since, acting ? "still attacks" : "has not begun to die",
             w.action, !current ? "nothing" : current == own ? "this game" : current == net ? "another game" : "neither",
             (ai & 1) ? "on" : "off", session::guest() ? rules::host_hp_report(chr) : -2, f1fc, static_cast<int>(rate),
             static_cast<int>(death), group_active(chr) ? "active" : "inactive",
             has_part ? ((part_flags & 1) ? "yes" : "no") : "?");
}

// An enemy at 0 HP that lives on. The 2026-11-15 test: Burg hollows near the guest stood at 0 HP for minutes (one
// idle, 0 HP, moved by the host's own AI, its death never begun there), and the host's rests brought them back where
// they stood, where they died at once and paid their souls ("they respawn but die instantly"); the 2026-11-01 report,
// an enemy that "never died and was there until a rest", was the same. A character's death (0xE80790, esi = the
// character, 0x1FF bit 5 set first, as the game's damage receiver 0xE413B0 does it) is only a request to its
// manipulator (ChrCtrl+0x2C, +0x1C4 = 2), dropped when its map part's group is inactive here, and the health that
// takes an enemy to 0 can come without one: the host's HP report sets it with no death test, and a damage packet for
// an enemy whose group is inactive here sets it with none either. Such enemies had changed hands between the games
// every few seconds as they died ("changed hands 6 times in 30 s"), each change a new manipulator. An enemy (team 6,
// no boss) that our own AI moves, that this game updates, whose group is active, whose death has not begun here (its
// souls not given: 0x1FF bit 7) and that has read 0 HP for kZombieWait gets the game's own death here; the other
// games' copies follow the game that moves it. One whose death began (a Catacombs skeleton that falls apart and gets
// up again) is left alone.
constexpr uint32_t kChrDeath = 0x00E80790;  // esi = the character
constexpr double kZombieWait = 3.0;
std::map<uint32_t, double> g_zero_since;  // an enemy reading 0 HP with no death begun -> since when (cleared on loads)
std::set<uint32_t> g_zombie_done;
int g_zombie_lines = 0;
double g_reset_seen = -100;  // the last world reset (a rest) seen in progress here

bool group_active(uint32_t chr) {
    uint32_t part = 0, group = 0;
    uint8_t f = 0;
    if (!read32(chr + 0xC, &part) || !part) return false;
    return !(read32(part + 0x1C, &group) && group && read8(group + 0x14, &f) && (f & 1));
}

bool request_death(uint32_t chr) {
    __try {
        *ptr<uint8_t>(chr + 0x1FF) |= 0x20;
        __asm {
            push esi
            mov esi, chr
            mov eax, kChrDeath
            call eax
            pop esi
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

void zombie_check(uint32_t chr, int h, int m, bool was_up) {
    if (h > 0 || m <= 0 || !was_up || !g_active || g_invader) {
        g_zero_since.erase(chr);
        if (h > 0) g_zombie_done.erase(chr);  // alive again (a rest): watched anew
        return;
    }
    if (g_zombie_done.count(chr)) return;
    uint32_t wcm = 0, reset = 0;
    if (read32(kWorldChrManVar, &wcm) && wcm && read32(wcm + kWorldReset, &reset) && reset != 0) g_reset_seen = now();
    uint8_t f1ff = 0;
    uint32_t team = 0, current = 0, own = 0;
    if (!read8(chr + 0x1FF, &f1ff) || (f1ff & 0xA0) || !read32(chr + 0x74, &team) || team != 6 ||
        !read32(chr + 0x2C, &current) || !read32(chr + 0x410, &own) || !current || current != own ||
        !runs_here(chr) || !group_active(chr) || now() - g_reset_seen < 3.0 || game::loading()) {
        g_zero_since.erase(chr);
        return;
    }
    // Only one that acts alive: standing, walking (animations under 1000) or attacking (3000-4999). A fall, a
    // knock-down or a pile of bones (2000s), a death and an event animation are left as they are.
    uint32_t ctrl = 0, anim = 0xFFFFFFFF;
    if (read32(chr + 0x28, &ctrl) && ctrl) anim = static_cast<uint32_t>(game::chr_action(chr));
    const int a = static_cast<int>(anim);
    if (!(a < 1000 || (a >= 3000 && a < 5000))) {
        g_zero_since.erase(chr);
        return;
    }
    const double t = now();
    const auto it = g_zero_since.emplace(chr, t).first;
    if (t - it->second < kZombieWait) return;
    std::vector<uint32_t> bosses;
    rules::gauge_boss_chrs(&bosses);
    if (std::find(bosses.begin(), bosses.end(), chr) != bosses.end()) return;
    g_zero_since.erase(it);
    if (g_zombie_done.size() < 4096) g_zombie_done.insert(chr);
    uint32_t entity = 0;
    read32(chr + 0x208, &entity);
    const bool ok = request_death(chr);
    if (++g_zombie_lines <= 30) {
        game::Vec3 at{};
        game::chr_position(chr, &at);
        LOG_INFO("[coop] Enemy %08X (entity %d) stood at 0 HP for %.0f s with no death, moved by this game (animation "
                 "%d, 1FF %02X, at %.1f, %.1f, %.1f): its death %s", chr, static_cast<int>(entity), kZombieWait,
                 static_cast<int>(anim), f1ff, at.x, at.y, at.z, ok ? "runs now" : "faulted");
    }
}

// The copies of enemies other games move, near us, every 30 s: their updates, stalls (an update that came after the copy
// had covered the one before, so it stood until it came) and the longest gap. The players' copies stalled once or twice
// a second on a good link until their smoothing covered the late tail (netrate.cpp, 2026-11-01); this says whether the
// enemies' do too. Bosses are left to their own lines (rules.cpp, boss_copy_tick reads their counts).
// What an enemy near us does in the moments after it changes hands (2026-11-05: enemies "landing flat on their face
// or back" after the AI changed hands, as if airborne for a frame or two, then getting up). At the change the game swaps
// the enemy's controller (0xE5A940: its own AI chr+0x410 when this game moves it, else the network's chr+0x414) and
// starts the new one from the enemy's physics position; the game that lets it go then follows the new mover's updates,
// which show it where that game had it. Each frame, for the enemies within kHandOffNear of us: when one changes hands,
// its animations (ChrCtrl+0x350) and its height are kept for kHandOffWatch, and one line says what they did: the
// animations in order with their time, how far it rose or sank from where it was, and its biggest move up or down in a
// single frame. The next test's log names the animation of such a fall and the game it happens in.
constexpr float kHandOffNear = 30.0f;
constexpr double kHandOffWatch = 2.5;
struct HandOff {
    int mover = 0;
    double at = 0;
    game::Vec3 from{};
    float py = 0, lo = 0, hi = 0, step = 0;
    double step_at = 0;
    int anim = -2;
    std::string anims;
};
std::map<uint32_t, int> g_near_mover;  // the mover of each enemy near us, last frame
std::map<uint32_t, HandOff> g_handoffs;
int g_handoff_lines = 0;

// Enemies in the fall pose on the ground (2.8.0 diagnostics; the user's 2026-11-28 session): another game's enemy, its
// copy here airborne ([body+0x1CC]) and playing the fall while the updates slid it along the floor, until it snapped
// into its own animation (the Undead Burg's Black Knight among them, standing still). Each enemy within kHandOffNear
// whose copy here stays airborne over kAirWatch without dropping (a fall drops) gets one line with its flags.
constexpr double kAirWatch = 1.0;
struct AirWatch {
    double since = 0;
    float y = 0;
    bool told = false;
};
std::map<uint32_t, AirWatch> g_air;
int g_air_lines = 0;

void air_watch(uint32_t chr, const game::Vec3& at, int mover, double t) {
    uint32_t ctrl = 0, body = 0;
    uint8_t air = 0, held = 0, ground = 0;
    if (!read32(chr + 0x28, &ctrl) || !ctrl || !read32(ctrl + 0x1C, &body) || !body || !read8(body + 0x1CC, &air)) return;
    if (air != 1) {
        g_air.erase(chr);
        return;
    }
    auto it = g_air.find(chr);
    if (it == g_air.end()) {
        g_air[chr] = AirWatch{t, at.y, false};
        return;
    }
    AirWatch& w = it->second;
    if (at.y < w.y - 0.5f) {  // dropping: a real fall
        w.since = t;
        w.y = at.y;
        return;
    }
    if (w.told || t - w.since < kAirWatch || g_air_lines >= 30) return;
    w.told = true;
    ++g_air_lines;
    read8(body + 0x1CF, &held);
    read8(body + 0x32, &ground);
    uint32_t entity = 0, anim = 0xFFFFFFFF;
    read32(chr + 0x208, &entity);
    anim = static_cast<uint32_t>(game::chr_action(chr));
    LOG_INFO("[coop] Enemy %08X (entity %d) has been in the air here %.1f s without falling (the fall pose): at (%.1f, "
             "%.1f, %.1f), moved by %s, held %u, ground found %u, animation %d",
             chr, static_cast<int>(entity), t - w.since, at.x, at.y, at.z,
             mover == 1 ? "this game" : mover == 2 ? "another game" : "?", held, ground, static_cast<int>(anim));
}

void handoff_tick() {
    if (!g_active || game::loading()) return;
    if (g_air.size() > 1024) g_air.clear();
    if (g_handoff_lines >= 40 && g_air_lines >= 30) return;
    game::Vec3 me{};
    if (!game::position(&me, nullptr)) return;
    const double t = now();
    if (g_near_mover.size() > 2048) g_near_mover.clear();
    each_enemy([&](uint32_t chr) {
        game::Vec3 at{};
        if (hp(chr) <= 0 || !game::chr_position(chr, &at)) return;
        const float dx = at.x - me.x, dy = at.y - me.y, dz = at.z - me.z;
        if (dx * dx + dy * dy + dz * dz > kHandOffNear * kHandOffNear) {
            g_near_mover.erase(chr);
            return;
        }
        uint32_t current = 0, own_ai = 0, net_ai = 0, ctrl = 0, anim = 0xFFFFFFFF;
        read32(chr + 0x2C, &current);
        read32(chr + 0x410, &own_ai);
        read32(chr + 0x414, &net_ai);
        if (read32(chr + 0x28, &ctrl) && ctrl) anim = static_cast<uint32_t>(game::chr_action(chr));
        const int mover = current && current == own_ai ? 1 : current && current == net_ai ? 2 : 0;
        air_watch(chr, at, mover, t);
        auto it = g_near_mover.find(chr);
        if (it != g_near_mover.end() && it->second != mover && mover != 0 && it->second != 0) {
            HandOff h;
            h.mover = mover;
            h.at = t;
            h.from = at;
            h.py = at.y;
            g_handoffs[chr] = h;
        }
        g_near_mover[chr] = mover;
        auto w = g_handoffs.find(chr);
        if (w == g_handoffs.end()) return;
        HandOff& h = w->second;
        const float rel = at.y - h.from.y;
        h.lo = std::min(h.lo, rel);
        h.hi = std::max(h.hi, rel);
        const float step = at.y - h.py;
        if (std::fabs(step) > std::fabs(h.step)) {
            h.step = step;
            h.step_at = t - h.at;
        }
        h.py = at.y;
        if (static_cast<int>(anim) != h.anim) {
            h.anim = static_cast<int>(anim);
            char one[32];
            std::snprintf(one, sizeof(one), "%s%d@%.2f", h.anims.empty() ? "" : " ", h.anim, t - h.at);
            if (h.anims.size() < 200) h.anims += one;
        }
    });
    for (auto it = g_handoffs.begin(); it != g_handoffs.end();) {
        HandOff& h = it->second;
        if (t - h.at < kHandOffWatch) {
            ++it;
            continue;
        }
        uint32_t entity = 0;
        read32(it->first + 0x208, &entity);
        if (++g_handoff_lines <= 40) {
            const float dx = h.from.x - me.x, dz = h.from.z - me.z;
            LOG_INFO("[coop] Enemy %08X (entity %d) came to %s %.0f m from us; in %.1f s after: animations %s; height "
                     "%+.2f to %+.2f m from where it was, biggest one-frame move %+.2f m at %.2f s",
                     it->first, static_cast<int>(entity), h.mover == 1 ? "this game" : "another game",
                     std::sqrt(dx * dx + dz * dz), kHandOffWatch, h.anims.empty() ? "none" : h.anims.c_str(), h.lo,
                     h.hi, h.step, h.step_at);
        }
        it = g_handoffs.erase(it);
    }
}

void enemy_stall_tick() {
    static double last = 0;
    static int lines = 0;
    static std::map<uint32_t, double> read_at;  // a copy's manipulator -> when its counts were last read
    if (!g_active || game::loading() || lines >= 120 || now() - last < 30.0) return;
    const double window = last > 0 ? now() - last : 0;
    last = now();
    if (read_at.size() > 1024) read_at.clear();
    int copies = 0, updates = 0, stalls = 0, longest = 0, smooth = 0, stalling = 0;
    each_enemy([&](uint32_t chr) {
        uint32_t current = 0, net_ai = 0, team = 0;
        if (!read32(chr + 0x2C, &current) || !read32(chr + 0x414, &net_ai) || !current || current != net_ai) return;
        if (read32(chr + 0x74, &team) && static_cast<int>(team) == kBossTeam) return;
        game::Vec3 at{}, me{};
        if (!game::chr_position(chr, &at) || !game::position(&me, nullptr)) return;
        const float dx = at.x - me.x, dy = at.y - me.y, dz = at.z - me.z;
        if (dx * dx + dy * dy + dz * dz > 40.0f * 40.0f) return;
        netrate::CopyStats st;
        if (!netrate::copy_stats(net_ai, &st)) return;
        double& r = read_at[net_ai];
        const bool counted = window > 0 && now() - r <= window + 1.0;  // read last time too: these are this window's
        r = now();
        if (!counted || st.updates == 0) return;
        ++copies;
        updates += st.updates;
        stalls += st.stalls;
        if (st.stalls > 0) ++stalling;
        if (st.max_gap_ms > longest) longest = st.max_gap_ms;
        smooth += st.smoothing_ms;
    });
    if (!copies) return;
    ++lines;
    LOG_INFO("[coop] Enemy copies other games move, within 40 m, last %.0f s: %d copies, %.1f updates a second each, "
             "%d stalls (%.1f a copy every 10 s, %d copies with any), longest gap %d ms, smoothing %d ms on average",
             window, copies, updates / window / copies, stalls, stalls * 10.0 / window / copies, stalling, longest,
             smooth / copies);
}

void enemy_hp_tick() {
    static double last = 0;
    if (!g_active || now() - last < 0.1) return;
    last = now();
    std::set<uint32_t> seen;
    each_enemy([&](uint32_t chr) {
        const int h = hp(chr), m = max_hp(chr);
        auto it = g_enemy_hp.find(chr);
        const bool was_up = g_seen_up.count(chr) > 0;
        if (h > 0 && g_seen_up.size() < 4096) g_seen_up.insert(chr);
        watch_low_hp(chr, h, m, was_up);
        zombie_check(chr, h, m, was_up);
        watch_hands(chr);
        watch_spot(chr);
        if (h <= 0) {
            if (it != g_enemy_hp.end() && it->second.second > 0 && it->second.first * 10 > it->second.second &&
                ++g_hp_left_logs <= 40) {
                LOG_INFO("[coop] An enemy died here with %d/%d HP still shown 0.1 s before (scaling level %d)",
                         it->second.first, it->second.second, g_logged_level);
            }
            if (it != g_enemy_hp.end()) g_enemy_hp.erase(it);
            return;
        }
        if (h >= m) {
            if (it != g_enemy_hp.end()) g_enemy_hp.erase(it);
            return;
        }
        seen.insert(chr);
        g_enemy_hp[chr] = {h, m};
    });
    for (auto it = g_enemy_hp.begin(); it != g_enemy_hp.end();) {
        it = seen.count(it->first) ? std::next(it) : g_enemy_hp.erase(it);
    }
}

// The max HP our scaling row gives an enemy whose max HP is `base` (the game multiplies by the row's maxHpRate).
int scaled_max(int base, int id) {
    const int i = row_index(id);
    if (i < 0 || !g_rows_ready) return base;
    float rate = 1.0f;
    std::memcpy(&rate, rows_now()[i] + 0x10, 4);
    return static_cast<int>(static_cast<float>(base) * rate);
}

// `m` is the max HP one of our scaling rows other than `except` gives an enemy of max HP `base` (0: any of them): the
// max the game worked out for it at another player count. Enemy and boss rows alike (an enemy can become a boss), and
// the rows of no extra player too: with a Bloody Mary held they give more than the enemy's own max (x1.17 with one at
// the default EnemyHealthScaling), and with VicinityScaling an enemy one player runs alone has them. Left out, an
// enemy that player walked away from kept that max in their game when a teammate came to it (Grok review 064550aa).
bool other_level_max(int base, int m, int except) {
    static const int kFirst[8] = {kScaleEnemy, kScaleBoss,   kScaleEnemy2, kScaleBoss2,
                                  kScaleEnemy0, kScaleBoss0, kScaleEnemy3, kScaleBoss3};
    static const int kCount[8] = {5, 5, 2, 2, 1, 1, kLevels3, kLevels3};
    for (int k = 0; k < 8; ++k) {
        for (int n = 0; n < kCount[k]; ++n) {
            const int id = kFirst[k] + n;
            if (id != except && std::abs(scaled_max(base, id) - m) <= 1) return true;
        }
    }
    return false;
}

// The game works out an enemy's max HP from its effects only while it updates the enemy: one far from this game's
// player (its update rate) keeps the max HP it had, with our scaling effect on it. HP and damage go between the
// games as numbers, so that copy was hurt by the same amounts as a nearby, scaled one and died first: in the
// 2026-10-23 test the host at Firelink saw a Burg hollow die at 14/85 HP while the guest's copy stood at 43/114,
// each down 71, and a Black Knight died in the host's game part of the way through the guest's fight. Such a copy
// gets the scaled max HP here (the damage it took kept), as the game itself gives it once the enemy updates again.
// The health that goes with a new max HP `to` in place of `m`: a bigger max keeps the points lost (the damage taken
// counts the same in every game), a smaller one the share of health (the points lost could leave nothing).
int settled_hp(int h, int m, int to) {
    if (to >= m) return std::max(1, std::min(to, h >= m ? to : to - (m - h)));
    return std::max(1, std::min(to, static_cast<int>(static_cast<double>(h) * to / m + 0.5)));
}

// Gives an enemy the game does not update the max HP `to` in place of `m`, with the health `h`. The game's growth
// reference (+0x2F4) moves with it (see the Bloody Mary above): once the game updates the enemy again it works the
// same max out, and without this it added the growth to the health a second time. An effect given while the game did
// not update the enemy is not counted in its first update: that one is watched (first_update_tick).
void force_max(uint32_t chr, int want, int m, int to, int h) {
    *ptr<int>(chr + 0x2D8) = to;
    *ptr<int>(chr + 0x2D4) = h;
    if (to > m) {
        uint32_t ref = 0;
        if (read32(chr + 0x2F4, &ref)) *ptr<int>(chr + 0x2F4) = static_cast<int>(ref) + (to - m);
    }
    g_forced_max[chr] = to;
    const uint32_t node = to > m ? find_effect(chr, want, nullptr) : 0;
    if (node && !counted(node)) {
        g_first_update[chr] = FirstUpdate{to, h};
    } else {
        g_first_update.erase(chr);
    }
}

void settle_max(uint32_t chr, int want) {
    const auto b = g_base_max.find(chr);
    if (b == g_base_max.end() || b->second <= 0) return;
    const int base = b->second, m = max_hp(chr), h = hp(chr);
    const auto f = g_forced_max.find(chr);
    if (!want) {
        // Our scaling is off again: a max HP we wrote goes back, if the game has not changed it since, and so does
        // one the game worked out with our row on while it still updated the enemy (see below).
        const bool ours = f != g_forced_max.end() && m == f->second;
        if (f != g_forced_max.end()) g_forced_max.erase(f);
        g_first_update.erase(chr);
        if ((ours || (m != base && other_level_max(base, m, 0))) && m > 0 && h > 0) {
            *ptr<int>(chr + 0x2D8) = base;
            *ptr<int>(chr + 0x2D4) = settled_hp(h, m, base);
        }
        return;
    }
    const auto at = g_scaled_at.find(chr);
    if (at == g_scaled_at.end() || now() - at->second < 1.5) return;
    const int expected = scaled_max(base, want);
    // Stale: its own max (never scaled here), the one we wrote, or the one the game worked out itself at another
    // player count while it still updated the enemy. The player count went down as players left and our row went down
    // with it, but an enemy far from this game's player kept the max of more players until its player came near it
    // again (the game works it out only then): the scaling seemed to go up as players joined and never come down.
    const bool stale = m == base || (f != g_forced_max.end() && m == f->second) || other_level_max(base, m, want);
    if (!stale || std::abs(m - expected) <= 1 || h <= 0) return;
    force_max(chr, want, m, expected, settled_hp(h, m, expected));
    static int lines = 0;
    if (++lines <= 20) {
        LOG_INFO("[coop] An enemy this game does not update kept %s max HP: scaled here (%d/%d -> %d/%d)",
                 m == base ? "its own" : "an older scaling's", h, m, hp(chr), expected);
    }
}

// A player count change on an enemy the game does not update (far from this game's player, or not run here at all):
// the game works no new max out, and settle_max would give it the new one with the points lost kept, its rule for a
// max the game never worked out. A count change keeps the share in every game: the new max and the share of it are
// given here, less what the enemy lost since the change. With VicinityScaling the host's copy of an enemy a guest
// fights far from the host is such an enemy, and the host's number is the one the other games take.
void share_unupdated(uint32_t chr, const Fill& f) {
    const auto b = g_base_max.find(chr);
    const auto s = g_scaled.find(chr);
    if (b == g_base_max.end() || b->second <= 0 || s == g_scaled.end()) return;
    const int m = max_hp(chr), h = hp(chr);
    const int to = scaled_max(b->second, s->second);
    if (std::abs(m - to) <= 1 || h <= 0) return;
    const double share = std::min(1.0, static_cast<double>(f.hp) / f.max);
    const int lost = std::max(0, f.hp - h);
    const int want = std::max(1, std::min(to, static_cast<int>(share * to + 0.5) - lost));
    force_max(chr, s->second, m, to, want);
    static int lines = 0;
    if (++lines <= 20) {
        LOG_INFO("[coop] An enemy this game does not update: its player count changed, its share of health kept here "
                 "(%d/%d -> %d/%d)", h, m, want, to);
    }
}

// An enemy whose scaling changed keeps its share of health. The game works its max HP out again when it next updates
// it (0xE6C850): the growth is added to its health, a smaller max cuts the health down to it, and the effects that
// change health (0xE72E20) come after, against the new max. So the health it had lost before stayed lost in points:
// a boss at half health when a player joined came back to three quarters, and one that a leaving player took back
// to its own max was whole again. The second Bell Gargoyle comes in at 48 %: its own SpEffect 5490 (NpcParam 535001)
// takes 52 % of its max when it is made. Applied after our row it took 52 % of the scaled max, and our top-up of an
// enemy that had been whole (at the next scaling tick, half a second later) filled it again: it came in whole
// (2026-10-25). Applied before our row, the growth made it 76 %. Once the game has the new max, the health is set to
// the old share of it, less whatever the enemy lost since the change (a hit, such an effect). True when done; an
// enemy the game does not update keeps its max: a player count change gets its share here (share_unupdated), and
// settle_max scales any other (a first scaling, a Bloody Mary's count). A guest leaves the health of an enemy
// the host's game reports to the host: the host's own result comes through the game's HP sync (each change of it),
// and worked out here as well, on top of the host's number, the loss would count twice.
bool keep_share(uint32_t chr, const Fill& f) {
    const int h = hp(chr), m = max_hp(chr);
    if (h <= 0 || m <= 0 || f.max <= 0) return true;
    if (session::guest() && rules::host_hp_report(chr) >= 0) return true;
    if (m == f.max) {
        if (now() - f.at <= 1.0) return false;
        if (f.count) share_unupdated(chr, f);
        return true;
    }
    int lost = 0;
    if (h != f.hp) {
        const int game = m > f.max ? f.hp + (m - f.max) : std::min(f.hp, m);  // the game's own result, nothing lost
        lost = std::max(0, game - h);
    }
    const double share = std::min(1.0, static_cast<double>(f.hp) / f.max);
    const int want = std::max(1, std::min(m, static_cast<int>(share * m + 0.5) - lost));
    if (want != h) *ptr<int>(chr + 0x2D4) = want;
    return true;
}

// Its death has run in this game (chr+0x1FF bit 5): a corpse, though its health may read more than 0 (a copy whose
// death came from the game that moves it).
bool dying(uint32_t chr) {
    uint8_t f = 0;
    return read8(chr + 0x1FF, &f) && (f & 0x20) != 0;
}

// The game's first update of an enemy whose max HP settle_max raised while our effect on it was not counted yet (given
// while the game did not update the enemy): in that update the game works the max out without the effect, cuts the
// health down to it and takes the growth reference (+0x2F4) down with it, and in the next one the effect counts, the
// max grows back and the growth goes onto the health a second time, on top of settle_max's. In the 2026-12-02
// cross-play test a Burg hollow at 42/70 in the host's game, far from the host, went to 59/70 as the host came near,
// and with the player count change at the same moment to 104/123, where its share was 56. Seen each frame: after an
// update without the effect, the max, the reference and the health go back to settle_max's, so the next update works
// out the same max with nothing to add. Done once the effect counts at that max.
void first_update_tick() {
    if (g_first_update.empty()) return;
    each_enemy([&](uint32_t chr) {
        const auto it = g_first_update.find(chr);
        if (it == g_first_update.end()) return;
        FirstUpdate& w = it->second;
        const int m = max_hp(chr), h = hp(chr);
        if (h <= 0 || dying(chr) || m > w.max) {
            g_first_update.erase(it);
            return;
        }
        if (m == w.max) {
            w.hp = h;  // not updated yet, or updated with the effect counted (scale_tick then drops it)
            return;
        }
        // Updated without our effect (still on it): what that max cut off the health goes back, and so does the
        // reference.
        const auto s = g_scaled.find(chr);
        if (s == g_scaled.end() || !find_effect(chr, s->second, nullptr)) {
            g_first_update.erase(it);
            return;
        }
        uint32_t ref = 0;
        if (read32(chr + 0x2F4, &ref)) *ptr<int>(chr + 0x2F4) = static_cast<int>(ref) + (w.max - m);
        const int cut = w.hp - std::min(w.hp, m);
        const int back = std::min(w.max, h + cut);
        *ptr<int>(chr + 0x2D8) = w.max;
        *ptr<int>(chr + 0x2D4) = back;
        static int lines = 0;
        if (++lines <= 20) {
            LOG_INFO("[coop] An enemy this game updates again was worked out without its scaling once: kept at %d/%d "
                     "(the game had %d/%d)", back, w.max, h, m);
        }
    });
}

// A living enemy with our row `want` on it whose row is another Bloody Mary count's: pointed at the count in force (see
// the Bloody Mary above). The game works its max HP out with it from the next frame on.
int g_followed = 0;  // in this pass
void follow_count(uint32_t chr, int want) {
    const int i = row_index(want);
    const uint32_t node = i >= 0 ? find_effect(chr, want, nullptr) : 0;
    uint32_t row = 0;
    int count = -1;
    if (!node || !read32(node + 0x2C, &row) || our_row(row, &count) != i || count == g_bloody) return;
    *ptr<uint32_t>(node + 0x2C) = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(rows_now()[i]));
    if (session::guest()) {
        const auto b = g_reports_before.find(chr);
        const bool known = b != g_reports_before.end();
        g_regrow[chr] = Regrow{max_hp(chr), now(), true, known ? b->second : -1, known};
    }
    g_first_update.erase(chr);
    ++g_followed;
}

// A guest: the host's game is in a load, as the host last reported (spectate's teammates, from its Info).
bool host_loading() {
    const uint64_t host = session::world_owner();
    for (const auto& t : spectate::teammates()) {
        if (t.id == host) return t.loading;
    }
    return false;
}

// A guest: why the host's reports cannot be held against our enemies' growth now (null: they can). From the host's
// death (its world reloads after it) through its load, and after it until its character is in our world again, its
// enemies are not settled and what we have of its reports may be from before the load: xplay13 (2026-12-02, R<->R)
// cut whole enemies to the host's numbers of before its death reload 1.2 s and 0.9 s before its character came back
// (272/272 -> 238, 306/306 -> 267), after host_loading() had gone false. In xplay14 (2026-12-03) the host's dead
// character stayed in our world through its reload, so its own report of being down counts too. Its character is also
// missing while it plays in another map, where it does not run our enemies.
const char* host_unsettled() {
    const uint64_t host = session::world_owner();
    for (const auto& t : spectate::teammates()) {
        if (t.id != host) continue;
        if (t.loading) return "the host's game is loading";
        if (!t.alive) return "the host is down (its world reloads after)";
        if (!t.chr) return "the host's character is not in our world (its reload, or another map)";
        return nullptr;
    }
    return nullptr;
}

// A guest's enemy that grew with a count change: its health back down to the host's report, if the growth went on top
// of a report that had it already (see g_regrow). Never up, and never by more than the growth. Never for an enemy that
// is whole after the growth: it was whole before it too, and health stops at the max, so no report can have given it
// the growth already (a report above our old max is cut to it).
void regrow_check(uint32_t chr) {
    const auto it = g_regrow.find(chr);
    if (it == g_regrow.end()) return;
    const int m = max_hp(chr), h = hp(chr);
    if (m == it->second.max) {
        if (now() - it->second.at > 3.0) g_regrow.erase(it);  // not updated by the game (far): it grows later
        return;
    }
    const int growth = m - it->second.max;
    const Regrow was = it->second;
    g_regrow.erase(it);
    const int r = rules::host_hp_report(chr);
    if (growth <= 0 || r <= 0 || h <= r) return;
    // An out-of-date report (see g_regrow) leaves the growth as our game gave it.
    const char* old = h >= m ? "below a whole enemy's (whole before the growth too: no report gave it the growth)" :
                               host_unsettled();
    if (!old && was.count && (!was.known || r == was.before)) old = "from before the host's count change";
    if (old) {
        static int kept = 0;
        if (++kept <= 20) {
            LOG_INFO("[coop] %s: an enemy keeps its growth (%d/%d); the host's number %d is %s",
                     was.count ? "Bloody Mary" : "Enemy scaling", h, m, r, old);
        }
        return;
    }
    const int to = std::max(r, h - growth);
    *ptr<int>(chr + 0x2D4) = to;
    static int lines = 0;
    if (++lines <= 20) {
        LOG_INFO("[coop] %s: an enemy's growth came on top of the host's number (%d/%d, the host's %d): %d",
                 was.count ? "Bloody Mary" : "Enemy scaling", h, m, r, to);
    }
}

// ---------------------------------------------------------------- our hits and the host's HP report
// The session host's game decides every character's health for the others. Its HP sync (0xE40FE0) sends a character's
// health when it changes, and its sender also walks the whole table a few entries at a time and sends those unchanged
// (0xE56790: every fourth call, up to 10 entries). A guest's game sets whatever comes: packet 4 marks the entry
// (0xE55A30) and the sync's guest branch sets it (SetHP at 0xE41276). A guest's own hit lands in its own game first and
// goes to the host as damage (packet 19: 0xD31B80, from the hit handler 0xE8033A and from a direct health change
// 0xE80123). The host's game takes it off its number (0xE413B0: SetHP(hp - damage), for any character it has), and its
// next report carries it. A report the host sent before our damage reached it still says the number from before our
// hit, and set our copy back up: in xplay12 (2026-12-02, Remastered host, PTDE guest) the guest's hit took an enemy
// from 155 to 120, and the host's unchanged 155 came within 0.5 s and stood until the host's next number. So a guest
// keeps the damage it sent that the host's reports have not shown yet on top of a report that repeats the host's number
// from before it. A report of that number less our first hits (in order) shows them. Any other number is the host's own
// word and is taken as it is, as is its death report. Never below 1 while our copy lives (its death is the host's to
// report).
constexpr uint32_t kSendDamage = 0x00D31B80;   // packet 19 to the host: stdcall(msg {u32 net handle, s16 damage, ...})
constexpr uint32_t kHpSyncSetHp = 0x00E41276;  // call SetHP (0xE688E0) in the sync's guest branch, returning to 0xE4127B
constexpr uint32_t kSyncSetHpFn = 0x00E688E0;
using SendDamageFn = bool(__stdcall*)(const uint8_t*);
void* g_send_damage_orig = nullptr;
void* g_sync_set_hp = reinterpret_cast<void*>(kSyncSetHpFn);
bool g_owed_on = false;  // both hooks in

struct Owed {
    int before = -1;         // the host's number when the first of `hits` went out
    std::deque<int> hits;    // damage we sent that the host's reports have not shown yet, oldest first
};
std::map<uint16_t, Owed> g_owed;  // by net handle
std::mutex g_owed_lock;
int g_owed_lines = 0;

uint32_t chr_by_handle(uint16_t handle) {
    uint32_t found = 0;
    each_enemy([&](uint32_t chr) {
        uint16_t h = 0;
        if (!found && net_handle(chr, &h) && h == handle) found = chr;
    });
    return found;
}

void note_damage_sent(const uint8_t* msg) {
    uint32_t handle = 0, word = 0;
    const uint32_t m = reinterpret_cast<uint32_t>(msg);
    if (!g_owed_on || !session::guest() || !m || !read32(m, &handle) || handle > 0xFFFF || !read32(m + 4, &word)) {
        return;
    }
    const int damage = static_cast<int16_t>(word & 0xFFFF);
    if (damage <= 0) return;
    const uint16_t h = static_cast<uint16_t>(handle);
    std::lock_guard<std::mutex> lock(g_owed_lock);
    if (g_owed.size() >= 256) g_owed.clear();
    Owed& o = g_owed[h];
    if (o.hits.empty()) {
        const uint32_t chr = chr_by_handle(h);
        o.before = chr ? rules::host_hp_report(chr) : -1;
        if (o.before <= 0) {  // no report of it yet: nothing for one to undo
            g_owed.erase(h);
            return;
        }
    } else if (o.hits.size() >= 64) {
        g_owed.erase(h);
        return;
    }
    o.hits.push_back(damage);
}

bool __stdcall hk_send_damage(const uint8_t* msg) {
    note_damage_sent(msg);
    return reinterpret_cast<SendDamageFn>(g_send_damage_orig)(msg);
}

// What a guest's game sets for the host's report `reported` of `chr` (see above).
int __stdcall report_hp(uint32_t chr, int reported) {
    uint16_t handle = 0;
    if (!chr || !net_handle(chr, &handle)) return reported;
    std::lock_guard<std::mutex> lock(g_owed_lock);
    const auto it = g_owed.find(handle);
    if (it == g_owed.end()) return reported;
    Owed& o = it->second;
    if (reported <= 0) {  // the host's death report
        g_owed.erase(it);
        return reported;
    }
    uint32_t entity = 0;
    read32(chr + 0x208, &entity);
    size_t shown = 0;
    bool known = reported == o.before;
    for (int sum = 0; !known && shown < o.hits.size();) {
        sum += o.hits[shown++];
        known = reported == o.before - sum;
    }
    if (!known) {
        if (++g_owed_lines <= 40) {
            LOG_INFO("[coop] The host's HP report for enemy %d (%d) is neither its number from before our hit (%d) nor "
                     "that less our hits: the host's number stands", static_cast<int>(entity), reported, o.before);
        }
        g_owed.erase(it);
        return reported;
    }
    o.hits.erase(o.hits.begin(), o.hits.begin() + static_cast<std::ptrdiff_t>(shown));
    o.before = reported;
    if (o.hits.empty()) {
        g_owed.erase(it);
        return reported;
    }
    int owed = 0;
    for (int d : o.hits) owed += d;
    const int have = hp(chr);
    const int keep = std::max(reported - owed, have > 0 ? 1 : 0);
    if (++g_owed_lines <= 40) {
        LOG_INFO("[coop] The host's HP report for enemy %d (%d, %s) does not show %d point(s) of our damage on their way "
                 "to the host yet: kept on top (%d; ours was %d)", static_cast<int>(entity), reported,
                 shown ? "with our first hit(s)" : "its number from before our hit", owed, keep, have);
    }
    return keep;
}

// At the sync's SetHP call: [esp] = its return address, [esp+4] = chr, [esp+8] = the reported HP. That argument is
// rewritten, and SetHP (rules.cpp's hook on it) runs as called from the sync.
__declspec(naked) void hk_hp_sync_set_hp() {
    __asm {
        pushad
        push dword ptr [esp + 0x28]  // the reported HP
        push dword ptr [esp + 0x28]  // chr (one push further down)
        call report_hp
        mov dword ptr [esp + 0x28], eax
        popad
        jmp g_sync_set_hp
    }
}

bool install_owed() {
    // push esi ; mov esi,[0x137D82C]
    static const uint8_t kSendCode[7] = {0x56, 0x8B, 0x35, 0x2C, 0xD8, 0x37, 0x01};
    g_send_damage_orig = detour(kSendDamage, kSendCode, sizeof(kSendCode), reinterpret_cast<void*>(&hk_send_damage));
    g_owed_on = g_send_damage_orig &&
                redirect_call(kHpSyncSetHp, kSyncSetHpFn, reinterpret_cast<const void*>(&hk_hp_sync_set_hp));
    return g_owed_on;
}

// Our load, the host's, or no session: the damage on its way is gone with the reports it was kept against.
void owed_tick() {
    std::lock_guard<std::mutex> lock(g_owed_lock);
    if (!g_owed.empty() && (game::loading() || !session::guest() || host_loading())) g_owed.clear();
}

// Our scaling on it already, for another player count (a partner came or went) or as an enemy that became a boss: the
// effect it has is given the new id and the new row, as a fresh apply would leave it (the {id, row} pair the param
// lookup hands the node, hk_fx_row: +0x28, +0x2C). Taken off and applied again, the new effect was not in force in its
// first frame: the enemy stood at its own max, its health cut down to it, and then the whole scaling grew back onto
// it, so an enemy above its own max came back whole until keep_share put its share back, and the host's HP report
// carried the full bar to the other games meanwhile (Grok review f916560a). False when it has no such effect.
int g_retargeted = 0;  // in this pass
bool retarget(uint32_t chr, int have, int want) {
    const int from = row_index(have), to = row_index(want);
    const uint32_t node = from >= 0 && to >= 0 ? find_effect(chr, have, nullptr) : 0;
    uint32_t row = 0;
    if (!node || !read32(node + 0x2C, &row) || our_row(row, nullptr) != from) return false;
    *ptr<int32_t>(node + 0x28) = want;
    *ptr<uint32_t>(node + 0x2C) = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(rows_now()[to]));
    return true;
}

void scale_tick() {
    enemy_hp_tick();
    enemy_stall_tick();
    first_update_tick();
    // An enemy whose scaling changed gets its share back in the frame the game has its new max (keep_share), not up to
    // half a second later: in between the game's own growth stood on it, and the host's HP report took it to the
    // other games.
    if (!g_fill_hp.empty() && now() - g_last_scale < 0.5) {
        each_enemy([&](uint32_t chr) {
            const auto fill = g_fill_hp.find(chr);
            if (fill == g_fill_hp.end()) return;
            if (hp(chr) <= 0 || dying(chr) || keep_share(chr, fill->second)) g_fill_hp.erase(fill);
        });
    }
    if (now() - g_last_scale < 0.5) return;
    g_last_scale = now();
    int level = g_active ? g_players - 1 : 0;
    level = std::max(0, std::min(kMaxLevel, level));
    if (level != g_logged_level) {
        LOG_INFO("[coop] Enemy scaling level %d (%d co-op player(s)): health x%.2f, bosses x%.2f%s", level, level + 1,
                 level * (g_cfg.enemy_health / 100.0f) + 1.0f + g_bloody * (g_cfg.enemy_health / 100.0f) / 3,
                 level * (g_cfg.boss_health / 100.0f) + 1.0f + g_bloody * (g_cfg.boss_health / 100.0f) / 8,
                 g_vicinity && level ? " at most: by vicinity, each enemy for the co-op players whose games run it" : "");
        g_logged_level = level;
    }
    // Kept while our death waits; the Death Knell's view leaves the world around our standing character to our game.
    const bool frozen = spectate::holding();
    if (frozen != g_ran_frozen) {
        g_ran_frozen = frozen;
        if (g_vicinity) {
            LOG_INFO("[coop] Scaling by vicinity: our list of the enemies we run %s (%d enemies)",
                     frozen ? "is kept as it is while our death waits" : "follows our game again",
                     static_cast<int>(g_ran.size()));
        }
    }
    std::set<uint16_t> handles_seen;
    int levels[kMaxLevel + 1] = {};
    std::set<uint32_t> seen;
    std::vector<uint32_t> gauge_bosses;
    rules::gauge_boss_chrs(&gauge_bosses);
    each_enemy([&](uint32_t chr) {
        seen.insert(chr);
        uint32_t team = 0;
        read32(chr + 0x74, &team);
        const bool boss = static_cast<int>(team) == kBossTeam ||
                          std::find(gauge_bosses.begin(), gauge_bosses.end(), chr) != gauge_bosses.end();
        // A corpse keeps what it has: no scaling change comes to it, so its health stays as its death left it (a copy at
        // 0 that another game moves comes back only by that game's or the host's word).
        const bool down = hp(chr) <= 0 || dying(chr);
        // Our list for the vicinity scaling: the living enemies our game runs (kept as it was while our death waits;
        // the ones only shown here never).
        uint16_t handle = 0;
        if (net_handle(chr, &handle)) {
            handles_seen.insert(handle);
            if (down) {
                g_ran.erase(handle);
            } else if (!g_ran_frozen && runs_here(chr) && !spectate::view_pinned(chr) && !farenemies::shown_only(chr)) {
                g_ran[handle] = now();
            }
        }
        // This enemy's level: the session's, or the co-op players whose games run it (VicinityScaling). In a session
        // with no other co-op player for it, the rows of no extra player (health x1 until a Bloody Mary comes): a Mary
        // then only points the enemy at another count's row, as with more players.
        const int lv = enemy_level(chr);
        const int want = !lv ? (g_active ? (boss ? kScaleBoss0 : kScaleEnemy0) : 0) : scale_id(lv, boss);
        if (!down) ++levels[lv];
        auto it = g_scaled.find(chr);
        const int have = it == g_scaled.end() ? 0 : it->second;
        const auto fill = g_fill_hp.find(chr);
        if (fill != g_fill_hp.end() && (down || keep_share(chr, fill->second))) g_fill_hp.erase(fill);
        if (down) {
            g_regrow.erase(chr);
            return;
        }
        // Applied once is not enough: an effect the game has since taken off the enemy is applied again.
        if (!(want == have && (!want || find_effect(chr, want, nullptr)))) {
            g_first_update.erase(chr);  // keep_share or settle_max takes it from here
            const int before = max_hp(chr);
            const Fill was{hp(chr), before, now()};
            if (have && want && have != want && retarget(chr, have, want)) {
                // The game grows (or cuts) its max from the next frame; keep_share then puts its share back.
                g_scaled[chr] = want;
                if (!g_fill_hp.count(chr)) {
                    g_fill_hp[chr] = was;
                    g_fill_hp[chr].count = true;
                }
                if (session::guest()) g_regrow[chr] = Regrow{before, now()};
                ++g_retargeted;
            } else {
                // The first scaling, scaling taken off, or an effect the game took off: removed and applied.
                if (have) remove(chr, have);
                if (want && apply(chr, want)) {
                    if (!have && !g_base_max.count(chr)) {
                        g_base_max[chr] = before;
                        g_scaled_at[chr] = now();
                    }
                    g_scaled[chr] = want;
                    if (!g_fill_hp.count(chr)) g_fill_hp[chr] = was;
                } else {
                    g_scaled.erase(chr);
                    if (have && !g_fill_hp.count(chr)) g_fill_hp[chr] = was;
                    uint32_t handle = 0;
                    read32(chr + 0x78, &handle);
                    static int refused = 0;
                    if (want && ++refused <= 10) {
                        LOG_INFO("[coop] The game refused the scaling on an enemy (handle %d, HP %d/%d); trying again",
                                 static_cast<int>(handle), hp(chr), max_hp(chr));
                    }
                }
            }
        } else if (want) {
            follow_count(chr, want);
        }
        regrow_check(chr);
        if (!g_fill_hp.count(chr)) settle_max(chr, g_scaled.count(chr) ? want : 0);
        const auto first = g_first_update.find(chr);
        if (first != g_first_update.end() && max_hp(chr) == first->second.max &&
            counted(find_effect(chr, want, nullptr))) {
            g_first_update.erase(first);  // the game counts our effect at the max we gave it
        }
    });
    if (g_followed) {
        static int lines = 0;
        if (++lines <= 40) {
            LOG_INFO("[coop] Bloody Mary: %d living enemies follow the count of %d (the dead keep theirs)", g_followed,
                     g_bloody);
        }
        g_followed = 0;
    }
    if (g_retargeted) {
        static int lines = 0;
        if (++lines <= (g_vicinity ? 120 : 40)) {
            LOG_INFO("[coop] Enemy scaling: %d living enemies' scaling changed in place (their share of health kept; the "
                     "dead keep theirs)%s", g_retargeted, g_vicinity ? " (by vicinity)" : "");
        }
        g_retargeted = 0;
    }
    // Our list: an enemy no longer here, or not run for kNearKeep, leaves it (not while we spectate).
    if (!g_ran_frozen) {
        for (auto it = g_ran.begin(); it != g_ran.end();) {
            it = handles_seen.count(it->first) && now() - it->second <= kNearKeep ? std::next(it) : g_ran.erase(it);
        }
    }
    // With VicinityScaling, what the living enemies here are scaled for, at most every 30 s and only when it changed.
    if (g_vicinity && g_active) {
        static double said_at = 0;
        static std::string said;
        static int lines = 0;
        std::string now_line;
        for (int i = 0; i <= kMaxLevel; ++i) {
            if (!levels[i]) continue;
            char one[32];
            std::snprintf(one, sizeof(one), "%s%d for %d", now_line.empty() ? "" : ", ", levels[i], i + 1);
            now_line += one;
        }
        if (now_line != said && now() - said_at >= 30.0 && lines < 80) {
            ++lines;
            said = now_line;
            said_at = now();
            LOG_INFO("[coop] Scaling by vicinity: the living enemies here are scaled for: %s player(s); our list %d "
                     "enemies%s", now_line.empty() ? "none" : now_line.c_str(), static_cast<int>(g_ran.size()),
                     g_ran_frozen ? " (kept while we spectate)" : "");
        }
    }
    for (auto it = g_scaled.begin(); it != g_scaled.end();) {
        it = seen.count(it->first) ? std::next(it) : g_scaled.erase(it);
    }
    for (auto it = g_fill_hp.begin(); it != g_fill_hp.end();) {
        it = seen.count(it->first) ? std::next(it) : g_fill_hp.erase(it);
    }
    for (auto it = g_base_max.begin(); it != g_base_max.end();) {
        it = seen.count(it->first) ? std::next(it) : g_base_max.erase(it);
    }
    for (auto it = g_scaled_at.begin(); it != g_scaled_at.end();) {
        it = seen.count(it->first) ? std::next(it) : g_scaled_at.erase(it);
    }
    for (auto it = g_forced_max.begin(); it != g_forced_max.end();) {
        it = seen.count(it->first) ? std::next(it) : g_forced_max.erase(it);
    }
    for (auto it = g_regrow.begin(); it != g_regrow.end();) {
        it = seen.count(it->first) ? std::next(it) : g_regrow.erase(it);
    }
    for (auto it = g_first_update.begin(); it != g_first_update.end();) {
        it = seen.count(it->first) ? std::next(it) : g_first_update.erase(it);
    }
}

// ---------------------------------------------------------------- our own world's bonfires
// The bonfires' kindling lives in a table beside the event flags ([[0x137E204]+0xB48], a list at +0x24 of nodes {next,
// ?, entry}; an entry is a FrpgNetBonfireDbItem, 0x14 bytes: +4 the bonfire object, +8 its points (short), +0xA points
// from the network (short), +0xC ?, +0xD the bonfire's state, +0xE its level). 0xBD8870 finds an entry, 0xBD8AA0
// (stdcall(table, bonfire), ret 8) makes one, and a bonfire's update (0xD58xxx) makes its own as soon as it runs, with
// no points. The first light (Util_RequestLevelUpFirst, 0xD5D850) and each Kindle (Util_RequestLevelUp, 0xD5D830, a
// humanity) are requests the bonfire's update takes the frame after: 0xBD83E0 (esi = entry, stdcall(10, 0), ret 8)
// adds 10 points within the game's limits. The level (5, 10, 15, 20 Estus) comes from the points every frame
// (0xBD9200, against a param row; 0xBD9100 the Estus), written to +0xE, and +0xD from the bonfire's own state. The
// table is not part of the flag stores, so a visit to another world can leave that world's bonfires in it: after the
// host invaded a world further on (2026-10-25), their own Undead Burg bonfire gave 15 Estus (kindled twice), which no
// one had kindled. While we are in our own world the table is copied twice a second; back home from another world, our
// bonfires whose points changed meanwhile get theirs back. A change at home is logged with what the session was doing.
//
// A co-op guest in the host's world sees the host's kindling (1.4.0): the host sends its points with the guest's
// arrival and whenever they change, the guest's game takes them for every bonfire while there (making the entries it
// has none for), and a Kindle of the guest's is passed to the host, who adds the points in its own world. Until then
// the guest saw its own table there: "Light Bonfire" at a bonfire the host had lit, and the light it sent to the
// others was a first light in the host's game too, 10 more points on a lit bonfire: kindled, at no cost (the host's
// second Asylum bonfire gave 10 Estus, the guest 5; 2026-11-02). Back home the guest's own points come back; a bonfire
// lit during the visit (by the guest, or by anyone for everyone) stays lit there, unkindled.
constexpr uint32_t kBonfireOwner = 0x0137E204;
constexpr uint32_t kBonfireMake = 0x00BD8AA0;
constexpr uint32_t kBonfireAddPoints = 0x00BD83E0;
constexpr int16_t kLitPoints = 10;  // the first light's points (level 1)
struct BonfireState {
    uint16_t a = 0, b = 0;
    uint8_t lit = 0, state = 0, kindle = 0;
    bool operator==(const BonfireState& o) const {
        return a == o.a && b == o.b && lit == o.lit && state == o.state && kindle == o.kindle;
    }
};
std::map<int, BonfireState> g_home_bonfires;
bool g_away_from_home = false;

// The host: our table changed since it was last sent. A guest: the host's table, and what we did with it.
bool g_bonfires_dirty = false;
struct HostBonfire {
    int16_t a = 0, b = 0;
    uint8_t level = 0;
};
std::map<int, HostBonfire> g_host_bonfires;
bool g_host_bonfires_known = false;
std::set<int> g_mirrored;  // bonfires whose entry we wrote from the host's (put back at home)
std::set<int> g_lit_here;  // lit during this visit: lit at home too
std::map<int, double> g_bonfire_hold;  // our own light or Kindle of this bonfire: its points are the game's until then
int g_bonfire_lines = 0;

// Calls fn(entry address, bonfire object) for each entry; false if the table is not there.
template <typename F>
bool each_bonfire(F&& fn) {
    uint32_t owner = 0, table = 0, head = 0, node = 0;
    if (!read32(kBonfireOwner, &owner) || !owner || !read32(owner + 0xB48, &table) || !table ||
        !read32(table + 0x24, &head) || !head || !read32(head, &node)) {
        return false;
    }
    for (int guard = 0; node && node != head && guard < 512; ++guard) {
        uint32_t entry = 0, object = 0;
        if (read32(node + 8, &entry) && entry && read32(entry + 4, &object)) fn(entry, static_cast<int>(object));
        if (!read32(node, &node)) return false;
    }
    return true;
}

BonfireState read_bonfire(uint32_t entry) {
    BonfireState st;
    uint32_t counts = 0;
    read32(entry + 8, &counts);
    st.a = static_cast<uint16_t>(counts & 0xFFFF);
    st.b = static_cast<uint16_t>(counts >> 16);
    read8(entry + 0xC, &st.lit);
    read8(entry + 0xD, &st.state);
    read8(entry + 0xE, &st.kindle);
    return st;
}

uint32_t bonfire_table() {
    uint32_t owner = 0, table = 0;
    return read32(kBonfireOwner, &owner) && owner && read32(owner + 0xB48, &table) ? table : 0;
}

uint32_t make_bonfire_entry(int object) {
    const uint32_t table = bonfire_table();
    if (!table) return 0;
    __try {
        return reinterpret_cast<uint32_t(__stdcall*)(uint32_t, int)>(kBonfireMake)(table, object);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

void write_bonfire(uint32_t entry, int16_t a, int16_t b, uint8_t level) {
    *ptr<int16_t>(entry + 8) = a;
    *ptr<int16_t>(entry + 0xA) = b;
    *ptr<uint8_t>(entry + 0xE) = level;
}

// A guest in the host's world: our table takes the host's points for every bonfire (none where the host has none).
void mirror_host_bonfires() {
    if (!g_host_bonfires_known) return;
    std::map<int, uint32_t> ours;
    if (!each_bonfire([&](uint32_t entry, int object) { ours[object] = entry; })) return;
    for (const auto& [object, h] : g_host_bonfires) {
        // Our game adds the points of our own light or Kindle the frame after the request: not written meanwhile, or
        // the two would add up (and a refill in between would count both).
        if (const auto hold = g_bonfire_hold.find(object); hold != g_bonfire_hold.end() && now() < hold->second) continue;
        uint32_t entry = 0;
        if (const auto it = ours.find(object); it != ours.end()) entry = it->second;
        if (!entry) {
            if (h.a == 0 && h.b == 0) continue;
            entry = make_bonfire_entry(object);
            if (!entry) continue;
        }
        // The points only: a loaded bonfire writes its own level from them every frame (the host's level of one it
        // has not loaded is 0).
        const BonfireState st = read_bonfire(entry);
        if (static_cast<int16_t>(st.a) == h.a && static_cast<int16_t>(st.b) == h.b) continue;
        g_mirrored.insert(object);
        write_bonfire(entry, h.a, h.b, h.level);
        if (++g_bonfire_lines <= 120) {
            LOG_INFO("[coop] Bonfire %d: the host's kindling here (points %d -> %d, level %d -> %d)", object,
                     static_cast<int16_t>(st.a), h.a, st.kindle, h.level);
        }
    }
    for (const auto& [object, entry] : ours) {
        if (g_host_bonfires.count(object)) continue;
        // (A bonfire we have just lit is not in the host's list until the host's game has lit it too.)
        if (const auto hold = g_bonfire_hold.find(object); hold != g_bonfire_hold.end() && now() < hold->second) continue;
        const BonfireState st = read_bonfire(entry);
        if (st.a == 0 && st.b == 0 && st.kindle == 0) continue;
        g_mirrored.insert(object);
        write_bonfire(entry, 0, 0, 0);
        if (++g_bonfire_lines <= 120) {
            LOG_INFO("[coop] Bonfire %d: not lit in the host's world (our points %d set aside while we are here)",
                     object, static_cast<int16_t>(st.a));
        }
    }
}

void bonfire_tick() {
    static double last = 0;
    if (now() - last < 0.5) return;
    last = now();
    if (!game::in_game() || game::loading()) return;
    if (!game::own_world()) {
        g_away_from_home = true;  // the copy waits for us at home
        if (g_active && !g_invader && session::guest()) mirror_host_bonfires();
        return;
    }
    const bool back = g_away_from_home;
    g_away_from_home = false;
    std::map<int, BonfireState> now_seen;
    const bool read = each_bonfire([&](uint32_t entry, int object) {
        const BonfireState st = read_bonfire(entry);
        const auto it = g_home_bonfires.find(object);
        // Back from the host's world: a bonfire whose entry took the host's points, or that was lit there.
        const bool lit_here = back && g_lit_here.count(object) != 0;
        if (back && (g_mirrored.count(object) || lit_here)) {
            BonfireState want = it != g_home_bonfires.end() ? it->second : BonfireState{};
            want.lit = st.lit;
            want.state = st.state;
            if (lit_here && static_cast<int16_t>(want.a) < kLitPoints) {
                want.a = static_cast<uint16_t>(kLitPoints);
                if (want.kindle < 1) want.kindle = 1;
            }
            if (!(want == st)) {
                write_bonfire(entry, static_cast<int16_t>(want.a), static_cast<int16_t>(want.b), want.kindle);
                LOG_INFO("[coop] Bonfire %d: our own kindling again (points %d -> %d, level %d -> %d%s)", object,
                         static_cast<int16_t>(st.a), static_cast<int16_t>(want.a), st.kindle, want.kindle,
                         lit_here ? "; lit while we were away, so lit here too" : "");
            }
            now_seen[object] = want;
            return;
        }
        if (back && it != g_home_bonfires.end() && !(it->second == st)) {
            // The kindling only: a bonfire lit in the host's world is lit in a guest's own world too (its flag).
            BonfireState kept = st;
            if (st.kindle != it->second.kindle || st.a != it->second.a || st.b != it->second.b) {
                *ptr<uint16_t>(entry + 8) = it->second.a;
                *ptr<uint16_t>(entry + 0xA) = it->second.b;
                *ptr<uint8_t>(entry + 0xE) = it->second.kindle;
                kept.a = it->second.a;
                kept.b = it->second.b;
                kept.kindle = it->second.kindle;
            }
            LOG_INFO("[coop] Bonfire %d: changed while we were away (kindle level %d -> %d%s; state %d -> %d, lit %d -> %d "
                     "left as they are)", object, it->second.kindle, st.kindle,
                     kept.kindle != st.kindle ? ", put back" : "", it->second.state, st.state, it->second.lit, st.lit);
            now_seen[object] = kept;
            return;
        }
        // The points (a light, a Kindle): the level alone drops to 0 in every load and comes back from them.
        if (!back && (it == g_home_bonfires.end() || it->second.a != st.a || it->second.b != st.b)) {
            g_bonfires_dirty = true;  // the host's guests take it
        }
        if (!back && it != g_home_bonfires.end() && it->second.kindle != st.kindle) {
            LOG_INFO("[coop] Bonfire %d: kindle level %d -> %d at home (%s)", object, it->second.kindle, st.kindle,
                     g_active ? (g_invader_present ? "in a session, an invader here" : "in a session") : "no session");
        } else if (back && it == g_home_bonfires.end() && st.kindle > 0) {
            LOG_INFO("[coop] Bonfire %d: new in our table after a visit, kindle level %d (left as it is)", object,
                     st.kindle);
        }
        now_seen[object] = st;
    });
    if (read) g_home_bonfires.swap(now_seen);
    if (back) {
        g_mirrored.clear();
        g_lit_here.clear();
        g_bonfire_hold.clear();
        g_host_bonfires.clear();
        g_host_bonfires_known = false;
    }
}

// The death debuff: the row for the number of Crimson Blossoms the player carries, whatever DeathDebuffs says: with it
// off a death gives none, but the Death Knell's price does (give_knell_blossom), and they wither as any others do.
void debuff_tick(uint32_t me) {
    static double last = 0;
    if (now() - last < 0.5) return;
    last = now();
    const int blossoms = g_blossom_count_fn ? std::min(5, g_blossom_count_fn()) : 0;
    const int want = blossoms > 0 ? kDebuff + blossoms - 1 : 0;
    if (want == g_debuff_applied && (!want || find_effect(me, want, nullptr))) return;
    if (g_debuff_applied) remove(me, g_debuff_applied);
    g_debuff_applied = 0;
    if (want && apply(me, want)) g_debuff_applied = want;
}

// The health the death debuff took comes back once our max HP is whole again (wither_blossoms): the bar grows and
// fills with it, for the share of the max the debuff had (10% a Blossom).
void refill_tick(uint32_t me) {
    if (!g_refill.blossoms) return;
    if (!me || game::loading()) {
        if (g_refill.load_at == 0) g_refill.load_at = now();
        g_refill.back_at = 0;
        if (now() - g_refill.load_at > kRefillLoadMax) {
            LOG_INFO("[coop] The death debuff's health was not given back (no character for %.0f s)", kRefillLoadMax);
            g_refill = {};
        }
        return;
    }
    if (g_refill.load_at != 0) {
        // Back from a load: the debuff is off (effects do not survive one) and the max is whole. The character's
        // health settles first.
        if (g_refill.back_at == 0) g_refill.back_at = now();
        if (now() - g_refill.back_at < 1.0) return;
        g_refill.load_at = 0;
        g_refill.back_at = 0;
        g_refill.grow = false;
        g_refill.hp = hp(me);
        g_refill.until = now() + 3.0;
    }
    const int m = max_hp(me);
    if (hp(me) <= 0 || now() > g_refill.until) {
        LOG_INFO("[coop] The death debuff's health was not given back (%s)",
                 hp(me) <= 0 ? "we fell" : "our max HP did not grow back");
        g_refill = {};
        return;
    }
    if (g_refill.grow && m <= g_refill.max) return;  // the game has not raised the max yet
    const int share = static_cast<int>(m * 0.1 * g_refill.blossoms + 0.5);
    const int target = std::min(m, g_refill.hp + share);
    const int was = hp(me);
    if (was < target) *ptr<int>(me + 0x2D4) = target;
    LOG_INFO("[coop] The death debuff's health came back: %d -> %d of %d (max was %d)", was, std::max(was, target), m,
             g_refill.max);
    g_refill = {};
}

// ---------------------------------------------------------------- shared light
// A player's own light is a ChrLanternSlot (category 0, id 12) in the character's attachment system (ChrAttachSys
// at chr+0x2B4, its slot list at +0x2B8). Every frame the character update calls 0xE79770 (stdcall(chr), from
// 0xE836DA), which for the local player only (vt+0xA4) sets that slot through 0xE05760 (eax = chr+0x2B4,
// stdcall(light, lantern)): +0x10 bit 0 = refreshed, bit 3 = an effect of state 147 (Cast Light 620, the Sunlight
// Maggot 6950), bit 4 = the Skull Lantern (a weapon mode, not an effect; the game's own light check, event
// 11210200, asks for 620, 6950 and "using Skull Lantern"). The attachment update right after (0x46B210 at
// 0xE83718) runs the slot (0xDF9960: a point light at the character from the area's light parameter, for the
// lantern the row 0x1E after it, while the character is drawn) and deletes a slot that was not refreshed, its
// light with it (destructor 0xDF98B0). Other players' characters never get the slot, so nobody saw anyone else's light.
// Applying effect 620 or 6950 to their characters could not change that, and 21 (state 58) was no lantern. Each
// player now reports its slot's bits 3 and 4, and the others refresh the same slot on that player's character in
// its own update, right after 0xE79770, for as long as the light is reported.
constexpr uint32_t kLightCall = 0x00E836DA;        // call 0xE79770 in the character update
constexpr uint32_t kChrLight = 0x00E79770;
constexpr uint32_t kSetPlayerLight = 0x00E05760;
constexpr uint32_t kChrAttachSysVtable = 0x0118FD28;
constexpr int kLightOn = 0x08, kLanternOn = 0x10;
constexpr int kChameleonLight = 1500;  // SpEffect of Chameleon on its caster (session.cpp kChameleonEffect)
std::map<uint32_t, int> g_light_want;  // other players' characters -> slot bits to keep refreshed
double g_light_heard = 0;              // last share_lights; older than 2 s, the list is dropped
// PlayerLights: every other player's character keeps the plain light all the time, as ours does (the slot with both
// variants off), not only while they carry Cast Light or a lantern, the Death Knell watches them or we follow them.
volatile bool g_player_lights = true;
// PhantomLights: the same plain light on another player drawn as a phantom: the game's phantom chr types (white, the
// Sunlight's gold, the invaders' red and black: types 1-4 and 10-12, which 0xF65F10 draws as phantoms) or a look of
// the mod's (a blade's blue, a Forest Hunter's white, a Dragon Spirit's or Gravelord Servant's dark; rules::chr_look).
// Apart from PlayerLights, which now covers the human and hollow players only (the user, 2026-11-30: a phantom's own
// glow may look wrong with it). A light a player reports (Cast Light, the Sunlight Maggot, the Skull Lantern) shows
// whatever they look like: it is theirs.
volatile bool g_phantom_lights = true;
volatile bool g_lights_everyone = false;  // diagnostics (`plights all`): every character but ours, for measuring
volatile long g_lights_given = 0;         // lights refreshed on other characters (diagnostics: `plights count`)

template <typename F>
void each_remote_player(F&& fn) {
    for (uint32_t chr : game::remote_player_chrs()) fn(chr);
}

// The light bits of a character's ChrLanternSlot (0 when it has none). Slot: +4 s16 category, +6 u16 id with
// 0x4000 = in use, +8 next, +0x10 u16 flags (the lookup 0xDCC260).
int slot_light_bits(uint32_t chr) {
    uint32_t node = 0;
    if (!chr || !read32(chr + 0x2B8, &node)) return 0;
    for (int guard = 0; node && guard < 64; ++guard) {
        uint32_t key = 0, flags = 0;
        if (!read32(node + 4, &key) || !read32(node + 0x10, &flags)) return 0;
        const uint32_t category = key & 0xFFFF, id = key >> 16;
        if (category == 0 && (id & 0x3FFF) == 12 && (id & 0x4000)) return flags & (kLightOn | kLanternOn);
        if (!read32(node + 8, &node)) return 0;
    }
    return 0;
}

// Another player's character is drawn as a phantom (PhantomLights).
bool drawn_as_phantom(uint32_t chr) {
    if (rules::chr_look(chr) != rules::kLookGame) return true;
    uint32_t type = 0;
    if (!read32(chr + 0x70, &type)) return false;
    return (type >= 1 && type <= 4) || (type >= 10 && type <= 12);
}

// In place of the character update's call to 0xE79770: the call itself, then another player's light slot: the bits
// that player reports (Cast Light, Sunlight Maggot, Skull Lantern), else the plain light: PlayerLights for a human or
// hollow player, PhantomLights for one drawn as a phantom.
void __stdcall hk_chr_light(uint32_t chr) {
    reinterpret_cast<void(__stdcall*)(uint32_t)>(kChrLight)(chr);
    if (g_light_want.empty() && !g_player_lights && !g_phantom_lights && !g_lights_everyone) return;
    if (!g_light_want.empty() && now() - g_light_heard > 2.0) g_light_want.clear();
    int bits = -1;
    const auto it = g_light_want.find(chr);
    if (it != g_light_want.end()) {
        bits = it->second;
    } else if ((g_lights_everyone && chr != game::player()) ||
               ((g_player_lights || g_phantom_lights) && game::is_remote_player(chr) &&
                (drawn_as_phantom(chr) ? g_phantom_lights : g_player_lights))) {
        bits = 0;
    }
    // A player under Chameleon (SpEffect 1500, sorcery 3550) is an object in the world: no light of ours gives them away,
    // the plain one or one they report. Left unrefreshed, the slot and its light go in the attachment update that
    // follows (as when a reported light ends). The user, 2026-11-30.
    if (bits >= 0 && chr != game::player() && settled() && find_effect(chr, kChameleonLight, nullptr) != 0) bits = -1;
    uint32_t vt = 0;
    if (bits < 0 || !read32(chr + 0x2B4, &vt) || vt != kChrAttachSysVtable) return;
    const uint32_t sys = chr + 0x2B4;
    const uint32_t light = (bits & kLightOn) ? 1 : 0, lantern = (bits & kLanternOn) ? 1 : 0;
    InterlockedIncrement(&g_lights_given);
    __try {
        __asm {
            push lantern
            push light
            mov eax, sys
            mov ecx, kSetPlayerLight
            call ecx
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (it != g_light_want.end()) g_light_want.erase(chr);
    }
}

// Our own light under Chameleon: the game sets our own slot in 0xE79770 (the call at 0xE79AEE, eax = chr+0x2B4,
// stdcall(light, lantern)); while Chameleon is on us that call is skipped, so the slot goes with its light as the
// others' do, and we see that nobody sees a light on us (the user, 2026-11-30).
constexpr uint32_t kOwnLightCall = 0x00E79AEE;
uint32_t g_set_light = kSetPlayerLight;
volatile bool g_own_chameleon = true;  // diagnostics (`plights own 0|1`): the A/B against the game's own rule

bool __stdcall own_light_hidden(uint32_t sys) {
    const uint32_t chr = sys - 0x2B4;
    return g_own_chameleon && settled() && chr == game::player() && find_effect(chr, kChameleonLight, nullptr) != 0;
}

__declspec(naked) void hk_own_light() {
    __asm {
        pushad
        push eax
        call own_light_hidden
        test al, al
        popad
        jnz skip
        jmp dword ptr [g_set_light]
    skip:
        ret 8
    }
}

}  // namespace

void session_over_blossoms(const char* why) { wither_blossoms(why, false); }

int local_lights() { return slot_light_bits(game::player()); }

void set_player_lights(bool on) {
    LOG_INFO("[coop] Other players' own light: %s (PlayerLights)", on ? "on" : "off");
    g_player_lights = on;
}

bool player_lights() { return g_player_lights; }

void set_phantom_lights(bool on) {
    LOG_INFO("[coop] Other players' own light when drawn as phantoms: %s (PhantomLights)", on ? "on" : "off");
    g_phantom_lights = on;
}

bool phantom_lights() { return g_phantom_lights; }

long take_lights_given() { return InterlockedExchange(&g_lights_given, 0); }

void set_own_chameleon_light(bool on) {
    g_own_chameleon = on;
    LOG_INFO("[coop] Our own light out under Chameleon (diagnostics): %s", on ? "on" : "off (the game's own)");
}

bool own_chameleon_light() { return g_own_chameleon; }

void set_lights_everyone(bool on) {
    g_lights_everyone = on;
    LOG_INFO("[coop] Player light on every character (diagnostics): %s", on ? "on" : "off");
}

void share_lights(const std::vector<RemoteLight>& peers) {
    std::map<uint32_t, int> want;
    each_remote_player([&](uint32_t chr) {
        for (const auto& r : peers) {
            const int bits = r.mask & (kLightOn | kLanternOn);
            if (r.chr == chr && bits) want[chr] = bits;
        }
    });
    static int lines = 0;
    for (const auto& [chr, bits] : want) {
        const auto it = g_light_want.find(chr);
        if ((it == g_light_want.end() || it->second != bits) && ++lines <= 40) {
            LOG_INFO("[coop] Showing another player's light (%s)",
                     (bits & kLanternOn) && (bits & kLightOn) ? "Skull Lantern, Cast Light or Sunlight Maggot"
                     : (bits & kLanternOn)                    ? "Skull Lantern"
                                                              : "Cast Light or Sunlight Maggot");
        }
    }
    g_light_want.swap(want);
    g_light_heard = now();
}

// PlayerIns::update (0xE73060) looks up a param row through [PlayerIns+0x29C]. After the guest traveled
// from Firelink into Undead Burg, that struct was still set but its table pointer (struct+8) was null or
// 0xA0000. The next instruction reads [table+0x180] and the process dies (both 2026-10-08 crashes, at
// 0xE730D0). The same function already skips this lookup when the struct itself is missing (0xE730FB).
// A missing or unreadable row takes that skip. eax is not live at the use-row instruction (0xE730E1).
// PlayerIns+0x29C is the collision piece the character stands on (set by 0xE6E580, the map hit with its
// group at +0x44). Once that piece's block is unloaded the pointer is left dangling: in the 2026-10-13 tests a
// rest at the Undead Burg bonfire 1011962 left one with table 0, then 0xBF800000 (freed memory), read about
// 20 times a second from then on (1000 faults in a minute) and by every other reader of the field too. Another
// player's character in that state loses the dangling floor (0, which the game treats as standing on no
// collision until it lands on new ground); for our own character the lookup is only skipped.
constexpr uint32_t kParamLookup = 0x00E730C7;

static uint32_t __stdcall param_row(uint32_t obj, int index, uint32_t player) {
    uint32_t table = 0, count = 0, rows = 0, row = 0, inner = 0;
    uint8_t flag = 0;
    static uint32_t bad_obj = 0, bad_table = 0;
    if (index < 0 || !read32(obj + 8, &table)) return 0;
    if (obj == bad_obj && table == bad_table) return 0;  // the same dangling floor: skip without touching it
    const bool ok = table >= 0x10000 && read32(table + 0x180, &count) && index < static_cast<int>(count) &&
                    read32(table + 0x188, &rows) && rows >= 0x10000 &&
                    read32(rows + static_cast<uint32_t>(index) * 4, &row) && row >= 0x10000 &&
                    read32(row + 0x5C, &inner) && inner >= 0x10000 && read8(inner + 0x27, &flag);
    if (ok) return row;
    bad_obj = obj;
    bad_table = table;
    const bool ours = player == game::player();
    uint32_t floor = 0;
    if (!ours && player && read32(player + 0x29C, &floor) && floor == obj) {
        *reinterpret_cast<uint32_t*>(static_cast<uintptr_t>(player + 0x29C)) = 0;
    }
    static int logged = 0;
    if (logged < 12) {
        ++logged;
        LOG_INFO("[coop] Player param row skipped (struct %08X index %d table %08X, %s character %08X%s)", obj, index,
                 table, ours ? "our" : "another player's", player, ours ? "" : ": its dangling floor is cleared");
    }
    return 0;
}

static __declspec(naked) void hk_param_row() {
    __asm {
        pushad
        push ebx  // PlayerIns
        push edx
        push eax
        call param_row
        mov dword ptr [esp + 4], eax
        popad
        test esi, esi
        jz no_row
        mov eax, 0E730E1h
        jmp eax
    no_row:
        mov eax, 0E730FBh
        jmp eax
    }
}

bool install_param_guard() {
    // mov eax,[eax+8] ; xor esi,esi ; test edx,edx ; jl +11 ; cmp edx,[eax+180] ; jge +9
    // mov eax,[eax+188] ; mov esi,[eax+edx*4]
    static const uint8_t k[26] = {0x8B, 0x40, 0x08, 0x33, 0xF6, 0x85, 0xD2, 0x7C, 0x11, 0x3B, 0x90, 0x80, 0x01,
                                   0x00, 0x00, 0x7D, 0x09, 0x8B, 0x80, 0x88, 0x01, 0x00, 0x00, 0x8B, 0x34, 0x90};
    if (!bytes_match(kParamLookup, k, sizeof(k))) return false;
    uint8_t jmp[26];
    std::memset(jmp, 0x90, sizeof(jmp));
    jmp[0] = 0xE9;
    const int32_t rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(&hk_param_row) - (kParamLookup + 5));
    std::memcpy(jmp + 1, &rel, 4);
    return patch(kParamLookup, k, jmp, sizeof(jmp));
}

// ---------------------------------------------------------------- a kill by a player the session does not list
// Our character killed by another player (0xD5BDE0): the game finds the killer's character (0xE3DA00), its session
// member by network id (0xD29820: the member's +0x2C, -1 when it is not listed) and that index's PlayerGameData
// (0xC02CC0, GameDataMan's block of the other players, widened with MaxPlayers in players.cpp: 0 past the last), and
// reads its word +8 for the notice it sends the session (0xD66130, type 0x20: who killed whom). A killer the session
// did not list (a blade whose game had gone to the title and come back, killed by the invader, 2026-11-27) made that
// read fault: the game crashed at 0xD5BE61. The notice, which had nobody to name, is left out then; the death goes on
// as the game's own.
constexpr uint32_t kKillRecordUse = 0x00D5BE61;  // movzx edx,word [eax+8] ; mov eax,[0x1378700]
constexpr uint32_t kKillRecordBack = 0x00D5BE6A;
constexpr uint32_t kKillNoticeDone = 0x00D5BE86;  // after the notice's call (0xD66130, stdcall, 4 arguments)
volatile LONG g_kill_records_missing = 0;

static __declspec(naked) void hk_kill_record() {
    __asm {
        test eax, eax
        jz none
        movzx edx, word ptr [eax + 8]
        mov eax, dword ptr ds:[0x01378700]
        push kKillRecordBack
        ret
    none:
        add esp, 4  // the notice's last argument, pushed before 0xC02CC0
        lock inc g_kill_records_missing
        push kKillNoticeDone
        ret
    }
}

bool install_kill_record_guard() {
    static const uint8_t k[9] = {0x0F, 0xB7, 0x50, 0x08, 0xA1, 0x00, 0x87, 0x37, 0x01};
    if (!bytes_match(kKillRecordUse, k, sizeof(k))) return false;
    uint8_t jmp[9];
    std::memset(jmp, 0x90, sizeof(jmp));
    jmp[0] = 0xE9;
    const int32_t rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(&hk_kill_record) - (kKillRecordUse + 5));
    std::memcpy(jmp + 1, &rel, 4);
    return patch(kKillRecordUse, k, jmp, sizeof(jmp));
}

void kill_record_tick() {
    static LONG told = 0;
    const LONG n = g_kill_records_missing;
    if (n != told) {
        told = n;
        LOG_INFO("[coop] Killed by a player the session does not list: the game's notice of it left out, not the "
                 "crash it made at 0xD5BE61 (%ld so far)", n);
    }
}

// ---------------------------------------------------------------- a death that does not reach its respawn
// A death is the global script's chain OnEvent_4000 ("YOU DIED") -> SoloPlayDeath -> SoloPlayDeath_TextWait ->
// SoloPlayDeath_1 -> SoloPlayDeath_2, which asks for the respawn warp (WarpNextStageKick) and clears flag 4000. One
// that has not asked for its warp 15 s after it went ahead (a wait for the fight, limbo, the team or a menu does not
// count) is finished with the chain's last step, as is one when another player rests, so nobody stays dead for the
// rest of a session (docs: "A death that does not reach its respawn").
constexpr double kDeathStall = 15.0;
constexpr uint32_t kReturnStateVar = 0x013784A4;  // [[it]]: 2 = back to the title (OnEvent_4000 waits while > 0)

static uint32_t return_state() {
    uint32_t p = 0, v = 0;
    return read32(kReturnStateVar, &p) && p && read32(p, &v) ? v : 0;
}

static void finish_death(const char* why) {
    if (g_death_finished) return;
    // OnEvent_4000 ignores the death while a return to the title is asked for (GetReturnState > 0). One that was
    // asked for (Quit Game, or the network error handlers' RegistReturnTitle) and never happened is dropped first,
    // and the game's own death gets another 15 s to go ahead ("YOU DIED", the bloodstain, the warp).
    uint32_t p = 0;
    if (return_state() != 0 && !g_return_cleared && read32(kReturnStateVar, &p) && p) {
        g_return_cleared = true;
        LOG_INFO("[coop] Our death has not asked for its respawn (%s): a return to the title (state %u) was asked for "
                 "and never happened; dropped, so the death can go ahead", why, return_state());
        *ptr<uint32_t>(p) = 0;
        g_death_at = now();
        return;
    }
    g_death_finished = true;
    LOG_INFO("[coop] Our death has not asked for its respawn (%s; return state %u, flag 4000 %s): finishing it with "
             "SoloPlayDeath_2", why, return_state(), game::flag(4000) ? "on" : "off");
    if (!game::call_lua("SoloPlayDeath_2")) LOG_ERROR("[coop] SoloPlayDeath_2 could not be called");
}

// A menu or dialog is open (the indictment menu after an invader's kill holds the death until it closes; the same
// checks as the co-op items' "in control"). The dialog ([MenuMan+0x9E8]: +0 its text) is opened by 0xC2B3B0, which
// stores the menu request in +0xC as well (0xC7EE00): 7 or 8 for one with buttons, 9 for an event's message without
// any ("Display Generic Dialog ... No Buttons": a locked door's, a key's). A message without buttons asks nothing and
// holds nobody; it shows while its request is up, and its text then stays in the dialog until another dialog replaces
// it. On 2026-11-02 a door's 10010883 stayed there for 34 minutes in damn_vix's game: every Homeward Bone and Darksign
// trip of the party "waited for our menu" there and never came (his souls taken all the same), and mmamun's game the
// same for 5 minutes. A dialog with buttons keeps its request up while it is open, and its text goes when answered.
bool menu_open() {
    uint32_t mm = 0, request = 0, dialog = 0, text = 0, kind = 0;
    if (!read32(kMenuManVar, &mm) || mm < 0x10000) return false;
    if (read32(mm + 0x60, &request) && request != 0) return true;
    static const uint32_t kOpen[] = {0x40, 0x4C, 0x78, 0x84, 0x80, 0x50, 0xAC};
    for (uint32_t off : kOpen) {
        uint8_t open = 0;
        if (read8(mm + off, &open) && open) return true;
    }
    if (!read32(mm + 0x9E8, &dialog) || dialog <= 0x10000 || !read32(dialog, &text) || text == 0) return false;
    return !(read32(dialog + 0xC, &kind) && kind == 9);
}

static void death_watch_tick() {
    if (!local_dead()) {
        g_death_at = 0;
        g_death_warp = false;
        g_death_finished = false;
        g_return_cleared = false;
        return;
    }
    if (g_death_at == 0 || spectate::holding() || g_limbo || g_team_hold || g_reward_hold || game::loading() ||
        menu_open()) {
        g_death_at = now();
        return;
    }
    if (g_active && !g_invader && !g_death_warp && now() - g_death_at > kDeathStall) finish_death("15 s");
}

// ---------------------------------------------------------------- a rest after a lost boss fight
// Only a load puts a boss fight back to its start (the boss, its fog, its flags): a rest's restarted events end at
// once or put the boss to sleep where it stands, and the boss-room flags stay. Every game in the map runs a fight's
// events, so a teammate who waited outside still has the fight going after the fighters fell (docs: "A rest after a
// lost boss fight reloads too"). A rest while a boss that woke in this game still lives (rules::awake_boss) reloads
// this game at its bonfire. It is decided at the rest, before the rest restarts the events. Every pending reload and
// the fallen's respawns start together (session::set_reset_phase), so no game's old world feeds another's new one,
// and ours waits for our menus to close (a load is not started from one).
constexpr double kResetWait = 15.0;  // our reload waits this long for the fallen to reach their respawn warp
constexpr double kResetNag = 8.0;    // how often we are told that others wait on our menu (the line fades)
constexpr double kPhaseWait = 5.0;   // a teammate whose reload phase for the rest never comes is given up after it
static int g_reset_boss = 0;         // the boss whose lost fight our reload starts over (0 none)
static double g_reset_since = 0;
static double g_reset_told = 0;      // when we were last told that the others wait on our menu
static bool g_phase_given_up = false;

bool reset_pending() { return g_reset_boss != 0; }

static void drop_reset(const char* why) {
    LOG_INFO("[coop] Lost boss fight: our world does not reload (%s)", why);
    g_reset_boss = 0;
    session::set_reset_phase(session::kResetNone);
}

static void reset_after_rest(const char* who) {
    if (!g_active || g_invader || g_reset_boss || local_dead()) return;
    const int boss = rules::awake_boss();
    if (!boss) return;
    g_reset_boss = boss;
    g_reset_since = now();
    g_reset_told = 0;
    g_phase_given_up = false;
    session::set_reset_phase(session::kResetWaiting);
    LOG_INFO("[coop] %s rested while boss %d is awake in this game: its fight was lost, our world reloads at our "
             "bonfire with the fallen",
             who, boss);
}

static void reset_tick() {
    if (!g_reset_boss) return;
    const char* drop = nullptr;
    if (!g_active || g_invader) {
        drop = "the session ended";
    } else if (game::loading() || !game::player()) {
        drop = "a load starts it over anyway";
    } else if (local_dead()) {
        drop = "we fell: our death reloads it";
    }
    if (drop) {
        drop_reset(drop);
        return;
    }
    const double waited = now() - g_reset_since;
    // Each teammate's reload phase comes for the rest it answers (kResetPhase): until every one for this rest is in,
    // the phase we hold for them may be from before it.
    const std::string missing = session::reset_phase_missing();
    if (!missing.empty() && waited >= kPhaseWait && !g_phase_given_up) {
        g_phase_given_up = true;
        LOG_INFO("[coop] Lost boss fight: no reload phase from %s for this rest after %.0f s; not waited for",
                 missing.c_str(), kPhaseWait);
    }
    const bool ready = !menu_open() && !rules::cutscene_playing() && (missing.empty() || waited >= kPhaseWait) &&
                       (session::fallen_at_respawn() || waited >= kResetWait);
    session::set_reset_phase(ready ? session::kResetReady : session::kResetWaiting);
    // The others' respawns and reloads wait while we sit in the bonfire menu (or another): we are told so, as they
    // are told that they wait.
    if (!ready && menu_open() && session::others_wait_on_reset() && now() - g_reset_told >= kResetNag) {
        const bool sitting = motion::local_loop_anim() != 0;
        if (g_reset_told == 0) {
            LOG_INFO("[coop] Lost boss fight: the others wait for our %s", sitting ? "bonfire menu" : "menu");
        }
        g_reset_told = now();
        text::show(sitting ? L"The other players are waiting for you to leave the bonfire"
                           : L"The other players are waiting for you to close the menu");
    }
    if (!ready || !session::resets_ready()) return;
    const int bonfire = session::guest() ? session::guest_respawn_bonfire() : game::last_bonfire();
    const int map = game::bonfire_map(bonfire);
    if (map == -1) {
        drop_reset("no bonfire to reload at");
        return;
    }
    LOG_INFO("[coop] Lost boss fight: our world reloads at bonfire %d after %.1f s (boss %d)", bonfire, waited,
             g_reset_boss);
    g_reset_boss = 0;
    session::set_reset_phase(session::kResetNone);
    text::show(L"The boss fight was lost: the world starts over", 2);
    *ptr<int>(game::game_man() + game::kGmLastBonfire) = bonfire;
    rules::arm_reset_reload();
    arm_pos_drain();
    warp_now(map, -1);
}

bool install() {
    int failed = 0;
    if (!install_param_guard()) {
        ++failed;
        LOG_ERROR("[coop] Player param lookup guard did not match this build");
    }
    if (!install_kill_record_guard()) {
        ++failed;
        LOG_ERROR("[coop] The guard of a kill by an unlisted player (0xD5BE61) did not match this build");
    }
    for (uint32_t site : kMultiDopingSites) {
        if (!redirect_call(site, kMultiDoping, reinterpret_cast<void*>(&no_multi_doping))) {
            LOG_ERROR("[coop] Enemy scaling: the game's own boss co-op buff at %08X did not match this build", site);
        }
    }
    {
        static const uint8_t k[7] = {0x33, 0xC0, 0x53, 0x8B, 0x5C, 0x24, 0x08};
        g_fx_orig = detour(kSpEffectGetter, k, sizeof(k), reinterpret_cast<void*>(&hk_fx_row));
        if (!g_fx_orig) ++failed;
    }
    {
        static const uint8_t k[7] = {0xF7, 0x40, 0x14, 0x00, 0x0E, 0x00, 0x00};  // test dword ptr [eax+14h],0E00h
        if (!detour(kPoiseSum, k, sizeof(k), reinterpret_cast<void*>(&hk_poise_sum))) {
            LOG_ERROR("[coop] Enemy scaling: the poise sum did not match this build (posture scaling is off)");
        }
    }
    {
        // mov eax,[esp+4] ; mov [012DE2B0h],eax
        static const uint8_t k[9] = {0x8B, 0x44, 0x24, 0x04, 0xA3, 0xB0, 0xE2, 0x2D, 0x01};
        g_regene_orig = detour(kRequestRegene, k, sizeof(k), reinterpret_cast<void*>(&hk_regene));
        if (!g_regene_orig) ++failed;
    }
    {
        static const uint8_t k[5] = {0xA1, 0x00, 0x87, 0x37, 0x01};  // mov eax,[01378700h]
        g_warp_orig = reinterpret_cast<CharFn>(detour(kWarpKick, k, sizeof(k), reinterpret_cast<void*>(&hk_warp_kick)));
        if (!g_warp_orig) ++failed;
    }
    {
        static const uint8_t k[5] = {0xA1, 0xA0, 0x84, 0x37, 0x01};  // mov eax,[013784A0h]
        g_sign_warp_orig = reinterpret_cast<VoidFn>(detour(kSetSignWarp, k, sizeof(k), reinterpret_cast<void*>(&hk_sign_warp)));
        if (!g_sign_warp_orig) ++failed;
    }
    if (!install_boss_fog()) {
        LOG_ERROR("[coop] Boss fogs: the boss-room button test did not match this build (not sealed for invasions)");
    }
    if (!redirect_call(kNetUpdateCall, kNetUpdate, reinterpret_cast<void*>(&hk_net_update))) {
        LOG_ERROR("[coop] Enemy updates: the WorldChrMan update's net update call did not match this build (those "
                  "from before a team wipe are kept)");
    }
    if (!redirect_call(kLightCall, kChrLight, reinterpret_cast<void*>(&hk_chr_light))) {
        LOG_ERROR("[coop] Shared light: the character update's light call did not match this build (not shared)");
    }
    if (!redirect_call(kOwnLightCall, kSetPlayerLight, reinterpret_cast<void*>(&hk_own_light))) {
        LOG_ERROR("[coop] Chameleon: our own light call did not match this build (our light stays under Chameleon)");
    }
    g_homeward_hooked = redirect_call(kHomewardStateCall, kHomewardWarp, reinterpret_cast<void*>(&hk_homeward_state));
    if (!g_homeward_hooked) {
        LOG_ERROR("[coop] Homeward miracle: the return-to-bonfire call did not match this build (not usable in a "
                  "session)");
    }
    if (!install_owed()) {
        LOG_ERROR("[coop] Our hits and the host's HP report: the damage packet's send or the HP sync did not match this "
                  "build (a report from before our hit can set it back)");
    }
    if (failed) LOG_ERROR("[coop] %d world rule hook(s) did not match this build", failed);
    return failed == 0;
}

Config g_own_cfg;  // the INI's

void configure(const Config& cfg) {
    g_cfg = cfg;
    g_own_cfg = cfg;
    g_rows_ready = false;
}

// Each game scales the enemies itself, but the host's game decides their health for every game, as a number (the
// HP sync, 0xE40FE0). With the host at BossHealthScaling 105 and the guest at 115 (2026-10-26) the Asylum Demon's
// whole health filled 95 % of the guest's bar (x2.05 of x2.15), all fight long. So a guest takes the host's six.
void set_host_scaling(const int* s) {
    Config want = g_cfg;
    if (s) {
        want.enemy_health = s[0], want.enemy_damage = s[1], want.enemy_posture = s[2];
        want.boss_health = s[3], want.boss_damage = s[4], want.boss_posture = s[5];
    } else {
        want.enemy_health = g_own_cfg.enemy_health, want.enemy_damage = g_own_cfg.enemy_damage;
        want.enemy_posture = g_own_cfg.enemy_posture, want.boss_health = g_own_cfg.boss_health;
        want.boss_damage = g_own_cfg.boss_damage, want.boss_posture = g_own_cfg.boss_posture;
    }
    if (want.enemy_health == g_cfg.enemy_health && want.enemy_damage == g_cfg.enemy_damage &&
        want.enemy_posture == g_cfg.enemy_posture && want.boss_health == g_cfg.boss_health &&
        want.boss_damage == g_cfg.boss_damage && want.boss_posture == g_cfg.boss_posture) {
        return;
    }
    g_cfg = want;
    build_rows();         // in place: the effects already on enemies point at these rows and take the new values
    g_logged_level = -1;   // the level line again, with the new rates
    LOG_INFO("[coop] Enemy scaling: %s (health %d/%d %%, damage %d/%d %%, posture %d/%d %% per extra player, "
             "enemies/bosses)",
             s ? "the host's settings" : "our own settings again", g_cfg.enemy_health, g_cfg.boss_health,
             g_cfg.enemy_damage, g_cfg.boss_damage, g_cfg.enemy_posture, g_cfg.boss_posture);
}

void tick() {
    kill_record_tick();
    if (game::loading()) {
        g_settled_at = 0;
    } else if (g_settled_at == 0) {
        g_settled_at = now();
    }
    bonfire_tick();
    pos_drain_tick();
    owed_tick();
    handoff_tick();
    const uint32_t me = game::player();
    const bool alive = me && hp(me) > 0;
    if (me && g_was_alive && !alive) {
        g_fell_at = now();
        if (g_active && g_death_fn) g_death_fn();
    }
    if (me) g_was_alive = alive;
    if (g_wither_pending && me && !game::loading()) wither_blossoms(g_wither_pending, g_wither_tell);
    // The debuff follows the Crimson Blossoms in the inventory (effects do not survive a map load).
    if (me && alive && !game::loading()) {
        if (settled()) debuff_tick(me);
    } else if (!me) {
        g_debuff_applied = 0;
    }
    refill_tick(me);
    if (g_limbo) {
        if (!local_dead()) {
            g_limbo = false;
        } else if (g_rest_heard) {
            release_limbo("someone rested");
        } else if (g_everyone_dead) {
            release_limbo("everyone fell", true);
        } else if (!boss_fight() && !rules::state().teammate_boss_fight && !g_invader_present) {
            release_limbo("the fight is over");
        } else if (!g_active) {
            release_limbo("the session ended");
        } else if (now() - g_limbo_since > 600.0) {
            release_limbo("time limit");
        }
    }
    if (!local_dead()) {  // alive again, or loading (no character)
        g_team_asked = false;
        g_trip_release = false;
    }
    deadlist::tick();
    death_watch_tick();
    reset_tick();
    if (g_team_hold) {
        if (!local_dead()) {
            g_team_hold = false;  // a load took over (the trip home) or we live again
        } else if (session::team_respawn_go()) {
            g_team_hold = false;
            respawn_now();
        }
    }
    defeat_tick();
    if (g_reward_hold) {
        if (!local_dead()) {
            g_reward_hold = false;
        } else if (!reward_pending()) {
            g_reward_hold = false;
            // A teammate who fell during the wait made this a team wipe: our respawn waits for theirs at the barrier,
            // as at our first warp (their game's barrier waits 15 s or more for ours, longer than this hold). The wait
            // itself is not cut short: our game's own event 970 gives our later rewards, and only our reload ends it.
            if (session::team_respawn_wait()) {
                LOG_INFO("[coop] The boss's rewards are in; our respawn now waits for the team");
                g_team_hold = true;
            } else {
                LOG_INFO("[coop] Our respawn goes: the boss's rewards are in");
                respawn_now();
            }
        }
    }
    // The Crimson Blossoms belong to a session: in the world with none for 3 s (home again, the session closed, a
    // character loaded with some from an earlier session), they wither. At home they lie in the own world's key
    // array, which a visit to another world does not show, so one from a death at home came back after a visit.
    if (me && !g_active && !game::loading()) {
        if (g_no_session_since == 0) g_no_session_since = now();
        if (now() - g_no_session_since > 3.0 && g_blossom_count_fn && g_blossom_count_fn() > 0) {
            wither_blossoms("no session (they last a session)", false);
        }
    } else {
        g_no_session_since = 0;
    }
    // The first frames after a load can still list the old map's freed enemies (their effect lists faulted when
    // read, 2026-10-31, at the reload after a lost boss fight and at a respawn): the scaling, which adds and takes
    // effects, waits a little after every load.
    static double loaded_at = 0;
    if (!game::loading()) {
        if (loaded_at == 0) loaded_at = now();
        if (now() - loaded_at >= 2.0) scale_tick();
    } else {
        loaded_at = 0;
        // A load frees every enemy, and the next ones may get the same addresses: what we knew goes with them. Our list
        // for the vicinity scaling too: our player is somewhere else after it.
        g_ran.clear();
        g_scaled.clear();
        g_fill_hp.clear();
        g_base_max.clear();
        g_scaled_at.clear();
        g_regrow.clear();
        g_low_hp.clear();
        g_seen_up.clear();
        g_zero_since.clear();
        g_zombie_done.clear();
        g_hands.clear();
        g_spot_watch.clear();
        g_forced_max.clear();
        g_first_update.clear();
        g_reports_now.clear();
        g_reports_before.clear();
    }
}

// ---------------------------------------------------------------- bonfires shared from the host's world
std::vector<uint8_t> bonfire_points() {
    std::vector<uint8_t> out;
    each_bonfire([&](uint32_t entry, int object) {
        const BonfireState st = read_bonfire(entry);
        if (out.size() >= kBonfireBytes * kMaxBonfires) return;
        BonfirePoints p{object, static_cast<int16_t>(st.a), static_cast<int16_t>(st.b), st.kindle, {}};
        const auto* raw = reinterpret_cast<const uint8_t*>(&p);
        out.insert(out.end(), raw, raw + sizeof(p));
    });
    return out;
}

bool bonfires_changed() {
    const bool was = g_bonfires_dirty;
    g_bonfires_dirty = false;
    return was;
}

void set_host_bonfires(const uint8_t* data, uint32_t size) {
    g_host_bonfires.clear();
    for (uint32_t i = 0; i + sizeof(BonfirePoints) <= size; i += sizeof(BonfirePoints)) {
        BonfirePoints p{};
        std::memcpy(&p, data + i, sizeof(p));
        g_host_bonfires[p.object] = HostBonfire{p.a, p.b, p.level};
    }
    if (!g_host_bonfires_known && ++g_bonfire_lines <= 120) {
        LOG_INFO("[coop] The host's bonfires came (%zu): their kindling is ours while we are in their world",
                 g_host_bonfires.size());
    }
    g_host_bonfires_known = true;
}

bool bonfire_lit(int object) {
    bool lit = false;
    each_bonfire([&](uint32_t entry, int o) {
        if (o != object) return;
        const BonfireState st = read_bonfire(entry);
        lit = static_cast<int16_t>(st.a) > 0 || st.kindle > 0;
    });
    return lit;
}

void note_lit_here(int object) {
    if (game::own_world() || g_invader) return;  // (an invader's visit leaves its bonfires as they were)
    g_lit_here.insert(object);
    g_bonfire_hold[object] = now() + 2.0;
    // Whatever the host's game says next, the light is there: a guest's own light shows at once.
    if (const auto it = g_host_bonfires.find(object); it != g_host_bonfires.end() && it->second.a < kLitPoints) {
        it->second.a = kLitPoints;
        if (it->second.level < 1) it->second.level = 1;
    }
}

void note_own_kindle(int object) {
    // The guest's game adds the points to its entry now; the host's answer follows. Until then the host's points here
    // are taken as kindled too, so that the copy does not take them back.
    g_bonfire_hold[object] = now() + 2.0;
    if (const auto it = g_host_bonfires.find(object); it != g_host_bonfires.end()) {
        it->second.a = static_cast<int16_t>(std::min(32000, it->second.a + kLitPoints));
        it->second.level = static_cast<uint8_t>(std::min(4, it->second.level + 1));
    }
}

bool kindle_for_guest(int object) {
    uint32_t found = 0;
    each_bonfire([&](uint32_t entry, int o) {
        if (o == object) found = entry;
    });
    g_bonfires_dirty = true;  // the guest hears our points either way (its game counted the Kindle already)
    if (!found) {
        LOG_INFO("[coop] Bonfire %d: a guest kindled it, but our world has no such bonfire lit", object);
        return false;
    }
    const int16_t before = *ptr<int16_t>(found + 8);
    uint32_t fn = kBonfireAddPoints;
    __try {
        __asm {
            push esi
            mov esi, found
            push 0
            push 10
            call fn
            pop esi
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    const int16_t after = *ptr<int16_t>(found + 8);
    LOG_INFO("[coop] Bonfire %d: kindled by a guest in our world (points %d -> %d%s)", object, before, after,
             after == before ? ": at its limit already" : "");
    return after != before;
}

void set_session(bool active, bool invader, bool invader_present) {
    // An invader arrives: the boss fogs shut for the co-op players until it is gone (SealBossFogsDuringInvasions).
    if (active && !invader && invader_present && !g_fog_told && session::seal_boss_fogs()) {
        g_fog_told = true;
        text::show(L"The boss fogs are sealed while an invader is in this world");
    }
    if (!invader_present || !active) g_fog_told = false;
    g_active = active;
    g_invader = invader;
    g_invader_present = invader_present;
    if (!active) {
        g_players = 1;
        g_everyone_dead = false;
    }
}

void set_players(int coop_players) { g_players = std::max(1, coop_players); }

void set_vicinity(bool on) {
    if (on == g_vicinity) return;
    g_vicinity = on;
    LOG_INFO("[coop] Enemy scaling by vicinity %s", on ? "on (the host's VicinityScaling): each enemy for the co-op "
             "players whose games run it" : "off: every enemy for the session's co-op players");
}

void near_handles(std::vector<uint16_t>* out) {
    out->clear();
    if (!g_active || g_invader || game::loading()) return;
    for (const auto& [handle, at] : g_ran) {
        if (g_ran_frozen || now() - at <= kNearKeep) out->push_back(handle);
    }
}
void set_everyone_dead(bool all_dead) { g_everyone_dead = all_dead; }
void set_rest_handler(void (*fn)()) { g_rest_fn = fn; }
bool set_homeward_state_handler(bool (*fn)()) {
    g_homeward_state = fn;
    return g_homeward_hooked;
}
void set_before_rest_handler(void (*fn)()) { g_before_rest_fn = fn; }
void set_death_handler(void (*fn)()) { g_death_fn = fn; }
void set_blossom_counter(int (*fn)()) { g_blossom_count_fn = fn; }
void set_blossom_wither(void (*fn)()) { g_wither_fn = fn; }
void set_blossom_give(bool (*fn)()) { g_blossom_give_fn = fn; }

void clear_death_debuff() {
    const uint32_t me = game::player();
    int removed = 0;
    if (me) {
        for (int id = kDebuff; id < kDebuff + 5; ++id) {
            if (!find_effect(me, id, nullptr)) continue;
            remove(me, id);
            ++removed;
        }
    }
    if (removed || g_debuff_applied) {
        LOG_INFO("[coop] Death debuff cleared (%d effect(s))", removed);
    }
    g_debuff_applied = 0;
}

void remote_rest() {
    uint32_t wcm = 0, state = 0;
    if (read32(kWorldChrManVar, &wcm) && wcm && read32(wcm + kWorldReset, &state) && state == 0) {
        rules::note_world_reset();
        *ptr<uint32_t>(wcm + kWorldReset) = 1;
        LOG_INFO("[coop] Another player rested: the world resets");
    }
    g_rest_heard = true;
    // Anyone's rest brings the world's enemies back: everyone's Crimson Blossoms wither, as the one who rested.
    if (g_active && !g_invader) wither_blossoms("another player rested", true);
    deadlist::note_rest();
    spectate::someone_rested();
    reset_after_rest("Another player");
    session::report_reset_phase();  // for this rest, whether our world reloads or not
    // A death that is not waiting for the fight but is stuck before its respawn goes ahead too.
    // (An ordinary death reaches its warp in about 8 s; one that has not after 10 s is stuck.)
    if (local_dead() && g_active && !g_invader && !g_death_warp && !spectate::holding() && g_death_at != 0 &&
        now() - g_death_at > 10.0) {
        finish_death("another player rested");
    }
}

bool scale_ready(uint32_t chr) {
    // With no other co-op player for it, a Bloody Mary still scales it (the rows of no extra player, scale_tick). Taken
    // as ready before that, a reload's hurt list gave its share of the unscaled max and the Mary's growth then came on
    // top in points: a Burg hollow at 57/123 in the guest's game came back at 25/53 and then 42/70 in the host's
    // (2026-12-02 cross-play test).
    if (!g_active || (!g_bloody && !enemy_level(chr))) return true;
    const auto it = g_scaled.find(chr);
    if (it == g_scaled.end() || g_fill_hp.count(chr)) return false;
    const auto b = g_base_max.find(chr);
    if (b == g_base_max.end()) return true;
    return std::abs(max_hp(chr) - scaled_max(b->second, it->second)) <= 1;
}

// A gauge counts unless its boss is here and dead (a gauge left up after its fight: rules::own_gauge_tick).
bool boss_fight() {
    for (int slot = 0; slot < 2; ++slot) {
        const uint32_t h = boss_handle(slot);
        if (h != 0xFFFFFFFF && !rules::gauge_boss_dead(h)) return true;
    }
    return false;
}

// The death we are in is part of a team wipe, as keep_dead_on_reload decides it when the warp goes (asked by the
// death text, deathtext.cpp).
bool team_wipe_death() {
    // The death script can ask before tick() has seen the fall (a fall death starts its text in the same frame).
    const double fell = g_was_alive ? now() : g_fell_at;
    if (g_active && g_invader) return local_dead() && session::invader_team_fell();  // the invaders' team (1.7.0)
    return g_active && local_dead() && g_players >= 2 && session::wipe_reload(fell);
}

bool local_dead() {
    const uint32_t me = game::player();
    return me && hp(me) <= 0;
}

bool has_effect(uint32_t chr, int id) { return settled() && find_effect(chr, id, nullptr) != 0; }

bool in_limbo() { return g_limbo; }

void trip_release() {
    g_trip_release = true;
    release_limbo("the host's trip home");
}

void warp_now(int map, int point) {
    // This warp replaces a respawn that waits for the team (the trip home): it must not go as well.
    if (g_team_hold) LOG_INFO("[coop] Team wipe: our respawn no longer waits (another warp goes instead)");
    g_team_hold = false;
    g_reward_hold = false;
    g_team_asked = true;
    g_limbo = false;
    g_bypass = true;
    game::warp(map, point);
    g_bypass = false;
}

void bypass_limbo(bool on) { g_bypass = on; }

// A guest, at each call of set_bloody that keeps the count: the host's report of each living enemy (see g_regrow).
void note_reports() {
    g_reports_now.clear();
    if (!session::guest() || game::loading() || !settled()) return;
    each_enemy([&](uint32_t chr) {
        if (hp(chr) > 0) g_reports_now[chr] = rules::host_hp_report(chr);
    });
}

void set_bloody(int count) {
    count = std::max(0, std::min(kMaxBloody, count));
    if (count == g_bloody) {
        note_reports();
        return;
    }
    g_reports_before.swap(g_reports_now);
    g_reports_now.clear();
    const int was = g_bloody;
    g_bloody = count;
    if (!g_rows_ready) build_rows();
    g_logged_level = -1;
    g_last_scale = 0;  // the living enemies follow at the next frame (follow_count)
    LOG_INFO("[coop] Bloody Mary: %d -> %d (enemies +%.0f%% health, bosses +%.0f%%)", was, count,
             count * g_cfg.enemy_health / 3.0, count * g_cfg.boss_health / 8.0);
}

int bloody() { return g_bloody; }

bool apply_own_effect(uint32_t chr, int id) { return apply(chr, id); }

}  // namespace coop::world
