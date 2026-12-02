// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#include "netlog.h"

#include "bells.h"
#include "game.h"
#include "hook.h"
#include "log.h"
#include "session.h"
#include "steam.h"
#include "vagrants.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <tuple>
#include <string>
#include <vector>

namespace coop::netlog {

namespace {

// Each network database (NS_FRPG::FrpgNet*Db) takes a packet from another player's game in its method table's slot 1
// (thiscall(db, from, packet), ret 8; the base class's FrpgNetDb::0xBEB270 only gives the packet back). A packet
// (FrpgNetDbPacket, method table 0x11D6FE0): +4 its kind (byte), +8 its data. The event meddle database's kind 0 is a
// multiplayer event: its data's first int is the event's id, which the database keeps for the maps' "IF Multiplayer
// Event" (0xFA10A0 -> 0xFA0E60).
struct DbType {
    const char* name;   // the class, without FrpgNet / Db
    uint32_t vtable;    // its method table
    uint32_t receive;   // slot 1 as the game has it
    bool each;          // a line for each packet (else counted for the summary)
    const char* what;
};
constexpr DbType kTypes[] = {
    {"EventMeddle", 0x011D9658, 0x00FA10A0, true, "shared event"},
    {"ItemVagrant", 0x011D9A90, 0x00BD3720, true, "vagrant (lost items or humanity passed on)"},
    {"ResonanceMagic", 0x011D9C54, 0x00BD1EA0, true, "miracle resonance ring"},
    // Each item holds a player's Steam id (16 hex digits) and every linked game re-sends its list every 20 s (the
    // 2026-11-25 logs): summed up, not a line each.
    {"SpiritualStatue", 0x011D94D0, 0x00BD7020, false, "curse statue lists"},
    {"NitoInvitation", 0x011DC538, 0x00FA0210, true, "Gravelord Servant's invitation (black phantoms)"},
    {"Bonfire", 0x011D9178, 0x00BD8F90, true, "bonfire kindling"},
    {"ColiseumEntrant", 0x011DC710, 0x00BC7C90, true, "Oolacile arena entrant"},
    // Each linked game's covenant rankings come as a burst of packets after a load (36 lines in the Deck's 2026-11-25
    // evening): summed up.
    {"Ranking", 0x011D9ED8, 0x00BCF040, false, "covenant ranking"},
    {"BloodMessage", 0x011D8DE8, 0x00BDDF30, false, "messages"},
    {"BloodStain", 0x011D8F98, 0x00BDB540, false, "bloodstains"},
    {"WanderingGhost", 0x011D8910, 0x00BE1080, false, "ghosts"},
    {"Sos", 0x011D6FE8, 0x00BEEA60, false, "signs"},
    {"Node", 0x011D8714, 0x00BE25B0, false, "node lists"},
    {"Connect", 0x011D78EC, 0x00BE71E0, false, "connections"},
};
constexpr int kTypeCount = sizeof(kTypes) / sizeof(kTypes[0]);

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
uint32_t g_receive[kTypeCount] = {};
volatile LONG g_since[kTypeCount] = {};  // since the last summary
volatile LONG g_since_remastered = 0;    // of them, from Remastered games (D77, extra_arrived)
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

bool read_wide(uint32_t addr, wchar_t* out, int n);

volatile LONG g_trace_left = 0;
std::mutex g_trace_lock;
std::set<std::string> g_traced;

uint64_t sender_id(uint32_t from);  // below

// The sender of a packet, as its Steam id (sender_id).
std::string sender_text(uint32_t from) {
    char b[40];
    std::snprintf(b, sizeof(b), "[%016llx]", static_cast<unsigned long long>(sender_id(from)));
    return b;
}

void trace_packet(int n, uint32_t from, uint8_t kind, uint32_t data) {
    if (g_trace_left <= 0 || !data) return;
    uint8_t raw[64] = {};
    for (int i = 0; i < 64; i += 4) {
        uint32_t v = 0;
        read32(data + i, &v);
        std::memcpy(raw + i, &v, 4);
    }
    char hex[200] = "", text[70] = "";
    for (int i = 0; i < 64; ++i) {
        std::snprintf(hex + 2 * i + i / 4, sizeof(hex) - 2 * i - i / 4, "%02x%s", raw[i], i % 4 == 3 ? " " : "");
        text[i] = raw[i] >= 0x20 && raw[i] < 0x7F ? static_cast<char>(raw[i]) : '.';
    }
    const std::string sender = sender_text(from);
    {
        std::lock_guard<std::mutex> lock(g_trace_lock);
        if (!g_traced.insert(std::string(reinterpret_cast<char*>(raw), 64) + sender).second || g_traced.size() > 4096) {
            return;
        }
    }
    if (InterlockedDecrement(&g_trace_left) < 0) return;
    LOG_INFO("[diag] msgtrace %s kind %u from %08X %s: %s |%s|", kTypes[n].name, kind, from, sender.c_str(), hex, text);
}

void note(int n, uint32_t from, uint32_t packet) {
    uint8_t kind = 0xFF;
    uint32_t data = 0, w[8] = {};
    if (packet) {
        read8(packet + 4, &kind);
        read32(packet + 8, &data);
        if (data) {
            for (int i = 0; i < 8; ++i) read32(data + 4 * i, &w[i]);
        }
    }
    if (n == 0 && kind == 0) bells::received(static_cast<int>(w[0]));  // the Blighttown bell (bells.cpp)
    // A Gravelord Servant's invitation (2.8.0): the game's own curse on the worlds it is linked with; ours is
    // cursed for CurseMinutes (session.cpp, NG+ or not).
    // Kind 1 only: kind 2 is the curse's end ("Disasters are gone"), and starting a curse on it cursed a world that never
    // got the curse (Grok review 43c336cd).
    if (std::strcmp(kTypes[n].name, "NitoInvitation") == 0 && kind == 1) session::gravelord_invitation();
    if (g_trace_left > 0 && (std::strcmp(kTypes[n].name, "BloodMessage") == 0 ||
                             std::strcmp(kTypes[n].name, "BloodStain") == 0)) {
        trace_packet(n, from, kind, data);
    }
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
    if (n == 0 && kind == 0) {
        LOG_INFO("[net] Shared event %d arrived from a linked player: %s; we are %s", static_cast<int>(w[0]),
                 event_name(static_cast<int>(w[0])), where);
        return;
    }
    if (n == 1 && kind == 2) {
        // A vagrant (FrpgNetItemVagrantDb, kind 2: 0xBD3720 -> 0xBD36A0 -> 0xBD2CC0 adds it to our list; vagrants.cpp):
        // where it was lost (x, y, z, facing), the map's index in bits 20-27 of the next word, the item twice (category
        // in the top 4 bits; goods 350 is the game's humanity vagrant), then its count (bits 0-9) and the number of
        // games it has passed through (bits 20-29).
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
    LOG_INFO("[net] %s %s: a %s packet (kind %u, from %08X, data %08X %08X %08X %08X); we are %s",
             t.each ? "Arrived:" : "First packets of", t.what, t.name, kind, from, w[0], w[1], w[2], w[3], where);
}

using ReceiveFn = void*(__fastcall*)(void* db, void* edx, void* from, void* packet);

bool ptc_game(uint64_t id);  // below: a Prepare to Co-op lobby owner found in the last 15 minutes

// 16 hex digits, as the game writes a Steam id (UTF-16 in a node, ASCII in a Gravelord invitation's data); 0 if not.
template <typename C>
uint64_t hex_id(const C* s) {
    uint64_t v = 0;
    for (int i = 0; i < 16; ++i) {
        const unsigned c = static_cast<unsigned>(s[i]);
        const int d = c >= '0' && c <= '9' ? static_cast<int>(c - '0')
                      : c >= 'a' && c <= 'f' ? static_cast<int>(c - 'a' + 10)
                      : c >= 'A' && c <= 'F' ? static_cast<int>(c - 'A' + 10) : -1;
        if (d < 0) return 0;
        v = v << 4 | static_cast<uint64_t>(d);
    }
    return v;
}

// The Steam id of a packet's sender, 0 if none reads. The handler's `from` is the link the packet came on (one per
// linked game and database), and [from+0x10] is that game's Steam id as 16 hex digits of ASCII: the id of the
// peer-to-peer link itself, the same id as the link's node in the game's link table (0x1362DCC, whose ids come from
// Steam's connections), not anything the packet says. 2026-11-30: on Connect, Node, Sos, BloodMessage and
// SpiritualStatue packets from three linked games it named each one's node. The node path read before
// ([from+0xC]+0xC -> +0x30) gave 0 or the wrong text.
uint64_t sender_id(uint32_t from) {
    uint32_t text = 0, w[4] = {};
    if (!from || !read32(from + 0x10, &text) || !text) return 0;
    for (int i = 0; i < 4; ++i) {
        if (!read32(text + 4 * i, &w[i])) return 0;
    }
    char id[17] = {};
    std::memcpy(id, w, 16);
    return hex_id(id);
}

// A Gravelord Servant's invitation (FrpgNetNitoInvitationDb: kind 1 its curse, with the Servant's Steam id as text in
// the data; kind 2 its end, "Disasters are gone after the defeat of the Gravelord Servant", 141210) counts only from a
// Prepare to Co-op player's game, judged by the connection it came on (sender_id), never by the id its data names: a
// game can write any id there. Every game the network links us with sends them, and an unmodded game on Spacewar,
// "[BOT]Queen", sent one about every minute (2026-11-29: the Deck, this PC and the 5600x3d all took them): the game
// showed "Gravelord Servant is spreading disasters of the Eyes of Death" (141200), 2.8.0 cursed the world for 10
// minutes on top, and the game lifted its own disasters at kind 2 a minute later. The user asked for the outside
// players' curses to stay out. An invitation from any other game is given back unread, as the database base class
// gives back a packet it does not take (0xBEB270).
// The games whose kind 1 we took: a kind 2 (the end) counts only from one of them. One whose kind 1 was left out (sent
// before its game was found as a Prepare to Co-op lobby owner, a search every 60 s) or never came would otherwise reach
// the game, which lifts the disasters it has and says so to a world that had none of that player's.
std::mutex g_nito_lock;
std::set<uint64_t> g_nito_cursers;

bool gravelord_kept(uint32_t from, uint32_t packet) {
    const uint64_t id = sender_id(from);
    uint8_t kind = 0xFF;
    read8(packet + 4, &kind);
    if (id && ptc_game(id)) {
        std::lock_guard<std::mutex> lock(g_nito_lock);
        if (kind == 1) {
            g_nito_cursers.insert(id);
            return true;
        }
        if (kind != 2 || g_nito_cursers.erase(id)) return true;
        static int ends = 0;
        if (++ends <= 10) {
            LOG_INFO("[net] A Gravelord Servant's end of disasters from %016llx, whose curse we did not take: left out",
                     static_cast<unsigned long long>(id));
        }
        return false;
    }
    static int lines = 0;
    static LONG dropped = 0;
    const LONG n = InterlockedIncrement(&dropped);
    if (++lines <= 10 || n % 50 == 0) {
        // The Servant its data names (kind 1), for the log only.
        uint32_t data = 0, w[4] = {};
        char named[17] = {};
        if (kind == 1 && read32(packet + 8, &data) && data) {
            for (int i = 0; i < 4; ++i) read32(data + 4 * i, &w[i]);
            std::memcpy(named, w, 16);
        }
        LOG_INFO("[net] A Gravelord Servant's invitation (kind %u) from %016llx (naming %016llx), not a Prepare to "
                 "Co-op game: left out, no curse (%ld so far)", kind, static_cast<unsigned long long>(id),
                 static_cast<unsigned long long>(hex_id(named)), static_cast<long>(n));
    }
    return false;
}

template <int N>
void* __fastcall hk_receive(void* db, void* edx, void* from, void* packet) {
    const uint32_t f = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(from));
    const uint32_t pk = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(packet));
    if (std::strcmp(kTypes[N].name, "NitoInvitation") == 0 && packet) {
        bool kept = true;
        __try {
            kept = gravelord_kept(f, pk);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
        if (!kept) return packet;
    }
    __try {
        note(N, f, pk);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return reinterpret_cast<ReceiveFn>(g_receive[N])(db, edx, from, packet);
}

template <int N>
void* receive_hook() {
    return reinterpret_cast<void*>(&hk_receive<N>);
}
void* const kHooks[kTypeCount] = {receive_hook<0>(),  receive_hook<1>(),  receive_hook<2>(),  receive_hook<3>(),
                                   receive_hook<4>(),  receive_hook<5>(),  receive_hook<6>(),  receive_hook<7>(),
                                   receive_hook<8>(),  receive_hook<9>(),  receive_hook<10>(), receive_hook<11>(),
                                   receive_hook<12>(), receive_hook<13>()};

// EMEVD 2003[16] Trigger Multiplayer Event (0xBC1F6E): `mov eax, [id]; call 0xFA0D50`, which hands a packet with the
// id to every linked player's game (0xFA0C30, [[0x137E204]+0xB50]).
constexpr uint32_t kTriggerCall = 0x00BC1F77;
constexpr uint32_t kTrigger = 0x00FA0D50;
uint32_t g_trigger = kTrigger;

void __cdecl note_trigger(int id) {
    if (!g_on || !line_ok()) return;
    char where[24];
    map_text(where, sizeof(where));
    LOG_INFO("[net] This game sent shared event %d to its linked players: %s; we are %s", id, event_name(id), where);
}

__declspec(naked) void hk_trigger() {
    __asm {
        pushad
        push eax
        call note_trigger
        add esp, 4
        popad
        jmp dword ptr [g_trigger]
    }
}

// EMEVD 3[09] IF Multiplayer Event: the condition (0xBB6170, its vtable slot at 0x11DD9A0) calls 0xFA0AA0 with the id
// in edi, true while the event database holds that id ready (+8 set). An item, ours or a linked game's (0xFA0E60),
// lives for two of the database's ticks (0xFA0B90): the first sets +8, the second takes it away. Each true is one run
// of the map event waiting for it: the Undead Parish's bell, m10_01 event 11015170, tolls three times on it, then
// restarts. Logged, so a test sees the bell toll here, and how often, whichever way the event came.
constexpr uint32_t kEventCheckCall = 0x00BB6177;
constexpr uint32_t kEventCheck = 0x00FA0AA0;
uint32_t g_event_check = kEventCheck;

void __cdecl note_event_heard(int id) {
    static LONG lines = 0;
    if (!g_on || InterlockedIncrement(&lines) > 100) return;
    char where[24];
    map_text(where, sizeof(where));
    const char* what = id == 10010 ? "the Undead Parish's bell tolls here (m10_01 event 11015170, three tolls)"
                                   : "the map event waiting for it runs";
    LOG_INFO("[net] Our game's map script took shared event %d: %s; we are %s", id, what, where);
}

__declspec(naked) void hk_event_check() {
    __asm {
        call dword ptr [g_event_check]
        test al, al
        jz done
        pushad
        push edi
        call note_event_heard
        add esp, 4
        popad
    done:
        ret
    }
}

// The game's lobbies hold Steam ids as two "I<int64>" halves of the id's hex text: its owner in 2000000E + 2000000F,
// three of its links in 20000015 + 20000017, 20000018 + 20000019 and 2000001A + 2000001B. Those three are only the
// ones it advertises (its node has up to 20 links, read below); up to 2026-11-25 they were logged as "the game's
// links", which looked like a limit of three.
std::string id_half(const std::string& v) {
    if (v.size() < 2 || v[0] != 'I') return std::string();
    const long long x = _strtoi64(v.c_str() + 1, nullptr, 10);
    std::string s;
    for (int i = 0; i < 8; ++i) {
        const char c = static_cast<char>((x >> (8 * i)) & 0xFF);
        if (!c) break;
        s.push_back(c);
    }
    return s;
}

// ---------------------------------------------------------------- the game's links (its node's table)
// Read where DSCM reads them (metal-crow's DaS-PC-MPChan, the same addresses in this exe): the count with our own node
// at 0x1362DD0, the first node at [0x1362DCC] (each: +0 the next, +0xC its player: +0x30 the name, +0xC -> +0x30 the
// Steam id as UTF-16 hex), the limit at [[[0x137F838]+0x38]+0x70] (20). On 2026-11-25 a test game had 6 to 8 other
// games there while the lobby advertised 3.
constexpr uint32_t kNodeFirst = 0x01362DCC;
constexpr uint32_t kNodeCount = 0x01362DD0;
constexpr uint32_t kNodeLimit = 0x0137F838;

struct Node {
    uint64_t id = 0;
    std::string name;
};

bool read_wide(uint32_t addr, wchar_t* out, int n) {
    __try {
        std::memcpy(out, reinterpret_cast<const void*>(static_cast<uintptr_t>(addr)), n * sizeof(wchar_t));
        out[n - 1] = 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out[0] = 0;
        return false;
    }
}

int node_limit() {
    uint32_t a = 0, b = 0, v = 0;
    return read32(kNodeLimit, &a) && a && read32(a + 0x38, &b) && b && read32(b + 0x70, &v) && v <= 64
               ? static_cast<int>(v)
               : -1;
}

std::vector<Node> read_nodes() {
    std::vector<Node> out;
    uint32_t count = 0, list = 0, node = 0;
    if (!read32(kNodeCount, &count) || count > 64 || !read32(kNodeFirst, &list) || !list || !read32(list, &node)) {
        return out;
    }
    const uint64_t self = steam::self();
    for (uint32_t i = 0; i < count && node; ++i) {
        uint32_t player = 0, online = 0;
        wchar_t id[24] = {}, name[33] = {};
        if (read32(node + 0xC, &player) && player) {
            read_wide(player + 0x30, name, 33);
            if (read32(player + 0xC, &online) && online) read_wide(online + 0x30, id, 24);
        }
        Node n;
        n.id = std::wcstoull(id, nullptr, 16);
        char utf8[100] = "";
        WideCharToMultiByte(CP_UTF8, 0, name, -1, utf8, sizeof(utf8), nullptr, nullptr);
        n.name = utf8;
        if (n.id && n.id != self) out.push_back(n);
        if (!read32(node, &node)) break;
    }
    return out;
}

// Which of them are Prepare to Co-op players: the owners of the game lobbies with our tag (a search of our own every
// minute; each lobby's owner is in its keys 2000000E + 2000000F). A linked game that is not among them found us from
// a search without the tag: an unmodded game on Spacewar (the community's steam_appid.txt way, DSCM's players), or a
// Prepare to Co-op of another tag.
std::mutex g_ptc_lock;
std::map<uint64_t, ULONGLONG> g_ptc;  // Steam id -> when last found
ULONGLONG g_ptc_searched = 0;

bool ptc_game(uint64_t id) {
    std::lock_guard<std::mutex> lock(g_ptc_lock);
    const auto it = g_ptc.find(id);
    return it != g_ptc.end() && GetTickCount64() - it->second < 15 * 60000;
}
ULONGLONG g_next_ptc_search = 0;
ULONGLONG g_next_census = 0;

uint64_t lobby_owner_key(uint64_t lobby) {
    const std::string id = id_half(steam::lobby_data(lobby, "2000000e")) + id_half(steam::lobby_data(lobby, "2000000f"));
    return id.size() == 16 ? std::strtoull(id.c_str(), nullptr, 16) : 0;
}

void search_ptc() {
    steam::find_lobbies({{"ptdesc_game", session::game_tag()}}, 50, [](std::vector<uint64_t> lobbies) {
        const ULONGLONG t = GetTickCount64();
        std::lock_guard<std::mutex> lock(g_ptc_lock);
        for (uint64_t lobby : lobbies) {
            const uint64_t owner = lobby_owner_key(lobby);
            if (owner) g_ptc[owner] = t;
        }
        g_ptc_searched = t;
    });
}

// Every PTDE game on Spacewar, not only ours (the user, 2026-11-26: would more links bring anything, as DSCM's did?):
// a search with the game's own filter only (its lobbies' keys 1000000c = "I46", 1000000d = "I7"; no tag, so unmodded
// games and other Prepare to Co-op tags come too), next to our tagged one every minute. Its line, when the numbers
// change: how many games there are of each kind and how many of each the game is linked with.
// Steam returns at most 50 lobbies, and on 2026-11-26 one unmodded game held 46 of them (it makes lobbies and never
// leaves them): an owner with three or more is left out of the next search (its 2000000f, the low half of its Steam
// id, not equal), up to four searches, so the games behind it are counted too.
struct Census {
    std::set<uint64_t> lobbies;  // ours left out
    int searches = 0;
    std::set<uint64_t> ours, other_tag, unmodded;  // their owners
    std::map<uint64_t, int> heavy;                 // owners with three or more lobbies: how many
    std::vector<std::string> heavy_low;            // their 2000000f
};
std::mutex g_census_lock;
Census g_census;
bool g_census_new = false;
std::string g_census_last;
int g_census_lines = 0;

void census_search(std::shared_ptr<Census> c, std::vector<std::pair<std::string, std::string>> except) {
    steam::find_lobbies_except(
        {{"1000000c", "I46"}, {"1000000d", "I7"}}, except, 50,
        [c, except](std::vector<uint64_t> lobbies) mutable {
            ++c->searches;
            const std::string tag = session::game_tag();
            const uint64_t me = steam::self();
            std::map<uint64_t, std::pair<int, std::string>> per;  // owner -> lobbies here, its 2000000f
            for (uint64_t lobby : lobbies) {
                const uint64_t owner = lobby_owner_key(lobby);
                if (owner == me) continue;
                c->lobbies.insert(lobby);
                if (!owner) continue;
                auto& o = per[owner];
                ++o.first;
                o.second = steam::lobby_data(lobby, "2000000f");
                const std::string t = steam::lobby_data(lobby, "ptdesc_game");
                (t.empty() ? c->unmodded : t == tag ? c->ours : c->other_tag).insert(owner);
            }
            bool more = false;
            for (const auto& [owner, o] : per) {
                if (o.first < 3 || o.second.empty()) continue;
                c->heavy[owner] += o.first;
                c->heavy_low.push_back(o.second);
                except.emplace_back("2000000f", o.second);
                more = true;
            }
            if (lobbies.size() >= 50 && more && c->searches < 4) return census_search(c, except);
            steam::set_flooding_games(c->heavy_low);
            std::lock_guard<std::mutex> lock(g_census_lock);
            g_census = *c;
            g_census_new = true;
        });
}

void search_all() { census_search(std::make_shared<Census>(), {}); }

void report_census() {
    Census c;
    {
        std::lock_guard<std::mutex> lock(g_census_lock);
        if (!g_census_new) return;
        g_census_new = false;
        c = g_census;
    }
    std::set<uint64_t> linked;
    for (const auto& n : read_nodes()) linked.insert(n.id);
    auto with = [&](const std::set<uint64_t>& ids) {
        int n = 0;
        for (uint64_t id : ids) n += linked.count(id) ? 1 : 0;
        return n;
    };
    std::string heavy;
    for (const auto& [owner, n] : c.heavy) {
        char h[80];
        std::snprintf(h, sizeof(h), "%s%016llx %d", heavy.empty() ? "" : ", ", static_cast<unsigned long long>(owner), n);
        heavy += h;
    }
    char b[600];
    std::snprintf(b, sizeof(b),
                  "%zu game(s) in %d lobbies (the game's own search; %d search(es)): %zu Prepare to Co-op with our tag "
                  "(%d linked with us), %zu Prepare to Co-op with another tag (%d linked), %zu unmodded (%d linked); "
                  "linked with %zu in all",
                  c.ours.size() + c.other_tag.size() + c.unmodded.size(), static_cast<int>(c.lobbies.size()), c.searches,
                  c.ours.size(),
                  with(c.ours), c.other_tag.size(), with(c.other_tag), c.unmodded.size(), with(c.unmodded),
                  linked.size());
    // A line when the games or links change (not each time a flooding game's lobby count moves).
    const std::string key = std::to_string(c.ours.size()) + "/" + std::to_string(with(c.ours)) + "/" +
                            std::to_string(c.other_tag.size()) + "/" + std::to_string(c.unmodded.size()) + "/" +
                            std::to_string(with(c.unmodded)) + "/" + std::to_string(linked.size());
    if (g_census_last == key || g_census_lines >= 300) return;
    g_census_last = key;
    ++g_census_lines;
    LOG_INFO("[net] Dark Souls games on Spacewar now: %s%s%s", b,
             heavy.empty() ? "" : "; games holding many lobbies (left out of the next search): ", heavy.c_str());
}

const char* kind_of(uint64_t id) {
    std::lock_guard<std::mutex> lock(g_ptc_lock);
    const auto it = g_ptc.find(id);
    if (it != g_ptc.end() && GetTickCount64() - it->second < 15 * 60000) return "Prepare to Co-op";
    // A Remastered Prepare to Co-op game (a cross-play player of our session, or a link of the online extras, D77):
    // its lobby is not among the ones searched above.
    if (session::remastered_ptc(id)) return "Prepare to Co-op on Remastered";
    return g_ptc_searched ? "not a Prepare to Co-op game: unmodded on Spacewar?" : "not searched yet";
}

std::string node_text(const Node& n) {
    char b[200];
    std::snprintf(b, sizeof(b), "%s %016llx (%s)", n.name.empty() ? "?" : n.name.c_str(),
                  static_cast<unsigned long long>(n.id), kind_of(n.id));
    return b;
}

std::string links_text() {
    const std::vector<Node> nodes = read_nodes();
    std::string out = std::to_string(nodes.size()) + " other game(s) (limit " + std::to_string(node_limit()) + ")";
    for (size_t i = 0; i < nodes.size(); ++i) out += (i ? ", " : ": ") + node_text(nodes[i]);
    return out;
}

// Every 2 s: who joined and who left the game's links.
std::map<uint64_t, std::string> g_linked;
int g_link_lines = 0;

void watch_links() {
    static ULONGLONG next = 0;
    const ULONGLONG t = GetTickCount64();
    if (t < next) return;
    next = t + 2000;
    // A link's name comes a moment after the link: one counts once it has its name.
    std::vector<Node> nodes = read_nodes();
    nodes.erase(std::remove_if(nodes.begin(), nodes.end(), [](const Node& n) { return n.name.empty(); }), nodes.end());
    std::map<uint64_t, std::string> now;
    for (const auto& n : nodes) now[n.id] = n.name;
    if (now == g_linked) return;
    std::string change;
    for (const auto& n : nodes) {
        if (!g_linked.count(n.id)) change += (change.empty() ? "" : ", ") + std::string("+") + node_text(n);
    }
    for (const auto& [id, name] : g_linked) {
        if (!now.count(id)) {
            char b[120];
            std::snprintf(b, sizeof(b), "-%s %016llx", name.empty() ? "?" : name.c_str(),
                          static_cast<unsigned long long>(id));
            change += (change.empty() ? "" : ", ") + std::string(b);
        }
    }
    g_linked = now;
    if (g_link_lines >= 300) return;
    ++g_link_lines;
    LOG_INFO("[net] The game's links: %zu other game(s) (limit %d): %s", nodes.size(), node_limit(), change.c_str());
}

void watch_links_safe() {
    __try {
        watch_links();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

}  // namespace

void install(bool on) {
    g_on = on;
    // The hooks go in either way: the event meddle database's brings the Blighttown bell (bells.cpp).
    int hooked = 0;
    for (int i = 0; i < kTypeCount; ++i) {
        uint32_t old = 0;
        if (swap_pointer(kTypes[i].vtable + 4, kTypes[i].receive, kHooks[i], &old)) {
            g_receive[i] = old;
            ++hooked;
        } else {
            LOG_ERROR("[net] NetworkEventLog: the %s database's packet handler does not match; not logged",
                      kTypes[i].name);
        }
    }
    const bool trigger = redirect_call(kTriggerCall, kTrigger, reinterpret_cast<void*>(&hk_trigger));
    if (!on) {
        LOG_INFO("[net] NetworkEventLog: off (%d of %d network databases hooked for the Blighttown bell)", hooked,
                 kTypeCount);
        return;
    }
    LOG_INFO("[net] NetworkEventLog: the online extras other Prepare to Co-op players' games send are logged as they "
             "arrive (%d of %d kinds; bells, vagrants, miracle resonance, Gravelord, bonfire kindling, "
             "arena each, the rest summed up every 5 minutes)%s",
             hooked, kTypeCount, trigger ? "" : "; the bell's sending is not logged (its site does not match)");
    if (!redirect_call(kEventCheckCall, kEventCheck, reinterpret_cast<void*>(&hk_event_check))) {
        LOG_ERROR("[net] NetworkEventLog: the map scripts' multiplayer event check (0x%08X) does not match this build; "
                  "a bell tolling here is not logged", kEventCheckCall);
    }
}

void trace_messages(int lines) { InterlockedExchange(&g_trace_left, lines); }

void extra_arrived(const char* type) {
    if (!g_on || !type) return;
    for (int i = 0; i < kTypeCount; ++i) {
        if (std::strcmp(kTypes[i].name, type) != 0) continue;
        InterlockedIncrement(&g_since[i]);
        InterlockedIncrement(&g_since_remastered);
        return;
    }
}

int link_count() {
    uint32_t n = 0;
    __try {
        return read32(kNodeCount, &n) && n >= 1 && n < 1000 ? static_cast<int>(n) - 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

void tick() {
    const ULONGLONG now = GetTickCount64();
    // The count runs for LinkUnmoddedGames too (its flooding games), its line only with the log. Steam keeps one lobby
    // search at a time (a second one cancels the first: the tagged search never ended, 2026-11-26), so the count
    // comes 30 s after the tagged search.
    const bool searching = (g_on || steam::link_unmodded()) && game::player() && steam::ready();
    if (searching && now >= g_next_ptc_search) {
        g_next_ptc_search = now + 60000;
        g_next_census = now + 30000;
        if (g_on) search_ptc();
    }
    if (searching && g_next_census && now >= g_next_census) {
        g_next_census = 0;
        search_all();
    }
    if (!g_on) {
        std::lock_guard<std::mutex> lock(g_census_lock);
        g_census_new = false;
        return;
    }
    InterlockedExchange(&g_map, game::player() ? game::map_id() : -1);
    watch_links_safe();
    report_census();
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
    const LONG remastered = InterlockedExchange(&g_since_remastered, 0);
    if (remastered) {
        char b[96];
        std::snprintf(b, sizeof(b), " (%ld of them from Remastered games, Prepare to Co-op's links)", remastered);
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
    // The three neighbours the game advertises are no longer logged (watch_links reads all of its links).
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
