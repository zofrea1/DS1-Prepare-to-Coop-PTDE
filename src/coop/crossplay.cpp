// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#include "crossplay.h"

#include "../shared/protocol.h"
#include "game.h"
#include "hook.h"
#include "log.h"
#include "party.h"
#include "steam_abi.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <set>
#include <string>
#include <vector>

// The recipe is crossplay-design.md section 10.2 (phase 1b, verified statically): the member is a real DLNR record
// made by the game's accept, its first task step goes straight to "connected", its frames are taken at the session
// layer (plaintext, before the game obfuscates them) and put back at the session layer (obfuscated as a PTDE sender
// would, then parsed into the member's queue by the game's own parser). What the game itself still writes for that
// member through DLNR ends at Steam (the ISteamNetworking chain below), so the Remastered player never sees PTDE's
// wire format.

namespace coop::crossplay {

namespace {

// ---------------------------------------------------------------- game addresses (PTDE VAs)
// FrpgSessionManagerImp ("sess"), the object every session-layer function below takes.
constexpr uint32_t kSessManVar = 0x0137D82C;
constexpr uint32_t kSessLight = 0x4;           // DLNR SteamSessionLight* (vtable kSessLightVt); +0xFC is the
                                              // network heap 0x137F86C (seen in the game 2026-12-02: [sess+4]
                                              // has vtable 0x11002F4 and +0x1A0 the game lobby while hosting)
constexpr uint32_t kSessLightVt = 0x011002F4;
constexpr uint32_t kSessMembersBegin = 0x100;  // member ids [+0x100, +0x104), 0x24 bytes each (self included)
constexpr uint32_t kSessMembersEnd = 0x104;
constexpr uint32_t kMemberIdSize = 0x24;
constexpr uint32_t kSessState = 0x90;          // 3 hosting, 6 joined (game.h): the game's session has its lobby
constexpr uint32_t kSessJoinStep = 0x194;      // 4: the host, or a guest arrived in the host's world (senders' gate)
constexpr uint32_t kSessKey = 0x1F8;           // the payload key 0xBC63A0 takes
constexpr uint32_t kSessAssess = 0x1B4;        // u32[3]*: type 32 values by slot (0xD280E0 stores, 0xD27FF0 reads)
constexpr uint32_t kSessSlotList = 0x12C;      // list {next, prev, member id at +8, slot at +0x2C}
constexpr uint32_t kSlotNodeMember = 0x8;
constexpr uint32_t kSlotNodeSlot = 0x2C;

// The session layer.
constexpr uint32_t kSendMember = 0x00D2DBB0;   // ecx = size; stdcall(sess, member*, type, data*) -> al; ret 0x10
constexpr uint32_t kBroadcast = 0x00D2D940;    // eax = type; stdcall(sess, data*, size) -> al; ret 0xC
constexpr uint32_t kRecvPoll = 0x00D2B340;     // edi = sess: reads every member's streams into kRecvBuf
constexpr uint32_t kRecvBuf = 0x01377338;      // 0x800 bytes
constexpr uint32_t kQueueOf = 0x00D29620;      // stdcall(member id by value, sess) -> the member's queue; ret 0x28
constexpr uint32_t kParseIn = 0x00D284E0;      // ecx = queue, eax = channel (1 reliable), push size; ret 4
constexpr uint32_t kMemberCopy = 0x006F80F0;   // thiscall(dst, const src*); ret 4
constexpr uint32_t kObfBlock = 0x00BC63A0;     // eax = block; cdecl(block, key): one 16-byte block in place
constexpr uint32_t kObfTypes = 0x00D28BA0;     // ecx = type - 1: al = 1 for the obfuscated types (a table jump)
constexpr uint32_t kJoinTypes = 0x00D28BD0;    // ecx = type - 5: al = 1 for the types sent before join step 4
constexpr uint32_t kFrameMax = 0x800;          // [type][size][payload] at most (both senders)
constexpr uint32_t kTypesBelow = 0x3C;         // PTDE's queues hold types below 0x3C (0xD28270)

// DLNR.
constexpr uint32_t kAccept = 0x0072B6E0;       // thiscall(SessionLight, const u64* id, char, char); ret 0xC
constexpr uint32_t kFindRecord = 0x00728A70;   // thiscall(SessionLight, const u64* id) -> record or 0; ret 4
constexpr uint32_t kFirstStep = 0x0071E250;    // thiscall(record): the member task's first step (hello)
constexpr uint32_t kSetStep = 0x0071CBF0;      // thiscall(record, step); ret 4
constexpr uint32_t kConnectedStep = 0x0071DD40;  // state 2, connect time, event 0xE (member connected)
constexpr uint32_t kLeave = 0x0071E530;        // thiscall(record, flags, code); ret 8: the record's leave request
constexpr uint32_t kLeaveCode = 0x8001101C;    // what LobbyChatUpdate passes for "left" (0x72BE50)
constexpr uint32_t kLightLobby = 0x1A0;       // u64: the game lobby (create task 0x72C446, join 0x72C66E; 0 on leave)
constexpr uint32_t kRecordTask = 0x14;
constexpr uint32_t kRecordState = 0x50;
constexpr uint32_t kRecordSteamId = 0xA0;
constexpr uint32_t kRecordLobbyEvent = 0xB9;  // the member task's wait (0x730DD0) needs this and +0xB8, the other
                                             // game's connect confirm

// A member id's Steam id (party.cpp's reading): +0 SteamPlayerData, its +0xC SteamOnlineIDData, its +0x28 the id.
constexpr uint32_t kSteamPlayerDataVt = 0x010FB604;
constexpr uint32_t kSteamOnlineIdVt = 0x010FD7FC;

// Entry bytes of every hooked function (checked before anything is written).
const uint8_t kSendMemberCode[] = {0x6A, 0xFF, 0x68, 0xC2, 0x4D, 0x07, 0x01};
const uint8_t kBroadcastCode[] = {0x83, 0xEC, 0x08, 0x53, 0x8B, 0x5C, 0x24, 0x10};
const uint8_t kRecvPollCode[] = {0x83, 0xEC, 0x10, 0x53, 0x55};
const uint8_t kFirstStepCode[] = {0x56, 0x8B, 0xF1, 0x8B, 0x46, 0x44};
// The two type tables' code: movzx edx, byte [ecx+T]; jmp [edx*4+J]; mov al, 1; ret.
const uint8_t kTableHead[] = {0x0F, 0xB6, 0x91};
const uint8_t kTableJump[] = {0xFF, 0x24, 0x95};

// Every time here is GetTickCount64's, never GetTickCount's. Its 32 bits pass 2^31 after 24.9 days of uptime (Fast
// Startup's shutdowns keep counting) and wrap after 49.7 days. The waits here start at 0, and tested as signed 32-bit
// differences they then never ended (xplay21, a PC at 2915592375: no Remastered player was ever made a member, and a
// Remastered host's session properties were never handed over).
constexpr ULONGLONG kHoldMs = 15000;        // a frame for a member not in the session yet waits this long
constexpr ULONGLONG kJoinHoldMs = 60000;    // the same for the frames of the Remastered host our game joins
constexpr ULONGLONG kSwallowAfterMs = 30000;  // native traffic to a peer that left still ends at Steam this long
constexpr size_t kInMax = 4096;

// ---------------------------------------------------------------- state
struct Peer {
    bool remastered = false;
    bool present = false;     // in our PTC session
    ULONGLONG gone_at = 0;    // when it left (present false)
    bool left_sent = false;   // its record was asked to leave
    ULONGLONG next_accept = 0;  // accept retry pacing
    int accepts = 0;
};

struct In {
    uint64_t from;
    ULONGLONG at;
    std::vector<uint8_t> frame;  // [type][size][payload], plaintext
    bool keep = false;           // sent reliable, or one of the join's types: the last dropped when the queue is full
};

SRWLOCK g_lock = SRWLOCK_INIT;
std::map<uint64_t, Peer> g_peers;
std::deque<In> g_in;
std::set<std::pair<uint64_t, uint32_t>> g_join_seen;  // (peer, type): the join's types logged on arrival, once each
FrameSender g_sender = nullptr;
volatile LONG g_any_remastered = 0;  // set once: from then on the hooks are in (or failed)

enum class Hooks { None, In, Failed };
Hooks g_hooks = Hooks::None;

// Counters for the minute's log line (bumped on the game thread and Steam's, hence interlocked).
enum Stat { kOut, kIn, kHeldDropped, kBadIn, kSwallowed, kAccepts, kConnects, kLeaves, kStatCount };
volatile LONG g_stats[kStatCount] = {};
void bump(Stat s) { InterlockedIncrement(&g_stats[s]); }
ULONGLONG g_next_log = 0;

uint32_t deref(uint32_t var) {
    uint32_t v = 0;
    return read32(var, &v) ? v : 0;
}

uint64_t steam_of_member(uint32_t member) {
    uint32_t pd = 0, vt = 0, oid = 0, lo = 0, hi = 0;
    if (!read32(member, &pd) || !pd || !read32(pd, &vt) || vt != kSteamPlayerDataVt) return 0;
    if (!read32(pd + 0xC, &oid) || !oid || !read32(oid, &vt) || vt != kSteamOnlineIdVt) return 0;
    if (!read32(oid + 0x28, &lo) || !read32(oid + 0x2C, &hi)) return 0;
    return static_cast<uint64_t>(hi) << 32 | lo;
}

// A Remastered peer whose native traffic must end at Steam: in the session, or left only moments ago.
bool routed(uint64_t id, ULONGLONG now) {
    if (!id || !g_any_remastered) return false;
    bool yes = false;
    AcquireSRWLockShared(&g_lock);
    const auto it = g_peers.find(id);
    if (it != g_peers.end() && it->second.remastered) {
        yes = it->second.present || now - it->second.gone_at < kSwallowAfterMs;
    }
    ReleaseSRWLockShared(&g_lock);
    return yes;
}

bool present_remastered(uint64_t id) {
    if (!id || !g_any_remastered) return false;
    bool yes = false;
    AcquireSRWLockShared(&g_lock);
    const auto it = g_peers.find(id);
    yes = it != g_peers.end() && it->second.remastered && it->second.present;
    ReleaseSRWLockShared(&g_lock);
    return yes;
}

// A Remastered player is in our session now (g_any_remastered stays set once one came).
bool any_present_remastered() {
    if (!g_any_remastered) return false;
    bool yes = false;
    AcquireSRWLockShared(&g_lock);
    for (const auto& [id, peer] : g_peers) {
        if (peer.remastered && peer.present) {
            yes = true;
            break;
        }
    }
    ReleaseSRWLockShared(&g_lock);
    return yes;
}

// One of the game's two type tables (kObfTypes, kJoinTypes): what it answers for `index`.
bool table_says(uint32_t fn, uint32_t index, uint32_t count) {
    if (index >= count || !bytes_match(fn, kTableHead, 3) || !bytes_match(fn + 7, kTableJump, 3)) return false;
    uint32_t t = 0, j = 0, target = 0;
    uint8_t idx = 0;
    if (!read32(fn + 3, &t) || !read32(fn + 10, &j) || !read8(t + index, &idx) || !read32(j + idx * 4u, &target)) {
        return false;
    }
    return target == fn + 14;  // mov al, 1
}

// What both senders check before they write a frame (0xD2D969.., 0xD2DC54..): more than one member, the size, and
// before join step 4 only the join types.
bool game_would_send(uint32_t sess, uint32_t type, uint32_t size) {
    if (size + 8 > kFrameMax) return false;
    const uint32_t b = deref(sess + kSessMembersBegin), e = deref(sess + kSessMembersEnd);
    if (e <= b || (e - b) / kMemberIdSize < 2) return false;
    if (deref(sess + kSessJoinStep) == 4) return true;
    return type >= 5 && table_says(kJoinTypes, type - 5, 0x13);
}

void forward(uint64_t to, uint32_t type, const void* data, uint32_t size) {
    if (!g_sender || (size && !data)) return;
    std::vector<uint8_t> f(8 + size);
    std::memcpy(f.data(), &type, 4);
    std::memcpy(f.data() + 4, &size, 4);
    if (size) std::memcpy(f.data() + 8, data, size);
    // Reliable exactly when the game would have used its reliable stream (type > 4, 0xD2DC78).
    if (g_sender(to, f.data(), static_cast<uint32_t>(f.size()), type > 4)) bump(kOut);
}

// ---------------------------------------------------------------- frames out (session layer)
void* g_send_member_orig = nullptr;
void* g_broadcast_orig = nullptr;
void* g_recv_poll_orig = nullptr;

// After 0xD2DBB0 ran: a frame for a Remastered member also goes out as a GameFrame.
void __cdecl after_send_member(uint32_t sess, uint32_t member, uint32_t type, const void* data, uint32_t size) {
    if (!g_any_remastered || !member) return;
    const uint64_t id = steam_of_member(member);
    if (!present_remastered(id) || !game_would_send(sess, type, size)) return;
    forward(id, type, data, size);
}

// After 0xD2D940 ran: a broadcast goes to every Remastered member of the session too.
void __cdecl after_broadcast(uint32_t sess, uint32_t type, const void* data, uint32_t size) {
    if (!g_any_remastered || !game_would_send(sess, type, size)) return;
    const uint32_t b = deref(sess + kSessMembersBegin), e = deref(sess + kSessMembersEnd);
    for (uint32_t m = b; m < e && m - b < 64 * kMemberIdSize; m += kMemberIdSize) {
        const uint64_t id = steam_of_member(m);
        if (present_remastered(id)) forward(id, type, data, size);
    }
}

__declspec(naked) void hk_send_member() {
    __asm {
        push ebp
        mov ebp, esp
        push ecx                        // [ebp-4] size
        push dword ptr [ebp + 0x14]     // data
        push dword ptr [ebp + 0x10]     // type
        push dword ptr [ebp + 0x0C]     // member id*
        push dword ptr [ebp + 0x08]     // sess
        mov ecx, [ebp - 4]
        call dword ptr [g_send_member_orig]  // pops 0x10
        push eax                        // [ebp-8] the game's answer
        push dword ptr [ebp - 4]
        push dword ptr [ebp + 0x14]
        push dword ptr [ebp + 0x10]
        push dword ptr [ebp + 0x0C]
        push dword ptr [ebp + 0x08]
        call after_send_member
        add esp, 0x14
        pop eax
        mov esp, ebp
        pop ebp
        ret 0x10
    }
}

__declspec(naked) void hk_broadcast() {
    __asm {
        push ebp
        mov ebp, esp
        push eax                        // [ebp-4] type
        push dword ptr [ebp + 0x10]     // size
        push dword ptr [ebp + 0x0C]     // data
        push dword ptr [ebp + 0x08]     // sess
        mov eax, [ebp - 4]
        call dword ptr [g_broadcast_orig]  // pops 0xC
        push eax                        // [ebp-8] the game's answer
        push dword ptr [ebp + 0x10]
        push dword ptr [ebp + 0x0C]
        push dword ptr [ebp - 4]
        push dword ptr [ebp + 0x08]
        call after_broadcast
        add esp, 0x10
        pop eax
        mov esp, ebp
        pop ebp
        ret 0xC
    }
}

// ---------------------------------------------------------------- frames in (session layer)
void obfuscate_block(uint8_t* block, uint32_t key) {
    const uint32_t fn = kObfBlock;
    __asm {
        mov eax, block
        push key
        push eax
        call fn
        add esp, 8
    }
}

// The member's queue (0xD29620 takes the member id by value: copied with 0x6F80F0, destroyed by the callee).
uint32_t queue_of(uint32_t sess, uint32_t member) {
    const uint32_t copy = kMemberCopy, fn = kQueueOf;
    uint32_t q = 0;
    __asm {
        sub esp, 0x24
        mov ecx, esp
        push member
        call copy
        push sess
        call fn
        mov q, eax
    }
    return q;
}

void parse_in(uint32_t queue, uint32_t channel, uint32_t bytes) {
    const uint32_t fn = kParseIn;
    __asm {
        mov ecx, queue
        mov eax, channel
        push bytes
        call fn
    }
}

// One frame into kRecvBuf as a PTDE sender's stream carries it (0xD2DC9C..0xD2DD2F: types the table names get their
// payload obfuscated, under 16 bytes with the fixed XOR key, else block by block with the session key), then the
// game's parser takes it into the member's queue on the stream the sender would have used.
bool deliver(uint32_t sess, uint32_t member, const std::vector<uint8_t>& frame) {
    uint32_t type = 0, size = 0;
    std::memcpy(&type, frame.data(), 4);
    std::memcpy(&size, frame.data() + 4, 4);
    auto* buf = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(kRecvBuf));
    std::memcpy(buf, frame.data(), frame.size());
    if (type >= 1 && type <= 0x12 && table_says(kObfTypes, type - 1, 0x12)) {
        uint8_t* p = buf + 8;
        if (size >= 16) {
            for (uint32_t i = 0; i < size / 16; ++i) obfuscate_block(p + i * 16, sess + kSessKey);
        } else {
            static const uint8_t key[4] = {0xF0, 0x0F, 0x5D, 0x22};
            for (uint32_t i = 0; i < size; ++i) p[i] ^= key[i & 3];
        }
    }
    const uint32_t q = queue_of(sess, member);
    if (!q) return false;
    parse_in(q, type > 4 ? 1 : 0, size + 8);
    return true;
}

uint32_t member_of(uint32_t sess, uint64_t id) {
    const uint32_t b = deref(sess + kSessMembersBegin), e = deref(sess + kSessMembersEnd);
    for (uint32_t m = b; m < e && m - b < 64 * kMemberIdSize; m += kMemberIdSize) {
        if (steam_of_member(m) == id) return m;
    }
    return 0;
}

bool synthetic_host(uint64_t id);

// At the entry of the receive poll (game thread): every held frame whose member is in the session. A member comes
// into the session's list (sess+0xFC, 0xD29AB7: the records in state 2) only once our game hosts or has joined
// (state 3 / 6), so the frames of the Remastered host our game joins wait for the whole join (PTC gives it 12 s),
// not the usual 15 s from their arrival: the host sends them as soon as it has our member, before our game's join
// has its session properties.
void __cdecl inject_frames(uint32_t sess) {
    if (!g_any_remastered || !sess) return;
    std::deque<In> todo;
    AcquireSRWLockExclusive(&g_lock);
    todo.swap(g_in);
    ReleaseSRWLockExclusive(&g_lock);
    if (todo.empty()) return;
    const ULONGLONG now = GetTickCount64();
    std::deque<In> keep;
    for (In& f : todo) {
        const uint32_t member = member_of(sess, f.from);
        if (!member) {
            const ULONGLONG limit = synthetic_host(f.from) ? kJoinHoldMs : kHoldMs;
            if (now - f.at < limit && present_remastered(f.from)) {
                keep.push_back(std::move(f));
            } else {
                bump(kHeldDropped);
            }
            continue;
        }
        if (deliver(sess, member, f.frame)) bump(kIn);
    }
    if (keep.empty()) return;
    AcquireSRWLockExclusive(&g_lock);
    for (auto it = keep.rbegin(); it != keep.rend(); ++it) g_in.push_front(std::move(*it));
    ReleaseSRWLockExclusive(&g_lock);
}

__declspec(naked) void hk_recv_poll() {
    __asm {
        pushad
        pushfd
        push edi                        // sess
        call inject_frames
        add esp, 4
        popfd
        popad
        jmp dword ptr [g_recv_poll_orig]
    }
}

// ---------------------------------------------------------------- the member's record (DLNR)
using FirstStepFn = void(__fastcall*)(uint32_t record, void*);
using SetStepFn = void(__fastcall*)(uint32_t record, void*, uint32_t step);
using AcceptFn = void*(__fastcall*)(uint32_t light, void*, const uint64_t* id, int a2, int a3);
using FindRecordFn = uint32_t(__fastcall*)(uint32_t light, void*, const uint64_t* id);
using LeaveFn = void(__fastcall*)(uint32_t record, void*, uint32_t flags, uint32_t code);
FirstStepFn g_first_step_orig = nullptr;

// The member task's first step for a Remastered member: what 0x71E250 does without the hello (state 1, task code
// 0xE), then straight to the step a finished handshake runs, 0x71DD40.
void __fastcall hk_first_step(uint32_t record, void* edx) {
    uint32_t lo = 0, hi = 0, state = 1;
    if (record && read32(record + kRecordSteamId, &lo) && read32(record + kRecordSteamId + 4, &hi) &&
        read32(record + kRecordState, &state) && state == 0 &&
        present_remastered(static_cast<uint64_t>(hi) << 32 | lo)) {
        uint32_t t = 0, t0 = 0, info = 0;
        if (read32(record + kRecordTask, &t) && t && read32(t, &t0) && t0 && read32(t0 + 8, &info) && info) {
            *reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(record + kRecordState)) = 1;
            *reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(info + 0x1C)) = 0xE;
            reinterpret_cast<SetStepFn>(kSetStep)(record, nullptr, kConnectedStep);
            bump(kConnects);
            return;
        }
    }
    g_first_step_orig(record, edx);
}

