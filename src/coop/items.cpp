// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#include "items.h"

#include "covenant.h"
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

constexpr uint32_t kGoodsGetter = 0x00D1E3A0;   // edi = goods id, push out {id, row}; ret 4
constexpr uint32_t kCanUse = 0x00EADCA0;        // cdecl(goods, chr, ?, chr type, weapon, ?) -> al
constexpr uint32_t kPlayerVtable = 0x0118A5D4;  // PlayerIns
constexpr int kUseGoodsSlot = 128;              // UseGoods(goods id, ?) thiscall, ret 8
constexpr uint32_t kUseGoodsOrig = 0x00E50C70;
// The inventory's own add: stdcall(inventory, category, id, count, 1, 0) -> slot, or -1 when full. The Lua
// AddInventoryItem (0xD664C0) wraps it with the "items obtained" box (0xD4BFA0; the next frame 0xD4BD80 puts it
// in the dialog slots at MenuMan+0x9EC). Called by the mod, that box is queued and never drawn or dismissed, in
// the rest (2026-10-12/13 tests) as well as standing in the world with no menu open (2026-10-13 11:12: slot 0
// requested for good); the action buttons (bonfires, doors, ladders) and every later dialog (Quit Game) waited
// behind it until the game was closed. A new character's first rest hands out every co-op item, so only new
// characters met it. The co-op items go straight into the inventory, and the game's own "item obtained" window
// below says so.
constexpr uint32_t kInventoryAdd = 0x00C0B700;
// That box is the Lua script's only (0xD4BFA0's one caller is AddInventoryItem). The game's own awards (0xDC8CD0: the
// Black Knights', a boss's, Oscar's) and its pickups put each item in with 0xC0B700 too, through 0xDC5480, and then
// queue it for the item-get window: 0xC22830 (eax = the queue [0x137E174], stdcall(category, id, count), ret 0xC)
// takes a node from the queue's free list (+8, else the oldest shown one; it writes through a null node when both
// are empty), fills {next, category, id, count}, links it at +4 and plays the pickup sound (0xC267E0: sound 300,
// type 2). The HUD draws up to ten of them (0xC23210). No dialog slot is involved, so nothing waits behind it.
constexpr uint32_t kItemGetVar = 0x0137E174;
constexpr uint32_t kItemGetPush = 0x00C22830;
constexpr uint32_t kMenuManVar = 0x013786D0;
constexpr uint32_t kNoEventAnim[2] = {0x012E0C64, 0x012E0C68};  // the "none" handle pair (PlayerIns+0xFC/+0x100)
// stdcall(category, id, count): erases whole inventory slots of the item, `count` of them (each through 0xC09770, after
// the quick-bar cleanup 0xC0BE20 + 0x48F360 when the slot is on the quick bar); count <= 0 erases every slot of it.
// A slot is a whole stack: count 1 took all 99 of a stack of Homeward Bones (report after 1.5.0). Only the carried
// inventory (PlayerGameData+0x1B8) is searched, not the Bottomless Box.
constexpr uint32_t kRemoveItem = 0x00D6D670;
// The game's own use of one item (UseGoods's use-up 0xC0CEB0, at 0xC0CF7B): eax = slot, edi = inventory+0x108,
// stdcall(delta, &capped byte); adds delta to the slot's quantity (+8), capped at the item's maxNum, and returns the
// new quantity. ret 8. The use-up erases the slot only when that comes back 0 or less.
constexpr uint32_t kSlotAdd = 0x00C09720;
constexpr uint32_t kMagicGetter = 0x00D1D800;   // as the goods getter: edi = magic id, push out {id, row}; ret 4
constexpr uint32_t kMagicFlags = 0x2B;          // MagicParam: bit 0 enable_multi, bit 1 enable_multi_only
// An inventory slot's item replaced (the bonfire's refill turns an empty Estus Flask into the full one with it,
// 0xC0CC31): eax = count, edi = slot, esi = the equipment data (PlayerGameData+0x1B8), stdcall(&{id, row} from the
// goods getter, keep count). It also renames the slot in the equipped quick-item records (+0x1C slots, +0x94 ids),
// which a plain write of the slot would leave on the old item. ret 8, al = done.
constexpr uint32_t kReplaceSlot = 0x00C0AAB0;
// The Estus Flask: goods 200 + 2 * level is the empty flask, the next id the full one with its charges as its count
// (EquipParamGoods replaceItemId swaps them; maxNum 20 at +0x36). Levels 0-7.
constexpr int32_t kEstusFirst = 200;
constexpr int32_t kEstusLast = 215;
constexpr int kCount = kLast - kFirst + 1;
constexpr int kRowSize = 0x5C;  // EQUIP_PARAM_GOODS_ST

