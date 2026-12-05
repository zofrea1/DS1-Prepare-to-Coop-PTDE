// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#include "spectate.h"

// Remastered port of src/coop/spectate.cpp (FOUNDATION.md): the same rules, structure and comments; what the x64
// game forces is changed and its PTDE value kept in a comment. Remastered calls small getters where PTDE inlined the
// reads (the camera's character, position, transform and controller, the dead test), so most of PTDE's naked
// stubs are call redirects here, and the rest mid-hooks. Addresses and offsets: ds1sc-re/remastered-port/
// map-world.md ("spectate.cpp (ported 2026-12-02)"), read in the unwrapped image (D12/D19).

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
// Remastered: the call at 0x4CFC55 (in 0x4CFAF0) of the dispatch 0x4A7740 (rcx event system, edx kind, r8d event, r9d
// entity, the extra on the stack).
constexpr uintptr_t kDeathEventCall = 0x4CFC55;  // PTDE 0x00D53CF0
constexpr uintptr_t kLuaDispatch = 0x4A7740;     // PTDE 0x00D66130: stdcall(kind, event, entity, extra), esi = events
constexpr int kKindDead = 0xE;
constexpr int kLocalPlayer = 10000;            // LOCAL_PLAYER
// The camera. The in-game step (0xEFD2F0) hands ChrCam's update (0xF14320) the character to follow: the debug
// "player" ([0x137D648]+0xEC, read by the menus and the pad as well, so it is not used here) or else the local
// player. The update turns to the death camera while WorldChrMan+0x40 is set (the local player died: 0xE8332E
// sets it, a revival clears it). While we spectate, the follow camera gets the teammate, and the death camera's
// flag reads clear for that character only; the game's own value stays as it is for when the death goes ahead.
// Remastered: the in-game step (0x24F6B0) calls GetCameraChr (0x371ED0: the debug "player" [0x1C77E88]+0xF0, else
// WorldChrMan's local player +0x68) at 0x24FD3C; the hook takes the call.
constexpr uintptr_t kCamChrSite = 0x24FD3C;  // PTDE 0x00EFDB1F: mov edx,[0x137D648] ; mov ecx,[edx+0xEC]
constexpr uintptr_t kCameraChr = 0x371ED0;
// The area's look: later in the same step (0xEFE4C3) the frame's draw parameters are taken from the floor of the same
// character, the debug "player" or else the local player: 0xEAF340 (eax = its floor, chr+0x29C) sets the lens flare,
// shadow, depth of field, tone map and tone correction (the colour grading) of that floor's MSB part (HitIns+8: its
// part's ids at +0x58 +7..+0xB, made area << 8 | id with the area at HitIns+0xE by 0x42E430), each blended in over
// 0.5 s (0x10002F0); and the draw state's +0x38 takes the character's +0x294 (SetFloor's value of the floor,
// 0xE6E68A). A floor in another area takes that area's DrawParam (every area's a%02d_DrawParam.parambnd is loaded
// with the world, 0xDE7AA0), so the far teammate's floor gives their area's grading. While we follow a teammate both
// reads take them, as the camera does: the look of their area was ours before (2026-11-05: "the color grading / the
// lighting looks incorrect when spectating someone from far away").
// Remastered: both reads are calls of GetCameraChr in the same step; the first hands the character's floor (+0x370,
// PTDE +0x29C) to 0x2D3970 (PTDE 0xEAF340), the second its +0x368 (PTDE +0x294) to the draw state ([rsi+0x58]+0x60).
constexpr uintptr_t kDrawChrSite = 0x250776;   // PTDE 0x00EFE4C9: mov eax,[esi+0xEC] (esi = [0x137D648])
constexpr uintptr_t kDrawChrSite2 = 0x25082D;  // PTDE 0x00EFE4EF: mov esi,[esi+0xEC]
// Remastered: ChrCam's update (0x2348E0) reads the flag (WorldChrMan+0x70, PTDE +0x40) into esi at 0x234C09, rdi = the
// character it follows; the hook does that read, the jne after it and the mov rcx,rdi, and keeps the flags of the test
// before it for the jne.
constexpr uintptr_t kCamDeadSite = 0x234C09;  // PTDE 0x00F1457A: mov al,[esi+0x40] ; setne [esp+0x6F]
constexpr uintptr_t kCamDeadJump = 0x234C1F;  // the jne's target
constexpr uintptr_t kCamDeadNext = 0x234C12;  // after the mov rcx,rdi
// The point the follow camera turns around: ChrExFollowCam's update (0xF02720, edi = the character it follows) takes
// the character's physics position ([[chr+0x28]+0x1C]+0x10, at 0xF02ACA) as its target, once a frame, and orbits it at
// the camera's distance and height, with its collision tests from there. The Death Knell's view on a summon sign has
// no character to give the camera (1.5.0: "the camera stays with the player" for a sign), so while it shows one the
// target read here for our own character is the sign's point: the camera turns around the sign as around a player
// standing on it, and the player's stick still turns it.
// Remastered: the follow camera (0x236C60) calls GetPosition (0x321B70: rcx the character, rdx out; its body's +0x10,
// [[chr+0x68]+0x28]+0x10) at 0x237075; the hook takes the call.
constexpr uintptr_t kCamTargetSite = 0x237075;  // PTDE 0x00F02B68: movq xmm0,[eax+10h]; movq [esp+20h],xmm0; ...
constexpr uintptr_t kGetPosition = 0x321B70;
// Its end (0xF04CCF) builds the camera's matrix (+0x60) in the frame of the same character: 0xE72830 (eax = the
// character, ecx = out) writes the character's 3x4 transform from its physics (0xEC1A60: the translation at +0x0C,
// +0x1C, +0x2C). The sign's point is put in that frame too, so the camera is placed as for our character standing
// there (its own facing).
// Remastered: 0x322060 (rcx the character, rdx out) writes the same 3x4 transform from the body (0x2BB840), its
// translation at +0x0C, +0x1C and +0x2C (the camera adds the row 0, 0, 0, 1).
constexpr uintptr_t kCamFrameCall = 0x237652;    // PTDE 0x00F04CD9: call 0xE72830
constexpr uintptr_t kChrTransform = 0x322060;    // PTDE 0x00E72830
constexpr uintptr_t kDebugChrVar = 0x1C77E88;    // PTDE 0x0137D648 (its character +0xF0, PTDE +0xEC)
constexpr uintptr_t kWorldChrManVar = 0x1C77E50;  // PTDE 0x0137D644
// WorldChrMan: the players' count +0x38, their array +0x40 (0x38 each), ours +0x68 (PTDE +0x24, +0x28 of 0x20, +0x3C).
constexpr uintptr_t kWcmPlayerCount = 0x38;
constexpr uintptr_t kWcmPlayers = 0x40;
constexpr uintptr_t kWcmPlayerSize = 0x38;
constexpr uintptr_t kWcmOwn = 0x68;
// The cameras turn by the followed character's controller input (ChrCtrl+0x244, else +0x54: the vector at +0x40),
// as Remastered Seamless Co-op's camera hook (DSR 0x140237517) shows. A remote player's controller is the network's,
// so the camera kept turning by itself while spectating (2026-10-17 test; locking on stopped it). While a teammate
// is followed these three reads take the local player's controller instead, as Remastered does:
// Remastered: each read is a call of GetActiveManipulator (0x321B20: ChrCtrl+0x298, else +0x88), taken here.
constexpr uintptr_t kCamInputFollow = 0x237517;  // PTDE 0x00F04B2C, ChrExFollowCam 0xF02720 (DSR 0x236C60)
constexpr uintptr_t kCamInputAim = 0x231859;     // PTDE 0x00F18AFA, the aim camera 0xF18860 (DSR 0x231620)
constexpr uintptr_t kCamInputBack = 0x232068;    // PTDE 0x00F1B2AE, its end writes its direction back
constexpr uintptr_t kActiveManipulator = 0x321B20;
// The picture greys out while the local player is dead: the in-game step (0xEFE74B) fades FadeMan's channel 6
// ([0x13786B8]+0x130, 7 channels of 0x30 bytes from +0x10) to 1 whenever the player's dead flag (chr+0xC -> +0x1C
// -> +0x14 bit 0, the same the death event tests) is set, and the tone correction (0xEAE930) takes that much
// saturation away. While our death waits the test reads "alive" and the channel is cleared; the death that goes
// ahead fades to grey as usual.
// Remastered: the step tests the player with IsDead (0x31D4F0: [entity+0x30]+0x14 bit 0, the entity chr+0x18) at
// 0x2509EE and fades the channel through 0x6E2E00; FadeMan ([0x1C86518], read by 0x6E2E00 / 0x6E2EA0 / 0x6E2ED0) has
// PTDE's layout: 7 channels of 0x30 from +0x10 (value, target +0x10, time +0x20, flags +0x24).
constexpr uintptr_t kDeathTintTest = 0x2509EE;  // PTDE 0x00EFE76B: mov al,[eax+14h]; and al,1 (je follows)
constexpr uintptr_t kIsDead = 0x31D4F0;
constexpr uintptr_t kFadeManVar = 0x1C86518;    // PTDE 0x013786B8

