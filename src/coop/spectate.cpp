// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#include "spectate.h"

#include "farenemies.h"
#include "game.h"
#include "hook.h"
#include "log.h"
#include "remote.h"
#include "motion.h"
#include "rules.h"
#include "stress.h"
#include "text.h"
#include "visible.h"
#include "world.h"
#include "xinput_proxy.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace coop::spectate {

void log_enemies(float reach);  // diagnostics (below)

namespace {

// ---------------------------------------------------------------- addresses
// The Lua event system's HP test (0xD53B70: OnCharacterHP kind 0xD, OnCharacterDead kind 0xE, HP drop kind 0x2D)
// hands every event it fires to one call. The global script registers OnCharacterDead(99999, LOCAL_PLAYER,
// 'OnEvent_4000', everytime): the test fires every frame while the local player is dead (OnEvent_4000 ignores the
// repeats through flag 4000), so an event that is not passed on is simply asked for again on the next frame.
// Remastered Seamless Co-op holds the same call (DSR 0x1404A7740 from 0x1404CFAF0).
constexpr uint32_t kDeathEventCall = 0x00D53CF0;
constexpr uint32_t kLuaDispatch = 0x00D66130;  // stdcall(kind, event, entity, extra), esi = event system; ret 0x10
constexpr int kKindDead = 0xE;
constexpr int kLocalPlayer = 10000;            // LOCAL_PLAYER
// The camera. The in-game step (0xEFD2F0) hands ChrCam's update (0xF14320) the character to follow: the debug
// "player" ([0x137D648]+0xEC, read by the menus and the pad as well, so it is not used here) or else the local
// player. The update turns to the death camera while WorldChrMan+0x40 is set (the local player died: 0xE8332E
// sets it, a revival clears it). While we spectate, the follow camera gets the teammate, and the death camera's
// flag reads clear for that character only; the game's own value stays as it is for when the death goes ahead.
constexpr uint32_t kCamChrSite = 0x00EFDB1F;   // mov edx,[0x137D648] ; mov ecx,[edx+0xEC]
// The area's look: later in the same step (0xEFE4C3) the frame's draw parameters are taken from the floor of the same
// character, the debug "player" or else the local player: 0xEAF340 (eax = its floor, chr+0x29C) sets the lens flare,
// shadow, depth of field, tone map and tone correction (the colour grading) of that floor's MSB part (HitIns+8: its
// part's ids at +0x58 +7..+0xB, made area << 8 | id with the area at HitIns+0xE by 0x42E430), each blended in over
// 0.5 s (0x10002F0); and the draw state's +0x38 takes the character's +0x294 (SetFloor's value of the floor,
// 0xE6E68A). A floor in another area takes that area's DrawParam (every area's a%02d_DrawParam.parambnd is loaded
// with the world, 0xDE7AA0), so the far teammate's floor gives their area's grading. While we follow a teammate both
// reads take them, as the camera does: the look of their area was ours before (2026-11-05: "the color grading / the
// lighting looks incorrect when spectating someone from far away").
constexpr uint32_t kDrawChrSite = 0x00EFE4C9;     // mov eax,[esi+0xEC] (esi = [0x137D648]): the floor's character
constexpr uint32_t kDrawChrSite2 = 0x00EFE4EF;    // mov esi,[esi+0xEC]: the same for +0x294
constexpr uint32_t kCamDeadSite = 0x00F1457A;  // mov al,[esi+0x40] ; setne [esp+0x6F]  (esi = WorldChrMan)
// The point the follow camera turns around: ChrExFollowCam's update (0xF02720, edi = the character it follows) takes
// the character's physics position ([[chr+0x28]+0x1C]+0x10, at 0xF02ACA) as its target, once a frame, and orbits it at
// the camera's distance and height, with its collision tests from there. The Death Knell's view on a summon sign has
// no character to give the camera (1.5.0: "the camera stays with the player" for a sign), so while it shows one the
// target read here for our own character is the sign's point: the camera turns around the sign as around a player
// standing on it, and the player's stick still turns it.
constexpr uint32_t kCamTargetSite = 0x00F02B68;   // movq xmm0,[eax+10h]; movq [esp+20h],xmm0; movq xmm0,[eax+18h]
// Its end (0xF04CCF) builds the camera's matrix (+0x60) in the frame of the same character: 0xE72830 (eax = the
// character, ecx = out) writes the character's 3x4 transform from its physics (0xEC1A60: the translation at +0x0C,
// +0x1C, +0x2C). The sign's point is put in that frame too, so the camera is placed as for our character standing
// there (its own facing).
constexpr uint32_t kCamFrameCall = 0x00F04CD9;    // call 0xE72830
constexpr uint32_t kChrTransform = 0x00E72830;
constexpr uint32_t kDebugChrVar = 0x0137D648;
constexpr uint32_t kWorldChrManVar = 0x0137D644;  // +0x24 player characters, +0x28 their array (0x20 each)
// The cameras turn by the followed character's controller input (ChrCtrl+0x244, else +0x54: the vector at +0x40),
// as Remastered Seamless Co-op's camera hook (DSR 0x140237517) shows. A remote player's controller is the network's,
// so the camera kept turning by itself while spectating (2026-10-17 test; locking on stopped it). While a teammate
// is followed these three reads take the local player's controller instead, as Remastered does:
constexpr uint32_t kCamInputFollow = 0x00F04B2C;  // ChrExFollowCam 0xF02720: mov eax,[ebp+10h]; mov eax,[eax+28h]; cmp [eax+244h],0
constexpr uint32_t kCamInputAim = 0x00F18AFA;     // the aim camera 0xF18860: mov eax,[edi+28h]; mov ecx,[eax+244h]; test ecx,ecx
constexpr uint32_t kCamInputBack = 0x00F1B2AE;    // its end writes its direction back: mov edi,[edi+28h]; mov eax,[edi+244h]
// The picture greys out while the local player is dead: the in-game step (0xEFE74B) fades FadeMan's channel 6
// ([0x13786B8]+0x130, 7 channels of 0x30 bytes from +0x10) to 1 whenever the player's dead flag (chr+0xC -> +0x1C
// -> +0x14 bit 0, the same the death event tests) is set, and the tone correction (0xEAE930) takes that much
// saturation away. While our death waits the test reads "alive" and the channel is cleared; the death that goes
// ahead fades to grey as usual.
constexpr uint32_t kDeathTintTest = 0x00EFE76B;   // mov al,[eax+14h]; and al,1 (je 0xEFE7E4 follows)
constexpr uint32_t kFadeManVar = 0x013786B8;

// The world around a teammate we follow: drawn as from their floor (rules::draw_from), and their character updated
// every frame. Far from the local player the game updates a character less often (its rate chr+0xF4, set by
// WorldChrMan's update at 0xE3F8D7 unless chr+0x1FD bit 0 fixes it), so a far teammate moved in jerks; the event
// command "Set Network Update Rate" (2004[34], 0xD6D780) fixes it at 0 (always), as here while we follow them.
constexpr uint32_t kChrRateFlags = 0x1FD;  // bit 0: the rate is fixed
constexpr uint32_t kChrRate = 0xF4;
// The world around a far teammate, as if we stood there (SpectateStreaming, 1.5.0):
//  * Their map: a teammate in a block our game has not loaded had no floor here, so nothing around them was drawn
//    (2026-11-03: "no floor under them" in the Undead Burg, seen from the Asylum). Their block is asked for on every
//    WorldRes update while we follow them (rules::view_map), as a floor under them connecting to it would; once it is
//    in use their character finds its floor there and the world is drawn from it (above).
//  * What is there to draw: the game streams map pieces, objects and characters in by the groups our own floor shows
//    (FieldArea+0x3C), and a map piece outside them is not in the scene at all, whatever is drawn from. Their floor
//    is added to that streaming while we follow them, as the cutscenes add theirs (rules::draw_from with `stream`):
//    without it large parts of the world around them were missing, in our own block too (2026-11-04).
//  * The characters around them: WorldChrMan's per-frame pass (0xE3F630) decides every character's update rate from
//    a camera frustum test and a rank by distance, both taken from the local player's character ([WorldChrMan+0x3C]:
//    its position, and its draw groups chr+0x274 that the frustum test is limited to, 0x456B70). The enemies around a
//    far teammate failed the draw group test (not drawn, or drawn at rate -2's LOD) and ranked behind everything near
//    us. While we follow a teammate the pass takes their character instead (0xE3F68A: mov ecx,[edi+3Ch]; mov eax,
//    [ecx+28h]), checked to be one of WorldChrMan's players every time.
//    Only while our death waits: the Death Knell's view leaves the pass to our standing character (the enemies around it
//    fell to every fifth frame and out of our game's bids, 2026-11-22) and fixes the rates of those around the teammate
//    instead (pin_view_rates).
constexpr uint32_t kChrPassOriginSite = 0x00E3F68A;
//  * The enemies there (2026-11-05: around a teammate in another map they were "not there at all"). A character is
//    updated, and its model placed (0xE6AA30 hands the model its display groups), only while its map entity is active
//    ([chr+0xC]+8 == 2; the pass gives any other rate -1). Every frame the streaming update (0xDE7C30) builds each
//    block's streaming mask (the floors' draw groups, 0xDE2AE0: the floors of the extra slots at FieldArea+0x44 and our
//    own, else what the back-read around us wants), writes it to that block's WorldBlockChr (WorldChrMan+0x20, 0x98
//    each, +0x1C), and asks for each character's entity (0xE3E870: [chr+0xC]+0xC = 2 when its display groups chr+0x264
//    meet its block's mask, else 0; the entity's state machine 0xE6AC50, run for every character from the field
//    update 0xE3EB40, follows the ask). The teammate's floor is in an extra slot while we follow them, so their block's
//    characters should be asked for: after the game's own asks (its call at 0xDE81F0) the same rule is applied once
//    more with their floor's draw groups (HitIns+0x20) to the characters of their floor's block, and the log counts
//    what that changed. And the pass gives a character that fails its draw group test the rate of the block we stand in
//    only (FieldArea+0x14, compared at 0xE3F966 with chr+0x5C: every 5th frame near the origin, every 30th farther,
//    else none): the teammate's block counts as ours there while the pass takes their character. While we follow a
//    teammate the log says, every few seconds, what the characters of their block are doing here.
//    The 2026-11-05 evening test's log: in New Londo seen from Darkroot the game asked for the enemies around them
//    itself (8 asked, none by our rule), and they stayed at entity state 1, 107 of 108 with no model; standing in New
//    Londo ourselves, 10 went active with their models. State 1 waits (0xE6AC50 case 1) for the character's resources
//    (vt+0x28 = 0xE67E30: its load machine [chr+0x18]+0x10 at 6) and for its floor's collision in the physics world
//    (0xE68DB0: [chr+0x29C]+0x50 == 6 for a character with a floor, unless chr+0x1FD bit 5). Which collisions are in
//    the physics world is decided per block, every frame, by 0xDD2EE0 (from 0xDD43A0, called by the streaming update
//    0xDD1C40 with FieldArea's streaming floor +0x3C and the block we stand in +0x14): a collision is needed (HitIns+0x7A)
//    when its groups meet the masks the back-read around us wants, it is our floor (fully), or, in the block we stand
//    in, always (its low collision). The teammate's block was none of these, so their enemies' floors were never
//    loaded and the enemies never became active. While we follow a teammate, that call for their block is given their
//    block as the one we stand in and their floor as the one fully loaded (the call at 0xDD43D7): their block's
//    collisions are in the physics world as they are for them, the enemies on them come in, and their floor is ready
//    for the Death Knell to warp onto.
constexpr uint32_t kCollisionCallSite = 0x00DD43D7;   // call 0xDD2EE0 (fastcall; stack: block entry, the floor, block)
constexpr uint32_t kCollisionDecide = 0x00DD2EE0;
// The hero light: the point light the game keeps around the local player (ChrLanternSlot, its light from the floor's
// lantern id, the part's +0xC, 0xDF9960) is attached in each update of the local player only (0xE79770: vt+0xA4 is "is
// the local player", then 0xE05760 with eax = chr+0x2B4, its attach slots, and two variant flags), and a slot nobody
// asks for in a frame goes (the ask, 0x476460 from 0xE05760, sets the slot's 0x8000 bit at +6). Another player's
// character never had one, so the teammate we follow stood in the dark far from us (2026-11-05). While we follow a
// teammate their character is given it every frame, as the game gives ours (the plain light: both variants off); it
// goes by itself when the view ends.
constexpr uint32_t kAttachLantern = 0x00E05760;  // eax = chr+0x2B4, stdcall(variant 8, variant 0x10) ret 8
constexpr uint32_t kChrAttach = 0x2B4;
constexpr uint32_t kActivationCallSite = 0x00DE81F0;  // call 0xE3E870: stdcall(WorldChrMan) -> al, every entity ready
constexpr uint32_t kActivation = 0x00E3E870;
constexpr uint32_t kBlockTestSite = 0x00E3F966;       // mov ecx,[esp+0xA0] ; cmp [esi+0x5C],ecx (then jne 0xE3FC48)
constexpr uint32_t kNoBlock = 0x7FFFFFFF;             // no character's block (chr+0x5C)

constexpr double kViewDelay = 3.0;      // the death animation plays before the camera moves on
constexpr double kFightOffFor = 1.5;    // the fight counts as over once it has been over this long
constexpr double kHoldLimit = 600.0;
constexpr uint16_t kPadLeft = 0x0004, kPadRight = 0x0008;  // XINPUT_GAMEPAD_DPAD_LEFT / RIGHT

// ---------------------------------------------------------------- state
bool g_installed = false;
bool g_view = false;          // the camera patches are in
uint8_t g_no_tint = 0;        // the picture keeps its colour (our death waits)
uint32_t g_dispatch = kLuaDispatch;
bool g_hold = false;          // our death event is held
bool g_passed = false;        // this death went ahead; it is not held again until we live
double g_hold_since = 0;
double g_fight_off_since = 0;
bool g_rested = false;
std::vector<Teammate> g_team;
std::vector<Teammate> g_targets;  // we invade: the co-op players (the Death Knell's view)
// The view.
uint32_t g_target = 0;        // the character the camera is to follow (checked again on every camera update)
uint64_t g_target_id = 0;
double g_view_at = 0;
bool g_told_waiting = false;
uint32_t g_followed = 0;      // what the camera follows this frame instead of us (0 = us)
uint32_t g_rate_chr = 0;      // the teammate whose update rate we fixed (0 none)
bool g_rate_was_fixed = false;
uint32_t g_drawn_for = 0;     // the teammate the view's last "drawn from" line was about
const char* g_drawn_why = "";
bool g_drawn_streamed = false;  // and whether that floor added to what is streamed
uint32_t g_knell_chr = 0;     // the Death Knell's view: the teammate it shows (knell.cpp), 0 none
// The Death Knell's view on a summon sign (knell_point): the camera's target (kCamTargetSite, its w the character's
// own), the sign's map kept loaded and the world drawn from the floor under it, as for a far teammate.
alignas(16) float g_cam_point[4] = {};
volatile LONG g_cam_point_on = 0;
bool g_cam_target_patched = false;
bool g_point_on = false;
float g_point_pos[3] = {};
int g_point_map = -1;
int g_point_floor_map = -1, g_point_floor_index = -1;
uint32_t g_point_cast_hit = 0;  // the floor found under it by a cast (when its owner's game named none)
double g_point_cast_at = 0;
std::string g_point_why = "-";  // the last "drawn from" reason logged for the sign
bool g_streaming = true;      // SpectateStreaming
bool g_origin_patched = false;
volatile uint32_t g_pass_origin = 0;  // the character WorldChrMan's pass takes instead of ours (0: ours)
// The followed teammate whose block's characters the view asks for, and whose block counts as ours in the pass's rate
// test and the collision decision (0: none). The same as g_pass_origin while our death waits; the Death Knell's view
// has it with no pass origin (view_extras).
volatile uint32_t g_view_chr = 0;
// The pass's visibility test is a draw group overlap with that character (0x456B70 copies its chr+0x274, 0x42DB10 /
// 0x42DAA0 test ours against it), not the camera: far from the teammate our own character failed it, and the pass gave
// it rate 5 (its LOD path, vt+0xA0), so it was updated every fifth frame. The camera, which turns by our character's
// input, then barely turned, and the Death Knell's prompt missed the button (2026-11-04: "only worked in the vicinity
// of the player"). Our own rate is fixed at every frame while the pass takes the teammate (as the teammate's is).
uint32_t g_own_fixed_chr = 0;   // our character whose rate we fixed (0 none)
bool g_own_was_fixed = false;
int g_view_map = -1;          // the followed teammate's map kept loaded for the view (-1 none)
// Their floor, found by a cast (rules::find_floor) where their character never touches the collision: in a map loaded
// for the view, their character had no floor at all (2026-11-04). The character given one, to take it back from when
// the view lets that map go.
uint32_t g_cast_chr = 0;
double g_cast_at = 0;
const char* g_cast_why = "";
const char* g_give_why = "";  // why the reported floor was last not given (logged once per change)
// The reported floor we last gave and when: when their character's own physics takes another floor back within
// kTakenBackWithin, it touches that collision here (a seam between two maps, both loaded), and the view leaves its floor
// to the physics for kSeamHold unless it has none at all. Both games' floors were right there, and the view and the
// physics took turns every frame for 0.1 s (2026-11-04 22:04:15, New Londo and Darkroot).
uint32_t g_gave_chr = 0;
uint32_t g_gave_hit = 0;
double g_gave_at = 0;
double g_seam_until = 0;
uint32_t g_seam_chr = 0;     // the character the seam hold is for (it holds no other, and ends with the follow)
uint32_t g_gave_logged = 0;  // the floor the last "given" line was about
constexpr double kTakenBackWithin = 0.5;
constexpr double kSeamHold = 2.0;
constexpr double kCastEvery = 0.2;

double now() { return GetTickCount64() / 1000.0; }

int hp(uint32_t chr) {
    uint32_t v = 0;
    return read32(chr + 0x2D4, &v) ? static_cast<int>(v) : 0;
}

std::string narrow(const std::wstring& w) {
    char out[128];
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, out, sizeof(out), nullptr, nullptr);
    return n > 0 ? std::string(out) : std::string();
}

