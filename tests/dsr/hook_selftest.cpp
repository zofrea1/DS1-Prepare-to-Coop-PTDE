// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// Offline self-test of the Remastered hook toolkit (src/dsr/coop/hook.h), x64: every kind of hook against this
// program's own functions and data, where image() is this exe. Built and run by tests\dsr\build_hook_selftest.bat;
// exit code 0 when every check passes.
#include "hook.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdio>
#include <cstring>

namespace {

int g_failed = 0;
int g_passed = 0;

void check(bool ok, const char* what) {
    std::printf("%s  %s%s%s\n", ok ? "PASS" : "FAIL", what, ok ? "" : ": ", ok ? "" : coop::last_error());
    ok ? ++g_passed : ++g_failed;
}

volatile int g_bias = 0;

// Each test function does enough work that its first instructions are at least 5 bytes before any branch or ret.
__declspec(noinline) int mul(int a, int b) {
    volatile int x = a;
    x = x * b;
    return x + g_bias;
}
__declspec(noinline) int add3(int a, int b, int c) {
    volatile int x = a;
    x += b;
    x += c;
    return x + g_bias;
}
__declspec(noinline) int other(int a, int b, int c) {
    volatile int x = a;
    x -= b;
    x -= c;
    return x + 1000 + g_bias;
}
__declspec(noinline) int skipped(int a) {
    volatile int x = a;
    x *= 3;
    x += 7;
    return x + g_bias;
}
__declspec(noinline) double fscale(double v) {
    volatile double x = v;
    x *= 2.0;
    return x + g_bias;
}
__declspec(noinline) int callee(int v) {
    volatile int x = v;
    x += 5;
    return x + g_bias;
}
__declspec(noinline) int caller(int v) {
    volatile int r = callee(v);
    r = r * 10;
    return r + g_bias;
}
__declspec(noinline) int replacement(int v) { return v + 500 + g_bias; }
__declspec(noinline) int table_a(int v) { return v + 1 + g_bias; }
__declspec(noinline) int table_b(int v) { return v + 2 + g_bias; }
__declspec(noinline) int table_c(int v) { return v + 3 + g_bias; }

using IntFn = int (*)(int);
IntFn g_table[2] = {&table_a, &table_b};
volatile uint8_t g_data[8] = {1, 2, 3, 4, 5, 6, 7, 8};

uintptr_t rva_of(const void* p) { return reinterpret_cast<uintptr_t>(p) - coop::image(); }

// The first bytes of a function as they are now (the "expected" bytes for the hook).
void head(const void* fn, uint8_t* out, size_t n) { std::memcpy(out, fn, n); }

// detour
using MulFn = int (*)(int, int);
MulFn g_mul_orig = nullptr;
int hk_mul(int a, int b) { return g_mul_orig(a, b) + 1000; }

// mid_hook: register edits (rcx/rdx/r8 at add3's entry), rip change, ret, xmm.
void mid_add3(coop::Regs& r) {
    r.rcx = 100;  // a
    r.r8 += 1;    // c
}
void mid_redirect(coop::Regs& r) { coop::jump(r, reinterpret_cast<uintptr_t>(&other)); }
void mid_ret(coop::Regs& r) { coop::ret(r, 4242); }
void mid_xmm(coop::Regs& r) { r.xmm0.f64[0] = 21.0; }

// A function far from this exe (more than 2 GB away), for redirect_call's jump stub: mov eax, 77 ; ret.
void* far_function() {
    static const uint8_t code[] = {0xB8, 0x4D, 0x00, 0x00, 0x00, 0xC3};
    const uintptr_t here = coop::image();
    for (uintptr_t at = here + 0x200000000ull; at < here + 0x1000000000ull; at += 0x10000000ull) {
        void* p = VirtualAlloc(reinterpret_cast<void*>(at), 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        if (p) {
            std::memcpy(p, code, sizeof(code));
            return p;
        }
    }
    return nullptr;
}

// The E8 in `fn` that calls `target`.
uintptr_t find_call(const void* fn, const void* target) {
    const auto* p = static_cast<const uint8_t*>(fn);
    for (int i = 0; i < 64; ++i) {
        if (p[i] != 0xE8) continue;
        int32_t rel = 0;
        std::memcpy(&rel, p + i + 1, 4);
        if (reinterpret_cast<uintptr_t>(p + i + 5 + rel) == reinterpret_cast<uintptr_t>(target)) {
            return reinterpret_cast<uintptr_t>(p + i);
        }
    }
    return 0;
}

}  // namespace

int main() {
    std::printf("image %p\n", reinterpret_cast<void*>(coop::image()));
    uint8_t h[16];

    // patch: wrong bytes refused, right bytes written.
    {
        const uint8_t wrong[2] = {9, 9}, right[2] = {3, 4}, repl[2] = {0x33, 0x44};
        const uintptr_t r = rva_of(const_cast<uint8_t*>(&g_data[2]));
        check(!coop::patch(r, wrong, repl, 2) && g_data[2] == 3, "patch refuses unexpected bytes");
        check(coop::patch(r, right, repl, 2) && g_data[2] == 0x33 && g_data[3] == 0x44, "patch writes");
        check(coop::bytes_match(r, repl, 2), "bytes_match");
    }

    // detour: the trampoline runs the original.
    {
        head(reinterpret_cast<void*>(&mul), h, 16);
        uint8_t bad[16];
        std::memcpy(bad, h, 16);
        bad[1] ^= 0xFF;
        check(coop::detour(rva_of(reinterpret_cast<void*>(&mul)), bad, 16, reinterpret_cast<void*>(&hk_mul)) == nullptr,
              "detour refuses unexpected bytes");
        check(coop::detour(rva_of(reinterpret_cast<void*>(&mul)), h, 2, reinterpret_cast<void*>(&hk_mul)) == nullptr,
              "detour refuses fewer than 5 checked bytes");
        g_mul_orig = reinterpret_cast<MulFn>(
            coop::detour(rva_of(reinterpret_cast<void*>(&mul)), h, 16, reinterpret_cast<void*>(&hk_mul)));
        check(g_mul_orig != nullptr, "detour installs");
        check(mul(6, 7) == 1042, "detour: hook + trampoline (6*7 + 1000)");
    }

    // mid_hook: registers edited.
    {
        head(reinterpret_cast<void*>(&add3), h, 16);
        check(coop::mid_hook(rva_of(reinterpret_cast<void*>(&add3)), h, 16, &mid_add3), "mid_hook installs");
        check(add3(1, 2, 3) == 106, "mid_hook: rcx and r8 edited (100 + 2 + 4)");
    }
    // mid_hook: rip changed (continues in another function with the same arguments).
    {
        head(reinterpret_cast<void*>(&skipped), h, 16);
        check(coop::mid_hook(rva_of(reinterpret_cast<void*>(&skipped)), h, 16, &mid_redirect), "mid_hook (rip) installs");
        check(reinterpret_cast<int (*)(int, int, int)>(&skipped)(50, 5, 5) == 1040,
              "mid_hook: rip set, other() ran (50 - 5 - 5 + 1000)");
    }
    // mid_hook: ret (return at once with a value) and xmm writes.
    {
        head(reinterpret_cast<void*>(&callee), h, 16);
        check(coop::mid_hook(rva_of(reinterpret_cast<void*>(&callee)), h, 16, &mid_ret), "mid_hook (ret) installs");
        check(callee(1) == 4242, "mid_hook: ret() returned 4242 without running the function");
        check(caller(1) == 42420, "mid_hook: ret() returned to the caller (4242 * 10)");
        head(reinterpret_cast<void*>(&fscale), h, 16);
        check(coop::mid_hook(rva_of(reinterpret_cast<void*>(&fscale)), h, 16, &mid_xmm), "mid_hook (xmm) installs");
        check(fscale(1.0) == 42.0, "mid_hook: xmm0 edited (21 * 2)");
    }

    // redirect_call: near target, then a target more than 2 GB away (jump stub).
    {
        const uintptr_t site = find_call(reinterpret_cast<void*>(&caller), reinterpret_cast<void*>(&callee));
        check(site != 0, "found caller's call to callee");
        uintptr_t old = 0;
        check(!coop::redirect_call(rva_of(reinterpret_cast<void*>(site)), rva_of(reinterpret_cast<void*>(&table_a)),
                                   reinterpret_cast<void*>(&replacement)),
              "redirect_call refuses an unexpected target");
        check(coop::redirect_call(rva_of(reinterpret_cast<void*>(site)), rva_of(reinterpret_cast<void*>(&callee)),
                                  reinterpret_cast<void*>(&replacement), &old) &&
                  old == reinterpret_cast<uintptr_t>(&callee),
              "redirect_call (near)");
        check(caller(1) == 5010, "redirect_call: replacement ran ((1 + 500) * 10)");
        void* distant = far_function();
        check(distant != nullptr && reinterpret_cast<uintptr_t>(distant) - coop::image() > 0x80000000ull,
              "far function allocated beyond 2 GB");
        check(coop::redirect_call(rva_of(reinterpret_cast<void*>(site)), rva_of(reinterpret_cast<void*>(&replacement)),
                                  distant),
              "redirect_call (far, through a stub)");
        check(caller(1) == 770, "redirect_call: far function ran (77 * 10)");
    }

    // swap_pointer: a table slot.
    {
        const uintptr_t slot = rva_of(&g_table[0]);
        uintptr_t old = 0;
        check(!coop::swap_pointer(slot, rva_of(reinterpret_cast<void*>(&table_b)), reinterpret_cast<void*>(&table_c)),
              "swap_pointer refuses an unexpected value");
        check(coop::swap_pointer(slot, rva_of(reinterpret_cast<void*>(&table_a)), reinterpret_cast<void*>(&table_c), &old) &&
                  old == reinterpret_cast<uintptr_t>(&table_a),
              "swap_pointer");
        check(g_table[0](10) == 13, "swap_pointer: table_c called (10 + 3)");
    }

    // read / write, guarded.
    {
        int v = 0;
        check(!coop::read(0x10, &v, sizeof(v)), "read of an unmapped address fails safely");
        check(coop::read(reinterpret_cast<uintptr_t>(&g_data[0]), &v, 1) && (v & 0xFF) == 1, "read");
        const uint8_t nine = 9;
        check(coop::write(reinterpret_cast<uintptr_t>(&g_data[7]), &nine, 1) && g_data[7] == 9, "write");
    }

    std::printf("%d passed, %d failed\n", g_passed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
