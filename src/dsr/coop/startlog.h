// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#pragma once

// Remastered only (no PTDE twin). The FPS Unlock opens its log (DSR-FPS-Unlock.log) on its start-up thread, after
// DllMain and usually after dearxan's callback at the game's entry point. What the co-op does before that (the server
// cut-off, Arxan, the early hooks) is kept here with its time and written to the log by flush(); from then on these
// write to the log at once. Safe from any thread, DllMain included.

namespace coop::startlog {

void info(const char* fmt, ...);
void error(const char* fmt, ...);
// The start-up thread, once the log is open (DsrExtension::start): writes the kept lines.
void flush();

}  // namespace coop::startlog
