// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// The party list (Remastered), kWide (72) members wide.
//
// PTDE (src/coop/partylist.cpp) widens PartyMemberInfo ([GameMan+0xBEC], four entries) to kWide (72) entries: the
// fields after the entries move before the list, every access to them gets a new displacement and every loop bound
// over the entries a new immediate, from a sweep of the party's code. The same here.
//
// Remastered's PartyMemberInfo ([GameMan+0xCC8], getter 0x2C9C90; made once with GameMan: 0x2C5B43 allocates 0xC8
// bytes, 0x2E8D20 builds it) is a vtable (+0), five counts (+8 white, +0xC black, +0x10 intruder, +0x14 the entries in
// use, +0x18 the members plus the NPC summons; PTDE +4 .. +0x14), six entries of 0x14 bytes from +0x1C {handle, type 0
// own / 1 player / 2 NPC, state, f1, f2} (PTDE four from +0x18), and its own fields after them: the NPC summons'
// handles +0x94 .. +0xA4 (five; PTDE three, +0x68 .. +0x70) and their count +0xA8 (PTDE +0x74), the scripted summon
// +0xAC .. +0xB8 (state, the slot +0xB0 that "is client" tests read, flag, id; PTDE +0x78 .. +0x84), +0xC0 the debug
// menu (a pointer; PTDE +0x88). Every offset this module takes or gives is Remastered's.
//
// More entries need room from +0x94 on. Those fields move before the list instead: the block is 0x38 bytes longer at
// the front (the 0x34 bytes of fields and 4 to keep the list 8-aligned), the list's pointer is 0x38 into it, and
// every access to one of them (+0x94 .. +0xC7, all 32-bit displacements) becomes -0x34 .. -0x01 (o - 0xC8), the same
// instruction with only its displacement changed. The entries themselves are reached by index or by a pointer stepped
// 0x14 at a time, so they only need their bounds: each loop's 6 becomes kWide (5, the last pair of a compaction,
// kWide - 1; every bound is an 8-bit immediate or wider, so up to 127 entries fit the same instructions).
// Found by a sweep (2026-12-02) of the party's code (0x2E8D20 .. 0x2EB4F0, its leaf functions too: every 32-bit
// displacement 0x94 .. 0xC7, every bound 4 .. 7, each checked by hand) and of the 58 functions that take the list from
// the getter or GameMan+0xCC8 elsewhere (each traced, Arxan's chains with arxtrace: only the counts and entries
// bounded by +0x14, and the party's own methods); the table below is generated from that sweep and checked against
// the game's bytes at install, all or nothing. Unlike PTDE, Remastered keeps the "is client" tests (+0xB0) inside the
// party's methods, and its blank-all (0x2E9A80) is a loop. Written out for six: 0x2EA2E0, the count of the entries of
// one type (called from Arxan's obfuscated code, 0x7F8299: "one player of type 1"), replaced at its entry.
// The constructor and the debug menu's code (0x2E8D20 .., 0x2EAC40 .. 0x2EB1AE) are encrypted in the file and
// decrypted by Arxan's start-up stub, before dearxan's callback and install (runtime check: the bytes are read then;
// the file holds other bytes, so tools/check_dsr_bytes.py cannot check those rows). Not adjusted, as PTDE: the debug
// menu's per-member items (six), unused in retail; the NPC summons' own list stays five (the game's phantom limit).
// Not adjusted either (the game's own rules, PTDE left them too): a summon sign is hidden once the list's +0x14 reaches
// the session's member limit or the phantoms (+8, +0xC, +0x10) reach five (0x416973, 0x4169B3); the indictment
// dialog's six name lines (0x744C70) are indict.cpp's.
#include "partylist.h"

#include "hook.h"
#include "log.h"

#include <cstring>