// The game's SteamSessionLight, else 0 and, when asked, why in words. The session manager keeps it in a holder
// {object, lock} (0xD29AB7 hands sess+4 to the holder's methods 0x6FE4C0/0x6FE6D0); sess+0xFC beside it is the member
// vector those fill (allocator +0xFC, begin +0x100, end +0x104).
uint32_t session_light(uint32_t sess, std::string* why = nullptr) {
    const uint32_t light = sess ? deref(sess + kSessLight) : 0;
    uint32_t vt = 0;
    if (light && read32(light, &vt) && vt == kSessLightVt) return light;
    if (why) {
        char text[200];
        if (!sess) {
            std::snprintf(text, sizeof(text), "our game has no session manager");
        } else if (!light) {
            std::snprintf(text, sizeof(text), "our game has no network session (session state %u)",
                          deref(sess + kSessState));
        } else {
            std::snprintf(text, sizeof(text), "the session manager's +0x%X holds %08X (vtable %08X), not the "
                          "SteamSessionLight (vtable %08X)", kSessLight, light, vt, kSessLightVt);
        }
        *why = text;
    }
    return 0;
}

// ---------------------------------------------------------------- Steam: native traffic to Remastered peers
// The game's ISteamNetworking005 gets a vtable copy over the one it has (SteamPauseGuard's queue, or Steam's own):
// sends on the game's channels 0 / 1 to a Remastered peer report success unsent, and closing that peer's session or
// those channels does nothing (PTC's channel shares the P2P session). PTC's own sends use SteamPauseGuard's
// originals, so they never pass here; reading is left alone (a Remastered game sends nothing on 0 / 1, D70).
constexpr int kNetSlots = 22;
using NetSendFn = bool(__fastcall*)(void*, void*, uint64_t, const void*, uint32_t, int, int);
using NetPeerFn = bool(__fastcall*)(void*, void*, uint64_t);
using NetChannelFn = bool(__fastcall*)(void*, void*, uint64_t, int);
using NetStateFn = bool(__fastcall*)(void*, void*, uint64_t, P2PSessionState_t*);
NetSendFn g_net_send = nullptr;
NetPeerFn g_net_close = nullptr;
NetChannelFn g_net_close_channel = nullptr;
NetStateFn g_net_state = nullptr;

