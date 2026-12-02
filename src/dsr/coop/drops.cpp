// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#include "drops.h"

#include "game.h"
#include "hook.h"
#include "items.h"
#include "log.h"
#include "party.h"
#include "session.h"
#include "text.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace coop::drops {

namespace {

// ---------------------------------------------------------------- the drops a world gives once
// One row per enemy that a map script removes on every load once its flag is on (Force Character Death or
// disabled), with what the script awards when it dies (Award Items (Including Clients) 2003[36], Award Item Lot
// 2003[04]) and its own NpcParam lot (itemLotId_1, dropped at its death by 0xE80670), unless that script drops its
// treasure again on every load (the NPCs, whose lots carry their own one-time flags). The bosses' rewards from
// common event 970 (a boss flag, then up to three lots) are rows without an enemy. 141 such rows, from every map's
// script: the Black Knights, crystal lizards, drakes, Titanite Demons, mimics, Pinwheel's masks, the Stray Demon's
// slab, the Taurus and Capra Demons' weapons, Havel, Ricard's Rapier, the Oolacile Humanity sprites.
//
// And the NPCs' gifts (54 rows): a talk script turns a flag on and common event 911 (49 gifts), 890 (4) or 910 (1)
// awards the gift's lot to every player whose game sees the flag turn on, wherever they are. A common event starts
// again at every load and ends at once on a flag already on, so a player whose game was loading missed the gift for
// good (2026-10-28). A gift that may come again (911 slot 41, 910) turns its flag off right after: a game that gets
// the on and the off together (another game's award came between) never sees it on either.
// Remastered (D17, drops_table.inc from its own data): the same 195 rows, and nine more gifts of common event 911
// (slots 49-57: its covenant items, on the flag of joining each covenant; per player, D71): 63 gift rows.
struct Row {
    int32_t flag;     // on once it is gone for good: its script's own done flag, the boss flag, the gift's talk flag
    int32_t entity;   // the enemy (0: a common event's row)
    int32_t floor;    // its own drop, on the floor where it dies (0 none)
    int32_t lots[3];  // what its scripts award, into the inventory (0 none)
    int32_t slot;     // the common event's slot that awards it (-1: an enemy's row)
    int32_t event;    // the common event: 970 a boss's rewards, 911/890/910 an NPC's gift (0: an enemy's row)
};
const Row kRows[] = {
#include "drops_table.inc"
};
constexpr int kRowCount = static_cast<int>(sizeof(kRows) / sizeof(kRows[0]));
constexpr uint8_t kFloorBit = 1u << 3;  // bits 0-2: lots[0..2]

// Our game's own roll can come a little after the flag: the floor drop waits for the death animation, an award for
// our copy of the enemy to die, and common event 970's second and third lots for 5 s after the first. After this the
// mod rolls it, also while our copy of the enemy still stands: a drop the mod gave is never given again by the game
// (allow_award, floor_drop_here), so that copy dying here later gives nothing twice. Until 1.4.0 a standing copy
// waited 90 s for its death here: on 2026-11-02 Darksim killed Havel and the players elsewhere in the Undead Burg,
// whose Havel still stood, got his ring a minute and a half later (the Titanite Demon's drop the same).
constexpr double kWait = 12.0;
// An enemy our game has not loaded at all cannot drop for us: rolled after this.
constexpr double kNotLoadedWait = 2.0;
constexpr double kForget = 120.0;    // a record without a drop of ours outlives its last change by this much
constexpr double kRetry = 5.0;       // an item that did not fit in the inventory is tried again this often

struct Item {
    uint32_t category;  // 0 weapon, 0x10000000 armor, 0x20000000 ring, 0x40000000 goods
    int32_t id;
    int count;
};
// One drawn entry of a lot: its items, and its one-time flag (-1 none), set once every item is in the inventory.
struct Owed {
    int flag = -1;
    std::vector<Item> items;
};

struct State {
    uint64_t world = 0;   // whose world it was recorded in (session::world_owner)
    double armed_at = 0;  // its flag turned on in our game during a session (0: not yet)
    double touched = 0;   // last change
    int loads = 0;        // g_loads when it was armed
    uint8_t got = 0;      // what our game has: its own roll, or ours
    uint8_t ours = 0;     // ... of which the mod rolls (the game's own late roll of these is skipped)
    uint8_t give = 0;     // still to roll, once the player can take it
    bool missed = false;  // the mod rolls a drop our game missed (the line says so)
    std::vector<Owed> owed;  // rolled for us, not in the inventory yet (it did not fit)
    double retry_at = 0;
    bool told_full = false;
    int landed = 0;          // items put in the inventory at the last delivery
};
std::map<int, State> g_rows;  // row index -> state; one with a drop of ours is kept while the character is loaded
std::vector<int> g_flags;     // every row's flag, sorted
bool g_installed = false;
int g_loads = 0;              // map loads seen
bool g_was_loading = false;
bool g_was_active = false;    // we were in a session at the last tick
std::wstring g_owner;         // the character the records are for

double now() { return GetTickCount64() / 1000.0; }

// Our part of a session: the host or a co-op guest. An invader's game keeps the vanilla drops.
bool active() { return g_installed && session::in_session() && !session::invader(); }

uint8_t needs(const Row& r) {
    uint8_t n = r.floor > 0 ? kFloorBit : 0;
    for (int i = 0; i < 3; ++i) {
        if (r.lots[i] > 0) n |= static_cast<uint8_t>(1u << i);
    }
    return n;
}

int lot_of(const Row& r, int bit) { return bit == 3 ? r.floor : r.lots[bit]; }

bool gift(const Row& r) { return r.event == 911 || r.event == 890 || r.event == 910; }

// For the log: "enemy 1010700", "boss rewards (event 970 slot 3)", "NPC gift (event 911 slot 0)".
std::string what(const Row& r) {
    char buf[64];
    if (r.entity) {
        std::snprintf(buf, sizeof(buf), "enemy %d", r.entity);
    } else {
        std::snprintf(buf, sizeof(buf), "%s (event %d slot %d)", gift(r) ? "NPC gift" : "boss rewards", r.event, r.slot);
    }
    return buf;
}

// ---------------------------------------------------------------- the game's characters
// Remastered: 0x480EB0 (rcx the Lua events [0x1C7B1B0], edx entity, r8 0, r9 0; rules.cpp calls it the same way) for
// PTDE's 0xD6C360 (eax = entity).
constexpr uintptr_t kChrByEntity = 0x480EB0;  // PTDE 0x00D6C360: entity id -> character, or 0
constexpr uintptr_t kChrHp = 0x3E8;           // PTDE 0x2D4

uintptr_t chr_by_entity(int entity) {
    uintptr_t events = 0;
    if (!read_ptr(va(game::kLuaEventsVar), &events) || !events) return 0;
    using Fn = uintptr_t (*)(uintptr_t, int, uintptr_t, uintptr_t);
    __try {
        return reinterpret_cast<Fn>(va(kChrByEntity))(events, entity, 0, 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

int chr_hp(uintptr_t chr) {
    uint32_t hp = 0;
    return chr && read32(chr + kChrHp, &hp) ? static_cast<int>(hp) : 0;
}

// The enemy cannot drop anything in our game any more: not loaded here, or dead.
bool enemy_gone(int entity) { return entity == 0 || chr_hp(chr_by_entity(entity)) <= 0; }

// ---------------------------------------------------------------- the game's lot roll
// 0x47F640 (stdcall(roll, 0), as the enemy drop 0xDC80A0 and the award 0xDC9170 call it) draws a lot and the lots
// after it (lot + 1, ... while rows exist), skipping an entry whose one-time flag (getItemFlagId) is on, with the
// player's item discovery from 0xDC9FC0 (xmm0). Each drawn entry is 0x50 bytes: +0 the flag to set once it is
// given (-1 none), +5 the number of items, then from +8 per item 0xC bytes: +0 the id (low 28 bits), +4 the
// category in the high nibble (0xF: nothing), +8 the count (byte), as 0x4810E0 decodes them. 0x562B30 frees the
// entries (cdecl). 0xDC9170 then hands each item to the inventory and sets the flag through the block lookup.
// Remastered, as its enemy drop 0x3FC600 does it: the luck 0x3F51E0 -> xmm0 ([GameDataMan]+0x10, +0x84); the roll
// filled by 0x3F4ED0 (rcx roll, edx lot, xmm2 luck, r9b apply 1) and drawn by 0x3F4F30 (rcx roll, dl 1, r8 0); the
// roll grows to 0x18 bytes (the entries a pointer at +0x10, the count at +0xC) and 0x3F4EF0 (rcx roll) frees them.
// The entries are PTDE's: 0x50 bytes, the same fields, decoded by 0x4001E0 / 0x3F2820 as by 0x4810E0.
struct Roll {
    int32_t lot;
    float luck;
    uint8_t apply;  // 1 in the drop and the award
    uint8_t pad[3];
    int32_t count;
    uintptr_t entries;
};
static_assert(sizeof(Roll) == 0x18, "the game's lot roll");
constexpr uintptr_t kRollSetup = 0x3F4ED0;  // Remastered only (PTDE filled the roll inline)
constexpr uintptr_t kRollLot = 0x3F4F30;    // PTDE 0x0047F640
constexpr uintptr_t kLuck = 0x3F51E0;       // PTDE 0x00DC9FC0
constexpr uintptr_t kFree = 0x3F4EF0;       // PTDE 0x00562B30 (cdecl(entries); Remastered takes the roll)
constexpr uintptr_t kEntrySize = 0x50;
// The inventory's own add (items.cpp): (PlayerGameData+0x280, category, id, count, 1, award 1, 0, 1) -> slot, -1 full
// (PTDE 0x00C0B700 stdcall(PlayerGameData+0x1B8, category, id, count, 1, 0)).
constexpr uintptr_t kInventoryAdd = 0x7479E0;  // PTDE 0x00C0B700
constexpr uintptr_t kPgdInventory = 0x280;     // PTDE 0x1B8

bool draw(Roll* rp) {
    using LuckFn = float (*)();
    using SetupFn = Roll* (*)(Roll*, int32_t, float, uint8_t);
    using RollFn = void (*)(Roll*, uint8_t, uintptr_t);
    __try {
        const float luck = reinterpret_cast<LuckFn>(va(kLuck))();
        reinterpret_cast<SetupFn>(va(kRollSetup))(rp, rp->lot, luck, rp->apply);
        reinterpret_cast<RollFn>(va(kRollLot))(rp, 1, 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

void free_draw(Roll* rp) {
    using FreeFn = void (*)(Roll*);
    __try {
        reinterpret_cast<FreeFn>(va(kFree))(rp);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

bool roll(int lot, std::vector<Owed>* out) {
    Roll r{};
    r.lot = lot;
    r.apply = 1;
    if (!draw(&r)) {
        LOG_ERROR("[coop] Rolling item lot %d failed", lot);
        return false;
    }
    for (int e = 0; e < r.count && e < 16 && r.entries; ++e) {
        const uintptr_t base = r.entries + e * kEntrySize;
        uint32_t flag = 0;
        uint8_t n = 0;
        if (!read32(base, &flag) || !read8(base + 5, &n)) break;
        Owed entry;
        entry.flag = static_cast<int32_t>(flag) >= 0 ? static_cast<int32_t>(flag) : -1;
        for (int k = 0; k < n && k < 6; ++k) {
            uint32_t id = 0, cat = 0;
            uint8_t count = 0;
            if (!read32(base + 8 + k * 12, &id) || !read32(base + 12 + k * 12, &cat) ||
                !read8(base + 16 + k * 12, &count)) {
                break;
            }
            const uint32_t c = (cat >> 28) & 0xF;
            if ((c != 0 && c != 1 && c != 2 && c != 4) || count == 0) continue;  // the lot's "nothing"
            entry.items.push_back(Item{c << 28, static_cast<int32_t>(id & 0x0FFFFFFF), count});
        }
        out->push_back(std::move(entry));
    }
    if (r.entries) free_draw(&r);
    return true;
}

bool add_to_inventory(const Item& it) {
    const uintptr_t pgd = game::player_game_data();
    if (!pgd) return false;
    int slot = -1;
    __try {
        using Fn = int (*)(uintptr_t, uint32_t, int32_t, int32_t, char, char, char, char);
        slot = reinterpret_cast<Fn>(va(kInventoryAdd))(pgd + kPgdInventory, it.category, it.id, it.count, 1, 1, 0, 1);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        slot = -1;
    }
    return slot != -1;
}

// ---------------------------------------------------------------- item names
// The name getters (weapon 0xD17D10, armor 0xD17C50, ring 0xD17B90, goods 0xD17DD0) ask the FMG lookup for the
// 1.0.2 patch FMG first and then the base one (MsgRepository offsets below).
// Remastered (text.cpp): the lookup 0x53DF10 (rcx FMG, edx id), MsgRepository [0x1C7E3E8] with FMG category N at
// +8 + 8 * N (PTDE +4 + 4 * N): every offset doubles. Its item archive has the same categories (goods 10/111, weapons
// 11/115, armor 12/117, rings 13/113, D17's data).
constexpr uintptr_t kFmgLookup = 0x53DF10;    // PTDE 0x00D175E0 (edx = id, [esp+4] = FMG; cdecl)
constexpr uintptr_t kMsgRepoVar = 0x1C7E3E8;  // PTDE 0x013785DC

const wchar_t* fmg_text(uintptr_t fmg, int32_t id) {
    using Fn = const wchar_t* (*)(uintptr_t, uint32_t);
    __try {
        return reinterpret_cast<Fn>(va(kFmgLookup))(fmg, static_cast<uint32_t>(id));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

std::wstring item_name(const Item& it) {
    // PTDE {0x1D0, 0x30}, {0x1D8, 0x34}, {0x1C8, 0x38}, -, {0x1C0, 0x2C}.
    static const uintptr_t kNames[5][2] = {{0x3A0, 0x60}, {0x3B0, 0x68}, {0x390, 0x70}, {0, 0}, {0x380, 0x58}};
    const uint32_t c = it.category >> 28;
    uintptr_t repo = 0;
    if (c > 4 || !kNames[c][0] || !read_ptr(va(kMsgRepoVar), &repo) || !repo) return L"";
    for (uintptr_t off : kNames[c]) {
        uintptr_t fmg = 0;
        if (!read_ptr(repo + off, &fmg) || !fmg) continue;
        const wchar_t* s = fmg_text(fmg, it.id);
        if (s && *s) {
            std::wstring name(s);
            if (it.count > 1) name += L" x" + std::to_wstring(it.count);
            return name;
        }
    }
    return L"";
}

// ---------------------------------------------------------------- giving
// Rolls one lot for us. The draw is kept until it is all in the inventory, so an item that did not fit is not rolled
// again: a weapon won at 20 % stays won.
void roll_lot(int lot, State* s) {
    std::vector<Owed> drawn;
    if (!roll(lot, &drawn)) return;
    size_t n = 0;
    for (const Owed& e : drawn) n += e.items.size();
    if (!n) LOG_INFO("[coop] One-time drop: lot %d gave nothing (its chance did not come up)", lot);
    for (Owed& e : drawn) s->owed.push_back(std::move(e));
}

// Puts what is owed in the inventory and shows it in the game's item-get window, as the game's award (0xDC8CD0) does.
// An entry's one-time flag is set once all its items are in, as the award (0xDC9170) sets it after giving them; what
// did not fit stays owed. The names of what came without the window go to `names`, of what did not fit to `full`.
void deliver(State* s, std::vector<std::wstring>* names, std::vector<std::wstring>* full) {
    for (auto e = s->owed.begin(); e != s->owed.end();) {
        for (auto it = e->items.begin(); it != e->items.end();) {
            // The add takes a whole stack or nothing (0xC0B700 returns -1); as many as fit go in, the game's award
            // asking 0xDC55C0 how many that is.
            int put = 0;
            for (int k = it->count; k >= 1 && !put; --k) {
                Item part = *it;
                part.count = k;
                if (add_to_inventory(part)) put = k;
            }
            if (put) {
                Item part = *it;
                part.count = put;
                LOG_INFO("[coop] One-time drop: item %08X %d x%d is in the inventory", it->category, it->id, put);
                ++s->landed;
                const std::wstring name = item_name(part);
                if (!items::show_obtained(it->category, it->id, put) && !name.empty()) names->push_back(name);
                it->count -= put;
            }
            if (it->count <= 0) {
                it = e->items.erase(it);
            } else {
                LOG_INFO("[coop] One-time drop: item %08X %d x%d did not fit in the inventory; it stays owed",
                         it->category, it->id, it->count);
                const std::wstring name = item_name(*it);
                if (!name.empty()) full->push_back(name);
                ++it;
            }
        }
        if (e->items.empty()) {
            if (e->flag >= 0) game::set_flag(e->flag, true);
            e = s->owed.erase(e);
        } else {
            ++e;
        }
    }
}

std::wstring join(const std::vector<std::wstring>& names) {
    std::wstring out;
    for (size_t i = 0; i < names.size() && i < 4; ++i) out += (i ? L", " : L"") + names[i];
    if (names.size() > 4) out += L", ...";
    return out;
}

// Standing in the world, alive: what is given now is seen.
bool can_take() {
    const uintptr_t me = game::player();
    return game::in_game() && !game::loading() && me && chr_hp(me) > 0;
}

// A record's knowledge of its enemy is void (a new playthrough's enemy, or its flag off); what is owed stays.
void forget(State* s) {
    s->armed_at = 0;
    s->got = 0;
    s->ours = 0;
}

// A record belongs to one world: the same enemy elsewhere (a guest's own world after the trip home, another host's)
// is another enemy, and the flag that says it is gone is that world's. A record from another world is forgotten
// before it is used; what is owed stays.
State& in_this_world(State& s) {
    const uint64_t w = session::world_owner();
    if (s.world != w) {
        if (s.got || s.ours || s.armed_at > 0) {
            LOG_INFO("[coop] One-time drop: a record from another world (%016llX) does not count here", s.world);
        }
        forget(&s);
        s.world = w;
    }
    return s;
}

// Drops our game did not roll: ours to roll.
void claim(State* s, const Row& r, uint8_t missing, double t, const char* when) {
    s->got |= missing;
    s->ours |= missing;
    s->give |= missing;
    s->missed = true;
    s->touched = t;
    LOG_INFO("[coop] One-time drop: %sour game did not roll %s (flag %d); we roll it", when, what(r).c_str(), r.flag);
}

// The session is over: the hooks no longer tell a drop of ours from the game's, only record what the game pays (got)
// while a row is armed. A drop is ours now if its enemy can no longer drop here: not loaded, or dead (a corpse whose
// floor drop came while we were down never drops again: 0xE80670 returns without its "dropped" bit then), or, for a
// boss's rewards, a load cut event 970 short. A living enemy stays armed: its death here pays as the game does.
void settle_session_end(double t, bool loading) {
    for (auto& [i, s] : g_rows) {
        const Row& r = kRows[i];
        const uint8_t missing = needs(r) & ~s.got;
        if (s.armed_at <= 0 || !missing) continue;
        const bool gone = r.entity ? enemy_gone(r.entity) : (g_loads != s.loads || loading);
        if (gone) claim(&s, r, missing, t, "the session ended; ");
    }
}

// A load after the session (a trip home, a rest, a death, the title): it removes every one-time enemy whose flag is
// on without a drop (Force Character Death without souls, 0xD66600) and cuts event 970 short, so whatever is still
// armed and missing is ours.
void settle_load(double t) {
    for (auto& [i, s] : g_rows) {
        const Row& r = kRows[i];
        const uint8_t missing = needs(r) & ~s.got;
        if (s.armed_at > 0 && missing) claim(&s, r, missing, t, "a load after the session; ");
    }
}

int row_of_entity(uintptr_t chr) {
    if (!chr) return -1;
    for (int i = 0; i < kRowCount; ++i) {
        if (kRows[i].entity && kRows[i].floor > 0 && chr_by_entity(kRows[i].entity) == chr) return i;
    }
    return -1;
}

// ---------------------------------------------------------------- the floor drop
// 0xE80670 (esi = the character) drops a dead enemy's NpcParam lot once (chr+0x1FF bit 0x40, set by its caller
// after this call) when the local player is alive: 0xDC9410 (eax = the NpcParam row, stdcall(ItemMan, handle))
// -> 0xDC80A0, the items on the floor at the corpse. A one-time enemy's drop goes into the inventory instead
// while we are in a session, as its scripted award would.
// Remastered: 0x32F870 (rcx = the character, kept in rsi) calls 0x3FC8E0 (rcx ItemMan, edx handle chr+8, r8 the
// NpcParam row from vtable +0x100) -> 0x3FC600 at 0x32F8D5, and sets the "dropped" bits itself right after the call
// (or [rsi+0x2A7],0x41; PTDE's caller set +0x1FF bit 0x40): a mid-hook on the call, which goes on after the call to
// skip the drop. The bits are set either way, as in PTDE.
constexpr uintptr_t kFloorDropSite = 0x32F8D5;   // PTDE 0x00E806BD
constexpr uintptr_t kFloorDrop = 0x3FC8E0;       // PTDE 0x00DC9410
constexpr uintptr_t kFloorDropAfter = 0x32F8DA;  // the instruction after the call

int floor_drop_here(uintptr_t chr) {
    if (!active()) {
        // After the session: a drop the mod rolls is held back (while its flag is on); one the game pays is noted.
        for (auto it = g_rows.begin(); it != g_rows.end(); ++it) {
            const Row& r = kRows[it->first];
            if (!r.entity || r.floor <= 0 || chr_by_entity(r.entity) != chr) continue;
            State& s = in_this_world(it->second);
            if (!game::flag(r.flag)) {
                forget(&s);  // a new playthrough's enemy
                return 1;
            }
            if (s.ours & kFloorBit) {
                LOG_INFO("[coop] One-time drop: enemy %d died here after its drop was given; no second drop",
                         r.entity);
                return 0;
            }
            if (s.armed_at > 0) s.got |= kFloorBit;
            return 1;
        }
        return 1;
    }
    const int row = row_of_entity(chr);
    if (row < 0) return 1;
    State& s = in_this_world(g_rows[row]);
    if ((s.got & kFloorBit) && !game::flag(kRows[row].flag)) forget(&s);  // a new playthrough's enemy
    s.touched = now();
    if (s.got & kFloorBit) {
        LOG_INFO("[coop] One-time drop: enemy %d died here after its drop was given; no second drop",
                 kRows[row].entity);
        return 0;
    }
    s.got |= kFloorBit;
    s.ours |= kFloorBit;
    s.give |= kFloorBit;
    LOG_INFO("[coop] One-time drop: enemy %d died here; its lot %d goes into the inventory", kRows[row].entity,
             kRows[row].floor);
    return 0;
}

// PTDE's naked hook kept the registers and called 0xDC9410 or returned past it (ret 8).
void hk_floor_drop(Regs& r) {
    if (!floor_drop_here(r.rsi)) jump_rva(r, kFloorDropAfter);
}

}  // namespace

bool install() {
    g_flags.clear();
    for (const Row& r : kRows) g_flags.push_back(r.flag);
    std::sort(g_flags.begin(), g_flags.end());
    g_flags.erase(std::unique(g_flags.begin(), g_flags.end()), g_flags.end());
    // call 0x3FC8E0
    static const uint8_t k[5] = {0xE8, 0x06, 0xD0, 0x0C, 0x00};
    static_assert(kFloorDropSite + 5 + 0x0CD006 == kFloorDrop, "the call's target");
    if (!mid_hook(kFloorDropSite, k, sizeof(k), &hk_floor_drop)) {
        LOG_ERROR("[coop] Enemy drop call at +%llX does not match this build (%s); missed one-time drops are not given",
                  static_cast<unsigned long long>(kFloorDropSite), last_error());
        return false;
    }
    g_installed = true;
    int gifts = 0;
    for (const Row& r : kRows) gifts += gift(r) ? 1 : 0;
    LOG_INFO("[coop] One-time drops: %d enemies and boss rewards, %d NPC gifts watched", kRowCount - gifts, gifts);
    return true;
}

bool watched(int flag) { return g_installed && std::binary_search(g_flags.begin(), g_flags.end(), flag); }

void flag_changed(int flag, bool on) {
    if (!on) {
        for (auto& [i, s] : g_rows) {
            const Row& r = kRows[i];
            if (r.flag != flag) continue;
            // A gift that may come again: its flag goes off right after the award. Still armed without our game's
            // award, the flag was on and off before our game saw it on (or while it was loading).
            const uint8_t missing = needs(r) & ~s.got;
            if (gift(r) && active() && s.armed_at > 0 && missing) {
                claim(&s, r, missing, now(), "its flag went off before our game saw it on; ");
            }
            forget(&s);
        }
        return;
    }
    if (!active() || !game::player_game_data()) return;
    const double t = now();
    for (int i = 0; i < kRowCount; ++i) {
        if (kRows[i].flag != flag) continue;
        State& s = in_this_world(g_rows[i]);
        if (s.armed_at > 0) continue;
        s.armed_at = t;
        s.touched = t;
        s.loads = g_loads;
        LOG_INFO("[coop] One-time drop: flag %d is on (%s): our game's own roll has %.0f s", flag,
                 what(kRows[i]).c_str(), kWait);
    }
}

bool allow_award(int lot, int event, int slot) {
    if (!g_installed || lot <= 0) return true;
    int row = -1, bit = -1;
    if (event == 970 || event == 911 || event == 890 || event == 910) {
        // A boss's rewards or an NPC's gift: the row of this slot of the event (each boss and each gift has its own;
        // the Humanity lots are shared).
        for (int i = 0; i < kRowCount && row < 0; ++i) {
            if (kRows[i].event != event || kRows[i].slot != slot) continue;
            for (int k = 0; k < 3; ++k) {
                if (kRows[i].lots[k] == lot) {
                    row = i;
                    bit = k;
                    break;
                }
            }
        }
    } else if (event > 0) {
        const int flag = event + slot;
        for (int i = 0; i < kRowCount && row < 0; ++i) {
            if (gift(kRows[i]) || kRows[i].flag != flag) continue;
            for (int k = 0; k < 3; ++k) {
                if (kRows[i].lots[k] == lot) {
                    row = i;
                    bit = k;
                    break;
                }
            }
        }
    }
    if (row < 0) return true;
    const uint8_t b = static_cast<uint8_t>(1u << bit);
    if (!active()) {
        // After the session: a drop the mod rolls is held back (while its flag is on); one the game pays is noted.
        const auto it = g_rows.find(row);
        if (it == g_rows.end()) return true;
        State& s = in_this_world(it->second);
        if (!game::flag(kRows[row].flag)) {
            forget(&s);  // a new playthrough's enemy
            return true;
        }
        if (s.ours & b) {
            LOG_INFO("[coop] One-time drop: our scripts award lot %d after it was given; skipped", lot);
            return false;
        }
        if (s.armed_at > 0) s.got |= b;
        return true;
    }
    State& s = in_this_world(g_rows[row]);
    if ((s.got & b) && !game::flag(kRows[row].flag)) forget(&s);  // a new playthrough's enemy
    s.touched = now();
    if ((s.got & b) && (s.ours & b)) {
        LOG_INFO("[coop] One-time drop: our scripts award lot %d after it was given; skipped", lot);
        return false;
    }
    s.got |= b;
    return true;
}

// The watched flags, read four times a second: a flag can come on without the flag setter that reports to
// flag_changed (rules.cpp hk_set_flag). A map event's own flag is set as the event ends, and the Stray Demon's
// defeat flag is one (11810900: IF dead, Handle Boss Defeat, END). On 2026-11-02 the demon died in Darksim's game
// while the others lay dead and spectated; in their games the flag came on that way, no drop was armed, and the
// Titanite Slab went to Darksim alone. A change seen here goes to flag_changed as the setter's would (a second call
// for the same change does nothing). A new baseline, with changes ignored for kSettle s, after a load, a session's
// start or end, another flag store (a guest's own world and the host's) and the host's state written in.
namespace {

constexpr double kPollEvery = 0.25;
constexpr double kSettle = 3.0;
std::vector<int8_t> g_poll;  // per g_flags: the last value read
bool g_poll_valid = false;
uintptr_t g_poll_store = 0;
double g_poll_at = 0, g_settle_until = 0;

void poll_flags(double t, bool act, bool loading) {
    if (!act || loading) {
        g_poll_valid = false;
        return;
    }
    if (t - g_poll_at < kPollEvery) return;
    g_poll_at = t;
    uintptr_t store = 0;
    const uintptr_t efm = game::event_flag_man();
    // The active store: Remastered +0x218 (PTDE +0x10C), the own world's +0x28 or a visited world's +0x120 (game.cpp).
    if (!efm || !read_ptr(efm + 0x218, &store)) return;
    if (!g_poll_valid || store != g_poll_store || g_poll.size() != g_flags.size()) {
        g_poll.resize(g_flags.size());
        for (size_t i = 0; i < g_flags.size(); ++i) g_poll[i] = game::flag(g_flags[i]) ? 1 : 0;
        g_poll_store = store;
        g_poll_valid = true;
        g_settle_until = t + kSettle;
        return;
    }
    for (size_t i = 0; i < g_flags.size(); ++i) {
        const int8_t v = game::flag(g_flags[i]) ? 1 : 0;
        if (v == g_poll[i]) continue;
        g_poll[i] = v;
        if (t < g_settle_until) continue;
        static int lines = 0;
        if (++lines <= 40) {
            LOG_INFO("[coop] One-time drop: flag %d turned %s (seen by the poll)", g_flags[i], v ? "on" : "off");
        }
        flag_changed(g_flags[i], v != 0);
    }
}

}  // namespace

void flags_rewritten() { g_poll_valid = false; }

std::vector<std::wstring> award_lot(int lot) {
    std::vector<std::wstring> names, full;
    State s;
    if (!roll(lot, &s.owed)) return names;
    std::vector<std::wstring> shown;
    for (const Owed& e : s.owed) {
        for (const Item& it : e.items) shown.push_back(item_name(it));
    }
    deliver(&s, &names, &full);
    if (!s.owed.empty()) LOG_INFO("[coop] Lot %d: %zu entr(ies) did not fit in the inventory and are lost", lot, s.owed.size());
    return shown;
}

void tick() {
    if (!g_installed) return;
    poll_flags(now(), active() && game::player_game_data() != 0, game::loading());
    if (!game::player_game_data()) {
        // No character. What was taken off the floor or chosen for us is still owed: kept for this character.
        settle_load(now());
        size_t dropped = 0;
        for (auto it = g_rows.begin(); it != g_rows.end();) {
            if (it->second.give || !it->second.owed.empty()) {
                it->second.armed_at = 0;
                ++it;
            } else {
                it = g_rows.erase(it);
                ++dropped;
            }
        }
        if (dropped) LOG_INFO("[coop] One-time drops: no character; %zu record(s) dropped", dropped);
        g_was_active = false;
        return;
    }
    const std::wstring me = party::local_name();
    if (!me.empty()) {
        if (!g_owner.empty() && me != g_owner && !g_rows.empty()) {
            LOG_INFO("[coop] One-time drops: another character; %zu record(s) dropped", g_rows.size());
            g_rows.clear();
        }
        g_owner = me;
    }
    const bool loading = game::loading();
    const bool load_started = loading && !g_was_loading;
    if (load_started) ++g_loads;
    g_was_loading = loading;
    const bool act = active();
    const double t = now();
    if (g_was_active && !act) settle_session_end(t, loading);
    if (!act && load_started) settle_load(t);  // also the warp the session's end asked for a frame earlier
    g_was_active = act;
    if (g_rows.empty()) return;
    const bool take = can_take();
    std::vector<std::wstring> found, missed, gifts, full;
    bool any_missed = false, any_gift = false;
    for (auto it = g_rows.begin(); it != g_rows.end();) {
        const Row& r = kRows[it->first];
        State& s = it->second;
        if (act && s.armed_at > 0) {
            const uint8_t missing = needs(r) & ~s.got;
            const double waited = t - s.armed_at;
            if (missing && (waited >= kWait || (waited >= kNotLoadedWait && r.entity && !chr_by_entity(r.entity)))) {
                claim(&s, r, missing, t, "");
            }
        }
        if ((s.give || !s.owed.empty()) && take && t >= s.retry_at) {
            for (int bit = 0; bit < 4; ++bit) {
                if (s.give & (1u << bit)) roll_lot(lot_of(r, bit), &s);
            }
            s.give = 0;
            std::vector<std::wstring> no_room;
            s.landed = 0;
            const bool is_gift = gift(r) && s.missed;
            deliver(&s, is_gift ? &gifts : s.missed ? &missed : &found, &no_room);
            if (s.missed && s.landed) (is_gift ? any_gift : any_missed) = true;
            if (s.owed.empty()) {
                s.told_full = false;
            } else {
                s.retry_at = t + kRetry;
                if (!s.told_full) full.insert(full.end(), no_room.begin(), no_room.end());
                s.told_full = true;
            }
            s.touched = t;
        }
        const bool waiting = s.give || !s.owed.empty() || (s.armed_at > 0 && (needs(r) & ~s.got));
        if (!s.ours && !waiting && t - s.touched > kForget) {
            it = g_rows.erase(it);
        } else {
            ++it;
        }
    }
    // The item-get window names what came; without it, the action box does.
    if (!found.empty()) text::show(L"Added to your inventory: " + join(found));
    if (!missed.empty()) {
        text::show(L"From a kill you missed: " + join(missed));
    } else if (any_missed) {
        text::show(L"From a kill you missed");
    }
    if (!gifts.empty()) {
        text::show(L"A gift you missed: " + join(gifts));
    } else if (any_gift) {
        text::show(L"A gift you missed");
    }
    if (!full.empty()) text::show(L"No room in your inventory for " + join(full) + L"; it comes once there is room");
}

}  // namespace coop::drops
