// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#include "bells.h"

#include "game.h"
#include "hook.h"
#include "log.h"

#include <windows.h>

#include <cstdlib>

namespace coop::bells {

namespace {

// Remastered (D30, 2026-12-01): its own m14_00 event 11400200 triggers multiplayer event 10010 (the Parish's id) right
// after the lever's flag 11400201, and its own m14_00 event 11415170 (Remastered only) tolls 130300002 three times
// on entity 1401111 (o4550, Remastered only) for 10010, as m10_01's 11015170 does in the Parish. So on Remastered
// either bell tolls in both maps by the game's own rule, and:
//  * our own 10020 send is off (the game sends 10010 itself; a Remastered peer must not get both for one ring);
//  * a PTDE peer gets 10020 for our Quelaag ring and 10010 for our Parish ring (canonical_id, for the carrier);
//  * a received 10010 or 10020 is put into the game's multiplayer-event list as 10010 (0x7AB540), so the game's own
//    listeners play it; the tolls below (PTDE's own listener) are not used.
// Each game keeps its own rule, and nobody hears a ring twice.
constexpr int kBlighttownEvent = 10020;  // ours: no map script of the game triggers or waits for it (PTDE)
constexpr int kBellEvent = 10010;        // the game's: the Parish's bell, and Remastered's Quelaag bell too
constexpr int kQuelaagLever = 11400201;  // the ObjAct flag of the bell's lever (m14_00 event 11400200 waits for it)
constexpr int kQuelaagBell = 11400200;   // the event's end (after its cutscene), in case the lever's flag never came
constexpr int kBellEntity = 1401110;     // o4560 in m14_00: the bell with its lever
// The bell's own toll in Blighttown's sound bank (frpg_m14.fev: o456000001, a ring of about two seconds; o456000002 is
// a short knock). The Parish's toll (o130300002, frpg_m10.fev) is not loaded in Blighttown: played there, it is silent.
constexpr int kBellSound = 456000001;
constexpr int kBlighttown = 0x0E000000;  // m14_00 (area << 24 | block << 16)

// Event command 2010[02] Play SE (0xBBFD6F): stdcall 0xD6EA70([0x137D790], entity, sound type, sound id), ret 0x10;
// type 3 is an object's sound. Remastered: 0x482860(rcx [0x1C7B1B0], edx entity, r8d type, r9d id).
constexpr uintptr_t kPlaySe = 0x482860;      // PTDE 0x00D6EA70
constexpr uintptr_t kSoundMan = 0x1C7B1B0;   // PTDE 0x0137D790
// Event command 2003[16] Trigger Multiplayer Event (0xBC1F6E): 0xFA0D50 with the id in eax. Remastered: 0x7AB6B0
// (ecx = id) from the command at 0x7D0E93; it is a request to FromSoftware's server (0x7AB620), which PTC captures and
// carries (online-extras-design.md).
constexpr uintptr_t kTriggerEvent = 0x7AB6B0;  // PTDE 0x00FA0D50
// The game's multiplayer-event list (EventMeddle database, [FrpgNetMan]+0xB78; PTDE +0xB50) and its add of a received
// id (0x7AB540(db, id); PTDE 0xFA0E60), which the event condition IF Multiplayer Event (0x7AB6D0) reads.
constexpr uintptr_t kNetManVar = 0x1C8A9A0;    // PTDE 0x0137E204
constexpr uintptr_t kEventDb = 0xB78;          // PTDE 0xB50
constexpr uintptr_t kAddReceived = 0x7AB540;   // PTDE 0xFA0E60

volatile LONG g_send = 0;          // an event id to send from the tick
ULONGLONG g_last_sent = 0;         // one toll a ring: the lever's flag and the event's end both come
ULONGLONG g_quelaag_at = 0;        // Remastered: our lever's flag, which comes just before the game's 10010
ULONGLONG g_tolls[3] = {};         // when to play the next tolls (0 = none)
volatile LONG g_test_entity = 0, g_test_sound = 0;  // diagnostics: a sound to play from the tick

bool call_play(int entity, int sound) {
    uintptr_t man = 0;
    if (!read_ptr(va(kSoundMan), &man) || !man) return false;
    __try {
        reinterpret_cast<void (*)(uintptr_t, int, int, int)>(va(kPlaySe))(man, entity, 3, sound);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

void call_trigger(int id) {
    __try {
        reinterpret_cast<void (*)(int)>(va(kTriggerEvent))(id);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// A received ring into the game's multiplayer-event list, as a server push would put it (Remastered).
bool inject(int id) {
    uintptr_t man = 0, db = 0;
    if (!read_ptr(va(kNetManVar), &man) || !man || !read_ptr(man + kEventDb, &db) || !db) return false;
    __try {
        reinterpret_cast<void (*)(uintptr_t, int)>(va(kAddReceived))(db, id);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

}  // namespace

void flag_set_here(int id, bool on) {
    if (!on || (id != kQuelaagLever && id != kQuelaagBell)) return;
    const ULONGLONG now = GetTickCount64();
    if (id == kQuelaagLever) g_quelaag_at = now;
    if (g_last_sent && now - g_last_sent < 120000) return;
    g_last_sent = now;
    // Remastered: the game's own event sends 10010 for it (D30); nothing of ours goes out.
    LOG_INFO("[coop] The bell in Quelaag's Domain was rung here (flag %d): the game sends its toll (10010; 10020 to "
             "Prepare to Die Edition players)", id);
}

int canonical_id(int id) {
    if (id != kBellEvent) return id;
    // Remastered's Quelaag bell sends the Parish's id: told by its lever's flag just before (11400201 is the
    // condition of the event's Trigger Multiplayer Event) or by the map the event runs in.
    const int map = game::player() ? game::map_id() : -1;
    const bool quelaag = (g_quelaag_at && GetTickCount64() - g_quelaag_at < 10000) || (map & 0xFFFF0000) == kBlighttown;
    return quelaag ? kBlighttownEvent : kBellEvent;
}

void received(int id) {
    if (id == kBellEvent || id == kBlighttownEvent) {
        // Remastered: the game's own listeners (m10_01 11015170, m14_00 11415170) toll it by Remastered's rule.
        const bool ok = inject(kBellEvent);
        LOG_INFO("[coop] A Bell of Awakening was rung in another player's world (%d): %s", id,
                 ok ? "the game's own listeners toll it (10010)" : "it could not be put into the game's list");
        return;
    }
    if (id != kBlighttownEvent) return;
    const int map = game::player() ? game::map_id() : -1;
    if ((map & 0xFFFF0000) != kBlighttown) {
        LOG_INFO("[coop] The bell in Quelaag's Domain was rung in another player's world; not heard here (we are not "
                 "in Blighttown)");
        return;
    }
    // As the Parish's listener: a toll now, then two more 0.5 to 2 s apart.
    const ULONGLONG now = GetTickCount64();
    g_tolls[0] = now;
    g_tolls[1] = now + 500 + static_cast<ULONGLONG>(std::rand() % 1501);
    g_tolls[2] = g_tolls[1] + 500 + static_cast<ULONGLONG>(std::rand() % 1501);
    LOG_INFO("[coop] The bell in Quelaag's Domain was rung in another player's world: it tolls here (we are in "
             "Blighttown)");
}

void tick() {
    const LONG id = InterlockedExchange(&g_send, 0);
    if (id) call_trigger(id);  // send_event only (diagnostics): flag_set_here sends nothing on Remastered
    const LONG test = InterlockedExchange(&g_test_sound, 0);
    if (test) {
        const bool ok = call_play(static_cast<int>(g_test_entity), static_cast<int>(test));
        LOG_INFO("[coop] bellsound: sound %ld on entity %ld %s", test, g_test_entity, ok ? "played" : "could not be played");
    }
    const ULONGLONG now = GetTickCount64();
    for (ULONGLONG& t : g_tolls) {
        if (!t || now < t) continue;
        t = 0;
        if (game::loading() || !game::player()) continue;
        if (!call_play(kBellEntity, kBellSound)) LOG_INFO("[coop] The bell's toll could not be played");
    }
}

bool play_sound(int entity, int sound) {
    InterlockedExchange(&g_test_entity, entity);
    InterlockedExchange(&g_test_sound, sound);
    return true;
}

void send_event(int id) { InterlockedExchange(&g_send, id); }

}  // namespace coop::bells
