// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#include "crossplay.h"

#include "../shared/protocol.h"
#include "hook.h"
#include "log.h"
#include "steam_abi.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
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
constexpr uint32_t kSessLight = 0xFC;          // DLNR SteamSessionLight* (vtable kSessLightVt)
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

constexpr DWORD kHoldMs = 15000;        // a frame for a member not in the session yet waits this long
constexpr DWORD kSwallowAfterMs = 30000;  // native traffic to a peer that left still ends at Steam this long
constexpr size_t kInMax = 4096;

// ---------------------------------------------------------------- state
struct Peer {
    bool remastered = false;
    bool present = false;     // in our PTC session
    DWORD gone_at = 0;        // when it left (present false)
    bool left_sent = false;   // its record was asked to leave
    DWORD next_accept = 0;    // accept retry pacing
    int accepts = 0;
};

struct In {
    uint64_t from;
    DWORD at;
    std::vector<uint8_t> frame;  // [type][size][payload], plaintext
};

SRWLOCK g_lock = SRWLOCK_INIT;
std::map<uint64_t, Peer> g_peers;
std::deque<In> g_in;
FrameSender g_sender = nullptr;
volatile LONG g_any_remastered = 0;  // set once: from then on the hooks are in (or failed)

enum class Hooks { None, In, Failed };
Hooks g_hooks = Hooks::None;

