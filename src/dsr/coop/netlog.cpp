// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// Remastered port of src/coop/netlog.cpp. What Remastered changes:
// - Remastered has no node network. Its online extras came from FromSoftware's server, which is cut off (D50), and
//   Prepare to Co-op carries them itself (D4): session.cpp's carrier captures the game's relay requests (0x0FF550)
//   and injects the others' items through the databases' push handlers (0x7F96D0 -> 0x7ABB20 / 0x7A4C30 / 0x7B1540
//   / 0x7AF730). The databases' slot 1 is the base class's (0x787C30) on Remastered, so PTDE's per-database receive
//   hooks do not port: the carrier hands each item to extra(), in PTDE's layout (D2), and the lines are PTDE's.
// - The multiplayer event's trigger (PTDE's 2003[16] call 0xBC1F77): our own game's event is seen at the capture
//   (extra, `sent`), so the trigger site (0x7D0E93 on Remastered, bells.cpp's) is not hooked a second time.
// - The game's links (PTDE's node table at 0x1362DCC, read where DSCM reads it): Remastered has none; Prepare to
//   Co-op's own links (D31) are counted instead (link_count: session::linked_nodes()).
// - The search for Prepare to Co-op lobby owners (ptc_game) and the census of the Dark Souls games on Spacewar are
//   left out: every item comes over Prepare to Co-op's own channel from a Prepare to Co-op game, and the Remastered
//   game makes no node search of its own (steam.cpp). The Gravelord guard keeps its rule for the curse's end.
// - Messages, bloodstains, ghosts, curse statues and the Gravelord invitations are pull databases on Remastered
//   (online-extras-design.md section 3). Messages, bloodstains, ghosts and curse statues are carried (pulldb.cpp):
//   ours are logged as sent, the linked games' as they arrive. No Prepare to Co-op game sends a Gravelord invitation:
//   the game's update (0x7C1D60; PTDE 0xF9FA20) sends one only while the player has state effect 185 (0x404580;
//   PTDE 0xDC02C0), the Eye of Death's SpEffect 16, and the mod takes the eye's use before the game's (coop.cpp,
//   2.8.0). So nothing carries them; the invitations' lines stay for completeness.
#include "netlog.h"

#include "bells.h"
#include "game.h"
#include "hook.h"
#include "log.h"
#include "session.h"
#include "vagrants.h"
#include "../../shared/protocol.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <mutex>
#include <set>
#include <string>
#include <tuple>

