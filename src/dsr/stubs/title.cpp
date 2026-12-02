// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// STUB (Remastered): title.h's functions, doing nothing, until src/dsr/title.cpp is ported (on PTDE the logo is a
// Direct3D 9 texture swap and the title movie a file the game opens). build_dsr.bat compiles this file only while
// src/dsr/title.cpp does not exist.
#include "../title.h"

#include "log.h"

bool title_install(bool coop) {
    if (coop) LOG_INFO("[coop] title: not ported to Remastered yet (stub; the game keeps its own logo)");
    return true;
}
unsigned title_entries() { return 0; }
bool title_watched() { return false; }