uint8_t g_rows[kCount][kRowSize];
bool g_rows_ready = false;
void* g_goods_orig = nullptr;
void* g_can_use_orig = nullptr;
uint32_t g_use_orig = 0;
int (*g_can_use_fn)(int32_t) = nullptr;
bool (*g_use_fn)(int32_t) = nullptr;
const wchar_t* (*g_dialog_fn)() = nullptr;

// Remastered Seamless Co-op's item rows, field for field (its param layout puts enable_pvp at 0x44 bit 5, so
// the flag bytes are translated to PTDE's layout: isEquip 0x44 bit 6, isOnlyOne 0x45 bit 2,
// disableMultiDropShare 0x46 bit 3). enable_* and the covenant bits stay 0: the game's item check is answered
// for these ids by the co-op rules instead (see hk_can_use).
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
    // Icon21 that the game leaves empty, painted at run time (knell.cpp).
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
        r[0x46] = 0x08;             // disableMultiDropShare
        if (kFirst + i == kBlossom || kFirst + i == kBloody) {
            put16(r, 0x36, 5);      // up to five, one per death
            r[0x3A] = 1;            // goodsType: key item (the game never lets it be used)
            continue;
        }
        r[0x3B] = 2;                // refCategory
        r[0x3E] = 6;                // goodsUseAnim: the eye orb animation
        r[0x44] = 0x40;             // isEquip
        r[0x45] = 0x04;             // isOnlyOne
        if (kFirst + i == kParchment) {
            r[0x3F] = 1;            // opmeMenuType: yes/no dialog first
            put32(r, 0x24, static_cast<int32_t>(kParchmentDialog));
        }
    }
    g_rows_ready = true;
    LOG_INFO("[coop] Co-op item rows ready");
}

void* __stdcall our_row(int32_t id) {
    if (id < kFirst || id > kLast) return nullptr;
    if (!g_rows_ready) build_rows();
    return g_rows[id - kFirst];
}

// The game's rule without its multiplayer test (the co-op rules' answer 4). The item check (kCanUse) holds an item
// whose goods row lacks enable_multi (+0x44 bit 4, at 0xEADE0F) while the party counts another member of the session
// or an NPC summon (+0x14 at 2 or more), or the summon census (0xDB56D0) counts an arena or Nito summon (+0x9F). For
// an item Prepare to Co-op gives a use in a session, the check reads a copy of the row with that bit set, so every
// other rule of the row stands: its covenant, the forms that may use it, the play region and floor, the hand. No
// other reader sees the copy. Remastered does the same (items.cpp, answer 4). The check runs on the game thread.
constexpr uint8_t kEnableMulti = 0x10;  // +0x44 bit 4
int32_t g_multi_ok = 0;                 // the goods whose check runs with the bit set (0: none)
uint8_t g_multi_row[kRowSize];

void __stdcall multi_row(uint32_t* out) {
    if (!g_multi_ok || !out || static_cast<int32_t>(out[0]) != g_multi_ok || out[1] < 0x10000) return;
    std::memcpy(g_multi_row, reinterpret_cast<const void*>(out[1]), kRowSize);
    g_multi_row[0x44] = static_cast<uint8_t>(g_multi_row[0x44] | kEnableMulti);
    out[1] = reinterpret_cast<uint32_t>(g_multi_row);
}

