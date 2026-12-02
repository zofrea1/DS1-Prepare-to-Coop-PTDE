# SPDX-License-Identifier: GPL-3.0-or-later
# Writes the Remastered build's DSR-Coop-FPS-Unlock.ini (build_dsr.bat): a Remastered heading, Prepare to Co-op's
# sections from its template (PrepareToCoop.ini, the same keys as on PTDE) and the Remastered FPS Unlock's own INI
# (fps-unlock\DSR-FPS-Unlock.ini), whose [Diagnostics] stays last. Run from the repository root. The PTDE build's
# tools\make_ini.ps1 is left as it is.
#
# The co-op sections' texts are still PTDE's (they name xinput1_3.dll and DARKSOULS.exe); the Remastered port changes
# them as its parts come in.
param([string]$Out = "build\dsr\DSR-Coop-FPS-Unlock.ini")
$ErrorActionPreference = 'Stop'

$coop = [regex]::Match((Get-Content -Raw 'src\version.h'), '#define\s+PREPARE_TO_COOP_VERSION\s+"([^"]+)"').Groups[1].Value
$fps = [regex]::Match((Get-Content -Raw 'fps-unlock\src\common\fpsu_version.h'), '#define\s+FPSU_DSR_VERSION_STR\s+"([^"]+)"').Groups[1].Value
if (-not $coop -or -not $fps) { throw "could not read the versions (Prepare to Co-op '$coop', FPS Unlock '$fps')" }

$template = (Get-Content -Raw 'PrepareToCoop.ini').Replace("`r`n", "`n").Replace('@COOP@', $coop).Replace('@FPS@', $fps)
$fpsIni = (Get-Content -Raw 'fps-unlock\DSR-FPS-Unlock.ini').Replace("`r`n", "`n")

$coopStart = [regex]::Match($template, '(?m)^\[PrepareToCoop\]')
$main = $template.IndexOf('@FPS_MAIN@')
$rest = $template.IndexOf('@FPS_REST@')
$fpsFirst = [regex]::Match($fpsIni, '(?m)^\[')
if (-not $coopStart.Success -or $main -lt $coopStart.Index -or $rest -lt $main -or -not $fpsFirst.Success) {
    throw "PrepareToCoop.ini needs [PrepareToCoop], then @FPS_MAIN@, then @FPS_REST@; DSR-FPS-Unlock.ini a section"
}
$coopMain = $template.Substring($coopStart.Index, $main - $coopStart.Index).TrimEnd()
# Drop the template's heading line for the FPS Unlock's first part: here the FPS Unlock's sections come whole, last.
$coopMain = [regex]::Replace($coopMain, '\n# --- The FPS Unlock: frame rate and display ---\s*$', '').TrimEnd() + "`n"
$coopRest = $template.Substring($main + '@FPS_MAIN@'.Length, $rest - $main - '@FPS_MAIN@'.Length).Trim() + "`n"

$head = @"
# Prepare to Co-op Edition  v$coop  (Dark Souls: Remastered)  -- WORK IN PROGRESS, NOT FOR PLAY
# Includes the DS1 Remastered FPS Unlock v${fps}: this one file holds the settings of both.
# Place dinput8.dll and this file next to DarkSoulsRemastered.exe.
#
# PrepareToCoop = true: Arxan (the executable's protection) is neutered with dearxan so the co-op's
# changes stay in, and FromSoftware's servers are cut off first (the game runs as Steam's Spacewar,
# app 480, and its login to FromSoftware is blocked). If either cannot be done, the co-op stays off.
# PrepareToCoop = false: this is the plain Remastered FPS Unlock (no dearxan, no cut-off).
#
# The co-op settings below are the PTDE build's, with its texts; the Remastered port is not finished.

"@
$text = $head.Replace("`r`n", "`n") + "`n" + $coopMain + "`n" + $coopRest + "`n" + $fpsIni.Substring($fpsFirst.Index).TrimEnd() + "`n"
if ($text.LastIndexOf('[Diagnostics]') -lt $text.LastIndexOf('[PrepareToCoopDetails]')) {
    throw "the written INI must end with the FPS Unlock's [Diagnostics]"
}
New-Item -ItemType Directory -Force (Split-Path $Out) | Out-Null
[IO.File]::WriteAllText((Join-Path (Get-Location) $Out), $text, (New-Object Text.UTF8Encoding $false))
Write-Host "Wrote $Out (Prepare to Co-op $coop, FPS Unlock $fps)"
