// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#include "motion.h"

// Remastered port of src/coop/motion.cpp (FOUNDATION.md): the same rules, structure and comments; what the x64 game
// forces is changed and its PTDE value kept in a comment. Addresses and offsets: ds1sc-re/remastered-port/
// map-world.md. Not ported: the gait patches (D14: Remastered reports gait natively) and our PadManipulator's stick
// and dash button (not mapped).

#include "game.h"
#include "hook.h"
#include "log.h"
#include "players.h"
#include "rules.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <cmath>
#include <cstddef>
#include <cstring>
#include <map>

namespace coop::motion {

namespace {

// ---------------------------------------------------------------- gait
// NetworkManipulator move (0xE1E6A0): the gait class is in al at 0xE1E935, before the 0.2 s hysteresis
// (+0x2C0 timer, +0x2C4 current class). The stub keeps the replaced load of the timer and swaps al for the
// sender's gait when that player reported one. The hysteresis is one-sided: a class with movement is taken only once
// 0.2 s have passed since the last change, but a stand (al 0: this frame's step toward the last received position
// under 0.01 m/s) is taken at once. Until 2026-11-21 the stub left a stand alone, so one frame without a step (the
// copy at the last received position before the next one came) stood the copy for at least 0.2 s: with a Steam Deck
// guest walking slowly the host's copy walked in bursts with pauses (user report: on the host's screen, not on the
// Deck's; the host at a far higher frame rate has many more frames between two of the Deck's updates). Now a frame
// without a step keeps the gait the sender reports (walk, run or sprint): the step's direction is zero then, so the
// copy is handed no movement for that frame, but its class stays and the next step moves it at once. Only the
// sender's own report (stand) stands the copy; a player with no report keeps the game's guess. The class becomes the
// stick the character is given (0.5 walk, 1.0 run) and, for a sprint, the dash flag +0x1E4: the copy is driven as if
// its player held the stick and the dash button. Invaders and the players they invade report theirs too (1.4.0; until
// then invasions were left to the guess). With no gait reported (a player of an older version, or a report gone stale)
// the game's own guess decides: its run from 2.6 m/s instead of the game's 2 (kRunSite), its sprint from Remastered's 4.5
// m/s instead of the game's 6. A player walks at up to 2.2 m/s, jogs at 4.0 and sprints at 5.15 (the 2026-11-02
// evening test, where the speeds over 6 were rolls), so at 6 no sprint would ever show. (The afternoon's build tried
// 6, from a jog thought to reach 5.3 that was the end of a sprint.)
// Remastered (D14, D69): the move is 0x395DB0 (NetworkManipulator slot 40). Its class is the one the sender's own
// game reports in the player-state packet ([[manipulator+0x270]+0x18], read by 0x504780: 0 stand, 1 walk, 2 run, 3
// sprint; any other value falls to the game's guess with Remastered's own lines, 2.0 m/s at 0x395E37 and 4.5 at
// 0x395E48), and a PTDE player's gait reaches that field through the cross layer (D37): the report and the guess's
// lines are native and not patched. PTC's two fixes of 2026-11-21 are not native and are mid-hooks here: the
// zero-step hold of gait_stub (PTDE 0xE1E935) at 0x395E64, where al holds the class before the 0.2 s hysteresis
// (+0x2E0 timer, +0x2E4 current class), and walk_stick_stub (PTDE 0xE1E99E) at 0x395EBA, below.
constexpr uintptr_t kGaitSite = 0x395E64;  // PTDE 0x00E1E935: movss xmm0, dword ptr [rbx+2E0h]  (8 bytes)
static const uint8_t kGaitCode[8] = {0xF3, 0x0F, 0x10, 0x83, 0xE0, 0x02, 0x00, 0x00};
constexpr uintptr_t kSampleClass = 0x18;   // [manipulator+0x270]: the sender's reported class
constexpr uintptr_t kNetworkManipulatorVtable = 0x132ECB0;  // PTDE 0x0118DDEC
// A character's own manipulator: ChrCtrl+0x88 (PTDE +0x54; the ChrCtrl update 0x37C2AB takes +0x298, else +0x88, as
// PTDE 0xE36940 takes +0x244, else +0x54), a NetworkManipulator for another player's character.
constexpr uintptr_t kCtrlManipulator = 0x88;

struct GaitEntry {
    uintptr_t manipulator = 0;
    int32_t gait = -1;  // -1 none (Remastered: the hooks read the reported class itself)
};
// One for each other player (players::kMaxPlayers - 1); gait_stub's loop counts to the same (g_gait_entries).
constexpr int kGaitEntries = players::kMaxPlayers - 1;
GaitEntry g_gaits[kGaitEntries];
int32_t g_gait_entries = kGaitEntries;
// The walk's stick (2026-11-21). For a walk the move hands the copy a stick of 0.5 (0xE1E99E, the class 1 case of the
// jump table at 0xE1EDAC; run and sprint 1.0). A character's walk is not one speed: past the stick's dead zone the
// smallest tilts walk slower (measured at the Undead Burg bridge with a pad: 1.09 m/s at |stick| 0.004, 1.27 at 0.025,
// 1.61 from 0.046 on, whatever the tilt up to a run; heavier characters and a raised shield slower still: a Steam Deck
// player's slowest walk was 0.3 m/s), so a slow walker's copy walked at the full walk, caught up with the last
// received position, stood (the guess's speed under 0.01) and walked again: on the other screen it walked in bursts
// with pauses (user report 2026-11-21). Each player now also sends its stick's tilt (the PadManipulator's move vector
// +0x10, its length), and the copy's walk gets that same tilt, so its walk is as fast as the sender's own; unknown
// (an older version) keeps the 0.5.
// Remastered: the class 1 case at 0x395EBA loads the 0.5 into xmm3 (the jump table at 0x395EA2); the hook loads the
// sender's tilt instead and goes on after the load, at 0x395EC2.
constexpr uintptr_t kWalkStickSite = 0x395EBA;  // PTDE 0x00E1E99E: movss xmm3, dword ptr [0.5]  (8 bytes)
static const uint8_t kWalkStickCode[8] = {0xF3, 0x0F, 0x10, 0x1D, 0xA6, 0xFD, 0x27, 0x01};
constexpr uintptr_t kWalkStickNext = 0x395EC2;
alignas(4) float g_walk_sticks[kGaitEntries];
const bool g_walk_sticks_set = [] {
    for (float& s : g_walk_sticks) s = 0.5f;
    return true;
}();

void hk_walk_stick(Regs& r) {
    float stick = 0.5f;
    for (int i = 0; i < g_gait_entries; ++i) {
        if (g_gaits[i].manipulator == r.rbx) {
            stick = g_walk_sticks[i];
            break;
        }
    }
    r.xmm3 = Xmm{};  // movss from memory clears the other lanes
    r.xmm3.f32[0] = stick;
    jump_rva(r, kWalkStickNext);
}

// (Remastered: the sprint and run lines are the game's own, 4.5 and 2.0 m/s; PTDE's 6.0 and 2.0 were patched to 4.5
// and 2.6.)

volatile LONG g_zero_step_holds = 0;  // frames a step-less copy kept its sender's gait (for the log)

// gait_stub's zero-step hold (PTDE 0xE1E935, 2026-11-21): a frame without a step (al 0) keeps the walk, run or sprint
// its sender reports; a reported stand, or no report (a class past 3, the game's guess), is left to the game.
void hk_gait(Regs& r) {
    if ((r.rax & 0xFF) != 0) return;
    uintptr_t sample = 0;
    uint8_t cls = 0;
    if (!read_ptr(r.rbx + 0x270, &sample) || !sample || !read8(sample + kSampleClass, &cls) || cls < 1 || cls > 3) {
        return;
    }
    r.rax = (r.rax & ~uintptr_t{0xFF}) | cls;
    InterlockedIncrement(&g_zero_step_holds);
}

// Our own gait: the horizontal speed (smoothed over about 0.12 s), and whether the character really sprints. The
// PadManipulator's dash flag (+0x1E4, set at 0xE17FE3) only says the button has been held a moment: with no stamina
// left the character jogs on with it held, and once the button was held again during the regeneration it jogged until
// there was stamina. Each such jog went out as a sprint (dash and over 3.2 m/s), and the other games, which drive the
// copy with the dash flag, played the sprint at a jog's speed until the button was let go (2026-11-02). The character
// itself knows: its walk animation controller ([ChrCtrl+0x164], WalkAnim_Twist for a player) answers vtable +0x20
// (0xE0DC40: the walk state is the dash state), which the stamina drain asks every frame (0xE80AA8) before it takes
// a point off. The walk and run come from the speed: a walk goes up to 2.2 m/s and a jog runs at 4.0. The line was
// 2.2, the top of a walk, and a full walk switched between walking and running on the other screens several times a
// second (2026-11-02 evening); then 3 m/s, but a heavy player's jog (over half the equip load, the fat roll) runs at
// 3.0 m/s, right on it, and went walk, run, walk every 0.2 to 0.7 s: on the other screens their character walked at
// half the stick part of the time ("half slow-walking, half walking", 2026-11-06). It is 2.6 m/s now, with a margin
// (a run stays a run down to 2.4), between a walk's 2.2 and a heavy jog's 3.0.
// Remastered: the walk controller is [ChrCtrl+0x1A8] (PTDE +0x164; the character update asks it at 0x31FD4E, the
// stamina rule), the dash test its vtable +0x40 (PTDE +0x20).
constexpr uintptr_t kWalkAnimTwistDash = 0x3A5D40;  // PTDE 0x00E0DC40 (rcx = the controller, al)
constexpr uintptr_t kChrCtrlWalk = 0x1A8;            // PTDE 0x164
constexpr double kRunFrom = 2.6;
constexpr double kRunUntil = 2.4;
LARGE_INTEGER g_freq{};
LARGE_INTEGER g_prev_t{};
game::Vec3 g_prev_pos{};
bool g_have_prev = false;
double g_speed = 0;
Gait g_local = kStand;
double g_stick = 0;  // the length of our PadManipulator's move vector (+0x10) this frame

// 1 sprinting, 0 not, -1 the test is not there (another walk controller): then the dash flag and the speed decide.
int sprinting(uintptr_t chr) {
    uintptr_t ctrl = 0, walk = 0, vt = 0, fn = 0;
    if (!read_ptr(chr + 0x68, &ctrl) || !ctrl || !read_ptr(ctrl + kChrCtrlWalk, &walk) || !walk ||
        !read_ptr(walk, &vt) || !vt || !read_ptr(vt + 0x40, &fn) || fn != va(kWalkAnimTwistDash)) {
        return -1;
    }
    bool r = false;
    __try {
        r = reinterpret_cast<bool (*)(uintptr_t)>(fn)(walk);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
    return r ? 1 : 0;
}

// The speeds each gait of ours reached, for the log (what the game's own guess on the other side sees): the fastest
// (a roll counts as a run) and the time-weighted mean.
struct GaitSpeeds {
    double peak[4] = {};
    double sum[4] = {};   // speed x time
    double time[4] = {};  // time in each gait
    double since = 0;
    double last = 0;
};
GaitSpeeds g_gait_speeds;

// ---------------------------------------------------------------- event animations
// ChrIns event animation: 0xE69590 starts one (esi = character, edi = animation, stdcall(loop)); it asks the
// controller for the two animation slots, keeps their handles at +0xFC/+0x104 and the request at [+0x10]+4
// (animation) and +8 (loop). 0xE69470 stops it (edi = character): both slots are cancelled, the handles and
// the request are cleared and the animation state goes back to normal.
// Remastered: the start is two functions, the same but for the controller's two slot ids: 0x32C130 (0x19 and 0xA;
// PTDE's 0x18 and 0xA) for the game's own callers, and 0x32C200 (0x1E and 0xD) for the scripts' (the entity
// natives, PTDE 0xD71A06 and 0xD71A80, which called 0xE69590). Both take rcx = character, edx = animation, r8b =
// loop, and keep the handles at +0x16C/+0x174 (PTDE +0xFC/+0x104) and the request at [+0x20]+4 and +8 (PTDE
// [+0x10]). The stop, 0x32C2D0 (rcx = character), is an Arxan thunk into its obfuscated section: its five calls in
// plain code are redirected instead (D67), one of them (0x37E42C) decrypted by Arxan at start (the file holds other
// bytes there).
constexpr uintptr_t kEventAnimStart = 0x32C130;        // PTDE 0x00E69590
constexpr uintptr_t kEventAnimStartScript = 0x32C200;  // (no PTDE twin: 0xE69590 again)
constexpr uintptr_t kEventAnimStop = 0x32C2D0;         // PTDE 0x00E69470
constexpr uintptr_t kStopCall0 = 0x32D28E;  // the stop's calls (rcx = character)
constexpr uintptr_t kStopCall1 = 0x37E42C;  // (decrypted at start: the file holds other bytes)
constexpr uintptr_t kStopCall2 = 0x480C00;  // StopLoopAnimation's (0x480B60; PTDE 0xD6C47C)
constexpr uintptr_t kStopCall3 = 0x4E0A75;
constexpr uintptr_t kStopCall4 = 0x4E0EC0;
using StartFn = uintptr_t (*)(uintptr_t chr, int anim, uint8_t loop);
using StopFn = uintptr_t (*)(uintptr_t chr);
// Remastered Seamless Co-op's list: kindle, first light, sit down / sitting loop / stand up (three sets),
// bonfire warp, and the ceremonies of the bonfire menu.
constexpr int kSyncedAnims[] = {7697, 7698, 7699, 7700, 7701, 7702, 7710, 7711, 7712, 7720,
                                7721, 7722, 7725, 7895, 7896, 7897, 7898, 7905, 7913};
void* g_anim_start_orig = nullptr;
void* g_anim_script_orig = nullptr;  // the scripts' start (Remastered)
int g_stop_sites = 0;                // the stop's call sites redirected
bool g_replaying = false;
std::vector<Anim> g_pending;
bool g_enabled = true;      // [SeamlessCoop] BonfireAnimations
// The Death Knell's arrivals (knell.cpp): the living player's rise (6950), the summoned phantom's (6951) and the
// Warrior of Sunlight's (6952, "Praise the Sun"). Passed on only when the Knell starts one (send_knell_arrival). And
// the price's stagger, and the bell's knockdown that takes the player at the choice (6060).
constexpr int kKnellAnims[] = {6950, 6951, 6952, 2010, 6060};
int g_knell_send = 0;
ULONGLONG g_knell_send_at = 0;

bool knell_anim(int anim) {
    for (int a : kKnellAnims) {
        if (a == anim) return true;
    }
    return false;
}
bool g_local_open = false;  // a synced animation of ours was passed on and not stopped since
int g_local_loop = 0;       // the synced animation we are looping (0 none)

// The game may start an animation from its loading thread (a character being rebuilt), so the list is guarded.
SRWLOCK g_pending_lock = SRWLOCK_INIT;
// Which of the two starts the game last used for an animation (Remastered: 1 the scripts', 0 its own), so another
// player's animation is played the way this game plays it; under g_pending_lock.
std::map<int, uint8_t> g_start_kind;

void queue(const Anim& a) {
    AcquireSRWLockExclusive(&g_pending_lock);
    if (g_pending.size() < 32) g_pending.push_back(a);
    ReleaseSRWLockExclusive(&g_pending_lock);
}

void note_anim_start(uintptr_t chr, int anim, uint32_t loop, uint8_t kind) {
    if (chr && !g_replaying) {
        AcquireSRWLockExclusive(&g_pending_lock);
        if (g_start_kind.size() < 512 || g_start_kind.count(anim)) g_start_kind[anim] = kind;
        ReleaseSRWLockExclusive(&g_pending_lock);
    }
    if (chr && !g_replaying && chr != game::player()) rules::note_event_anim(chr, anim, (loop & 0xFF) != 0);
    if (g_replaying || !chr || chr != game::player()) return;
    const bool looped = (loop & 0xFF) != 0;
    // The Death Knell's arrival and its price are the knell's, not a bonfire's: shown to the others whatever
    // BonfireAnimations says.
    if (anim == g_knell_send && knell_anim(anim) && GetTickCount64() - g_knell_send_at < 2000) {
        g_knell_send = 0;
        queue(Anim{0, anim, static_cast<uint8_t>(looped ? 1 : 0)});
        return;
    }
    if (!g_enabled) return;
    if (!synced_anim(anim)) {
        // Something else replaces our ceremony: the others let go of it too.
        if (g_local_open) queue(Anim{1, 0, 0});
        g_local_open = false;
        g_local_loop = 0;
        return;
    }
    g_local_open = true;
    g_local_loop = looped ? anim : 0;
    queue(Anim{0, anim, static_cast<uint8_t>(looped ? 1 : 0)});
}

void note_anim_stop(uintptr_t chr) {
    if (g_replaying || !g_enabled || !chr || chr != game::player()) return;
    g_local_loop = 0;
    if (!g_local_open) return;
    g_local_open = false;
    queue(Anim{1, 0, 0});
}

// PTDE's callers passed the arguments in registers of their own (link-time code generation) and its stubs put every
// register back; Remastered's x64 callers keep to the standard convention, so the hooks are plain functions.
uintptr_t hk_anim_start(uintptr_t chr, int anim, uint8_t loop) {
    note_anim_start(chr, anim, loop, 0);
    return reinterpret_cast<StartFn>(g_anim_start_orig)(chr, anim, loop);
}

uintptr_t hk_anim_start_script(uintptr_t chr, int anim, uint8_t loop) {
    note_anim_start(chr, anim, loop, 1);
    return reinterpret_cast<StartFn>(g_anim_script_orig)(chr, anim, loop);
}

// In place of the calls to the stop (the thunk itself is Arxan's).
uintptr_t hk_anim_stop(uintptr_t chr) {
    note_anim_stop(chr);
    return reinterpret_cast<StopFn>(va(kEventAnimStop))(chr);
}

}  // namespace

bool synced_anim(int anim) {
    for (int a : kSyncedAnims) {
        if (a == anim) return true;
    }
    return false;
}

bool install() {
    int failed = 0;
    // (Remastered: the sprint and run lines are not patched; see the gait notes above.)
    if (!mid_hook(kGaitSite, kGaitCode, sizeof(kGaitCode), &hk_gait)) ++failed;
    if (!mid_hook(kWalkStickSite, kWalkStickCode, sizeof(kWalkStickCode), &hk_walk_stick)) ++failed;
    {
        // mov [rsp+10h],rbx ; mov [rsp+18h],rsi ; push rdi (both starts)
        static const uint8_t k[11] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57};
        g_anim_start_orig = detour(kEventAnimStart, k, sizeof(k), reinterpret_cast<void*>(&hk_anim_start));
        g_anim_script_orig =
            detour(kEventAnimStartScript, k, sizeof(k), reinterpret_cast<void*>(&hk_anim_start_script));
        if (!g_anim_start_orig || !g_anim_script_orig) ++failed;
        g_stop_sites = 0;
        if (redirect_call(kStopCall0, kEventAnimStop, reinterpret_cast<void*>(&hk_anim_stop))) ++g_stop_sites;
        if (redirect_call(kStopCall1, kEventAnimStop, reinterpret_cast<void*>(&hk_anim_stop))) ++g_stop_sites;
        if (redirect_call(kStopCall2, kEventAnimStop, reinterpret_cast<void*>(&hk_anim_stop))) ++g_stop_sites;
        if (redirect_call(kStopCall3, kEventAnimStop, reinterpret_cast<void*>(&hk_anim_stop))) ++g_stop_sites;
        if (redirect_call(kStopCall4, kEventAnimStop, reinterpret_cast<void*>(&hk_anim_stop))) ++g_stop_sites;
        if (g_stop_sites < 5) {
            LOG_ERROR("[coop] Event animations: %d of the stop's 5 call sites matched this build", g_stop_sites);
        }
        if (g_stop_sites == 0) ++failed;
    }
    QueryPerformanceFrequency(&g_freq);
    if (failed) LOG_ERROR("[coop] %d motion sync patch(es) did not match this build", failed);
    return failed == 0;
}

Gait local_gait() {
    const uintptr_t me = game::player();
    game::Vec3 pos{};
    if (!me || game::loading() || !game::position(&pos, nullptr)) {
        g_have_prev = false;
        g_speed = 0;
        // No character: whatever ceremony it was in is over.
        g_local_open = false;
        g_local_loop = 0;
        return g_local = kStand;
    }
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    if (g_have_prev) {
        const double dt = static_cast<double>(t.QuadPart - g_prev_t.QuadPart) / static_cast<double>(g_freq.QuadPart);
        if (dt > 0.0005 && dt < 0.5) {
            const double dx = pos.x - g_prev_pos.x, dz = pos.z - g_prev_pos.z;
            const double v = std::sqrt(dx * dx + dz * dz) / dt;
            if (v < 30.0) g_speed += (v - g_speed) * (1.0 - std::exp(-dt / 0.12));  // larger: a warp
        }
    }
    g_prev_t = t;
    g_prev_pos = pos;
    g_have_prev = true;
    uint8_t dash = 0;
    g_stick = 0;
    // Remastered: the PadManipulator ([ChrCtrl+0x88], game::manipulator) keeps PTDE's offsets, read 2026-12-02 while
    // keys were held: the dash flag +0x1E4 is 1 only while the dash button is held (0 standing, running and after),
    // and the move vector +0x10 (x, y, z) has length 1 at a run (W: -0.50, 0, 0.87; S: 0.58, 0, -0.81), 0 standing.
    constexpr uintptr_t kPadDash = 0x1E4, kPadMove = 0x10;
    if (const uintptr_t pad = game::manipulator(me)) {
        read8(pad + kPadDash, &dash);
        float v[3] = {};
        if (read32(pad + kPadMove, reinterpret_cast<uint32_t*>(&v[0])) &&
            read32(pad + kPadMove + 4, reinterpret_cast<uint32_t*>(&v[1])) &&
            read32(pad + kPadMove + 8, reinterpret_cast<uint32_t*>(&v[2]))) {
            const double len = std::sqrt(double(v[0]) * v[0] + double(v[1]) * v[1] + double(v[2]) * v[2]);
            if (len == len && len <= 1.5) g_stick = len;
        }
    }
    const int real = sprinting(me);
    Gait g = kWalk;
    // Standing under 0.3 m/s, unless the stick is pushed and the character moves at all: the slowest walks (a Steam
    // Deck player's at 0.3 m/s) went walk, stand, walk several times a second on the line (2026-11-21).
    if (g_speed < 0.3 && !(g_stick > 0.001 && g_speed > 0.08)) {
        g = kStand;
    } else if (real == 1 ? g_speed > kRunFrom : real < 0 && dash && g_speed > 4.5) {
        g = kSprint;
    } else if (g_speed > (g_local >= kRun ? kRunUntil : kRunFrom)) {
        g = kRun;
    }
    if (g != g_local) {
        static int lines = 0;
        if (++lines <= 120) {
            LOG_INFO("[coop] gait me %d (%.2f m/s, stick %.3f, dash button %d, sprinting %s)", g, g_speed, g_stick, dash,
                     real == 1 ? "yes" : real == 0 ? "no" : "unknown");
        }
    }
    // Every 60 s of moving: the mean and the fastest of each gait (without our report, the other side's guess runs
    // from 3 m/s and sprints from 4.5).
    const double now_s = static_cast<double>(t.QuadPart) / static_cast<double>(g_freq.QuadPart);
    if (g_gait_speeds.since == 0) g_gait_speeds.since = g_gait_speeds.last = now_s;
    if (g > kStand && g_speed > g_gait_speeds.peak[g]) g_gait_speeds.peak[g] = g_speed;
    if (const double step = now_s - g_gait_speeds.last; g > kStand && step > 0 && step < 0.5) {
        g_gait_speeds.sum[g] += g_speed * step;
        g_gait_speeds.time[g] += step;
    }
    g_gait_speeds.last = now_s;
    if (now_s - g_gait_speeds.since >= 60.0) {
        static int lines = 0;
        const GaitSpeeds& s = g_gait_speeds;
        auto mean = [&s](int i) { return s.time[i] > 0 ? s.sum[i] / s.time[i] : 0.0; };
        if ((s.peak[kWalk] > 0 || s.peak[kRun] > 0 || s.peak[kSprint] > 0) && ++lines <= 30) {
            LOG_INFO("[coop] Our speeds, last 60 s (mean / fastest): walk %.2f / %.2f m/s over %.0f s, run %.2f / %.2f "
                     "over %.0f s, sprint %.2f / %.2f over %.0f s", mean(kWalk), s.peak[kWalk], s.time[kWalk],
                     mean(kRun), s.peak[kRun], s.time[kRun], mean(kSprint), s.peak[kSprint], s.time[kSprint]);
        }
        g_gait_speeds = GaitSpeeds{};
        g_gait_speeds.since = g_gait_speeds.last = now_s;
    }
    return g_local = g;
}

std::vector<Anim> take_local_anims() {
    std::vector<Anim> out;
    AcquireSRWLockExclusive(&g_pending_lock);
    out.swap(g_pending);
    ReleaseSRWLockExclusive(&g_pending_lock);
    return out;
}

uint8_t local_walk_stick() {
    if (g_stick <= 0.0) return 0;
    const double v = g_stick * kWalkStickScale;
    return v >= 255.0 ? 255 : v < 1.0 ? 1 : static_cast<uint8_t>(v + 0.5);
}

void set_remote_gait(uintptr_t chr, Gait gait, int walk_stick) {
    // Remastered: the manipulator from ChrCtrl+0x88 (game::manipulator is not mapped yet).
    uintptr_t ctrl = 0, m = 0, vt = 0;
    if (!chr || !read_ptr(chr + 0x68, &ctrl) || !ctrl || !read_ptr(ctrl + kCtrlManipulator, &m) || !m ||
        !read_ptr(m, &vt) || vt != va(kNetworkManipulatorVtable)) {
        return;
    }
    // 255 (or unknown): the full walk's 0.5; else the sender's own tilt.
    const float stick = walk_stick > 0 && walk_stick < 255 ? static_cast<float>(walk_stick / kWalkStickScale) : 0.5f;
    int free_slot = -1;
    for (int i = 0; i < kGaitEntries; ++i) {
        if (g_gaits[i].manipulator == m) {
            g_gaits[i].gait = gait;
            g_walk_sticks[i] = stick;
            return;
        }
        if (free_slot < 0 && g_gaits[i].manipulator == 0) free_slot = i;
    }
    if (free_slot >= 0) {
        g_gaits[free_slot].gait = gait;
        g_gaits[free_slot].manipulator = m;
        g_walk_sticks[free_slot] = stick;
    }
}

void clear_remote_gaits() {
    for (int i = 0; i < kGaitEntries; ++i) {
        g_gaits[i].manipulator = 0;
        g_gaits[i].gait = -1;
        g_walk_sticks[i] = 0.5f;
    }
    // Every 10 s: how often a copy had no step while its player moved (each one a stand of 0.2 s or more before).
    static ULONGLONG last = 0;
    static int lines = 0;
    const ULONGLONG now = GetTickCount64();
    if (now - last >= 10000) {
        last = now;
        const LONG n = g_zero_step_holds;  // the gait stub runs on this thread too (the move, game thread)
        g_zero_step_holds = 0;
        if (n > 0 && ++lines <= 60) {
            LOG_INFO("[coop] Other players' characters: %ld frame(s) in the last 10 s without a step while their player "
                     "walked or ran; they kept the gait (the game would have stood them for 0.2 s or more)", n);
        }
    }
}

int local_loop_anim() { return g_enabled ? g_local_loop : 0; }

bool knell_arrival_anim(int anim) { return knell_anim(anim); }

double knell_anim_seconds(int anim) {
    switch (anim) {
        case 6951: return 4.55;
        case 6952: return 5.4;
        case 6950: return 2.15;
        default: return 1.5;  // 2010, the price's stagger
    }
}

void send_knell_arrival(int anim) {
    g_knell_send = anim;
    g_knell_send_at = GetTickCount64();
}

void send_knell_hold(bool on) { queue(Anim{static_cast<uint8_t>(on ? kHold : kRelease), 0, 0}); }

// The speed a character's animation set (ChrCtrl+0x14) runs at: its update (0xD98A50, from the ChrCtrl update
// 0xE368C0) multiplies the frame's time by +0x64 when that is not 1, else by +0x48 (both 1 when it is made,
// 0xD98FC0), before it moves each animation's time on (the 0x60-byte records from +4, their time at +0x14; the TAE
// events and the Havok controls follow that time). With +0x64 at 0 the pose, the TAE and the action they drive stand
// still; the character is otherwise as it was (hits land, its physics runs). The value before is put back.
// Remastered: the set is ChrCtrl+0x18, its update 0x435AA0 (from the ChrCtrl update 0x37C250, slot 30 as in PTDE),
// the override +0xA8 and the base speed +0x78 (records of 0x78 bytes from [+8]).
constexpr uintptr_t kChrCtrl = 0x68, kCtrlAnimSet = 0x18, kSetSpeedOverride = 0xA8;  // PTDE 0x28, 0x14, 0x64
struct Held {
    uintptr_t chr;
    float was;
};
std::vector<Held> g_held;

bool write_float(uintptr_t addr, float v) {
    __try {
        *ptr<float>(addr) = v;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

bool hold_anims(uintptr_t chr, bool on) {
    uintptr_t ctrl = 0, set = 0;
    uint32_t bits = 0;
    if (!chr || !read_ptr(chr + kChrCtrl, &ctrl) || ctrl < 0x10000 || !read_ptr(ctrl + kCtrlAnimSet, &set) ||
        set < 0x10000 || !read32(set + kSetSpeedOverride, &bits)) {
        return false;
    }
    float speed = 0.0f;
    std::memcpy(&speed, &bits, 4);
    size_t at = g_held.size();
    for (size_t i = 0; i < g_held.size(); ++i) {
        if (g_held[i].chr == chr) at = i;
    }
    if (on) {
        if (at == g_held.size()) g_held.push_back(Held{chr, speed > 0.0f ? speed : 1.0f});
        return write_float(set + kSetSpeedOverride, 0.0f);
    }
    const float was = at < g_held.size() ? g_held[at].was : 1.0f;
    if (at < g_held.size()) g_held.erase(g_held.begin() + static_cast<std::ptrdiff_t>(at));
    return write_float(set + kSetSpeedOverride, was);
}

bool anims_held(uintptr_t chr) {
    uintptr_t ctrl = 0, set = 0;
    uint32_t speed = 0;
    return chr && read_ptr(chr + kChrCtrl, &ctrl) && ctrl >= 0x10000 && read_ptr(ctrl + kCtrlAnimSet, &set) &&
           set >= 0x10000 && read32(set + kSetSpeedOverride, &speed) && speed == 0;
}

void forget_held() { g_held.clear(); }

void set_bonfire_animations(bool on) { g_enabled = on; }

bool play_remote_anim(uintptr_t chr, const Anim& a) {
    // A stop is always carried out: it only ever puts a character back to normal.
    if (!chr || chr == game::player() || (!g_enabled && a.kind == 0 && !knell_anim(a.anim))) return false;
    if (a.kind == 0 && !synced_anim(a.anim) && !knell_anim(a.anim)) return false;
    // The functions need the character's controller and its animation object (Remastered +0x68, +0x20, HP +0x3E8;
    // PTDE +0x28, +0x10, +0x2D4).
    uintptr_t ctrl = 0, request = 0;
    uint32_t hp = 0;
    if (!read_ptr(chr + 0x68, &ctrl) || ctrl < 0x10000 || !read_ptr(chr + 0x20, &request) || request < 0x10000 ||
        !read32(chr + 0x3E8, &hp) || static_cast<int>(hp) <= 0) {
        return false;
    }
    const int anim = a.anim;
    const uint8_t looped = a.loop ? 1 : 0;
    // The start this game uses for that animation (the scripts' for one it has seen started that way).
    uint8_t kind = 0;
    AcquireSRWLockExclusive(&g_pending_lock);
    if (const auto it = g_start_kind.find(anim); it != g_start_kind.end()) kind = it->second;
    ReleaseSRWLockExclusive(&g_pending_lock);
    void* const start = kind ? g_anim_script_orig : g_anim_start_orig;
    if (!start || (a.kind != 0 && !g_stop_sites)) return false;
    bool done = true;
    g_replaying = true;
    __try {
        if (a.kind == 0) {
            reinterpret_cast<StartFn>(start)(chr, anim, looped);
        } else {
            reinterpret_cast<StopFn>(va(kEventAnimStop))(chr);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LOG_ERROR("[coop] Event animation %d on another player's character failed", anim);
        done = false;
    }
    g_replaying = false;
    return done;
}

// The event animation slot's handle (+0x16C/+0x170; PTDE +0xFC/+0x100: the start writes it, 0x32C3F0 and 0x32C4FC
// test it as PTDE 0xE67509 does) and the pair it holds when there is none (PTDE 0x012E0C64/0x012E0C68). (0x32C100
// tests the next slot, +0x17C/+0x180, PTDE +0x10C/+0x110.)
constexpr uintptr_t kHandle = 0x16C;      // PTDE 0xFC
constexpr uintptr_t kNoHandle = 0x1A2BC90;  // PTDE 0x012E0C64

int held_event_anim(uintptr_t chr) {
    uintptr_t request = 0;
    uint32_t anim = 0, h0 = 0, h1 = 0, none0 = 0, none1 = 0;
    if (!chr || !read32(chr + kHandle, &h0) || !read32(chr + kHandle + 4, &h1) || !read32(va(kNoHandle), &none0) ||
        !read32(va(kNoHandle + 4), &none1) || (h0 == none0 && h1 == none1)) {
        return 0;
    }
    if (!read_ptr(chr + 0x20, &request) || request < 0x10000 || !read32(request + 4, &anim)) return -1;
    const int id = static_cast<int>(anim);
    return id > 0 ? id : -1;
}

int remote_open_anim(uintptr_t chr) {
    // The slot handle at +0x16C/+0x170 is the pair at 0x1A2BC90/0x1A2BC94 when there is none (PTDE +0xFC/+0x100,
    // 0x12E0C64/0x12E0C68).
    uintptr_t request = 0;
    uint32_t anim = 0, h0 = 0, h1 = 0, none0 = 0, none1 = 0;
    if (!chr || !read32(chr + kHandle, &h0) || !read32(chr + kHandle + 4, &h1) || !read32(va(kNoHandle), &none0) ||
        !read32(va(kNoHandle + 4), &none1) || (h0 == none0 && h1 == none1)) {
        return 0;
    }
    if (!read_ptr(chr + 0x20, &request) || request < 0x10000 || !read32(request + 4, &anim)) return 0;
    const int id = static_cast<int>(anim);
    return (id >= 0 && synced_anim(id)) ? id : 0;
}

int remote_loop_anim(uintptr_t chr) {
    uintptr_t request = 0;
    uint32_t anim = 0;
    uint8_t loop = 0;
    if (!chr || !read_ptr(chr + 0x20, &request) || request < 0x10000 || !read32(request + 4, &anim) ||
        !read8(request + 8, &loop)) {
        return 0;
    }
    const int id = static_cast<int>(anim);
    return (loop && id >= 0 && synced_anim(id)) ? id : 0;
}

}  // namespace coop::motion