// The world around a teammate we follow: drawn as from their floor (rules::draw_from), and their character updated
// every frame. Far from the local player the game updates a character less often (its rate chr+0xF4, set by
// WorldChrMan's update at 0xE3F8D7 unless chr+0x1FD bit 0 fixes it), so a far teammate moved in jerks; the event
// command "Set Network Update Rate" (2004[34], 0xD6D780) fixes it at 0 (always), as here while we follow them.
constexpr uintptr_t kChrRateFlags = 0x2A5;  // PTDE 0x1FD; bit 0: the rate is fixed (bit 3 "seen", as PTDE's)
constexpr uintptr_t kChrRate = 0x164;       // PTDE 0xF4
// Remastered: the other character fields this file reads (PTDE in the comments).
constexpr uintptr_t kChrHp = 0x3E8;             // PTDE 0x2D4
constexpr uintptr_t kChrFloor = 0x370;          // PTDE 0x29C
constexpr uintptr_t kChrFloorHeld = 0x384;      // PTDE 0x2A8 (SetFloor 0x326B50)
constexpr uintptr_t kChrEntity = 0x18;          // PTDE 0xC: the map entity
constexpr uintptr_t kEntState = 0x10;           // PTDE 8: 2 active
constexpr uintptr_t kEntAsk = 0x14;             // PTDE 0xC: 2 asked for (0x31F140)
constexpr uintptr_t kChrNeverAsked = 0x28;      // PTDE 0x14
constexpr uintptr_t kChrAlwaysAsked = 0x29;     // PTDE 0x15
constexpr uintptr_t kChrAttached = 0xB0;        // PTDE 0x54 (a pointer)
constexpr uintptr_t kChrBlock = 0xBC;           // PTDE 0x5C
constexpr uintptr_t kChrTeam = 0xD8;            // PTDE 0x74
constexpr uintptr_t kChrModel = 0x60;           // PTDE 0x24
constexpr uintptr_t kChrLoader = 0x30;          // PTDE 0x18: its load machine, +0x18 at 6 (PTDE +0x10)
constexpr uintptr_t kLoaderState = 0x18;
constexpr uintptr_t kChrDisplayGroups = 0x334;  // PTDE 0x264
constexpr uintptr_t kChrDrawGroups = 0x344;     // PTDE 0x274
// The floor (HitIns): its MSB part's table +0x10 and index +0x18 (PTDE +8, +0xC), area +0x1A (PTDE +0xE), block +0x1B
// (PTDE +0xF), draw groups +0x30 (PTDE +0x20), taken +0x5A (PTDE +0x46), flags +0xB0 (PTDE +0x78: bit 2 it streams).
constexpr uintptr_t kHitTable = 0x10;
constexpr uintptr_t kHitPart = 0x18;
constexpr uintptr_t kHitArea = 0x1A;
constexpr uintptr_t kHitBlock = 0x1B;
constexpr uintptr_t kHitGroups = 0x30;
constexpr uintptr_t kHitActive = 0x5A;
constexpr uintptr_t kHitFlags = 0xB0;
constexpr uintptr_t kFieldAreaVar = 0x1C7A058;  // PTDE 0x01378520
constexpr uintptr_t kFieldAreaBlock = 0x30;     // PTDE 0x14: the block we stand in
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
// Remastered: the pass (its body from 0x36E963; the entry is Arxan's) reads FieldArea+0x30, then calls GetPosition at
// 0x36E98A and the draw groups' copy 0x253420 (chr+0x344) at 0x36E998, each with rcx = [WorldChrMan+0x68]: both calls
// are taken.
constexpr uintptr_t kPassPositionCall = 0x36E98A;  // PTDE 0x00E3F68A (kChrPassOriginSite): mov ecx,[edi+3Ch]
constexpr uintptr_t kPassGroupsCall = 0x36E998;    // PTDE 0x00E3F6B6: call 0x456B70
constexpr uintptr_t kChrGroupsCopy = 0x253420;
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
// Remastered: the streaming update calls 0x3EC540 (HitMan, our floor; PTDE 0xDD1C40) at 0x3CC2AC, which calls 0x3E8A40
// per block (PTDE 0xDD43A0, with HitMan+0x18 the block we stand in), which calls the decision 0x3E9570 at 0x3E8AA2 (rcx
// the block's entry, its block at [entry+8]+0x20; rdx the floor loaded fully; r8d the block we stand in; r9 and two on
// the stack its counts).
constexpr uintptr_t kCollisionCallSite = 0x3E8AA2;  // PTDE 0x00DD43D7: call 0xDD2EE0 (stack: entry, floor, block)
constexpr uintptr_t kCollisionDecide = 0x3E9570;    // PTDE 0x00DD2EE0
// The hero light: the point light the game keeps around the local player (ChrLanternSlot, its light from the floor's
// lantern id, the part's +0xC, 0xDF9960) is attached in each update of the local player only (0xE79770: vt+0xA4 is "is
// the local player", then 0xE05760 with eax = chr+0x2B4, its attach slots, and two variant flags), and a slot nobody
// asks for in a frame goes (the ask, 0x476460 from 0xE05760, sets the slot's 0x8000 bit at +6). Another player's
// character never had one, so the teammate we follow stood in the dark far from us (2026-11-05). While we follow a
// teammate their character is given it every frame, as the game gives ours (the plain light: both variants off); it
// goes by itself when the view ends.
// Remastered: 0x80B880 (rcx ChrAttachSys = chr+0x388, dl light, r8b lantern), as world.cpp's PlayerLights calls it.
constexpr uintptr_t kAttachLantern = 0x80B880;        // PTDE 0x00E05760: eax = chr+0x2B4, stdcall(variant 8, 0x10)
constexpr uintptr_t kChrAttach = 0x388;               // PTDE 0x2B4
constexpr uintptr_t kChrAttachSysVtable = 0x1408DB0;  // PTDE 0x0118FD28
using SetLightFn = void (*)(uintptr_t sys, uint8_t light, uint8_t lantern);
// Remastered: the activation's body is at 0x370130 (its entry and the streaming update's call of it are Arxan's: no
// plain call to take). It asks through 0x31F140 (chr, 1: [chr+0x18]+0x14 = 2; 2: 0) and counts in WorldChrMan+0x1F00
// / +0x1F04 (PTDE +0x136C / +0x1370); a mid-hook at the end of its loop (0x3703FB, r14 = WorldChrMan, also reached
// after the last set) adds the view's asks after the game's.
constexpr uintptr_t kActivationEnd = 0x3703FB;  // PTDE 0x00DE81F0 (kActivationCallSite): call 0xE3E870 (kActivation)
// Remastered: mov eax,[rsp+28h] (FieldArea+0x30, read at 0x36E97B) ; cmp [rbx+0BCh],eax, then jne 0x36EE50.
constexpr uintptr_t kBlockTestSite = 0x36EDF5;  // PTDE 0x00E3F966: mov ecx,[esp+0xA0] ; cmp [esi+0x5C],ecx
constexpr uintptr_t kBlockTestNext = 0x36EDFF;  // the jne
constexpr uint32_t kNoBlock = 0x7FFFFFFF;       // no character's block (chr+0xBC, PTDE +0x5C)

constexpr double kViewDelay = 3.0;      // the death animation plays before the camera moves on
constexpr double kFightOffFor = 1.5;    // the fight counts as over once it has been over this long
constexpr double kHoldLimit = 600.0;
constexpr uint16_t kPadLeft = 0x0004, kPadRight = 0x0008;  // XINPUT_GAMEPAD_DPAD_LEFT / RIGHT

