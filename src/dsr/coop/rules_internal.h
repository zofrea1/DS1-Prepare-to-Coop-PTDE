// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// Remastered port, temporary: rules.cpp is ported in two translation units, rules.cpp = PTDE rules.cpp lines
// 1-4078 (agent "rules") and rules_part2.cpp = lines 4079-8848 (agent "rules2", which include every public rules.h
// function). PTDE keeps the helpers both halves share in anonymous namespaces of one file; while the halves are
// apart they are declared here. The leader merges the halves into one rules.cpp (and drops this header) when both
// are ported.
#pragma once

#include "rules.h"

#include <cstddef>
#include <cstdint>

namespace coop::rules::detail {

// ---- first half (defined in rules.cpp; agent "rules")

// ---- second half (defined in rules_part2.cpp; agent "rules2")

}  // namespace coop::rules::detail
