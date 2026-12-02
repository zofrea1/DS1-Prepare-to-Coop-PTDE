// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// The toolkit of hook.h on SafetyHook (third_party/safetyhook) and Zydis (third_party/zydis). Compiled as C++23
// (/std:c++latest, for SafetyHook's std::expected); nothing of SafetyHook shows in hook.h.
#include "hook.h"

#include "safetyhook.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <cstddef>
#include <cstring>
#include <mutex>
#include <vector>

namespace coop {

// Regs is SafetyHook's Context64, field for field (a mid-hook's function receives the stub's context as Regs&).
static_assert(sizeof(Regs) == sizeof(safetyhook::Context64), "Regs must match safetyhook::Context64");
static_assert(offsetof(Regs, xmm0) == offsetof(safetyhook::Context64, xmm0), "Regs layout");
static_assert(offsetof(Regs, xmm15) == offsetof(safetyhook::Context64, xmm15), "Regs layout");
static_assert(offsetof(Regs, rflags) == offsetof(safetyhook::Context64, rflags), "Regs layout");
static_assert(offsetof(Regs, r15) == offsetof(safetyhook::Context64, r15), "Regs layout");
static_assert(offsetof(Regs, r8) == offsetof(safetyhook::Context64, r8), "Regs layout");
static_assert(offsetof(Regs, rdi) == offsetof(safetyhook::Context64, rdi), "Regs layout");
static_assert(offsetof(Regs, rcx) == offsetof(safetyhook::Context64, rcx), "Regs layout");
static_assert(offsetof(Regs, rax) == offsetof(safetyhook::Context64, rax), "Regs layout");
static_assert(offsetof(Regs, rbp) == offsetof(safetyhook::Context64, rbp), "Regs layout");
static_assert(offsetof(Regs, rsp) == offsetof(safetyhook::Context64, rsp), "Regs layout");
static_assert(offsetof(Regs, trampoline_rsp) == offsetof(safetyhook::Context64, trampoline_rsp), "Regs layout");
static_assert(offsetof(Regs, rip) == offsetof(safetyhook::Context64, rip), "Regs layout");

namespace {

thread_local const char* t_error = "";

bool fail(const char* why) {
    t_error = why;
    return false;
}

// Hooks live as long as the process: they are never destroyed (a destructor run at exit would take a hook out while
// the game's threads may still be in it).
std::mutex g_lock;
std::vector<safetyhook::InlineHook>* g_inline = nullptr;
std::vector<safetyhook::MidHook>* g_mid = nullptr;
std::vector<safetyhook::Allocation>* g_stubs = nullptr;

// Kept free of C++ objects: __try cannot share a function with destructors.
bool guarded_copy(void* dst, const void* src, size_t n) {
    __try {
        std::memcpy(dst, src, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool guarded_equal(const void* a, const void* b, size_t n) {
    __try {
        return std::memcmp(a, b, n) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool writable_copy(void* dst, const void* src, size_t n) {
    DWORD old = 0;
    if (!VirtualProtect(dst, n, PAGE_EXECUTE_READWRITE, &old)) return fail("VirtualProtect failed");
    std::memcpy(dst, src, n);
    DWORD ignored = 0;
    VirtualProtect(dst, n, old, &ignored);
    FlushInstructionCache(GetCurrentProcess(), dst, n);
    return true;
}

const char* inline_error(const safetyhook::InlineHook::Error& e) {
    using E = safetyhook::InlineHook::Error;
    switch (e.type) {
        case E::BAD_ALLOCATION: return "no memory for the trampoline";
        case E::FAILED_TO_DECODE_INSTRUCTION: return "an instruction there could not be decoded";
        case E::SHORT_JUMP_IN_TRAMPOLINE: return "a short jump among the instructions to move";
        case E::IP_RELATIVE_INSTRUCTION_OUT_OF_RANGE: return "a rip-relative instruction cannot be moved within reach";
        case E::UNSUPPORTED_INSTRUCTION_IN_TRAMPOLINE: return "an instruction there cannot be moved";
        case E::FAILED_TO_UNPROTECT: return "the code could not be made writable";
        case E::NOT_ENOUGH_SPACE: return "the function is too short for the jump";
        default: return "SafetyHook failed";
    }
}

void* detour_at(uint8_t* target, const uint8_t* expect, size_t n, void* hook) {
    if (expect && (n < 5 || !guarded_equal(target, expect, n))) {
        fail(n < 5 ? "fewer than 5 bytes checked" : "the bytes there are not the expected ones");
        return nullptr;
    }
    std::lock_guard<std::mutex> lock(g_lock);
    auto made = safetyhook::InlineHook::create(target, hook);
    if (!made) {
        fail(inline_error(made.error()));
        return nullptr;
    }
    if (expect && made->original_bytes().size() > n) {
        made->reset();
        fail("the hook overwrites more bytes than were checked");
        return nullptr;
    }
    void* trampoline = made->trampoline().data();
    if (!g_inline) g_inline = new std::vector<safetyhook::InlineHook>();
    g_inline->push_back(std::move(*made));
    t_error = "";
    return trampoline;
}

// Writes a rel32 (4 bytes at `at`) so that a thread running the instruction sees the old or the new value, never a
// mix, when the 4 bytes fit in one aligned 8-byte block (one locked exchange); else a plain copy.
bool write_rel32(uint8_t* at, int32_t value) {
    const uintptr_t a = reinterpret_cast<uintptr_t>(at);
    const uintptr_t block = a & ~static_cast<uintptr_t>(7);
    DWORD old = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(block), 16, PAGE_EXECUTE_READWRITE, &old)) {
        return fail("VirtualProtect failed");
    }
    if (a + 4 <= block + 8) {
        auto* p = reinterpret_cast<volatile LONG64*>(block);
        LONG64 seen = *p;
        for (;;) {
            LONG64 want = seen;
            std::memcpy(reinterpret_cast<uint8_t*>(&want) + (a - block), &value, 4);
            const LONG64 prev = InterlockedCompareExchange64(p, want, seen);
            if (prev == seen) break;
            seen = prev;
        }
    } else {
        std::memcpy(at, &value, 4);
    }
    DWORD ignored = 0;
    VirtualProtect(reinterpret_cast<void*>(block), 16, old, &ignored);
    FlushInstructionCache(GetCurrentProcess(), at, 4);
    return true;
}

}  // namespace

uintptr_t image() {
    static const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    return base;
}

const char* last_error() { return t_error; }

bool bytes_match(uintptr_t rva, const void* expect, size_t n) {
    return guarded_equal(reinterpret_cast<const void*>(image() + rva), expect, n);
}

bool patch(uintptr_t rva, const void* expect, const void* repl, size_t n) {
    if (expect && !bytes_match(rva, expect, n)) return fail("the bytes there are not the expected ones");
    if (!writable_copy(reinterpret_cast<void*>(image() + rva), repl, n)) return false;
    t_error = "";
    return true;
}

void* detour(uintptr_t rva, const uint8_t* expect, size_t n, void* hook) {
    if (!expect) {
        fail("no expected bytes given");
        return nullptr;
    }
    return detour_at(reinterpret_cast<uint8_t*>(image() + rva), expect, n, hook);
}

void* detour_abs(uintptr_t addr, const uint8_t* expect, size_t n, void* hook) {
    return detour_at(reinterpret_cast<uint8_t*>(addr), expect, n, hook);
}

bool set_stack(Regs& r, uintptr_t new_rsp, uintptr_t new_rip) {
    if (new_rsp < r.rsp) return fail("set_stack can only pop the stack");
    // SafetyHook's stub ends with `pop rsp ; ret`: rsp = trampoline_rsp, then rip = [rsp], rsp += 8. trampoline_rsp
    // starts out pointing at the context's own rip (r.rsp - 8), so new_rsp == r.rsp writes r.rip itself.
    *reinterpret_cast<uintptr_t*>(new_rsp - 8) = new_rip;
    r.trampoline_rsp = new_rsp - 8;
    return true;
}

bool ret(Regs& r, uintptr_t value) {
    const uintptr_t back = *reinterpret_cast<const uintptr_t*>(r.rsp);
    if (!set_stack(r, r.rsp + 8, back)) return false;
    r.rax = value;
    return true;
}

bool mid_hook(uintptr_t rva, const uint8_t* expect, size_t n, MidFn fn) {
    uint8_t* target = reinterpret_cast<uint8_t*>(image() + rva);
    if (!expect || n < 5) return fail("fewer than 5 bytes checked");
    if (!guarded_equal(target, expect, n)) return fail("the bytes there are not the expected ones");
    std::lock_guard<std::mutex> lock(g_lock);
    auto made = safetyhook::MidHook::create(target, reinterpret_cast<safetyhook::MidHookFn>(fn));
    if (!made) {
        const auto& e = made.error();
        return fail(e.type == safetyhook::MidHook::Error::BAD_ALLOCATION ? "no memory for the mid-hook stub"
                                                                          : inline_error(e.inline_hook_error));
    }
    if (made->original_bytes().size() > n) {
        made->reset();
        return fail("the hook overwrites more bytes than were checked");
    }
    if (!g_mid) g_mid = new std::vector<safetyhook::MidHook>();
    g_mid->push_back(std::move(*made));
    t_error = "";
    return true;
}

bool redirect_call(uintptr_t site_rva, uintptr_t expect_target_rva, const void* new_target, uintptr_t* old) {
    uint8_t* site = reinterpret_cast<uint8_t*>(image() + site_rva);
    uint8_t cur[5];
    if (!guarded_copy(cur, site, 5)) return fail("the call site cannot be read");
    int32_t rel = 0;
    std::memcpy(&rel, cur + 1, 4);
    const uintptr_t target = reinterpret_cast<uintptr_t>(site) + 5 + static_cast<intptr_t>(rel);
    if (cur[0] != 0xE8) return fail("no call (E8) at the site");
    if (target != image() + expect_target_rva) return fail("the call does not go to the expected function");
    uintptr_t dest = reinterpret_cast<uintptr_t>(new_target);
    const intptr_t dist = static_cast<intptr_t>(dest - (reinterpret_cast<uintptr_t>(site) + 5));
    std::lock_guard<std::mutex> lock(g_lock);
    if (dist < INT32_MIN || dist > INT32_MAX) {
        // jmp qword ptr [rip+0] ; dq new_target, within reach of the call.
        auto stub = safetyhook::Allocator::global()->allocate_near({site}, 14);
        if (!stub) return fail("no memory within 2 GB of the call for its jump stub");
        uint8_t code[14] = {0xFF, 0x25, 0, 0, 0, 0};
        std::memcpy(code + 6, &dest, 8);
        std::memcpy(stub->data(), code, sizeof(code));
        FlushInstructionCache(GetCurrentProcess(), stub->data(), sizeof(code));
        dest = reinterpret_cast<uintptr_t>(stub->data());
        if (!g_stubs) g_stubs = new std::vector<safetyhook::Allocation>();
        g_stubs->push_back(std::move(*stub));
    }
    const int32_t now = static_cast<int32_t>(dest - (reinterpret_cast<uintptr_t>(site) + 5));
    if (!write_rel32(site + 1, now)) return false;
    if (old) *old = target;
    t_error = "";
    return true;
}

bool swap_pointer_abs(uintptr_t slot_addr, uintptr_t expect, const void* value, uintptr_t* old) {
    void** slot = reinterpret_cast<void**>(slot_addr);
    uintptr_t cur = 0;
    if (!guarded_copy(&cur, slot, sizeof(cur))) return fail("the slot cannot be read");
    if (cur != expect) return fail("the slot does not hold the expected pointer");
    DWORD prot = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &prot)) return fail("VirtualProtect failed");
    InterlockedExchangePointer(reinterpret_cast<void* volatile*>(slot), const_cast<void*>(value));
    DWORD ignored = 0;
    VirtualProtect(slot, sizeof(void*), prot, &ignored);
    if (old) *old = cur;
    t_error = "";
    return true;
}

bool swap_pointer(uintptr_t slot_rva, uintptr_t expect_rva, const void* value, uintptr_t* old) {
    return swap_pointer_abs(image() + slot_rva, image() + expect_rva, value, old);
}

bool read(uintptr_t addr, void* out, size_t n) {
    return addr && guarded_copy(out, reinterpret_cast<const void*>(addr), n);
}

bool write(uintptr_t addr, const void* in, size_t n) {
    return addr && guarded_copy(reinterpret_cast<void*>(addr), in, n);
}

}  // namespace coop