__declspec(naked) void hk_goods_row() {
    __asm {
        cmp edi, 389000
        jl theirs
        cmp edi, 389011  // kLast
        jg theirs
        push edi
        call our_row
        test eax, eax
        jz orig
        mov ecx, [esp + 4]
        mov [ecx], edi
        mov [ecx + 4], eax
        ret 4
    theirs:
        cmp g_multi_ok, 0  // no answer 4 under way: the game's getter, untouched
        je orig
        cmp edi, g_multi_ok
        jne orig
        // Answer 4's goods: the game's getter, then its row seen with enable_multi (multi_row).
        push dword ptr [esp + 4]  // out
        call g_goods_orig         // ret 4
        push eax
        push dword ptr [esp + 8]  // out
        call multi_row            // stdcall, ret 4
        pop eax
        ret 4
    orig:
        jmp g_goods_orig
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
using CanUseFn = char(__cdecl*)(int32_t, uint32_t, uint32_t, int, int, char);

// An answer-4 item the game's rule still holds for our character, as Remastered's log_refused: once per item and play
// region, and once when it is usable again, with what the rule read: the covenant, the form (the check's chr type:
// 1 white, 2 black, 8 gray, else live) and the floor (chr+0x200 bit 5, 0xEADF03). The check runs every frame for the
// quick bar and the menu, and the menu's opening holds an item for a moment (Remastered, xplay21f), so a state is
// logged only once it has held for kRefusedHold.
constexpr ULONGLONG kRefusedHold = 1500;  // ms
void log_refused(int32_t goods, uint32_t chr, int type, bool ok) {
    struct Seen {
        int32_t goods;
        int region;
        bool ok;
        bool told;        // this hold is in the log
        ULONGLONG since;  // when it began
    };
    static Seen seen[4] = {};
    static int lines = 0;
    const int region = game::play_region();
    Seen* s = nullptr;
    for (Seen& e : seen) {
        if (e.goods == goods) s = &e;
    }
    if (!s) {
        if (ok) return;  // never held: nothing to say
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
        if (++lines <= 40) {
            LOG_INFO("[coop] Item %d: usable again by the game's own rule (play region %d)", goods, region);
        }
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
    if (++lines > 40) return;
    uint8_t flags = 0;
    read8(chr + 0x200, &flags);
    LOG_INFO("[coop] Item %d: held by the game's own rule without its multiplayer test, for %.1f s now (play "
             "region %d, the floor %s multiplayer items, covenant %d, form %d)",
             goods, (t - s->since) / 1000.0, region, (flags & 0x20) ? "allows" : "refuses", covenant::vow(), type);
}

char __cdecl hk_can_use(int32_t goods, uint32_t chr, uint32_t p3, int type, int weapon, char flag) {
    const auto orig = reinterpret_cast<CanUseFn>(g_can_use_orig);
    const uint32_t me = game::player();
    if (g_can_use_fn && (chr == 0 || chr == me)) {
        const int decision = g_can_use_fn(goods);
        if (decision == 0 || decision == 1) return static_cast<char>(decision);
        if (decision == 2) return orig(goods, chr, p3, type, weapon, flag);
        if (decision == 4 && goods > 0) {  // the game's rule without its multiplayer test (multi_row)
            g_multi_ok = goods;
            const char ok = orig(goods, chr, p3, type, weapon, flag);
            g_multi_ok = 0;
            if (chr) log_refused(goods, chr, type, ok != 0);
            return ok;
        }
    }
    if (goods >= kFirst && goods <= kLast) return 0;  // never through the game's rule (refId -100..)
    return orig(goods, chr, p3, type, weapon, flag);
}

// ---------------------------------------------------------------- use
// The game's UseGoods (0xE50C70) ends an item's use in its use-up (0xC0CEB0): the inventory slot in use
// ([equipment data +0x180], the equipment data = PlayerGameData+0x1B8) goes back to -1 and the menu's use flag
// ([MenuMan+0x1A8]) to 0, and PlayerIns+0x634 (the item menu's state) to 0. An item this mod uses in its place
// (the co-op items, the Homeward Bone in a session) skips that use-up, which would also take the item, so the use
// is ended here the same way. Used from the inventory, the slot stayed in use: every later press of the use button
// used that item again instead of the quick bar's (user report 2026-11-23: the Cursed Pendant, used from the menu,
// played again after each press of use with the Estus Flask on the bar, and its curse went on and off).
void end_use(void* chr, int32_t goods) {
    const uint32_t pgd = game::player_game_data();
    if (!pgd) return;
    auto* in_use = reinterpret_cast<int32_t*>(pgd + 0x1B8 + 0x180);
    const uint32_t menu = *reinterpret_cast<const uint32_t*>(kMenuManVar);
    int32_t* menu_use = menu ? reinterpret_cast<int32_t*>(menu + 0x1A8) : nullptr;
    if (*in_use != -1 || (menu_use && *menu_use != 0)) {
        LOG_INFO("[coop] Item %d's use ended as the game's own use ends it (slot in use %d, menu use %d)", goods, *in_use,
                 menu_use ? *menu_use : -1);
    }
    *in_use = -1;
    if (menu_use) *menu_use = 0;
    *reinterpret_cast<int32_t*>(static_cast<uint8_t*>(chr) + 0x634) = 0;
}

char __fastcall hk_use_goods(void* chr, void*, int32_t goods, int32_t p2) {
    const uint32_t me = game::player();
    const bool ours = goods >= kFirst && goods <= kLast;
    if (me && reinterpret_cast<uint32_t>(chr) == me) {
        if (ours) LOG_INFO("[coop] Used co-op item %d", goods);
        const bool handled = g_use_fn ? g_use_fn(goods) : false;
        if (handled || ours) {
            end_use(chr, goods);
            return 1;
        }
    } else if (ours) {
        return 1;
    }
    using Fn = char(__fastcall*)(void*, void*, int32_t, int32_t);
    return reinterpret_cast<Fn>(g_use_orig)(chr, nullptr, goods, p2);
}

}  // namespace

bool install() {
    // xor eax,eax ; push ebx ; mov ebx,[esp+8]
    static const uint8_t kGetter[7] = {0x33, 0xC0, 0x53, 0x8B, 0x5C, 0x24, 0x08};
    g_goods_orig = detour(kGoodsGetter, kGetter, sizeof(kGetter), reinterpret_cast<void*>(&hk_goods_row));
    if (!g_goods_orig) {
        LOG_ERROR("[coop] Goods param getter does not match this build; co-op items unavailable");
        return false;
    }
    // push ebp ; mov ebp,esp ; and esp,-8
    static const uint8_t kCheck[6] = {0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF8};
    g_can_use_orig = detour(kCanUse, kCheck, sizeof(kCheck), reinterpret_cast<void*>(&hk_can_use));
    if (!g_can_use_orig) {
        LOG_ERROR("[coop] Item use check does not match this build; co-op items unavailable");
        return false;
    }
    if (!swap_pointer(kPlayerVtable + kUseGoodsSlot * 4, kUseGoodsOrig, reinterpret_cast<void*>(&hk_use_goods),
                      &g_use_orig)) {
        LOG_ERROR("[coop] PlayerIns::UseGoods slot does not match this build; co-op items unavailable");
        return false;
    }
    text::set_item_text(&item_text);
    text::set_dialog_text(&dialog_text);
    return true;
}

int count(int32_t goods_id) {
    const uint32_t pgd = game::player_game_data();
    if (!pgd) return 0;
    const uint32_t inv = pgd + 0x1B8;
    uint32_t n = 0, keys = 0, last = 0, a = 0, b = 0;
    if (!read32(inv + 0x110, &n) || !read32(inv + 0x118, &keys) || !read32(inv + 0x13C, &last) ||
        !read32(inv + 0x120, &a) || !read32(inv + 0x124, &b)) {
        return 0;
    }
    const uint32_t end = (last + 1 < n) ? last + 1 : n;
    for (uint32_t i = 0; i < end && i < 4096; ++i) {
        const uint32_t e = (i < keys ? a : b) + i * 0x1C;
        uint32_t cat = 0, id = 0, num = 0;
        if (!read32(e, &cat) || !read32(e + 4, &id) || !read32(e + 8, &num)) return 0;
        if (cat == kGoodsCategory && static_cast<int32_t>(id) == goods_id) return static_cast<int>(num);
    }
    return 0;
}

namespace {

// The Estus Flask's slot in the inventory (-1 none), with its item id and count.
int estus_slot(int32_t* id_out, int* count_out) {
    const uint32_t pgd = game::player_game_data();
    if (!pgd) return -1;
    const uint32_t inv = pgd + 0x1B8;
    uint32_t n = 0, keys = 0, last = 0, a = 0, b = 0;
    if (!read32(inv + 0x110, &n) || !read32(inv + 0x118, &keys) || !read32(inv + 0x13C, &last) ||
        !read32(inv + 0x120, &a) || !read32(inv + 0x124, &b)) {
        return -1;
    }
    const uint32_t end = (last + 1 < n) ? last + 1 : n;
    for (uint32_t i = 0; i < end && i < 4096; ++i) {
        const uint32_t e = (i < keys ? a : b) + i * 0x1C;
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
struct GoodsRow {
    int32_t id;
    uint32_t row;
};

bool goods_row(int32_t goods_id, GoodsRow* found) {
    found->id = -1;
    found->row = 0;
    __try {
        __asm {
            mov eax, found
            push eax
            mov edi, goods_id
            mov eax, kGoodsGetter
            call eax
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return found->row != 0 && found->id == goods_id;
}

bool replace_slot(int slot, GoodsRow* row, int count) {
    const uint32_t pgd = game::player_game_data();
    if (!pgd || slot < 0) return false;
    const uint32_t inv = pgd + 0x1B8;
    uint8_t done = 0;
    __try {
        __asm {
            push 0  // the count is set too
            mov eax, row
            push eax
            mov eax, count
            mov edi, slot
            mov esi, inv
            mov ecx, kReplaceSlot
            call ecx
            mov done, al
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return done != 0;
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
    std::memcpy(&max_num, reinterpret_cast<const void*>(static_cast<uintptr_t>(row.row + 0x36)), 2);
    if (max_num > 0 && charges > max_num) charges = max_num;
    return replace_slot(slot, &row, charges) && estus_charges() == charges;
}

// +0x10 is the slot's "in use" byte (see mark_key_item_removable): every key held in the co-op save has it.
std::vector<int32_t> key_items() {
    std::vector<int32_t> out;
    const uint32_t pgd = game::player_game_data();
    if (!pgd) return out;
    const uint32_t inv = pgd + 0x1B8;
    uint32_t keys = 0, a = 0;
    if (!read32(inv + 0x118, &keys) || !read32(inv + 0x120, &a) || a < 0x10000) return out;
    for (uint32_t i = 0; i < keys && i < 256; ++i) {
        const uint32_t e = a + i * 0x1C;
        uint32_t cat = 0, id = 0;
        uint8_t used = 0;
        if (!read32(e, &cat) || !read32(e + 4, &id) || !read8(e + 0x10, &used)) break;
        if (used == 1 && cat == kGoodsCategory) out.push_back(static_cast<int32_t>(id));
    }
    return out;
}

// The inventory's key-range header and own-world array, for the log (the arrays: see keep_key_for_home).
std::string key_layout() {
    const uint32_t pgd = game::player_game_data();
    if (!pgd) return "no player data";
    const uint32_t inv = pgd + 0x1B8;
    uint32_t v[12] = {};
    static const uint32_t kOffsets[12] = {0x110, 0x114, 0x118, 0x11C, 0x120, 0x124,
                                          0x128, 0x12C, 0x130, 0x134, 0x138, 0x13C};
    for (int i = 0; i < 12; ++i) read32(inv + kOffsets[i], &v[i]);
    uint32_t in_use = 0;
    if (v[9] >= 0x10000) read32(v[9], &in_use);
    char out[400];
    int used = std::snprintf(out, sizeof(out),
                             "n %u own %08X keys %u +11C %08X array %08X normal %08X +128 %08X counters %u/%u in use "
                             "%08X (%u) +138 %08X last %u; own array:",
                             v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9], in_use, v[10], v[11]);
    for (uint32_t i = 0; v[1] >= 0x10000 && i < v[2] && i < 8 && used > 0 && used < static_cast<int>(sizeof(out)) - 16;
         ++i) {
        uint32_t cat = 0, id = 0;
        uint8_t held = 0;
        if (!read32(v[1] + i * 0x1C, &cat) || !read32(v[1] + i * 0x1C + 4, &id) || !read8(v[1] + i * 0x1C + 0x10, &held)) {
            break;
        }
        if (held) used += std::snprintf(out + used, sizeof(out) - used, " %d", static_cast<int32_t>(id));
    }
    return out;
}

std::vector<int32_t> own_key_items() {
    std::vector<int32_t> out;
    const uint32_t pgd = game::player_game_data();
    if (!pgd) return out;
    const uint32_t inv = pgd + 0x1B8;
    uint32_t keys = 0, own = 0;
    if (!read32(inv + 0x118, &keys) || !read32(inv + 0x114, &own) || own < 0x10000) return out;
    for (uint32_t i = 0; i < keys && i < 256; ++i) {
        const uint32_t e = own + i * 0x1C;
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
bool key_array_holds(uint32_t array, uint32_t keys, int32_t goods_id) {
    for (uint32_t i = 0; array >= 0x10000 && i < keys && i < 256; ++i) {
        uint32_t cat = 0, id = 0;
        uint8_t held = 0;
        const uint32_t e = array + i * 0x1C;
        if (!read32(e, &cat) || !read32(e + 4, &id) || !read8(e + 0x10, &held)) return false;
        if (held && cat == kGoodsCategory && static_cast<int32_t>(id) == goods_id) return true;
    }
    return false;
}

}  // namespace

// MoveMapStep's constructor (0xEFC470) switches the key array with the world: at home the inventory reads its own
// array (+0x120 = +0x114, the counter at +0x134 = &+0x12C); in someone else's world 0x51C520 points it at a second
// array (+0x11C, counter +0x130) and clears that, so keys gained there are not in the own array when the trip home
// switches back. The key is added once more with the own array switched in for the moment, so the game's own switch
// brings it home, also after a crash or a quit there.
bool keys_are_visit() {
    const uint32_t pgd = game::player_game_data();
    if (!pgd) return false;
    const uint32_t inv = pgd + 0x1B8;
    uint32_t own = 0, visit = 0, active = 0;
    if (!read32(inv + 0x114, &own) || !read32(inv + 0x11C, &visit) || !read32(inv + 0x120, &active)) return false;
    return active >= 0x10000 && active == visit && active != own;
}

bool keep_key_for_home(int32_t goods_id) {
    const uint32_t pgd = game::player_game_data();
    if (!pgd) return false;
    const uint32_t inv = pgd + 0x1B8;
    uint32_t own = 0, keys = 0, active = 0, counter = 0;
    if (!read32(inv + 0x114, &own) || !read32(inv + 0x118, &keys) || !read32(inv + 0x120, &active) ||
        !read32(inv + 0x134, &counter) || own < 0x10000 || active < 0x10000) {
        return false;
    }
    if (active == own) return false;  // home
    if (key_array_holds(own, keys, goods_id)) return true;
    *ptr<uint32_t>(inv + 0x120) = own;
    *ptr<uint32_t>(inv + 0x134) = inv + 0x12C;
    give(goods_id, 1);
    *ptr<uint32_t>(inv + 0x120) = active;
    *ptr<uint32_t>(inv + 0x134) = counter;
    return key_array_holds(own, keys, goods_id);
}

bool give(int32_t goods_id, int n) {
    if (!game::in_game() || n <= 0) return false;
    const uint32_t pgd = game::player_game_data();
    if (!pgd) return false;
    int slot = -1;
    __try {
        using Fn = int(__stdcall*)(uint32_t, uint32_t, int32_t, int32_t, int32_t, int32_t);
        slot = reinterpret_cast<Fn>(kInventoryAdd)(pgd + 0x1B8, kGoodsCategory, goods_id, n, 1, 0);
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
// dialog requested or open.
bool in_control() {
    if (!game::in_game()) return false;
    const uint32_t me = game::player();
    uint32_t hp = 0, h0 = 0, h1 = 0, n0 = 0, n1 = 0;
    if (!read32(me + 0x2D4, &hp) || static_cast<int>(hp) <= 0) return false;
    if (!read32(me + 0xFC, &h0) || !read32(me + 0x100, &h1) || !read32(kNoEventAnim[0], &n0) ||
        !read32(kNoEventAnim[1], &n1) || h0 != n0 || h1 != n1) {
        return false;
    }
    uint32_t mm = 0, request = 0, dialog = 0;
    if (!read32(kMenuManVar, &mm) || mm < 0x10000 || !read32(mm + 0x60, &request) || request != 0) return false;
    static const uint32_t kOpen[] = {0x40, 0x4C, 0x78, 0x84, 0x80, 0x50, 0xAC};
    for (uint32_t off : kOpen) {
        uint8_t open = 1;
        if (!read8(mm + off, &open) || open) return false;
    }
    if (read32(mm + 0x9E8, &dialog) && dialog > 0x10000) {
        // An event's message without buttons (+0xC = 9) leaves its text behind once shown (world::menu_open).
        uint32_t text = 0, kind = 0;
        if (read32(dialog, &text) && text != 0 && !(read32(dialog + 0xC, &kind) && kind == 9)) return false;
    }
    return true;
}

}  // namespace

bool show_obtained(uint32_t category, int32_t id, int n) {
    uint32_t queue = 0, shown = 0, spare = 0;
    if (!read32(kItemGetVar, &queue) || queue < 0x10000 || !read32(queue + 4, &shown) || !read32(queue + 8, &spare) ||
        (!shown && !spare) || n <= 0) {
        return false;
    }
    __try {
        __asm {
            push n
            push id
            push category
            mov eax, queue
            mov edx, kItemGetPush
            call edx
        }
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
        using Fn = uint8_t(__stdcall*)(uint32_t, int32_t, int32_t);
        reinterpret_cast<Fn>(kRemoveItem)(kGoodsCategory, kParchment, 0);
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
// the insert (0xC09860, also behind kInventoryAdd) sets it on every slot it fills, key items included, and
// the erase (0xC09770) refuses a slot without it (0xC08F80). Early tests read the Blossom's as 0 when a rest
// failed to wither the stack; the marking stays so the erase can clear such a slot, including the key-item
// counter at inventory+0x12C, and blank_matching_slots clears whatever copy remains.
void mark_key_item_removable(int32_t goods_id) {
    const uint32_t pgd = game::player_game_data();
    if (!pgd) return;
    const uint32_t inv = pgd + 0x1B8;
    uint32_t n = 0, keys = 0, last = 0, a = 0, b = 0;
    if (!read32(inv + 0x110, &n) || !read32(inv + 0x118, &keys) || !read32(inv + 0x13C, &last) ||
        !read32(inv + 0x120, &a) || !read32(inv + 0x124, &b)) {
        return;
    }
    const uint32_t end = (last + 1 < n) ? last + 1 : n;
    for (uint32_t i = 0; i < end && i < 4096; ++i) {
        const uint32_t base = i < keys ? a : b;
        if (base < 0x10000) continue;
        const uint32_t e = base + i * 0x1C;
        uint32_t cat = 0, id = 0;
        uint8_t flag = 0;
        if (!read32(e, &cat) || !read32(e + 4, &id) || !read8(e + 0x10, &flag)) return;
        if (cat == kGoodsCategory && static_cast<int32_t>(id) == goods_id && flag == 0) {
            *ptr<uint8_t>(e + 0x10) = 1;
        }
    }
}

void blank_slot(uint32_t e) {
    *ptr<int32_t>(e) = -1;
    *ptr<int32_t>(e + 4) = -1;
    *ptr<int32_t>(e + 8) = 0;
    *ptr<uint8_t>(e + 0x10) = 0;
}

bool slot_is_goods(uint32_t base, uint32_t index, int32_t goods_id, uint32_t* slot) {
    if (base < 0x10000) return false;
    const uint32_t e = base + index * 0x1C;
    uint32_t cat = 0, id = 0;
    if (!read32(e, &cat) || !read32(e + 4, &id)) return false;
    if (cat != kGoodsCategory || static_cast<int32_t>(id) != goods_id) return false;
    *slot = e;
    return true;
}

// The game left the stack. Blank whichever copy remains. The key counter is decremented only when the
// copy the game's own lookup reads was still there (a successful erase already decremented it).
int blank_matching_slots(int32_t goods_id) {
    const uint32_t pgd = game::player_game_data();
    if (!pgd) return 0;
    const uint32_t inv = pgd + 0x1B8;
    uint32_t n = 0, keys = 0, last = 0, a = 0, b = 0;
    if (!read32(inv + 0x110, &n) || !read32(inv + 0x118, &keys) || !read32(inv + 0x13C, &last) ||
        !read32(inv + 0x120, &a) || !read32(inv + 0x124, &b)) {
        return 0;
    }
    int cleared = 0;
    const uint32_t end = (last + 1 < n) ? last + 1 : n;
    for (uint32_t i = 0; i < end && i < 4096; ++i) {
        const uint32_t primary_base = i < keys ? a : b;
        const uint32_t mirror_base = i < keys ? b : a;
        uint32_t primary = 0, mirror = 0;
        const bool have_primary = slot_is_goods(primary_base, i, goods_id, &primary);
        const bool have_mirror = a != b && slot_is_goods(mirror_base, i, goods_id, &mirror);
        if (!have_primary && !have_mirror) continue;
        if (have_primary) blank_slot(primary);
        if (have_mirror) blank_slot(mirror);
        if (have_primary && i < keys) {
            uint32_t counter = 0, held = 0;
            if (read32(inv + 0x134, &counter) && counter > 0x10000 && read32(counter, &held) && held > 0 &&
                held < 100000) {
                *ptr<uint32_t>(counter) = held - 1;
            }
        }
        if (have_primary && i == last) {
            --last;
            *ptr<uint32_t>(inv + 0x13C) = last;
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
        using Fn = uint8_t(__stdcall*)(uint32_t, int32_t, int32_t);
        const int stacks = before > 0 ? before : 1;
        reinterpret_cast<Fn>(kRemoveItem)(kGoodsCategory, goods_id, stacks);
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
    uint32_t found[2] = {0, 0};  // {id, row}
    __try {
        __asm {
            push edi
            mov edi, magic_id
            lea eax, found
            push eax
            mov eax, kMagicGetter
            call eax
            pop edi
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    uint8_t flags = 0;
    if (!found[1] || !read8(found[1] + kMagicFlags, &flags)) return false;
    const uint8_t want = static_cast<uint8_t>(on ? flags | 1 : flags & ~1);
    if (want != flags) *ptr<uint8_t>(found[1] + kMagicFlags) = want;
    return true;
}

namespace {

// The carried inventory's slot of a goods item (-1 none) and its quantity, as count() finds it.
int goods_slot(int32_t goods_id, int* held) {
    *held = 0;
    const uint32_t pgd = game::player_game_data();
    if (!pgd) return -1;
    const uint32_t inv = pgd + 0x1B8;
    uint32_t n = 0, keys = 0, last = 0, a = 0, b = 0;
    if (!read32(inv + 0x110, &n) || !read32(inv + 0x118, &keys) || !read32(inv + 0x13C, &last) ||
        !read32(inv + 0x120, &a) || !read32(inv + 0x124, &b)) {
        return -1;
    }
    const uint32_t end = (last + 1 < n) ? last + 1 : n;
    for (uint32_t i = 0; i < end && i < 4096; ++i) {
        const uint32_t e = (i < keys ? a : b) + i * 0x1C;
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
    const uint32_t pgd = game::player_game_data();
    if (!pgd || slot < 0 || n <= 0) return false;
    const uint32_t items = pgd + 0x1B8 + 0x108;
    const int delta = -n;
    uint8_t capped = 0;
    __try {
        __asm {
            lea eax, capped
            push eax
            push delta
            mov eax, slot
            mov edi, items
            mov ecx, kSlotAdd
            call ecx
        }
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
            using Fn = uint8_t(__stdcall*)(uint32_t, int32_t, int32_t);
            reinterpret_cast<Fn>(kRemoveItem)(kGoodsCategory, goods_id, 1);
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

// The game's own call for a character's quick item (0xE7C397): the goods, the character, [chr+0x1E0], its type
// ([chr+0x70]), the weapon in hand (chr vt+0x1C8(-1), thiscall) and whether [[0x13786D0]+0x1A8] is above 0 (the entry
// Remastered reads through 0x71ABD0(0x63)). Through hk_can_use, as a use from the menu or the quick bar.
int test_can_use(int32_t goods_id) {
    const uint32_t me = game::player();
    if (!me || !g_can_use_orig) return -1;
    uint32_t p3 = 0, type = 0, vt = 0, fn = 0, table = 0, value = 0;
    read32(me + 0x1E0, &p3);
    read32(me + 0x70, &type);
    int weapon = -1;
    if (read32(me, &vt) && vt && read32(vt + 0x1C8, &fn) && fn) {
        using WeaponFn = int(__thiscall*)(uint32_t chr, int slot);
        weapon = reinterpret_cast<WeaponFn>(fn)(me, -1);
    }
    if (read32(0x013786D0, &table) && table) read32(table + 0x1A8, &value);
    const char flag = static_cast<int32_t>(value) > 0 ? 1 : 0;
    return hk_can_use(goods_id, me, p3, static_cast<int>(type), weapon, flag) ? 1 : 0;
}
void set_dialog_text(const wchar_t* (*fn)()) { g_dialog_fn = fn; }

}  // namespace coop::items