bool __fastcall net_send(void* self, void* edx, uint64_t id, const void* data, uint32_t size, int type, int channel) {
    if ((channel == 0 || channel == 1) && routed(id, GetTickCount64())) {
        bump(kSwallowed);
        return true;
    }
    return g_net_send(self, edx, id, data, size, type, channel);
}

bool __fastcall net_close(void* self, void* edx, uint64_t id) {
    if (routed(id, GetTickCount64())) return true;
    return g_net_close(self, edx, id);
}

bool __fastcall net_close_channel(void* self, void* edx, uint64_t id, int channel) {
    if ((channel == 0 || channel == 1) && routed(id, GetTickCount64())) return true;
    return g_net_close_channel(self, edx, id, channel);
}

bool __fastcall net_state(void* self, void* edx, uint64_t id, P2PSessionState_t* st) {
    const bool ok = g_net_state(self, edx, id, st);
    if (st && routed(id, GetTickCount64()) && (!ok || !st->m_bConnectionActive)) {
        std::memset(st, 0, sizeof(*st));
        st->m_bConnectionActive = 1;
        return true;
    }
    return ok;
}

bool chain_networking() {
    HMODULE api = GetModuleHandleA("steam_api.dll");
    using Accessor = void*(__cdecl*)();
    const auto get = api ? reinterpret_cast<Accessor>(GetProcAddress(api, "SteamNetworking")) : nullptr;
    void* net = get ? get() : nullptr;
    if (!net) return false;
    void** vt = *static_cast<void***>(net);
    void** copy = static_cast<void**>(
        VirtualAlloc(nullptr, kNetSlots * sizeof(void*), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!copy) return false;
    std::memcpy(copy, vt, kNetSlots * sizeof(void*));
    g_net_send = reinterpret_cast<NetSendFn>(vt[0]);
    g_net_close = reinterpret_cast<NetPeerFn>(vt[4]);
    g_net_close_channel = reinterpret_cast<NetChannelFn>(vt[5]);
    g_net_state = reinterpret_cast<NetStateFn>(vt[6]);
    copy[0] = reinterpret_cast<void*>(&net_send);
    copy[4] = reinterpret_cast<void*>(&net_close);
    copy[5] = reinterpret_cast<void*>(&net_close_channel);
    copy[6] = reinterpret_cast<void*>(&net_state);
    InterlockedExchangePointer(reinterpret_cast<void* volatile*>(net), copy);
    return true;
}

// ---------------------------------------------------------------- install (once, on the first Remastered peer)
void install_hooks() {
    const bool code_ok = bytes_match(kSendMember, kSendMemberCode, sizeof(kSendMemberCode)) &&
                         bytes_match(kBroadcast, kBroadcastCode, sizeof(kBroadcastCode)) &&
                         bytes_match(kRecvPoll, kRecvPollCode, sizeof(kRecvPollCode)) &&
                         bytes_match(kFirstStep, kFirstStepCode, sizeof(kFirstStepCode)) &&
                         bytes_match(kObfTypes, kTableHead, 3) && bytes_match(kJoinTypes, kTableHead, 3);
    if (!code_ok) {
        g_hooks = Hooks::Failed;
        LOG_ERROR("[coop] Cross-play: the game's session code is not what this build expects; Remastered players "
                  "cannot join this game");
        return;
    }
    if (!chain_networking()) {
        g_hooks = Hooks::Failed;
        LOG_ERROR("[coop] Cross-play: Steam's networking interface was not found; Remastered players cannot join "
                  "this game");
        return;
    }
    g_send_member_orig = detour(kSendMember, kSendMemberCode, sizeof(kSendMemberCode),
                                reinterpret_cast<void*>(&hk_send_member));
    g_broadcast_orig = detour(kBroadcast, kBroadcastCode, sizeof(kBroadcastCode),
                              reinterpret_cast<void*>(&hk_broadcast));
    g_recv_poll_orig = detour(kRecvPoll, kRecvPollCode, sizeof(kRecvPollCode),
                              reinterpret_cast<void*>(&hk_recv_poll));
    g_first_step_orig = reinterpret_cast<FirstStepFn>(
        detour(kFirstStep, kFirstStepCode, sizeof(kFirstStepCode), reinterpret_cast<void*>(&hk_first_step)));
    if (!g_send_member_orig || !g_broadcast_orig || !g_recv_poll_orig || !g_first_step_orig) {
        // A detour that went in stays (its hook passes through for PTDE members); report what did not.
        g_hooks = Hooks::Failed;
        LOG_ERROR("[coop] Cross-play: hooks not complete (send %d, broadcast %d, receive %d, member %d); Remastered "
                  "players cannot join this game",
                  g_send_member_orig != nullptr, g_broadcast_orig != nullptr, g_recv_poll_orig != nullptr,
                  g_first_step_orig != nullptr);
        return;
    }
    g_hooks = Hooks::In;
    LOG_INFO("[coop] Cross-play: a Remastered player is in the session; its game frames go on our channel "
             "(session layer 0x%08X / 0x%08X / 0x%08X, member 0x%08X)",
             kSendMember, kBroadcast, kRecvPoll, kFirstStep);
}

// The members: made for Remastered peers while our game is in a session, asked to leave when they left PTC.
void manage_members(uint32_t sess) {
    const uint32_t light = session_light(sess);
    if (!light) return;
    // As the game's own join accepts every lobby member at once (0x72C050), a member is made as soon as our game
    // hosts or has joined, whatever the join step.
    const uint32_t state = deref(sess + kSessState);
    const bool in_session = state == 3 || state == 6;
    const ULONGLONG now = GetTickCount64();
    std::vector<std::pair<uint64_t, Peer>> peers;
    AcquireSRWLockShared(&g_lock);
    for (const auto& [id, p] : g_peers) {
        if (p.remastered) peers.emplace_back(id, p);
    }
    ReleaseSRWLockShared(&g_lock);
    for (auto& [id, p] : peers) {
        const uint32_t record = reinterpret_cast<FindRecordFn>(kFindRecord)(light, nullptr, &id);
        if (p.present) {
            if (record || !in_session || now < p.next_accept) continue;
            // As a lobby member who entered (0x72BECB: (id, 0, 1)); the record's first step is hk_first_step.
            reinterpret_cast<AcceptFn>(kAccept)(light, nullptr, &id, 0, 1);
            bump(kAccepts);
            const uint32_t made = reinterpret_cast<FindRecordFn>(kFindRecord)(light, nullptr, &id);
            uint32_t state = 0;
            if (made) read32(made + kRecordState, &state);
            LOG_INFO("[coop] Cross-play: Remastered player %016llx made a member of the game's session (record "
                     "%08X, state %u)",
                     static_cast<unsigned long long>(id), made, state);
            AcquireSRWLockExclusive(&g_lock);
            Peer& q = g_peers[id];
            q.next_accept = now + 2000;
            ++q.accepts;
            ReleaseSRWLockExclusive(&g_lock);
        } else if (record && !p.left_sent) {
            uint32_t state = 0;
            read32(record + kRecordState, &state);
            if (state == 1 || state == 2) {
                reinterpret_cast<LeaveFn>(kLeave)(record, nullptr, 2, kLeaveCode);
                bump(kLeaves);
                LOG_INFO("[coop] Cross-play: Remastered player %016llx left; its member leaves the game's session",
                         static_cast<unsigned long long>(id));
            }
            AcquireSRWLockExclusive(&g_lock);
            g_peers[id].left_sent = true;
            ReleaseSRWLockExclusive(&g_lock);
        }
    }
}

// Type 32 (crossplay-design 3.11, D40): a Remastered member never sends PTDE's assess value, so its slot (< 3) keeps
// 1 in the table the assess condition (0xD27FF0) waits on.
void fill_assess(uint32_t sess) {
    const uint32_t table = deref(sess + kSessAssess);
    const uint32_t head = deref(sess + kSessSlotList);
    if (!table || !head) return;
    uint32_t node = deref(head);
    for (int n = 0; node && node != head && n < 64; ++n, node = deref(node)) {
        uint32_t slot = 0;
        if (!read32(node + kSlotNodeSlot, &slot) || slot > 2) continue;
        if (!present_remastered(steam_of_member(node + kSlotNodeMember))) continue;
        uint32_t cur = 0;
        if (read32(table + slot * 4, &cur) && cur == 0) {
            *reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(table + slot * 4)) = 1;
        }
    }
}