// Counters for the minute's log line (bumped on the game thread and Steam's, hence interlocked).
enum Stat { kOut, kIn, kHeldDropped, kBadIn, kSwallowed, kAccepts, kConnects, kLeaves, kStatCount };
volatile LONG g_stats[kStatCount] = {};
void bump(Stat s) { InterlockedIncrement(&g_stats[s]); }
DWORD g_next_log = 0;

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
bool routed(uint64_t id, DWORD now) {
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

// At the entry of the receive poll (game thread): every held frame whose member is in the session.
void __cdecl inject_frames(uint32_t sess) {
    if (!g_any_remastered || !sess) return;
    std::deque<In> todo;
    AcquireSRWLockExclusive(&g_lock);
    todo.swap(g_in);
    ReleaseSRWLockExclusive(&g_lock);
    if (todo.empty()) return;
    const DWORD now = GetTickCount();
    std::deque<In> keep;
    for (In& f : todo) {
        const uint32_t member = member_of(sess, f.from);
        if (!member) {
            if (now - f.at < kHoldMs && present_remastered(f.from)) {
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

uint32_t session_light(uint32_t sess) {
    const uint32_t light = deref(sess + kSessLight);
    uint32_t vt = 0;
    return light && read32(light, &vt) && vt == kSessLightVt ? light : 0;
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
    if ((channel == 0 || channel == 1) && routed(id, GetTickCount())) {
        bump(kSwallowed);
        return true;
    }
    return g_net_send(self, edx, id, data, size, type, channel);
}

bool __fastcall net_close(void* self, void* edx, uint64_t id) {
    if (routed(id, GetTickCount())) return true;
    return g_net_close(self, edx, id);
}

bool __fastcall net_close_channel(void* self, void* edx, uint64_t id, int channel) {
    if ((channel == 0 || channel == 1) && routed(id, GetTickCount())) return true;
    return g_net_close_channel(self, edx, id, channel);
}

bool __fastcall net_state(void* self, void* edx, uint64_t id, P2PSessionState_t* st) {
    const bool ok = g_net_state(self, edx, id, st);
    if (st && routed(id, GetTickCount()) && (!ok || !st->m_bConnectionActive)) {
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
    const DWORD now = GetTickCount();
    std::vector<std::pair<uint64_t, Peer>> peers;
    AcquireSRWLockShared(&g_lock);
    for (const auto& [id, p] : g_peers) {
        if (p.remastered) peers.emplace_back(id, p);
    }
    ReleaseSRWLockShared(&g_lock);
    for (auto& [id, p] : peers) {
        const uint32_t record = reinterpret_cast<FindRecordFn>(kFindRecord)(light, nullptr, &id);
        if (p.present) {
            if (record || !in_session || static_cast<int32_t>(now - p.next_accept) < 0) continue;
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
constexpr DWORD kEnterWaitMs = 15000;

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
uint64_t g_dummy = 0;           // the synthetic lobby we answer for (game thread)
uint64_t g_dummy_host = 0;
std::vector<uint64_t> g_dummy_members;
bool g_enter_due = false;       // the game asked to join it: its lobby entry is handed over in tick
DWORD g_enter_since = 0;
void** g_mm_copy = nullptr;
void** g_mm_prev = nullptr;     // the vtable the game's matchmaking interface had before ours (steam.cpp's)

void* mm_prev(int slot) { return g_mm_prev[slot]; }

uint64_t __fastcall mm_join(void* self, void* edx, uint64_t lobby) {
    if (g_dummy && lobby == g_dummy) {
        g_enter_due = true;
        g_enter_since = GetTickCount();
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
    const uint32_t light = sess ? session_light(sess) : 0;
    uint32_t lo = 0, hi = 0;
    const bool asked = light && read32(light + kLightLobby, &lo) && read32(light + kLightLobby + 4, &hi) &&
                       (static_cast<uint64_t>(hi) << 32 | lo) == g_dummy;
    if (!asked) {
        if (GetTickCount() - g_enter_since > kEnterWaitMs) {
            g_enter_due = false;
            LOG_ERROR("[coop] Cross-play: our game asked to join the Remastered host's session but its session holds "
                      "another lobby; the join is left to time out");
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
    DWORD next_try = 0;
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
    const DWORD now = GetTickCount();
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
        if (ours && static_cast<int32_t>(now - f.next_try) >= 0) {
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
        if (it->second.present) it->second.gone_at = GetTickCount();
        it->second.present = false;
    }
    for (auto f = g_in.begin(); f != g_in.end();) f = f->from == peer ? g_in.erase(f) : f + 1;
    ReleaseSRWLockExclusive(&g_lock);
}

void on_game_frame(uint64_t from, uint8_t game, uint8_t kind, uint8_t sub, uint8_t flags, const uint8_t* data,
                   uint32_t size) {
    (void)sub;
    (void)flags;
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
    In f{from, GetTickCount(), std::vector<uint8_t>(data, data + size)};
    AcquireSRWLockExclusive(&g_lock);
    if (g_in.size() >= kInMax) {
        g_in.pop_front();
        bump(kHeldDropped);
    }
    g_in.push_back(std::move(f));
    ReleaseSRWLockExclusive(&g_lock);
}

void tick() {
    if (!g_any_remastered) return;  // PTDE players only: nothing here has touched the game
    if (g_hooks == Hooks::None) install_hooks();
    if (g_hooks != Hooks::In) return;
    lobby_enter_tick();
    const uint32_t sess = deref(kSessManVar);
    if (sess) {
        manage_members(sess);
        manage_fellows(sess);
        fill_assess(sess);
    }
    const DWORD now = GetTickCount();
    if (static_cast<int32_t>(now - g_next_log) >= 0) {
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

uint64_t game_lobby() {
    const uint32_t sess = deref(kSessManVar);
    const uint32_t light = sess ? session_light(sess) : 0;
    uint32_t lo = 0, hi = 0;
    if (!light || !read32(light + kLightLobby, &lo) || !read32(light + kLightLobby + 4, &hi)) return 0;
    return static_cast<uint64_t>(hi) << 32 | lo;
}

void note_invitation(const uint8_t* data, uint32_t size) {
    if (!g_invite.empty() || !data || size < 16) return;
    static bool told = false;
    const uint64_t lobby = game_lobby();
    if (!lobby) return;
    std::vector<size_t> at;
    for (size_t i = 8; i + 8 <= size; ++i) {
        if (std::memcmp(data + i, &lobby, 8) == 0) at.push_back(i);
    }
    std::string hex;
    char b[4];
    for (uint32_t i = 0; i < size; ++i) {
        std::snprintf(b, sizeof(b), "%02X", data[i]);
        hex += b;
    }
    if (at.size() != 1) {
        if (!told) {
            told = true;
            LOG_ERROR("[coop] Cross-play: our lobby %016llx is in our invitation %zu time(s), not once; it cannot be "
                      "the pattern (%u bytes): %s",
                      static_cast<unsigned long long>(lobby), at.size(), size, hex.c_str());
        }
        return;
    }
    g_invite.assign(data, data + size);
    g_invite_lobby_at = at[0];
    LOG_INFO("[coop] Cross-play: our invitation (%u bytes, our lobby %016llx at +%zu) kept as the pattern for joining a "
             "Remastered host: %s",
             size, static_cast<unsigned long long>(lobby), at[0], hex.c_str());
}

uint64_t synthetic_lobby(uint64_t host) {
    // Universe 1, account type 8 (chat, as lobbies), instance 0x7FFFF (no lobby uses it), the host's account number.
    return 0x0187FFFF00000000ull | (host & 0xFFFFFFFFull);
}

bool make_invitation(uint64_t lobby, int32_t join_type, int32_t flag, std::vector<uint8_t>* out) {
    if (g_invite.empty() || !out) return false;
    *out = g_invite;
    std::memcpy(out->data(), &join_type, 4);
    std::memcpy(out->data() + 4, &flag, 4);
    std::memcpy(out->data() + g_invite_lobby_at, &lobby, 8);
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

bool is_remastered_peer(uint64_t peer) {
    AcquireSRWLockShared(&g_lock);
    const auto it = g_peers.find(peer);
    const bool yes = it != g_peers.end() && it->second.remastered;
    ReleaseSRWLockShared(&g_lock);
    return yes;
}

}  // namespace coop::crossplay
