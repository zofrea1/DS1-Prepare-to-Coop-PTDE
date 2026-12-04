// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// Remastered (x64) port of src/coop/items.cpp. Each RVA carries its PTDE address; what Remastered forces is said where
// it happens: x64 calls instead of PTDE's register conventions, the inventory at PlayerGameData+0x280 with 64-bit array
// pointers, Remastered's goods-row flag bits, the eight-argument inventory add, and the menu ids five higher.
#include "items.h"

#include "game.h"
#include "hook.h"
#include "knell.h"
#include "log.h"
#include "text.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

namespace coop::items {

namespace {

constexpr uintptr_t kGoodsGetter = 0x52BC30;    // PTDE 0x00D1E3A0 (edi = goods id, push out {id, row}; ret 4): (out, id)
constexpr uintptr_t kCanUse = 0x2E05E0;         // PTDE 0x00EADCA0 cdecl(goods, chr, ?, chr type, weapon, ?) -> al
constexpr uintptr_t kPlayerVtable = 0x13251F0;  // PTDE 0x0118A5D4 PlayerIns
constexpr int kUseGoodsSlot = 130;              // PTDE 128: UseGoods(chr, goods id, ?) (PTDE thiscall, ret 8)
// The slot holds an Arxan jump stub (its body is split, 0x359DC7 on); the slot is swapped and the stub left alone.
constexpr uintptr_t kUseGoodsOrig = 0x359DB0;   // PTDE 0x00E50C70
// The inventory's own add: (inventory, category, id, count, 1, award 1, no quick-bar fill 0, auto-equip rule 1) -> slot,
// or -1 when full (PTDE 0x00C0B700 stdcall(inventory, category, id, count, award 1, no quick-bar fill 0)). Remastered
// adds the first byte (passed to the list insert; AddInventoryItem's own call 0x4D5C4D passes 1) and the last: with it
// 0 an item goes on the quick bar whatever its isAutoEquip, with 1 as PTDE's always did. The Lua AddInventoryItem
// (0x4AC6B0; PTDE 0xD664C0) wraps it with the "items obtained" box (0x4D55A0; PTDE 0xD4BFA0; the next frame PTDE's
// 0xD4BD80 put it in the dialog slots at MenuMan+0x9EC). Called by the mod, that box is queued and never drawn or
// dismissed, in the rest (2026-10-12/13 tests) as well as standing in the world with no menu open (2026-10-13 11:12:
// slot 0 requested for good); the action buttons (bonfires, doors, ladders) and every later dialog (Quit Game) waited
// behind it until the game was closed. A new character's first rest hands out every co-op item, so only new characters
// met it. The co-op items go straight into the inventory, and the game's own "item obtained" window below says so.
constexpr uintptr_t kInventoryAdd = 0x7479E0;
// That box is the Lua script's only. The game's own awards and its pickups put each item in with the inventory add too,
// and then queue it for the item-get window: 0x728C90 ((queue [0x1C891A8], category, id, count); PTDE 0xC22830 eax =
// the queue [0x137E174], stdcall(category, id, count), ret 0xC) takes a node from the queue's free list (+0x10, else the
// oldest shown one; PTDE +8), fills {next, category, id, count}, links it at +8 (PTDE +4) and plays the pickup sound
// (sound 300, type 2). The HUD draws up to ten of them. No dialog slot is involved, so nothing waits behind it.
constexpr uintptr_t kItemGetVar = 0x1C891A8;  // PTDE 0x0137E174
constexpr uintptr_t kItemGetPush = 0x728C90;  // PTDE 0x00C22830
constexpr uintptr_t kMenuManVar = 0x1C88D98;  // PTDE 0x013786D0
// The "none" handle pair (PlayerIns+0x16C/+0x170; PTDE 0x012E0C64/0x012E0C68 and +0xFC/+0x100): the event animation's
// start 0x32C130 writes +0x16C/+0x174 (PTDE 0xE69590: +0xFC/+0x104), and 0x32C3F0 / 0x32C4FC test +0x16C/+0x170 against
// the pair (PTDE 0xE67509: +0xFC/+0x100); world's motion table (map-world.md). +0x17C is the next slot (PTDE +0x10C).
constexpr uintptr_t kNoEventAnim[2] = {0x1A2BC90, 0x1A2BC94};
constexpr uintptr_t kChrEventAnim[2] = {0x16C, 0x170};  // PTDE 0xFC, 0x100
constexpr uintptr_t kChrHp = 0x3E8;                     // PTDE 0x2D4
// (0, category, id, count): erases whole inventory slots of the item, `count` of them (each through 0x746C40, after the
// quick-bar cleanup when the slot is on the quick bar); count <= 0 erases every slot of it. A slot is a whole stack:
// count 1 took all 99 of a stack of Homeward Bones (report after 1.5.0). Only the carried inventory
// (PlayerGameData+0x280) is searched, not the Bottomless Box. PTDE 0x00D6D670 stdcall(category, id, count); Remastered's
// first argument is unused.
constexpr uintptr_t kRemoveItem = 0x48CDC0;
// The game's own use of one item (0x749310's call at 0x749428; PTDE UseGoods's use-up 0xC0CEB0 at 0xC0CF7B):
// (inventory+0x120, slot, delta, &capped byte); adds delta to the slot's quantity (+8), capped at the item's maxNum, and
// returns the new quantity. The use erases the slot only when that comes back 0 or less. PTDE 0x00C09720: eax = slot,
// edi = inventory+0x108, stdcall(delta, &capped), ret 8. Remastered's entry is an Arxan jump stub, also in the running
// game (the unwrapped image), so it is called as the game calls it and never hooked. Its body's end, in the clear there
// from 0x74F276: the slot is [list+0x30] (key range, below [list+0x20]) or [list+0x38] + slot * 0x1C, its +8 gets
// delta, capped at 0x74F7A0's maximum (capped byte set), and the new quantity is returned.
constexpr uintptr_t kSlotAdd = 0x74F250;
constexpr uintptr_t kMagicGetter = 0x52D470;  // PTDE 0x00D1D800, as the goods getter: (out {id, row}, magic id)
constexpr uint32_t kMagicFlags = 0x2B;        // MagicParam: bit 0 enable_multi, bit 1 enable_multi_only
// An inventory slot's item replaced (the bonfire's refill turns an empty Estus Flask into the full one with it,
// 0x748300): (inventory, slot, &{id, row} from the goods getter, count, keep count). It also renames the slot in the
// equipped quick-item records (through 0x746840), which a plain write of the slot would leave on the old item.
// PTDE 0x00C0AAB0: eax = count, edi = slot, esi = the equipment data, stdcall(&row, keep count), ret 8, al = done.
constexpr uintptr_t kReplaceSlot = 0x748C90;
// The Estus Flask: goods 200 + 2 * level is the empty flask, the next id the full one with its charges as its count
// (EquipParamGoods replaceItemId swaps them; maxNum 20 at +0x36). Levels 0-7.
constexpr int32_t kEstusFirst = 200;
constexpr int32_t kEstusLast = 215;
constexpr int kCount = kLast - kFirst + 1;
constexpr int kRowSize = 0x5C;  // EQUIP_PARAM_GOODS_ST

// The carried inventory (PlayerGameData+0x280; PTDE +0x1B8) and its item list (+0x120; PTDE +0x108). Remastered's
// pointers are 64-bit, so everything past the count moved: the switch between the own and the visited world's key
// arrays (0x74A380 / 0x74A400; PTDE 0x51C520) and the list's insert (0x74EB00) read them.
constexpr uintptr_t kPgdInventory = 0x280;     // PTDE 0x1B8
constexpr uintptr_t kInvItems = 0x120;         // PTDE 0x108: the item list kSlotAdd takes
constexpr uintptr_t kInvCount = 0x130;         // PTDE 0x110: slots in the list
constexpr uintptr_t kInvOwnKeys = 0x138;       // PTDE 0x114: the own world's key array
constexpr uintptr_t kInvKeyCount = 0x140;      // PTDE 0x118: slots below it are the key range
constexpr uintptr_t kInvVisitKeys = 0x148;     // PTDE 0x11C: the visited world's key array
constexpr uintptr_t kInvKeys = 0x150;          // PTDE 0x120: the key array in use (one of the two)
constexpr uintptr_t kInvNormal = 0x158;        // PTDE 0x124: the other items
constexpr uintptr_t kInvOwnCounter = 0x164;    // PTDE 0x12C: keys held, own world
constexpr uintptr_t kInvVisitCounter = 0x168;  // PTDE 0x130: keys held, visited world
constexpr uintptr_t kInvKeyCounter = 0x170;    // PTDE 0x134: -> the counter in use
constexpr uintptr_t kInvLast = 0x180;          // PTDE 0x13C: last slot used
constexpr uintptr_t kInvSlotInUse = 0x1DC;     // PTDE 0x180: the slot being used (-1 none)
constexpr uintptr_t kSlotSize = 0x1C;          // {category, id, count, +0xC handle, +0x10 in use}, as PTDE
// The item menu's use flag (PTDE MenuMan+0x1A8, menu id 0x5E): Remastered's menu ids are five higher from id 3 on
// (MenuMan+0x30 + 4 * id), so this is id 0x63, MenuMan+0x1BC, which Remastered's use-up clears with 0x71ABF0(0x63, 0).
constexpr uintptr_t kMenuUse = 0x1BC;
constexpr uintptr_t kChrItemMenu = 0x81C;      // PTDE PlayerIns+0x634

uint8_t g_rows[kCount][kRowSize];
bool g_rows_ready = false;
void* g_goods_orig = nullptr;
void* g_can_use_orig = nullptr;
uintptr_t g_use_orig = 0;
int (*g_can_use_fn)(int32_t) = nullptr;
bool (*g_use_fn)(int32_t) = nullptr;
const wchar_t* (*g_dialog_fn)() = nullptr;

// Remastered Seamless Co-op's item rows, field for field, in Remastered's own param layout (enable_pvp at 0x44 bit 5
// moves the later flags up a bit: isEquip 0x44 bit 7, isOnlyOne 0x45 bit 3, disableMultiDropShare 0x46 bit 4; PTDE's
// build translated them to 0x44 bit 6, 0x45 bit 2, 0x46 bit 3). enable_* and the covenant bits stay 0: the game's
// item check is answered for these ids by the co-op rules instead (see hk_can_use).
struct Def {
    int32_t ref_id;
    int32_t sfx;
    uint16_t icon;
    const wchar_t* name;
    const wchar_t* info;
    const wchar_t* caption;
};

const Def kDefs[kCount] = {
    {-100, 40, 2008, L"Blessed Eye Orb", L"Create a co-operative session",
     L"A small, pale eye orb, warm in the hand.\n\nUse it to create a co-operative session. Players\n"
     L"who share your password may then join your world at any\ntime, wherever you are."},
    {-99, 80, 2010, L"Crystal Eye Orb", L"Join a co-operative session",
     L"A small blue eye orb of clouded crystal that hums faintly.\n\nUse it to join the world of a player who "
     L"shares your\npassword. You travel in your own body and keep all\nthat you gain."},
    {-98, 81, 2002, L"Chaos Eye Orb", L"Invade a co-operative session",
     L"A small eye orb, red with heat and spite.\n\nUse it to invade, as an evil spirit, a\n"
     L"co-operative session that welcomes invaders.\n\nA host who uses it leads the whole party into\n"
     L"another world, and returns with them after."},
    {-97, 0, 2132, L"Abyssal Eye Orb", L"Leave or disband a co-operative session",
     L"A small black eye orb whose gaze never wavers.\n\nA guest or an invader uses it to return home. A host\n"
     L"uses it to disband the session, but not before an\ninvader has been in the world for three minutes."},
    {-96, 0, 2007, L"Ominous Tome", L"Change the world rules",
     L"Loose pages of faded writing that describe a rite to\nlay bare one's true nature before one's allies.\n\n"
     L"The host changes the rules of the world with each use."},
    {-95, 0, 2129, L"Dried Fingers", L"Taunt invaders into joining",
     L"Withered fingers.\n\nThe host uses them to taunt invaders into joining,\nand again to stop.\n\n"
     L"Invaders find the world more often, and may come\nagain at once after an invasion, until the world\n"
     L"is closed or the taunt is stopped."},
    {-94, 0, 2037, L"Cursed Pendant", L"Cause disasters in one's own world",
     L"An old pendant, scratched and dull. Some say it was\ntaken from the tomb of the Gravelord.\n\n"
     L"Use it in one's own world to bring disaster upon it,\nalone or as host, and again to lift the curse.\n\n"
     L"In a cursed world the dark spirits come for the\nhollow as well as for the living."},
    {0, 0, 2033, L"Crimson Blossom", L"Accrues curse",
     L"A blood-red flower rooted in the Darksign, feeding\non its bearer.\n\nOne blooms with each death and saps "
     L"the bearer's\nmaximum HP. They wither when anyone rests at a\nbonfire, or when the whole party has fallen."},
    // Retired (1.8.0): no longer given or usable, and taken out of the carried inventory (retired_tick). The row stays so
    // that one kept in the Bottomless Box or an old save is still an item the game knows.
    {-93, 0, 2067, L"Parchment of Deliverance", L"No longer used",
     L"A parchment that once called back certain allies of\nthe world who had fallen.\n\nIts words have faded. It "
     L"crumbles to dust once\ncarried."},
    // Prepare to Co-op's own (1.5.0): the Blessed Eye Orb's animation and effect (sfx 40); icon 2159, a cell of the atlas
    // Icon21 that the game leaves empty, painted at run time (knell.cpp). Remastered's atlas holds a "C1" placeholder
    // there (unnamed goods 130-141), which the art replaces whole (D22).
    {-92, 40, 2159, L"Death Knell", L"Summon yourself to a co-operator",
     L"The Death Knell tolls for those who have gone\nhollow. The faint ringing of this bell brings comfort\n"
     L"and closeness to those we most yearn for. The bell\nlongs to answer your wish, but not without a price.\n\n"
     L"Use in a co-operative session to summon yourself\nto one's position, or to the summon sign they left.\n"
     L"But did it have to be this way?\n\n"
     L"Yet its toll carries far, and not every ear that\nhears it belongs to a friend."},
    // 1.5.0: the Crimson Blossom's icon, a key item as it is.
    {0, 0, 2033, L"Bloody Mary", L"Strengthens the world's enemies",
     L"A blood-red flower that drinks from every death in the\nworld it grows in.\n\nOne blooms for everyone in the "
     L"session with each\ndeath, and the world's enemies grow hardier. They\nwither when anyone rests at a bonfire, "
     L"or when the\nwhole party has fallen."},
    // 1.5.0: the summon signs the Death Knell goes to (session.cpp), in place of the White Sign Soapstone, which stays
    // the game's own. The soapstone's effect (sfx 80) and its animation (6, as these items'); icon 2160, the next empty
    // cell of Icon21 after the Death Knell's: the soapstone's own icon in the Death Knell's cord and feathers
    // (tools/paint_vigil_soapstone.py), painted in at run time as the bell is (knell.cpp).
    {-91, 80, 2160, L"Vigil Soapstone", L"Leave a sign for the Death Knell",
     L"Pale soapstone bound in the Death Knell's cord and\nhung with feathers of the bell's tail.\n\n"
     L"Use in a co-operative session to leave a sign\nwhere you stand. An ally who rings the Death Knell\n"
     L"may come to it, for less than to your side. One\nsign is kept; a new one replaces the last.\n\n"
     L"Those who keep vigil are found by the bell, but a\nsign cannot choose who answers it."},
};

void put32(uint8_t* r, int off, int32_t v) { std::memcpy(r + off, &v, 4); }
void put16(uint8_t* r, int off, int16_t v) { std::memcpy(r + off, &v, 2); }

void build_rows() {
    for (int i = 0; i < kCount; ++i) {
        uint8_t* r = g_rows[i];
        const Def& d = kDefs[i];
        std::memset(r, 0, kRowSize);
        put32(r, 0x00, d.ref_id);   // refId
        put32(r, 0x04, d.sfx);      // sfxVariationId
        put32(r, 0x18, -1);         // replaceItemId
        put32(r, 0x20, -1);         // qwcId
        put32(r, 0x28, -1);         // magicId
        put16(r, 0x2C, static_cast<int16_t>(d.icon));
        put16(r, 0x2E, -1);         // modelId
        put16(r, 0x30, -1);         // shopLv
        put16(r, 0x32, -1);         // compTrophySedId
        put16(r, 0x34, -1);         // trophySeqId
        put16(r, 0x36, 1);          // maxNum
        r[0x39] = 50;               // overDexterity
        r[0x46] = 0x10;             // disableMultiDropShare (PTDE 0x08)
        if (kFirst + i == kBlossom || kFirst + i == kBloody) {
            put16(r, 0x36, 5);      // up to five, one per death
            r[0x3A] = 1;            // goodsType: key item (the game never lets it be used)
            continue;
        }
        r[0x3B] = 2;                // refCategory
        r[0x3E] = 6;                // goodsUseAnim: the eye orb animation
        r[0x44] = 0x80;             // isEquip (PTDE 0x40)
        r[0x45] = 0x08;             // isOnlyOne (PTDE 0x04)
        if (kFirst + i == kParchment) {
            r[0x3F] = 1;            // opmeMenuType: yes/no dialog first
            put32(r, 0x24, static_cast<int32_t>(kParchmentDialog));
        }
    }
    g_rows_ready = true;
    LOG_INFO("[coop] Co-op item rows ready");
}

void* our_row(int32_t id) {
    if (id < kFirst || id > kLast) return nullptr;
    if (!g_rows_ready) build_rows();
    return g_rows[id - kFirst];
}

// The getter's out struct: {id, pad, row} (PTDE {id, row}).
struct GoodsRow {
    int32_t id;
    uint32_t pad;
    uintptr_t row;
};

using GoodsGetterFn = void (*)(GoodsRow* out, int32_t id);

// D64: the game runs offline (cutoff.cpp), and its item check (kCanUse) refuses a goods row with disable_offline
// (+0x44 bit 6) while offline (the online flag 0x2CB0E0, called at 0x2E061F): the soapstones, the orbs, the Eye of
// Death. PTDE's game is online. For an item Prepare to Co-op gives a use (the co-op rules' answer 3), the check reads
// a copy of the row without that bit, so every other rule of the row stands; no other reader sees the copy.
constexpr size_t kGoodsRowSize = 0x5C;     // EquipParamGoods' row
constexpr uint8_t kDisableOffline = 0x40;  // +0x44 bit 6
thread_local int32_t t_offline_ok = 0;     // the goods whose check runs without the bit, on this thread
thread_local uint8_t t_offline_row[kGoodsRowSize];
// Answer 4: answer 3's copy also with enable_multi (+0x44 bit 4) set, so the check's multiplayer test (0x2E0830 /
// 0x2E0845: an item without it is held while the session or the summon counts hold another player) passes and every
// other rule of the row stands: its covenant, the forms that may use it, the play region and floor. As PTDE's answer
// 4 (items.cpp, multi_row).
constexpr uint8_t kEnableMulti = 0x10;     // +0x44 bit 4
thread_local bool t_multi_ok = false;      // t_offline_ok's check also runs with enable_multi set
// The check's other rule for the signs, the orbs and the Eye of Death (100-102, 109, 111, 113, 114; PTDE's list
// 0x4684D0 adds 103, whose own test follows in both), the same in both games (PTDE 0xEADCA0): for the player, the
// local player must stand in a play region (0x371510: [WorldChrMan+0x68]+0x354 below 1000000; PTDE 0xE3D540, +0x284)
// and the character's floor must let multiplayer items be used (chr+0x2A8 bit 5, which 0x32FD30 sets each frame from
// the floor's collision, stored at 0x31FD1D; PTDE +0x200 bit 5). The play region is the floor collision's
// PlayRegionID (MSB type data +0x38): every collision of Firelink Shrine has -1 or -2 (m10_02_00_00.msb), so there the
// game refuses these seven in both editions, and not the Orange Guidance Soapstone (xplay21e, 2026-12-03: all its
// refusals were in Firelink). Nothing here depends on the connection. The menu's "Use Item" (0x6AF190: this check,
// the slot not in use, the menu's use flag 0x63, the character's state 0x6AFE80) has no other online test.
// A refusal of an answer-3 item is logged with the two (log_refused).
constexpr uintptr_t kChrMultiFlags = 0x2A8;  // PTDE 0x200
constexpr uint8_t kChrMultiOk = 0x20;        // bit 5

// PTDE: a naked hook on edi.
void hk_goods_row(GoodsRow* out, int32_t id) {
    if (id >= kFirst && id <= kLast) {
        if (void* row = our_row(id)) {
            out->id = id;
            out->row = reinterpret_cast<uintptr_t>(row);
            return;
        }
    }
    reinterpret_cast<GoodsGetterFn>(g_goods_orig)(out, id);
    if (t_offline_ok && id == t_offline_ok && out->row && out->id == id) {
        std::memcpy(t_offline_row, reinterpret_cast<const void*>(out->row), kGoodsRowSize);
        t_offline_row[0x44] = static_cast<uint8_t>(t_offline_row[0x44] & ~kDisableOffline);
        if (t_multi_ok) t_offline_row[0x44] = static_cast<uint8_t>(t_offline_row[0x44] | kEnableMulti);
        out->row = reinterpret_cast<uintptr_t>(t_offline_row);
    }
}

const wchar_t* item_text(uint32_t id, text::Fmg kind) {
    if (id < static_cast<uint32_t>(kFirst) || id > static_cast<uint32_t>(kLast)) return nullptr;
    const Def& d = kDefs[id - kFirst];
    switch (kind) {
        case text::Fmg::GoodsName: return d.name;
        case text::Fmg::GoodsInfo: return d.info;
        case text::Fmg::GoodsCaption: return d.caption;
        default: return nullptr;
    }
}

const wchar_t* dialog_text(uint32_t id) {
    if (const wchar_t* t = knell::text(id)) return t;
    return (id == kParchmentDialog && g_dialog_fn) ? g_dialog_fn() : nullptr;
}

// ---------------------------------------------------------------- can it be used?
// The game asks this before an item can be selected and used (quick slot, menu). Remastered Seamless Co-op
// answers it for its own items and a few vanilla ones by the session state; the rest is the game's rule.
// Remastered passes the character and the third argument as object pointers (PTDE 32-bit values).
using CanUseFn = char (*)(int32_t, uintptr_t, uintptr_t, int, int, char);

// An answer-3 item the game's rule holds unusable for our character: once per item and play region, and once when it
// is usable again. The check runs every frame for the quick bar's item and for each item the menu shows, not only for a
// use, and before each of xplay21f's four uses the game held the item unusable for 0.5 s (most likely as its menu
// opened: "refuses it here" came 1.4 s before that use went through), so a state is logged only once it has held for
// kRefusedHold: Firelink Shrine's, not such a moment.
constexpr ULONGLONG kRefusedHold = 1500;  // ms
void log_refused(int32_t goods, uintptr_t chr, bool ok) {
    struct Seen {
        int32_t goods;
        int region;
        bool ok;
        bool told;        // this unusable spell is in the log
        ULONGLONG since;  // when it began
    };
    static Seen seen[16] = {};
    static int lines = 0;
    const int region = game::play_region();
    Seen* s = nullptr;
    for (Seen& e : seen) {
        if (e.goods == goods) s = &e;
    }
    if (!s) {
        if (ok) return;  // never unusable: nothing to say
        for (Seen& e : seen) {
            if (e.goods == 0) {
                s = &e;
                break;
            }
        }
        if (!s) return;
        *s = Seen{goods, -3, true, false, 0};
    }
    const ULONGLONG t = GetTickCount64();
    if (ok) {
        if (s->ok) return;
        s->ok = true;
        if (!s->told) return;  // a moment's state, never logged
        s->told = false;
        if (++lines <= 60) LOG_INFO("[coop] Item %d: usable again by the game's own rule (play region %d)", goods, region);
        return;
    }
    if (s->ok || s->region != region) {
        s->ok = false;
        s->region = region;
        s->told = false;
        s->since = t;
    }
    if (s->told || t - s->since < kRefusedHold) return;
    s->told = true;
    if (++lines > 60) return;
    uint8_t flags = 0;
    read8(chr + kChrMultiFlags, &flags);
    const bool floor_ok = (flags & kChrMultiOk) != 0;
    const char* other = region >= 0 && floor_ok ? "; another of the game's tests holds it" : "";
    LOG_INFO("[coop] Item %d: not usable here by the game's own rule, for %.1f s now (play region %d%s; the floor %s "
             "multiplayer items%s)",
             goods, (t - s->since) / 1000.0, region,
             region < 0 ? ": none, as in all of Firelink Shrine, which refuses it in both editions" : "",
             floor_ok ? "allows" : "refuses", other);
}

char hk_can_use(int32_t goods, uintptr_t chr, uintptr_t p3, int type, int weapon, char flag) {
    const auto orig = reinterpret_cast<CanUseFn>(g_can_use_orig);
    const uintptr_t me = game::player();
    if (g_can_use_fn && (chr == 0 || chr == me)) {
        const int decision = g_can_use_fn(goods);
        if (decision == 0 || decision == 1) return static_cast<char>(decision);
        if (decision == 2) return orig(goods, chr, p3, type, weapon, flag);
        if (decision == 3 || decision == 4) {
            t_offline_ok = goods;
            t_multi_ok = decision == 4;
            const char ok = orig(goods, chr, p3, type, weapon, flag);
            t_offline_ok = 0;
            t_multi_ok = false;
            if (chr) log_refused(goods, chr, ok != 0);
            return ok;
        }
    }
    if (goods >= kFirst && goods <= kLast) return 0;  // never through the game's rule (refId -100..)
    return orig(goods, chr, p3, type, weapon, flag);
}

// ---------------------------------------------------------------- use
// The game's UseGoods (vtable slot 130, 0x359DB0; PTDE 0xE50C70) ends an item's use in its use-up (0x74A270, called at
// 0x359F0B; PTDE 0xC0CEB0): the inventory slot in use ([inventory +0x1DC]; PTDE [equipment data +0x180]) goes back to
// -1 and the menu's use flag (menu id 0x63, MenuMan+0x1BC; PTDE MenuMan+0x1A8) to 0; UseGoods then sets PlayerIns+0x81C
// (the item menu's state; PTDE +0x634) to 0. An item this mod uses in its place (the co-op items, the Homeward Bone in a
// session) skips that use-up, which would also take the item, so the use is ended here the same way. Used from the
// inventory, the slot stayed in use: every later press of the use button used that item again instead of the quick
// bar's (user report 2026-11-23: the Cursed Pendant, used from the menu, played again after each press of use with the
// Estus Flask on the bar, and its curse went on and off).
void end_use(uintptr_t chr, int32_t goods) {
    const uintptr_t pgd = game::player_game_data();
    if (!pgd) return;
    auto* in_use = ptr<int32_t>(pgd + kPgdInventory + kInvSlotInUse);
    uintptr_t menu = 0;
    read_ptr(va(kMenuManVar), &menu);
    int32_t* menu_use = menu ? ptr<int32_t>(menu + kMenuUse) : nullptr;
    if (*in_use != -1 || (menu_use && *menu_use != 0)) {
        LOG_INFO("[coop] Item %d's use ended as the game's own use ends it (slot in use %d, menu use %d)", goods, *in_use,
                 menu_use ? *menu_use : -1);
    }
    *in_use = -1;
    if (menu_use) *menu_use = 0;
    *ptr<int32_t>(chr + kChrItemMenu) = 0;
}

// Remastered: (chr, goods, p2); PTDE thiscall(goods, p2). The second argument is kept whole (a register on x64).
char hk_use_goods(uintptr_t chr, int32_t goods, uint64_t p2) {
    const uintptr_t me = game::player();
    const bool ours = goods >= kFirst && goods <= kLast;
    if (me && chr == me) {
        if (ours) LOG_INFO("[coop] Used co-op item %d", goods);
        const bool handled = g_use_fn ? g_use_fn(goods) : false;
        if (handled || ours) {
            end_use(chr, goods);
            return 1;
        }
    } else if (ours) {
        return 1;
    }
    using Fn = char (*)(uintptr_t, int32_t, uint64_t);
    return reinterpret_cast<Fn>(g_use_orig)(chr, goods, p2);
}

uintptr_t inventory() {
    const uintptr_t pgd = game::player_game_data();
    return pgd ? pgd + kPgdInventory : 0;
}

// The list's layout as count() and the others read it: slots, key range, last used, the two arrays.
struct List {
    uint32_t n = 0, keys = 0, last = 0;
    uintptr_t a = 0, b = 0;  // key array in use, other items
};

bool read_list(uintptr_t inv, List* l) {
    return read32(inv + kInvCount, &l->n) && read32(inv + kInvKeyCount, &l->keys) && read32(inv + kInvLast, &l->last) &&
           read_ptr(inv + kInvKeys, &l->a) && read_ptr(inv + kInvNormal, &l->b);
}

}  // namespace

bool install() {
    // mov [rsp+8],rbx ; push rdi ; sub rsp,20h ; mov ebx,edx ; mov rdi,rcx
    static const uint8_t kGetter[15] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83,
                                        0xEC, 0x20, 0x8B, 0xDA, 0x48, 0x8B, 0xF9};
    g_goods_orig = detour(kGoodsGetter, kGetter, sizeof(kGetter), reinterpret_cast<void*>(&hk_goods_row));
    if (!g_goods_orig) {
        LOG_ERROR("[coop] Goods param getter does not match this build (%s); co-op items unavailable", last_error());
        return false;
    }
    // mov [rsp+20h],r9d ; mov [rsp+18h],r8 ; push rbp ; push rbx ; push rdi ; push r13
    static const uint8_t kCheck[15] = {0x44, 0x89, 0x4C, 0x24, 0x20, 0x4C, 0x89, 0x44,
                                       0x24, 0x18, 0x55, 0x53, 0x57, 0x41, 0x55};
    g_can_use_orig = detour(kCanUse, kCheck, sizeof(kCheck), reinterpret_cast<void*>(&hk_can_use));
    if (!g_can_use_orig) {
        LOG_ERROR("[coop] Item use check does not match this build (%s); co-op items unavailable", last_error());
        return false;
    }
    if (!swap_pointer(kPlayerVtable + kUseGoodsSlot * 8, kUseGoodsOrig, reinterpret_cast<const void*>(&hk_use_goods),
                      &g_use_orig)) {
        LOG_ERROR("[coop] PlayerIns::UseGoods slot does not match this build (%s); co-op items unavailable", last_error());
        return false;
    }
    text::set_item_text(&item_text);
    text::set_dialog_text(&dialog_text);
    return true;
}