namespace coop::partylist {

namespace {

constexpr int kVanilla = 6;  // PTDE 4
constexpr uint32_t kFieldsLo = 0x94;      // the list's own fields: +0x94 ..
constexpr uint32_t kShift = 0xC8;         // .. +0xC7 (the vanilla size): a field at +o is at +o - 0xC8
constexpr uint32_t kFieldsBefore = 0x38;  // the bytes before the list (0x34 of fields, 4 of padding)
constexpr uint32_t kBlock = (kFieldsBefore + 0x1C + kWide * 0x14 + 7) & ~7u;
constexpr int kNpcHandles = 5;  // the NPC summons' handles (PTDE 3)
static_assert(kWide <= 127, "the party's bounds are 8-bit immediates");
bool g_widened = false;
int g_npc_test = 0;  // set_npc_test: NPC adds past the NPC handles

// An access to one of the fields: the instruction's bytes, its 32-bit displacement at `off`.
struct Disp {
    uint32_t at;
    uint8_t n;
    uint8_t off;
    uint8_t old[11];
};
// A bound over the entries: the instruction's bytes, its immediate (or 8-bit displacement) 6 or 5 at `off`, `size`
// bytes wide. 6 becomes kWide, 5 kWide - 1.
struct Bound {
    uint32_t at;
    uint8_t n;
    uint8_t off;
    uint8_t size;
    uint8_t old[6];
};

// clang-format off
const Disp kDisps[] = {
    {0x2E8D70, 7, 3, {0x48, 0x89, 0x8B, 0xA8, 0x00, 0x00, 0x00}},  // mov qword ptr [rbx + 0xa8], rcx (decrypted at start)
    {0x2E8D77, 11, 3, {0x48, 0xC7, 0x83, 0xB0, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF}},  // mov qword ptr [rbx + 0xb0], 0xffffffffffffffff (decrypted at start)
    {0x2E8D82, 11, 3, {0x48, 0xC7, 0x83, 0xB4, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF}},  // mov qword ptr [rbx + 0xb4], 0xffffffffffffffff (decrypted at start)
    {0x2E8D8D, 7, 3, {0x48, 0x89, 0x8B, 0xC0, 0x00, 0x00, 0x00}},  // mov qword ptr [rbx + 0xc0], rcx (decrypted at start)
    {0x2E8D94, 6, 2, {0x89, 0x8B, 0xAC, 0x00, 0x00, 0x00}},  // mov dword ptr [rbx + 0xac], ecx (decrypted at start)
    {0x2E8D9D, 10, 2, {0xC7, 0x83, 0xB0, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF}},  // mov dword ptr [rbx + 0xb0], 0xffffffff (decrypted at start)
    {0x2E8DA7, 10, 2, {0xC7, 0x83, 0xB8, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF}},  // mov dword ptr [rbx + 0xb8], 0xffffffff (decrypted at start)
    {0x2E8DB9, 11, 3, {0x48, 0xC7, 0x83, 0x94, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF}},  // mov qword ptr [rbx + 0x94], 0xffffffffffffffff (decrypted at start)
    {0x2E8DC4, 11, 3, {0x48, 0xC7, 0x83, 0x9C, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF}},  // mov qword ptr [rbx + 0x9c], 0xffffffffffffffff (decrypted at start)
    {0x2E8DCF, 10, 2, {0xC7, 0x83, 0xA4, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF}},  // mov dword ptr [rbx + 0xa4], 0xffffffff (decrypted at start)
    {0x2E8E0C, 7, 3, {0x48, 0x8B, 0x89, 0xC0, 0x00, 0x00, 0x00}},  // mov rcx, qword ptr [rcx + 0xc0]
    {0x2E8E1E, 11, 3, {0x48, 0xC7, 0x83, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},  // mov qword ptr [rbx + 0xc0], 0
    {0x2E8FE6, 7, 3, {0x41, 0x8B, 0xAE, 0xB0, 0x00, 0x00, 0x00}},  // mov ebp, dword ptr [r14 + 0xb0]
    {0x2E90FD, 7, 3, {0x41, 0x8B, 0x9E, 0xB0, 0x00, 0x00, 0x00}},  // mov ebx, dword ptr [r14 + 0xb0]
    {0x2E922B, 8, 3, {0x41, 0x83, 0xBE, 0xAC, 0x00, 0x00, 0x00, 0x01}},  // cmp dword ptr [r14 + 0xac], 1
    {0x2E9258, 7, 3, {0x41, 0x8B, 0x96, 0xB8, 0x00, 0x00, 0x00}},  // mov edx, dword ptr [r14 + 0xb8]
    {0x2E92BA, 11, 3, {0x41, 0xC7, 0x86, 0xAC, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00}},  // mov dword ptr [r14 + 0xac], 2
    {0x2E92D1, 7, 3, {0x41, 0x8B, 0x8E, 0xA8, 0x00, 0x00, 0x00}},  // mov ecx, dword ptr [r14 + 0xa8]
    {0x2E92E2, 8, 3, {0x41, 0x83, 0xBE, 0xB0, 0x00, 0x00, 0x00, 0xFF}},  // cmp dword ptr [r14 + 0xb0], -1
    {0x2E92EC, 7, 3, {0x41, 0x8B, 0x86, 0xAC, 0x00, 0x00, 0x00}},  // mov eax, dword ptr [r14 + 0xac]
    {0x2E9326, 7, 2, {0x83, 0xB9, 0xAC, 0x00, 0x00, 0x00, 0x01}},  // cmp dword ptr [rcx + 0xac], 1
    {0x2E9332, 6, 2, {0x8B, 0x91, 0xB8, 0x00, 0x00, 0x00}},  // mov edx, dword ptr [rcx + 0xb8]
    {0x2E9393, 10, 2, {0xC7, 0x83, 0xAC, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00}},  // mov dword ptr [rbx + 0xac], 2
    {0x2E9750, 7, 3, {0x44, 0x89, 0xA3, 0xA8, 0x00, 0x00, 0x00}},  // mov dword ptr [rbx + 0xa8], r12d
    {0x2E9757, 7, 3, {0x48, 0x8D, 0x8B, 0x94, 0x00, 0x00, 0x00}},  // lea rcx, [rbx + 0x94]
    {0x2E9777, 6, 2, {0xFF, 0x83, 0xA8, 0x00, 0x00, 0x00}},  // inc dword ptr [rbx + 0xa8]
    {0x2E9953, 7, 3, {0x48, 0x8D, 0x81, 0x94, 0x00, 0x00, 0x00}},  // lea rax, [rcx + 0x94]
    {0x2E997A, 10, 2, {0xC7, 0x81, 0xA8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},  // mov dword ptr [rcx + 0xa8], 0
    {0x2E99A0, 6, 2, {0xFF, 0x81, 0xA8, 0x00, 0x00, 0x00}},  // inc dword ptr [rcx + 0xa8]
    {0x2E99C3, 7, 3, {0x48, 0x8D, 0x81, 0x94, 0x00, 0x00, 0x00}},  // lea rax, [rcx + 0x94]
    {0x2E99EA, 10, 2, {0xC7, 0x81, 0xA8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},  // mov dword ptr [rcx + 0xa8], 0
    {0x2E9A10, 6, 2, {0xFF, 0x81, 0xA8, 0x00, 0x00, 0x00}},  // inc dword ptr [rcx + 0xa8]
    {0x2E9A30, 10, 2, {0xC7, 0x81, 0xA8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},  // mov dword ptr [rcx + 0xa8], 0
    {0x2E9A3A, 7, 3, {0x48, 0x8D, 0x81, 0x94, 0x00, 0x00, 0x00}},  // lea rax, [rcx + 0x94]
    {0x2E9A5D, 6, 2, {0xFF, 0x81, 0xA8, 0x00, 0x00, 0x00}},  // inc dword ptr [rcx + 0xa8]
    {0x2E9ACD, 11, 3, {0x48, 0xC7, 0x83, 0x94, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF}},  // mov qword ptr [rbx + 0x94], 0xffffffffffffffff
    {0x2E9AD8, 11, 3, {0x48, 0xC7, 0x83, 0x9C, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF}},  // mov qword ptr [rbx + 0x9c], 0xffffffffffffffff
    {0x2E9AE3, 10, 2, {0xC7, 0x83, 0xA4, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF}},  // mov dword ptr [rbx + 0xa4], 0xffffffff
    {0x2E9AED, 7, 2, {0x83, 0xBB, 0xB0, 0x00, 0x00, 0x00, 0xFF}},  // cmp dword ptr [rbx + 0xb0], -1
    {0x2E9AF4, 6, 2, {0x89, 0xBB, 0xA8, 0x00, 0x00, 0x00}},  // mov dword ptr [rbx + 0xa8], edi
    {0x2E9B0C, 6, 2, {0x8B, 0x83, 0xAC, 0x00, 0x00, 0x00}},  // mov eax, dword ptr [rbx + 0xac]
    {0x2E9B17, 10, 2, {0xC7, 0x83, 0xB8, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF}},  // mov dword ptr [rbx + 0xb8], 0xffffffff
    {0x2E9B21, 11, 3, {0x48, 0xC7, 0x83, 0xB0, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF}},  // mov qword ptr [rbx + 0xb0], 0xffffffffffffffff
    {0x2E9B2C, 6, 2, {0x89, 0xBB, 0xAC, 0x00, 0x00, 0x00}},  // mov dword ptr [rbx + 0xac], edi
    {0x2E9D3A, 7, 2, {0x83, 0xB9, 0xB0, 0x00, 0x00, 0x00, 0xFF}},  // cmp dword ptr [rcx + 0xb0], -1
    {0x2E9D76, 7, 2, {0x83, 0xBE, 0xAC, 0x00, 0x00, 0x00, 0x00}},  // cmp dword ptr [rsi + 0xac], 0
    {0x2E9E2F, 10, 2, {0xC7, 0x86, 0xAC, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00}},  // mov dword ptr [rsi + 0xac], 1
    {0x2E9E39, 6, 2, {0x89, 0xAE, 0xB0, 0x00, 0x00, 0x00}},  // mov dword ptr [rsi + 0xb0], ebp
    {0x2E9E3F, 7, 3, {0x44, 0x89, 0xB6, 0xB4, 0x00, 0x00, 0x00}},  // mov dword ptr [rsi + 0xb4], r14d
    {0x2E9E46, 6, 2, {0x89, 0x9E, 0xB8, 0x00, 0x00, 0x00}},  // mov dword ptr [rsi + 0xb8], ebx
    {0x2E9F36, 6, 2, {0x8B, 0x91, 0xB0, 0x00, 0x00, 0x00}},  // mov edx, dword ptr [rcx + 0xb0]
    {0x2E9F48, 7, 2, {0x83, 0xB9, 0xAC, 0x00, 0x00, 0x00, 0x02}},  // cmp dword ptr [rcx + 0xac], 2
    {0x2E9FAA, 6, 2, {0x8B, 0xAF, 0xB4, 0x00, 0x00, 0x00}},  // mov ebp, dword ptr [rdi + 0xb4]
    {0x2EA0A3, 10, 2, {0xC7, 0x87, 0xAC, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00}},  // mov dword ptr [rdi + 0xac], 3
    {0x2EA0D9, 7, 2, {0x83, 0xBB, 0xB0, 0x00, 0x00, 0x00, 0xFF}},  // cmp dword ptr [rbx + 0xb0], -1
    {0x2EA1D5, 6, 2, {0x8B, 0x93, 0xA8, 0x00, 0x00, 0x00}},  // mov edx, dword ptr [rbx + 0xa8]
    {0x2EA1E5, 7, 2, {0x83, 0xBB, 0xB0, 0x00, 0x00, 0x00, 0xFF}},  // cmp dword ptr [rbx + 0xb0], -1
    {0x2EA1EE, 6, 2, {0x8B, 0x83, 0xAC, 0x00, 0x00, 0x00}},  // mov eax, dword ptr [rbx + 0xac]
    {0x2EA8D4, 7, 3, {0x44, 0x89, 0xAB, 0xA8, 0x00, 0x00, 0x00}},  // mov dword ptr [rbx + 0xa8], r13d
    {0x2EA8DB, 7, 3, {0x48, 0x8D, 0x8B, 0x94, 0x00, 0x00, 0x00}},  // lea rcx, [rbx + 0x94]
    {0x2EA8FA, 6, 2, {0xFF, 0x83, 0xA8, 0x00, 0x00, 0x00}},  // inc dword ptr [rbx + 0xa8]
    {0x2EAC80, 7, 3, {0x48, 0x89, 0x87, 0xC0, 0x00, 0x00, 0x00}},  // mov qword ptr [rdi + 0xc0], rax (decrypted at start)
    {0x2EACF8, 7, 3, {0x48, 0x8B, 0xB7, 0xC0, 0x00, 0x00, 0x00}},  // mov rsi, qword ptr [rdi + 0xc0] (decrypted at start)
    {0x2EAD60, 7, 3, {0x48, 0x8B, 0xB7, 0xC0, 0x00, 0x00, 0x00}},  // mov rsi, qword ptr [rdi + 0xc0] (decrypted at start)
    {0x2EADC8, 7, 3, {0x48, 0x8B, 0xB7, 0xC0, 0x00, 0x00, 0x00}},  // mov rsi, qword ptr [rdi + 0xc0] (decrypted at start)
    {0x2EAE30, 7, 3, {0x48, 0x8B, 0xB7, 0xC0, 0x00, 0x00, 0x00}},  // mov rsi, qword ptr [rdi + 0xc0] (decrypted at start)
    {0x2EAE98, 7, 3, {0x48, 0x8B, 0xB7, 0xC0, 0x00, 0x00, 0x00}},  // mov rsi, qword ptr [rdi + 0xc0] (decrypted at start)
    {0x2EAEE5, 7, 3, {0x48, 0x8D, 0x87, 0xA8, 0x00, 0x00, 0x00}},  // lea rax, [rdi + 0xa8] (decrypted at start)
    {0x2EAF03, 7, 3, {0x48, 0x8B, 0xB7, 0xC0, 0x00, 0x00, 0x00}},  // mov rsi, qword ptr [rdi + 0xc0] (decrypted at start)
    {0x2EAF83, 7, 3, {0x4C, 0x8B, 0xB7, 0xC0, 0x00, 0x00, 0x00}},  // mov r14, qword ptr [rdi + 0xc0] (decrypted at start)
    {0x2EB009, 7, 3, {0x48, 0x8B, 0x89, 0xC0, 0x00, 0x00, 0x00}},  // mov rcx, qword ptr [rcx + 0xc0] (decrypted at start)
    {0x2EB01A, 11, 3, {0x48, 0xC7, 0x83, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},  // mov qword ptr [rbx + 0xc0], 0 (decrypted at start)
    {0x2EB12C, 6, 2, {0x8B, 0x87, 0xB8, 0x00, 0x00, 0x00}},  // mov eax, dword ptr [rdi + 0xb8] (decrypted at start)
    {0x2EB132, 7, 3, {0x4C, 0x63, 0x87, 0xAC, 0x00, 0x00, 0x00}},  // movsxd r8, dword ptr [rdi + 0xac] (decrypted at start)
    {0x2EB13D, 7, 3, {0x44, 0x8B, 0x8F, 0xB0, 0x00, 0x00, 0x00}},  // mov r9d, dword ptr [rdi + 0xb0] (decrypted at start)
    {0x2EB433, 7, 3, {0x48, 0x8B, 0x89, 0xC0, 0x00, 0x00, 0x00}},  // mov rcx, qword ptr [rcx + 0xc0]
    {0x2EB445, 11, 3, {0x48, 0xC7, 0x83, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},  // mov qword ptr [rbx + 0xc0], 0
};
const Bound kBounds[] = {
    {0x2E8D3D, 4, 3, 1, {0x44, 0x8D, 0x41, 0x06}},  // lea r8d, [rcx + 6] (decrypted at start)
    {0x2E8E5C, 6, 2, 4, {0x41, 0xBF, 0x06, 0x00, 0x00, 0x00}},  // mov r15d, 6
    {0x2E9402, 4, 3, 1, {0x49, 0x83, 0xFB, 0x06}},  // cmp r11, 6
    {0x2E941F, 4, 3, 1, {0x48, 0x83, 0xF8, 0x06}},  // cmp rax, 6
    {0x2E96DE, 4, 3, 1, {0x48, 0x83, 0xF9, 0x06}},  // cmp rcx, 6
    {0x2E9854, 4, 3, 1, {0x49, 0x83, 0xFA, 0x06}},  // cmp r10, 6
    {0x2E986E, 4, 3, 1, {0x48, 0x83, 0xFA, 0x06}},  // cmp rdx, 6
    {0x2E98CA, 4, 3, 1, {0x41, 0x83, 0xF9, 0x05}},  // cmp r9d, 5
    {0x2E98D8, 5, 1, 4, {0xBF, 0x06, 0x00, 0x00, 0x00}},  // mov edi, 6
    {0x2E9A91, 5, 1, 4, {0xB9, 0x06, 0x00, 0x00, 0x00}},  // mov ecx, 6
    {0x2E9B6B, 4, 3, 1, {0x48, 0x83, 0xF8, 0x06}},  // cmp rax, 6
    {0x2E9BC9, 5, 1, 4, {0xBF, 0x06, 0x00, 0x00, 0x00}},  // mov edi, 6
    {0x2E9FFA, 4, 3, 1, {0x49, 0x83, 0xF8, 0x06}},  // cmp r8, 6
    {0x2EA012, 4, 3, 1, {0x48, 0x83, 0xF8, 0x06}},  // cmp rax, 6
    {0x2EA25C, 5, 1, 4, {0xBE, 0x06, 0x00, 0x00, 0x00}},  // mov esi, 6
    {0x2EA37F, 4, 3, 1, {0x49, 0x83, 0xF9, 0x06}},  // cmp r9, 6
    {0x2EA4DE, 4, 3, 1, {0x49, 0x83, 0xF9, 0x06}},  // cmp r9, 6
    {0x2EA5CF, 5, 1, 4, {0xBD, 0x06, 0x00, 0x00, 0x00}},  // mov ebp, 6
    {0x2EA87E, 6, 2, 4, {0x41, 0xBF, 0x06, 0x00, 0x00, 0x00}},  // mov r15d, 6
    {0x2EAA39, 4, 3, 1, {0x41, 0x83, 0xF9, 0x05}},  // cmp r9d, 5
    {0x2EABE0, 3, 2, 1, {0x8D, 0x70, 0x06}},  // lea esi, [rax + 6]
};
// clang-format on

// The allocation (GameMan's constructor): mov ecx, 0C8h (the size, 0x2C5B43) ; call 0xCC3E10 (rcx size, edx 8 the
// alignment, r8 the heap). The list's pointer is 0x38 into the block.
constexpr uintptr_t kAllocSize = 0x2C5B43;
static const uint8_t kAllocSizeBytes[5] = {0xB9, 0xC8, 0x00, 0x00, 0x00};
constexpr uintptr_t kAllocCall = 0x2C5B48;
constexpr uintptr_t kAlloc = 0xCC3E10;
uintptr_t g_alloc = 0;

uintptr_t hk_alloc(uintptr_t size, uintptr_t align, uintptr_t heap, uintptr_t r9) {
    const uintptr_t block = reinterpret_cast<uintptr_t (*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t)>(g_alloc)(
        size, align, heap, r9);
    return block ? block + kFieldsBefore : 0;
}

// GameMan's destructor frees the list through its heap: call 0xCC29C0 (rcx = the list: the heap of a block) at
// 0x2C5BEC, then the list's destructor, then mov rdx, rsi ; mov rcx, rbx ; call [r8+68h] (that heap's free) at
// 0x2C5C04. Both get the block back.
constexpr uintptr_t kHeapOfCall = 0x2C5BEC;
constexpr uintptr_t kHeapOf = 0xCC29C0;
uintptr_t g_heap_of = 0;
constexpr uintptr_t kFreeCall = 0x2C5C07;
static const uint8_t kFreeCallBytes[7] = {0x48, 0x8B, 0xCB, 0x41, 0xFF, 0x50, 0x68};

uintptr_t hk_heap_of(uintptr_t list, uintptr_t rdx, uintptr_t r8, uintptr_t r9) {
    return reinterpret_cast<uintptr_t (*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t)>(g_heap_of)(
        list ? list - kFieldsBefore : 0, rdx, r8, r9);
}

void hk_free(Regs& r) {
    if (r.rdx) r.rdx -= kFieldsBefore;
}

// 0x2EA2E0 (rcx = the list, edx = a type): the entries of that type in use, written out for six. Replaced.
constexpr uintptr_t kCountType = 0x2EA2E0;
static const uint8_t kCountTypeBytes[8] = {0x33, 0xC0, 0x83, 0x79, 0x1C, 0xFF, 0x74, 0x0D};

int hk_count_type(uintptr_t list, int type) {
    int n = 0;
    for (int i = 0; i < kWide; ++i) {
        const uintptr_t e = list + 0x1C + i * 0x14;
        int32_t handle = -1, kind = 0;
        if (read(e, &handle) && handle != -1 && read(e + 4, &kind) && kind == type) ++n;
    }
    return n;
}

int32_t at32(uintptr_t p) {
    int32_t v = 0;
    read(p, &v);
    return v;
}

// Room for a member in the list (the add's own test, and the scripted summon's): the kWide entries, and for an NPC
// (type 2) also one of the five NPC handles, unless its handle is one of them already (the touch summon stores it
// before the add). The game's test was the entries in use (+0x14) against the session's member limit (SessMan+0xF4: 6,
// or MaxPlayers): that limit is the players'; an NPC does not take a player's place.
bool add_room(uintptr_t list, int type, uint32_t handle) {
    if (at32(list + 0x14) >= kWide) return false;
    if (type != 2 || g_npc_test) return true;
    if (at32(list + field(0xA8)) < kNpcHandles) return true;
    for (int i = 0; i < kNpcHandles; ++i) {
        if (static_cast<uint32_t>(at32(list + field(0x94) + i * 4)) == handle) return true;
    }
    return false;
}

// The add (0x2E93B0: rcx the list, edx the handle, r9d the type) at 0x2E93CC: mov r10d, [rax+0F4h] (rax = SessMan) ;
// cmp [rcx+14h], r10d ; jge 0x2E9681 (al = 0).
constexpr uintptr_t kAddRoom = 0x2E93CC;
static const uint8_t kAddRoomBytes[17] = {0x44, 0x8B, 0x90, 0xF4, 0x00, 0x00, 0x00, 0x44, 0x39,
                                          0x51, 0x14, 0x0F, 0x8D, 0xA4, 0x02, 0x00, 0x00};

void hk_add_room(Regs& r) {
    r.r10 = static_cast<uint32_t>(at32(r.rax + 0xF4));
    const bool room = add_room(r.rcx, static_cast<int>(r.r9), static_cast<uint32_t>(r.rdx));
    jump_rva(r, room ? 0x2E93DD : 0x2E9681);
}

// The scripted summon's add (0x2E9F30, written out: an NPC, its handle in ebx, the list in r14) at 0x2E9FC7:
// mov edx, [rcx+0F4h] (rcx = SessMan) ; cmp [r14+14h], edx ; jge 0x2EA08F.
constexpr uintptr_t kScriptedRoom = 0x2E9FC7;
static const uint8_t kScriptedRoomBytes[16] = {0x8B, 0x91, 0xF4, 0x00, 0x00, 0x00, 0x41, 0x39,
                                               0x56, 0x14, 0x0F, 0x8D, 0xB8, 0x00, 0x00, 0x00};

void hk_scripted_room(Regs& r) {
    r.rdx = static_cast<uint32_t>(at32(r.rcx + 0xF4));
    const bool room = add_room(r.r14, 2, static_cast<uint32_t>(r.rbx));
    jump_rva(r, room ? 0x2E9FD7 : 0x2EA08F);
}

// The touch summon (0x417D70, rdi = the sign, rax = the list, rsi = SessMan; PTDE 0xDB3590) refuses a sign once the
// list's +0x18 (the members plus the NPC summons) reaches the session's member limit, at 0x417DA2: mov r8d, [rsi+0F4h]
// ; cmp [rax+18h], r8d ; jge 0x417F0B. That limit is the players'; what an NPC needs is an entry and one of the five
// NPC handles (0x2E9950 stores its handle right after this test, 0x417E77, and stores nothing once the five are
// taken): an NPC's sign (+0xA8 = its entity, PTDE +0x88) is refused when the kWide entries (+0x14) or the five handles
// are full. A player's sign keeps the game's test.
constexpr uintptr_t kTouchGate = 0x417DA2;
static const uint8_t kTouchGateBytes[17] = {0x44, 0x8B, 0x86, 0xF4, 0x00, 0x00, 0x00, 0x44, 0x39,
                                            0x40, 0x18, 0x0F, 0x8D, 0x58, 0x01, 0x00, 0x00};

void hk_touch_gate(Regs& r) {
    const int32_t limit = at32(r.rsi + 0xF4);
    r.r8 = static_cast<uint32_t>(limit);
    bool room;
    if (at32(r.rdi + 0xA8) < 0) {
        room = at32(r.rax + 0x18) < limit;
    } else {
        room = at32(r.rax + 0x14) < kWide && at32(r.rax + field(0xA8)) < kNpcHandles;
    }
    jump_rva(r, room ? 0x417DB3 : 0x417F0B);
}

}  // namespace

bool install() {
    int bad = 0;
    for (const Disp& s : kDisps) {
        if (!bytes_match(s.at, s.old, s.n) && ++bad <= 5) {
            LOG_ERROR("[coop] Party list: %06X does not match this build", s.at);
        }
    }
    for (const Bound& s : kBounds) {
        if (!bytes_match(s.at, s.old, s.n) && ++bad <= 5) {
            LOG_ERROR("[coop] Party list: %06X does not match this build", s.at);
        }
    }
    const uint8_t call[1] = {0xE8};
    if (!bytes_match(kAllocSize, kAllocSizeBytes, sizeof(kAllocSizeBytes)) || !bytes_match(kAllocCall, call, 1) ||
        !bytes_match(kHeapOfCall, call, 1) || !bytes_match(kFreeCall, kFreeCallBytes, sizeof(kFreeCallBytes)) ||
        !bytes_match(kCountType, kCountTypeBytes, sizeof(kCountTypeBytes)) ||
        !bytes_match(kAddRoom, kAddRoomBytes, sizeof(kAddRoomBytes)) ||
        !bytes_match(kScriptedRoom, kScriptedRoomBytes, sizeof(kScriptedRoomBytes)) ||
        !bytes_match(kTouchGate, kTouchGateBytes, sizeof(kTouchGateBytes))) {
        ++bad;
    }
    if (bad) {
        LOG_ERROR("[coop] Party list: %d site(s) differ; it keeps the game's %d entries", bad, kVanilla);
        return false;
    }
    // The allocation's calls first: should they not take, nothing else changes.
    uint8_t alloc_call[5] = {};
    read(va(kAllocCall), alloc_call, sizeof(alloc_call));
    if (!redirect_call(kAllocCall, kAlloc, reinterpret_cast<const void*>(&hk_alloc), &g_alloc)) {
        LOG_ERROR("[coop] Party list: the allocation call could not be changed (%s); it keeps the game's %d entries",
                  last_error(), kVanilla);
        return false;
    }
    if (!redirect_call(kHeapOfCall, kHeapOf, reinterpret_cast<const void*>(&hk_heap_of), &g_heap_of)) {
        uint8_t now[5] = {};
        read(va(kAllocCall), now, sizeof(now));
        patch(kAllocCall, now, alloc_call, sizeof(now));  // the game's call back
        LOG_ERROR("[coop] Party list: the free's heap call could not be changed (%s); it keeps the game's %d entries",
                  last_error(), kVanilla);
        return false;
    }
    int failed = 0;
    {
        uint8_t now[5];
        std::memcpy(now, kAllocSizeBytes, sizeof(now));
        std::memcpy(now + 1, &kBlock, 4);
        if (!patch(kAllocSize, kAllocSizeBytes, now, sizeof(now))) ++failed;
    }
    for (const Disp& s : kDisps) {
        uint8_t now[11];
        std::memcpy(now, s.old, s.n);
        int32_t d = 0;
        std::memcpy(&d, s.old + s.off, 4);
        d -= static_cast<int32_t>(kShift);
        std::memcpy(now + s.off, &d, 4);
        if (!patch(s.at, s.old, now, s.n)) ++failed;
    }
    for (const Bound& s : kBounds) {
        uint8_t now[6];
        std::memcpy(now, s.old, s.n);
        const int32_t v = s.old[s.off] == kVanilla ? kWide : kWide - 1;
        std::memcpy(now + s.off, &v, s.size);  // little-endian: the low bytes
        if (!patch(s.at, s.old, now, s.n)) ++failed;
    }
    if (!mid_hook(kFreeCall, kFreeCallBytes, sizeof(kFreeCallBytes), &hk_free)) ++failed;
    if (!detour(kCountType, kCountTypeBytes, sizeof(kCountTypeBytes), reinterpret_cast<void*>(&hk_count_type))) {
        ++failed;
    }
    if (!mid_hook(kAddRoom, kAddRoomBytes, sizeof(kAddRoomBytes), &hk_add_room)) ++failed;
    if (!mid_hook(kScriptedRoom, kScriptedRoomBytes, sizeof(kScriptedRoomBytes), &hk_scripted_room)) ++failed;
    if (!mid_hook(kTouchGate, kTouchGateBytes, sizeof(kTouchGateBytes), &hk_touch_gate)) ++failed;
    g_widened = true;
    if (failed) {
        // (None can fail after the checks above but for memory: the list is widened, so it is said loudly.)
        LOG_ERROR("[coop] Party list: %d of its patches failed after every site matched (%s)", failed, last_error());
    }
    LOG_INFO("[coop] Party list: %d members (%u sites)", kWide,
             static_cast<unsigned>(sizeof(kDisps) / sizeof(kDisps[0]) + sizeof(kBounds) / sizeof(kBounds[0]) + 8));
    return true;
}

bool widened() { return g_widened; }

int entries() { return g_widened ? kWide : kVanilla; }

void set_npc_test(bool on) { g_npc_test = on ? 1 : 0; }

// Remastered's own offsets in, the place in the list as it is now out.
int field(int offset) {
    return g_widened && offset >= static_cast<int>(kFieldsLo) && offset < static_cast<int>(kShift)
               ? offset - static_cast<int>(kShift)
               : offset;
}

}  // namespace coop::partylist
