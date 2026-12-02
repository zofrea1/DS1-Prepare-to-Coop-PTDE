# SPDX-License-Identifier: GPL-3.0-or-later
# Writes the Remastered build's DSR-Coop-FPS-Unlock.ini (build_dsr.bat): a Remastered heading, Prepare to Co-op's
# sections from its template (PrepareToCoop.ini, the same keys as on PTDE) and the Remastered FPS Unlock's own INI
# (fps-unlock\DSR-FPS-Unlock.ini), whose [Diagnostics] stays last. Run from the repository root. The PTDE build's
# tools\make_ini.ps1 is left as it is.
#
# The co-op sections keep PTDE's keys and texts; the texts below are changed only where Remastered forces it (D53: file
# names, the game's own numbers, keys that do nothing there, the update check's download, the log upload's folder).
param([string]$Out = "build\dsr\DSR-Coop-FPS-Unlock.ini")
$ErrorActionPreference = 'Stop'

$coop = [regex]::Match((Get-Content -Raw 'src\version.h'), '#define\s+PREPARE_TO_COOP_VERSION\s+"([^"]+)"').Groups[1].Value
$fps = [regex]::Match((Get-Content -Raw 'fps-unlock\src\common\fpsu_version.h'), '#define\s+FPSU_DSR_VERSION_STR\s+"([^"]+)"').Groups[1].Value
if (-not $coop -or -not $fps) { throw "could not read the versions (Prepare to Co-op '$coop', FPS Unlock '$fps')" }

$template = (Get-Content -Raw 'PrepareToCoop.ini').Replace("`r`n", "`n").Replace('@COOP@', $coop).Replace('@FPS@', $fps)

# Texts Remastered forces to differ (D53), each replaced exactly once.
function Replace-Once([string]$text, [string]$old, [string]$new) {
    $at = $text.IndexOf($old)
    if ($at -lt 0 -or $text.IndexOf($old, $at + 1) -ge 0) { throw "PrepareToCoop.ini: expected once: $old" }
    return $text.Replace($old, $new)
}
# D63: the co-op's save is DRAKS0005.ptc on Remastered: DRAKS0005.co2 there is Yui's Seamless Co-op's save.
$template = Replace-Once $template "# The save file's extension while Prepare to Co-op is on (vanilla: sl2).`nSaveFileExtension = co2`n" (
    "# The save file's extension while Prepare to Co-op is on (vanilla: sl2). On Remastered it is ptc,`n" +
    "# not co2 as on Prepare to Die Edition: DRAKS0005.co2 is Yui's Seamless Co-op's save there.`n" +
    "SaveFileExtension = ptc`n")
$template = Replace-Once $template "#    character, copy Documents\NBGI\DarkSouls\DRAKS0005.sl2 to DRAKS0005.co2 first." (
    "#    character, copy DRAKS0005.sl2 to DRAKS0005.ptc first, in`n" +
    "#    Documents\NBGI\DARK SOULS REMASTERED\<your number>.")
# Which game it is for.
$template = Replace-Once $template (
    "# Asylum to the Kiln. An independent co-op mod for Prepare to Die Edition, inspired by`n" +
    "# Yui's Seamless Co-op for Remastered (ds1sc). Works whether or not FPSUnlock is on.") (
    "# Asylum to the Kiln. An independent co-op mod for Dark Souls: Remastered and Prepare to Die`n" +
    "# Edition, inspired by Yui's Seamless Co-op for Remastered (ds1sc). Works whether or not`n" +
    "# FPSUnlock is on.")
# The title's replacement files (PrepareToCoop-Title.png / .wmv) are PTDE's only.
$template = Replace-Once $template (
    "#    after it. A PrepareToCoop-Title.png next to DARKSOULS.exe replaces the built-in logo`n" +
    "#    (512 x 512; docs/PREPARE-TO-COOP.md says which parts the game uses), a`n" +
    "#    PrepareToCoop-Title.wmv the built-in movie (tools/build_title_movie.bat makes one).`n") (
    "#    after it.`n")
# Why Spacewar: Remastered's own online play is FromSoftware's servers, which the co-op cuts off.
$template = Replace-Once $template (
    "#  - The game runs as Steam's Spacewar (app 480): PTDE's own lobbies were switched off in`n" +
    "#    2022. Steam shows you as playing Spacewar.") (
    "#  - The game runs as Steam's Spacewar (app 480), cut off from FromSoftware's servers (see`n" +
    "#    the top of this file). Steam shows you as playing Spacewar.")
