# Notices

## Prepare to Co-op Edition

Copyright (C) 2026 zofrea1

This program is free software: you can redistribute it and/or modify it under the terms of the GNU General
Public License as published by the Free Software Foundation, either version 3 of the License, or (at your
option) any later version.

This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the
implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for
more details. You should have received a copy of the GNU General Public License along with this program (the
file `LICENSE`). If not, see <https://www.gnu.org/licenses/>.

### Additional permission under GNU GPL version 3 section 7

If you modify this Program, or any covered work, by linking or combining it with Dark Souls: Prepare to Die
Edition or Dark Souls: Remastered (or a modified version of either game) or any of the libraries and components
they load (including the Steamworks API, Direct3D 9, Direct3D 11, DXGI and the DirectX libraries, FMOD, DSfix
and DXVK), containing parts covered by the terms of their respective licenses, the licensors of this Program
grant you additional permission to convey the resulting work. The Corresponding Source of such a combination need not include the source code of those
works.

## Included works under other terms

- **DS1 FPS Unlock** (the `fps-unlock` submodule, built into the same `xinput1_3.dll`, and for Remastered the
  same `dinput8.dll`): MIT License,
  Copyright (c) 2026 zofrea1. See `fps-unlock/LICENSE` (in a release, `FPS-Unlock-LICENSE.txt`). Its files
  remain available under the MIT License on their own.
- **DXVK** 3.1.1 (`dxvk_d3d9.dll` in a release, unmodified): zlib/libpng License, Copyright (c) 2017 Philip
  Rebohle, (c) 2019 Joshua Ashton, (c) 2019 Robin Kertels. See `fps-unlock/third_party/dxvk/LICENSE` (in a
  release, `DXVK-LICENSE.txt`).
- **dearxan** 0.5.8 (the Remastered build's `dinput8.dll` links its release library, `dearxan.lib`, fetched and
  SHA-256 checked by `tools/fetch_dearxan.ps1`; its header is `third_party/dearxan/include/dearxan.h`): MIT
  License or Apache License 2.0, at your option, Copyright (c) 2025 William Tremblay (tremwil). See
  `third_party/dearxan/LICENSE-MIT` and `third_party/dearxan/LICENSE-APACHE` (in a release,
  `dearxan-LICENSE-MIT.txt` and `dearxan-LICENSE-APACHE.txt`). The library also holds the compiled code of the
  Rust crates dearxan uses and of the Rust standard library, under the MIT License, BSD-2-Clause (atomic-wait) and,
  for the standard library's compiler_builtins, MIT AND Apache-2.0 WITH LLVM-exception; their list and notices are in
  `third_party/dearxan/THIRD-PARTY.txt` (in a release, `dearxan-THIRD-PARTY.txt`).
- **SafetyHook** 0.7.0 (`third_party/safetyhook`, the amalgamated `safetyhook.hpp`/`safetyhook.cpp` of commit
  19223663, unmodified; built into the Remastered build's `dinput8.dll`): Boost Software License 1.0 (the license
  file names no copyright holder; the project is cursey's). See `third_party/safetyhook/LICENSE` (in a release,
  `SafetyHook-LICENSE.txt`).
- **Zydis** 4.1.0 with **Zycore** (`third_party/zydis`, the official amalgamated `Zydis.c`/`Zydis.h` of commit
  569320ad, unmodified; built into the Remastered build's `dinput8.dll`): MIT License, Copyright (c) 2014-2024
  Florian Bernd, Joel Höner (Zycore: 2018-2024). See `third_party/zydis/LICENSE` and
  `third_party/zydis/LICENSE-zycore` (in a release, `Zydis-LICENSE.txt` and `Zycore-LICENSE.txt`).
- **Title logo and movie** (`assets/PrepareToCoop-Title.png`, `assets/PrepareToCoop-Title.wmv`, and
  `src/title_art.inc` made from the logo):
  derived from Dark Souls: Prepare to Die Edition's own title screen, © Bandai Namco Entertainment Inc. and
  FromSoftware, Inc. They are not covered by the GNU GPL or the MIT License and are included only so the mod
  can show its title screen in the game.
- **YOUR TEAM DIED lettering** (`assets/TeamDied.png`, and `src/coop/team_died_art.inc` made from it): put
  together from the letters of the game's own YOU DIED and other text effects, © Bandai Namco Entertainment
  Inc. and FromSoftware, Inc. Not covered by the GNU GPL or the MIT License; included only so the mod can show
  it in the game after a team wipe.
- **Vigil Soapstone icon** (`assets/VigilSoapstone.png`, and its part of `src/coop/icon_art.inc`): the game's own
  White Sign Soapstone icon, recoloured and with feathers added, © Bandai Namco Entertainment Inc. and FromSoftware,
  Inc. Not covered by the GNU GPL or the MIT License; included only so the mod can show the item in the game.
- **Remastered's title logo, YOUR TEAM DIED lettering and item icons** (`src/dsr/title_logo.inc`, with the title movie's
  edition line, `src/dsr/coop/team_died_art.inc`, `assets/DeathKnell-2x.png`,
  `assets/VigilSoapstone-2x.png` and `src/dsr/coop/icon_art.inc`): made in the same way from Dark Souls:
  Remastered's own title logo, letters and icons, © Bandai Namco Entertainment Inc. and FromSoftware, Inc. Not
  covered by the GNU GPL or the MIT License; included only so the mod can show them in the game.

Dark Souls is a trademark of Bandai Namco Entertainment Inc. This mod is not affiliated with or endorsed by
Bandai Namco Entertainment or FromSoftware.

## Credits

Prepare to Co-op Edition follows Seamless Co-op for Dark Souls Remastered by Yui: its items, rules and session
behaviour were studied and written again for Prepare to Die Edition. No code of that mod is used.
