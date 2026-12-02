// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#include "netsafe.h"

#include "hook.h"
#include "log.h"

#include <windows.h>

#include <cstdint>
#include <cstring>

namespace coop::netsafe {

namespace {

// PTDE: the game's reader of a property list sent over the network (0x708AC0, called at 0x6F9837 and 0x70C319): each
// entry is an int, an int64, a double or a text. A text is copied one UTF-16 character at a time into a stack buffer
// of 1024 characters until a 0 arrives, with no limit, so a longer text from another player overwrote the stack
// cookie, the exception record and the return address: the remote code execution reported for Dark Souls in 2022,
// which Prepare to Die Edition never received a patch for. src/coop/netsafe.cpp guards the copy at 0x708D1B.
//
// Remastered: the twin is the DLNR control message 0x18's reader (0x107BD80; the property list a session's host
// sends, session-design 13.1). Its text copy (0x107BEA0 .. 0x107BEC4) is bounded by the game itself: the 1024
// characters are zeroed first and the loop stops after 1023 (`cmp ebx, 3FFh ; jb`), so the last one always holds the
// 0 that ends the text. Nothing is patched; install() checks that the bound is there. Two more walls stand in front
// of it on Remastered: the invitation is a lobby id, so no peer's serialized search result is ever read (PTDE's other
// caller), and the game's frames reach its parsers only from players Prepare to Co-op let in (the tunnel, D1/D70).
constexpr uintptr_t kCopyLoop = 0x107BEB0;  // PTDE 0x00708D10: store the character, count, test the end and the bound
// mov ecx, ebx ; mov [rbp+rcx*2-50h], ax ; inc ebx ; test ax, ax ; jz +8 ; cmp ebx, 3FFh ; jb 0x107BEA0
static const uint8_t kBoundedCopy[22] = {0x8B, 0xCB, 0x66, 0x89, 0x44, 0x4D, 0xB0, 0xFF, 0xC3, 0x66, 0x85,
                                         0xC0, 0x74, 0x08, 0x81, 0xFB, 0xFF, 0x03, 0x00, 0x00, 0x72, 0xDA};

int g_state = 0;  // install(): 1 the game bounds the copy, -1 the code did not match, 0 not tried

}  // namespace

bool install() {
    g_state = bytes_match(kCopyLoop, kBoundedCopy, sizeof(kBoundedCopy)) ? 1 : -1;
    return g_state > 0;
}

void report() {
    if (g_state > 0) {
        LOG_INFO("[coop] Network safety: the game keeps texts in network property lists within its buffer itself (the "
                 "2022 remote code execution, 0x%llX); the game's frames come only from players let in",
                 static_cast<unsigned long long>(kCopyLoop));
    } else if (g_state < 0) {
        LOG_ERROR("[coop] Network safety: the game's property text copy at 0x%llX is not the bounded one this build "
                  "knows; the game's frames still come only from players let in",
                  static_cast<unsigned long long>(kCopyLoop));
    }
}

}  // namespace coop::netsafe
