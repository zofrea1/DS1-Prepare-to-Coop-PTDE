// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
//
// Remastered: the pull databases (pulldb.h). PTDE's games pass messages to each other as node packets (slot 1
// 0xBDDF30, kind 0); Remastered's FrpgNetBloodMessageDb (FrpgNetManImp [0x1C8A9A0] + 0xB58; PTDE [0x137E204] + 0xB40)
// sent its own to FromSoftware's server and asked the server for others' (online-extras-design.md section 3):
//  * Writing one: the message menu's YES (0x6892A0) sets its write request (MenuMan [0x1C88D98] +0x2D4 = 1, menu
//    request 0xA9), and the menu's event condition (FrpgEventConditionBloodMenu, 0x4C8770) then calls the write for
//    the player (0x35CD50: a text chosen, MenuMan +0x8B4, a place found, [0x1C74E08]+0xBF0; then 0x797900; PTDE
//    0xE50930 -> 0xBDE240). The game adds that condition when the menu opens (0x688710 -> 0x486C00 -> 0x49AB30,
//    its timeout 300 s) only while it is online (GameMan +0xB7D, 0x2CB0E0, cutoff.cpp): offline nothing ever called
//    the write (xplay21f), so that test is NOPed. The write refuses while FrpgNetManImp +8 (online) is clear,
//    which it always is here (D64: the game runs offline, cutoff.cpp), and while +0x9EB or +0x9E9 is 1: the marks
//    0x77C1B0 sets once a connection the game had is lost (PTDE +0x9DF, +0x9DD). All three are the connection, which
//    is Prepare to Co-op's here, so the gate jumps past them (c587362 skipped only the first, and the write still
//    did nothing in xplay21e). 0x7979A0 then keeps the write request (0x50 bytes) in the database's own list (+0x40,
//    at most +0x70 = 6, the oldest dropped) and 0x797CD0 makes its item, adds it (0x797660) and places it
//    (0x795740) at once: none of that waits for the server's answer, which only gives the item its server id (+0x40).
//  * Registering it: 0x797CD0 has the item's register request built by 0x79D670 (item, &job) while the item has no
//    server id (+0x40), and queues the job (0x1410DF4B0 skips a null one). The builder is detoured to build none:
//    nothing goes to FromSoftware's server. Our own messages are read from the own list instead (own_messages).
//  * Others' messages: every +0xD0 s (param 0x23 +0x54, else 120 s; 0x7975E0) the game asks the server for a list
//    (0x79A450 -> 0x79A5B0, only while connected) with per-area counts (0x79B220: param +0xB8 "best" 3, +0xBC 2,
//    an area's cap +0xC0 10, the reply's total +0x50 40; an area that already has messages asks for fewer, to its
//    cap). The areas: the one we are in ([0x1C8B038] +0x154, which 0x7F6510 copies from [[0x1C77E50] +0x68] +0x358
//    only while online, else 0) and those of [[0x1C8B038] +0x28] +0x398, at most 8. Its ids are those the map's
//    collisions carry in the MSB (type data +0x38: seven in m10_01, 101000 to 101210; 0x414EC0 tests 151000, one of
//    m15_01's), so a map holds several. An area's count (0x7977A0) is every item whose +0x44 is that area, ours too:
//    our write's request takes the area we are in (+0x3C, 0x797BC0) and its item keeps it (0x79CCF0). Each message
//    of the reply goes in through 0x7984E0 (db, record): the game's own checks (0x7985F0: an author, an id, a map, a
//    finite place; 0x79CF10: the place's range), its item, the same-author-and-id merge and the drop of our own
//    (0x797660), and its placement when its map is loaded. Its list keeps +0x38 (0x80): the update 0x796E80 drops
//    others' oldest above it, to 0x60.
//  * Placing others' messages when their map loads: 0x7994E0 (db, block) places every item of the block's map while
//    FrpgNetManImp +8 is set (and +0x9EB, +0x9E9 are not 1), else only our own; offline, others' messages vanished
//    once their map was left and loaded again. The same three tests go there (a jump past them).
//  * Rating: reading a message keeps it for the rating menu (0x799960) and a rating goes to the server by the item's
//    server id (0x799C70, 0x79A830); both only while connected, so ratings stay off here (not carried).
// Here the linked games' messages are kept (as the server kept them) and handed to 0x7984E0 at the game's interval,
// with the game's counts for each area they were written in (the area behind each, pullitems.h), the one we stand in
// first; a writer's list of its own ends the keeping of one it erased (messages_listed), as its erase (0x798040 ->
// 0x79D760) took it off the server. Nothing else ends it: the server kept a player's messages while the player was
// offline, and the bloodstains and curse statues kept here stay the same way (D84, the user's U2 of 2026-12-04; the
// Grok review's async #1, which would have stopped them once their writer's link went, is not done).
// FrpgNetBloodStainDb (FrpgNetManImp + 0xB60, ctor 0x79DF20; PTDE [0x137E204] + 0xB44):
//  * Our own: at a death 0x79EF80 makes the item (0x79F040 -> 0x79F220: 0x7A1540, its replay compressed by
//    0x7A18A0), adds it to the items (0x79F340 -> 0x79ECD0) and keeps it in the own list (+0x40; the one before moves
//    to +0x58), then has its register request built (0x7A2380, called at 0x79F194). 0x79EF80 refuses on the same
//    three connection tests as the message write: the gate jumps past them. The builder is detoured to build none.
//  * Others': every +0xBC s (param 0x23 +0x64) the update (0x79E440) asks the server for a list while connected
//    (0x7A0320 -> 0x7A0A30: param +0x60, 8, an area, +0x5C, 0x20, in all), and each record of the reply becomes an
//    item (0x7A1610: the node packet's first 0x2C bytes, two server ids, the replay's size and compressed size, the
//    compressed replay at +0x3C) added by 0x79ECD0 (the game's check 0x7A1BE0, the same-author-and-id merge). The
//    update keeps +0x38 (0x20) of them, the oldest others' dropped (+0x57), and puts the ones of our map near us
//    in the placed list (+0x70) with no connection test.
//  * Touched: 0x79FAD0 finds the stain among the placed ones (refused on the three tests: a jump past them); one
//    with its replay is read (0x7A22F0: inflated into 0x400 bytes by 0x79FD70 -> 0x7A1A00, played), one without
//    asks the server for it (GetDeadingGhost, 0x7A25D0, detoured to build none).
// Ours go out with the replay inflated by the game (0x7A1A00) and turned into PTDE's form; the linked games' come in
// as records at the list interval, with the game's counts for each area (the one we stand in first), their replay in
// Remastered's form (pullitems.h).
// FrpgNetWanderingGhostDb (FrpgNetManImp + 0xB50, ctor 0x7915C0; PTDE [0x137E204] + 0xB3C):
//  * Our own: every +0x50 s (25) the ghost manager's update (0x420060), while no quick match runs (0x7F7A60: the
//    QuickMatchManager's state, as in lists_open), has the replay recorder's last seconds made into a replay (as a
//    bloodstain's: 0x367D80, the look 0x761F70, the name) and hands it (0x791E40) to 0x792190, which makes the item
//    (0x793760: author FrpgNetManImp +0xA08, all zero offline; id 0x77E7C0; the map and place we are at; +0x40 the
//    seconds it lasts, the database's +0x38, 40; +0x44 its plays, +0x3C, 8), compresses the replay (0x7939E0,
//    deflate), marks it taken (+0x54) and adds it (0x791BE0), then has its upload built (the call of 0x794070 at
//    0x7922C6: GhostBroker's RequestCreateGhostData). That call goes to a builder of no job.
//  * Others': while connected (0x7F7A30) the update (0x791840 -> 0x792910) asks for a list (RequestGetGhostDataList)
//    and each entry of the reply (0x792FD0; none while the database's +0x49 is set) whose header passes 0x792B20 (an
//    author, an id, a map, a finite place and seconds) becomes an item from its 0x40-byte header and compressed
//    replay (0x793820) added by 0x791BE0 (refused outside the place range or beyond the database's seconds; the same
//    author and id merged). Every 6 to 18 s (+0x78, +0x7C) the ghost manager plays (0x791D40 -> 0x791F00) an untaken
//    one near us in our map, the one with the fewest seconds left (inflated by 0x793B30, then taken), with no
//    connection test. The update drops an item once its seconds or plays are spent.
//  * The list request (0x792A30 -> 0x792F00, every +0x80 s: param +0x80, 0x792490) has one entry: the area we stand
//    in ([0x1C8B038] +0x154), param +0x6C of them, +0x68 in all.
// Ours go out with the replay inflated by the game and turned into PTDE's form; the linked games' go into the list
// as they come (a ghost lasts 40 s) when they have no area, else at the list interval while we stand in their area,
// their replay in Remastered's form.
// FrpgNetSpiritualStatueDb (FrpgNetManImp + 0xB70, ctor 0x7A5B30; PTDE [0x137E204] + 0xB4C), the curse statues:
//  * Our own: a death by the curse (0x48A5A0: the death's curse byte set) has 0x7A8480 -> 0x7A6F40 make a record
//    (0x7A70F0, 0x50 bytes: the node packet's 0x30, pullitems.h, author FrpgNetManImp +0xA08, all zero offline; +0x30
//    a type, +0x40 its item) with no connection test, keep it in the own list (+0x48; one of the same type before it
//    moves to +0x58, 0x7A74F0), add its item marked own (0x7A7200: +0x45, never runs out), and have its register
//    request built (0x7AAC80, called at 0x7A7028, held at +0xE8). That call goes to a builder of no job.
//  * Others': the statues ride in the bloodstain lists. While connected (0x7F7A30) the update (0x7A6190 -> 0x7A9400)
//    has a job ask for one every 120 s (the float at 0x12CCC84, 0x7A5D22) with one entry ([0x1C8B038] +0x154, 8) and
//    +0x38 (0x40) in all (0x7A9C50), and the reply (0x7A9AC0) takes the entries of type 6: each header (0x38 bytes: the
//    node packet's 0x30 and two server words) checked (0x7A7670: an author, an id, a map, a finite place in range, a
//    finite facing, +0x2C below 2), its item made (0x7AA480, 0x50 bytes, +0x40 its 300 s) and added (0x7A6610: the same
//    author and id merged away). The update drops a linked game's statue when its seconds are spent and keeps at most
//    +0x38.
// Here the linked games' statues are kept (as the server kept them) and handed over as the reply's entries at the
// game's interval, 8 a round, those of the area we stand in (one with no area: of any map, the map we are in first).
// All four list requests wait while the game's gate (0x7F7A30) is shut: no quick match, an area we stand in
// (lists_open).
#include "pulldb.h"