// ---------------------------------------------------------------- a Remastered host's session (10.3)
// The join (crossplay-design 10.3): JoinSession 0xD2D320 stores the lobby id of the invitation's search result at
// SessionLight+0x1A0; the join step 0x728C70 calls JoinLobby (matchmaking vt+0x38) and registers its call result only
// for a non-zero handle (0x727C60); the step 0x72C590 waits for OnLobbyEnter 0x728750 (+0x1C8), checks the response
// and the lobby, then 0x72C050 asks GetNumLobbyMembers / GetLobbyMemberByIndex and accepts each (id, 1, 1); +0x81 (the
// host) is GetLobbyOwner == id.
constexpr uint32_t kOnLobbyEnter = 0x00728750;  // thiscall(SessionLight, LobbyEnter_t*, bool io_failure); ret 8
constexpr int kMmSlots = 38;                    // ISteamMatchmaking009
constexpr ULONGLONG kEnterWaitMs = 15000;

#pragma pack(push, 8)
struct LobbyEnterMsg {  // LobbyEnter_t
    uint64_t lobby;
    uint32_t permissions;
    uint8_t locked;
    uint32_t response;  // EChatRoomEnterResponse: 1 success
};
#pragma pack(pop)
static_assert(sizeof(LobbyEnterMsg) == 24, "LobbyEnter_t");

std::vector<uint8_t> g_invite;  // one of our invitations, the pattern
size_t g_invite_lobby_at = 0;   // where our lobby id was in it
size_t g_invite_self_at = 0;    // where our Steam id (the host's online id) was in it, 0 if not once
uint64_t g_dummy = 0;           // the synthetic lobby we answer for (game thread)
uint64_t g_dummy_host = 0;
std::vector<uint64_t> g_dummy_members;
bool g_enter_due = false;       // the game asked to join it: its lobby entry is handed over in tick
ULONGLONG g_enter_since = 0;
ULONGLONG g_entered_at = 0;     // our game had the lobby entry (0: not yet in this join)
bool g_join_watched = false;    // join_watch_tick told how the join stood
bool g_props_given = false;     // host_properties_tick answered this join's property request
void** g_mm_copy = nullptr;
void** g_mm_prev = nullptr;     // the vtable the game's matchmaking interface had before ours (steam.cpp's)

void* mm_prev(int slot) { return g_mm_prev[slot]; }

// `id` is the Remastered host whose session our game joins or is in (through the synthetic lobby).
bool synthetic_host(uint64_t id) { return g_dummy && id && id == g_dummy_host; }

uint64_t __fastcall mm_join(void* self, void* edx, uint64_t lobby) {
    if (g_dummy && lobby == g_dummy) {
        g_enter_due = true;
        g_enter_since = GetTickCount64();
        return 0;  // no call result to wait for: the entry comes from tick
    }
    return reinterpret_cast<uint64_t(__fastcall*)(void*, void*, uint64_t)>(mm_prev(14))(self, edx, lobby);
}

void __fastcall mm_leave(void* self, void* edx, uint64_t lobby) {
    if (g_dummy && lobby == g_dummy) {
        LOG_INFO("[coop] Cross-play: our game left the Remastered host's session (synthetic lobby %016llx)",
                 static_cast<unsigned long long>(lobby));
        g_dummy = 0;
        g_enter_due = false;
        return;
    }
    reinterpret_cast<void(__fastcall*)(void*, void*, uint64_t)>(mm_prev(15))(self, edx, lobby);
}

int __fastcall mm_count(void* self, void* edx, uint64_t lobby) {
    if (g_dummy && lobby == g_dummy) return static_cast<int>(g_dummy_members.size());
    return reinterpret_cast<int(__fastcall*)(void*, void*, uint64_t)>(mm_prev(17))(self, edx, lobby);
}

// CSteamID comes back through a hidden pointer on x86 too (0x72C0B6 pushes it last).
CSteamID* __fastcall mm_member(void* self, void* edx, CSteamID* out, uint64_t lobby, int index) {
    if (g_dummy && lobby == g_dummy) {
        *out = CSteamID(index >= 0 && static_cast<size_t>(index) < g_dummy_members.size() ? g_dummy_members[index] : 0);
        return out;
    }
    return reinterpret_cast<CSteamID*(__fastcall*)(void*, void*, CSteamID*, uint64_t, int)>(mm_prev(18))(self, edx, out,
                                                                                                     lobby, index);
}

const char* __fastcall mm_get_data(void* self, void* edx, uint64_t lobby, const char* key) {
    if (g_dummy && lobby == g_dummy) return "";
    return reinterpret_cast<const char*(__fastcall*)(void*, void*, uint64_t, const char*)>(mm_prev(19))(self, edx, lobby,
                                                                                                    key);
}

bool __fastcall mm_set_data(void* self, void* edx, uint64_t lobby, const char* key, const char* value) {
    if (g_dummy && lobby == g_dummy) return true;
    return reinterpret_cast<bool(__fastcall*)(void*, void*, uint64_t, const char*, const char*)>(mm_prev(20))(
        self, edx, lobby, key, value);
}

int __fastcall mm_data_count(void* self, void* edx, uint64_t lobby) {
    if (g_dummy && lobby == g_dummy) return 0;
    return reinterpret_cast<int(__fastcall*)(void*, void*, uint64_t)>(mm_prev(21))(self, edx, lobby);
}

const char* __fastcall mm_get_member_data(void* self, void* edx, uint64_t lobby, uint64_t user, const char* key) {
    if (g_dummy && lobby == g_dummy) return "";
    return reinterpret_cast<const char*(__fastcall*)(void*, void*, uint64_t, uint64_t, const char*)>(mm_prev(24))(
        self, edx, lobby, user, key);
}

void __fastcall mm_set_member_data(void* self, void* edx, uint64_t lobby, const char* key, const char* value) {
    if (g_dummy && lobby == g_dummy) return;
    reinterpret_cast<void(__fastcall*)(void*, void*, uint64_t, const char*, const char*)>(mm_prev(25))(self, edx, lobby,
                                                                                                    key, value);
}

bool __fastcall mm_chat(void* self, void* edx, uint64_t lobby, const void* body, int size) {
    if (g_dummy && lobby == g_dummy) return true;
    return reinterpret_cast<bool(__fastcall*)(void*, void*, uint64_t, const void*, int)>(mm_prev(26))(self, edx, lobby,
                                                                                                   body, size);
}

bool __fastcall mm_request_data(void* self, void* edx, uint64_t lobby) {
    if (g_dummy && lobby == g_dummy) return true;
    return reinterpret_cast<bool(__fastcall*)(void*, void*, uint64_t)>(mm_prev(28))(self, edx, lobby);
}

int __fastcall mm_member_limit(void* self, void* edx, uint64_t lobby) {
    if (g_dummy && lobby == g_dummy) return 250;
    return reinterpret_cast<int(__fastcall*)(void*, void*, uint64_t)>(mm_prev(32))(self, edx, lobby);
}

bool __fastcall mm_joinable(void* self, void* edx, uint64_t lobby, bool on) {
    if (g_dummy && lobby == g_dummy) return true;
    return reinterpret_cast<bool(__fastcall*)(void*, void*, uint64_t, bool)>(mm_prev(34))(self, edx, lobby, on);
}

CSteamID* __fastcall mm_owner(void* self, void* edx, CSteamID* out, uint64_t lobby) {
    if (g_dummy && lobby == g_dummy) {
        *out = CSteamID(g_dummy_host);
        return out;
    }
    return reinterpret_cast<CSteamID*(__fastcall*)(void*, void*, CSteamID*, uint64_t)>(mm_prev(35))(self, edx, out,
                                                                                                lobby);
}