// A boss fight is on: ours (our boss gauge), or a living teammate's far from us. A death of ours during a teammate's
// fight would reload our world in the middle of it, and the session host's world decides every enemy's HP: its
// fresh, unscaled boss went to the fighter's screen at half its health (2026-10-18).
bool fight_on() {
    const auto& st = rules::state();
    return world::boss_fight() || st.teammate_boss_fight || st.invader_present;
}

int living_teammates() {
    int n = 0;
    for (const Teammate& t : g_team) n += t.alive ? 1 : 0;
    return n;
}

bool g_trip_release = false;  // the host's trip home came while we were down (trip_release): no hold until we live

// Why a death in a session goes ahead (2026-11-25: a co-op player died while an invader was in his world with his host
// standing, and came back at a bonfire instead of watching; his game decided it, and its log is the place to see why).
void tell_not_held() {
    const auto& st = rules::state();
    if (!st.active) return;
    std::string why;
    auto add = [&why](const char* w) { why += (why.empty() ? "" : ", ") + std::string(w); };
    if (st.leaving) add("leaving the session");
    if (g_trip_release) add("the host's trip home came while we were down");
    if (!world::local_dead()) add("our character is not dead to the game");
    if (living_teammates() == 0) add("no teammate standing as far as we know");
    if (st.invader && !st.team_invasion) add("we invade alone");
    if (!st.invader && !fight_on()) add("no fight: no boss and no invader in the world as the host says");
    if (why.empty()) why = "?";
    int known = static_cast<int>(g_team.size());
    LOG_INFO("[coop] Our death is not held (%s): teammates %d known, %d standing; invader in the world %s, boss fight "
             "%s / a teammate's %s", why.c_str(), known, living_teammates(), st.invader_present ? "yes" : "no",
             world::boss_fight() ? "yes" : "no", st.teammate_boss_fight ? "yes" : "no");
}

bool hold_wanted() {
    const auto& st = rules::state();
    if (!st.active || st.leaving || g_trip_release || !world::local_dead() || living_teammates() == 0) return false;
    // We invade: our teammates are the other invaders, and the invasion is the fight (session's team_invasion).
    return st.invader ? st.team_invasion : fight_on();
}

// ---------------------------------------------------------------- the camera
// Still one of WorldChrMan's player characters (a player who left, or a load, frees it).
bool player_character(uint32_t chr) {
    uint32_t wcm = 0, n = 0, arr = 0;
    if (!chr || !read32(kWorldChrManVar, &wcm) || !wcm || !read32(wcm + 0x24, &n) || !read32(wcm + 0x28, &arr) ||
        !arr) {
        return false;
    }
    for (uint32_t i = 1; i < n && i < 8; ++i) {
        uint32_t c = 0;
        if (read32(arr + i * 0x20, &c) && c == chr) return true;
    }
    return false;
}

// The character ChrCam follows this frame: the game's debug choice as before, else our target, else 0 (the game
// then takes the local player).
uint32_t __cdecl camera_chr() {
    g_followed = 0;
    uint32_t dbg = 0, v = 0;
    if (read32(kDebugChrVar, &dbg) && dbg && read32(dbg + 0xEC, &v) && v) return v;
    const uint32_t want = g_hold ? g_target : g_knell_chr;
    if (!want || !player_character(want)) return 0;
    g_followed = want;
    return want;
}

// Diagnostics (2026-11-18, invader depth of field): which floor gives the frame's draw parameters, logged when it
// changes. 0xEAF340 reads the floor's MSB part (HitIns+8: the map at +8, the part's index at +0xC, the area at +0xE)
// and its ids at part+0x58 +7..+0xB (lens flare, shadow, depth of field, tone map, tone correction), each made
// area << 8 | id. With no floor (chr+0x29C = 0) it keeps the last ones. chr+0x2A8 set = the floor is held (an event's
// SetFloor, 0xD61A00); a new floor whose +0x46 is clear is not taken (SetFloor 0xE6E580).
uint32_t g_draw_step = 0;  // the in-game step's object (ebx at kDrawChrSite): +0x38 the draw parameters' blends

void note_draw_floor(uint32_t chr) {
    static int s_lines = 0;
    static uint32_t s_key[5] = {~0u, ~0u, ~0u, ~0u, ~0u};
    if (s_lines >= 300) return;
    uint32_t wcm = 0, own = 0;
    if (!chr && read32(kWorldChrManVar, &wcm) && wcm) read32(wcm + 0x3C, &own);
    const uint32_t who = chr ? chr : own;
    uint32_t floor = 0, map = 0, part = 0, data = 0, count = 0, table = 0, idx32 = 0;
    uint8_t held = 0, active = 0, area = 0xFF, ids[5] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    if (who) {
        read32(who + 0x29C, &floor);
        read8(who + 0x2A8, &held);
    }
    if (floor && read8(floor + 0x46, &active) && read8(floor + 0xE, &area) && read32(floor + 8, &map) && map &&
        read32(floor + 0xC, &idx32) && read32(map + 0x180, &count) && read32(map + 0x188, &table)) {
        const int idx = static_cast<int16_t>(idx32 & 0xFFFF);
        if (idx >= 0 && static_cast<uint32_t>(idx) < count && read32(table + idx * 4, &part) && part &&
            read32(part + 0x58, &data) && data) {
            for (int i = 0; i < 5; ++i) read8(data + 7 + i, &ids[i]);
        }
    }
    // The depth of field's blend (0x10002F0): +0 the row it comes from, +2 the row it goes to (area << 8 | row).
    uint32_t blends = 0, dof_blend = 0xFFFFFFFFu;
    if (g_draw_step && read32(g_draw_step + 0x38, &blends) && blends) read32(blends + 0x150, &dof_blend);
    const uint32_t key[5] = {who, floor, static_cast<uint32_t>(held) << 8 | area,
                             static_cast<uint32_t>(ids[2]) | static_cast<uint32_t>(ids[3]) << 8 |
                                 static_cast<uint32_t>(ids[4]) << 16 | static_cast<uint32_t>(ids[0]) << 24,
                             dof_blend >> 16};
    if (std::memcmp(key, s_key, sizeof(key)) == 0) return;
    std::memcpy(s_key, key, sizeof(key));
    ++s_lines;
    LOG_INFO("[coop] Draw parameters from %s %08X's floor %08X%s: area %d, depth of field row %d (lens flare %d, "
             "shadow %d, tone map %d, tone correction %d), floor held %d, floor active %d; the depth of field "
             "blends from %d to %d%s",
             chr ? (chr == own ? "our character" : "the followed character") : "our character", who, floor,
             floor ? "" : " (none: the last floor's parameters stay)", area == 0xFF ? -1 : area,
             static_cast<int8_t>(ids[2]), static_cast<int8_t>(ids[0]), static_cast<int8_t>(ids[1]),
             static_cast<int8_t>(ids[3]), static_cast<int8_t>(ids[4]), held, active,
             static_cast<int16_t>(dof_blend & 0xFFFF), static_cast<int16_t>(dof_blend >> 16), s_lines == 300 ? " (more changes are not logged)" : "");
}

