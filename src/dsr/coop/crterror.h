// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#pragma once

// The game's own C runtime errors (its "Microsoft Visual C++ Runtime Library" box), logged with where they came from.
// Remastered: the game uses the shared C runtime (ucrtbase.dll, vcruntime140.dll), whose errors go through handlers
// (pure virtual call, abort, invalid parameter) instead of PTDE's _NMSG_WRITE.

namespace coop::crterror {

// From DllMain (Remastered: dearxan's callback, coop_install_early).
void install();

}  // namespace coop::crterror