namespace coop::netlog {

namespace {

using protocol::kDbBloodMessage;
using protocol::kDbBloodStain;
using protocol::kDbColiseumEntrant;
using protocol::kDbEventMeddle;
using protocol::kDbItemVagrant;
using protocol::kDbNitoInvitation;

// Each network database (NS_FRPG::FrpgNet*Db). PTDE took a packet from another player's game in its method table's
// slot 1 (thiscall(db, from, packet); FrpgNetDbPacket: +4 its kind (byte), +8 its data). The event meddle database's
// kind 0 is a multiplayer event: its data's first int is the event's id, which the database keeps for the maps' "IF
// Multiplayer Event". Here, indexed by the carrier's database number (protocol.h NetDb, PTDE's FrpgNetManImp order).
struct DbType {
    const char* name;  // the class, without FrpgNet / Db
    bool each;         // a line for each packet (else counted for the summary)
    const char* what;
};
constexpr DbType kTypes[] = {
    {"Sos", false, "signs"},                                          // kDbSos
    {"Connect", false, "connections"},                                // kDbConnect
    {"WanderingGhost", false, "ghosts"},                              // kDbWanderingGhost
    {"BloodMessage", false, "messages"},                              // kDbBloodMessage
    {"BloodStain", false, "bloodstains"},                             // kDbBloodStain
    {"Bonfire", true, "bonfire kindling"},                            // kDbBonfire
    // Each item holds a player's Steam id (16 hex digits) and every linked game re-sent its list every 20 s on PTDE
    // (the 2026-11-25 logs): summed up, not a line each.
    {"SpiritualStatue", false, "curse statue lists"},                 // kDbSpiritualStatue
    {"EventMeddle", true, "shared event"},                            // kDbEventMeddle
    {"ItemVagrant", true, "vagrant (lost items or humanity passed on)"},  // kDbItemVagrant
    {"ResonanceMagic", true, "miracle resonance ring"},               // kDbResonanceMagic
    // Each linked game's covenant rankings came as a burst of packets after a load (36 lines in the Deck's 2026-11-25
    // evening): summed up.
    {"Ranking", false, "covenant ranking"},                           // kDbRanking
    {"NitoInvitation", true, "Gravelord Servant's invitation (black phantoms)"},  // kDbNitoInvitation
    {"ColiseumEntrant", true, "Oolacile arena entrant"},              // kDbColiseumEntrant
};
constexpr int kTypeCount = sizeof(kTypes) / sizeof(kTypes[0]);
static_assert(kTypeCount == kDbColiseumEntrant + 1, "netlog: one row per NetDb");

// The multiplayer events the maps use (every 2003[16] Trigger Multiplayer Event of PTDE's map scripts), and ours.
const char* event_name(int id) {
    switch (id) {
        case 10010:
            return "the Undead Parish's Bell of Awakening (heard in the Undead Burg and Parish: m10_01 event 11015170)";
        case 10020:
            return "the Bell of Awakening in Quelaag's Domain (Prepare to Co-op's: heard in Blighttown, bells.cpp)";
        default:
            return "an event no map listens for";
    }
}

bool g_on = false;
volatile LONG g_map = -1;  // the local player's map (tick), for the lines
volatile LONG g_since[kTypeCount] = {};  // since the last summary
volatile LONG g_total[kTypeCount] = {};
volatile LONG g_lines = 0;
constexpr LONG kMaxLines = 600;  // a session's lines of each-packet kinds, all together
ULONGLONG g_next_summary = 0;

bool line_ok() { return InterlockedIncrement(&g_lines) <= kMaxLines; }

// The games re-send what they hold every few seconds (each node's curse statues came every 20 s, 2026-11-25): an item
// has its line once (its kind and first data words).
std::mutex g_seen_lock;
std::set<std::tuple<int, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t>> g_seen;

bool first_time(int n, uint8_t kind, const uint32_t* w) {
    std::lock_guard<std::mutex> lock(g_seen_lock);
    if (g_seen.size() > 4096) return false;
    return g_seen.insert(std::make_tuple(n, static_cast<uint32_t>(kind), w[0], w[1], w[2], w[3])).second;
}

void map_text(char* out, size_t n) {
    const LONG m = g_map;
    if (m < 0) {
        std::snprintf(out, n, "no map");
    } else {
        std::snprintf(out, n, "in m%02u_%02u", static_cast<unsigned>((m >> 24) & 0xFF),
                      static_cast<unsigned>((m >> 16) & 0xFF));
    }
}

volatile LONG g_trace_left = 0;
std::mutex g_trace_lock;
std::set<std::string> g_traced;

// The sender of an item, as its Steam id. PTDE read it from the link the packet came on ([from+0x10], the peer-to-peer
// link's id as hex text); here the carrier knows it.
std::string sender_text(uint64_t peer) {
    char b[40];
    std::snprintf(b, sizeof(b), "[%016llx]", static_cast<unsigned long long>(peer));
    return b;
}

void trace_packet(int n, uint64_t peer, uint8_t kind, const uint8_t* data, size_t size) {
    if (g_trace_left <= 0 || !data) return;
    uint8_t raw[64] = {};
    std::memcpy(raw, data, size < sizeof(raw) ? size : sizeof(raw));
    char hex[200] = "", text[70] = "";
    for (int i = 0; i < 64; ++i) {
        std::snprintf(hex + 2 * i + i / 4, sizeof(hex) - 2 * i - i / 4, "%02x%s", raw[i], i % 4 == 3 ? " " : "");
        text[i] = raw[i] >= 0x20 && raw[i] < 0x7F ? static_cast<char>(raw[i]) : '.';
    }
    const std::string sender = sender_text(peer);
    {
        std::lock_guard<std::mutex> lock(g_trace_lock);
        if (!g_traced.insert(std::string(reinterpret_cast<char*>(raw), 64) + sender).second || g_traced.size() > 4096) {
            return;
        }
    }
    if (InterlockedDecrement(&g_trace_left) < 0) return;
    LOG_INFO("[diag] msgtrace %s kind %u from %s: %s |%s|", kTypes[n].name, kind, sender.c_str(), hex, text);
}

void note(int n, uint64_t peer, uint8_t kind, const uint8_t* data, size_t size) {
    uint32_t w[8] = {};
    if (data) std::memcpy(w, data, size < sizeof(w) ? size : sizeof(w));
    if (n == kDbEventMeddle && kind == 0) bells::received(static_cast<int>(w[0]));  // the Blighttown bell (bells.cpp)
    // A Gravelord Servant's invitation (2.8.0): the game's own curse on the worlds it is linked with; ours is
    // cursed for CurseMinutes (session.cpp, NG+ or not).
    // Kind 1 only: kind 2 is the curse's end ("Disasters are gone"), and starting a curse on it cursed a world that never
    // got the curse (Grok review 43c336cd).
    if (n == kDbNitoInvitation && kind == 1) session::gravelord_invitation();
    if (g_trace_left > 0 && (n == kDbBloodMessage || n == kDbBloodStain)) trace_packet(n, peer, kind, data, size);
    if (!g_on) return;
    InterlockedIncrement(&g_since[n]);
    const LONG total = InterlockedIncrement(&g_total[n]);
    const DbType& t = kTypes[n];
    const bool fresh = first_time(n, kind, w);
    if (!t.each && total > 3) return;
    if (t.each && !fresh) return;
    if (!line_ok()) return;
    char where[24];
    map_text(where, sizeof(where));
    if (n == kDbEventMeddle && kind == 0) {
        LOG_INFO("[net] Shared event %d arrived from a linked player: %s; we are %s", static_cast<int>(w[0]),
                 event_name(static_cast<int>(w[0])), where);
        return;
    }
    // A vagrant: PTDE's kind 2 (the carrier may give Remastered's relay kind, 3); 32 bytes in PTDE's layout either way.
    if (n == kDbItemVagrant && (kind == 2 || kind == 3) && size >= vagrants::kPtdeDataSize) {
        // A vagrant (FrpgNetItemVagrantDb, PTDE kind 2: 0xBD3720 -> 0xBD36A0 -> 0xBD2CC0 adds it to our list;
        // vagrants.cpp): where it was lost (x, y, z, facing), the map's index in bits 20-27 of the next word, the item
        // twice (category in the top 4 bits; goods 350 is the game's humanity vagrant), then its count (bits 0-9) and
        // the number of games it has passed through (bits 20-29).
        float f[4];
        std::memcpy(f, w, sizeof(f));
        const bool humanity = w[6] == 0x4000015E;
        char item[48];
        if (humanity) {
            std::snprintf(item, sizeof(item), "lost humanity");
        } else {
            static const char* const kCat[] = {"weapon", "armor", "ring", "?", "goods"};
            const unsigned cat = w[6] >> 28;
            std::snprintf(item, sizeof(item), "%u x %s %u", w[7] & 0x3FF, cat < 5 ? kCat[cat] : "?", w[6] & 0x0FFFFFFF);
        }
        LOG_INFO("[net] Arrived: a vagrant (%s, lost in map index %u at (%.1f, %.1f, %.1f), through %u game(s) so far) "
                 "passed on by a linked game; we are %s (%d held now)", item, (w[4] >> 20) & 0xFF, f[0], f[1], f[2],
                 (w[7] >> 20) & 0x3FF, where, vagrants::held() + 1);
        return;
    }
    LOG_INFO("[net] %s %s: a %s packet (kind %u, from %s, data %08X %08X %08X %08X); we are %s",
             t.each ? "Arrived:" : "First packets of", t.what, t.name, kind, sender_text(peer).c_str(), w[0], w[1],
             w[2], w[3], where);
}

// 16 hex digits, as the game writes a Steam id (ASCII in a Gravelord invitation's data); 0 if not.
uint64_t hex_id(const char* s) {
    uint64_t v = 0;
    for (int i = 0; i < 16; ++i) {
        const unsigned c = static_cast<unsigned char>(s[i]);
        const int d = c >= '0' && c <= '9' ? static_cast<int>(c - '0')
                      : c >= 'a' && c <= 'f' ? static_cast<int>(c - 'a' + 10)
                      : c >= 'A' && c <= 'F' ? static_cast<int>(c - 'A' + 10) : -1;
        if (d < 0) return 0;
        v = v << 4 | static_cast<uint64_t>(d);
    }
    return v;
}

// A Gravelord Servant's invitation (FrpgNetNitoInvitationDb: kind 1 its curse, with the Servant's Steam id as text in
// the data; kind 2 its end, "Disasters are gone after the defeat of the Gravelord Servant", 141210) counts only from a
// Prepare to Co-op player's game, judged by the connection it came on, never by the id its data names: a game can
// write any id there. On PTDE every game the network linked us with sent them, and an unmodded game on Spacewar,
// "[BOT]Queen", sent one about every minute (2026-11-29): the game showed "Gravelord Servant is spreading disasters of
// the Eyes of Death" (141200), 2.8.0 cursed the world for 10 minutes on top, and the game lifted its own disasters at
// kind 2 a minute later. The user asked for the outside players' curses to stay out. On Remastered every item comes
// over Prepare to Co-op's own channel from a Prepare to Co-op game (its sender `peer`), so only the rule for the end
// is left: a kind 2 counts only from a game whose kind 1 we took. One whose kind 1 never came would otherwise reach
// the game, which lifts the disasters it has and says so to a world that had none of that player's.
std::mutex g_nito_lock;
std::set<uint64_t> g_nito_cursers;

bool gravelord_kept(uint64_t peer, uint8_t kind, const uint8_t* data, size_t size) {
    if (peer) {
        std::lock_guard<std::mutex> lock(g_nito_lock);
        if (kind == 1) {
            g_nito_cursers.insert(peer);
            return true;
        }
        if (kind != 2 || g_nito_cursers.erase(peer)) return true;
        static int ends = 0;
        if (++ends <= 10) {
            LOG_INFO("[net] A Gravelord Servant's end of disasters from %016llx, whose curse we did not take: left out",
                     static_cast<unsigned long long>(peer));
        }
        return false;
    }
    static int lines = 0;
    static LONG dropped = 0;
    const LONG n = InterlockedIncrement(&dropped);
    if (++lines <= 10 || n % 50 == 0) {
        // The Servant its data names (kind 1), for the log only.
        char named[17] = {};
        if (kind == 1 && data && size >= 16) std::memcpy(named, data, 16);
        LOG_INFO("[net] A Gravelord Servant's invitation (kind %u) from no known game (naming %016llx): left out, no "
                 "curse (%ld so far)", kind, static_cast<unsigned long long>(hex_id(named)), static_cast<long>(n));
    }
    return false;
}

// Our own game's items (the carrier's capture): PTDE logged the multiplayer event's trigger (2003[16]: the event
// command handed a packet with the id to every linked player's game); the others are counted only (a vagrant handed
// off has its line from vagrants.cpp).
void note_sent(int n, uint8_t kind, const uint8_t* data, size_t size) {
    if (!g_on || n != kDbEventMeddle || kind != 0 || !data || size < 4 || !line_ok()) return;
    int id = 0;
    std::memcpy(&id, data, 4);
    char where[24];
    map_text(where, sizeof(where));
    LOG_INFO("[net] This game sent shared event %d to its linked players: %s; we are %s", id, event_name(id), where);
}

std::string links_text() {
    return std::to_string(link_count()) + " other game(s) (Prepare to Co-op's links)";
}

// EMEVD 3[09] IF Multiplayer Event (PTDE 0xBB6170 -> 0xFA0AA0): the condition 0x7E1100 calls 0x7AB6D0 (ecx the id),
// true while the event database holds that id ready (item +0xC set; PTDE +8); 0x7E0FD0 asks it the same way. Each true
// is one run of the map event waiting for it: on 10010 m10_01 event 11015170 and Blighttown's 11415170 toll the bell
// three times, then restart. Logged, so a test sees the bell toll here, and how often, whichever way the event came.
constexpr uintptr_t kEventCheck = 0x7AB6D0;      // PTDE 0x00FA0AA0
constexpr uintptr_t kEventCheckSite = 0x7E110C;  // PTDE 0x00BB6177
constexpr uintptr_t kEventCheckSite2 = 0x7E1028;
using EventCheckFn = bool (*)(int);
EventCheckFn g_event_check = nullptr;

void note_event_heard(int id) {
    static LONG lines = 0;
    if (!g_on || InterlockedIncrement(&lines) > 100) return;
    char where[24];
    map_text(where, sizeof(where));
    const char* what = id == 10010 ? "the bell tolls here (m10_01 event 11015170 or Blighttown's 11415170, three tolls)"
                                   : "the map event waiting for it runs";
    LOG_INFO("[net] Our game's map script took shared event %d: %s; we are %s", id, what, where);
}

bool hk_event_check(int id) {
    const bool ready = g_event_check(id);
    if (ready) note_event_heard(id);
    return ready;
}

}  // namespace

void install(bool on) {
    g_on = on;
    if (!on) {
        LOG_INFO("[net] NetworkEventLog: off (the online extras' carrier still hands the bells their events)");
        return;
    }
    uintptr_t old = 0;
    if (redirect_call(kEventCheckSite, kEventCheck, reinterpret_cast<const void*>(&hk_event_check), &old)) {
        g_event_check = reinterpret_cast<EventCheckFn>(old);
        if (!redirect_call(kEventCheckSite2, kEventCheck, reinterpret_cast<const void*>(&hk_event_check))) {
            LOG_ERROR("[net] NetworkEventLog: the map scripts' second multiplayer event check does not match this "
                      "build");
        }
    } else {
        LOG_ERROR("[net] NetworkEventLog: the map scripts' multiplayer event check does not match this build (%s); a "
                  "bell tolling here is not logged", last_error());
    }
    LOG_INFO("[net] NetworkEventLog: the online extras other Prepare to Co-op players' games send are logged as they "
             "arrive (bells, vagrants, miracle resonance, Gravelord, bonfire kindling, arena each, the rest summed up "
             "every 5 minutes; on Remastered as Prepare to Co-op carries them)");
}

bool extra(bool sent, int db, int kind, const uint8_t* data, size_t size, uint64_t peer) {
    if (db < 0 || db >= kTypeCount) return true;
    const uint8_t k = static_cast<uint8_t>(kind);
    if (sent) {
        __try {
            note_sent(db, k, data, size);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
        return true;
    }
    if (db == kDbNitoInvitation) {
        bool kept = true;
        __try {
            kept = gravelord_kept(peer, k, data, size);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
        if (!kept) return false;
    }
    __try {
        note(db, peer, k, data, size);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return true;
}

void trace_messages(int lines) { InterlockedExchange(&g_trace_left, lines); }

// PTDE: the game's node table's count less our own node. Remastered: Prepare to Co-op's links (D31): our session's
// players of either game, not ourselves (session::linked_nodes; the lobby-search neighbours are not among them yet).
int link_count() { return static_cast<int>(session::linked_nodes().size()); }

void tick() {
    const ULONGLONG now = GetTickCount64();
    if (!g_on) return;
    InterlockedExchange(&g_map, game::player() ? game::map_id() : -1);
    if (!g_next_summary) g_next_summary = now + 300000;
    if (now < g_next_summary) return;
    g_next_summary = now + 300000;
    std::string s;
    for (int i = 0; i < kTypeCount; ++i) {
        const LONG n = InterlockedExchange(&g_since[i], 0);
        if (!n) continue;
        char b[96];
        std::snprintf(b, sizeof(b), "%s%s %ld", s.empty() ? "" : ", ", kTypes[i].what, n);
        s += b;
    }
    const std::string links = links_text();
    const int held = vagrants::held();
    if (s.empty()) {
        LOG_INFO("[net] Last 5 minutes: nothing arrived from other players' games; linked now with %s; vagrants held: %d",
                 links.c_str(), held);
    } else {
        LOG_INFO("[net] Last 5 minutes from other players' games: %s; linked now with %s; vagrants held: %d", s.c_str(),
                 links.c_str(), held);
    }
}

void lobby_data(uint64_t, const char*, const char*) {
    // The three neighbours the game advertises are no longer logged (PTDE's watch_links read all of its links).
}

void search_distance(int value) {
    static int last = -100;
    if (!g_on || value == last) return;
    last = value;
    static const char* const kNames[] = {"close", "default (same region)", "far", "worldwide"};
    LOG_INFO("[net] The game searches for other players at Steam's distance \"%s\" (%d)",
             value >= 0 && value <= 3 ? kNames[value] : "?", value);
}

}  // namespace coop::netlog
