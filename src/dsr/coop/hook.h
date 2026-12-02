// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#pragma once

// Small code-patching toolkit for the seamless co-op module, Remastered (x64) build. Every patch first checks the bytes
// it replaces, so a different game build is left alone instead of being corrupted.
//
// The PTDE build (src/coop/hook.h) patched a 32-bit game at fixed addresses and wrote its hooks in inline assembly.
// Remastered is 64-bit: addresses are RVAs from the game's image base (image(), resolved at run time), every address and
// pointer is uintptr_t, and x64 has no inline assembly, so the naked hooks become mid-hooks (mid_hook: the full register
// set, writable, including where execution goes on) or entry detours (detour). Underneath is SafetyHook
// (third_party/safetyhook, Boost Software License 1.0) with Zydis (third_party/zydis, MIT), which move the instructions
// a hook overwrites to a trampoline, rip-relative operands and branches included. hook.cpp is the only file that sees
// them (it is compiled as C++23); this header stays C++17.
//
// Conventions: `rva` arguments are RVAs in DarkSoulsRemastered.exe (VA 0x140517590 = RVA 0x517590); `addr` arguments
// are absolute addresses (heap objects, other modules). Nothing here logs: on a false or null result last_error() says
// why, for the caller's own message.

#include <cstddef>
#include <cstdint>

namespace coop {

// DarkSoulsRemastered.exe's base address (0x140000000 unless relocated).
uintptr_t image();
// The absolute address of an RVA in the game's image.
inline uintptr_t va(uintptr_t rva) { return image() + rva; }
// A pointer into the game's image (globals, code, tables).
template <class T = void>
inline T* at(uintptr_t rva) {
    return reinterpret_cast<T*>(image() + rva);
}
// An absolute address as a pointer (heap objects; PTDE's ptr<T>).
template <class T = void>
inline T* ptr(uintptr_t addr) {
    return reinterpret_cast<T*>(addr);
}

// Why the last call of this toolkit on this thread failed ("" when it did not).
const char* last_error();

// True when the `n` bytes at `rva` equal `expect` (guarded against access violations).
bool bytes_match(uintptr_t rva, const void* expect, size_t n);

// Writes `n` bytes at `rva` after checking they currently equal `expect` (null skips the check).
bool patch(uintptr_t rva, const void* expect, const void* repl, size_t n);

// Detours the function (or any instruction boundary) at `rva` to `hook`, whose signature must be the original's. The
// `n` bytes at `rva` must equal `expect`, and the jump written there must lie within them (n >= 5; SafetyHook writes a
// 5-byte jmp rel32 when its trampoline is within 2 GB, else 14 bytes): every byte changed is a byte checked. Returns
// the trampoline (call it to run the original), or null.
void* detour(uintptr_t rva, const uint8_t* expect, size_t n, void* hook);
// The same at an absolute address (another module's function). `expect` may be null there (a system DLL's bytes
// differ between Windows builds); the instructions are still decoded and moved whole.
void* detour_abs(uintptr_t addr, const uint8_t* expect, size_t n, void* hook);

// An XMM register as the mid-hook sees it.
union Xmm {
    uint8_t u8[16];
    uint16_t u16[8];
    uint32_t u32[4];
    uint64_t u64[2];
    float f32[4];
    double f64[2];
};

// The registers at a mid-hook, all writable: what the hook function leaves in them is what the game continues with.
// The layout is SafetyHook's Context64 (hook.cpp checks it).
//   rip: where execution continues. On entry it points at a trampoline that runs the overwritten instructions and jumps
//        back after them, so leaving it alone continues the game's own code. Set it (jump()) to go elsewhere, as a PTDE
//        naked hook's `jmp` did: the overwritten instructions are then NOT run.
//   rsp: the stack pointer at the hooked instruction, read only; set_stack() / ret() move it.
struct Regs {
    Xmm xmm0, xmm1, xmm2, xmm3, xmm4, xmm5, xmm6, xmm7, xmm8, xmm9, xmm10, xmm11, xmm12, xmm13, xmm14, xmm15;
    uintptr_t rflags, r15, r14, r13, r12, r11, r10, r9, r8, rdi, rsi, rdx, rcx, rbx, rax, rbp;
    uintptr_t rsp;             // read only (see set_stack)
    uintptr_t trampoline_rsp;  // where the stub's final `ret` takes rip from; leave it to the helpers below
    uintptr_t rip;
};

// Continue at the absolute address `addr` instead of the overwritten instructions.
inline void jump(Regs& r, uintptr_t addr) { r.rip = addr; }
// Continue at an RVA in the game.
inline void jump_rva(Regs& r, uintptr_t rva) { r.rip = image() + rva; }
// Continue at `new_rip` with rsp = `new_rsp`. The stack can only be popped this way (new_rsp >= r.rsp): the address is
// written at new_rsp - 8, which the stub's `ret` then takes. False (nothing changed) for new_rsp < r.rsp.
bool set_stack(Regs& r, uintptr_t new_rsp, uintptr_t new_rip);
// Return from the function the hooked instruction is in, as its `ret` would at this point (rsp must point at the return
// address, as at a function's first instruction or just before its `ret`), with rax = `value`.
bool ret(Regs& r, uintptr_t value);

using MidFn = void (*)(Regs& regs);
// A mid-hook at `rva`: `fn` runs with the registers before the instruction there (the `n` bytes at `rva` must equal
// `expect`, and the jump written there must lie within them, as for detour). The instructions overwritten run after
// `fn` unless it sets rip.
bool mid_hook(uintptr_t rva, const uint8_t* expect, size_t n, MidFn fn);

// Retargets the call instruction (E8 rel32) at `site_rva`, which must currently call `expect_target_rva`. A
// `new_target` out of rel32 reach (our DLL is usually more than 2 GB from the game) goes through a jump stub allocated
// within reach. `old` (optional) receives the original target's absolute address.
bool redirect_call(uintptr_t site_rva, uintptr_t expect_target_rva, const void* new_target, uintptr_t* old = nullptr);

// Replaces a pointer in a vtable (or any pointer slot) in the game's image after checking it currently points at the
// RVA `expect_rva`. `old` (optional) receives the absolute value it had.
bool swap_pointer(uintptr_t slot_rva, uintptr_t expect_rva, const void* value, uintptr_t* old = nullptr);
// The same for any slot (a heap object's vtable copy, an import address table entry) holding the absolute `expect`.
bool swap_pointer_abs(uintptr_t slot_addr, uintptr_t expect, const void* value, uintptr_t* old = nullptr);

// Reads and writes guarded against access violations (absolute addresses).
bool read(uintptr_t addr, void* out, size_t n);
bool write(uintptr_t addr, const void* in, size_t n);
template <typename T>
inline bool read(uintptr_t addr, T* out) {
    return read(addr, out, sizeof(T));
}
// PTDE's helpers, address-width now.
inline bool read32(uintptr_t addr, uint32_t* out) { return read(addr, out, 4); }
inline bool read8(uintptr_t addr, uint8_t* out) { return read(addr, out, 1); }
inline bool read_ptr(uintptr_t addr, uintptr_t* out) { return read(addr, out, sizeof(uintptr_t)); }

}  // namespace coop