// The character whose floor gives the frame's draw parameters (kDrawChrSite): the game's debug choice as before, else
// the teammate the camera follows while they have a floor, else 0 (the game then takes the local player, as it did).
uint32_t __cdecl draw_chr(uint32_t debug_chr) {
    if (debug_chr) return debug_chr;
    const uint32_t want = g_hold ? g_target : g_knell_chr;
    uint32_t hit = 0;
    uint8_t area = 0;
    const bool floor = want && player_character(want) && read32(want + 0x29C, &hit) && hit && read8(hit + 0xE, &area);
    const uint32_t chr = floor ? want : 0;
    // The log notes a change (this runs twice a frame).
    static uint32_t s_chr = 0;
    static int s_area = -1;
    if (chr != s_chr || (chr && area != s_area)) {
        if (chr) {
            LOG_INFO("[coop] Spectating: the colour grading and lighting are the followed teammate's (area %d, from "
                     "their floor)", area);
        } else if (s_chr) {
            LOG_INFO("[coop] Spectating: the colour grading and lighting are ours again");
        }
        s_chr = chr;
        s_area = chr ? area : -1;
    }
    note_draw_floor(debug_chr ? debug_chr : chr);
    return chr;
}

// mov eax,[esi+0xEC]
__declspec(naked) void hk_draw_chr() {
    __asm {
        mov g_draw_step, ebx
        push ecx
        push edx
        push dword ptr [esi + 0xEC]
        call draw_chr
        add esp, 4
        pop edx
        pop ecx
        ret
    }
}

// mov esi,[esi+0xEC]
__declspec(naked) void hk_draw_chr2() {
    __asm {
        push eax
        push ecx
        push edx
        push dword ptr [esi + 0xEC]
        call draw_chr
        add esp, 4
        mov esi, eax
        pop edx
        pop ecx
        pop eax
        ret
    }
}

__declspec(naked) void hk_cam_chr() {
    __asm {
        push eax
        push edx
        call camera_chr
        mov ecx, eax
        pop edx
        pop eax
        ret
    }
}

// Lock-on while we follow a teammate. LockTgtMan's update (0xDBACD0, every frame) looks for targets around one
// character, chosen as the camera's is (kLockOriginSite): the debug "player" or else the local player. That
// character's position, height (+0x204), facing (ChrCtrl+0x68..+0x88) and team give the range, the cone and who is
// hostile, and it is left out of its own candidates. The target found goes to LockTgtMan's entry and to the camera
// (LockTgtMan+0x1024, 0x482B20), not to the character searched from, so a spectator's lock-on reached only the
// enemies around their own body, wherever the camera was (2026-10-18, Taurus Demon: it worked once the host neared
// the guest's corpse). While our death waits and the camera follows a teammate, the search starts from them, as their
// own game's does. What the update then writes on that character (kLockResultSite, every path: its lock flag through
// 0xE67B30 and the target point chr+0x130/+0x138) goes to the game's own choice, our character, as before.
constexpr uint32_t kLockOriginSite = 0x00DBAE35;  // mov edx,[0x137D648]; mov eax,[edx+0xEC]; cmp eax,edi (edi = 0)
constexpr uint32_t kLockResultSite = 0x00DBC846;  // cmp byte ptr [ebx+0x1020],0
uint32_t g_lock_own = 0;   // the game's own choice this frame (the debug "player", else our character)
uint32_t g_lock_from = 0;  // the teammate the search starts from instead, 0 none
bool g_lock_patched = false;

// The character the lock-on searches from, 0 for the game's own choice (the jnz after the patch then takes the local
// player, as before).
uint32_t __cdecl lock_origin() {
    uint32_t dbg = 0, v = 0, wcm = 0, own = 0, from = 0;
    if (read32(kDebugChrVar, &dbg) && dbg && read32(dbg + 0xEC, &v) && v) {
        own = v;
    } else {
        if (read32(kWorldChrManVar, &wcm) && wcm) read32(wcm + 0x3C, &own);
        uint32_t ctrl = 0, phys = 0;
        const uint32_t want = g_hold ? g_target : 0;
        if (own && want && want != own && player_character(want) && read32(want + 0x28, &ctrl) && ctrl &&
            read32(ctrl + 0x1C, &phys) && phys) {
            from = want;
        }
    }
    g_lock_own = own;
    if (from != g_lock_from) {
        if (from) {
            LOG_INFO("[coop] Spectating: lock-on looks for targets around the followed teammate %08X", from);
        } else {
            LOG_INFO("[coop] Spectating: lock-on looks for targets around our own character again");
        }
        g_lock_from = from;
    }
    return from ? from : v;
}

// kLockOriginSite (14 bytes): eax = the character, edx as the game's code left it, and the flags of its cmp eax,edi.
__declspec(naked) void hk_lock_origin() {
    __asm {
        push ecx
        call lock_origin
        pop ecx
        mov edx, 0x0137D648
        mov edx, [edx]
        test eax, eax
        ret
    }
}

// kLockResultSite (7 bytes): the result goes to the game's own choice; then the compare the patch took (ret keeps
// its flags).
__declspec(naked) void hk_lock_result() {
    __asm {
        cmp g_lock_from, 0
        je lock_keep
        push eax
        mov eax, g_lock_own
        mov dword ptr [esp + 0x38], eax  // the game's [esp+0x30], past our return address and eax
        pop eax
    lock_keep:
        cmp byte ptr [ebx + 0x1020], 0
        ret
    }
}

// The flags of the cmp before the patch reach the setne, which runs first. edi = the character followed.
__declspec(naked) void hk_cam_dead() {
    __asm {
        setne byte ptr [esp + 0x73]  // the game's [esp+0x6F], past our return address
        mov al, byte ptr [esi + 0x40]
        cmp edi, g_followed
        jne done
        xor al, al
    done:
        ret
    }
}

// The follow camera's target (kCamTargetSite): the summon sign's point for our own character while the Death Knell's
// view shows one, else the character's position as before. Returns with xmm0 = the target's z and w, as the game's code
// left it; only eax is used besides (the game sets it again right after).
__declspec(naked) void hk_cam_target() {
    __asm {
        cmp g_cam_point_on, 0
        je cam_own
        push ecx
        mov ecx, 0x0137D644          // WorldChrMan
        mov ecx, [ecx]
        test ecx, ecx
        jz cam_own_pop
        cmp edi, [ecx + 0x3C]        // our own character
        jne cam_own_pop
        pop ecx
        mov eax, [eax + 0x1C]        // the character's own w
        mov dword ptr g_cam_point[12], eax
        lea eax, g_cam_point
        movq xmm0, qword ptr [eax]
        movq qword ptr [esp + 0x24], xmm0   // the game's [esp+20h], past our return address
        movq xmm0, qword ptr [eax + 8]
        ret
    cam_own_pop:
        pop ecx
    cam_own:
        movq xmm0, qword ptr [eax + 0x10]
        movq qword ptr [esp + 0x24], xmm0
        movq xmm0, qword ptr [eax + 0x18]
        ret
    }
}

// The character's transform for the camera's matrix (kCamFrameCall): the game's, with the summon sign's point for its
// translation while the view shows a sign and the character is our own. eax = the character, ecx = out; returns out.
__declspec(naked) void hk_cam_frame() {
    __asm {
        push eax
        mov edx, kChrTransform
        call edx
        pop edx                      // the character
        cmp g_cam_point_on, 0
        je frame_done
        push ecx
        mov ecx, 0x0137D644          // WorldChrMan
        mov ecx, [ecx]
        test ecx, ecx
        jz frame_pop
        cmp edx, [ecx + 0x3C]        // our own character
        jne frame_pop
        mov ecx, dword ptr g_cam_point[0]
        mov [eax + 0x0C], ecx
        mov ecx, dword ptr g_cam_point[4]
        mov [eax + 0x1C], ecx
        mov ecx, dword ptr g_cam_point[8]
        mov [eax + 0x2C], ecx
    frame_pop:
        pop ecx
    frame_done:
        ret
    }
}

// The local player's character, else the one the camera follows.
__declspec(naked) void hk_cam_input_follow() {
    __asm {
        mov eax, dword ptr [ebp + 0x10]
        cmp eax, g_followed
        jne keep
        mov eax, 0x0137D644
        mov eax, [eax]
        mov eax, [eax + 0x3C]
        test eax, eax
        jnz keep
        mov eax, dword ptr [ebp + 0x10]
    keep:
        mov eax, [eax + 0x28]
        cmp dword ptr [eax + 0x244], 0
        ret
    }
}

__declspec(naked) void hk_cam_input_aim() {
    __asm {
        mov eax, edi
        cmp eax, g_followed
        jne keep
        mov eax, 0x0137D644
        mov eax, [eax]
        mov eax, [eax + 0x3C]
        test eax, eax
        jnz keep
        mov eax, edi
    keep:
        mov eax, [eax + 0x28]
        mov ecx, [eax + 0x244]
        test ecx, ecx
        ret
    }
}

__declspec(naked) void hk_cam_input_back() {
    __asm {
        cmp edi, g_followed
        jne keep
        push eax
        mov eax, 0x0137D644
        mov eax, [eax]
        mov eax, [eax + 0x3C]
        test eax, eax
        jz none
        mov edi, eax
    none:
        pop eax
    keep:
        mov edi, [edi + 0x28]
        mov eax, [edi + 0x244]
        ret
    }
}

// The je after the patch takes ZF: set = alive (no grey).
__declspec(naked) void hk_death_tint() {
    __asm {
        mov al, byte ptr [eax + 0x14]
        and al, 1
        jz done
        cmp g_no_tint, 0
        je dead
        xor al, al
        ret
    dead:
        test al, al
    done:
        ret
    }
}