// Our methods over the vtable the game's matchmaking interface has now (steam.cpp's copy): once.
bool chain_matchmaking() {
    if (g_mm_copy) return true;
    HMODULE api = GetModuleHandleA("steam_api.dll");
    using Accessor = void*(__cdecl*)();
    const auto get = api ? reinterpret_cast<Accessor>(GetProcAddress(api, "SteamMatchmaking")) : nullptr;
    void* mm = get ? get() : nullptr;
    if (!mm) return false;
    void** vt = *static_cast<void***>(mm);
    void** copy = static_cast<void**>(
        VirtualAlloc(nullptr, kMmSlots * sizeof(void*), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    void** prev = static_cast<void**>(
        VirtualAlloc(nullptr, kMmSlots * sizeof(void*), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!copy || !prev) return false;
    std::memcpy(copy, vt, kMmSlots * sizeof(void*));
    std::memcpy(prev, vt, kMmSlots * sizeof(void*));
    g_mm_prev = prev;
    copy[14] = reinterpret_cast<void*>(&mm_join);
    copy[15] = reinterpret_cast<void*>(&mm_leave);
    copy[17] = reinterpret_cast<void*>(&mm_count);
    copy[18] = reinterpret_cast<void*>(&mm_member);
    copy[19] = reinterpret_cast<void*>(&mm_get_data);
    copy[20] = reinterpret_cast<void*>(&mm_set_data);
    copy[21] = reinterpret_cast<void*>(&mm_data_count);
    copy[24] = reinterpret_cast<void*>(&mm_get_member_data);
    copy[25] = reinterpret_cast<void*>(&mm_set_member_data);
    copy[26] = reinterpret_cast<void*>(&mm_chat);
    copy[28] = reinterpret_cast<void*>(&mm_request_data);
    copy[32] = reinterpret_cast<void*>(&mm_member_limit);
    copy[34] = reinterpret_cast<void*>(&mm_joinable);
    copy[35] = reinterpret_cast<void*>(&mm_owner);
    g_mm_copy = copy;
    InterlockedExchangePointer(reinterpret_cast<void* volatile*>(mm), copy);
    return true;
}

// Game thread: once the game asked to join the synthetic lobby, the lobby entry it waits for.
void lobby_enter_tick() {
    if (!g_enter_due) return;
    const uint32_t sess = deref(kSessManVar);
    std::string no_light;
    const uint32_t light = session_light(sess, &no_light);
    uint32_t lo = 0, hi = 0;
    const bool read = light && read32(light + kLightLobby, &lo) && read32(light + kLightLobby + 4, &hi);
    const uint64_t holds = read ? static_cast<uint64_t>(hi) << 32 | lo : 0;
    if (holds != g_dummy || !light) {
        if (GetTickCount64() - g_enter_since > kEnterWaitMs) {
            g_enter_due = false;
            if (!light) {
                LOG_ERROR("[coop] Cross-play: our game asked to join the Remastered host's session, but %s; the join "
                          "is left to time out", no_light.c_str());
            } else {
                LOG_ERROR("[coop] Cross-play: our game asked to join the Remastered host's session (synthetic lobby "
                          "%016llx), but its session holds lobby %016llx; the join is left to time out",
                          static_cast<unsigned long long>(g_dummy), static_cast<unsigned long long>(holds));
            }
        }
        return;
    }
    g_enter_due = false;
    LobbyEnterMsg e{};
    e.lobby = g_dummy;
    e.response = 1;
    LobbyEnterMsg* pe = &e;
    const uint32_t fn = kOnLobbyEnter;
    __asm {
        mov ecx, light
        push 0
        push pe
        call fn
    }
    LOG_INFO("[coop] Cross-play: our game entered the Remastered host's session (synthetic lobby %016llx, %zu member(s) "
             "listed)",
             static_cast<unsigned long long>(g_dummy), g_dummy_members.size());
    g_entered_at = GetTickCount64();
    g_join_watched = false;
}

// The host's session properties (10.3). After every listed member connected, the join (0x727800) asks the host for
// its session's properties: 0x70E0A0 sends control 4 to the record that is the lobby's owner (+0x81), sets
// SessionLight+0x120 bit 0 and +0x124 = that record's +0x7C, and the step 0x7278C0 waits for the bit to clear (its
// timeout vt+0xA0, else "properties wait timeout") before the voice chat (0x70FAE0) and join-complete (0x70F0C0) steps.
// A PTDE host's answer is control 0x18, which the dispatcher (0x710CAA) hands to 0x70C300 with the stream at the body;
// a Remastered host never answers (the request goes on the game's own channel, kept from Steam by net_send), and the
// join stood until PTC gave up after 12 s (run xplay6, 2026-12-02). So the answer is made here: what a PTDE host's
// Create (0xD2D5E9) publishes, read by 0x708AC0 big-endian: u8 count, then {u32 id, u8 type 1 (u32), u8 flag 0, u32
// value}: 0x80000001 the most members (FrpgSessionManagerImp+0x8C), 0x80000002 0, 0x80000006 0 (0x70CDA0: non-zero
// is a closed session), and ids 1..8 = 10005 .. 80005.
constexpr uint32_t kPropsReceived = 0x0070C300;  // thiscall(SessionLight, istream* at the body) -> clears +0x120 bit 0
constexpr uint32_t kMemInStream = 0x00570C80;    // thiscall(stream, const void* data, u32 size); ret 8 (vt 0x10D762C)
constexpr uint32_t kLightPropsWait = 0x120;      // bit 0: the join waits for the host's session properties
constexpr uint32_t kLightPropsHost = 0x124;      // the host record's +0x7C the request went to
constexpr uint32_t kRecordPropsId = 0x7C;
constexpr uint32_t kRecordHost = 0x81;           // the record is the lobby's owner
constexpr uint32_t kSessMostMembers = 0x8C;      // FrpgSessionManagerImp: what Create publishes as 0x80000001
ULONGLONG g_props_next = 0;
int g_props_told = 0;

uint32_t most_members(uint32_t sess) {
    uint32_t most = 0;
    if (!sess || !read32(sess + kSessMostMembers, &most) || most == 0 || most > 64) most = 4;
    return most;
}

std::vector<uint8_t> host_properties(uint32_t most) {
    std::vector<uint8_t> out;
    auto put = [&out](uint32_t id, uint32_t value) {
        for (int k = 3; k >= 0; --k) out.push_back(static_cast<uint8_t>(id >> (8 * k)));
        out.push_back(1);
        out.push_back(0);
        for (int k = 3; k >= 0; --k) out.push_back(static_cast<uint8_t>(value >> (8 * k)));
    };
    out.push_back(11);
    put(0x80000001u, most);
    put(0x80000002u, 0);
    put(0x80000006u, 0);
    for (uint32_t i = 1; i <= 8; ++i) put(i, i * 10000 + 5);
    return out;
}

bool give_properties(uint32_t light, const std::vector<uint8_t>& body) {
    uint32_t stream[0x10] = {};  // the memory stream: 0x24 bytes ({vt, size, data, ?, position, ..., open +0x1C})
    uint32_t* ps = stream;
    const uint8_t* bytes = body.data();
    const uint32_t count = static_cast<uint32_t>(body.size());
    const uint32_t ctor = kMemInStream, received = kPropsReceived;
    __try {
        __asm {
            mov ecx, ps
            push count
            push bytes
            call ctor
            mov ecx, light
            push ps
            call received
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

// Game thread: while our game joins a Remastered host, answer its property request for that host.
void host_properties_tick() {
    if (!g_dummy || !g_dummy_host) return;
    const uint32_t sess = deref(kSessManVar);
    const uint32_t light = session_light(sess);
    uint32_t wait = 0, asked = 0, lo = 0, hi = 0;
    if (!light || !read32(light + kLightPropsWait, &wait) || !(wait & 1) || !read32(light + kLightPropsHost, &asked) ||
        !read32(light + kLightLobby, &lo) || !read32(light + kLightLobby + 4, &hi) ||
        (static_cast<uint64_t>(hi) << 32 | lo) != g_dummy) {
        return;
    }
    const ULONGLONG now = GetTickCount64();
    if (now < g_props_next) return;
    g_props_next = now + 1000;
    const uint64_t host = g_dummy_host;
    const uint32_t record = reinterpret_cast<FindRecordFn>(kFindRecord)(light, nullptr, &host);
    uint32_t id = 0;
    uint8_t owner = 0;
    if (!record || !read32(record + kRecordPropsId, &id) || id != asked || !read8(record + kRecordHost, &owner) ||
        !owner) {
        if (++g_props_told <= 3) {
            LOG_INFO("[coop] Cross-play: our game waits for session properties, but not from the Remastered host's "
                     "record (record %08X, its +0x7C %08X against %08X asked, owner %u): left to the game",
                     record, id, asked, owner);
        }
        return;
    }
    const uint32_t most = most_members(sess);
    const std::vector<uint8_t> body = host_properties(most);
    const bool given = give_properties(light, body);
    uint32_t after = 0;
    read32(light + kLightPropsWait, &after);
    if (!given || (after & 1)) {
        if (++g_props_told <= 3) {
            LOG_ERROR("[coop] Cross-play: our game did not take the Remastered host's session properties (%s, wait "
                      "bits %08X): tried again in a second",
                      given ? "its reader refused them" : "the call faulted", after);
        }
        return;
    }
    LOG_INFO("[coop] Cross-play: gave our game the Remastered host's session properties (11, the most members %u)",
             most);
    g_props_given = true;
}

// Game thread: 5 s after our game entered a Remastered host's session, if it has not joined (session state 6), how
// its join stands, once: the join's state (SessionLight+0x98: 2 joined), the property wait (+0x120 bit 0, +0x124),
// whether we answered it, and each record (list +0x5C..+0x60): Steam id, state (+0x50, 2 connected), +0x7C, owner
// (+0x81), listed by the lobby (+0x82). Run xplay7 left only "Failed to connect" 12 s on.
constexpr uint32_t kLightJoinState = 0x98;
constexpr uint32_t kLightRecordsBegin = 0x5C;
constexpr uint32_t kRecordListed = 0x82;
constexpr ULONGLONG kJoinWatchMs = 5000;

void join_watch_tick() {
    if (!g_dummy || !g_entered_at || g_join_watched || GetTickCount64() - g_entered_at < kJoinWatchMs) return;
    g_join_watched = true;
    const uint32_t sess = deref(kSessManVar);
    const uint32_t state = sess ? deref(sess + kSessState) : 0;
    if (state == 6) return;
    std::string why;
    const uint32_t light = session_light(sess, &why);
    if (!light) {
        LOG_INFO("[coop] Cross-play: our game's join of the Remastered host's session, 5 s on: %s", why.c_str());
        return;
    }
    const uint32_t b = deref(light + kLightRecordsBegin), e = deref(light + kLightRecordsBegin + 4);
    std::string records;
    for (uint32_t at = b; at < e && at - b < 16 * 4; at += 4) {
        const uint32_t r = deref(at);
        uint32_t lo = 0, hi = 0, rs = 0, id = 0;
        uint8_t owner = 0, listed = 0;
        if (!r || !read32(r + kRecordSteamId, &lo) || !read32(r + kRecordSteamId + 4, &hi) ||
            !read32(r + kRecordState, &rs) || !read32(r + kRecordPropsId, &id) || !read8(r + kRecordHost, &owner) ||
            !read8(r + kRecordListed, &listed)) {
            records += " (unreadable)";
            continue;
        }
        char one[96];
        std::snprintf(one, sizeof(one), " %016llx state %u +7C %08X owner %u listed %u",
                      static_cast<unsigned long long>(static_cast<uint64_t>(hi) << 32 | lo), rs, id, owner, listed);
        records += one;
    }
    LOG_INFO("[coop] Cross-play: our game's join of the Remastered host's session, 5 s on: session state %u, join "
             "state %u, property wait %X for %08X (%s), records:%s",
             state, deref(light + kLightJoinState), deref(light + kLightPropsWait), deref(light + kLightPropsHost),
             g_props_given ? "answered" : "not answered", records.empty() ? " none" : records.c_str());
}

// ---------------------------------------------------------------- an invitation of our own making (10.3)
// What the game's builder makes while it hosts (SessionLight vt+0x10, 0x729B20, through the constructor 0x6F9BF0) is
// an NRSessionSearchResult: the session's attributes (+4, from SessionLight+0x88), the host's name (+0x10), the host's
// online id (+0x30: a counted SteamOnlineIDData, its Steam id), the lobby id as the result's data (+0x34 / +0x38, 8
// bytes) and DLNR's version (+0x3C). game::build_invitation serializes it (0x6F8EE0) behind [join type][flag]. The
// builder makes nothing while the game does not host, so the join's invitation is made here: an empty result
// (0x6F95D0: no attributes, no name), the host's online id from the game's id factory (as the accept makes one,
// 0x72B886), the lobby id as data in DLNR's memory (the result's destructor frees it there, 0x6F92FD), the version
// as the constructor sets it; then the game's serializer. Only the joiner's game reads it (JoinSession 0xD2D320 checks
// the data, 0x6F8D80); nothing of it goes to the Remastered host.
constexpr uint32_t kResultInit = 0x006F95D0;       // thiscall(result)
constexpr uint32_t kResultDtor = 0x006F9290;       // thiscall(result)
constexpr uint32_t kResultValid = 0x006F8D80;      // thiscall(result) -> al: it has data
constexpr uint32_t kResultSerialize = 0x006F8EE0;  // thiscall(result, ostream*) -> al; ret 4
constexpr uint32_t kResultOnlineId = 0x30;         // holder: a counted SteamOnlineIDData*
constexpr uint32_t kResultData = 0x34;             // void*, its size at +0x38
constexpr uint32_t kResultVersion = 0x3C;          // u16
constexpr uint32_t kIdSystem = 0x00705010;         // () -> the online id system ([0x1362E28], made if none)
constexpr uint32_t kIdMake = 0x00703A80;           // thiscall(system, holder* out, data*, size, 0) -> out; ret 0x10
constexpr uint32_t kHolderAssign = 0x00700710;     // thiscall(holder*, const holder* src); ret 4
constexpr uint32_t kHolderRelease = 0x00713470;    // thiscall(holder*)
constexpr uint32_t kNetSystem = 0x00709740;        // () -> DLNR's system ([0x13630B0])
constexpr uint32_t kNetVersion = 0x007090B0;       // thiscall(system) -> u16 (its +0x44)
constexpr uint32_t kNetAllocator = 0x00707E50;     // () -> DLNR's allocator: vt+0x28 alloc(size, align), vt+0x34 free
constexpr uint32_t kOutStreamCtor = 0x00592650;    // thiscall(stream, buf, cap); ret 8
constexpr uint32_t kOutStreamWrite = 0x00592910;   // thiscall(stream, src, n); ret 8
constexpr uint32_t kOutStreamSize = 0x00592780;    // thiscall(stream) -> bytes written
constexpr uint32_t kOutStreamDtor = 0x00467560;    // thiscall(stream)

using ThisFn = void(__fastcall*)(void*, void*);

// Game thread. False with `why` set when a step fails.
bool make_own_invitation(uint64_t lobby, uint64_t host, int32_t join_type, int32_t flag, std::vector<uint8_t>* out,
                         const char** why) {
    if (!lobby || !host || !out) {
        *why = "no lobby or host";
        return false;
    }
    alignas(16) uint8_t result[0x200] = {};
    alignas(16) uint8_t stream[0x80] = {};
    uint8_t buf[0x200] = {};
    reinterpret_cast<ThisFn>(kResultInit)(result, nullptr);
    bool ok = false;
    do {
        const uint32_t ids = reinterpret_cast<uint32_t(__cdecl*)()>(kIdSystem)();
        if (!ids) {
            *why = "the game's online id system is not there";
            break;
        }
        uint32_t made = 0;
        reinterpret_cast<void*(__fastcall*)(uint32_t, void*, uint32_t*, const uint64_t*, uint32_t, uint32_t)>(kIdMake)(
            ids, nullptr, &made, &host, 8, 0);
        if (!made) {
            *why = "the game made no online id for the host";
            break;
        }
        reinterpret_cast<void*(__fastcall*)(void*, void*, const uint32_t*)>(kHolderAssign)(result + kResultOnlineId,
                                                                                        nullptr, &made);
        reinterpret_cast<ThisFn>(kHolderRelease)(&made, nullptr);
        const uint32_t net = reinterpret_cast<uint32_t(__cdecl*)()>(kNetSystem)();
        const uint32_t alloc = net ? reinterpret_cast<uint32_t(__cdecl*)()>(kNetAllocator)() : 0;
        uint32_t avt = 0, alloc_fn = 0;
        if (!alloc || !read32(alloc, &avt) || !avt || !read32(avt + 0x28, &alloc_fn) || !alloc_fn) {
            *why = "DLNR's allocator is not there";
            break;
        }
        void* data = reinterpret_cast<void*(__fastcall*)(uint32_t, void*, uint32_t, uint32_t)>(alloc_fn)(alloc, nullptr,
                                                                                                     8, 0x10);
        if (!data) {
            *why = "DLNR's allocator gave nothing";
            break;
        }
        std::memcpy(data, &lobby, 8);
        std::memcpy(result + kResultData, &data, 4);
        const uint32_t eight = 8;
        std::memcpy(result + kResultData + 4, &eight, 4);
        const uint16_t version = reinterpret_cast<uint16_t(__fastcall*)(uint32_t, void*)>(kNetVersion)(net, nullptr);
        std::memcpy(result + kResultVersion, &version, 2);
        if (!reinterpret_cast<bool(__fastcall*)(void*, void*)>(kResultValid)(result, nullptr)) {
            *why = "the result is not valid";
            break;
        }
        reinterpret_cast<void(__fastcall*)(void*, void*, void*, uint32_t)>(kOutStreamCtor)(stream, nullptr, buf,
                                                                                         sizeof(buf));
        using WriteFn = void(__fastcall*)(void*, void*, const void*, uint32_t);
        reinterpret_cast<WriteFn>(kOutStreamWrite)(stream, nullptr, &join_type, 4);
        reinterpret_cast<WriteFn>(kOutStreamWrite)(stream, nullptr, &flag, 4);
        const bool serialized =
            reinterpret_cast<bool(__fastcall*)(void*, void*, void*)>(kResultSerialize)(result, nullptr, stream);
        const uint32_t written = reinterpret_cast<uint32_t(__fastcall*)(void*, void*)>(kOutStreamSize)(stream, nullptr);
        reinterpret_cast<ThisFn>(kOutStreamDtor)(stream, nullptr);
        if (!serialized || written <= 8 || written > sizeof(buf)) {
            *why = "the game's serializer refused it";
            break;
        }
        out->assign(buf, buf + written);
        ok = true;
    } while (false);
    reinterpret_cast<ThisFn>(kResultDtor)(result, nullptr);
    return ok;
}

std::string hex_of(const uint8_t* data, size_t size) {
    std::string hex;
    char b[4];
    for (size_t i = 0; i < size; ++i) {
        std::snprintf(b, sizeof(b), "%02X", data[i]);
        hex += b;
    }
    return hex;
}

// ---------------------------------------------------------------- the other PTDE players of a Remastered host's
// session (10.3). In a real lobby our game hears of each player who enters it (LobbyChatUpdate: 0x72BECB accepts
// (id, 0, 1)), and its packet path takes a player it does not know when the packet is connect info (type 0xC or
// 0x24: 0x72BCA5 accepts (id, 0, 0)). A record made either way waits in the member task (0x730DD0) for the other
// game's connect confirm (+0xB8) and for that lobby event (+0xB9), and an accept for a record that exists only sets
// +0xB9 (0x72B856). The synthetic lobby has no events: a PTDE player the host told us arrived is accepted as one who
// entered (its record sends our connect info, 0x730E80, and the other game's packet path takes it), and a record the
// packet path made for a PTDE player of our lobby gets its lobby event the same way. A player who left our lobby
// leaves the game's session as LobbyChatUpdate's leave does. Game thread only.
struct Fellow {
    bool present = false;  // in our PTC lobby now
    bool arrived = false;  // the host told us it arrived, and it runs PTDE
    bool member = false;   // accepted by us (a record was made or given its event)
    int tries = 0;         // accepts that made no record (at most kFellowTries)
    ULONGLONG next_try = 0;
};
constexpr int kFellowTries = 5;
std::map<uint64_t, Fellow> g_fellows;

void manage_fellows(uint32_t sess) {
    if (g_fellows.empty()) return;
    const uint32_t light = session_light(sess);
    const uint32_t state = deref(sess + kSessState);
    uint32_t lo = 0, hi = 0;
    // Our game is joining (4) or in (6) the synthetic lobby's session.
    const bool ours = g_dummy && light && (state == 4 || state == 6) && read32(light + kLightLobby, &lo) &&
                      read32(light + kLightLobby + 4, &hi) && (static_cast<uint64_t>(hi) << 32 | lo) == g_dummy;
    const ULONGLONG now = GetTickCount64();
    for (auto it = g_fellows.begin(); it != g_fellows.end();) {
        const uint64_t id = it->first;
        Fellow& f = it->second;
        const uint32_t record = ours ? reinterpret_cast<FindRecordFn>(kFindRecord)(light, nullptr, &id) : 0;
        if (!f.present) {
            uint32_t rs = 0;
            if (record && f.member && read32(record + kRecordState, &rs) && (rs == 1 || rs == 2)) {
                reinterpret_cast<LeaveFn>(kLeave)(record, nullptr, 2, kLeaveCode);
                bump(kLeaves);
                LOG_INFO("[coop] Cross-play: PTDE player %016llx left our lobby; its member leaves the game's session",
                         static_cast<unsigned long long>(id));
            }
            it = g_fellows.erase(it);
            continue;
        }
        if (ours && now >= f.next_try) {
            uint8_t event = 1;
            const bool waits = record && read8(record + kRecordLobbyEvent, &event) && event == 0;
            // Made once per stay in our lobby: a record whose handshake failed is not made again (as a lobby
            // member's entry event comes once).
            if (waits || (!record && !f.member && f.arrived && state == 6 && f.tries < kFellowTries)) {
                reinterpret_cast<AcceptFn>(kAccept)(light, nullptr, &id, 0, 1);
                bump(kAccepts);
                f.next_try = now + 2000;
                const uint32_t made = reinterpret_cast<FindRecordFn>(kFindRecord)(light, nullptr, &id);
                uint32_t rs = 0;
                if (made) read32(made + kRecordState, &rs);
                if (made) {
                    f.member = true;
                } else {
                    ++f.tries;
                }
                LOG_INFO("[coop] Cross-play: PTDE player %016llx %s (record %08X, state %u)",
                         static_cast<unsigned long long>(id),
                         waits ? "connecting to us: its lobby event given" : "arrived: made a member of the game's session",
                         made, rs);
            }
        }
        ++it;
    }
}

}  // namespace

// ---------------------------------------------------------------- API
void set_frame_sender(FrameSender fn) { g_sender = fn; }

void peer_game(uint64_t peer, uint8_t game) {
    if (!peer) return;
    AcquireSRWLockExclusive(&g_lock);
    Peer& p = g_peers[peer];
    const bool was = p.remastered && p.present;
    p.remastered = game == protocol::kGameRemastered;
    p.present = true;
    p.left_sent = false;
    ReleaseSRWLockExclusive(&g_lock);
    if (game == protocol::kGameRemastered) {
        InterlockedExchange(&g_any_remastered, 1);
        if (!was) LOG_INFO("[coop] Cross-play: %016llx runs Remastered", static_cast<unsigned long long>(peer));
    }
}

void peer_gone(uint64_t peer) {
    AcquireSRWLockExclusive(&g_lock);
    const auto it = g_peers.find(peer);
    if (it != g_peers.end()) {
        if (it->second.present) it->second.gone_at = GetTickCount64();
        it->second.present = false;
    }
    for (auto it = g_join_seen.begin(); it != g_join_seen.end();) it = it->first == peer ? g_join_seen.erase(it) : ++it;
    // Frames still held for it (its member never came into the game's session) count as held too long: run xplay6
    // could not tell whether the Remastered host's join frames ever came.
    for (auto f = g_in.begin(); f != g_in.end();) {
        if (f->from == peer) {
            f = g_in.erase(f);
            bump(kHeldDropped);
        } else {
            ++f;
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
}

void on_game_frame(uint64_t from, uint8_t game, uint8_t kind, uint8_t sub, uint8_t flags, const uint8_t* data,
                   uint32_t size) {
    uint32_t type = 0, body = 0;
    if (data && size >= 8) {
        std::memcpy(&type, data, 4);
        std::memcpy(&body, data + 4, 4);
    }
    // Only canonical frames of a Remastered peer of our session (crossplay-design 2: one PTDE frame per GameFrame).
    if (game != protocol::kGameRemastered || kind != 0 || !data || size < 8 || size > kFrameMax || body + 8 != size ||
        type >= kTypesBelow || !present_remastered(from)) {
        bump(kBadIn);
        return;
    }
    const bool join_type = type == 5 || type == 14 || type == 23 || type == 51;
    In f{from, GetTickCount64(), std::vector<uint8_t>(data, data + size),
         join_type || sub == 1 || (flags & protocol::kFrameReliable) != 0};
    AcquireSRWLockExclusive(&g_lock);
    // The join's own types (5 player number, 14 INFE block, 23 warp target, 51), once per peer: run xplay6 could not
    // tell whether the Remastered host's ever came.
    const bool first = join_type && g_join_seen.insert({from, type}).second;
    if (g_in.size() >= kInMax) {
        // Full (a long wait for a member): the oldest frame sent unreliable goes first (a newer one of its kind
        // follows), the join's own types and reliable frames last.
        auto drop = std::find_if(g_in.begin(), g_in.end(), [](const In& h) { return !h.keep; });
        g_in.erase(drop != g_in.end() ? drop : g_in.begin());
        bump(kHeldDropped);
    }
    g_in.push_back(std::move(f));
    ReleaseSRWLockExclusive(&g_lock);
    if (first) {
        LOG_INFO("[coop] Cross-play: type %u (%u bytes) came from Remastered %016llx (held until its member is in our "
                 "game's session)", type, body, static_cast<unsigned long long>(from));
    }
}

namespace {

// ---------------------------------------------------------------- how the others' characters are drawn (log)
// xplay21m (2026-12-03): a Remastered invader showed only its health bar in a PTDE invader's game, whether its data
// came late or on time; the PTDE host's view of it was not watched. What the game's character update (0xE4F380) draws
// a player's character with, logged while a Remastered player is in the session (between PTDE players nothing): its
// chr type (+0x70; type 9), the summon type of its player data (chr+0x414 -> +0x110; type 6 +0x50), the parts
// manager (chr+0x654, 0xF37EA0: +4 a countdown, +8 part files still loading, +0x15 its state; 14 parts of 0x44 from
// +0x1C, +0 the part shown and +4 the one wanted), chr+0x64D (set from 0xF37EA0's result), the draw record (chr+0x658:
// +0x90 drawn as a phantom, +0x91 the ghost shader, +0x98 the opacity: the model's +0x80 times PlayerIns vt+0x364,
// which is 1), and its first display group word (chr+0x264). A line when one of them changes (the opacity in steps of
// 0.05), at most 16 per character; the 14 parts once, when files stay loading for 5 s.
struct DrawSeen {
    uint32_t chr = 0;
    std::string last;
    int lines = 0;
    ULONGLONG loading_since = 0;
    bool parts_told = false;
    bool seen = false;
};
std::vector<DrawSeen> g_draw_seen;
ULONGLONG g_next_draw = 0;

std::string draw_line(uint32_t chr, uint32_t* loading) {
    uint32_t pgd = 0, parts = 0, rec = 0, type = 0, number = 0, wait = 0, groups = 0, raw = 0;
    uint8_t summon = 0xFF, busy = 0, state = 0, on = 0, slot = 0;
    float opacity = -1.0f;
    *loading = 0;
    read32(chr + 0x414, &pgd);
    read32(chr + 0x654, &parts);
    read32(chr + 0x658, &rec);
    read32(chr + 0x70, &type);
    read8(chr + 0x64D, &busy);
    read32(chr + 0x264, &groups);
    if (pgd) {
        read32(pgd + 0x8, &number);
        read8(pgd + 0x110, &summon);
    }
    if (parts) {
        read32(parts + 0x4, &wait);
        read32(parts + 0x8, loading);
        read8(parts + 0x15, &state);
    }
    if (rec && read32(rec + 0x98, &raw)) std::memcpy(&opacity, &raw, 4);
    if (rec) {
        read8(rec + 0x90, &on);
        read8(rec + 0x91, &slot);
    }
    char text[256];
    std::snprintf(text, sizeof(text), "player number %u, chr type %d, summon type %u; parts: %u loading, countdown %d, "
                  "state %u, 64D %u; drawn as a phantom %u, ghost shader %u, opacity %.2f; groups %08X",
                  number, static_cast<int>(type), summon, *loading, static_cast<int>(wait), state, busy, on & 0x7F,
                  slot, static_cast<int>(opacity * 20.0f + 0.5f) / 20.0f, groups);
    return text;
}

std::string parts_line(uint32_t chr) {
    uint32_t parts = 0;
    if (!read32(chr + 0x654, &parts) || !parts) return "no parts manager";
    std::string s;
    for (uint32_t i = 0; i < 14; ++i) {
        uint32_t shown = 0, wanted = 0;
        read32(parts + 0x1C + i * 0x44, &shown);
        read32(parts + 0x1C + i * 0x44 + 4, &wanted);
        char one[32];
        std::snprintf(one, sizeof(one), "%s%u:%d/%d", s.empty() ? "" : " ", i, static_cast<int>(shown),
                      static_cast<int>(wanted));
        s += one;
    }
    return s;
}

void draw_watch_tick() {
    const ULONGLONG now = GetTickCount64();
    if (now < g_next_draw) return;
    g_next_draw = now + 500;
    for (DrawSeen& d : g_draw_seen) d.seen = false;
    for (const uint32_t chr : game::remote_player_chrs()) {
        auto it = std::find_if(g_draw_seen.begin(), g_draw_seen.end(), [&](const DrawSeen& d) { return d.chr == chr; });
        if (it == g_draw_seen.end()) {
            g_draw_seen.push_back({});
            it = g_draw_seen.end() - 1;
            it->chr = chr;
        }
        it->seen = true;
        uint32_t loading = 0;
        const std::string line = draw_line(chr, &loading);
        if (line != it->last && it->lines < 16) {
            ++it->lines;
            LOG_INFO("[coop] Cross-play: character %08X is drawn with %s", chr, line.c_str());
        }
        it->last = line;
        if (!loading) {
            it->loading_since = 0;
        } else if (!it->loading_since) {
            it->loading_since = now;
        } else if (!it->parts_told && now - it->loading_since >= 5000) {
            it->parts_told = true;
            LOG_INFO("[coop] Cross-play: character %08X has had part files loading for 5 s; its parts (shown/wanted): "
                     "%s", chr, parts_line(chr).c_str());
        }
    }
    g_draw_seen.erase(std::remove_if(g_draw_seen.begin(), g_draw_seen.end(), [](const DrawSeen& d) { return !d.seen; }),
                      g_draw_seen.end());
}

// ---------------------------------------------------------------- a phantom made after its arrival (shown)
// The game makes a phantom's copy hidden: 0xEE2B10 clears chr+0x1FE bit 7, the display bit (0xE4B2C0 / 0xE6CE60 hide
// the model without it), for chr types 1, 2 and 12. The arrival then shows it. The arriving player's game sends a Lua
// event (packet 12: global_event.lua SummonMotion_wait). Every game runs it for that player's number; it sets the bit
// and plays 6951, the fade-in. A Remastered member is made in our session later than a PTDE one would be
// (manage_members), so its copy can come after that event, which then found no character. The copy then stayed hidden
// for good: only its health bar showed (xplay21f, 21m; Remastered games did the same with PTDE invaders). So the copy
// of a Remastered phantom that is still hidden kShowLateMs after we first saw it is shown here, once. Hiding by the
// game later on is left alone.
constexpr uint32_t kChrType = 0x70;
constexpr uint32_t kChrDisplay = 0x1FE;
constexpr uint8_t kDisplayBit = 0x80;
constexpr ULONGLONG kShowLateMs = 5000;  // the arrival shows a copy made on time within 0.3 s (xplay21m)
struct LateCopy {
    uint32_t chr = 0;
    ULONGLONG first = 0;
    bool done = false;
    bool seen = false;
};
std::vector<LateCopy> g_late;
ULONGLONG g_next_late = 0;

bool phantom_type(uint32_t type) { return type == 1 || type == 2 || type == 12; }

void late_copy_tick(ULONGLONG now) {
    if (now < g_next_late) return;
    g_next_late = now + 500;
    for (LateCopy& c : g_late) c.seen = false;
    for (const party::Remote& r : party::remotes()) {
        if (!r.chr || !present_remastered(r.steam_id)) continue;
        auto it = std::find_if(g_late.begin(), g_late.end(), [&](const LateCopy& c) { return c.chr == r.chr; });
        if (it == g_late.end()) {
            g_late.push_back({});
            it = g_late.end() - 1;
            it->chr = r.chr;
            it->first = now;
        }
        it->seen = true;
        uint32_t type = 0;
        uint8_t display = 0;
        if (it->done || !read32(r.chr + kChrType, &type) || !read8(r.chr + kChrDisplay, &display)) continue;
        if (display & kDisplayBit) {
            it->done = true;  // shown by the game: its arrival came
            continue;
        }
        if (!phantom_type(type) || now - it->first < kShowLateMs) continue;
        it->done = true;
        *reinterpret_cast<volatile uint8_t*>(static_cast<uintptr_t>(r.chr + kChrDisplay)) = display | kDisplayBit;
        LOG_INFO("[coop] Cross-play: Remastered player %016llx's character %08X (chr type %u) was still hidden %.1f s "
                 "after it came: its arrival came before the character was made here; shown",
                 static_cast<unsigned long long>(r.steam_id), r.chr, type, (now - it->first) / 1000.0);
    }
    g_late.erase(std::remove_if(g_late.begin(), g_late.end(), [](const LateCopy& c) { return !c.seen; }),
                 g_late.end());
}

}  // namespace

void tick() {
    if (!g_any_remastered) return;  // PTDE players only: nothing here has touched the game
    if (g_hooks == Hooks::None) install_hooks();
    if (g_hooks != Hooks::In) return;
    lobby_enter_tick();
    host_properties_tick();
    join_watch_tick();
    const uint32_t sess = deref(kSessManVar);
    if (sess) {
        manage_members(sess);
        manage_fellows(sess);
        fill_assess(sess);
    }
    // Only while a Remastered player is in the session: g_any_remastered stays set, and a later PTDE-only session
    // logged the draw lines (found, 645cddf).
    if (!game::loading() && any_present_remastered()) {
        draw_watch_tick();
        late_copy_tick(GetTickCount64());
    } else {
        g_draw_seen.clear();
        g_late.clear();
    }
    const ULONGLONG now = GetTickCount64();
    if (now >= g_next_log) {
        g_next_log = now + 60000;
        LONG s[kStatCount];
        LONG any = 0;
        for (int i = 0; i < kStatCount; ++i) any |= s[i] = InterlockedExchange(&g_stats[i], 0);
        if (any) {
            LOG_INFO("[coop] Cross-play, last minute: %ld frames to Remastered players, %ld from them into the game "
                     "(%ld held too long, %ld not taken), %ld native packets kept from Steam, members %ld made / %ld "
                     "connected / %ld left",
                     s[kOut], s[kIn], s[kHeldDropped], s[kBadIn], s[kSwallowed], s[kAccepts], s[kConnects], s[kLeaves]);
        }
    }
}

uint64_t game_lobby(std::string* why) {
    const uint32_t sess = deref(kSessManVar);
    const uint32_t light = session_light(sess, why);
    if (!light) return 0;
    uint32_t lo = 0, hi = 0;
    const bool read = read32(light + kLightLobby, &lo) && read32(light + kLightLobby + 4, &hi);
    const uint64_t lobby = read ? static_cast<uint64_t>(hi) << 32 | lo : 0;
    if (!lobby && why) {
        char text[160];
        std::snprintf(text, sizeof(text), "our game's session (SteamSessionLight %08X, session state %u) has no Steam "
                      "lobby yet", light, deref(sess + kSessState));
        *why = text;
    }
    return lobby;
}

void note_invitation(const uint8_t* data, uint32_t size, uint64_t self) {
    if (!g_invite.empty() || !data || size < 16) return;
    static bool told = false;
    const uint64_t lobby = game_lobby();
    if (!lobby) return;
    auto find_all = [&](uint64_t v) {
        std::vector<size_t> at;
        for (size_t i = 8; i + 8 <= size; ++i) {
            if (std::memcmp(data + i, &v, 8) == 0) at.push_back(i);
        }
        return at;
    };
    const std::vector<size_t> at = find_all(lobby);
    const std::vector<size_t> self_at = self ? find_all(self) : std::vector<size_t>();
    if (at.size() != 1) {
        if (!told) {
            told = true;
            LOG_ERROR("[coop] Cross-play: our lobby %016llx is in our invitation %zu time(s), not once; it cannot be "
                      "the pattern (%u bytes): %s",
                      static_cast<unsigned long long>(lobby), at.size(), size, hex_of(data, size).c_str());
        }
        return;
    }
    g_invite.assign(data, data + size);
    g_invite_lobby_at = at[0];
    g_invite_self_at = self_at.size() == 1 ? self_at[0] : 0;
    // Kept as the pattern only for when our own making fails at a Remastered host's join (make_invitation), so not
    // logged here. The cross-check, once per run: ours for the same lobby and host must be the game's own where the
    // joiner's game reads it, the first 14 bytes (join type, flag, the serializer's header) and the end from the
    // host's online id (its Steam id, the data's size, the lobby). Between them the game's has the session's
    // attributes and the host's name, which ours leaves out (our game takes the Remastered host's lobby properties,
    // host_properties_tick), so the two always differ in size and from byte 14 (xplay19: 35 bytes against 159, and
    // every cross join used ours). Silent when the check holds; a line only for a fault.
    int32_t join_type = 0, flag = 0;
    std::memcpy(&join_type, data, 4);
    std::memcpy(&flag, data + 4, 4);
    std::vector<uint8_t> mine;
    const char* why = nullptr;
    if (!self || !make_own_invitation(lobby, self, join_type, flag, &mine, &why)) {
        LOG_ERROR("[coop] Cross-play: our game could not make an invitation of its own (%s); joining a Remastered "
                  "host would take the game's own as the pattern (%u bytes): %s",
                  self ? why : "no Steam id", size, hex_of(data, size).c_str());
        return;
    }
    constexpr size_t kHead = 14;
    const size_t end_at =
        g_invite_self_at && g_invite_self_at < g_invite_lobby_at ? g_invite_self_at : g_invite_lobby_at;
    const size_t end = size - end_at;
    if (mine.size() >= kHead + end && std::memcmp(mine.data(), data, kHead) == 0 &&
        std::memcmp(mine.data() + mine.size() - end, data + end_at, end) == 0) {
        return;
    }
    LOG_ERROR("[coop] Cross-play: our own invitation is not the game's own in its header or its end from the host's "
              "id, so joining a Remastered host may fail; ours (%zu bytes): %s; the game's (%u bytes, our lobby at "
              "+%zu, our Steam id at +%zu): %s",
              mine.size(), hex_of(mine.data(), mine.size()).c_str(), size, g_invite_lobby_at, g_invite_self_at,
              hex_of(data, size).c_str());
}

uint64_t synthetic_lobby(uint64_t host) {
    // Universe 1, account type 8 (chat, as lobbies), instance 0x7FFFF (no lobby uses it), the host's account number.
    return 0x0187FFFF00000000ull | (host & 0xFFFFFFFFull);
}

bool make_invitation(uint64_t lobby, uint64_t host, int32_t join_type, int32_t flag, std::vector<uint8_t>* out) {
    if (!out) return false;
    const char* why = nullptr;
    if (make_own_invitation(lobby, host, join_type, flag, out, &why)) {
        LOG_INFO("[coop] Cross-play: invitation for synthetic lobby %016llx, of our own making (%zu bytes): %s",
                 static_cast<unsigned long long>(lobby), out->size(), hex_of(out->data(), out->size()).c_str());
        return true;
    }
    if (g_invite.empty()) {
        LOG_ERROR("[coop] Cross-play: our game could not make an invitation for synthetic lobby %016llx (%s)",
                  static_cast<unsigned long long>(lobby), why);
        return false;
    }
    // The game's own invitation as the pattern: the lobby and the host's id put in.
    *out = g_invite;
    std::memcpy(out->data(), &join_type, 4);
    std::memcpy(out->data() + 4, &flag, 4);
    std::memcpy(out->data() + g_invite_lobby_at, &lobby, 8);
    if (g_invite_self_at) std::memcpy(out->data() + g_invite_self_at, &host, 8);
    LOG_INFO("[coop] Cross-play: our own making of the invitation failed (%s); the game's own as the pattern instead "
             "(the host's id %s)",
             why, g_invite_self_at ? "put in" : "NOT found in it");
    return true;
}

bool enter_remastered_session(uint64_t host, uint64_t lobby, const std::vector<uint64_t>& members) {
    g_enter_due = false;
    if (!host || !lobby) {
        g_dummy = 0;
        return true;
    }
    InterlockedExchange(&g_any_remastered, 1);
    if (g_hooks == Hooks::None) install_hooks();
    if (g_hooks != Hooks::In) return false;
    if (!chain_matchmaking()) {
        LOG_ERROR("[coop] Cross-play: Steam's matchmaking interface was not found; cannot join a Remastered host");
        return false;
    }
    g_dummy_host = host;
    g_dummy_members = members;
    g_dummy = lobby;
    g_entered_at = 0;
    g_join_watched = false;
    g_props_given = false;
    LOG_INFO("[coop] Cross-play: joining the Remastered host %016llx through synthetic lobby %016llx (%zu member(s))",
             static_cast<unsigned long long>(host), static_cast<unsigned long long>(lobby), members.size());
    return true;
}

void set_ptde_fellows(const std::vector<std::pair<uint64_t, bool>>& fellows) {
    for (auto& [id, f] : g_fellows) f.present = false;
    for (const auto& [id, arrived] : fellows) {
        if (!id) continue;
        Fellow& f = g_fellows[id];
        f.present = true;
        f.arrived = arrived;
    }
}

// A player who left keeps their record (peer_gone) for routed's kSwallowAfterMs, edition and all; whether they play
// Remastered is what they said in this stay, so a record counts only while present. Until 2026-12-05 a gone record
// counted too, and nothing set it back when the same account came back on PTDE (ec81a83's case): xc F3, a PTDE guest
// asked a returning PTDE player as "Remastered" (party.cpp's quick asking schedule for the other edition). Back on
// Remastered, peer_game makes the record present again.
bool is_remastered_peer(uint64_t peer) { return present_remastered(peer); }

namespace {
// Remastered's m13_00 (MSB): bonfire object o0200_0003 1301962 at (21.40, -157.50, 250.67), its character c1000_0003
// 1300962, its Player part c0000_0003 1300982 at (21.60, -157.30, 252.70), rotation 0, which the warp list's 21st
// entry {220, 1301962, 2020} travels to. Ours: the Catacombs' first bonfire 1302960 (object at (43.90, -119.08,
// 202.85), 67 m away and 38 m up, the nearest of our two there) and the map's start, Player part c0000_0001 1300999
// at (45.26, -112.00, 180.06).
constexpr StandIn kVamos[] = {
    {1302960, 0x0D000000, 21.60f, -157.30f, 252.70f, 0.0f},  // for the warp id 1302962
    {1300999, 0x0D000000, 21.60f, -157.30f, 252.70f, 0.0f},  // for the warp point 1300982
};
}  // namespace

bool stand_in(int32_t id, StandIn* out) {
    const StandIn* s = id == 1302962 ? &kVamos[0] : id == 1300982 ? &kVamos[1] : nullptr;
    if (s && out) *out = *s;
    return s != nullptr;
}

int32_t own_bonfire(int32_t id) {
    StandIn s;
    return stand_in(id, &s) ? s.own : id;
}

}  // namespace coop::crossplay