int count(int32_t goods_id) {
    const uintptr_t inv = inventory();
    List l;
    if (!inv || !read_list(inv, &l)) return 0;
    const uint32_t end = (l.last + 1 < l.n) ? l.last + 1 : l.n;
    for (uint32_t i = 0; i < end && i < 4096; ++i) {
        const uintptr_t e = (i < l.keys ? l.a : l.b) + i * kSlotSize;
        uint32_t cat = 0, id = 0, num = 0;
        if (!read32(e, &cat) || !read32(e + 4, &id) || !read32(e + 8, &num)) return 0;
        if (cat == kGoodsCategory && static_cast<int32_t>(id) == goods_id) return static_cast<int>(num);
    }
    return 0;
}

namespace {

// The Estus Flask's slot in the inventory (-1 none), with its item id and count.
int estus_slot(int32_t* id_out, int* count_out) {
    const uintptr_t inv = inventory();
    List l;
    if (!inv || !read_list(inv, &l)) return -1;
    const uint32_t end = (l.last + 1 < l.n) ? l.last + 1 : l.n;
    for (uint32_t i = 0; i < end && i < 4096; ++i) {
        const uintptr_t e = (i < l.keys ? l.a : l.b) + i * kSlotSize;
        uint32_t cat = 0, id = 0, num = 0;
        if (!read32(e, &cat) || !read32(e + 4, &id) || !read32(e + 8, &num)) return -1;
        const int32_t goods = static_cast<int32_t>(id);
        if (cat == kGoodsCategory && goods >= kEstusFirst && goods <= kEstusLast) {
            *id_out = goods;
            *count_out = static_cast<int>(num);
            return static_cast<int>(i);
        }
    }
    return -1;
}

// The goods row (EquipParamGoods) of an item through the game's getter, as the refill takes it: {id, row}.
bool goods_row(int32_t goods_id, GoodsRow* found) {
    found->id = -1;
    found->pad = 0;
    found->row = 0;
    __try {
        reinterpret_cast<GoodsGetterFn>(va(kGoodsGetter))(found, goods_id);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return found->row != 0 && found->id == goods_id;
}

bool replace_slot(int slot, GoodsRow* row, int count) {
    const uintptr_t inv = inventory();
    if (!inv || slot < 0) return false;
    bool done = false;
    using Fn = bool (*)(uintptr_t, int, GoodsRow*, int, char);
    __try {
        done = reinterpret_cast<Fn>(va(kReplaceSlot))(inv, slot, row, count, 0);  // 0: the count is set too
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return done;
}

}  // namespace

int estus_charges() {
    int32_t id = -1;
    int count = 0;
    if (estus_slot(&id, &count) < 0) return -1;
    return (id - kEstusFirst) % 2 == 1 ? count : 0;
}

bool set_estus_charges(int charges) {
    int32_t id = -1;
    int count = 0;
    const int slot = estus_slot(&id, &count);
    if (slot < 0 || charges <= 0) return false;
    const int32_t full = kEstusFirst + (id - kEstusFirst) / 2 * 2 + 1;
    GoodsRow row{};
    if (!goods_row(full, &row)) return false;
    int16_t max_num = 0;
    std::memcpy(&max_num, reinterpret_cast<const void*>(row.row + 0x36), 2);
    if (max_num > 0 && charges > max_num) charges = max_num;
    return replace_slot(slot, &row, charges) && estus_charges() == charges;
}

// +0x10 is the slot's "in use" byte (see mark_key_item_removable): every key held in the co-op save has it.
std::vector<int32_t> key_items() {
    std::vector<int32_t> out;
    const uintptr_t inv = inventory();
    if (!inv) return out;
    uint32_t keys = 0;
    uintptr_t a = 0;
    if (!read32(inv + kInvKeyCount, &keys) || !read_ptr(inv + kInvKeys, &a) || a < 0x10000) return out;
    for (uint32_t i = 0; i < keys && i < 256; ++i) {
        const uintptr_t e = a + i * kSlotSize;
        uint32_t cat = 0, id = 0;
        uint8_t used = 0;
        if (!read32(e, &cat) || !read32(e + 4, &id) || !read8(e + 0x10, &used)) break;
        if (used == 1 && cat == kGoodsCategory) out.push_back(static_cast<int32_t>(id));
    }
    return out;
}

// The inventory's key-range header and own-world array, for the log (the arrays: see keep_key_for_home).
std::string key_layout() {
    const uintptr_t inv = inventory();
    if (!inv) return "no player data";
    uint32_t n = 0, keys = 0, own_count = 0, visit_count = 0, last = 0, in_use = 0;
    uintptr_t own = 0, visit = 0, active = 0, normal = 0, counter = 0;
    read32(inv + kInvCount, &n);
    read_ptr(inv + kInvOwnKeys, &own);
    read32(inv + kInvKeyCount, &keys);
    read_ptr(inv + kInvVisitKeys, &visit);
    read_ptr(inv + kInvKeys, &active);
    read_ptr(inv + kInvNormal, &normal);
    read32(inv + kInvOwnCounter, &own_count);
    read32(inv + kInvVisitCounter, &visit_count);
    read_ptr(inv + kInvKeyCounter, &counter);
    read32(inv + kInvLast, &last);
    if (counter >= 0x10000) read32(counter, &in_use);
    char out[480];
    int used = std::snprintf(out, sizeof(out),
                             "n %u own %llX keys %u visit %llX array %llX normal %llX counters %u/%u in use %llX (%u) "
                             "last %u; own array:",
                             n, static_cast<unsigned long long>(own), keys, static_cast<unsigned long long>(visit),
                             static_cast<unsigned long long>(active), static_cast<unsigned long long>(normal), own_count,
                             visit_count, static_cast<unsigned long long>(counter), in_use, last);
    for (uint32_t i = 0; own >= 0x10000 && i < keys && i < 8 && used > 0 && used < static_cast<int>(sizeof(out)) - 16;
         ++i) {
        uint32_t cat = 0, id = 0;
        uint8_t held = 0;
        if (!read32(own + i * kSlotSize, &cat) || !read32(own + i * kSlotSize + 4, &id) ||
            !read8(own + i * kSlotSize + 0x10, &held)) {
            break;
        }
        if (held) used += std::snprintf(out + used, sizeof(out) - used, " %d", static_cast<int32_t>(id));
    }
    return out;
}

std::vector<int32_t> own_key_items() {
    std::vector<int32_t> out;
    const uintptr_t inv = inventory();
    if (!inv) return out;
    uint32_t keys = 0;
    uintptr_t own = 0;
    if (!read32(inv + kInvKeyCount, &keys) || !read_ptr(inv + kInvOwnKeys, &own) || own < 0x10000) return out;
    for (uint32_t i = 0; i < keys && i < 256; ++i) {
        const uintptr_t e = own + i * kSlotSize;
        uint32_t cat = 0, id = 0;
        uint8_t used = 0;
        if (!read32(e, &cat) || !read32(e + 4, &id) || !read8(e + 0x10, &used)) break;
        if (used == 1 && cat == kGoodsCategory) out.push_back(static_cast<int32_t>(id));
    }
    return out;
}

// EquipParamGoods rows with goodsType 1 (key item) in PTDE: 384 Peculiar Doll, 800-813 Embers, 2001-2021 keys
// (2022 unused), 2100 Master Key, 2500-2503 Lord Souls and shards, 2510 Lordvessel, 2600-2602 smithboxes and the
// Repairbox, 2607 Rite of Kindling, 2608 Bottomless Box; 2200, 2504, 2520, 2603-2606 and 2609 are unused rows.
bool travel_key(int32_t goods_id) {
    return goods_id == 384 || (goods_id >= 2001 && goods_id <= 2021) || goods_id == 2100 ||
           (goods_id >= 2600 && goods_id <= 2602) || goods_id == 2607 || goods_id == 2608;
}

namespace {

// The goods in a key array's held slots (+0x10 in use) that have this id.
bool key_array_holds(uintptr_t array, uint32_t keys, int32_t goods_id) {
    for (uint32_t i = 0; array >= 0x10000 && i < keys && i < 256; ++i) {
        uint32_t cat = 0, id = 0;
        uint8_t held = 0;
        const uintptr_t e = array + i * kSlotSize;
        if (!read32(e, &cat) || !read32(e + 4, &id) || !read8(e + 0x10, &held)) return false;
        if (held && cat == kGoodsCategory && static_cast<int32_t>(id) == goods_id) return true;
    }
    return false;
}

}  // namespace

// MoveMapStep's constructor (0x24E600; PTDE 0xEFC470) switches the key array with the world: at home the inventory
// reads its own array (+0x150 = +0x138, the counter at +0x170 = &+0x164; 0x74A400) and in someone else's world
// 0x74A380 (PTDE 0x51C520) points it at a second array (+0x148, counter +0x168) and clears that, so keys gained there
// are not in the own array when the trip home switches back. The key is added once more with the own array switched in
// for the moment, so the game's own switch brings it home, also after a crash or a quit there.
bool keys_are_visit() {
    const uintptr_t inv = inventory();
    if (!inv) return false;
    uintptr_t own = 0, visit = 0, active = 0;
    if (!read_ptr(inv + kInvOwnKeys, &own) || !read_ptr(inv + kInvVisitKeys, &visit) || !read_ptr(inv + kInvKeys, &active)) {
        return false;
    }
    return active >= 0x10000 && active == visit && active != own;
}

bool keep_key_for_home(int32_t goods_id) {
    const uintptr_t inv = inventory();
    if (!inv) return false;
    uint32_t keys = 0;
    uintptr_t own = 0, active = 0, counter = 0;
    if (!read_ptr(inv + kInvOwnKeys, &own) || !read32(inv + kInvKeyCount, &keys) || !read_ptr(inv + kInvKeys, &active) ||
        !read_ptr(inv + kInvKeyCounter, &counter) || own < 0x10000 || active < 0x10000) {
        return false;
    }
    if (active == own) return false;  // home
    if (key_array_holds(own, keys, goods_id)) return true;
    *ptr<uintptr_t>(inv + kInvKeys) = own;
    *ptr<uintptr_t>(inv + kInvKeyCounter) = inv + kInvOwnCounter;
    give(goods_id, 1);
    *ptr<uintptr_t>(inv + kInvKeys) = active;
    *ptr<uintptr_t>(inv + kInvKeyCounter) = counter;
    return key_array_holds(own, keys, goods_id);
}

bool give(int32_t goods_id, int n) {
    if (!game::in_game() || n <= 0) return false;
    const uintptr_t inv = inventory();
    if (!inv) return false;
    int slot = -1;
    __try {
        using Fn = int (*)(uintptr_t, uint32_t, int32_t, int32_t, char, char, char, char);
        slot = reinterpret_cast<Fn>(va(kInventoryAdd))(inv, kGoodsCategory, goods_id, n, 1, 1, 0, 1);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LOG_ERROR("[coop] Giving item %d failed", goods_id);
        return false;
    }
    if (slot == -1) LOG_INFO("[coop] Item %d did not fit in the inventory", goods_id);
    return slot != -1;
}

namespace {

struct Shown {
    uint32_t category;
    int32_t id;
    int count;
};
std::vector<Shown> g_announce;  // shown in the item-get window once the player is back in control
ULONGLONG g_free_since = 0;

// Standing in the world: alive, no event animation (a bonfire's sit, rest and stand-up hold one), no menu, no
// dialog requested or open. Remastered's menu ids are five higher (MenuMan+0x14): the dialog request +0x74 (menu id
// 0x11; PTDE +0x60), the open menus {0x54 talk window, 0x60, 0x8C, 0x98, 0x94, 0x64, 0xC0} (PTDE {0x40, 0x4C, 0x78,
// 0x84, 0x80, 0x50, 0xAC}; matched bit by bit in the menu state 0x71AC10 / PTDE 0xC2ABE0). The dialog: [MenuMan+0xA38]
// (PTDE +0x9E8), its kind at +0x10 (PTDE +0xC).
bool in_control() {
    if (!game::in_game()) return false;
    const uintptr_t me = game::player();
    uint32_t hp = 0, h0 = 0, h1 = 0, n0 = 0, n1 = 0;
    if (!read32(me + kChrHp, &hp) || static_cast<int>(hp) <= 0) return false;
    if (!read32(me + kChrEventAnim[0], &h0) || !read32(me + kChrEventAnim[1], &h1) || !read32(va(kNoEventAnim[0]), &n0) ||
        !read32(va(kNoEventAnim[1]), &n1) || h0 != n0 || h1 != n1) {
        return false;
    }
    uintptr_t mm = 0, dialog = 0;
    uint32_t request = 0;
    if (!read_ptr(va(kMenuManVar), &mm) || mm < 0x10000 || !read32(mm + 0x74, &request) || request != 0) return false;
    static const uintptr_t kOpen[] = {0x54, 0x60, 0x8C, 0x98, 0x94, 0x64, 0xC0};
    for (uintptr_t off : kOpen) {
        uint8_t open = 1;
        if (!read8(mm + off, &open) || open) return false;
    }
    if (read_ptr(mm + 0xA38, &dialog) && dialog > 0x10000) {
        // An event's message without buttons (+0x10 = 9) leaves its text behind once shown (world::menu_open).
        uint32_t text = 0, kind = 0;
        if (read32(dialog, &text) && text != 0 && !(read32(dialog + 0x10, &kind) && kind == 9)) return false;
    }
    return true;
}

}  // namespace

bool show_obtained(uint32_t category, int32_t id, int n) {
    uintptr_t queue = 0, shown = 0, spare = 0;
    if (!read_ptr(va(kItemGetVar), &queue) || queue < 0x10000 || !read_ptr(queue + 8, &shown) ||
        !read_ptr(queue + 0x10, &spare) || (!shown && !spare) || n <= 0) {
        return false;
    }
    __try {
        using Fn = void (*)(uintptr_t, uint32_t, int32_t, int);
        reinterpret_cast<Fn>(va(kItemGetPush))(queue, category, id, n);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

void announce(uint32_t category, int32_t id, int n) {
    if (n <= 0) return;
    if (g_announce.size() < 32) g_announce.push_back(Shown{category, id, n});
    g_free_since = 0;
}

namespace {

using RemoveItemFn = uint8_t (*)(uintptr_t, uint32_t, int32_t, int32_t);

uint8_t remove_item(int32_t goods_id, int32_t stacks) {
    return reinterpret_cast<RemoveItemFn>(va(kRemoveItem))(0, kGoodsCategory, goods_id, stacks);
}

}  // namespace

// The Parchment of Deliverance (Remastered Seamless Co-op's NPC flag repair), retired in 1.8.0: an NPC lost while
// visiting other worlds never came up in play. Any carried one goes once the player stands in the world with no menu
// or dialog open, through the game's own RemoveItem (count 0: every slot of it, with its quick-bar cleanup). One in
// the Bottomless Box stays there, an item the game still knows (its row is kept), and goes when taken out.
static void retired_tick() {
    static ULONGLONG last = 0;
    const ULONGLONG t = GetTickCount64();
    if (t - last < 1000) return;
    last = t;
    if (!in_control()) return;
    const int held = count(kParchment);
    if (held <= 0) return;
    __try {
        remove_item(kParchment, 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LOG_ERROR("[coop] Removing the retired Parchment of Deliverance failed");
        return;
    }
    LOG_INFO("[coop] The Parchment of Deliverance is retired: taken out of the inventory (%d held, %d left)", held,
             count(kParchment));
}

void tick() {
    retired_tick();
    if (g_announce.empty()) return;
    if (!game::player_game_data()) {
        g_announce.clear();
        return;
    }
    if (!in_control()) {
        g_free_since = 0;
        return;
    }
    const ULONGLONG t = GetTickCount64();
    if (!g_free_since) g_free_since = t;
    if (t - g_free_since < 1000) return;
    // A goods item no longer held by now is not shown (as many as are held at most): a fallen host's Bloody Mary waited
    // for the player to stand again, and the team wipe that followed had taken it away; the window showed it after
    // "YOUR TEAM DIED" all the same (2026-11-07 14:43).
    bool all = true;
    for (const Shown& s : g_announce) {
        const int n = s.category == kGoodsCategory ? std::min(s.count, count(s.id)) : s.count;
        if (n <= 0) {
            LOG_INFO("[coop] Item window for goods %d not shown: none held any more", s.id);
            continue;
        }
        all &= show_obtained(s.category, s.id, n);
    }
    g_announce.clear();
    if (!all) text::show(L"Prepare to Co-op items added to your inventory");
}

// A key item (goodsType 1, the Crimson Blossom) sits in the key range. The slot byte at +0x10 is "in use":
// the insert (0x74EB00, also behind kInventoryAdd; PTDE 0xC09860) sets it on every slot it fills, key items included,
// and the erase (0x746C40; PTDE 0xC09770) refuses a slot without it. Early tests read the Blossom's as 0 when a rest
// failed to wither the stack; the marking stays so the erase can clear such a slot, including the key-item
// counter at inventory+0x164 (PTDE +0x12C), and blank_matching_slots clears whatever copy remains.
void mark_key_item_removable(int32_t goods_id) {
    const uintptr_t inv = inventory();
    List l;
    if (!inv || !read_list(inv, &l)) return;
    const uint32_t end = (l.last + 1 < l.n) ? l.last + 1 : l.n;
    for (uint32_t i = 0; i < end && i < 4096; ++i) {
        const uintptr_t base = i < l.keys ? l.a : l.b;
        if (base < 0x10000) continue;
        const uintptr_t e = base + i * kSlotSize;
        uint32_t cat = 0, id = 0;
        uint8_t flag = 0;
        if (!read32(e, &cat) || !read32(e + 4, &id) || !read8(e + 0x10, &flag)) return;
        if (cat == kGoodsCategory && static_cast<int32_t>(id) == goods_id && flag == 0) {
            *ptr<uint8_t>(e + 0x10) = 1;
        }
    }
}

void blank_slot(uintptr_t e) {
    *ptr<int32_t>(e) = -1;
    *ptr<int32_t>(e + 4) = -1;
    *ptr<int32_t>(e + 8) = 0;
    *ptr<uint8_t>(e + 0x10) = 0;
}

bool slot_is_goods(uintptr_t base, uint32_t index, int32_t goods_id, uintptr_t* slot) {
    if (base < 0x10000) return false;
    const uintptr_t e = base + index * kSlotSize;
    uint32_t cat = 0, id = 0;
    if (!read32(e, &cat) || !read32(e + 4, &id)) return false;
    if (cat != kGoodsCategory || static_cast<int32_t>(id) != goods_id) return false;
    *slot = e;
    return true;
}

// The game left the stack. Blank whichever copy remains. The key counter is decremented only when the
// copy the game's own lookup reads was still there (a successful erase already decremented it).
int blank_matching_slots(int32_t goods_id) {
    const uintptr_t inv = inventory();
    List l;
    if (!inv || !read_list(inv, &l)) return 0;
    int cleared = 0;
    uint32_t last = l.last;
    const uint32_t end = (last + 1 < l.n) ? last + 1 : l.n;
    for (uint32_t i = 0; i < end && i < 4096; ++i) {
        const uintptr_t primary_base = i < l.keys ? l.a : l.b;
        const uintptr_t mirror_base = i < l.keys ? l.b : l.a;
        uintptr_t primary = 0, mirror = 0;
        const bool have_primary = slot_is_goods(primary_base, i, goods_id, &primary);
        const bool have_mirror = l.a != l.b && slot_is_goods(mirror_base, i, goods_id, &mirror);
        if (!have_primary && !have_mirror) continue;
        if (have_primary) blank_slot(primary);
        if (have_mirror) blank_slot(mirror);
        if (have_primary && i < l.keys) {
            uintptr_t counter = 0;
            uint32_t held = 0;
            if (read_ptr(inv + kInvKeyCounter, &counter) && counter > 0x10000 && read32(counter, &held) && held > 0 &&
                held < 100000) {
                *ptr<uint32_t>(counter) = held - 1;
            }
        }
        if (have_primary && i == last) {
            --last;
            *ptr<uint32_t>(inv + kInvLast) = last;
        }
        ++cleared;
    }
    return cleared;
}

void remove_all(int32_t goods_id) {
    if (!game::in_game()) return;
    const int before = count(goods_id);
    mark_key_item_removable(goods_id);
    __try {
        const int stacks = before > 0 ? before : 1;
        remove_item(goods_id, stacks);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LOG_ERROR("[coop] Removing item %d failed", goods_id);
    }
    const int cleared = blank_matching_slots(goods_id);
    const int after = count(goods_id);
    if (before > 0 || cleared > 0 || after > 0) {
        LOG_INFO("[coop] Crimson Blossoms withered (%d held, %d slot(s) cleared, %d left)", before, cleared, after);
    }
}

bool set_magic_multi(int32_t magic_id, bool on) {
    GoodsRow found{};  // {id, pad, row}: the magic getter fills the goods getter's struct
    __try {
        reinterpret_cast<GoodsGetterFn>(va(kMagicGetter))(&found, magic_id);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    uint8_t flags = 0;
    if (!found.row || !read8(found.row + kMagicFlags, &flags)) return false;
    const uint8_t want = static_cast<uint8_t>(on ? flags | 1 : flags & ~1);
    if (want != flags) *ptr<uint8_t>(found.row + kMagicFlags) = want;
    return true;
}

namespace {

// The carried inventory's slot of a goods item (-1 none) and its quantity, as count() finds it.
int goods_slot(int32_t goods_id, int* held) {
    *held = 0;
    const uintptr_t inv = inventory();
    List l;
    if (!inv || !read_list(inv, &l)) return -1;
    const uint32_t end = (l.last + 1 < l.n) ? l.last + 1 : l.n;
    for (uint32_t i = 0; i < end && i < 4096; ++i) {
        const uintptr_t e = (i < l.keys ? l.a : l.b) + i * kSlotSize;
        uint32_t cat = 0, id = 0, num = 0;
        if (!read32(e, &cat) || !read32(e + 4, &id) || !read32(e + 8, &num)) return -1;
        if (cat == kGoodsCategory && static_cast<int32_t>(id) == goods_id) {
            *held = static_cast<int>(num);
            return static_cast<int>(i);
        }
    }
    return -1;
}

// Fewer than the slot holds: the quantity goes down by n, as the game's own use takes one (kSlotAdd).
bool slot_subtract(int slot, int n) {
    const uintptr_t inv = inventory();
    if (!inv || slot < 0 || n <= 0) return false;
    const uintptr_t items = inv + kInvItems;
    uint8_t capped = 0;
    __try {
        using Fn = int (*)(uintptr_t, int, int, uint8_t*);
        reinterpret_cast<Fn>(va(kSlotAdd))(items, slot, -n, &capped);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

}  // namespace

// Used for the Homeward Bone only (session.cpp): one bone per player and trip, the rest of the stack kept. Not through
// UseGoods, which would also put on the bone's own effect (the session's trip replaces it).
int take(int32_t goods_id, int n) {
    if (!game::in_game() || n <= 0) return 0;
    int held = 0;
    const int slot = goods_slot(goods_id, &held);
    if (slot < 0 || held <= 0) return 0;
    if (held > n) {
        if (!slot_subtract(slot, n)) {
            LOG_ERROR("[coop] Taking item %d failed", goods_id);
            return 0;
        }
    } else {
        // The last of them: the slot goes, with RemoveItem's quick-bar cleanup first (a bone on the quick bar).
        __try {
            remove_item(goods_id, 1);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            LOG_ERROR("[coop] Taking item %d failed", goods_id);
            return 0;
        }
    }
    return held - count(goods_id);
}

void grant_missing() {
    if (!game::in_game()) return;
    int given = 0;
    for (int32_t id = kFirst; id <= kLast; ++id) {
        if (id == kBlossom || id == kBloody || id == kParchment || count(id) > 0) continue;
        give(id, 1);
        if (count(id) <= 0) continue;
        LOG_INFO("[coop] Gave co-op item %d", id);
        announce(kGoodsCategory, id, 1);
    }
}

void set_can_use(int (*fn)(int32_t)) { g_can_use_fn = fn; }
void set_use_handler(bool (*fn)(int32_t)) { g_use_fn = fn; }
bool test_use(int32_t goods_id) { return g_use_fn ? g_use_fn(goods_id) : false; }

// The game's own call for a character's quick item (0x323B87, PTDE 0xE7C397): the goods, the character, [chr+0x278],
// its type ([chr+0xD4]), the weapon in hand (chr vt+0x3A0(-1)) and whether 0x71ABD0(0x63) is above 0 (it reads
// [[0x1C88D98]+0x30+0x63*4], read here). Through hk_can_use, as a use from the menu or the quick bar.
int test_can_use(int32_t goods_id) {
    const uintptr_t me = game::player();
    if (!me || !g_can_use_orig) return -1;
    uintptr_t p3 = 0, vt = 0, fn = 0, table = 0;
    uint32_t type = 0, value = 0;
    read_ptr(me + 0x278, &p3);
    read32(me + 0xD4, &type);
    int weapon = -1;
    if (read_ptr(me, &vt) && vt && read_ptr(vt + 0x3A0, &fn) && fn) {
        using WeaponFn = int (*)(uintptr_t chr, int slot);
        weapon = reinterpret_cast<WeaponFn>(fn)(me, -1);
    }
    if (read_ptr(va(0x1C88D98), &table) && table) read32(table + 0x30 + 0x63 * 4, &value);
    const char flag = static_cast<int32_t>(value) > 0 ? 1 : 0;
    return hk_can_use(goods_id, me, p3, static_cast<int>(type), weapon, flag) ? 1 : 0;
}
void set_dialog_text(const wchar_t* (*fn)()) { g_dialog_fn = fn; }

}  // namespace coop::items