# Remastered's game holds six players (PTDE four); the co-op makes room for up to 64 on both (G7). PTDE's test
# history and version notes are left out.
$template = Replace-Once $template (
    "# How many players a session holds: the host, the guests and the invaders together, 2 to 64`n" +
    "# (NPC summons do not count). The game itself holds 4; Prepare to Co-op makes room for up to`n" +
    "# 64 (8 tested with eight players; more since 2.7.0, tested with NPC phantoms standing in).`n" +
    "# Every player's game needs room: a host lets a fifth player in only when every game in the`n" +
    "# session, the joiner's too, is set high enough and runs 1.4.0 or later (a ninth, 2.7.0 or`n" +
    "# later). Every other player and every NPC summon gets a floating health bar (the game's HUD has`n" +
    "# seven; more are made in it as needed). The game makes room for this many when it starts, so a`n" +
    "# higher number takes effect after a restart. 4 = the game's own number.") (
    "# How many players a session holds: the host, the guests and the invaders together, 2 to 64`n" +
    "# (NPC summons do not count). The game itself holds 6; Prepare to Co-op makes room for up to`n" +
    "# 64. Every player's game needs room: a host lets a seventh player in only when every game in`n" +
    "# the session, the joiner's too, is set high enough (a Prepare to Die Edition game in the`n" +
    "# session holds 4 by itself). Every other player and every NPC summon gets a floating health`n" +
    "# bar (the game's HUD has seven; more are made in it as needed). The game makes room for this`n" +
    "# many when it starts, so a higher number takes effect after a restart. 6 = the game's own`n" +
    "# number.")
# D76: the update check wants this game's download in the release.
$template = Replace-Once $template (
    "# At each start, look on Prepare to Co-op's GitHub Releases page for a newer version, and`n" +
    "# say so on the title screen when there is one (it goes away once a character is loaded).`n" +
    "# One small request to api.github.com; nothing else is sent. false = no check.") (
    "# At each start, look on Prepare to Co-op's GitHub Releases page for a newer version with a`n" +
    "# Remastered download (Prepare-to-Coop-v<version>-REMASTERED.zip, in the same release as`n" +
    "# Prepare to Die Edition's zip), and say so on the title screen when there is one (it goes away`n" +
    "# once a character is loaded). One small request to api.github.com; nothing else is sent.`n" +
    "# false = no check.")
# D76: Remastered's logs are filed apart from PTDE's.
$template = Replace-Once $template (
    "# they are (letters, digits, - and _; anything else becomes _). Empty = this PC's name.`n") (
    "# they are (letters, digits, - and _; anything else becomes _). Empty = this PC's name.`n" +
    "# Remastered's logs go in that name's folder with -DSR added (MyPC-DSR), apart from Prepare to`n" +
    "# Die Edition's.`n")
# The game's own network log is not in Remastered's executable; its lobby calls still are.
$template = Replace-Once $template (
    "# do not meet; off by default (it adds a few hundred lines a session).`n") (
    "# do not meet; off by default (it adds a few hundred lines a session). Remastered's game was`n" +
    "# built without its network messages: here only its lobby calls are logged.`n")
# Remastered has no node network of its own players on Spacewar.
$template = Replace-Once $template (
    "# Your game also looks for unmodded Dark Souls players on Spacewar to link with, as they could`n" +
    "# already link with you: more players' messages, bloodstains, ghosts and vagrants. Co-op and`n" +
    "# invasions stay between Prepare to Co-op players.`n") (
    "# Prepare to Die Edition: your game also looks for unmodded Dark Souls players on Spacewar to`n" +
    "# link with. Nothing on Remastered: unmodded Remastered players play on FromSoftware's servers,`n" +
    "# never on Spacewar, and its game makes no searches of its own.`n")
# The helper sits beside Remastered's DLL and runs as Remastered.
$template = Replace-Once $template (
    "# With this on, a small helper (PTC-Achievements.exe, next to xinput1_3.dll) runs as Dark Souls`n" +
    "# beside the game and the game's achievements unlock there, as they do without the mod. In a co-op`n" +
    "# session, a bell rung or a boss defeated in another player's game unlocks its achievement for`n" +
    "# everyone in the session.`n") (
    "# With this on, a small helper (PTC-Achievements.exe, next to dinput8.dll) runs as Dark Souls:`n" +
    "# Remastered beside the game and the game's achievements unlock there, as they do without the`n" +
    "# mod. In a co-op session, a bell rung or a boss defeated in another player's game unlocks its`n" +
    "# achievement for everyone in the session.`n")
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
# The co-op settings are Prepare to Die Edition's; where Remastered differs, the text below says so.

"@
$text = $head.Replace("`r`n", "`n") + "`n" + $coopMain + "`n" + $coopRest + "`n" + $fpsIni.Substring($fpsFirst.Index).TrimEnd() + "`n"
if ($text.LastIndexOf('[Diagnostics]') -lt $text.LastIndexOf('[PrepareToCoopDetails]')) {
    throw "the written INI must end with the FPS Unlock's [Diagnostics]"
}
New-Item -ItemType Directory -Force (Split-Path $Out) | Out-Null
[IO.File]::WriteAllText((Join-Path (Get-Location) $Out), $text, (New-Object Text.UTF8Encoding $false))
Write-Host "Wrote $Out (Prepare to Co-op $coop, FPS Unlock $fps)"
