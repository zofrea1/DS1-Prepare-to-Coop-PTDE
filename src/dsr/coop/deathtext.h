// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#pragma once

// The death text of a team wipe: "YOUR TEAM DIED" instead of "YOU DIED" when every co-op player fell and the world
// starts over, and (1.7.0) when invaders lose as a team: two or more invaders in a world, every one of them fallen,
// the invasion not won (they spectate each other meanwhile, spectate.cpp). "YOU DIED" is no string but a band of the
// game's menu atlas Menu14; for a wipe that band is lettered anew while the text shows, and the game's own band is put
// back afterwards. Every other death keeps "YOU DIED". Remastered (D68): the band itself is title.cpp's
// (title_death_band, Direct3D 11); this file decides when.

namespace coop::deathtext {

// Hooks the game's SetTextEffect (the death script asks for the text there).
bool install();
// The render thread, right before the game presents a frame: the band takes the text that is asked for.
void render();
// Game thread, every frame: once the player stands in the world again, the band goes back to the game's own text.
void tick();

}  // namespace coop::deathtext