// Channel 6 back to nothing, as the map load does (0xEFC77B).
void clear_death_tint() {
    uint32_t fm = 0;
    if (!read32(kFadeManVar, &fm) || !fm) return;
    __try {
        std::memset(ptr<uint8_t>(fm + 0x130), 0, 0x24);  // value, its pair, target, its pair, time
        *ptr<uint8_t>(fm + 0x154) = 0;
        *ptr<uint8_t>(fm + 0x155) = 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

uint32_t __stdcall pass_origin(uint32_t wcm) {
    uint32_t local = 0;
    read32(wcm + 0x3C, &local);
    const uint32_t chr = g_pass_origin;
    uint32_t ctrl = 0, phys = 0;
    if (!chr || chr == local || !player_character(chr) || !read32(chr + 0x28, &ctrl) || !ctrl ||
        !read32(ctrl + 0x1C, &phys) || !phys) {
        return local;
    }
    return chr;
}

__declspec(naked) void hk_chr_pass_origin() {
    __asm {
        push edx
        push eax
        push edi            // WorldChrMan
        call pass_origin    // stdcall
        mov ecx, eax
        pop eax
        pop edx
        mov eax, dword ptr [ecx + 0x28]
        ret
    }
}

// ---------------------------------------------------------------- the enemies around a far teammate
volatile uint32_t g_view_block = kNoBlock;  // their floor's block while the pass takes their character
bool g_block_test = false;                  // the pass's block test is patched (kBlockTestSite)
// The collision decision for the followed teammate's block (kCollisionCallSite).
bool g_collision_patched = false;
volatile uint32_t g_collision_block = kNoBlock;  // their floor's block (kNoBlock: none)
volatile uint32_t g_collision_floor = 0;         // their floor
uint32_t g_collision_decide = kCollisionDecide;

// At 0xDD43D7, the call deciding one block's collisions: [esp+4] the block's entry, [esp+8] the floor loaded fully,
// [esp+0xC] the block we stand in. For the followed teammate's block (not ours), theirs.
__declspec(naked) void hk_collision_block() {
    __asm {
        push eax
        mov eax, dword ptr [esp + 8]      // the block's entry
        mov eax, dword ptr [eax + 4]
        mov eax, dword ptr [eax + 0x10]   // its block
        cmp eax, g_collision_block
        jne go
        cmp eax, dword ptr [esp + 0x10]   // ours already
        je go
        mov dword ptr [esp + 0x10], eax   // their block counts as the one we stand in
        mov eax, g_collision_floor
        test eax, eax
        jz go
        mov dword ptr [esp + 0xC], eax    // and their floor is the one loaded fully
    go:
        pop eax
        jmp dword ptr [g_collision_decide]
    }
}

// The world around our own standing character while the Death Knell's view streams a teammate's (user 2026-11-22: the
// Undead Burg's firebomb throwers on the roofs stopped throwing at the knelling player). The streaming update (0xDE7C30)
// first has the collisions around us say which groups of each block to keep (0xDD42C0 per collision block: the "back
// read"), then adds our floor's (FieldArea+0x3C) and the extra floors' (+0x44..+0x60) groups, but while any extra floor
// is set it starts the masks over from the default first (0xDE802C: test edi,edi; jle; the copy of 0x1378AD4), so what
// the back read kept goes. On a floor that streams nothing itself (+0x78 bit 2 clear) that was everything around us: the
// characters of those rooms were no longer asked for (in the Deck's log 24 of the block's active characters fell to 9
// within 4 s, in two of four views), our game stopped bidding for them, and the far player's game, whose events had
// left their AI off, moved them. While the Death Knell's view is open the start-over is skipped (the extra floors are
// added to what the back read kept); our death's view keeps the game's way (the body's surroundings do not matter then,
// and the cutscenes, which use the same slots, are untouched).
constexpr uint32_t kStreamResetSite = 0x00DE802C;
constexpr uint32_t kStreamResetGo = 0x00DE8038;    // after the movq: the start-over goes on
constexpr uint32_t kStreamResetSkip = 0x00DE8065;  // the extra floors' loop
volatile LONG g_keep_backread = 0;                 // the Death Knell's view is open (set every frame by the view)
bool g_reset_patched = false;
uint32_t g_reset_go = kStreamResetGo;
uint32_t g_reset_skip = kStreamResetSkip;

__declspec(naked) void hk_stream_reset() {
    __asm {
        cmp g_keep_backread, 0
        jne skip
        test edi, edi
        jle skip
        movq xmm0, qword ptr ds:[0x01378AD4]
        jmp dword ptr [g_reset_go]
    skip:
        jmp dword ptr [g_reset_skip]
    }
}

// The hero light on the character we follow, for this frame.
void give_lantern(uint32_t chr) {
    const uint32_t attach = chr + kChrAttach;
    __try {
        __asm {
            push 0
            push 0
            mov eax, attach
            mov ecx, kAttachLantern
            call ecx
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}
int g_asked_more = 0;                       // characters of their block our rule asked for this frame (the game had not)

// WorldChrMan's character sets: {set, block, WorldBlockChr} at +0xE4, the count at +0xE0; a set is {count, entries of
// 0x20 with the character first}.
constexpr uint32_t kWcmSets = 0xE4;
constexpr uint32_t kWcmSetCount = 0xE0;

// The characters of `block` (their set), 0 when the block has none here.
uint32_t block_set(uint32_t wcm, uint32_t block) {
    uint32_t n = 0;
    if (!wcm || !read32(wcm + kWcmSetCount, &n) || n > 64) return 0;
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t set = 0, b = 0;
        if (read32(wcm + kWcmSets + i * 12, &set) && read32(wcm + kWcmSets + i * 12 + 4, &b) && b == block) return set;
    }
    return 0;
}

bool overlaps(uint32_t a, uint32_t b) {
    for (uint32_t k = 0; k < 16; k += 4) {
        uint32_t x = 0, y = 0;
        if (read32(a + k, &x) && read32(b + k, &y) && (x & y)) return true;
    }
    return false;
}

// After the game's own asks: the characters of the followed teammate's block whose display groups meet their floor's
// draw groups are asked for, as the game asks for them when their floor is ours (0xE3E870: not one it asks for
// whatever the masks, chr+0x15 / chr+0x54 / its vt+0xA0 and +0xA4, nor one it never asks for, chr+0x14).
void ask_view_block(uint32_t wcm) {
    g_asked_more = 0;
    const uint32_t chr = g_view_chr;
    uint32_t hit = 0, count = 0, arr = 0;
    uint8_t b = 0xFF;
    if (!chr || !read32(chr + 0x29C, &hit) || !hit || !read8(hit + 0xF, &b) || b >= 64) return;
    const uint32_t set = block_set(wcm, b);
    if (!set || !read32(set, &count) || !read32(set + 4, &arr) || !arr || count > 4096) return;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t c = 0, ent = 0, ask = 0, attached = 0;
        uint8_t never = 1, always = 1;
        if (!read32(arr + i * 0x20, &c) || !c || !read8(c + 0x14, &never) || !read8(c + 0x15, &always) ||
            !read32(c + 0x54, &attached) || !read32(c + 0xC, &ent) || !ent || !read32(ent + 0xC, &ask)) {
            continue;
        }
        if (never || always || !attached || ask == 2 || !overlaps(c + 0x264, hit + 0x20)) continue;
        *ptr<uint32_t>(ent + 0xC) = 2;
        ++g_asked_more;
    }
}

using ActivationFn = uint8_t(__stdcall*)(uint32_t);

uint8_t __stdcall hk_activation(uint32_t wcm) {
    const uint8_t ready = reinterpret_cast<ActivationFn>(kActivation)(wcm);
    __try {
        ask_view_block(wcm);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_asked_more = 0;
    }
    __try {
        visible::keep_players_asked();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    __try {
        farenemies::ask(wcm);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return ready;
}

// mov ecx,[esp+0xA0] ; cmp [esi+0x5C],ecx: the block the pass counts as ours, or the followed teammate's. The jne after
// it takes ZF.
__declspec(naked) void hk_block_test() {
    __asm {
        mov ecx, dword ptr [esp + 0xA4]  // the game's [esp+0xA0], past our return address
        push eax
        mov eax, dword ptr [esi + 0x5C]
        cmp eax, ecx
        je done
        cmp eax, g_view_block
    done:
        pop eax
        ret
    }
}

// What the characters of the followed teammate's block are doing here, every few seconds while we follow them (the
// log's answer to "the enemies around them are not there").
void view_block_report() {
    static double last = 0;
    static int lines = 0;
    const uint32_t chr = g_view_chr;
    if (!chr || lines >= 40 || now() - last < 4.0) return;
    last = now();
    uint32_t wcm = 0, hit = 0, fa = 0, ours = 0xFFFFFFFF, count = 0, arr = 0;
    uint8_t b = 0xFF, flags = 0;
    if (!read32(kWorldChrManVar, &wcm) || !wcm || !read32(chr + 0x29C, &hit) || !hit || !read8(hit + 0xF, &b)) return;
    read8(hit + 0x78, &flags);
    if (read32(0x01378520, &fa) && fa) read32(fa + 0x14, &ours);
    const uint32_t set = block_set(wcm, b);
    ++lines;
    if (!set || !read32(set, &count) || !read32(set + 4, &arr) || !arr) {
        LOG_INFO("[coop] Spectating: the followed teammate's block %u has no characters here (our block %d)", b,
                 static_cast<int>(ours));
        return;
    }
    game::Vec3 them{};
    game::chr_position(chr, &them);
    int alive = 0, active = 0, asked = 0, updated = 0, none = 0, seen = 0, model = 0, meet = 0, close = 0;
    float best = 1e9f;
    uint32_t best_chr = 0;
    for (uint32_t i = 0; i < count && i < 4096; ++i) {
        uint32_t c = 0, ent = 0, state = 0, ask = 0, hp = 0, mdl = 0;
        int32_t rate = 0;
        uint8_t f1fd = 0;
        if (!read32(arr + i * 0x20, &c) || !c || !read32(c + 0xC, &ent) || !ent) continue;
        read32(ent + 8, &state);
        read32(ent + 0xC, &ask);
        read32(c + 0x2D4, &hp);
        read32(c + 0x24, &mdl);
        read32(c + 0xF4, reinterpret_cast<uint32_t*>(&rate));
        read8(c + 0x1FD, &f1fd);
        alive += static_cast<int>(hp) > 0;
        active += state == 2;
        asked += ask == 2;
        updated += rate >= 0;
        none += rate == -1;
        seen += (f1fd & 8) != 0;
        model += mdl != 0;
        meet += overlaps(c + 0x264, hit + 0x20);
        game::Vec3 at{};
        if (static_cast<int>(hp) > 0 && game::chr_position(c, &at)) {
            const float dx = at.x - them.x, dy = at.y - them.y, dz = at.z - them.z;
            const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
            close += d < 40.0f;
            if (d < best) {
                best = d;
                best_chr = c;
            }
        }
    }
    char nearest[220] = "none alive";
    if (best_chr) {
        uint32_t ent = 0, state = 0, ask = 0, loader = 0, loaded = 0xFFFFFFFF, floor = 0;
        uint8_t physics = 0xFF;
        int32_t rate = 0;
        read32(best_chr + 0xC, &ent);
        if (ent) {
            read32(ent + 8, &state);
            read32(ent + 0xC, &ask);
        }
        read32(best_chr + 0xF4, reinterpret_cast<uint32_t*>(&rate));
        if (read32(best_chr + 0x18, &loader) && loader) read32(loader + 0x10, &loaded);
        if (read32(best_chr + 0x29C, &floor) && floor) read8(floor + 0x50, &physics);
        std::snprintf(nearest, sizeof(nearest),
                      "%.0f m from them: entity %u (asked %u), rate %d, groups %s their floor's, resources %d (6 ready), "
                      "its floor %s",
                      best, state, ask, rate, overlaps(best_chr + 0x264, hit + 0x20) ? "meet" : "miss",
                      static_cast<int>(loaded),
                      !floor ? "none" : physics == 6 ? "in the physics world" : "not in the physics world");
    }
    LOG_INFO("[coop] Spectating: the followed teammate's block %u here (our block %d; their floor streams: %s): %u "
             "characters, %d alive, %d within 40 m; entity active %d, asked for %d (%d by the view's rule this frame), "
             "groups meeting their floor's %d; updated %d, never %d, seen %d, with a model %d; nearest: %s",
             b, static_cast<int>(ours), (flags & 4) ? "yes" : "no", count, alive, close, active, asked, g_asked_more,
             meet, updated, none, seen, model, nearest);
}

// Puts back the update rate of the teammate we stop following (if they are still here) and fixes the new one's.
void fix_rate(uint32_t chr) {
    if (chr == g_rate_chr) return;
    if (g_rate_chr && !g_rate_was_fixed && player_character(g_rate_chr)) {
        uint8_t flags = 0;
        if (read8(g_rate_chr + kChrRateFlags, &flags)) *ptr<uint8_t>(g_rate_chr + kChrRateFlags) = flags & ~1;
    }
    g_rate_chr = 0;
    uint8_t flags = 0;
    if (!chr || !read8(chr + kChrRateFlags, &flags)) return;
    g_rate_was_fixed = (flags & 1) != 0;
    *ptr<uint8_t>(chr + kChrRateFlags) = flags | 1;
    *ptr<int32_t>(chr + kChrRate) = 0;
    g_rate_chr = chr;
}

// Our own character's update rate fixed at every frame while `on` (put back after, as it was).
void fix_own_rate(bool on) {
    const uint32_t me = game::player();
    if (g_own_fixed_chr && (!on || g_own_fixed_chr != me)) {
        if (g_own_fixed_chr == me && !g_own_was_fixed) {
            uint8_t flags = 0;
            if (read8(me + kChrRateFlags, &flags)) *ptr<uint8_t>(me + kChrRateFlags) = flags & ~1;
        }
        g_own_fixed_chr = 0;
    }
    if (!on || !me) return;
    uint8_t flags = 0;
    if (!read8(me + kChrRateFlags, &flags)) return;
    if (g_own_fixed_chr != me) {
        g_own_was_fixed = (flags & 1) != 0;
        g_own_fixed_chr = me;
    }
    *ptr<uint8_t>(me + kChrRateFlags) = flags | 1;  // every frame: the game clears it at times (a death)
    *ptr<int32_t>(me + kChrRate) = 0;
}

// The characters around the teammate the Death Knell's view shows, updated every frame while it shows them. The pass
// keeps our own character then (view_extras), so it ranks them by their distance from us and tests them against our
// draw groups: far from us the game updated them every fifth or thirtieth frame, and they moved in jerks in the view.
// Taken are the characters of the teammate's block that the pass took while it had their character (their display
// groups meet the draw groups the teammate's floor gave them, chr+0x274: what standing there shows), and any within
// kPinReach of them (the user, 2026-11-22: the view must keep showing the enemies around the teammate).
// Their rate is fixed (chr+0x1FD bit 0, as Set Network Update Rate does) and put back after, unless it was fixed before
// (an event's). The regular enemies (team 6) of our own block are EnemiesNearOtherPlayers' while it is on (farenemies.cpp
// fixes them the same way, every frame; a rate fixed here first would read to it as an event's and stay fixed); players
// are fix_rate's and the game's.
struct Pinned {
    uint32_t chr;
    bool was_fixed;
};
std::vector<Pinned> g_pinned;
constexpr float kPinReach = 40.0f;
constexpr uint32_t kRegularEnemyTeam = 6;  // chr+0x74 (farenemies.cpp's kTeamEnemy)
constexpr size_t kPinMax = 160;

// A character whose rate the Death Knell's view fixed (around the teammate it shows): updated here for the view only.
bool pinned_for_view(uint32_t chr) {
    return std::any_of(g_pinned.begin(), g_pinned.end(), [chr](const Pinned& q) { return q.chr == chr && !q.was_fixed; });
}

// Whether `chr` is still one of WorldChrMan's characters (one of its blocks' sets): a character of a block that went
// is gone, and nothing may be written to it.
bool in_world(uint32_t wcm, uint32_t chr) {
    uint32_t n = 0;
    if (!wcm || !read32(wcm + kWcmSetCount, &n) || n > 64) return false;
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t set = 0, count = 0, arr = 0;
        if (!read32(wcm + kWcmSets + i * 12, &set) || !set || !read32(set, &count) || !read32(set + 4, &arr) || !arr ||
            count > 4096) {
            continue;
        }
        for (uint32_t k = 0; k < count; ++k) {
            uint32_t c = 0;
            if (read32(arr + k * 0x20, &c) && c == chr) return true;
        }
    }
    return false;
}

// The characters around our own standing character while the Death Knell's view is open (every active one, whichever
// game moves it), updated every frame as without the view (user 2026-11-22: the Undead Burg's firebomb throwers stopped throwing at the kneeling player; a
// solo test of the view's drawing from another floor showed them going from every frame to every fifth, rate 5, with the
// pass on us). Fixed (chr+0x1FD bit 0) and put back as with pin_view_rates; our own character too (fix_own_rate).
std::vector<Pinned> g_body_pinned;
constexpr float kBodyReach = 30.0f;

void pin_body_rates(bool on) {
    uint32_t wcm = 0;
    read32(kWorldChrManVar, &wcm);
    std::vector<uint32_t> want;
    // Drawn in the view: our own character and every active character around it, whichever game moves it (user
    // 2026-11-22: looking back at their body through the view, the kneeling player did not see the enemies attacking it,
    // which the teammate's game shows; the world is drawn from the teammate's floor, whose rooms are not ours).
    uint32_t shown[96];
    int n_shown = 0;
    const uint32_t me = game::player();
    game::Vec3 at{};
    uint32_t hit = 0;
    uint8_t b = 0xFF;
    if (on && wcm && me && game::chr_position(me, &at) && read32(me + 0x29C, &hit) && hit && read8(hit + 0xF, &b) &&
        b < 64) {
        shown[n_shown++] = me;
        const uint32_t set = block_set(wcm, b);
        uint32_t count = 0, arr = 0;
        if (set && read32(set, &count) && read32(set + 4, &arr) && arr && count <= 4096) {
            for (uint32_t i = 0; i < count && want.size() < kPinMax; ++i) {
                uint32_t c = 0, ent = 0, state = 0;
                game::Vec3 p{};
                if (!read32(arr + i * 0x20, &c) || !c || c == me || player_character(c) || !game::chr_position(c, &p) ||
                    !read32(c + 0xC, &ent) || !ent || !read32(ent + 8, &state) || state != 2) {
                    continue;
                }
                const float dx = p.x - at.x, dy = p.y - at.y, dz = p.z - at.z;
                if (dx * dx + dy * dy + dz * dz > kBodyReach * kBodyReach) continue;
                if (n_shown < 96) shown[n_shown++] = c;
                // Whichever game moves it (user 2026-11-22: a thrower the far teammate's game held through its repeated
                // throws stayed there the whole view; around us our rate fell to every fifth frame, and a game's bid
                // for an enemy counts its rate above nearness (0xE6D250: rate 0 -> 6 x 256, -1 -> 5, 2 and 5 -> 4,
                // others none; plus nearness up to 255), so ours lost until the view closed).
                // Not one the game itself keeps out of the updates: dead (its -1), or at -1 / -2 when we first come to
                // it (inactive, beyond the game's own reach, or not shown: 2026-11-22 log, a dead hollow and an idle
                // one 29.7 m off), which every frame could wake (DrawMapObjects woke the Gargoyles that way); the
                // view's own lowering is to 5. One we hold stays held while alive.
                int32_t rate = 0;
                uint32_t hp = 0;
                const bool held =
                    std::any_of(g_body_pinned.begin(), g_body_pinned.end(), [c](const Pinned& q) { return q.chr == c; });
                if (!read32(c + 0x2D4, &hp) || static_cast<int32_t>(hp) <= 0) continue;
                if (!held && (!read32(c + kChrRate, reinterpret_cast<uint32_t*>(&rate)) || rate < 0)) continue;
                want.push_back(c);
            }
        }
    }
    visible::set_view(shown, n_shown);
    for (auto it = g_body_pinned.begin(); it != g_body_pinned.end();) {
        if (std::find(want.begin(), want.end(), it->chr) != want.end()) {
            ++it;
            continue;
        }
        uint8_t flags = 0;
        if (!it->was_fixed && in_world(wcm, it->chr) && read8(it->chr + kChrRateFlags, &flags) && (flags & 1)) {
            *ptr<uint8_t>(it->chr + kChrRateFlags) = flags & ~1;
        }
        it = g_body_pinned.erase(it);
    }
    for (const uint32_t c : want) {
        uint8_t flags = 0;
        if (!read8(c + kChrRateFlags, &flags)) continue;
        if (std::none_of(g_body_pinned.begin(), g_body_pinned.end(), [c](const Pinned& q) { return q.chr == c; })) {
            g_body_pinned.push_back({c, (flags & 1) != 0});
        }
        *ptr<uint8_t>(c + kChrRateFlags) = flags | 1;
        *ptr<int32_t>(c + kChrRate) = 0;
    }
    // What the enemies around us do while the view is open (every 3 s, the first 20 listings of each view): which game
    // moves each, its rate and its animation (3000-4999: an attack).
    static double last = 0;
    static int listings = 0;
    if (!on) {
        listings = 0;
    } else if (now() - last >= 3.0 && listings < 20) {
        last = now();
        ++listings;
        uint32_t hp = 0;
        if (me) read32(me + 0x2D4, &hp);
        LOG_INFO("[coop] Death Knell: around our own character (%.1f, %.1f, %.1f), our HP %u, %zu enemies of ours kept "
                 "updated every frame:", at.x, at.y, at.z, hp, g_body_pinned.size());
        log_enemies(kBodyReach);
    }
}

void pin_view_rates(uint32_t chr) {
    uint32_t wcm = 0;
    read32(kWorldChrManVar, &wcm);
    std::vector<uint32_t> want;
    uint32_t hit = 0, fa = 0, ours = kNoBlock;
    uint8_t b = 0xFF;
    game::Vec3 them{};
    if (chr && wcm && read32(chr + 0x29C, &hit) && hit && read8(hit + 0xF, &b) && b < 64 &&
        game::chr_position(chr, &them)) {
        if (read32(0x01378520, &fa) && fa) read32(fa + 0x14, &ours);  // FieldArea+0x14: the block we stand in
        const bool theirs = b == ours && farenemies::enabled();  // our block's enemies are farenemies.cpp's
        const uint32_t set = block_set(wcm, b);
        uint32_t count = 0, arr = 0;
        if (set && read32(set, &count) && read32(set + 4, &arr) && arr && count <= 4096) {
            const uint32_t me = game::player();
            for (uint32_t i = 0; i < count && want.size() < kPinMax; ++i) {
                uint32_t c = 0;
                game::Vec3 p{};
                uint32_t team = 0;
                if (!read32(arr + i * 0x20, &c) || !c || c == me || c == chr || player_character(c) ||
                    (theirs && read32(c + 0x74, &team) && team == kRegularEnemyTeam) || !game::chr_position(c, &p)) {
                    continue;
                }
                const float dx = p.x - them.x, dy = p.y - them.y, dz = p.z - them.z;
                if (overlaps(c + 0x264, chr + 0x274) || dx * dx + dy * dy + dz * dz <= kPinReach * kPinReach) {
                    want.push_back(c);
                }
            }
        }
    }
    // Those no longer around them (or the view closed): their rates as they were, if they are still here.
    for (auto it = g_pinned.begin(); it != g_pinned.end();) {
        if (std::find(want.begin(), want.end(), it->chr) != want.end()) {
            ++it;
            continue;
        }
        uint8_t flags = 0;
        if (!it->was_fixed && in_world(wcm, it->chr) && read8(it->chr + kChrRateFlags, &flags) && (flags & 1)) {
            *ptr<uint8_t>(it->chr + kChrRateFlags) = flags & ~1;
        }
        it = g_pinned.erase(it);
    }
    // The others every frame (the game clears the fixed rate at times).
    for (const uint32_t c : want) {
        uint8_t flags = 0;
        if (!read8(c + kChrRateFlags, &flags)) continue;
        if (std::none_of(g_pinned.begin(), g_pinned.end(), [c](const Pinned& q) { return q.chr == c; })) {
            g_pinned.push_back({c, (flags & 1) != 0});
        }
        *ptr<uint8_t>(c + kChrRateFlags) = flags | 1;
        *ptr<int32_t>(c + kChrRate) = 0;
    }
    static size_t logged = 0;  // logged when the view starts and stops pinning
    if (g_pinned.empty() != (logged == 0)) {
        logged = g_pinned.size();
        if (logged) {
            LOG_INFO("[coop] Death Knell: %zu character(s) around the teammate shown are updated every frame; the world "
                     "around our own character runs as it does without the view", logged);
        } else {
            LOG_INFO("[coop] Death Knell: the characters around the teammate shown are back to the game's rates");
        }
    }
}

// Every frame while the Death Knell's view shows a summon sign: its map kept loaded and the world drawn from the floor
// under it (the one its owner's game named, else one found by a cast), with that block's collisions loaded as ours, so
// the warp onto it can go at once. The characters there are left to our own pass (no character of theirs to take).
void point_extras() {
    fix_rate(0);
    if (g_cast_chr) {
        if (player_character(g_cast_chr) && rules::view_only_floor(g_cast_chr)) rules::clear_floor(g_cast_chr);
        g_cast_chr = 0;
    }
    const int map = g_streaming ? (g_point_floor_map != -1 ? g_point_floor_map : g_point_map) : -1;
    if (map != g_view_map || map >= 0) {
        g_view_map = map;
        rules::view_map(map);
    }
    g_pass_origin = 0;
    g_view_chr = 0;
    pin_view_rates(0);
    g_keep_backread = 1;  // the Death Knell's view: the world around our standing character keeps streaming
    fix_own_rate(true);
    pin_body_rates(true);
    g_view_block = kNoBlock;
    g_seam_until = 0;
    g_seam_chr = 0;
    g_drawn_for = 0;
    uint32_t hit = rules::floor_by_id(g_point_floor_map, g_point_floor_index);
    if (!hit) {
        int m = -1, i = -1;
        if (g_point_cast_hit && !rules::floor_id(g_point_cast_hit, &m, &i)) g_point_cast_hit = 0;  // its block went
        if (!g_point_cast_hit && now() - g_point_cast_at >= kCastEvery) {
            g_point_cast_at = now();
            g_point_cast_hit = rules::floor_at(g_point_pos);
        }
        hit = g_point_cast_hit;
    }
    bool streamed = false;
    const char* why = hit ? rules::draw_from_hit(hit, g_streaming, &streamed) : "no floor under it here yet";
    uint8_t block = 0xFF;
    if (!why && g_collision_patched && read8(hit + 0xF, &block) && block < 64) {
        g_collision_floor = hit;
        g_collision_block = block;
    } else {
        g_collision_block = kNoBlock;
        g_collision_floor = 0;
    }
    const std::string now_why = why ? why : streamed ? "+" : "=";
    if (now_why != g_point_why) {
        g_point_why = now_why;
        if (why) {
            LOG_INFO("[coop] Death Knell: the world stays drawn from our own floor for the summon sign (%s)", why);
        } else {
            LOG_INFO("[coop] Death Knell: the world is drawn from the floor under the summon sign%s",
                     streamed ? ", and what it shows is streamed in" : "");
        }
    }
}

// Every frame while we follow a teammate: the world is drawn from their floor (the reason when not is logged once
// per change).
void view_extras() {
    const uint32_t want = g_hold ? g_target : g_knell_chr;
    const uint32_t chr = want && player_character(want) ? want : 0;
    if (!chr && !g_hold && g_point_on) {
        point_extras();
        return;
    }
    fix_rate(chr);
    // Their map, as they report it, kept loaded while we follow them: the one of the floor their game has them on when
    // they report it (on a map boundary the game's map and the floor's can differ for a while).
    int map = -1;
    const Teammate* mate = nullptr;
    if (chr && g_streaming) {
        for (const Teammate& t : g_team) {
            if (t.chr == chr) mate = &t;
        }
        for (const Teammate& t : g_targets) {
            if (!mate && t.chr == chr) mate = &t;  // an invader's Death Knell watching a co-op player
        }
        if (mate) map = mate->floor_map != -1 ? mate->floor_map : mate->map;
    }
    // The floor we gave a character goes again before the view lets its map go (the game unloads a block nobody wants
    // two frames later), as the game takes the party's floors at a map switch (0xDE36E0): nothing else would.
    if (g_cast_chr && (g_cast_chr != chr || map != g_view_map)) {
        if (player_character(g_cast_chr) && rules::view_only_floor(g_cast_chr)) {
            rules::clear_floor(g_cast_chr);
            LOG_INFO("[coop] Spectating: the floor given to the character we followed taken back (its map is let go)");
        }
        g_cast_chr = 0;
    }
    if (map != g_view_map || map >= 0) {
        g_view_map = map;
        rules::view_map(map);
    }
    if (!chr) {
        g_pass_origin = 0;
        g_view_chr = 0;
        pin_view_rates(0);
        g_keep_backread = 0;
        pin_body_rates(false);
        g_view_block = kNoBlock;
        g_collision_block = kNoBlock;
        g_collision_floor = 0;
        g_seam_until = 0;
        g_seam_chr = 0;
        fix_own_rate(false);
        g_drawn_for = 0;
        return;
    }
    bool streamed = false;
    const char* why = rules::draw_from(chr, g_streaming, &streamed);
    // The floor their own game has them on (1.5.0 reports it), given to their character here when it has none, or one
    // from another map than theirs, or one whose collision is not loaded here (their character touches no collision
    // there, so its floor stays where it last did): across a map boundary their character had no floor here at all,
    // so nothing around them was drawn or streamed in (2026-11-04, "no floor under them" for 46 s in Firelink).
    const uint32_t reported = mate && mate->floor_map != -1 ? rules::floor_by_id(mate->floor_map, mate->floor_index) : 0;
    if (g_streaming && reported) {
        uint32_t have = 0;
        uint8_t have_block = 0xFF, their_block = 0xFF;
        read32(chr + 0x29C, &have);
        const bool other_map = have && read8(have + 0xF, &have_block) && read8(reported + 0xF, &their_block) &&
                               have_block != their_block;
        if (g_gave_chr == chr && g_gave_hit && have && have != g_gave_hit && now() - g_gave_at < kTakenBackWithin) {
            if (g_seam_chr != chr || now() >= g_seam_until) {
                LOG_INFO("[coop] Spectating: the followed teammate's character took its own floor back (its physics "
                         "touches it here): left to it for %.0f s", kSeamHold);
            }
            g_seam_until = now() + kSeamHold;
            g_seam_chr = chr;
            g_gave_hit = 0;
        }
        const bool stale = other_map || !rules::floor_ready(have) || rules::view_only_floor(chr);
        const bool seam_held = g_seam_chr == chr && now() < g_seam_until;
        if (have != reported && (why || (stale && !seam_held))) {
            bool changed = false;
            const char* give_why = rules::give_floor(chr, reported, &changed);
            if (changed) {
                g_cast_chr = chr;
                g_gave_chr = chr;
                g_gave_hit = reported;
                g_gave_at = now();
                const char* was = why;
                why = rules::draw_from(chr, g_streaming, &streamed);
                static int lines = 0;
                const bool tell = reported != g_gave_logged;
                g_gave_logged = reported;
                if ((was || other_map) && tell && ++lines <= 60) {
                    LOG_INFO("[coop] Spectating: the followed teammate's character given the floor their game reports "
                             "(map %08X, collision %d; %s)", static_cast<uint32_t>(mate->floor_map), mate->floor_index,
                             was ? "it had none here" : "its own was in another map");
                }
            } else if (give_why && std::strcmp(give_why, g_give_why) != 0) {
                g_give_why = give_why;
                LOG_INFO("[coop] Spectating: the floor the followed teammate's game reports not given (%s)", give_why);
            }
        }
    }
    // No floor of theirs here, or one in the view's own map (their character never touches its collision, so the floor
    // does not follow them there), and none reported (an older game): the one under them, by a cast.
    if (g_streaming && !reported && (why || rules::view_only_floor(chr)) && now() - g_cast_at >= kCastEvery) {
        g_cast_at = now();
        bool changed = false;
        const char* cast_why = rules::find_floor(chr, &changed);
        if (changed) {
            g_cast_chr = chr;
            g_cast_why = "";
            const char* was = why;
            why = rules::draw_from(chr, g_streaming, &streamed);
            static int lines = 0;
            if (was && ++lines <= 40) {
                LOG_INFO("[coop] Spectating: the floor under the followed teammate found by a cast (%s)",
                         why ? why : "the world is drawn from it");
            }
        } else if (why && cast_why && std::strcmp(cast_why, g_cast_why) != 0) {
            g_cast_why = cast_why;
            LOG_INFO("[coop] Spectating: no floor found under the followed teammate (%s)", cast_why);
        }
    }
    // Only from a floor of theirs that is loaded here: their draw groups come from it.
    g_view_chr = g_streaming && !why ? chr : 0;
    // WorldChrMan's pass takes their character for ours only while our death waits. The Death Knell's view leaves it to
    // our own character (user 2026-11-22: "the enemies still try and pursue and attack the player at their true
    // location"): with the pass on the teammate, the enemies around our standing body failed its draw group test and
    // were updated every fifth frame or less, so our game's bid for them (0xE6D250, made only for an enemy it updates)
    // came and went, a far player's game took them, and there their AI was off (the events switch it on by that game's
    // own player): they stood there, active and idle, while we knelt in the ring's crouch. The characters around the
    // teammate the view shows are updated every frame instead (pin_view_rates).
    g_pass_origin = g_view_chr && g_hold && g_origin_patched ? chr : 0;
    g_keep_backread = g_hold ? 0 : 1;  // the Death Knell's view: the world around our standing character keeps streaming
    uint32_t their_floor = 0;
    uint8_t their_block = 0xFF;
    g_view_block = g_view_chr && g_block_test && read32(chr + 0x29C, &their_floor) && their_floor &&
                           read8(their_floor + 0xF, &their_block) && their_block < 64
                       ? their_block
                       : kNoBlock;
    if (g_view_chr && g_collision_patched && read32(chr + 0x29C, &their_floor) && their_floor &&
        read8(their_floor + 0xF, &their_block) && their_block < 64) {
        g_collision_floor = their_floor;
        g_collision_block = their_block;
    } else {
        g_collision_block = kNoBlock;
        g_collision_floor = 0;
    }
    give_lantern(chr);
    fix_own_rate(g_pass_origin != 0 || !g_hold);  // the Death Knell's view: our standing character every frame too
    pin_view_rates(g_view_chr && !g_pass_origin ? chr : 0);
    pin_body_rates(!g_hold);
    if (chr != g_drawn_for || (why ? why : "") != std::string(g_drawn_why) || (!why && streamed != g_drawn_streamed)) {
        g_drawn_for = chr;
        g_drawn_why = why ? why : "";
        g_drawn_streamed = streamed;
        if (why) {
            LOG_INFO("[coop] Spectating: the world stays drawn from our own floor (%s)", why);
        } else {
            LOG_INFO("[coop] Spectating: the world is drawn from the followed teammate's floor, and %s",
                     streamed       ? "what it shows is streamed in"
                     : g_streaming ? "only what our own floor streams is there (their floor adds nothing to it)"
                                   : "only what our own floor streams is there (SpectateStreaming off)");
        }
    }
}

void follow(const Teammate* t) {
    g_target = t ? t->chr : 0;
    g_target_id = t ? t->id : 0;
    if (!t) return;
    g_told_waiting = false;
    text::show(L"Spectating " + t->name);
    LOG_INFO("[coop] Spectating %s", narrow(t->name).c_str());
}

bool focused() {
    DWORD pid = 0;
    const HWND fg = GetForegroundWindow();
    return fg && GetWindowThreadProcessId(fg, &pid) && pid == GetCurrentProcessId();
}

// Every connected controller's buttons. An empty controller slot is slow to ask (XInput looks for the device each
// time): the slots in use are read every 30 ms, the others every 2 s.
uint16_t poll_buttons() {
    static double polled = 0;
    static uint16_t buttons = 0;
    static bool connected[4] = {};
    static double scanned = -100;
    if (now() - polled >= 0.03) {
        polled = now();
        const bool scan = now() - scanned >= 2.0;
        if (scan) scanned = now();
        buttons = 0;
        for (DWORD i = 0; i < 4; ++i) {
            if (!connected[i] && !scan) continue;
            uint8_t st[16] = {};
            connected[i] = xinput_get_state(i, st) == 0;
            if (connected[i]) {
                uint16_t b = 0;
                std::memcpy(&b, st + 4, 2);
                buttons |= b;
            }
        }
    }
    return buttons;
}

// D-pad left or right (any controller), or the arrow keys, while the game has the focus: the previous or next
// teammate.
int switch_input() {
    static bool was_left = false, was_right = false;
    if (!focused()) {
        was_left = was_right = false;
        return 0;
    }
    const uint16_t buttons = poll_buttons();
    const bool left = (buttons & kPadLeft) || (GetAsyncKeyState(VK_LEFT) & 0x8000);
    const bool right = (buttons & kPadRight) || (GetAsyncKeyState(VK_RIGHT) & 0x8000);
    const int step = left && !was_left ? -1 : right && !was_right ? 1 : 0;
    was_left = left;
    was_right = right;
    return step;
}

void view_tick() {
    if (!g_view || now() < g_view_at) return;
    std::vector<const Teammate*> can;
    for (const Teammate& t : g_team) {
        if (t.alive && t.chr && hp(t.chr) > 0 && player_character(t.chr)) can.push_back(&t);
    }
    std::sort(can.begin(), can.end(), [](const Teammate* a, const Teammate* b) { return a->id < b->id; });
    int at = -1;
    for (size_t i = 0; i < can.size(); ++i) {
        if (can[i]->id == g_target_id && can[i]->chr == g_target) at = static_cast<int>(i);
    }
    const int step = switch_input();
    if (can.empty()) {
        if (g_target) follow(nullptr);
        if (!g_told_waiting) {
            g_told_waiting = true;
            text::show(L"Waiting for the fight to be decided");
            LOG_INFO("[coop] No living teammate in this area to spectate: waiting for the fight to be decided");
        }
        return;
    }
    if (at >= 0 && step == 0) return;
    if (at >= 0) {
        if (can.size() == 1) return;
        follow(can[(at + step + static_cast<int>(can.size())) % can.size()]);
        return;
    }
    // A first target, or the last one fell or left: the nearest one standing.
    game::Vec3 me{};
    const bool have_me = game::position(&me, nullptr);
    const Teammate* best = can.front();  // when no distance can be read
    float best_d = 3.4e38f;
    for (const Teammate* t : can) {
        game::Vec3 p{};
        if (!have_me) break;
        if (!game::chr_position(t->chr, &p)) continue;  // one unreadable character does not end the search
        const float d = (p.x - me.x) * (p.x - me.x) + (p.y - me.y) * (p.y - me.y) + (p.z - me.z) * (p.z - me.z);
        if (d < best_d) {
            best_d = d;
            best = t;
        }
    }
    follow(best);
}

// ---------------------------------------------------------------- the death event
void start_hold() {
    g_hold = true;
    g_no_tint = 1;
    clear_death_tint();
    g_hold_since = now();
    g_fight_off_since = 0;
    g_view_at = now() + kViewDelay;
    g_told_waiting = false;
    const char* during = rules::state().invader             ? "our invasion"
                         : world::boss_fight()                ? "a boss fight"
                         : rules::state().teammate_boss_fight ? "a teammate's boss fight"
                                                              : "an invasion";
    LOG_INFO("[coop] We fell during %s with %d teammate(s) still standing: our death waits", during,
             living_teammates());
}

void release(const char* why) {
    g_hold = false;
    g_no_tint = 0;
    g_passed = true;
    follow(nullptr);
    LOG_INFO("[coop] Our death goes ahead (%s)", why);
}

bool __stdcall death_event_passes(int kind, int entity) {
    if (kind != kKindDead || entity != kLocalPlayer) return true;
    if (g_hold) return false;
    if (g_passed) return true;
    if (g_rested) {  // a rest came between our fall and this event (about 3 s): the world has reset already
        release("someone rested at a bonfire");
        return true;
    }
    if (!hold_wanted()) {
        g_passed = true;
        tell_not_held();
        return true;
    }
    start_hold();
    return false;
}

__declspec(naked) void hk_death_event() {
    __asm {
        pushad
        push dword ptr [esp + 44]  // entity: [esp+0Ch] before pushad
        push dword ptr [esp + 40]  // kind: [esp+4]
        call death_event_passes    // stdcall
        test al, al
        popad                      // leaves the flags alone
        jz held
        jmp g_dispatch
    held:
        ret 16
    }
}

bool patch_call(uint32_t at, const uint8_t* expect, size_t n, void* fn) {
    uint8_t code[16];
    std::memset(code, 0x90, sizeof(code));
    code[0] = 0xE8;
    const int32_t rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(fn) - (at + 5));
    std::memcpy(code + 1, &rel, 4);
    return n >= 5 && n <= sizeof(code) && patch(at, expect, code, n);
}

}  // namespace

bool remote_ext(const char* line, char* reply, size_t size);  // `kneeltest` (below)

bool install() {
    g_installed = redirect_call(kDeathEventCall, kLuaDispatch, reinterpret_cast<void*>(&hk_death_event));
    if (!g_installed) {
        LOG_ERROR("[coop] Spectating: the death event call did not match this build (deaths wait at the respawn instead)");
        return false;
    }
    static const uint8_t dead_k[8] = {0x8A, 0x46, 0x40, 0x0F, 0x95, 0x44, 0x24, 0x6F};
    static const uint8_t chr_k[12] = {0x8B, 0x15, 0x48, 0xD6, 0x37, 0x01, 0x8B, 0x8A, 0xEC, 0x00, 0x00, 0x00};
    static const uint8_t follow_k[13] = {0x8B, 0x45, 0x10, 0x8B, 0x40, 0x28, 0x83, 0xB8, 0x44, 0x02, 0x00, 0x00, 0x00};
    static const uint8_t aim_k[11] = {0x8B, 0x47, 0x28, 0x8B, 0x88, 0x44, 0x02, 0x00, 0x00, 0x85, 0xC9};
    static const uint8_t back_k[9] = {0x8B, 0x7F, 0x28, 0x8B, 0x87, 0x44, 0x02, 0x00, 0x00};
    // The input patches first: the camera never follows a teammate without them.
    g_view = bytes_match(kCamInputFollow, follow_k, sizeof(follow_k)) && bytes_match(kCamInputAim, aim_k, sizeof(aim_k)) &&
             bytes_match(kCamInputBack, back_k, sizeof(back_k)) &&
             patch_call(kCamInputFollow, follow_k, sizeof(follow_k), reinterpret_cast<void*>(&hk_cam_input_follow)) &&
             patch_call(kCamInputAim, aim_k, sizeof(aim_k), reinterpret_cast<void*>(&hk_cam_input_aim)) &&
             patch_call(kCamInputBack, back_k, sizeof(back_k), reinterpret_cast<void*>(&hk_cam_input_back)) &&
             patch_call(kCamDeadSite, dead_k, sizeof(dead_k), reinterpret_cast<void*>(&hk_cam_dead)) &&
             patch_call(kCamChrSite, chr_k, sizeof(chr_k), reinterpret_cast<void*>(&hk_cam_chr));
    if (!g_view) LOG_ERROR("[coop] Spectating: the camera code did not match this build (the camera stays on us)");
    // Lock-on from the teammate the camera follows (both patches, or neither).
    static const uint8_t lock_k[14] = {0x8B, 0x15, 0x48, 0xD6, 0x37, 0x01, 0x8B, 0x82,
                                       0xEC, 0x00, 0x00, 0x00, 0x3B, 0xC7};
    static const uint8_t lock_result_k[7] = {0x80, 0xBB, 0x20, 0x10, 0x00, 0x00, 0x00};
    g_lock_patched = g_view && bytes_match(kLockOriginSite, lock_k, sizeof(lock_k)) &&
                     bytes_match(kLockResultSite, lock_result_k, sizeof(lock_result_k)) &&
                     patch_call(kLockResultSite, lock_result_k, sizeof(lock_result_k),
                                reinterpret_cast<void*>(&hk_lock_result)) &&
                     patch_call(kLockOriginSite, lock_k, sizeof(lock_k), reinterpret_cast<void*>(&hk_lock_origin));
    if (g_view && !g_lock_patched) {
        LOG_ERROR("[coop] Spectating: the lock-on code did not match this build (lock-on keeps looking around our own "
                  "character)");
    }
    static const uint8_t target_k[16] = {0xF3, 0x0F, 0x7E, 0x40, 0x10, 0x66, 0x0F, 0xD6,
                                         0x44, 0x24, 0x20, 0xF3, 0x0F, 0x7E, 0x40, 0x18};
    static const uint8_t frame_k[5] = {0xE8, 0x52, 0xDB, 0xF6, 0xFF};  // call 0xE72830
    g_cam_target_patched =
        g_view && bytes_match(kCamTargetSite, target_k, sizeof(target_k)) &&
        bytes_match(kCamFrameCall, frame_k, sizeof(frame_k)) &&
        patch_call(kCamTargetSite, target_k, sizeof(target_k), reinterpret_cast<void*>(&hk_cam_target)) &&
        patch_call(kCamFrameCall, frame_k, sizeof(frame_k), reinterpret_cast<void*>(&hk_cam_frame));
    if (g_view && !g_cam_target_patched) {
        LOG_ERROR("[coop] Spectating: the follow camera's target read did not match this build (the Death Knell's view "
                  "keeps the camera on us for a summon sign)");
    }
    static const uint8_t draw_k[6] = {0x8B, 0x86, 0xEC, 0x00, 0x00, 0x00};   // mov eax,[esi+0xEC]
    static const uint8_t draw2_k[6] = {0x8B, 0xB6, 0xEC, 0x00, 0x00, 0x00};  // mov esi,[esi+0xEC]
    const bool look = g_view && bytes_match(kDrawChrSite, draw_k, sizeof(draw_k)) &&
                      bytes_match(kDrawChrSite2, draw2_k, sizeof(draw2_k)) &&
                      patch_call(kDrawChrSite, draw_k, sizeof(draw_k), reinterpret_cast<void*>(&hk_draw_chr)) &&
                      patch_call(kDrawChrSite2, draw2_k, sizeof(draw2_k), reinterpret_cast<void*>(&hk_draw_chr2));
    if (g_view && !look) {
        LOG_ERROR("[coop] Spectating: the draw parameter pick did not match this build (a far teammate's area keeps "
                  "our colour grading)");
    }
    static const uint8_t tint_k[5] = {0x8A, 0x40, 0x14, 0x24, 0x01};
    if (!patch_call(kDeathTintTest, tint_k, sizeof(tint_k), reinterpret_cast<void*>(&hk_death_tint))) {
        LOG_ERROR("[coop] Spectating: the death tint test did not match this build (the picture greys while spectating)");
    }
    static const uint8_t origin_k[6] = {0x8B, 0x4F, 0x3C, 0x8B, 0x41, 0x28};  // mov ecx,[edi+3Ch]; mov eax,[ecx+28h]
    g_origin_patched = g_view && patch_call(kChrPassOriginSite, origin_k, sizeof(origin_k),
                                            reinterpret_cast<void*>(&hk_chr_pass_origin));
    if (g_view && !g_origin_patched) {
        LOG_ERROR("[coop] Spectating: the character update pass did not match this build (the characters around a far "
                  "teammate stay as seen from us)");
    }
    // The enemies around a far teammate: their block's characters asked for after the game's asks, and their block
    // counted as ours by the pass.
    static const uint8_t block_k[10] = {0x8B, 0x8C, 0x24, 0xA0, 0x00, 0x00, 0x00, 0x39, 0x4E, 0x5C};
    if (g_origin_patched) {
        const bool asks = redirect_call(kActivationCallSite, kActivation, reinterpret_cast<void*>(&hk_activation));
        g_block_test = patch_call(kBlockTestSite, block_k, sizeof(block_k), reinterpret_cast<void*>(&hk_block_test));
        g_collision_patched =
            redirect_call(kCollisionCallSite, kCollisionDecide, reinterpret_cast<void*>(&hk_collision_block));
        if (!g_collision_patched) {
            LOG_ERROR("[coop] Spectating: the collision decision did not match this build (the enemies around a far "
                      "teammate stay out)");
        }
        if (!asks || !g_block_test) {
            LOG_ERROR("[coop] Spectating: the character activation (%s) or the pass's block test (%s) did not match this "
                      "build (the enemies around a far teammate may stay out)",
                      asks ? "in" : "no match", g_block_test ? "in" : "no match");
        }
    }
    // test edi,edi; jle 0xDE8065; movq xmm0,[0x1378AD4]
    static const uint8_t reset_k[12] = {0x85, 0xFF, 0x7E, 0x35, 0xF3, 0x0F, 0x7E, 0x05, 0xD4, 0x8A, 0x37, 0x01};
    uint8_t reset_code[12];
    std::memset(reset_code, 0x90, sizeof(reset_code));
    reset_code[0] = 0xE9;
    const int32_t reset_rel =
        static_cast<int32_t>(reinterpret_cast<uintptr_t>(&hk_stream_reset) - (kStreamResetSite + 5));
    std::memcpy(reset_code + 1, &reset_rel, 4);
    g_reset_patched = patch(kStreamResetSite, reset_k, reset_code, sizeof(reset_code));
    remote_set_extension(&remote_ext);  // `kneeltest` (diagnostics builds; a release build's remote control is a stub)
    if (!g_reset_patched) {
        LOG_ERROR("[coop] Death Knell: the streaming update did not match this build (the enemies around the knelling "
                  "player may stop while the view shows a teammate)");
    }
    return true;
}

void set_streaming(bool on) {
    g_streaming = on;
    LOG_INFO("[coop] Spectating a far teammate loads and draws the world around them: %s", on ? "yes" : "no");
}

void set_teammates(const std::vector<Teammate>& teammates) { g_team = teammates; }

void set_targets(const std::vector<Teammate>& targets) { g_targets = targets; }

// ---------------------------------------------------------------- diagnostics: the Death Knell's view, alone
// RemoteControl `kneeltest X Y Z [MODE]` (diagnostics builds): every frame the world is drawn from the floor under
// (X, Y, Z) as the Death Knell's view draws it from a teammate's, with no teammate (MODE bits: 1 drawn from it, 2 what it
// shows streamed in, 4 the world around us kept streaming; 7 = the view); `kneeltest off`. For what the view does to the
// enemies around the standing player (2026-11-22: the Undead Burg's firebomb throwers stopped throwing at them).
volatile LONG g_test_mode = 0;
float g_test_pos[3] = {};
uint32_t g_test_hit = 0;
double g_test_cast_at = 0;
volatile LONG g_test_new = 0;

// RemoteControl `enemies R`: every character within R m of us in the log (position, distance, HP, team, rate, entity
// state and ask, whose manipulator moves it, animation), for the same question.
void log_enemies(float reach) {
    uint32_t wcm = 0, n = 0;
    game::Vec3 me{};
    const uint32_t self = game::player();
    if (!read32(kWorldChrManVar, &wcm) || !wcm || !self || !game::chr_position(self, &me) ||
        !read32(wcm + kWcmSetCount, &n) || n > 64) {
        LOG_INFO("[coop] enemies: no player");
        return;
    }
    int listed = 0;
    for (uint32_t s = 0; s < n; ++s) {
        uint32_t set = 0, count = 0, arr = 0;
        if (!read32(wcm + kWcmSets + s * 12, &set) || !set || !read32(set, &count) || !read32(set + 4, &arr) || !arr ||
            count > 4096) {
            continue;
        }
        for (uint32_t k = 0; k < count; ++k) {
            uint32_t c = 0, ent = 0, state = 0, ask = 0, hp = 0, team = 0, cur = 0, com = 0, net = 0, ctrl = 0,
                     anim = 0xFFFFFFFF;
            int32_t rate = 0;
            uint8_t fixed = 0;
            game::Vec3 p{};
            if (!read32(arr + k * 0x20, &c) || !c || c == self || !game::chr_position(c, &p)) continue;
            const float dx = p.x - me.x, dy = p.y - me.y, dz = p.z - me.z;
            const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (d > reach) continue;
            if (read32(c + 0xC, &ent) && ent) {
                read32(ent + 8, &state);
                read32(ent + 0xC, &ask);
            }
            read32(c + 0x2D4, &hp);
            read32(c + 0x74, &team);
            read32(c + 0xF4, reinterpret_cast<uint32_t*>(&rate));
            read8(c + 0x1FD, &fixed);
            read32(c + 0x2C, &cur);
            read32(c + 0x410, &com);
            read32(c + 0x414, &net);
            uint32_t aset = 0, tbits = 0, body = 0;
            float atime = -1.0f;
            uint8_t air = 0, held = 0, ground = 0;
            if (read32(c + 0x28, &ctrl) && ctrl) {
                anim = static_cast<uint32_t>(game::chr_action(c));
                if (read32(ctrl + 0x14, &aset) && aset && read32(aset + 0x18, &tbits)) std::memcpy(&atime, &tbits, 4);
                if (read32(ctrl + 0x1C, &body) && body) {
                    read8(body + 0x1CC, &air);
                    read8(body + 0x1CF, &held);
                    read8(body + 0x32, &ground);
                }
            }
            LOG_INFO("[coop] enemies: %08X at (%.1f, %.1f, %.1f) %.1f m, hp %d, team %u, rate %d%s, entity %u ask %u, "
                     "moved by %s, anim %d t %.2f, air %u held %u ground %u",
                     c, p.x, p.y, p.z, d, static_cast<int>(hp), team, rate, (fixed & 1) ? " fixed" : "", state, ask,
                     cur == com ? "our AI" : cur == net ? "the network" : "other", static_cast<int>(anim), atime, air,
                     held, ground);
            ++listed;
        }
    }
    LOG_INFO("[coop] enemies: %d within %.0f m", listed, reach);
}

volatile LONG g_enemies_req = 0;  // `enemies R`: R, read on the game thread
volatile LONG g_hold_req = 0;     // `kneelhold on|off`: 1 hold, 2 let go (our animations' speed, as the ring's crouch)
volatile LONG g_hide_req = 0;     // `kneelhide on|off`: 1 our model given no group (not drawn), 2 back

bool remote_ext(const char* line, char* reply, size_t size) {
    if (stress::remote(line, reply, size)) return true;  // `npcs`, `perf`
    char cmd[32] = {};
    if (sscanf_s(line, "%31s", cmd, static_cast<unsigned>(sizeof(cmd))) != 1) return false;
    if (std::strcmp(cmd, "enemies") == 0) {
        int reach = 40;
        sscanf_s(line, "%*s %d", &reach);
        InterlockedExchange(&g_enemies_req, reach > 0 ? reach : 40);
        std::snprintf(reply, size, "enemies %d: in the log", reach);
        return true;
    }
    if (std::strcmp(cmd, "kneelhide") == 0) {
        const bool on = !std::strstr(line, " off");
        InterlockedExchange(&g_hide_req, on ? 1 : 2);
        std::snprintf(reply, size, "kneelhide %s", on ? "on" : "off");
        return true;
    }
    if (std::strcmp(cmd, "kneelhold") == 0) {
        const bool on = !std::strstr(line, " off");
        InterlockedExchange(&g_hold_req, on ? 1 : 2);
        std::snprintf(reply, size, "kneelhold %s", on ? "on" : "off");
        return true;
    }
    if (std::strcmp(cmd, "kneeltest") != 0) return false;
    if (std::strstr(line, " off")) {
        InterlockedExchange(&g_test_mode, 0);
        std::snprintf(reply, size, "kneeltest off");
        return true;
    }
    float x = 0, y = 0, z = 0;
    int mode = 7;
    if (sscanf_s(line, "%*s %f %f %f %d", &x, &y, &z, &mode) < 3) {
        std::snprintf(reply, size, "kneeltest X Y Z [MODE: 1 draw, 2 stream, 4 keep ours, 8 our surroundings] | kneeltest off");
        return true;
    }
    g_test_pos[0] = x;
    g_test_pos[1] = y;
    g_test_pos[2] = z;
    InterlockedExchange(&g_test_new, 1);
    InterlockedExchange(&g_test_mode, mode > 0 ? mode : 7);
    std::snprintf(reply, size, "kneeltest %.1f %.1f %.1f mode %d", x, y, z, mode > 0 ? mode : 7);
    return true;
}

void test_tick() {
    if (const LONG reach = InterlockedExchange(&g_enemies_req, 0)) log_enemies(static_cast<float>(reach));
    if (const LONG hide = InterlockedExchange(&g_hide_req, 0)) {
        const uint32_t me = game::player();
        visible::set_hidden(hide == 1 && me ? &me : nullptr, hide == 1 && me ? 1 : 0);
        LOG_INFO("[coop] kneelhide %s (%08X)", hide == 1 ? "on" : "off", me);
    }
    if (const LONG hold = InterlockedExchange(&g_hold_req, 0)) {
        const bool done = motion::hold_anims(game::player(), hold == 1);
        LOG_INFO("[coop] kneelhold %s: %s", hold == 1 ? "on" : "off", done ? "done" : "failed");
    }
    const LONG mode = g_test_mode;
    if (!mode) return;
    if (InterlockedExchange(&g_test_new, 0)) {
        g_test_hit = 0;
        g_test_cast_at = 0;
    }
    int m = -1, i = -1;
    if (g_test_hit && !rules::floor_id(g_test_hit, &m, &i)) g_test_hit = 0;
    if (!g_test_hit && now() - g_test_cast_at >= 1.0) {
        g_test_cast_at = now();
        g_test_hit = rules::floor_at(g_test_pos);
        LOG_INFO("[coop] kneeltest: the floor under (%.1f, %.1f, %.1f): %08X", g_test_pos[0], g_test_pos[1],
                 g_test_pos[2], g_test_hit);
    }
    if (!g_test_hit) return;
    bool streamed = false;
    const char* why = (mode & 1) ? rules::draw_from_hit(g_test_hit, (mode & 2) != 0, &streamed) : nullptr;
    g_keep_backread = (mode & 4) ? 1 : 0;
    if (mode & 8) pin_body_rates(true);  // 8: the view's handling of our own surroundings (rates, drawn)
    static double last = 0;
    if (now() - last >= 5.0) {
        last = now();
        LOG_INFO("[coop] kneeltest: mode %ld, floor %08X, %s%s", mode, g_test_hit, why ? why : "drawn from it",
                 streamed ? ", streamed" : "");
    }
}

void tick() {
    if (!g_installed) return;
    view_extras();
    test_tick();
    view_block_report();
    if (game::player() && !world::local_dead()) {
        if (g_hold) {
            g_hold = false;
            g_no_tint = 0;
            follow(nullptr);
            LOG_INFO("[coop] We live again while our death waited");
        }
        g_passed = false;
        g_rested = false;
        g_trip_release = false;
        return;
    }
    if (!g_hold) return;
    const auto& st = rules::state();
    if (st.invader ? st.team_invasion : fight_on()) {
        g_fight_off_since = 0;
    } else if (g_fight_off_since == 0) {
        g_fight_off_since = now();
    }
    const char* why = nullptr;
    if (game::loading() || !game::player()) {
        why = "a map load";
    } else if (!st.active || st.leaving) {
        why = "the session ended";
    } else if (g_rested) {
        why = "someone rested at a bonfire";
    } else if (living_teammates() == 0) {
        why = st.invader ? "every invader has fallen" : "every co-op player has fallen";
    } else if (st.invader && !st.team_invasion) {
        why = "the invasion is decided";
    } else if (g_fight_off_since && now() - g_fight_off_since >= kFightOffFor) {
        why = "the fight is over";
    } else if (now() - g_hold_since > kHoldLimit) {
        why = "time limit";
    }
    if (why) {
        release(why);
    } else {
        view_tick();
    }
}

void someone_rested() {
    if (g_hold || (world::local_dead() && !g_passed)) g_rested = true;
}

void trip_release() {
    g_trip_release = true;
    if (g_hold) release("the host's trip home");
}

bool holding() { return g_hold; }

bool viewing() { return g_hold || g_knell_chr != 0; }
bool view_pinned(uint32_t chr) { return chr && pinned_for_view(chr); }

bool installed() { return g_installed; }

const std::vector<Teammate>& teammates() { return g_team; }

const std::vector<Teammate>& targets() { return g_targets; }

void knell_view(uint32_t chr) {
    if (chr != g_knell_chr) g_drawn_for = 0;
    g_knell_chr = chr;
}

void knell_point(const float* pos, int map, int floor_map, int floor_index) {
    if (!pos || !g_cam_target_patched) {
        if (g_point_on) LOG_INFO("[coop] Death Knell: the camera leaves the summon sign");
        g_point_on = false;
        InterlockedExchange(&g_cam_point_on, 0);
        g_point_cast_hit = 0;
        g_point_why = "-";
        return;
    }
    const bool moved = !g_point_on || pos[0] != g_point_pos[0] || pos[1] != g_point_pos[1] || pos[2] != g_point_pos[2];
    if (moved) {
        g_point_cast_hit = 0;
        g_point_cast_at = 0;
        LOG_INFO("[coop] Death Knell: the camera turns around the summon sign at (%.1f, %.1f, %.1f) (map %08X, its "
                 "owner's floor %d of %08X)", pos[0], pos[1], pos[2], static_cast<uint32_t>(map), floor_index,
                 static_cast<uint32_t>(floor_map));
    }
    g_point_on = true;
    std::copy(pos, pos + 3, g_point_pos);
    g_point_map = map;
    g_point_floor_map = floor_map;
    g_point_floor_index = floor_index;
    g_cam_point[0] = pos[0];
    g_cam_point[1] = pos[1];
    g_cam_point[2] = pos[2];
    InterlockedExchange(&g_cam_point_on, 1);
}

int switch_step() { return switch_input(); }

uint16_t pad_buttons() { return focused() ? poll_buttons() : 0; }

}  // namespace coop::spectate
