// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#include "handout.h"

#include "handout_pair.h"
#include "hook.h"
#include "log.h"

#include <windows.h>

#include <cstdint>
#include <cstdio>

namespace coop::handout {

namespace {

// The session host's game hands each enemy to the member that bids the most for it (0xE57850 -> 0xE558F0, every
// second in a session: netrate.cpp). 0xE558F0 drops the members that left, then settles every pair of members' bid
// lists, at 0xE559DD:
//   mov eax,[ebx+174h] / mov edi,[eax] / cmp edi,eax / je end / (for each member, each later member)
//   push [esi+8] / push ebp / call 0x46FF00 / ... / end: pop edi / pop esi / pop ebp / pop ebx / ret 4
// with ebx the hand-out (WorldChrMan+0x2B4) and +0x174 its member list. The pair step walks the later member's list
// for every entry of the earlier one's: with players in different places (lists that share nothing, the walks never
// stop early) 32 players with 160 enemies each took 12 ms a hand-out, 64 took 50 ms (measured in the game,
// 2026-11-25). settle_pass (handout_pair.h) gives the same results, in the same order, in time linear in the entries:
// under 0.5 ms for 64 players with 160 enemies each in any arrangement. Checked against the game's own machine code of
// the pair step on a million random hand-outs (every list, count and freed entry identical), and in the game on 300
// more made in its network heap (stress.cpp, handouttest).
// Remastered: the same loop at 0x353FFD in 0x353F40 (PTDE 0xE559DD in 0xE558F0; called from the session tick at
// 0x351A1C), rsi = the hand-out (PTDE ebx), its member list's sentinel at +0x2D8 (PTDE +0x174), the pair step
// 0x3546D0(A, B) (PTDE 0x46FF00). A mid-hook on the loop's first instruction runs the pass and continues at the
// function's own end (0x354047: the saved registers restored from the frame, ret), as PTDE's jump to 0xE55A20 did.
// The record and node layouts (handout_pair.h) were read in the Remastered pair step, and settle_pass was checked
// against Remastered's own machine code of 0x354660..0x3547B4 on 300,000 random hand-outs (every list, count and freed
// entry identical; harness scratchpad h64/handout_fuzz64.cpp, 2026-12-01). Not yet run in the game.
constexpr uintptr_t kPassSite = 0x353FFD;  // PTDE 0xE559DD: mov rax,[rsi+2D8h]
constexpr uintptr_t kPassEnd = 0x354047;   // PTDE 0xE55A20
constexpr uintptr_t kMembers = 0x2D8;      // PTDE 0x174
static const uint8_t kPassCode[7] = {0x48, 0x8B, 0x86, 0xD8, 0x02, 0x00, 0x00};
// The remove walk and the pair step (0x354660..0x3546C9 and 0x3546D0..0x3547B4; PTDE 0x46FEB0..0x46FFD2 in one),
// whose logic settle_pass repeats. Hashed apart: the bytes between them are not code.
constexpr uintptr_t kPairCode = 0x354660, kPairCodeSize = 0x69;    // PTDE 0x46FEB0, 290 bytes, hash 0x5A208EA9
constexpr uintptr_t kPairCode2 = 0x3546D0, kPairCode2Size = 0xE4;
constexpr uint32_t kPairCodeHash = 0x5356A9D9;  // FNV-1a over both (Remastered 1.03.1)

int g_most_members = 1;  // the most members a pass had so far (logged when it grows)
bool g_plain_logged = false;
volatile LONG g_passes = 0;
PassStats g_last;
double g_last_ms = 0, g_most_ms = 0;

uint32_t fnv1a(const uint8_t* p, size_t n, uint32_t h = 0x811C9DC5u) {
    for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 0x01000193u;
    return h;
}

void run_pass(MemberNode* head) {
    LARGE_INTEGER t0, t1, f;
    QueryPerformanceCounter(&t0);
    const PassStats st = settle_pass(head);
    QueryPerformanceCounter(&t1);
    QueryPerformanceFrequency(&f);
    const double ms = static_cast<double>(t1.QuadPart - t0.QuadPart) * 1000.0 / static_cast<double>(f.QuadPart);
    g_last = st;
    g_last_ms = ms;
    if (ms > g_most_ms) g_most_ms = ms;
    InterlockedIncrement(&g_passes);
    if (st.members > g_most_members) {
        g_most_members = st.members;
        LOG_INFO("[coop] Enemy hand-out: %d players, %d bids, %d of %d pairs shared an enemy, %.3f ms", st.members,
                 st.entries, st.pairs_run, st.pairs, ms);
    }
    if (st.plain && !g_plain_logged) {
        g_plain_logged = true;
        LOG_INFO("[coop] Enemy hand-out: a member was listed twice; that pass ran the game's own pairwise walk");
    }
}

void hk_pass(Regs& r) {
    uintptr_t head = 0;
    if (!read_ptr(r.rsi + kMembers, &head) || !head) return;  // the game's loop runs (it reads the same field)
    run_pass(reinterpret_cast<MemberNode*>(head));
    jump_rva(r, kPassEnd);  // the function's own end: rbx, rbp, rsi from the frame, pop rdi, ret
}

}  // namespace

void describe(char* out, size_t size) {
    std::snprintf(out, size, "handout passes %ld, last: %d members %d bids %d/%d pairs %.4f ms, slowest %.4f ms",
                  g_passes, g_last.members, g_last.entries, g_last.pairs_run, g_last.pairs, g_last_ms, g_most_ms);
}

bool install() {
    if (!bytes_match(kPassSite, kPassCode, sizeof(kPassCode))) {
        LOG_ERROR("[coop] Enemy hand-out: the game's pair loop at 0x%llX is not this build's; left as it is",
                  static_cast<unsigned long long>(image() + kPassSite));
        return false;
    }
    const uint32_t hash = fnv1a(at<const uint8_t>(kPairCode2), kPairCode2Size,
                                fnv1a(at<const uint8_t>(kPairCode), kPairCodeSize));
    if (hash != kPairCodeHash) {
        LOG_ERROR("[coop] Enemy hand-out: the game's pair step at 0x%llX is not this build's (hash %08X); left as "
                  "it is", static_cast<unsigned long long>(image() + kPairCode), hash);
        return false;
    }
    if (!mid_hook(kPassSite, kPassCode, sizeof(kPassCode), &hk_pass)) {
        LOG_ERROR("[coop] Enemy hand-out: the pair loop could not be hooked (%s); left as it is", last_error());
        return false;
    }
    LOG_INFO("[coop] Enemy hand-out: pairs settled by lookups (the game's results, linear time)");
    return true;
}

}  // namespace coop::handout