#include "game.h"
#include "hook.h"
#include "log.h"
#include "steam.h"
#include "../../shared/pullitems.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <map>
#include <random>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace coop::pulldb {
namespace {

using pullitems::kMessageSize;

constexpr uintptr_t kNetDbsVar = 0x1C8A9A0;  // FrpgNetManImp (PTDE [0x0137E204])
constexpr uintptr_t kNetMapAt = 0xA20;       // its current map (0x0CCD80 reads it), -1 while none
constexpr uintptr_t kMessageDbAt = 0xB58;    // FrpgNetBloodMessageDb (PTDE +0xB40)

// The message database (ctor 0x796960): its lists are std::lists, the field the head node's pointer, a node's value
// at +0x10.
constexpr uintptr_t kMsgItemsHead = 0x28;  // the items (FrpgNetBloodMessageDbItem, 0x58 bytes)
constexpr uintptr_t kMsgItemsCap = 0x38;   // u32: the items kept (0x80)
constexpr uintptr_t kMsgOwnHead = 0x48;    // our write requests (0x50 bytes; 0x797BC0)
constexpr uintptr_t kMsgListEvery = 0xD0;  // float: seconds between list requests
// An item: +0x08 author (16), +0x18 id, +0x20 map, +0x44 its area (0x79CCF0, 0x79CDC0), +0x4C flags (2 ours, 4
// dropped).
constexpr uintptr_t kItemAuthor = 0x08, kItemId = 0x18, kItemMap = 0x20, kItemArea = 0x44, kItemFlags = 0x4C;
constexpr uint32_t kItemOurs = 2;
// A write request: +0x00 author (FrpgNetManImp +0xA08, all zero offline), +0x10 id (0x77E7C0), +0x18 map, +0x1C u32,
// +0x20 place, +0x2C facing, +0x30 template, +0x32 word, +0x34 / +0x36 ratings, +0x3C the area we stood in
// (0x797BC0: [0x1C8B038] +0x154, 0 offline).
using pullitems::kRequestRead;
constexpr uintptr_t kRequestArea = 0x3C;
// The server's record of a message (0x7984E0, 0x79CDC0): PTDE's 0x34 bytes, then +0x34 u32 its server id (item
// +0x40) and +0x38 u32 its server area (item +0x44, which the list request counts by): here the area that came behind
// it (pullitems.h), 0 for none.
constexpr size_t kRecordSize = 0x3C;
constexpr size_t kRecordAreaAt = 0x38;
// The area of the floor we stand on, where 0x7F6510 copies [0x1C8B038] +0x154 from while online: PlayerIns +0x358
// (SetFloor 0x326B50: the floor collision's hit +0x1C; PTDE has none, its +0x284 is +0x354's twin).
constexpr uintptr_t kPlayerFloorArea = 0x358;

// The write's connection tests (rcx = FrpgNetManImp): cmp byte [rcx+8], 0 ; jz 0x797968 (refused) ; cmp byte
// [rcx+9EBh], 1 ; jz 0x797968 ; cmp byte [rcx+9E9h], 1 ; jz 0x797968. The first becomes jmp 0x797926 (the write).
constexpr uintptr_t kMessageGate = 0x79790E;
static const uint8_t kMessageGateCode[24] = {0x80, 0x79, 0x08, 0x00, 0x74, 0x54, 0x80, 0xB9, 0xEB, 0x09, 0x00, 0x00,
                                             0x01, 0x74, 0x4B, 0x80, 0xB9, 0xE9, 0x09, 0x00, 0x00, 0x01, 0x74, 0x42};
static const uint8_t kMessageGateHead[2] = {0x80, 0x79};
static const uint8_t kMessageGateJmp[2] = {0xEB, 0x16};
// The message menu's write condition, added when the menu opens (rbx = the event manager [0x1C7B1B0]): call 0x2CB0E0
// (online) ; test al, al ; jz 0x486C40 (no condition). The jz becomes two NOPs: the condition is added offline too.
// 0x486C00 adds this one condition only (its one call, 0x49AB30, builds FrpgEventConditionBloodMenu, 0x4C8700), so no
// other menu's offline behaviour changes. Its two callers: 0x688710's tail (which opens the message menu, 0x12,
// itself; called from 0x6BC660's first choice, 0x35A300's case 5 and a debug menu's command in 0x720100) and a player
// chunk at 0x361C8B. 0x49AB30's other caller, 0x482F10, builds its own and has no online test.
constexpr uintptr_t kMessageFlow = 0x486C09;
static const uint8_t kMessageFlowCode[9] = {0xE8, 0xD2, 0x44, 0xE4, 0xFF, 0x84, 0xC0, 0x74, 0x2E};
constexpr uintptr_t kMessageFlowTest = 0x486C10;  // the jz
static const uint8_t kMessageFlowHead[2] = {0x74, 0x2E};
static const uint8_t kMessageFlowNops[2] = {0x90, 0x90};
// The map-load placement's (r14 = FrpgNetManImp): cmp byte [r14+8], 0 ; jz 0x79956C (our own only) ; cmp byte
// [r14+9EBh], 1 ; jz 0x79956C ; cmp byte [r14+9E9h], 1 ; jnz 0x799575 (all). The first becomes jmp 0x799575.
constexpr uintptr_t kMessageLoadPlace = 0x799551;
static const uint8_t kMessageLoadPlaceCode[27] = {0x41, 0x80, 0x7E, 0x08, 0x00, 0x74, 0x14, 0x41, 0x80,
                                                  0xBE, 0xEB, 0x09, 0x00, 0x00, 0x01, 0x74, 0x0A, 0x41,
                                                  0x80, 0xBE, 0xE9, 0x09, 0x00, 0x00, 0x01, 0x75, 0x09};
static const uint8_t kMessageLoadPlaceHead[2] = {0x41, 0x80};
static const uint8_t kMessageLoadPlaceJmp[2] = {0xEB, 0x22};
// FrpgNetManImp's connection state, logged when it changes: +8 online, +0x9E9 and +0x9EB the lost-connection marks.
constexpr uintptr_t kNetOnlineAt = 0x8, kNetLostAt = 0x9E9, kNetLostToo = 0x9EB;
// The register request's builder: mov r11, rsp ; push rbx ; sub rsp, 0C0h ; mov qword [rsp+28h], -2
constexpr uintptr_t kMessageRegister = 0x79D670;
static const uint8_t kMessageRegisterCode[20] = {0x4C, 0x8B, 0xDC, 0x53, 0x48, 0x81, 0xEC, 0xC0, 0x00, 0x00,
                                                 0x00, 0x48, 0xC7, 0x44, 0x24, 0x28, 0xFE, 0xFF, 0xFF, 0xFF};
// A server record into the list: (db, record).
constexpr uintptr_t kMessageAdd = 0x7984E0;
// Param 0x23 (NetworkParam, one row), as 0x5322D0(0x23, 0) finds it: the param table [0x1C7E000], 0x48 bytes an
// entry (+0x10 its count, +0x18 its resource), the resource's +0x38 its file, whose first row's data is at +[file+0x34].
constexpr uintptr_t kParamTable = 0x1C7E000;
constexpr uintptr_t kNetworkParam = 0x23;
constexpr uintptr_t kParamListBest = 0xB8, kParamListMore = 0xBC, kParamAreaCap = 0xC0;  // floats: 3, 2, 10
constexpr uintptr_t kParamListTotal = 0x50;                                               // int: 40

// The object 0x7F6510 keeps ([0x1C8B038]): +0x20 QuickMatchManager (the arena's quick match; PTDE has none), whose
// +0xD0 is its state: 0 IDLE, 1 MATCHING, 2 STARTED, 3 CANCEL_IN_PROGRESS (the names at 0x141A26150).
constexpr uintptr_t kNetMgrVar = 0x1C8B038;
constexpr uintptr_t kQuickMatchAt = 0x20, kQuickMatchState = 0xD0;
constexpr double kEmptyRetry = 10.0;  // a list with nothing kept for it waits for the links this long, not a round
bool g_ghosts_off = false;            // the ghost upload's call did not match this build: no ghosts carried
bool g_statues_off = false;           // the statue register's call did not match this build: no statues carried

constexpr uintptr_t kStainDbAt = 0xB60;  // FrpgNetBloodStainDb (PTDE +0xB44)
constexpr uintptr_t kStainItemsHead = 0x28, kStainItemsCap = 0x38, kStainOwnHead = 0x48, kStainListEvery = 0xBC;
// An item (FrpgNetBloodStainDbItem, 0x70 bytes): +0x08 author (16), +0x18 id, +0x20 map, +0x24 / +0x28 server ids,
// +0x2C place, +0x38 facing, +0x3C the replay's size, +0x40 its compressed size, +0x48 the compressed replay, +0x57
// dropped. A record (0x7A1610): +0x00 the node packet's first 0x2C bytes, +0x2C / +0x30 server ids, +0x34 the
// replay's size, +0x38 its compressed size, +0x3C the compressed replay.
constexpr uintptr_t kStainAuthor = 0x08, kStainId = 0x18, kStainMap = 0x20, kStainPlace = 0x2C, kStainRaw = 0x3C,
                    kStainDropped = 0x57;
constexpr size_t kStainItemSize = 0x70;
constexpr size_t kStainRecordRawAt = 0x34, kStainRecordSizeAt = 0x38, kStainRecordHead = 0x3C;
constexpr uintptr_t kParamStainArea = 0x60, kParamStainTotal = 0x5C;  // ints: 8, 0x20
constexpr size_t kStainsKept = 64;  // the linked games' stains kept for our lists (the server's part)
// The write and the touch: the same three connection tests as the message write's, from the same jump on.
constexpr uintptr_t kStainGate = 0x79EF8E;  // jz 0x79EFE4 three times; past them 0x79EFA6
static const uint8_t kStainGateCode[24] = {0x80, 0x79, 0x08, 0x00, 0x74, 0x50, 0x80, 0xB9, 0xEB, 0x09, 0x00, 0x00,
                                           0x01, 0x74, 0x47, 0x80, 0xB9, 0xE9, 0x09, 0x00, 0x00, 0x01, 0x74, 0x3E};
constexpr uintptr_t kStainTouch = 0x79FAD7;  // jz 0x79FB28 three times; past them 0x79FAEF
static const uint8_t kStainTouchCode[24] = {0x80, 0x79, 0x08, 0x00, 0x74, 0x4B, 0x80, 0xB9, 0xEB, 0x09, 0x00, 0x00,
                                            0x01, 0x74, 0x42, 0x80, 0xB9, 0xE9, 0x09, 0x00, 0x00, 0x01, 0x74, 0x39};
// The register request's builder: push rbx ; sub rsp, 80h ; mov qword [rsp+28h], -2
constexpr uintptr_t kStainRegister = 0x7A2380;
static const uint8_t kStainRegisterCode[18] = {0x40, 0x53, 0x48, 0x81, 0xEC, 0x80, 0x00, 0x00, 0x00,
                                               0x48, 0xC7, 0x44, 0x24, 0x28, 0xFE, 0xFF, 0xFF, 0xFF};
// The replay request's builder: mov r11, rsp ; push rbx ; sub rsp, 110h ; mov qword [rsp+38h], -2
constexpr uintptr_t kStainReplayRequest = 0x7A25D0;
static const uint8_t kStainReplayRequestCode[20] = {0x4C, 0x8B, 0xDC, 0x53, 0x48, 0x81, 0xEC, 0x10, 0x01, 0x00,
                                                    0x00, 0x48, 0xC7, 0x44, 0x24, 0x38, 0xFE, 0xFF, 0xFF, 0xFF};
constexpr uintptr_t kStainInflate = 0x7A1A00;     // (item, out, room): the item's replay into `out`
constexpr uintptr_t kStainFromRecord = 0x7A1610;  // (item, record, 0, 0)
constexpr uintptr_t kStainAdd = 0x79ECD0;         // (db, item) -> the item if it went in (else freed)
constexpr uintptr_t kGameAlloc = 0xCC3E10;        // (size, alignment, heap), as at 0x79F2DD
constexpr uintptr_t kGameHeapVar = 0x1B68F70;

constexpr uintptr_t kStatueDbAt = 0xB70;  // FrpgNetSpiritualStatueDb (PTDE +0xB4C)
constexpr uintptr_t kStatueItemsHead = 0x28, kStatueOwnHead = 0x48, kStatueMenuAt = 0x88;
constexpr uintptr_t kStatueAuthor = 0x08, kStatueId = 0x18;  // an item's (0x50 bytes)
constexpr size_t kStatueItemSize = 0x50, kStatueHeaderSize = 0x38;
constexpr size_t kStatuesKept = 0x40;               // the database's +0x38: the most it keeps
constexpr uint32_t kStatuesPerList = 8;             // the list request's count (0x7A9C50)
constexpr uintptr_t kStatueListEvery = 0x12CCC84;   // float 120: the list job's interval (0x7A5D22)
constexpr uintptr_t kStatueHeaderCheck = 0x7A7670;  // (db, header) -> the reply's check
constexpr uintptr_t kStatueFromHeader = 0x7AA480;   // (item, header)
constexpr uintptr_t kStatueMenu = 0x7AA640;         // (item, the debug menu's node, db +0x88; none when 0)
constexpr uintptr_t kStatueAdd = 0x7A6610;          // (db, item) -> the item, the one it merged into, or 0 (freed)
// Our statue's register request: call 0x7AAC80 (rcx = the item, rdx = the job's holder).
constexpr uintptr_t kStatueRegisterCall = 0x7A7028;
constexpr uintptr_t kStatueRegister = 0x7AAC80;
static const uint8_t kStatueRegisterCallCode[5] = {0xE8, 0x53, 0x3C, 0x00, 0x00};

constexpr uintptr_t kGhostDbAt = 0xB50;  // FrpgNetWanderingGhostDb (PTDE +0xB3C)
constexpr uintptr_t kGhostItemsHead = 0x28;
constexpr uintptr_t kGhostListOff = 0x49;  // while set, the list reply (0x792FD0) adds nothing
constexpr uintptr_t kGhostListEvery = 0x80;  // float: seconds between list requests (param 0x23 +0x80, 0x792490)
constexpr uintptr_t kParamGhostArea = 0x6C, kParamGhostTotal = 0x68;  // ints: the request's one entry, its total
// An item (FrpgNetWanderingGhostDbItem, 0x60 bytes): +0x08 author (16), +0x18 id, +0x20 map, +0x24 place, +0x30 the
// replay's size, +0x34 its compressed size, +0x38 the compressed replay, +0x40 the seconds left (float), +0x44 the
// plays left, +0x54 taken (ours, or played). A list entry's header (0x793820): +0x00 author, +0x10 id, +0x18 map,
// +0x1C place, +0x28 seconds (float), +0x2C plays, +0x30 and +0x34 two words (0 here), +0x38 the replay's size, +0x3C
// its compressed size.
constexpr uintptr_t kGhostAuthor = 0x08, kGhostId = 0x18, kGhostMap = 0x20, kGhostPlace = 0x24, kGhostRaw = 0x30,
                    kGhostSeconds = 0x40, kGhostPlays = 0x44, kGhostTaken = 0x54;
constexpr size_t kGhostItemSize = 0x60, kGhostHeaderSize = 0x40;
constexpr size_t kGhostHeaderSecondsAt = 0x28, kGhostHeaderPlaysAt = 0x2C, kGhostHeaderRawAt = 0x38,
                 kGhostHeaderSizeAt = 0x3C;
constexpr uintptr_t kGhostHeaderCheck = 0x792B20;  // (db, header) -> an author, an id, a map, a finite place
constexpr uintptr_t kGhostFromHeader = 0x793820;  // (item, header, compressed replay)
constexpr uintptr_t kGhostAdd = 0x791BE0;         // (db, item) -> the item, the one it merged into, or 0 (freed)
constexpr uintptr_t kGhostInflate = 0x793B30;     // (item, out, room)
// Our ghost's upload: call 0x794070 (rcx = the item, rdx = the job's holder), whose first bytes jump into Arxan's.
constexpr uintptr_t kGhostUploadCall = 0x7922C6;
constexpr uintptr_t kGhostUpload = 0x794070;
static const uint8_t kGhostUploadCallCode[5] = {0xE8, 0xA5, 0x1D, 0x00, 0x00};

// The soapstone's write, traced in the log (xplay21f: a message written did not register after d6b6be8). The menu's
// condition (0x4C8770) takes the write request (MenuMan +0x2D4 == 1; cleared once taken) unless [0x1C74E08] +0xB3C is
// set, and its write (0x14035CD50, Arxan-split) calls 0x797900 only for the player (vt+0x150), with a text chosen
// (MenuMan [0x1C88D98] +0x8B4 its template, +0x8B8 its word; 0x71C370) and a place found ([0x1C74E08] +0xBF0,
// 0x2CA670; the place +0xBE0, 0x2CA650). The place is set each frame (0x24F6B0 -> 0x2CA610, at 0x250B8B) while the
// player's floor lets multiplayer items be used (chr+0x2A8 bit 5, items.cpp) and the menus allow it, and cleared at
// 0x250E72. Past the three connection tests nothing refuses: 0x7979A0 keeps the request (0x797BC0, which fails only
// on memory) in the own list (+0x50 its count) whatever becomes of its item.
constexpr uintptr_t kMenuManVar = 0x1C88D98;
constexpr uintptr_t kMenuTemplate = 0x8B4, kMenuWord = 0x8B8, kMenuWriteRequest = 0x2D4;
constexpr uintptr_t kPlaceVar = 0x1C74E08;
constexpr uintptr_t kPlaceFound = 0xBF0, kPlaceNoWrite = 0xB3C;
constexpr uintptr_t kChrMultiFlags = 0x2A8;
constexpr uint8_t kChrMultiOk = 0x20;  // bit 5
constexpr uintptr_t kMsgOwnCount = 0x50;

// Remastered's Arxan puts back patches in the functions it checks, some 20 s after a load (DS1 FPS Unlock's patch
// watch, 2026-12-01: 3 of its 131). Each site written here is read back every frame: when the game's own bytes are
// back, that is logged and ours are written again.
struct Watched {
    uintptr_t rva;
    const char* what;
    size_t n;
    uint8_t ours[24];
    uint8_t orig[24];
    int put_back;
};
std::vector<Watched> g_watched;
double g_written_at = 0;

using RegisterFn = uintptr_t* (*)(uintptr_t item, uintptr_t* job);
using MessageAddFn = void (*)(uintptr_t db, const uint8_t* record, uintptr_t, uintptr_t);

struct Kept {
    uint8_t data[kMessageSize];
    double arrived;
    uint32_t seq;   // its NetExtra seq: its writer's counter
    uint32_t area;  // the area it was written in (pullitems::message_area), 0 none
};
// The linked games' messages, by (author, id): the server's part. Game thread.
std::map<std::pair<uint64_t, uint64_t>, Kept> g_kept;
bool g_installed = false;

double now() { return static_cast<double>(GetTickCount64()) / 1000.0; }

uintptr_t message_db() {
    uintptr_t dbs = 0, db = 0;
    return read_ptr(va(kNetDbsVar), &dbs) && dbs && read_ptr(dbs + kMessageDbAt, &db) ? db : 0;
}

// Each value of a database's std::list (head: the field holding the head node's pointer).
template <typename F>
void each_value(uintptr_t head_at, F f) {
    uintptr_t head = 0, node = 0;
    if (!read_ptr(head_at, &head) || !head || !read_ptr(head, &node)) return;
    for (int i = 0; node && node != head && i < 4096; ++i) {
        uintptr_t v = 0;
        if (read_ptr(node + 0x10, &v) && v) f(v);
        if (!read_ptr(node, &node)) return;
    }
}

// The area of the floor we stand on (kPlayerFloorArea); 0 without a player.
uint32_t floor_area() {
    const uintptr_t p = game::player();
    uint32_t a = 0;
    return p && read(p + kPlayerFloorArea, &a) ? a : 0;
}

// The area a linked game's item goes with here: its own, or none (its whole map) when that is below 0 and not the one
// we stand in, in the map we are in. A PTDE writer sends its floor's MSB id as it is (PTDE +0x284), and Remastered
// gives some floors of a negative id an area of their own (0x3E1980 -> 0x3E56F0: a table for each map, keyed by the
// collision's index in that map, not by the id; m10_00's -12 collisions 0x31 to 0x38 become 100010), so such a PTDE
// item would never be in the area of a Remastered player standing beside it, and a reader cannot turn the id into
// that area (xplay24a: a PTDE game's ghosts and bloodstains in m10_01 came with -11010911, no area of m10_01's seven).
// Ghosts and curse statues went through this from 89c8160; messages and bloodstains from 2026-12-05: up to then a
// negative PTDE area was an area of its own for them, ranked after ours with a cap of its own (an area's ten messages,
// eight bloodstains a round), and one negative id in two maps shared one message cap (Grok review, 2026-12-04). From
// 2026-12-05 a PTDE sender works our area out itself (floorareas.h: our tables, by its collision's index), so what
// still comes below 0 is a floor our tables leave below 0 too (m10_01's other -11010911 floors: then it is ours when
// we stand on one, as the server's area would be), or an item of an older PTDE build.
uint32_t shown_area(uint32_t area, uint32_t map, uint32_t here_area, uint32_t here_map) {
    return static_cast<int32_t>(area) < 0 && (area != here_area || map != here_map) ? 0 : area;
}

// The map we are in as FrpgNetManImp keeps it (kNetMapAt), -1 while none.
uint32_t net_map() {
    uintptr_t dbs = 0;
    uint32_t here = 0xFFFFFFFF;
    if (read_ptr(va(kNetDbsVar), &dbs) && dbs) read(dbs + kNetMapAt, &here);
    return here;
}

// A linked game's message or bloodstain that came with an area below 0 (a PTDE floor's own id), in the log: the first
// 24 of them.
void note_negative(const char* kind, const uint8_t* data, uint32_t area) {
    static int lines = 0;
    if (static_cast<int32_t>(area) >= 0 || area >= 0xFFFFFFFEu || lines >= 24) return;
    ++lines;
    const uint64_t author = pullitems::author_id(data + pullitems::kAuthorAt);
    uint32_t map = 0;
    std::memcpy(&map, data + pullitems::kMapAt, sizeof(map));
    LOG_INFO("[coop] Online extras: a %s of %s (%016llx) for m%02u_%02u came with area %d, a PTDE floor's own id (our "
             "game gives such a floor an area by its collision, which the id does not name): it counts for its whole "
             "map here", kind, steam::persona(author).c_str(), static_cast<unsigned long long>(author), map >> 24,
             (map >> 16) & 0xFF, static_cast<int32_t>(area));
}

// The areas of our own items (pullitems.h), by kind and id (game thread). An item is noted the first time its game's
// own list holds it while we play, with the area of the floor we stand on then when the item is in the map we are in:
// made then, it was made beside us (a message at the place found, a bloodstain or curse statue where we died, a ghost
// of our last seconds). One that first shows at the list's first read after a load that came while we played (a
// death's reload, a warp) was made as the load began, and goes with the area of the last floor with one that we stood
// on before the load, when it is in that floor's map: a fall's bloodstain shows only after the death's reload began
// (xplay22i, Remastered: three stains of falls went with no area up to 2026-12-04). What the list held when we came
// into the game came from the save: its area is not known (0).
enum OwnKind { kOwnMessage, kOwnStain, kOwnGhost, kOwnStatue, kOwnKinds };
struct OwnAreas {
    std::map<uint64_t, uint32_t> by_id;
    bool listed = false;      // its own list was read whole while we played, since we came into the game
    bool after_load = false;  // its next whole read is the first after a load that came while we played
};
OwnAreas g_own_areas[kOwnKinds];

// The last floor with an area we stood on, and its map.
struct LastArea {
    uint32_t area = 0;
    int map = -1;
};
LastArea g_last_area;        // while we play
LastArea g_load_area;        // as the load we are in, or came out of, began
ULONGLONG g_away_since = 0;  // since when we have had no character (GetTickCount64), 0 while we have one
// No character for this long is the title screen (as session.cpp's kAwayHide): what the own lists hold next comes from
// a save. A death's reload or a warp takes less (xplay22i: 2 s for a fall's death in Remastered).
constexpr ULONGLONG kTitleAfter = 10000;

// Game thread, at each own list read and every frame (tick): the loads, and the floor we stand on.
void watch_play() {
    if (!game::in_game() || game::loading()) {
        if (!g_away_since) {
            g_away_since = GetTickCount64();
            g_load_area = g_last_area;
        }
        if (GetTickCount64() - g_away_since >= kTitleAfter) {
            for (OwnAreas& o : g_own_areas) o.listed = o.after_load = false;
            g_last_area = g_load_area = LastArea{};
        }
        return;
    }
    if (g_away_since) {  // a load is over
        g_away_since = 0;
        for (OwnAreas& o : g_own_areas) o.after_load = o.listed;
    }
    if (const uint32_t a = pullitems::area_value(floor_area())) g_last_area = LastArea{a, game::map_id()};
}

uint32_t own_area(OwnKind kind, uint64_t id, uint32_t map) {
    watch_play();
    OwnAreas& o = g_own_areas[kind];
    const auto it = o.by_id.find(id);
    if (it != o.by_id.end()) return it->second;
    if (!game::in_game() || game::loading()) return 0;
    const bool loaded = o.listed && o.after_load && g_load_area.map == static_cast<int>(map);
    const bool here = o.listed && !o.after_load && game::map_id() == static_cast<int>(map);
    const uint32_t a = loaded ? g_load_area.area : here ? pullitems::area_value(floor_area()) : 0;
    if (o.by_id.size() < 256) o.by_id[id] = a;
    static const char* const kNames[kOwnKinds] = {"message", "bloodstain", "wandering ghost", "curse statue"};
    static int lines[kOwnKinds] = {};
    if (lines[kind] < 12) {
        ++lines[kind];
        char area[64] = "no area (from a save, or made elsewhere)";
        if (loaded) {
            std::snprintf(area, sizeof(area), "area %d, the last floor we stood on before the load",
                          static_cast<int32_t>(a));
        } else if (a) {
            std::snprintf(area, sizeof(area), "area %d, the floor we stand on", static_cast<int32_t>(a));
        } else if (here) {
            std::snprintf(area, sizeof(area), "no area (the floor we stand on has none)");
        }
        LOG_INFO("[coop] Online extras: our %s %016llx in m%02u_%02u goes with %s", kNames[kind],
                 static_cast<unsigned long long>(id), map >> 24, (map >> 16) & 0xFF, area);
    }
    return a;
}

// The area noted for one of our items, 0 if none is.
uint32_t own_area_noted(OwnKind kind, uint64_t id) {
    const auto it = g_own_areas[kind].by_id.find(id);
    return it == g_own_areas[kind].by_id.end() ? 0 : it->second;
}

// After a whole read of a kind's own list, `ids` what it holds: the others are forgotten.
void own_list_read(OwnKind kind, const std::set<uint64_t>& ids) {
    watch_play();
    if (!game::in_game() || game::loading()) return;
    OwnAreas& o = g_own_areas[kind];
    for (auto it = o.by_id.begin(); it != o.by_id.end();) it = ids.count(it->first) ? std::next(it) : o.by_id.erase(it);
    o.listed = true;
    o.after_load = false;
}

// 0x7F7A30, the test before every list request (messages 0x796E80, bloodstains 0x79E440, ghosts 0x791840, statues
// 0x7A6190): online ([0x1C8B038] +0x148), no quick match (QuickMatchManager's state 0) and an area we stand in (+0x154
// below 0xFFFFFFFE). Online is ours here (the links); the area is read where 0x7F6510 copies it from (floor_area).
// The game's list timers count only while it passes (0x79A450 runs only past it), so our rounds wait as long.
uint32_t quick_match_state() {
    uintptr_t mgr = 0, quick = 0;
    uint32_t state = 0;
    return read_ptr(va(kNetMgrVar), &mgr) && mgr && read_ptr(mgr + kQuickMatchAt, &quick) && quick &&
                   read(quick + kQuickMatchState, &state)
               ? state
               : 0;
}

bool lists_open() { return quick_match_state() == 0 && floor_area() < 0xFFFFFFFEu; }

uintptr_t* hk_register(uintptr_t, uintptr_t* job) {
    if (job) *job = 0;  // no job: 0x1410DF4B0 queues none, and the caller has nothing to release
    return job;
}

// Param 0x23's row, 0 if the params are not loaded.
uintptr_t network_param() {
    uintptr_t table = 0, res = 0, file = 0;
    int32_t count = 0;
    uint16_t rows = 0;
    uint32_t off = 0;
    if (!read_ptr(va(kParamTable), &table) || !table) return 0;
    const uintptr_t e = table + kNetworkParam * 0x48;
    if (!read(e + 0x10, &count) || count <= 0 || !read_ptr(e + 0x18, &res) || !res || !read_ptr(res + 0x38, &file) ||
        !file || !read(file + 0xA, &rows) || !rows || !read(file + 0x34, &off) || !off) {
        return 0;
    }
    return file + off;
}

// A float count of the param as 0x79B220 reads it, else its default.
uint32_t param_count(uintptr_t row, uintptr_t at, uint32_t fallback) {
    float f = 0;
    if (!row || !read(row + at, &f) || !(f >= 1.0f) || f > 1000.0f) return fallback;
    return static_cast<uint32_t>(static_cast<int64_t>(f));
}

bool add_record(uintptr_t db, const uint8_t* record) {
    __try {
        reinterpret_cast<MessageAddFn>(va(kMessageAdd))(db, record, 0, 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

struct KeptStain {
    std::vector<uint8_t> record;  // kStainRecordHead bytes and the stored replay in Remastered's form
    uint32_t map;
    uint32_t area;  // the area it was made in (pullitems::stain_area), 0 none
    double arrived;
};
std::map<std::pair<uint64_t, uint64_t>, KeptStain> g_stains;  // game thread: by (author, id)

uintptr_t stain_db() {
    uintptr_t dbs = 0, db = 0;
    return read_ptr(va(kNetDbsVar), &dbs) && dbs && read_ptr(dbs + kStainDbAt, &db) ? db : 0;
}

bool inflate_stain(uintptr_t item, uint8_t* out) {
    __try {
        reinterpret_cast<void (*)(uintptr_t, uint8_t*, uint32_t)>(va(kStainInflate))(
            item, out, static_cast<uint32_t>(pullitems::kReplayMax));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

// A record into the game's items as the list reply's are: the item made on the game's heap, then added (which frees
// it when the game turns it down). True if it went in.
bool add_stain_record(uintptr_t db, const uint8_t* record) {
    __try {
        uintptr_t heap = 0;
        if (!read_ptr(va(kGameHeapVar), &heap) || !heap) return false;
        const uintptr_t item =
            reinterpret_cast<uintptr_t (*)(size_t, size_t, uintptr_t)>(va(kGameAlloc))(kStainItemSize, 8, heap);
        if (!item) return false;
        reinterpret_cast<uintptr_t (*)(uintptr_t, const uint8_t*, uintptr_t, uintptr_t)>(va(kStainFromRecord))(
            item, record, 0, 0);
        return reinterpret_cast<uintptr_t (*)(uintptr_t, uintptr_t)>(va(kStainAdd))(db, item) == item;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// An int of param 0x23, else its default.
int32_t param_int(uintptr_t row, uintptr_t at, int32_t fallback) {
    int32_t v = 0;
    return row && read(row + at, &v) && v > 0 && v <= 1000 ? v : fallback;
}

uintptr_t statue_db() {
    uintptr_t dbs = 0, db = 0;
    return read_ptr(va(kNetDbsVar), &dbs) && dbs && read_ptr(dbs + kStatueDbAt, &db) ? db : 0;
}

struct KeptStatue {
    std::vector<uint8_t> header;  // kStatueHeaderSize bytes: the node packet's and no server words
    uint32_t map;
    uint32_t area;  // the area it was made in (pullitems::statue_area), 0 none
    double arrived;
};
std::map<std::pair<uint64_t, uint64_t>, KeptStatue> g_statues;  // game thread: by (author, id)

// A statue into the game's items as the reply's entry goes (0x7A9AC0): its header checked, the item made on the
// game's heap (0x50 bytes, 8, as there), its debug menu node, then added.
bool add_statue_header(uintptr_t db, const uint8_t* header) {
    __try {
        if (!reinterpret_cast<bool (*)(uintptr_t, const uint8_t*)>(va(kStatueHeaderCheck))(db, header)) return false;
        uintptr_t heap = 0, menu = 0;
        if (!read_ptr(va(kGameHeapVar), &heap) || !heap) return false;
        const uintptr_t item =
            reinterpret_cast<uintptr_t (*)(size_t, size_t, uintptr_t)>(va(kGameAlloc))(kStatueItemSize, 8, heap);
        if (!item) return false;
        reinterpret_cast<uintptr_t (*)(uintptr_t, const uint8_t*)>(va(kStatueFromHeader))(item, header);
        read_ptr(db + kStatueMenuAt, &menu);
        reinterpret_cast<void (*)(uintptr_t, uintptr_t)>(va(kStatueMenu))(item, menu);
        return reinterpret_cast<uintptr_t (*)(uintptr_t, uintptr_t)>(va(kStatueAdd))(db, item) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// One list round for the statues: those kept and not in the game's list, 8 at most (0x7A9C50 asks for one entry,
// the area we stand in, 8). One with an area comes only while we stand in it; one with none (from a save, or from a
// build before 2026-12-04; or below 0 and not ours, shown_area) comes from any map as all did before, those of the
// map we are in first. Returns how many went in; -1 if none is kept.
int deliver_statues(uintptr_t db) {
    if (g_statues.empty()) return -1;
    std::set<std::pair<uint64_t, uint64_t>> have;
    each_value(db + kStatueItemsHead, [&](uintptr_t item) {
        uint8_t author[16];
        uint64_t id = 0;
        if (read(item + kStatueAuthor, author, sizeof(author)) && read(item + kStatueId, &id)) {
            have.insert({pullitems::author_id(author), id});
        }
    });
    const uint32_t here = net_map();
    const uint32_t here_area = pullitems::area_value(floor_area());
    std::vector<const KeptStatue*> area, ours, others;
    for (const auto& k : g_statues) {
        if (have.count(k.first)) continue;
        if (const uint32_t a = shown_area(k.second.area, k.second.map, here_area, here)) {
            if (a == here_area) area.push_back(&k.second);
        } else {
            (k.second.map == here ? ours : others).push_back(&k.second);
        }
    }
    static std::mt19937 rng(static_cast<uint32_t>(GetTickCount64() * 11));
    std::shuffle(area.begin(), area.end(), rng);
    std::shuffle(ours.begin(), ours.end(), rng);
    std::shuffle(others.begin(), others.end(), rng);
    area.insert(area.end(), ours.begin(), ours.end());
    area.insert(area.end(), others.begin(), others.end());
    int added = 0, here_added = 0, area_added = 0;
    for (const KeptStatue* k : area) {
        if (added >= static_cast<int>(kStatuesPerList)) break;
        if (!add_statue_header(db, k->header.data())) continue;
        ++added;
        if (k->map == here) ++here_added;
        if (k->area && k->area == here_area) ++area_added;
    }
    if (added) {
        LOG_INFO("[coop] Online extras: %d curse statue(s) of other Prepare to Co-op players went into our game's list "
                 "(%d in the map we are in, %d of them of our area %d; %zu kept)", added, here_added, area_added,
                 static_cast<int32_t>(here_area), g_statues.size());
    }
    return added;
}

uintptr_t ghost_db() {
    uintptr_t dbs = 0, db = 0;
    return read_ptr(va(kNetDbsVar), &dbs) && dbs && read_ptr(dbs + kGhostDbAt, &db) ? db : 0;
}

bool inflate_ghost(uintptr_t item, uint8_t* out) {
    __try {
        reinterpret_cast<void (*)(uintptr_t, uint8_t*, uint32_t)>(va(kGhostInflate))(
            item, out, static_cast<uint32_t>(pullitems::kReplayMax));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

// A ghost into the game's items as a list reply's entry goes (0x792FD0): its header checked, the item made on the
// game's heap (0x60 bytes, 8, as there) from the header and the compressed replay, then added (which frees it when the
// game turns it down). The add's answer: the item, the one it merged into, or 0.
uintptr_t add_ghost_item(uintptr_t db, const uint8_t* header, const uint8_t* data) {
    __try {
        if (!reinterpret_cast<bool (*)(uintptr_t, const uint8_t*)>(va(kGhostHeaderCheck))(db, header)) return 0;
        uintptr_t heap = 0;
        if (!read_ptr(va(kGameHeapVar), &heap) || !heap) return 0;
        const uintptr_t item =
            reinterpret_cast<uintptr_t (*)(size_t, size_t, uintptr_t)>(va(kGameAlloc))(kGhostItemSize, 8, heap);
        if (!item) return 0;
        reinterpret_cast<uintptr_t (*)(uintptr_t, const uint8_t*, const uint8_t*)>(va(kGhostFromHeader))(item, header,
                                                                                                          data);
        return reinterpret_cast<uintptr_t (*)(uintptr_t, uintptr_t)>(va(kGhostAdd))(db, item);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// One list round for the bloodstains: as many as the game's request asks for an area (0x7A0A30: param +0x60, else 8,
// for each area; the placed counts 0x79EE00 makes beside them are not read there), at most its total (+0x5C, else
// 0x20). The game asks for the area we stand in and the server's list of others near it, which 0x7F1070 fills only
// online: here it is empty, and every area with stains kept stands in for those, as for messages (deliver): the one
// we stand in first, then the rest of our map, then the other maps, each area that count. A stain with no area (from
// a save, or from a build before 2026-12-04; or below 0 and not ours, shown_area) takes that count for its whole map,
// after the areas of its map. In a851a19 a stain with an area came only while we stood in it, so one just past an
// area's edge never showed. Those already in the game's list are left out (the add would merge them: 0x79ECD0, the
// same author and id); the game's update drops others' oldest above its own cap (+0x38). Up to 2026-12-03 an area
// asked for fewer when its map already held stains, as a message area does (0x79B220), so a map holding the count
// took no new stain while those stayed placed (a placed stain's time does not run, 0x7A1860; our own does not either).
// So an area can come to hold more than the count over the rounds, as in the game: the request sets the count once
// (0x7A0C3A) and puts (area, count) for each area (0x7A0C50), stepping past the placed count 0x79EE00 wrote beside
// it, which nothing reads; the list's one bound is its total (+0x38, 0x20), others' oldest marked dropped (+0x57) by
// the update (0x79E440) until it is back at it. The count is the game's for one request, not a cap for an area: Grok's
// review of 2026-12-04 took it for one, and no cap of eight an area is kept here.
int deliver_stains(uintptr_t db) {
    if (g_stains.empty()) return -1;
    std::set<std::pair<uint64_t, uint64_t>> have;
    each_value(db + kStainItemsHead, [&](uintptr_t item) {
        uint8_t author[16];
        uint64_t id = 0;
        if (!read(item + kStainAuthor, author, sizeof(author)) || !read(item + kStainId, &id)) return;
        have.insert({pullitems::author_id(author), id});
    });
    const uint32_t here_area = pullitems::area_value(floor_area());
    const uint32_t here = net_map();
    std::map<std::pair<uint32_t, uint32_t>, std::vector<const KeptStain*>> groups;  // by map and area (0: none)
    std::map<const KeptStain*, std::pair<uint64_t, uint64_t>> keys;
    for (const auto& k : g_stains) {
        if (have.count(k.first)) continue;
        groups[{k.second.map, shown_area(k.second.area, k.second.map, here_area, here)}].push_back(&k.second);
        keys[&k.second] = k.first;
    }
    const uintptr_t row = network_param();
    const uint32_t per_area = static_cast<uint32_t>(param_int(row, kParamStainArea, 8));
    const int32_t total = param_int(row, kParamStainTotal, 0x20);
    // Our area, our map's other areas, our map's stains with none; then each other map's, those with none last.
    const auto rank = [&](const std::pair<uint32_t, uint32_t>& g) {
        if (g.first != here) return g.second ? 3 : 4;
        return g.second == here_area && g.second ? 0 : (g.second ? 1 : 2);
    };
    std::vector<std::pair<uint32_t, uint32_t>> order;
    for (const auto& g : groups) order.push_back(g.first);
    std::stable_sort(order.begin(), order.end(), [&](const auto& a, const auto& b) { return rank(a) < rank(b); });
    static std::mt19937 rng(static_cast<uint32_t>(GetTickCount64() * 7));
    static std::set<std::pair<uint64_t, uint64_t>> refused;  // the stains whose refusal was logged
    int added = 0;
    std::string where;
    for (const auto& g : order) {
        if (added >= total) break;
        const uint32_t map = g.first;
        const uint32_t n = (std::min)(per_area, static_cast<uint32_t>(total - added));
        auto& list = groups[g];
        std::shuffle(list.begin(), list.end(), rng);
        uint32_t in = 0;
        for (const KeptStain* k : list) {
            if (in >= n) break;
            if (add_stain_record(db, k->record.data())) {
                ++in;
                continue;
            }
            const auto key = keys[k];
            if (refused.size() < 64 && refused.insert(key).second) {
                LOG_INFO("[coop] Online extras: a bloodstain of %s (%016llx) for m%02u_%02u was turned down by our "
                         "game's add (its check 0x7A1BE0: the place within 5000 on each axis, the facing within 2 pi)",
                         steam::persona(key.first).c_str(), static_cast<unsigned long long>(key.first), map >> 24,
                         (map >> 16) & 0xFF);
            }
        }
        if (!in) continue;
        added += static_cast<int>(in);
        char b[64];
        if (g.second) {
            std::snprintf(b, sizeof(b), "%s%u in m%02u_%02u area %d", where.empty() ? "" : ", ", in, map >> 24,
                          (map >> 16) & 0xFF, static_cast<int32_t>(g.second));
        } else {
            std::snprintf(b, sizeof(b), "%s%u in m%02u_%02u (no area)", where.empty() ? "" : ", ", in, map >> 24,
                          (map >> 16) & 0xFF);
        }
        where += b;
    }
    if (added) {
        LOG_INFO("[coop] Online extras: %d bloodstain(s) of other Prepare to Co-op players went into our game's list "
                 "(%s; %zu kept)", added, where.c_str(), g_stains.size());
    }
    return added;
}

// One list round: as many kept messages as the game's request would ask for (its "best" and "more" counts for an
// area, fewer when the area already holds messages, to its cap), at most the reply's total in all. Returns how many
// went in; -1 if nothing was kept. The game asks for the area we stand in and the others of the server's list near it
// ([[0x1C8B038] +0x28] +0x398, at most 8, which 0x7F1070 fills only online: here it is empty); every area with
// messages kept stands in for those here: the one we stand in first, then the rest of our map, then the other maps.
// An area's count is the game's (0x7977A0): every item whose +0x44 is that area, dropped ones too, our own in the
// area we wrote them in (+0x44 holds it online; here own_area noted it). It is kept by map and area here: the server's
// areas name their map (m10_01's 101000 to 101210), but a PTDE floor's negative id can be in two maps. A message with
// no area (from a save, or from a build before 2026-12-04; or below 0 and not ours, shown_area) counts against every
// item of others in its map, as all did up to 2026-12-04: at most 10 of others in a map of seven areas (m10_01), and
// from 00:55 in found's xplay21 round on 324725d, while our own counted too, Chimpkusha's own messages in m10_01 held
// back every one of Warpage's there. Our own count only in their own area since fca68ed and the area redo (cb3a9a9),
// as the game's count does; xplay22i saw the cap of ten hold with ours counted (TESTPLAN, the by-area section).
int deliver(uintptr_t db) {
    std::set<std::pair<uint64_t, uint64_t>> have;
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> in_area;  // the game's items by map and area (ours too)
    std::map<uint32_t, uint32_t> in_map;                         // others' by map
    each_value(db + kMsgItemsHead, [&](uintptr_t item) {
        uint8_t author[16];
        uint64_t id = 0;
        uint32_t map = 0, flags = 0, area = 0;
        if (!read(item + kItemAuthor, author, sizeof(author)) || !read(item + kItemId, &id) ||
            !read(item + kItemMap, &map) || !read(item + kItemFlags, &flags) || !read(item + kItemArea, &area)) {
            return;
        }
        have.insert({pullitems::author_id(author), id});
        area = pullitems::area_value(area);
        if (flags & kItemOurs) {
            if (!area) area = own_area_noted(kOwnMessage, id);
        } else {
            ++in_map[map];
        }
        if (area) ++in_area[{map, area}];
    });
    if (g_kept.empty()) return -1;
    const uint32_t here = net_map();
    const uint32_t here_area = pullitems::area_value(floor_area());
    std::map<std::pair<uint32_t, uint32_t>, std::vector<const Kept*>> groups;  // by map and area (0: none)
    for (const auto& k : g_kept) {
        if (have.count(k.first)) continue;
        uint32_t map = 0;
        std::memcpy(&map, k.second.data + pullitems::kMapAt, sizeof(map));
        groups[{map, shown_area(k.second.area, map, here_area, here)}].push_back(&k.second);
    }
    const uintptr_t row = network_param();
    const uint32_t best = param_count(row, kParamListBest, 3), more = param_count(row, kParamListMore, 2);
    const uint32_t cap = param_count(row, kParamAreaCap, 10);
    int32_t total = 0;
    if (!row || !read(row + kParamListTotal, &total) || total <= 0 || total > 1000) total = 40;
    // Our area, our map's other areas, our map's messages with none; then each other map's, those with none last.
    const auto rank = [&](const std::pair<uint32_t, uint32_t>& g) {
        if (g.first != here) return g.second ? 3 : 4;
        return g.second == here_area && g.second ? 0 : (g.second ? 1 : 2);
    };
    std::vector<std::pair<uint32_t, uint32_t>> order;
    for (const auto& g : groups) order.push_back(g.first);
    std::stable_sort(order.begin(), order.end(), [&](const auto& a, const auto& b) { return rank(a) < rank(b); });
    static std::mt19937 rng(static_cast<uint32_t>(GetTickCount64()));
    int added = 0;
    std::string where;
    for (const auto& g : order) {
        if (added >= total) break;
        const uint32_t holds = g.second ? in_area[g] : in_map[g.first];
        const uint32_t room = cap > holds ? cap - holds : 0;
        uint32_t n = (std::min)(best + more, room);
        n = (std::min)(n, static_cast<uint32_t>(total - added));
        auto& list = groups[g];
        std::shuffle(list.begin(), list.end(), rng);
        uint32_t in = 0;
        for (const Kept* k : list) {
            if (in >= n) break;
            uint8_t record[kRecordSize] = {};
            std::memcpy(record, k->data, kMessageSize);
            std::memcpy(record + kRecordAreaAt, &k->area, sizeof(k->area));
            if (!add_record(db, record)) continue;
            ++in;
            ++in_map[g.first];
            if (g.second) ++in_area[g];
        }
        if (!in) continue;
        added += static_cast<int>(in);
        char b[64];
        if (g.second) {
            std::snprintf(b, sizeof(b), "%s%u in m%02u_%02u area %d", where.empty() ? "" : ", ", in, g.first >> 24,
                          (g.first >> 16) & 0xFF, static_cast<int32_t>(g.second));
        } else {
            std::snprintf(b, sizeof(b), "%s%u in m%02u_%02u (no area)", where.empty() ? "" : ", ", in, g.first >> 24,
                          (g.first >> 16) & 0xFF);
        }
        where += b;
    }
    if (added) {
        LOG_INFO("[coop] Online extras: %d message(s) of other Prepare to Co-op players went into our game's list (%s; "
                 "%zu kept)", added, where.c_str(), g_kept.size());
    }
    return added;
}

// After a site is written (patch or detour): its bytes now are ours, `orig` the game's.
void watch(uintptr_t rva, const char* what, const uint8_t* orig, size_t n) {
    Watched w{};
    w.rva = rva;
    w.what = what;
    w.n = (std::min)(n, sizeof(w.ours));
    if (!read(va(rva), w.ours, w.n)) return;
    std::memcpy(w.orig, orig, w.n);
    g_watched.push_back(w);
}

// Every frame: a site whose game bytes are back is logged and written again.
void watch_patches() {
    for (Watched& w : g_watched) {
        uint8_t cur[sizeof(w.ours)];
        if (!read(va(w.rva), cur, w.n) || std::memcmp(cur, w.ours, w.n) == 0) continue;
        const bool game = std::memcmp(cur, w.orig, w.n) == 0;
        ++w.put_back;
        if (w.put_back <= 5 || w.put_back % 100 == 0) {
            LOG_INFO("[coop] Online extras: %s (0x%llX) was put back to %s %.0f s after it was written (%d time(s))%s",
                     w.what, static_cast<unsigned long long>(w.rva), game ? "the game's own bytes" : "other bytes",
                     now() - g_written_at, w.put_back, game ? "; written again" : "; left alone");
        }
        if (game) patch(w.rva, nullptr, w.ours, w.n);
    }
}

bool watched_intact(uintptr_t rva) {
    for (const Watched& w : g_watched) {
        uint8_t cur[sizeof(w.ours)];
        if (w.rva == rva) return read(va(w.rva), cur, w.n) && std::memcmp(cur, w.ours, w.n) == 0;
    }
    return false;
}

// The write's inputs, logged when one changes (at most 80 lines; the place flag's own changes at most every 10 s).
void trace_write() {
    static int lines = 0;
    static uint32_t last_text = ~0u;
    static uint64_t last_own = ~0ull;
    static uint8_t last_found = 0xFF;
    static int32_t last_request = -1;
    static double found_logged = -1e9;
    if (lines >= 80) return;
    uintptr_t menu = 0, place = 0;
    uint16_t text = 0, word = 0;
    uint8_t found = 0, flags = 0, no_write = 0;
    int32_t request = 0;
    uint64_t own = 0;
    if (!read_ptr(va(kMenuManVar), &menu) || !menu || !read(menu + kMenuTemplate, &text) ||
        !read(menu + kMenuWord, &word) || !read(menu + kMenuWriteRequest, &request)) {
        return;
    }
    if (read_ptr(va(kPlaceVar), &place) && place) {
        read8(place + kPlaceFound, &found);
        read8(place + kPlaceNoWrite, &no_write);
    }
    const uintptr_t me = game::player();
    if (me) read8(me + kChrMultiFlags, &flags);
    if (const uintptr_t db = message_db()) read(db + kMsgOwnCount, &own);
    const uint32_t both = static_cast<uint32_t>(text) << 16 | word;
    const bool changed = both != last_text || own != last_own || request != last_request;
    if (!changed && (found == last_found || now() - found_logged < 10.0)) return;
    if (found != last_found) found_logged = now();
    last_text = both;
    last_own = own;
    last_found = found;
    last_request = request;
    ++lines;
    LOG_INFO("[coop] Online extras: message write: text %u word %u, write request %d (+0xB3C %u), place found %u "
             "(our floor lets multiplayer items be used: %s), action %d, our own messages %llu, the menu's online "
             "test %s, the write's connection tests %s", text, word, request, no_write, found,
             flags & kChrMultiOk ? "yes" : "no", me ? game::chr_action(me) : -1, static_cast<unsigned long long>(own),
             watched_intact(kMessageFlowTest) ? "passed" : "in place",
             watched_intact(kMessageGate) ? "jumped past" : "in place");
}

// The game's connection state, once and at each change (the tests the patches above jump past; for the logs).
void log_net_state() {
    uintptr_t dbs = 0;
    uint8_t online = 0, lost = 0, lost_too = 0;
    if (!read_ptr(va(kNetDbsVar), &dbs) || !dbs || !read8(dbs + kNetOnlineAt, &online) ||
        !read8(dbs + kNetLostAt, &lost) || !read8(dbs + kNetLostToo, &lost_too)) {
        return;
    }
    static int last = -1;
    const int state = online << 16 | lost << 8 | lost_too;
    if (state == last) return;
    last = state;
    LOG_INFO("[coop] Online extras: our game's own connection: online %u, lost marks %u %u (the message and "
             "bloodstain paths go past these)", online, lost, lost_too);
}

}  // namespace

bool install() {
    if (g_installed) return true;
    g_installed = true;
    bool ok = bytes_match(kMessageGate, kMessageGateCode, sizeof(kMessageGateCode)) &&
              patch(kMessageGate, kMessageGateHead, kMessageGateJmp, sizeof(kMessageGateJmp));
    if (!ok) {
        LOG_ERROR("[coop] Online extras: the game's message write (0x%llX) does not match this build (%s); messages "
                  "cannot be written here", static_cast<unsigned long long>(kMessageGate), last_error());
    }
    if (!bytes_match(kMessageFlow, kMessageFlowCode, sizeof(kMessageFlowCode)) ||
        !patch(kMessageFlowTest, kMessageFlowHead, kMessageFlowNops, sizeof(kMessageFlowNops))) {
        LOG_ERROR("[coop] Online extras: the message menu's write condition (0x%llX) does not match this build (%s); "
                  "messages cannot be written here", static_cast<unsigned long long>(kMessageFlow), last_error());
        ok = false;
    }
    if (!bytes_match(kMessageLoadPlace, kMessageLoadPlaceCode, sizeof(kMessageLoadPlaceCode)) ||
        !patch(kMessageLoadPlace, kMessageLoadPlaceHead, kMessageLoadPlaceJmp, sizeof(kMessageLoadPlaceJmp))) {
        LOG_ERROR("[coop] Online extras: the game's message placement at a map's load (0x%llX) does not match this "
                  "build (%s); others' messages show only until their map is loaded again",
                  static_cast<unsigned long long>(kMessageLoadPlace), last_error());
        ok = false;
    }
    if (!detour(kMessageRegister, kMessageRegisterCode, sizeof(kMessageRegisterCode),
                reinterpret_cast<void*>(&hk_register))) {
        LOG_ERROR("[coop] Online extras: the game's message register request (0x%llX) does not match this build (%s)",
                  static_cast<unsigned long long>(kMessageRegister), last_error());
        ok = false;
    }
    bool stains = true;
    if (!bytes_match(kStainGate, kStainGateCode, sizeof(kStainGateCode)) ||
        !patch(kStainGate, kMessageGateHead, kMessageGateJmp, sizeof(kMessageGateJmp))) {
        LOG_ERROR("[coop] Online extras: the game's bloodstain write (0x%llX) does not match this build (%s)",
                  static_cast<unsigned long long>(kStainGate), last_error());
        stains = false;
    }
    if (!bytes_match(kStainTouch, kStainTouchCode, sizeof(kStainTouchCode)) ||
        !patch(kStainTouch, kMessageGateHead, kMessageGateJmp, sizeof(kMessageGateJmp))) {
        LOG_ERROR("[coop] Online extras: the game's bloodstain touch (0x%llX) does not match this build (%s)",
                  static_cast<unsigned long long>(kStainTouch), last_error());
        stains = false;
    }
    if (!detour(kStainRegister, kStainRegisterCode, sizeof(kStainRegisterCode),
                reinterpret_cast<void*>(&hk_register))) {
        LOG_ERROR("[coop] Online extras: the game's bloodstain register request (0x%llX) does not match this build "
                  "(%s)", static_cast<unsigned long long>(kStainRegister), last_error());
        stains = false;
    }
    if (!detour(kStainReplayRequest, kStainReplayRequestCode, sizeof(kStainReplayRequestCode),
                reinterpret_cast<void*>(&hk_register))) {
        LOG_ERROR("[coop] Online extras: the game's bloodstain replay request (0x%llX) does not match this build (%s)",
                  static_cast<unsigned long long>(kStainReplayRequest), last_error());
        stains = false;
    }
    if (stains) {
        LOG_INFO("[coop] Online extras: bloodstains are made and touched here too; ours go to the Prepare to Co-op "
                 "games we are linked with, and theirs come into our game's list at its own interval and counts");
    }
    if (!redirect_call(kGhostUploadCall, kGhostUpload, reinterpret_cast<void*>(&hk_register))) {
        LOG_ERROR("[coop] Online extras: the game's wandering ghost upload (0x%llX) does not match this build (%s); "
                  "wandering ghosts are not carried", static_cast<unsigned long long>(kGhostUploadCall), last_error());
        g_ghosts_off = true;
    } else {
        LOG_INFO("[coop] Online extras: wandering ghosts too; ours go to the Prepare to Co-op games we are linked "
                 "with, and theirs come into our game's list as they arrive");
    }
    if (!redirect_call(kStatueRegisterCall, kStatueRegister, reinterpret_cast<void*>(&hk_register))) {
        LOG_ERROR("[coop] Online extras: the game's curse statue register (0x%llX) does not match this build (%s); "
                  "curse statues are not carried", static_cast<unsigned long long>(kStatueRegisterCall),
                  last_error());
        g_statues_off = true;
    } else {
        LOG_INFO("[coop] Online extras: curse statues too; ours go to the Prepare to Co-op games we are linked with, "
                 "and theirs come into our game's list at its own interval");
    }
    if (ok) {
        LOG_INFO("[coop] Online extras: messages are written here too; ours go to the Prepare to Co-op games we are "
                 "linked with, and theirs come into our game's list at its own interval and counts");
    }
    g_written_at = now();
    watch(kMessageGate, "the message write's connection tests", kMessageGateHead, sizeof(kMessageGateHead));
    watch(kMessageFlowTest, "the message menu's online test", kMessageFlowHead, sizeof(kMessageFlowHead));
    watch(kMessageLoadPlace, "the message placement's connection tests", kMessageLoadPlaceHead,
          sizeof(kMessageLoadPlaceHead));
    watch(kMessageRegister, "the message register request's detour", kMessageRegisterCode,
          sizeof(kMessageRegisterCode));
    watch(kStainGate, "the bloodstain write's connection tests", kMessageGateHead, sizeof(kMessageGateHead));
    watch(kStainTouch, "the bloodstain touch's connection tests", kMessageGateHead, sizeof(kMessageGateHead));
    watch(kStainRegister, "the bloodstain register request's detour", kStainRegisterCode, sizeof(kStainRegisterCode));
    watch(kStainReplayRequest, "the bloodstain replay request's detour", kStainReplayRequestCode,
          sizeof(kStainReplayRequestCode));
    if (!g_ghosts_off) {
        watch(kGhostUploadCall, "the wandering ghost upload's call", kGhostUploadCallCode,
              sizeof(kGhostUploadCallCode));
    }
    if (!g_statues_off) {
        watch(kStatueRegisterCall, "the curse statue register's call", kStatueRegisterCallCode,
              sizeof(kStatueRegisterCallCode));
    }
    return ok && stains && !g_ghosts_off && !g_statues_off;
}

std::vector<std::vector<uint8_t>> own_messages(bool* listed) {
    std::vector<std::vector<uint8_t>> out;
    const uintptr_t db = message_db();
    const uint64_t me = steam::self();
    uintptr_t head = 0;
    if (!db || !me || !read_ptr(db + kMsgOwnHead, &head) || !head) return out;
    bool whole = true;
    std::set<uint64_t> ids;
    uint8_t mine[16], zero[16] = {};
    pullitems::put_author(mine, me);
    each_value(db + kMsgOwnHead, [&](uintptr_t req) {
        uint8_t r[kRequestRead];
        uint32_t area = 0;
        if (!read(req, r, sizeof(r)) || !read(req + kRequestArea, &area)) {
            whole = false;
            return;
        }
        // Written here (offline: no author) or by this player's game online before.
        static std::set<uint64_t> told;
        uint64_t rid = 0;
        std::memcpy(&rid, r + 0x10, sizeof(rid));
        ids.insert(rid);
        if (std::memcmp(r, zero, 16) != 0 && std::memcmp(r, mine, 16) != 0) {
            if (told.size() < 64 && told.insert(rid).second) {
                LOG_INFO("[coop] Online extras: a message in our game's own list has another author; not sent");
            }
            return;
        }
        std::vector<uint8_t> m(kMessageSize);
        pullitems::message_from_request(r, m.data());
        std::memcpy(m.data(), mine, 16);
        if (pullitems::message_ok(m.data(), m.size(), me)) {
            uint32_t map = 0;
            std::memcpy(&map, r + 0x18, sizeof(map));
            area = pullitems::area_value(area);  // the game's, online only
            pullitems::put_area(m, area ? area : own_area(kOwnMessage, rid, map));
            out.push_back(std::move(m));
        } else if (told.size() < 64 && told.insert(rid).second) {
            uint32_t map = 0;
            uint16_t text = 0, word = 0;
            float pos[3] = {}, angle = 0;
            std::memcpy(&map, r + 0x18, 4);
            std::memcpy(pos, r + 0x20, 12);
            std::memcpy(&angle, r + 0x2C, 4);
            std::memcpy(&text, r + 0x30, 2);
            std::memcpy(&word, r + 0x32, 2);
            LOG_INFO("[coop] Online extras: a message in our game's own list fails our check, not sent: id %016llx, "
                     "map %08X, at (%.1f, %.1f, %.1f) facing %.2f, text %u word %u",
                     static_cast<unsigned long long>(rid), map, pos[0], pos[1], pos[2], angle, text, word);
        }
    });
    if (whole) own_list_read(kOwnMessage, ids);
    if (listed) *listed = whole;
    return out;
}

void message_received(const uint8_t* data, size_t size, uint32_t seq) {
    uint64_t id = 0;
    std::memcpy(&id, data + pullitems::kIdAt, sizeof(id));
    const auto key = std::make_pair(pullitems::author_id(data + pullitems::kAuthorAt), id);
    Kept& k = g_kept[key];
    std::memcpy(k.data, data, kMessageSize);
    k.arrived = now();
    k.seq = seq;
    k.area = pullitems::message_area(data, size);
    note_negative("message", data, k.area);
    // As many as the game's own list keeps (+0x38); the oldest go first.
    uint32_t cap = 0x80;
    if (const uintptr_t db = message_db()) {
        read(db + kMsgItemsCap, &cap);
        if (cap < 0x20 || cap > 0x1000) cap = 0x80;
    }
    while (g_kept.size() > cap) {
        auto oldest = g_kept.begin();
        for (auto it = g_kept.begin(); it != g_kept.end(); ++it) {
            if (it->second.arrived < oldest->second.arrived) oldest = it;
        }
        g_kept.erase(oldest);
    }
}

// The server's twin of an erase: Remastered's erase (0x798040) asks the server to remove the message (0x79D760), and
// the list rounds bring it no more; the game's copy goes at its own time (0x79CEC0: 300 s neither placed nor kept for
// a rating). Here the writer's newer list leaves it out, and deliver() puts it back no more. A message sent after the
// list (its seq the newer) is not one the list could name.
void messages_listed(uint64_t author, uint32_t seq, const uint64_t* ids, int n) {
    int gone = 0;
    std::string where;
    for (auto it = g_kept.begin(); it != g_kept.end();) {
        if (it->first.first != author || std::find(ids, ids + n, it->first.second) != ids + n ||
            static_cast<int32_t>(seq - it->second.seq) <= 0) {
            ++it;
            continue;
        }
        uint32_t map = 0;
        std::memcpy(&map, it->second.data + pullitems::kMapAt, sizeof(map));
        char b[24];
        std::snprintf(b, sizeof(b), "%sm%02u_%02u", where.empty() ? "" : ", ", map >> 24, (map >> 16) & 0xFF);
        where += b;
        it = g_kept.erase(it);
        ++gone;
    }
    if (gone) {
        LOG_INFO("[coop] Online extras: %d message(s) of %s (%016llx) left its game's own list (erased, or the oldest "
                 "of seven) and are no longer kept for our game's lists (%s); our game's copy goes at its own time",
                 gone, steam::persona(author).c_str(), static_cast<unsigned long long>(author), where.c_str());
    }
}

std::vector<uint8_t> own_stain() {
    static uintptr_t last_item = 0;
    static uint64_t last_id = 0;
    static std::vector<uint8_t> last;
    const uintptr_t db = stain_db();
    const uint64_t me = steam::self();
    uintptr_t head = 0, node = 0, holder = 0, item = 0;
    uint64_t id = 0;
    uint32_t map = 0;
    if (!db || !me || !read_ptr(db + kStainOwnHead, &head) || !head || !read_ptr(head, &node) || !node) return {};
    if (node == head) {
        own_list_read(kOwnStain, {});
        return {};
    }
    if (!read_ptr(node + 0x10, &holder) || !holder || !read_ptr(holder, &item) || !item ||
        !read(item + kStainId, &id) || !read(item + kStainMap, &map)) {
        return {};
    }
    const uint32_t area = own_area(kOwnStain, id, map);
    own_list_read(kOwnStain, {id});
    if (item == last_item && id == last_id) return last;  // inflated once
    last_item = item;
    last_id = id;
    last.clear();
    uint32_t raw = 0;
    uint8_t place[16];  // the place and the facing, as the node packet has them
    uint8_t replay[pullitems::kReplayMax] = {};
    if (!read(item + kStainPlace, place, sizeof(place)) || !read(item + kStainRaw, &raw) || raw > sizeof(replay) ||
        !inflate_stain(item, replay)) {
        return last;
    }
    const uint32_t frames = pullitems::replay_frames(false, replay, raw);
    if (!frames) {
        LOG_INFO("[coop] Online extras: our bloodstain's replay (%u bytes) is not one we can carry; not sent", raw);
        return last;
    }
    uint8_t ptde[pullitems::kReplayMax];
    const size_t n = pullitems::replay_to_ptde(replay, frames, ptde);
    uint8_t first[pullitems::kStainRawAt] = {};
    pullitems::put_author(first + pullitems::kAuthorAt, me);
    std::memcpy(first + pullitems::kIdAt, &id, sizeof(id));
    std::memcpy(first + pullitems::kMapAt, &map, sizeof(map));
    std::memcpy(first + pullitems::kPosAt, place, sizeof(place));
    std::vector<uint8_t> out(pullitems::kStainHead + n + 11);
    out.resize(pullitems::make_stain(first, ptde, n, out.data()));
    if (!pullitems::stain_ok(out.data(), out.size(), me)) return last;
    pullitems::put_area(out, area);
    last = std::move(out);
    return last;
}

void stain_received(const uint8_t* data, size_t size) {
    uint8_t ptde[pullitems::kReplayMax];
    const uint32_t frames = pullitems::stain_replay(data, size, ptde);
    if (!frames) return;
    uint8_t dsr[pullitems::kReplayMax];
    const size_t n = pullitems::replay_to_dsr(ptde, frames, dsr);
    uint64_t id = 0;
    std::memcpy(&id, data + pullitems::kIdAt, sizeof(id));
    KeptStain& k = g_stains[std::make_pair(pullitems::author_id(data + pullitems::kAuthorAt), id)];
    k.record.assign(kStainRecordHead + n + 11, 0);
    std::memcpy(k.record.data(), data, pullitems::kStainRawAt);  // author, id, map, place, facing; no server ids
    const uint32_t raw = static_cast<uint32_t>(n);
    const uint32_t packed = static_cast<uint32_t>(pullitems::zlib_store(dsr, n, k.record.data() + kStainRecordHead));
    std::memcpy(k.record.data() + kStainRecordRawAt, &raw, sizeof(raw));
    std::memcpy(k.record.data() + kStainRecordSizeAt, &packed, sizeof(packed));
    std::memcpy(&k.map, data + pullitems::kMapAt, sizeof(k.map));
    k.area = pullitems::stain_area(data, size);
    note_negative("bloodstain", data, k.area);
    k.arrived = now();
    while (g_stains.size() > kStainsKept) {
        auto oldest = g_stains.begin();
        for (auto it = g_stains.begin(); it != g_stains.end(); ++it) {
            if (it->second.arrived < oldest->second.arrived) oldest = it;
        }
        g_stains.erase(oldest);
    }
}

std::vector<std::vector<uint8_t>> own_statues() {
    std::vector<std::vector<uint8_t>> out;
    const uintptr_t db = statue_db();
    const uint64_t me = steam::self();
    if (!db || !me || g_statues_off) return out;
    uint8_t zero[16] = {};
    uint8_t mine[16];
    pullitems::put_author(mine, me);
    std::set<uint64_t> ids;
    bool whole = true;
    each_value(db + kStatueOwnHead, [&](uintptr_t rec) {
        std::vector<uint8_t> s(pullitems::kStatueSize);
        if (!read(rec, s.data(), s.size())) {
            whole = false;
            return;
        }
        uint64_t id = 0;
        uint32_t map = 0;
        std::memcpy(&id, s.data() + pullitems::kIdAt, sizeof(id));
        std::memcpy(&map, s.data() + pullitems::kMapAt, sizeof(map));
        ids.insert(id);
        if (std::memcmp(s.data(), zero, 16) != 0 && std::memcmp(s.data(), mine, 16) != 0) return;
        std::memcpy(s.data() + pullitems::kAuthorAt, mine, sizeof(mine));
        if (!pullitems::statue_ok(s.data(), s.size(), me)) return;
        pullitems::put_area(s, own_area(kOwnStatue, id, map));
        out.push_back(std::move(s));
    });
    if (whole) own_list_read(kOwnStatue, ids);
    return out;
}

void statue_received(const uint8_t* data, size_t size) {
    uint64_t id = 0;
    std::memcpy(&id, data + pullitems::kIdAt, sizeof(id));
    KeptStatue& k = g_statues[std::make_pair(pullitems::author_id(data + pullitems::kAuthorAt), id)];
    k.header.assign(kStatueHeaderSize, 0);
    std::memcpy(k.header.data(), data, pullitems::kStatueSize);
    std::memcpy(&k.map, data + pullitems::kMapAt, sizeof(k.map));
    k.area = pullitems::statue_area(data, size);
    k.arrived = now();
    while (g_statues.size() > kStatuesKept) {
        auto oldest = g_statues.begin();
        for (auto it = g_statues.begin(); it != g_statues.end(); ++it) {
            if (it->second.arrived < oldest->second.arrived) oldest = it;
        }
        g_statues.erase(oldest);
    }
}

std::vector<uint8_t> own_ghost() {
    static uintptr_t last_item = 0;
    static uint64_t last_id = 0;
    static std::vector<uint8_t> last;
    const uintptr_t db = ghost_db();
    const uint64_t me = steam::self();
    if (!db || !me || g_ghosts_off) return {};
    uint8_t mine[16], zero[16] = {};
    pullitems::put_author(mine, me);
    uintptr_t item = 0;
    uint64_t id = 0;
    each_value(db + kGhostItemsHead, [&](uintptr_t it) {  // ours are added last: the last of them is the newest
        uint8_t taken = 0, author[16];
        uint64_t i = 0;
        if (!read8(it + kGhostTaken, &taken) || !taken || !read(it + kGhostAuthor, author, sizeof(author)) ||
            (std::memcmp(author, zero, 16) != 0 && std::memcmp(author, mine, 16) != 0) || !read(it + kGhostId, &i)) {
            return;
        }
        item = it;
        id = i;
    });
    uint32_t map = 0;
    if (!item) {
        own_list_read(kOwnGhost, {});
        return {};
    }
    if (!read(item + kGhostMap, &map)) return {};
    const uint32_t area = own_area(kOwnGhost, id, map);
    own_list_read(kOwnGhost, {id});
    if (item == last_item && id == last_id) return last;  // inflated once
    last_item = item;
    last_id = id;
    last.clear();
    uint32_t raw = 0, plays = 0;
    float seconds = 0;
    uint8_t place[12];
    uint8_t replay[pullitems::kReplayMax] = {};
    if (!read(item + kGhostPlace, place, sizeof(place)) || !read(item + kGhostRaw, &raw) ||
        !read(item + kGhostSeconds, &seconds) || !read(item + kGhostPlays, &plays) || raw > sizeof(replay) ||
        !inflate_ghost(item, replay)) {
        return last;
    }
    const uint32_t frames = pullitems::replay_frames(false, replay, raw);
    if (!frames) {
        LOG_INFO("[coop] Online extras: our wandering ghost's replay (%u bytes) is not one we can carry; not sent",
                 raw);
        return last;
    }
    uint8_t ptde[pullitems::kReplayMax];
    const size_t n = pullitems::replay_to_ptde(replay, frames, ptde);
    uint8_t first[pullitems::kStainRawAt] = {};
    pullitems::put_author(first + pullitems::kAuthorAt, me);
    std::memcpy(first + pullitems::kIdAt, &id, sizeof(id));
    std::memcpy(first + pullitems::kMapAt, &map, sizeof(map));
    std::memcpy(first + pullitems::kPosAt, place, sizeof(place));
    const float s = std::isfinite(seconds) ? (std::min)((std::max)(seconds, 1.0f), 255.0f) : 1.0f;
    first[pullitems::kGhostTimeAt] = static_cast<uint8_t>(s);
    first[pullitems::kGhostCountAt] = static_cast<uint8_t>((std::min)((std::max)(plays, 1u), 255u));
    std::vector<uint8_t> out(pullitems::kStainHead + n + 11);
    out.resize(pullitems::make_stain(first, ptde, n, out.data()));
    if (!pullitems::ghost_ok(out.data(), out.size(), me)) return last;
    pullitems::put_area(out, area);
    last = std::move(out);
    return last;
}

namespace {

// A linked game's wandering ghost into the game's list as a list reply's entry goes (0x792FD0, add_ghost_item), its
// replay in Remastered's form. False if the game turned it down, or takes none now (its +0x49).
bool hand_ghost(uintptr_t db, const uint8_t* data, size_t size) {
    uint8_t list_off = 0;
    if (read8(db + kGhostListOff, &list_off) && list_off) return false;
    uint8_t ptde[pullitems::kReplayMax];
    const uint32_t frames = pullitems::stain_replay(data, size, ptde);
    if (!frames) return false;
    uint8_t dsr[pullitems::kReplayMax];
    const size_t n = pullitems::replay_to_dsr(ptde, frames, dsr);
    uint8_t header[kGhostHeaderSize] = {};
    std::memcpy(header, data, pullitems::kGhostTimeAt);  // author, id, map, place
    const float seconds = data[pullitems::kGhostTimeAt];  // the add turns down more than the database's (40)
    const uint32_t plays = data[pullitems::kGhostCountAt];
    std::vector<uint8_t> packed(n + 11);
    const uint32_t raw = static_cast<uint32_t>(n);
    const uint32_t size_packed = static_cast<uint32_t>(pullitems::zlib_store(dsr, n, packed.data()));
    std::memcpy(header + kGhostHeaderSecondsAt, &seconds, sizeof(seconds));
    std::memcpy(header + kGhostHeaderPlaysAt, &plays, sizeof(plays));
    std::memcpy(header + kGhostHeaderRawAt, &raw, sizeof(raw));
    std::memcpy(header + kGhostHeaderSizeAt, &size_packed, sizeof(size_packed));
    return add_ghost_item(db, header, packed.data()) != 0;
}

// The linked games' wandering ghosts that wait for our game's list (game thread), the newest of each writer: one with
// an area waits for the game's ghost list interval and our standing in its area (deliver_ghosts), as the game asks
// the server for the ghosts of its own area only; while the game asks for no lists (lists_open) every one waits.
// None waits longer than the seconds it lasts (one in the game's list goes when they are spent, 0x791840).
struct WaitingGhost {
    std::vector<uint8_t> data;
    uint32_t area;
    double arrived;
};
std::map<uint64_t, WaitingGhost> g_ghosts_waiting;

// A ghost round: the waiting ghosts of the area we stand in (with `areas`), as many as the game's request asks for
// (one entry, param +0x6C of them, at most +0x68 in all; else 8, ours), the newest first; and every waiting one with
// no area (those waited only while the game asked for no lists). Returns how many went in; -1 if none waits.
int deliver_ghosts(uintptr_t db, bool areas) {
    for (auto it = g_ghosts_waiting.begin(); it != g_ghosts_waiting.end();) {
        const double lasts = it->second.data[pullitems::kGhostTimeAt];
        it = now() - it->second.arrived > lasts ? g_ghosts_waiting.erase(it) : std::next(it);
    }
    if (g_ghosts_waiting.empty()) return -1;
    const uintptr_t row = network_param();
    const int32_t n = (std::min)(param_int(row, kParamGhostArea, 8), param_int(row, kParamGhostTotal, 8));
    const uint32_t here_area = pullitems::area_value(floor_area());
    std::vector<std::pair<double, uint64_t>> ours;  // our area's, by when they came
    int in = 0, area_in = 0, refused = 0;
    for (auto it = g_ghosts_waiting.begin(); it != g_ghosts_waiting.end();) {
        const WaitingGhost& g = it->second;
        if (g.area) {
            if (areas && g.area == here_area) ours.emplace_back(g.arrived, it->first);
            ++it;
            continue;
        }
        ++(hand_ghost(db, g.data.data(), g.data.size()) ? in : refused);
        it = g_ghosts_waiting.erase(it);
    }
    std::sort(ours.rbegin(), ours.rend());  // the newest first
    for (const auto& [when, writer] : ours) {
        if (area_in >= n) break;
        const WaitingGhost& g = g_ghosts_waiting[writer];
        ++(hand_ghost(db, g.data.data(), g.data.size()) ? area_in : refused);
        g_ghosts_waiting.erase(writer);
    }
    static int lines = 0;
    if ((in || area_in || refused) && ++lines <= 40) {
        LOG_INFO("[coop] Online extras: %d waiting wandering ghost(s) of other Prepare to Co-op players went into our "
                 "game's list (%d of our area %d), %d turned down; %zu wait", in + area_in, area_in,
                 static_cast<int32_t>(here_area), refused, g_ghosts_waiting.size());
    }
    return in + area_in;
}

}  // namespace

GhostFate ghost_received(const uint8_t* data, size_t size) {
    const uintptr_t db = ghost_db();
    if (!db || g_ghosts_off) return GhostFate::kTurnedDown;
    uint32_t map = 0;
    std::memcpy(&map, data + pullitems::kMapAt, sizeof(map));
    const uint32_t area =
        shown_area(pullitems::stain_area(data, size), map, pullitems::area_value(floor_area()), net_map());
    if (!area && lists_open()) return hand_ghost(db, data, size) ? GhostFate::kIn : GhostFate::kTurnedDown;
    WaitingGhost& g = g_ghosts_waiting[pullitems::author_id(data + pullitems::kAuthorAt)];
    g.data.assign(data, data + size);
    g.area = area;
    g.arrived = now();
    return GhostFate::kWaits;
}

void tick() {
    static double next = 0, next_stains = 0, next_statues = 0, next_ghosts = 0;
    static double shut_at = 0;  // when the game's gate (lists_open) shut; 0 while it is open
    static int gate_lines = 0;
    watch_play();
    if (!g_installed || !game::in_game()) return;
    log_net_state();
    watch_patches();
    trace_write();
    if (game::loading() || game::loading_screen()) return;
    if (!lists_open()) {
        if (!shut_at) {
            shut_at = now();
            if (++gate_lines <= 40) {
                LOG_INFO("[coop] Online extras: our game asks for no lists now (quick match state %u, our area %d): "
                         "the list rounds wait, and the extras that come wait with them",
                         quick_match_state(), static_cast<int32_t>(floor_area()));
            }
        }
        return;
    }
    if (shut_at) {
        const double waited = now() - shut_at;
        next += waited;
        next_stains += waited;
        next_statues += waited;
        next_ghosts += waited;
        shut_at = 0;
        if (++gate_lines <= 40) {
            LOG_INFO("[coop] Online extras: our game asks for lists again after %.0f s; the list rounds go on", waited);
        }
        if (const uintptr_t db = ghost_db(); db && !g_ghosts_off) deliver_ghosts(db, false);
    }
    if (now() >= next) {
        if (const uintptr_t db = message_db()) {
            float every = 0;
            if (!read(db + kMsgListEvery, &every) || !(every >= 1.0f) || every > 3600.0f) every = 120.0f;
            const int added = deliver(db);
            next = now() + (added < 0 ? kEmptyRetry : static_cast<double>(every));
        }
    }
    if (now() >= next_stains) {
        if (const uintptr_t db = stain_db()) {
            float every = 0;
            if (!read(db + kStainListEvery, &every) || !(every >= 1.0f) || every > 3600.0f) every = 120.0f;
            const int added = deliver_stains(db);
            next_stains = now() + (added < 0 ? kEmptyRetry : static_cast<double>(every));
        }
    }
    if (now() >= next_statues && !g_statues_off) {
        if (const uintptr_t db = statue_db()) {
            float every = 0;
            if (!read(va(kStatueListEvery), &every) || !(every >= 1.0f) || every > 3600.0f) every = 120.0f;
            const int added = deliver_statues(db);
            next_statues = now() + (added < 0 ? kEmptyRetry : static_cast<double>(every));
        }
    }
    if (now() >= next_ghosts && !g_ghosts_off) {
        if (const uintptr_t db = ghost_db()) {
            float every = 0;
            if (!read(db + kGhostListEvery, &every) || !(every >= 1.0f) || every > 3600.0f) every = 120.0f;
            const int added = deliver_ghosts(db, true);
            next_ghosts = now() + (added < 0 ? kEmptyRetry : static_cast<double>(every));
        }
    }
}

}  // namespace coop::pulldb