// ---------------------------------------------------------------- state
bool g_installed = false;
bool g_view = false;          // the camera patches are in
uint8_t g_no_tint = 0;        // the picture keeps its colour (our death waits)
uintptr_t g_dispatch = 0;     // the Lua dispatch (redirect_call's original target)
bool g_hold = false;          // our death event is held
bool g_passed = false;        // this death went ahead; it is not held again until we live
double g_hold_since = 0;
double g_fight_off_since = 0;
bool g_rested = false;
std::vector<Teammate> g_team;
std::vector<Teammate> g_targets;  // we invade: the co-op players (the Death Knell's view)
// The view.
uintptr_t g_target = 0;       // the character the camera is to follow (checked again on every camera update)
uint64_t g_target_id = 0;
double g_view_at = 0;
bool g_told_waiting = false;
uintptr_t g_followed = 0;     // what the camera follows this frame instead of us (0 = us)
uintptr_t g_rate_chr = 0;     // the teammate whose update rate we fixed (0 none)
bool g_rate_was_fixed = false;
uintptr_t g_drawn_for = 0;    // the teammate the view's last "drawn from" line was about
const char* g_drawn_why = "";
bool g_drawn_streamed = false;  // and whether that floor added to what is streamed
uintptr_t g_knell_chr = 0;    // the Death Knell's view: the teammate it shows (knell.cpp), 0 none
// The Death Knell's view on a summon sign (knell_point): the camera's target (kCamTargetSite, its w the character's
// own), the sign's map kept loaded and the world drawn from the floor under it, as for a far teammate.
alignas(16) float g_cam_point[4] = {};
volatile LONG g_cam_point_on = 0;
bool g_cam_target_patched = false;
bool g_point_on = false;
float g_point_pos[3] = {};
int g_point_map = -1;
int g_point_floor_map = -1, g_point_floor_index = -1;
uintptr_t g_point_cast_hit = 0;  // the floor found under it by a cast (when its owner's game named none)
double g_point_cast_at = 0;
std::string g_point_why = "-";  // the last "drawn from" reason logged for the sign
bool g_streaming = true;      // SpectateStreaming
bool g_origin_patched = false;
volatile uintptr_t g_pass_origin = 0;  // the character WorldChrMan's pass takes instead of ours (0: ours)
// The followed teammate whose block's characters the view asks for, and whose block counts as ours in the pass's rate
// test and the collision decision (0: none). The same as g_pass_origin while our death waits; the Death Knell's view
// has it with no pass origin (view_extras).
volatile uintptr_t g_view_chr = 0;
// The pass's visibility test is a draw group overlap with that character (0x456B70 copies its chr+0x274, 0x42DB10 /
// 0x42DAA0 test ours against it), not the camera: far from the teammate our own character failed it, and the pass gave
// it rate 5 (its LOD path, vt+0xA0), so it was updated every fifth frame. The camera, which turns by our character's
// input, then barely turned, and the Death Knell's prompt missed the button (2026-11-04: "only worked in the vicinity
// of the player"). Our own rate is fixed at every frame while the pass takes the teammate (as the teammate's is).
uintptr_t g_own_fixed_chr = 0;  // our character whose rate we fixed (0 none)
bool g_own_was_fixed = false;
int g_view_map = -1;          // the followed teammate's map kept loaded for the view (-1 none)
// Their floor, found by a cast (rules::find_floor) where their character never touches the collision: in a map loaded
// for the view, their character had no floor at all (2026-11-04). The character given one, to take it back from when
// the view lets that map go.
uintptr_t g_cast_chr = 0;
double g_cast_at = 0;
const char* g_cast_why = "";
const char* g_give_why = "";  // why the reported floor was last not given (logged once per change)
// The reported floor we last gave and when: when their character's own physics takes another floor back within
// kTakenBackWithin, it touches that collision here (a seam between two maps, both loaded), and the view leaves its floor
// to the physics for kSeamHold unless it has none at all. Both games' floors were right there, and the view and the
// physics took turns every frame for 0.1 s (2026-11-04 22:04:15, New Londo and Darkroot).
uintptr_t g_gave_chr = 0;
uintptr_t g_gave_hit = 0;
double g_gave_at = 0;
double g_seam_until = 0;
uintptr_t g_seam_chr = 0;    // the character the seam hold is for (it holds no other, and ends with the follow)
uintptr_t g_gave_logged = 0;  // the floor the last "given" line was about
constexpr double kTakenBackWithin = 0.5;
constexpr double kSeamHold = 2.0;
constexpr double kCastEvery = 0.2;

double now() { return GetTickCount64() / 1000.0; }

int hp(uintptr_t chr) {
    uint32_t v = 0;
    return read32(chr + kChrHp, &v) ? static_cast<int>(v) : 0;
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
bool player_character(uintptr_t chr) {
    uintptr_t wcm = 0, arr = 0;
    uint32_t n = 0;
    if (!chr || !read_ptr(va(kWorldChrManVar), &wcm) || !wcm || !read32(wcm + kWcmPlayerCount, &n) ||
        !read_ptr(wcm + kWcmPlayers, &arr) || !arr) {
        return false;
    }
    for (uint32_t i = 1; i < n && i < 8; ++i) {
        uintptr_t c = 0;
        if (read_ptr(arr + i * kWcmPlayerSize, &c) && c == chr) return true;
    }
    return false;
}

// Our own character (WorldChrMan's), 0 none.
uintptr_t own_character() {
    uintptr_t wcm = 0, own = 0;
    return read_ptr(va(kWorldChrManVar), &wcm) && wcm && read_ptr(wcm + kWcmOwn, &own) ? own : 0;
}

// The character ChrCam follows this frame: the game's debug choice as before, else our target, else 0 (the game
// then takes the local player).
uintptr_t camera_chr() {
    g_followed = 0;
    uintptr_t dbg = 0, v = 0;
    if (read_ptr(va(kDebugChrVar), &dbg) && dbg && read_ptr(dbg + 0xF0, &v) && v) return v;  // PTDE +0xEC
    const uintptr_t want = g_hold ? g_target : g_knell_chr;
    if (!want || !player_character(want)) return 0;
    g_followed = want;
    return want;
}

using ChrPickFn = uintptr_t (*)(uintptr_t wcm);

// kCamChrSite: GetCameraChr (rcx WorldChrMan), unless camera_chr has the character.
uintptr_t hk_cam_chr(uintptr_t wcm) {
    const uintptr_t chr = camera_chr();
    return chr ? chr : reinterpret_cast<ChrPickFn>(va(kCameraChr))(wcm);
}

// Lock-on while we follow a teammate (PTDE kLockOriginSite, where the reasons are). LockTgtMan's update (0x40B0F0)
// takes the character it looks for targets around from GetCameraChr (kLockOriginCall: the debug "player" or else the
// local player; R15 for the search, [rbp-0x80] for the result). While our death waits and the camera follows a
// teammate, the search starts from them; every path to what the update writes on that character passes
// kLockResultSite, where [rbp-0x80] gets the game's own choice back (its lock flag 0x3222A0 / 0x322230 and the target
// point +0x1B0 stay on our character, as before).
constexpr uintptr_t kLockOriginCall = 0x40B309;  // PTDE 0x00DBAE35: call GetCameraChr (rcx WorldChrMan)
constexpr uintptr_t kLockResultSite = 0x40BC26;  // PTDE 0x00DBC846: cmp byte ptr [r14+0x1430],0 (PTDE [ebx+0x1020])
uintptr_t g_lock_own = 0;   // the game's own choice this frame (the debug "player", else our character)
uintptr_t g_lock_from = 0;  // the teammate the search starts from instead, 0 none
bool g_lock_patched = false;

uintptr_t hk_lock_origin(uintptr_t wcm) {
    const uintptr_t own = reinterpret_cast<ChrPickFn>(va(kCameraChr))(wcm);
    uintptr_t dbg = 0, v = 0, from = 0, ctrl = 0, phys = 0;
    const bool debug = read_ptr(va(kDebugChrVar), &dbg) && dbg && read_ptr(dbg + 0xF0, &v) && v;
    const uintptr_t want = g_hold ? g_target : 0;
    if (!debug && own && want && want != own && player_character(want) && read_ptr(want + 0x68, &ctrl) && ctrl &&
        read_ptr(ctrl + 0x28, &phys) && phys) {  // PTDE [chr+0x28]+0x1C
        from = want;
    }
    g_lock_own = own;
    if (from != g_lock_from) {
        if (from) {
            LOG_INFO("[coop] Spectating: lock-on looks for targets around the followed teammate %llX",
                     static_cast<unsigned long long>(from));
        } else {
            LOG_INFO("[coop] Spectating: lock-on looks for targets around our own character again");
        }
        g_lock_from = from;
    }
    return from ? from : own;
}

void hk_lock_result(Regs& r) {
    if (g_lock_from) write(r.rbp - 0x80, &g_lock_own, sizeof(g_lock_own));
}

// Diagnostics (2026-11-18, invader depth of field): which floor gives the frame's draw parameters, logged when it
// changes. 0xEAF340 reads the floor's MSB part (HitIns+8: the map at +8, the part's index at +0xC, the area at +0xE)
// and its ids at part+0x58 +7..+0xB (lens flare, shadow, depth of field, tone map, tone correction), each made
// area << 8 | id. With no floor (chr+0x29C = 0) it keeps the last ones. chr+0x2A8 set = the floor is held (an event's
// SetFloor, 0xD61A00); a new floor whose +0x46 is clear is not taken (SetFloor 0xE6E580).
// Remastered: 0x2D3970 reads them through the floor's getters (0x3E2340 and the next four, on HitIns+0x10): the param
// row getter 0x51F7C0 (the table at HitIns+0x10, 5, the part's index at HitIns+0x18) and the row's ids at row +
// [row+0x58] + 7..+0xB, the area at HitIns+0x1A; the blends go to the draw state's +0x1B0..+0x1F0 (the depth of field
// +0x1D0). The draw state is the step's [rsi+0x58], which the call hook does not see: its blend is not logged here.
constexpr uintptr_t kPartRow = 0x51F7C0;  // (rcx table, edx 5, r8d index) -> the part's row
using PartRowFn = uintptr_t (*)(uintptr_t table, int kind, int index);

uintptr_t part_row(uintptr_t table, int index) {
    __try {
        return reinterpret_cast<PartRowFn>(va(kPartRow))(table, 5, index);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

void note_draw_floor(uintptr_t chr) {
    static int s_lines = 0;
    static uintptr_t s_key[5] = {~uintptr_t{0}, ~uintptr_t{0}, ~uintptr_t{0}, ~uintptr_t{0}, ~uintptr_t{0}};
    if (s_lines >= 300) return;
    const uintptr_t own = chr ? 0 : own_character();
    const uintptr_t who = chr ? chr : own;
    uintptr_t floor = 0, table = 0, row = 0;
    int16_t index = -1;
    int32_t data = 0;
    uint8_t held = 0, active = 0, area = 0xFF, ids[5] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    if (who) {
        read_ptr(who + kChrFloor, &floor);
        read8(who + kChrFloorHeld, &held);
    }
    if (floor && read8(floor + kHitActive, &active) && read8(floor + kHitArea, &area) &&
        read_ptr(floor + kHitTable, &table) && table && read(floor + kHitPart, &index) && index >= 0) {
        row = part_row(table, index);
        if (row && read(row + 0x58, &data) && data) {
            for (int i = 0; i < 5; ++i) read8(row + data + 7 + i, &ids[i]);
        }
    }
    const uint32_t dof_blend = 0xFFFFFFFFu;  // Remastered: not read (above)
    const uintptr_t key[5] = {who, floor, static_cast<uintptr_t>(held) << 8 | area,
                              static_cast<uintptr_t>(ids[2]) | static_cast<uintptr_t>(ids[3]) << 8 |
                                  static_cast<uintptr_t>(ids[4]) << 16 | static_cast<uintptr_t>(ids[0]) << 24,
                              dof_blend >> 16};
    if (std::memcmp(key, s_key, sizeof(key)) == 0) return;
    std::memcpy(s_key, key, sizeof(key));
    ++s_lines;
    LOG_INFO("[coop] Draw parameters from %s %llX's floor %llX%s: area %d, depth of field row %d (lens flare %d, "
             "shadow %d, tone map %d, tone correction %d), floor held %d, floor active %d; the depth of field "
             "blends from %d to %d%s",
             chr ? (chr == own ? "our character" : "the followed character") : "our character",
             static_cast<unsigned long long>(who), static_cast<unsigned long long>(floor),
             floor ? "" : " (none: the last floor's parameters stay)", area == 0xFF ? -1 : static_cast<int8_t>(area),
             static_cast<int8_t>(ids[2]), static_cast<int8_t>(ids[0]), static_cast<int8_t>(ids[1]),
             static_cast<int8_t>(ids[3]), static_cast<int8_t>(ids[4]), held, active,
             static_cast<int16_t>(dof_blend & 0xFFFF), static_cast<int16_t>(dof_blend >> 16), s_lines == 300 ? " (more changes are not logged)" : "");
}

// The character whose floor gives the frame's draw parameters (kDrawChrSite): the game's debug choice as before, else
// the teammate the camera follows while they have a floor, else 0 (the game then takes the local player, as it did).
uintptr_t draw_chr(uintptr_t debug_chr) {
    if (debug_chr) return debug_chr;
    const uintptr_t want = g_hold ? g_target : g_knell_chr;
    uintptr_t hit = 0;
    uint8_t area = 0;
    const bool floor =
        want && player_character(want) && read_ptr(want + kChrFloor, &hit) && hit && read8(hit + kHitArea, &area);
    const uintptr_t chr = floor ? want : 0;
    // The log notes a change (this runs twice a frame).
    static uintptr_t s_chr = 0;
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

// kDrawChrSite / kDrawChrSite2 (PTDE: mov eax,[esi+0xEC] / mov esi,[esi+0xEC], two stubs): GetCameraChr's choice
// unless draw_chr has the character.
uintptr_t hk_draw_chr(uintptr_t wcm) {
    uintptr_t dbg = 0, debug_chr = 0;
    if (read_ptr(va(kDebugChrVar), &dbg) && dbg) read_ptr(dbg + 0xF0, &debug_chr);
    const uintptr_t chr = draw_chr(debug_chr);
    return chr ? chr : reinterpret_cast<ChrPickFn>(va(kCameraChr))(wcm);
}

// kCamDeadSite: movzx esi,byte ptr [rax+70h] (WorldChrMan's flag, PTDE mov al,[esi+0x40]); jne; mov rcx,rdi. The flag
// reads clear for the character followed (rdi); the jne takes the flags of the test before it, which the hook keeps.
void hk_cam_dead(Regs& r) {
    uint8_t flag = 0;
    read8(r.rax + 0x70, &flag);
    r.rsi = g_followed && r.rdi == g_followed ? 0 : flag;
    if ((r.rflags & 0x40) == 0) {  // ZF clear: the jne goes
        jump_rva(r, kCamDeadJump);
        return;
    }
    r.rcx = r.rdi;
    jump_rva(r, kCamDeadNext);
}

using CopyFn = uintptr_t (*)(uintptr_t chr, float* out);

// The follow camera's target (kCamTargetSite): the summon sign's point for our own character while the Death Knell's
// view shows one, else the character's position as before (its w stays the character's own).
uintptr_t hk_cam_target(uintptr_t chr, float* out) {
    const uintptr_t r = reinterpret_cast<CopyFn>(va(kGetPosition))(chr, out);
    if (g_cam_point_on && out && chr && chr == own_character()) {
        out[0] = g_cam_point[0];
        out[1] = g_cam_point[1];
        out[2] = g_cam_point[2];
    }
    return r;
}

// The character's transform for the camera's matrix (kCamFrameCall): the game's, with the summon sign's point for its
// translation while the view shows a sign and the character is our own.
uintptr_t hk_cam_frame(uintptr_t chr, float* out) {
    const uintptr_t r = reinterpret_cast<CopyFn>(va(kChrTransform))(chr, out);
    if (g_cam_point_on && out && chr && chr == own_character()) {
        out[3] = g_cam_point[0];   // +0x0C
        out[7] = g_cam_point[1];   // +0x1C
        out[11] = g_cam_point[2];  // +0x2C
    }
    return r;
}

using ManipulatorFn = uintptr_t (*)(uintptr_t chr);

// The local player's character's controller, else the one the camera follows (kCamInputFollow / Aim / Back: PTDE's
// three stubs, one call hook here).
uintptr_t hk_cam_input(uintptr_t chr) {
    uintptr_t use = chr;
    if (chr && chr == g_followed) {
        const uintptr_t own = own_character();
        if (own) use = own;
    }
    return reinterpret_cast<ManipulatorFn>(va(kActiveManipulator))(use);
}

using IsDeadFn = uint8_t (*)(uintptr_t entity);

// kDeathTintTest: the je after the call takes al: 0 = alive (no grey).
uint8_t hk_death_tint(uintptr_t entity) {
    const uint8_t dead = reinterpret_cast<IsDeadFn>(va(kIsDead))(entity);
    return dead && g_no_tint ? 0 : dead;
}

// Channel 6 back to nothing, as the map load does (0xEFC77B).
void clear_death_tint() {
    uintptr_t fm = 0;
    if (!read_ptr(va(kFadeManVar), &fm) || !fm) return;
    __try {
        std::memset(ptr<uint8_t>(fm + 0x130), 0, 0x24);  // value, its pair, target, its pair, time
        *ptr<uint8_t>(fm + 0x154) = 0;
        *ptr<uint8_t>(fm + 0x155) = 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// The character WorldChrMan's pass takes for ours (`local`): the followed teammate's while g_pass_origin names one.
uintptr_t pass_origin(uintptr_t local) {
    const uintptr_t chr = g_pass_origin;
    uintptr_t ctrl = 0, phys = 0;
    if (!chr || chr == local || !player_character(chr) || !read_ptr(chr + 0x68, &ctrl) || !ctrl ||
        !read_ptr(ctrl + 0x28, &phys) || !phys) {  // PTDE [chr+0x28]+0x1C
        return local;
    }
    return chr;
}

// The pass's two reads of our character (PTDE one stub at kChrPassOriginSite): its position and its draw groups.
uintptr_t hk_pass_position(uintptr_t local, float* out) {
    return reinterpret_cast<CopyFn>(va(kGetPosition))(pass_origin(local), out);
}

uintptr_t hk_pass_groups(uintptr_t local, float* out) {
    return reinterpret_cast<CopyFn>(va(kChrGroupsCopy))(pass_origin(local), out);
}

// ---------------------------------------------------------------- the enemies around a far teammate
volatile uint32_t g_view_block = kNoBlock;  // their floor's block while the pass takes their character
bool g_block_test = false;                  // the pass's block test is patched (kBlockTestSite)
// The collision decision for the followed teammate's block (kCollisionCallSite).
bool g_collision_patched = false;
volatile uint32_t g_collision_block = kNoBlock;  // their floor's block (kNoBlock: none)
volatile uintptr_t g_collision_floor = 0;        // their floor

// At 0xDD43D7, the call deciding one block's collisions: [esp+4] the block's entry, [esp+8] the floor loaded fully,
// [esp+0xC] the block we stand in. For the followed teammate's block (not ours), theirs.
// Remastered (kCollisionCallSite): rcx the block's entry (its block [entry+8]+0x20, PTDE [entry+4]+0x10), rdx the
// floor, r8d the block we stand in; r9 and the two on the stack are passed on.
using CollisionFn = uint8_t (*)(uintptr_t entry, uintptr_t floor, uint32_t ours, uintptr_t a4, uintptr_t a5,
                                uintptr_t a6);

uint8_t hk_collision_block(uintptr_t entry, uintptr_t floor, uint32_t ours, uintptr_t a4, uintptr_t a5, uintptr_t a6) {
    uintptr_t info = 0;
    uint32_t block = kNoBlock;
    if (read_ptr(entry + 8, &info) && info && read32(info + 0x20, &block) && block == g_collision_block &&
        block != ours) {
        ours = block;  // their block counts as the one we stand in
        const uintptr_t theirs = g_collision_floor;
        if (theirs) floor = theirs;  // and their floor is the one loaded fully
    }
    return reinterpret_cast<CollisionFn>(va(kCollisionDecide))(entry, floor, ours, a4, a5, a6);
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
// Remastered: the same code in the streaming update's plain part: cmp qword [rbx+90h],0 (FieldArea's first extra slot,
// PTDE +0x44; the eight at +0x90..+0xC8, our floor +0x80, PTDE +0x3C), then test r14,r14 (the block count); jle; the
// start-over from the zero mask (0x1C6D3B8, PTDE 0x1378AD4); the extra floors through 0x3CC5B0 (PTDE 0xDE2AE0).
constexpr uintptr_t kStreamResetSite = 0x3CC2F9;  // PTDE 0x00DE802C: test r14,r14; jle 0x3CC31F; lea rcx,[rbp-80h]
constexpr uintptr_t kStreamResetGo = 0x3CC302;    // PTDE 0x00DE8038: after the lea: the start-over goes on
constexpr uintptr_t kStreamResetSkip = 0x3CC31F;  // PTDE 0x00DE8065: the extra floors' loop
volatile LONG g_keep_backread = 0;                // the Death Knell's view is open (set every frame by the view)
bool g_reset_patched = false;

void hk_stream_reset(Regs& r) {
    if (g_keep_backread || static_cast<int64_t>(r.r14) <= 0) {
        jump_rva(r, kStreamResetSkip);
        return;
    }
    r.rcx = r.rbp - 0x80;
    jump_rva(r, kStreamResetGo);
}

// The hero light on the character we follow, for this frame.
void give_lantern(uintptr_t chr) {
    uintptr_t vt = 0;
    if (!chr || !read_ptr(chr + kChrAttach, &vt) || vt != va(kChrAttachSysVtable)) return;
    __try {
        reinterpret_cast<SetLightFn>(va(kAttachLantern))(chr + kChrAttach, 0, 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}
int g_asked_more = 0;                       // characters of their block our rule asked for this frame (the game had not)

// WorldChrMan's character sets: {set, block, WorldBlockChr} at +0xE4, the count at +0xE0; a set is {count, entries of
// 0x20 with the character first}.
// Remastered: the sets at +0x188 (0x18 each: the set, the block at +8, WorldBlockChr at +0x10), the count at +0x180; a
// set is {count, entries at [+8] of 0x38 with the character first} (the pass 0x36E9BE, 0x371062).
constexpr uintptr_t kWcmSets = 0x188;      // PTDE 0xE4
constexpr uintptr_t kWcmSetCount = 0x180;  // PTDE 0xE0
constexpr uintptr_t kWcmSetSize = 0x18;    // PTDE 12
constexpr uintptr_t kSetEntries = 8;       // PTDE 4
constexpr uintptr_t kSetEntrySize = 0x38;  // PTDE 0x20

// The characters of `block` (their set), 0 when the block has none here.
uintptr_t block_set(uintptr_t wcm, uint32_t block) {
    uint32_t n = 0;
    if (!wcm || !read32(wcm + kWcmSetCount, &n) || n > 64) return 0;
    for (uint32_t i = 0; i < n; ++i) {
        uintptr_t set = 0;
        uint32_t b = 0;
        if (read_ptr(wcm + kWcmSets + i * kWcmSetSize, &set) && read32(wcm + kWcmSets + i * kWcmSetSize + 8, &b) &&
            b == block) {
            return set;
        }
    }
    return 0;
}

// A set's entries and count (false when it cannot be read).
bool set_entries(uintptr_t set, uint32_t* count, uintptr_t* arr) {
    return set && read32(set, count) && read_ptr(set + kSetEntries, arr) && *arr;
}

bool overlaps(uintptr_t a, uintptr_t b) {
    for (uintptr_t k = 0; k < 16; k += 4) {
        uint32_t x = 0, y = 0;
        if (read32(a + k, &x) && read32(b + k, &y) && (x & y)) return true;
    }
    return false;
}

// After the game's own asks: the characters of the followed teammate's block whose display groups meet their floor's
// draw groups are asked for, as the game asks for them when their floor is ours (0xE3E870: not one it asks for
// whatever the masks, chr+0x15 / chr+0x54 / its vt+0xA0 and +0xA4, nor one it never asks for, chr+0x14).
void ask_view_block(uintptr_t wcm) {
    g_asked_more = 0;
    const uintptr_t chr = g_view_chr;
    uintptr_t hit = 0, arr = 0;
    uint32_t count = 0;
    uint8_t b = 0xFF;
    if (!chr || !read_ptr(chr + kChrFloor, &hit) || !hit || !read8(hit + kHitBlock, &b) || b >= 64) return;
    const uintptr_t set = block_set(wcm, b);
    if (!set_entries(set, &count, &arr) || count > 4096) return;
    for (uint32_t i = 0; i < count; ++i) {
        uintptr_t c = 0, ent = 0, attached = 0;
        uint32_t ask = 0;
        uint8_t never = 1, always = 1;
        if (!read_ptr(arr + i * kSetEntrySize, &c) || !c || !read8(c + kChrNeverAsked, &never) ||
            !read8(c + kChrAlwaysAsked, &always) || !read_ptr(c + kChrAttached, &attached) ||
            !read_ptr(c + kChrEntity, &ent) || !ent || !read32(ent + kEntAsk, &ask)) {
            continue;
        }
        if (never || always || !attached || ask == 2 || !overlaps(c + kChrDisplayGroups, hit + kHitGroups)) continue;
        *ptr<uint32_t>(ent + kEntAsk) = 2;
        ++g_asked_more;
    }
}

// The end of the activation's loop (kActivationEnd, r14 = WorldChrMan): after the game's own asks.
void hk_activation(Regs& r) {
    const uintptr_t wcm = r.r14;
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
}

// mov ecx,[esp+0xA0] ; cmp [esi+0x5C],ecx: the block the pass counts as ours, or the followed teammate's. The jne after
// it takes ZF.
// Remastered (kBlockTestSite): mov eax,[rsp+28h] ; cmp [rbx+0BCh],eax, done here, then on to the jne.
void hk_block_test(Regs& r) {
    uint32_t ours = 0, theirs = 0;
    read32(r.rsp + 0x28, &ours);
    read32(r.rbx + kChrBlock, &theirs);
    r.rax = ours;
    const bool same = theirs == ours || theirs == g_view_block;
    r.rflags = same ? (r.rflags | 0x40) : (r.rflags & ~uintptr_t{0x40});
    jump_rva(r, kBlockTestNext);
}

// What the characters of the followed teammate's block are doing here, every few seconds while we follow them (the
// log's answer to "the enemies around them are not there").
void view_block_report() {
    static double last = 0;
    static int lines = 0;
    const uintptr_t chr = g_view_chr;
    if (!chr || lines >= 40 || now() - last < 4.0) return;
    last = now();
    uintptr_t wcm = 0, hit = 0, fa = 0, arr = 0;
    uint32_t ours = 0xFFFFFFFF, count = 0;
    uint8_t b = 0xFF, flags = 0;
    if (!read_ptr(va(kWorldChrManVar), &wcm) || !wcm || !read_ptr(chr + kChrFloor, &hit) || !hit ||
        !read8(hit + kHitBlock, &b)) {
        return;
    }
    read8(hit + kHitFlags, &flags);
    if (read_ptr(va(kFieldAreaVar), &fa) && fa) read32(fa + kFieldAreaBlock, &ours);
    const uintptr_t set = block_set(wcm, b);
    ++lines;
    if (!set_entries(set, &count, &arr)) {
        LOG_INFO("[coop] Spectating: the followed teammate's block %u has no characters here (our block %d)", b,
                 static_cast<int>(ours));
        return;
    }
    game::Vec3 them{};
    game::chr_position(chr, &them);
    int alive = 0, active = 0, asked = 0, updated = 0, none = 0, seen = 0, model = 0, meet = 0, close = 0;
    float best = 1e9f;
    uintptr_t best_chr = 0;
    for (uint32_t i = 0; i < count && i < 4096; ++i) {
        uintptr_t c = 0, ent = 0, mdl = 0;
        uint32_t state = 0, ask = 0, hp = 0;
        int32_t rate = 0;
        uint8_t f1fd = 0;
        if (!read_ptr(arr + i * kSetEntrySize, &c) || !c || !read_ptr(c + kChrEntity, &ent) || !ent) continue;
        read32(ent + kEntState, &state);
        read32(ent + kEntAsk, &ask);
        read32(c + kChrHp, &hp);
        read_ptr(c + kChrModel, &mdl);
        read32(c + kChrRate, reinterpret_cast<uint32_t*>(&rate));
        read8(c + kChrRateFlags, &f1fd);
        alive += static_cast<int>(hp) > 0;
        active += state == 2;
        asked += ask == 2;
        updated += rate >= 0;
        none += rate == -1;
        seen += (f1fd & 8) != 0;
        model += mdl != 0;
        meet += overlaps(c + kChrDisplayGroups, hit + kHitGroups);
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
        // Remastered: the floor's physics state through rules::floor_ready (PTDE read HitIns+0x50 == 6 itself).
        uintptr_t ent = 0, loader = 0, floor = 0;
        uint32_t state = 0, ask = 0, loaded = 0xFFFFFFFF;
        int32_t rate = 0;
        read_ptr(best_chr + kChrEntity, &ent);
        if (ent) {
            read32(ent + kEntState, &state);
            read32(ent + kEntAsk, &ask);
        }
        read32(best_chr + kChrRate, reinterpret_cast<uint32_t*>(&rate));
        if (read_ptr(best_chr + kChrLoader, &loader) && loader) read32(loader + kLoaderState, &loaded);
        read_ptr(best_chr + kChrFloor, &floor);
        std::snprintf(nearest, sizeof(nearest),
                      "%.0f m from them: entity %u (asked %u), rate %d, groups %s their floor's, resources %d (6 ready), "
                      "its floor %s",
                      best, state, ask, rate,
                      overlaps(best_chr + kChrDisplayGroups, hit + kHitGroups) ? "meet" : "miss",
                      static_cast<int>(loaded),
                      !floor                      ? "none"
                      : rules::floor_ready(floor) ? "in the physics world"
                                                  : "not in the physics world");
    }
    LOG_INFO("[coop] Spectating: the followed teammate's block %u here (our block %d; their floor streams: %s): %u "
             "characters, %d alive, %d within 40 m; entity active %d, asked for %d (%d by the view's rule this frame), "
             "groups meeting their floor's %d; updated %d, never %d, seen %d, with a model %d; nearest: %s",
             b, static_cast<int>(ours), (flags & 4) ? "yes" : "no", count, alive, close, active, asked, g_asked_more,
             meet, updated, none, seen, model, nearest);
}

// Puts back the update rate of the teammate we stop following (if they are still here) and fixes the new one's.
void fix_rate(uintptr_t chr) {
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
    const uintptr_t me = game::player();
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
    uintptr_t chr;
    bool was_fixed;
};
std::vector<Pinned> g_pinned;
constexpr float kPinReach = 40.0f;
constexpr uint32_t kRegularEnemyTeam = 6;  // chr+0xD8 (PTDE +0x74) (farenemies.cpp's kTeamEnemy)
constexpr size_t kPinMax = 160;

// A character whose rate the Death Knell's view fixed (around the teammate it shows): updated here for the view only.
bool pinned_for_view(uintptr_t chr) {
    return std::any_of(g_pinned.begin(), g_pinned.end(), [chr](const Pinned& q) { return q.chr == chr && !q.was_fixed; });
}

// Whether `chr` is still one of WorldChrMan's characters (one of its blocks' sets): a character of a block that went
// is gone, and nothing may be written to it.
bool in_world(uintptr_t wcm, uintptr_t chr) {
    uint32_t n = 0;
    if (!wcm || !read32(wcm + kWcmSetCount, &n) || n > 64) return false;
    for (uint32_t i = 0; i < n; ++i) {
        uintptr_t set = 0, arr = 0;
        uint32_t count = 0;
        if (!read_ptr(wcm + kWcmSets + i * kWcmSetSize, &set) || !set_entries(set, &count, &arr) || count > 4096) {
            continue;
        }
        for (uint32_t k = 0; k < count; ++k) {
            uintptr_t c = 0;
            if (read_ptr(arr + k * kSetEntrySize, &c) && c == chr) return true;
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
    uintptr_t wcm = 0;
    read_ptr(va(kWorldChrManVar), &wcm);
    std::vector<uintptr_t> want;
    // Drawn in the view: our own character and every active character around it, whichever game moves it (user
    // 2026-11-22: looking back at their body through the view, the kneeling player did not see the enemies attacking it,
    // which the teammate's game shows; the world is drawn from the teammate's floor, whose rooms are not ours).
    uintptr_t shown[96];
    int n_shown = 0;
    const uintptr_t me = game::player();
    game::Vec3 at{};
    uintptr_t hit = 0;
    uint8_t b = 0xFF;
    if (on && wcm && me && game::chr_position(me, &at) && read_ptr(me + kChrFloor, &hit) && hit &&
        read8(hit + kHitBlock, &b) && b < 64) {
        shown[n_shown++] = me;
        const uintptr_t set = block_set(wcm, b);
        uintptr_t arr = 0;
        uint32_t count = 0;
        if (set_entries(set, &count, &arr) && count <= 4096) {
            for (uint32_t i = 0; i < count && want.size() < kPinMax; ++i) {
                uintptr_t c = 0, ent = 0;
                uint32_t state = 0;
                game::Vec3 p{};
                if (!read_ptr(arr + i * kSetEntrySize, &c) || !c || c == me || player_character(c) ||
                    !game::chr_position(c, &p) || !read_ptr(c + kChrEntity, &ent) || !ent ||
                    !read32(ent + kEntState, &state) || state != 2) {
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
                if (!read32(c + kChrHp, &hp) || static_cast<int32_t>(hp) <= 0) continue;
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
    for (const uintptr_t c : want) {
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
        if (me) read32(me + kChrHp, &hp);
        LOG_INFO("[coop] Death Knell: around our own character (%.1f, %.1f, %.1f), our HP %u, %zu enemies of ours kept "
                 "updated every frame:", at.x, at.y, at.z, hp, g_body_pinned.size());
        log_enemies(kBodyReach);
    }
}

void pin_view_rates(uintptr_t chr) {
    uintptr_t wcm = 0;
    read_ptr(va(kWorldChrManVar), &wcm);
    std::vector<uintptr_t> want;
    uintptr_t hit = 0, fa = 0;
    uint32_t ours = kNoBlock;
    uint8_t b = 0xFF;
    game::Vec3 them{};
    if (chr && wcm && read_ptr(chr + kChrFloor, &hit) && hit && read8(hit + kHitBlock, &b) && b < 64 &&
        game::chr_position(chr, &them)) {
        // FieldArea+0x30 (PTDE +0x14): the block we stand in
        if (read_ptr(va(kFieldAreaVar), &fa) && fa) read32(fa + kFieldAreaBlock, &ours);
        const bool theirs = b == ours && farenemies::enabled();  // our block's enemies are farenemies.cpp's
        const uintptr_t set = block_set(wcm, b);
        uintptr_t arr = 0;
        uint32_t count = 0;
        if (set_entries(set, &count, &arr) && count <= 4096) {
            const uintptr_t me = game::player();
            for (uint32_t i = 0; i < count && want.size() < kPinMax; ++i) {
                uintptr_t c = 0;
                game::Vec3 p{};
                uint32_t team = 0;
                if (!read_ptr(arr + i * kSetEntrySize, &c) || !c || c == me || c == chr || player_character(c) ||
                    (theirs && read32(c + kChrTeam, &team) && team == kRegularEnemyTeam) ||
                    !game::chr_position(c, &p)) {
                    continue;
                }
                const float dx = p.x - them.x, dy = p.y - them.y, dz = p.z - them.z;
                if (overlaps(c + kChrDisplayGroups, chr + kChrDrawGroups) ||
                    dx * dx + dy * dy + dz * dz <= kPinReach * kPinReach) {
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
    for (const uintptr_t c : want) {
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
    uintptr_t hit = rules::floor_by_id(g_point_floor_map, g_point_floor_index);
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
    if (!why && g_collision_patched && read8(hit + kHitBlock, &block) && block < 64) {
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
    const uintptr_t want = g_hold ? g_target : g_knell_chr;
    const uintptr_t chr = want && player_character(want) ? want : 0;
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
    const uintptr_t reported =
        mate && mate->floor_map != -1 ? rules::floor_by_id(mate->floor_map, mate->floor_index) : 0;
    if (g_streaming && reported) {
        uintptr_t have = 0;
        uint8_t have_block = 0xFF, their_block = 0xFF;
        read_ptr(chr + kChrFloor, &have);
        const bool other_map = have && read8(have + kHitBlock, &have_block) &&
                               read8(reported + kHitBlock, &their_block) && have_block != their_block;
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
    uintptr_t their_floor = 0;
    uint8_t their_block = 0xFF;
    g_view_block = g_view_chr && g_block_test && read_ptr(chr + kChrFloor, &their_floor) && their_floor &&
                           read8(their_floor + kHitBlock, &their_block) && their_block < 64
                       ? their_block
                       : kNoBlock;
    if (g_view_chr && g_collision_patched && read_ptr(chr + kChrFloor, &their_floor) && their_floor &&
        read8(their_floor + kHitBlock, &their_block) && their_block < 64) {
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

// Remastered: XInputGetState as the game's XINPUT1_3 exports it. The FPS Unlock hides the D-pad from the game's own
// reads while the view is open by hooking its import (D33, knell.cpp); the export is not hooked, so this read still
// sees it (PTDE: xinput_proxy's xinput_get_state). 1167 (ERROR_DEVICE_NOT_CONNECTED) when the library is not there.
DWORD xinput_get_state(DWORD index, void* state) {
    using GetStateFn = DWORD(WINAPI*)(DWORD, void*);
    static GetStateFn fn = nullptr;
    static bool looked = false;
    if (!looked) {
        looked = true;
        HMODULE lib = GetModuleHandleW(L"XINPUT1_3.dll");
        if (!lib) lib = LoadLibraryW(L"XINPUT1_3.dll");
        if (lib) fn = reinterpret_cast<GetStateFn>(GetProcAddress(lib, "XInputGetState"));
    }
    return fn ? fn(index, state) : 1167;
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

bool death_event_passes(int kind, int entity) {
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

// kDeathEventCall: the dispatch, unless our death is held (its result is not used by the caller).
using DispatchFn = uintptr_t (*)(uintptr_t events, int kind, int event, int entity, int extra);

uintptr_t hk_death_event(uintptr_t events, int kind, int event, int entity, int extra) {
    if (!death_event_passes(kind, entity)) return 0;
    return reinterpret_cast<DispatchFn>(g_dispatch)(events, kind, event, entity, extra);
}

}  // namespace

bool remote_ext(const char* line, char* reply, size_t size);  // `kneeltest` (below)

bool install() {
    g_installed =
        redirect_call(kDeathEventCall, kLuaDispatch, reinterpret_cast<const void*>(&hk_death_event), &g_dispatch);
    if (!g_installed) {
        LOG_ERROR("[coop] Spectating: the death event call did not match this build (deaths wait at the respawn instead)");
        return false;
    }
    // movzx esi,byte ptr [rax+70h]; jne 0x234C1F; mov rcx,rdi
    static const uint8_t dead_k[9] = {0x0F, 0xB6, 0x70, 0x70, 0x75, 0x10, 0x48, 0x8B, 0xCF};
    // The input hooks first: the camera never follows a teammate without them.
    const void* input = reinterpret_cast<const void*>(&hk_cam_input);
    g_view = bytes_match(kCamDeadSite, dead_k, sizeof(dead_k)) &&
             redirect_call(kCamInputFollow, kActiveManipulator, input) &&
             redirect_call(kCamInputAim, kActiveManipulator, input) &&
             redirect_call(kCamInputBack, kActiveManipulator, input) &&
             mid_hook(kCamDeadSite, dead_k, sizeof(dead_k), &hk_cam_dead) &&
             redirect_call(kCamChrSite, kCameraChr, reinterpret_cast<const void*>(&hk_cam_chr));
    if (!g_view) LOG_ERROR("[coop] Spectating: the camera code did not match this build (the camera stays on us)");
    // Lock-on from the teammate the camera follows (the result hook first: alone it changes nothing).
    static const uint8_t lock_result_k[8] = {0x41, 0x80, 0xBE, 0x30, 0x14, 0x00, 0x00, 0x00};
    g_lock_patched = g_view && bytes_match(kLockResultSite, lock_result_k, sizeof(lock_result_k)) &&
                     mid_hook(kLockResultSite, lock_result_k, sizeof(lock_result_k), &hk_lock_result) &&
                     redirect_call(kLockOriginCall, kCameraChr, reinterpret_cast<const void*>(&hk_lock_origin));
    if (g_view && !g_lock_patched) {
        LOG_ERROR("[coop] Spectating: the lock-on code did not match this build (lock-on keeps looking around our own "
                  "character)");
    }
    g_cam_target_patched =
        g_view && redirect_call(kCamTargetSite, kGetPosition, reinterpret_cast<const void*>(&hk_cam_target)) &&
        redirect_call(kCamFrameCall, kChrTransform, reinterpret_cast<const void*>(&hk_cam_frame));
    if (g_view && !g_cam_target_patched) {
        LOG_ERROR("[coop] Spectating: the follow camera's target read did not match this build (the Death Knell's view "
                  "keeps the camera on us for a summon sign)");
    }
    const void* draw = reinterpret_cast<const void*>(&hk_draw_chr);
    const bool look = g_view && redirect_call(kDrawChrSite, kCameraChr, draw) &&
                      redirect_call(kDrawChrSite2, kCameraChr, draw);
    if (g_view && !look) {
        LOG_ERROR("[coop] Spectating: the draw parameter pick did not match this build (a far teammate's area keeps "
                  "our colour grading)");
    }
    if (!redirect_call(kDeathTintTest, kIsDead, reinterpret_cast<const void*>(&hk_death_tint))) {
        LOG_ERROR("[coop] Spectating: the death tint test did not match this build (the picture greys while spectating)");
    }
    g_origin_patched =
        g_view && redirect_call(kPassPositionCall, kGetPosition, reinterpret_cast<const void*>(&hk_pass_position)) &&
        redirect_call(kPassGroupsCall, kChrGroupsCopy, reinterpret_cast<const void*>(&hk_pass_groups));
    if (g_view && !g_origin_patched) {
        LOG_ERROR("[coop] Spectating: the character update pass did not match this build (the characters around a far "
                  "teammate stay as seen from us)");
    }
    // The enemies around a far teammate: their block's characters asked for after the game's asks, and their block
    // counted as ours by the pass.
    // mov r15,[rsp+138h]; mov r13,[rsp+130h] (the activation, after its loop)
    static const uint8_t activation_k[16] = {0x4C, 0x8B, 0xBC, 0x24, 0x38, 0x01, 0x00, 0x00,
                                             0x4C, 0x8B, 0xAC, 0x24, 0x30, 0x01, 0x00, 0x00};
    // mov eax,[rsp+28h]; cmp [rbx+0BCh],eax
    static const uint8_t block_k[10] = {0x8B, 0x44, 0x24, 0x28, 0x39, 0x83, 0xBC, 0x00, 0x00, 0x00};
    if (g_origin_patched) {
        const bool asks = mid_hook(kActivationEnd, activation_k, sizeof(activation_k), &hk_activation);
        g_block_test = mid_hook(kBlockTestSite, block_k, sizeof(block_k), &hk_block_test);
        g_collision_patched =
            redirect_call(kCollisionCallSite, kCollisionDecide, reinterpret_cast<const void*>(&hk_collision_block));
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
    // test r14,r14; jle 0x3CC31F; lea rcx,[rbp-80h]
    static const uint8_t reset_k[9] = {0x4D, 0x85, 0xF6, 0x7E, 0x21, 0x48, 0x8D, 0x4D, 0x80};
    g_reset_patched = mid_hook(kStreamResetSite, reset_k, sizeof(reset_k), &hk_stream_reset);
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
uintptr_t g_test_hit = 0;
double g_test_cast_at = 0;
volatile LONG g_test_new = 0;

// RemoteControl `enemies R`: every character within R m of us in the log (position, distance, HP, team, rate, entity
// state and ask, whose manipulator moves it, animation), for the same question.
// Remastered: whose manipulator moves a character is told by the active one's class (GetActiveManipulator's choice,
// ChrCtrl+0x298 else +0x88; PTDE compared chr+0x2C with +0x410 and +0x414); its animation's time and the body's air,
// held and ground bytes (PTDE ChrCtrl+0x14 -> +0x18, ChrCtrl+0x1C -> +0x1CC / +0x1CF / +0x32) are not mapped and not
// logged.
constexpr uintptr_t kComManipulatorVtable = 0x132E788;      // RTTI ComManipulator
constexpr uintptr_t kNetworkManipulatorVtable = 0x132ECB0;  // PTDE 0x0118DDEC
constexpr uintptr_t kNetAiManipulatorVtable = 0x132E9F0;    // RTTI NetAIManipulator

void log_enemies(float reach) {
    uintptr_t wcm = 0;
    uint32_t n = 0;
    game::Vec3 me{};
    const uintptr_t self = game::player();
    if (!read_ptr(va(kWorldChrManVar), &wcm) || !wcm || !self || !game::chr_position(self, &me) ||
        !read32(wcm + kWcmSetCount, &n) || n > 64) {
        LOG_INFO("[coop] enemies: no player");
        return;
    }
    int listed = 0;
    for (uint32_t s = 0; s < n; ++s) {
        uintptr_t set = 0, arr = 0;
        uint32_t count = 0;
        if (!read_ptr(wcm + kWcmSets + s * kWcmSetSize, &set) || !set_entries(set, &count, &arr) || count > 4096) {
            continue;
        }
        for (uint32_t k = 0; k < count; ++k) {
            uintptr_t c = 0, ent = 0, ctrl = 0, manip = 0, mvt = 0;
            uint32_t state = 0, ask = 0, hp = 0, team = 0;
            int anim = -1;
            int32_t rate = 0;
            uint8_t fixed = 0;
            game::Vec3 p{};
            if (!read_ptr(arr + k * kSetEntrySize, &c) || !c || c == self || !game::chr_position(c, &p)) continue;
            const float dx = p.x - me.x, dy = p.y - me.y, dz = p.z - me.z;
            const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (d > reach) continue;
            if (read_ptr(c + kChrEntity, &ent) && ent) {
                read32(ent + kEntState, &state);
                read32(ent + kEntAsk, &ask);
            }
            read32(c + kChrHp, &hp);
            read32(c + kChrTeam, &team);
            read32(c + kChrRate, reinterpret_cast<uint32_t*>(&rate));
            read8(c + kChrRateFlags, &fixed);
            if (read_ptr(c + 0x68, &ctrl) && ctrl) {
                anim = game::chr_action(c);
                if (!read_ptr(ctrl + 0x298, &manip) || !manip) read_ptr(ctrl + 0x88, &manip);
                if (manip) read_ptr(manip, &mvt);
            }
            const char* by = !mvt                                   ? "other"
                             : mvt == va(kComManipulatorVtable)     ? "our AI"
                             : mvt == va(kNetworkManipulatorVtable) ||
                                       mvt == va(kNetAiManipulatorVtable)
                                 ? "the network"
                                 : "other";
            LOG_INFO("[coop] enemies: %llX at (%.1f, %.1f, %.1f) %.1f m, hp %d, team %u, rate %d%s, entity %u ask %u, "
                     "moved by %s, anim %d",
                     static_cast<unsigned long long>(c), p.x, p.y, p.z, d, static_cast<int>(hp), team, rate,
                     (fixed & 1) ? " fixed" : "", state, ask, by, anim);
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
        const uintptr_t me = game::player();
        visible::set_hidden(hide == 1 && me ? &me : nullptr, hide == 1 && me ? 1 : 0);
        LOG_INFO("[coop] kneelhide %s (%llX)", hide == 1 ? "on" : "off", static_cast<unsigned long long>(me));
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
        LOG_INFO("[coop] kneeltest: the floor under (%.1f, %.1f, %.1f): %llX", g_test_pos[0], g_test_pos[1],
                 g_test_pos[2], static_cast<unsigned long long>(g_test_hit));
    }
    if (!g_test_hit) return;
    bool streamed = false;
    const char* why = (mode & 1) ? rules::draw_from_hit(g_test_hit, (mode & 2) != 0, &streamed) : nullptr;
    g_keep_backread = (mode & 4) ? 1 : 0;
    if (mode & 8) pin_body_rates(true);  // 8: the view's handling of our own surroundings (rates, drawn)
    static double last = 0;
    if (now() - last >= 5.0) {
        last = now();
        LOG_INFO("[coop] kneeltest: mode %ld, floor %llX, %s%s", mode, static_cast<unsigned long long>(g_test_hit),
                 why ? why : "drawn from it",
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
bool view_pinned(uintptr_t chr) { return chr && pinned_for_view(chr); }

bool installed() { return g_installed; }

const std::vector<Teammate>& teammates() { return g_team; }

const std::vector<Teammate>& targets() { return g_targets; }

void knell_view(uintptr_t chr) {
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
