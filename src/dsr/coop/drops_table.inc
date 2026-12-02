// SPDX-License-Identifier: GPL-3.0-or-later
// The drops a Remastered world gives once (see drops.cpp), generated from the game's map scripts, maps and params
// by an RE tool (drops_table.py, run on Remastered's data, D17). Each row: {the flag that is on once it is gone for
// good, the enemy's entity (0: a common event's), its own drop lot (NpcParam), the lots its scripts award, the common
// event's slot (-1 none), the common event (970 a boss's rewards; 911, 890, 910 an NPC's gift; 0 none)}
// PTDE's 195 rows are all here, the same and in the same order (the PTDE table's "?" names are the DLC's: its item
// names had none). Remastered's data differs in two places:
// - The Depths' barrel rats (m10_00 event 11005150, slots 0-2: entities 1000150-1000152, Humanity lots 12010200 and
//   12010000). Remastered's script keeps a rat that is dead at a load out of that load (flags 11009000-11009012,
//   cleared again once a rest brings it back), and the generator took the barrel's own flag (11005150 + slot, on
//   once the barrel breaks) for a "gone for good" flag: such a row would roll the rat's Humanity for every game
//   seconds after the barrel breaks, while the rat lives. The rats come back at a rest in both games: no rows, as in
//   PTDE.
// - Remastered's covenant items (EquipParamGoods 131-139, unnamed, used with "Join Covenant?"): nine more gifts of
//   common event 911 (slots 49-57), each on the flag the talk script sets when its covenant is joined. They follow
//   PTDE's rule for gifts (below); whether those flags are shared in a session is the rules' choice (D17).
{11000800, 1000500, 12020000, {0, 0, 0}, -1, 0},  // m10_00 c1202: Humanity
{11000851, 1000099, 26600000, {0, 0, 0}, -1, 0},  // m10_00 c2660: Sack
{11000852, 1000090, 26600000, {0, 0, 0}, -1, 0},  // m10_00 c2660: Sack
{11000853, 1000300, 23700000, {0, 0, 0}, -1, 0},  // m10_00 c2370: Channeler's Trident
{11000810, 6562, 6560, {0, 0, 0}, -1, 0},  // m10_00 c0000: Barbed Straight Sword, Spiked Shield
{11010903, 1010310, 34600000, {0, 0, 0}, -1, 0},  // m10_01 c3460: Fang Boar Helm
{11010710, 1010400, 0, {33006000, 0, 0}, -1, 0},  // m10_01 c3300: Twinkling Titanite, Large Titanite Shard, Titanite Chunk
{11010901, 1010700, 22500000, {0, 0, 0}, -1, 0},  // m10_01 c2250: Demon's Greataxe
{11010902, 1010750, 22400000, {0, 0, 0}, -1, 0},  // m10_01 c2240: Demon Great Machete
{11010860, 6580, 6580, {0, 0, 0}, -1, 0},  // m10_01 c0000: Havel's Ring
{11010861, 1010350, 0, {27900000, 0, 0}, -1, 0},  // m10_01 c2792: Black Knight Sword, Black Knight Shield, Titanite Chunk
{11010862, 1010351, 0, {27900100, 0, 0}, -1, 0},  // m10_01 c2793: Black Knight Greatsword, Black Knight Shield, Titanite Chunk
{11010863, 1010320, 25700100, {0, 0, 0}, -1, 0},  // m10_01 c2570: Greatsword, Greataxe, Tower Shield, Steel Helm, Steel Armor, Steel ...
{11010864, 1010340, 23000100, {0, 0, 0}, -1, 0},  // m10_01 c2300: Titanite Catch Pole, Demon Titanite
{11010865, 1010370, 23700000, {0, 0, 0}, -1, 0},  // m10_01 c2370: Channeler's Trident
{11010866, 6010, 25500100, {0, 0, 0}, -1, 0},  // m10_01 c2550: Longsword, Hollow Soldier Shield, Hollow Soldier Helm, Hollow Soldi...
{11100400, 1100170, 34200000, {0, 0, 0}, -1, 0},  // m11_00 c3420: Dragon Scale
{11100810, 6570, 6570, {0, 0, 0}, -1, 0},  // m11_00 c0000: Notched Whip
{11200801, 1200010, 0, {35300100, 0, 0}, -1, 0},  // m12_00 c3530: Dragon Scale, Dusk Crown Ring
{11200812, 1200400, 0, {33004000, 0, 0}, -1, 0},  // m12_00 c3300: Twinkling Titanite, Large Titanite Shard, Titanite Chunk
{11200816, 1200750, 0, {27901000, 0, 0}, -1, 0},  // m12_00 c2795: Black Knight Halberd, Black Knight Shield, Blue Titanite Chunk
{11210310, 1210300, 41700000, {0, 0, 0}, -1, 0},  // m12_01 c4170: Humanity, Twin Humanities
{11210311, 1210301, 41700000, {0, 0, 0}, -1, 0},  // m12_01 c4170: Humanity, Twin Humanities
{11210312, 1210302, 41700000, {0, 0, 0}, -1, 0},  // m12_01 c4170: Humanity, Twin Humanities
{11210313, 1210303, 41720000, {0, 0, 0}, -1, 0},  // m12_01 c4172: Humanity, Twin Humanities
{11210314, 1210304, 41720000, {0, 0, 0}, -1, 0},  // m12_01 c4172: Humanity, Twin Humanities
{11210315, 1210305, 41710000, {0, 0, 0}, -1, 0},  // m12_01 c4171: Humanity, Twin Humanities
{11210350, 1210200, 0, {33007200, 0, 0}, -1, 0},  // m12_01 c3300: Twinkling Titanite, Green Titanite Shard, Red Titanite Chunk
{11210351, 1210201, 0, {33007000, 0, 0}, -1, 0},  // m12_01 c3300: Twinkling Titanite, Large Titanite Shard, Titanite Chunk
{11210352, 1210202, 0, {33007100, 0, 0}, -1, 0},  // m12_01 c3300: Twinkling Titanite, Green Titanite Shard, Blue Titanite Chunk
{11210353, 1210203, 0, {33007300, 0, 0}, -1, 0},  // m12_01 c3300: Twinkling Titanite, Green Titanite Shard, White Titanite Chunk
{11210354, 1210204, 0, {33007100, 0, 0}, -1, 0},  // m12_01 c3300: Twinkling Titanite, Green Titanite Shard, Blue Titanite Chunk
{11210355, 1210260, 0, {41601000, 0, 0}, -1, 0},  // m12_01 c4160: I'm sorry Carving
{6, 1300800, 33200000, {0, 0, 0}, -1, 0},  // m13_00 c3320: Mask of the Father, Mask of the Mother, Mask of the Child
{11300850, 1300100, 26500000, {0, 0, 0}, -1, 0},  // m13_00 c2650: Skull Lantern
{11300851, 1300120, 26500000, {0, 0, 0}, -1, 0},  // m13_00 c2650: Skull Lantern
{11300852, 1300140, 26500000, {0, 0, 0}, -1, 0},  // m13_00 c2650: Skull Lantern
{11300853, 1300160, 26500000, {0, 0, 0}, -1, 0},  // m13_00 c2650: Skull Lantern
{11300854, 1300180, 26500000, {0, 0, 0}, -1, 0},  // m13_00 c2650: Skull Lantern
{11300855, 1300200, 26500000, {0, 0, 0}, -1, 0},  // m13_00 c2650: Skull Lantern
{11300856, 1300500, 0, {33003000, 0, 0}, -1, 0},  // m13_00 c3300: Twinkling Titanite, Green Titanite Shard, White Titanite Chunk
{11300857, 1300501, 0, {33003000, 0, 0}, -1, 0},  // m13_00 c3300: Twinkling Titanite, Green Titanite Shard, White Titanite Chunk
{11300858, 1300300, 23000000, {0, 0, 0}, -1, 0},  // m13_00 c2300: Titanite Catch Pole, Demon Titanite
{11300859, 1300400, 0, {27902000, 0, 0}, -1, 0},  // m13_00 c2794: Black Knight Greataxe, Black Knight Shield, White Titanite Chunk
{11310820, 1310300, 0, {27903000, 0, 0}, -1, 0},  // m13_01 c2795: Black Knight Halberd, Black Knight Shield, White Titanite Chunk
{11310821, 1310400, 0, {33005000, 0, 0}, -1, 0},  // m13_01 c3300: Twinkling Titanite, Green Titanite Shard, White Titanite Chunk
{11310810, 6551, 6550, {0, 0, 0}, -1, 0},  // m13_01 c0000: Grant, Sanctus, Humanity
{11320100, 1320700, 0, {35300000, 0, 0}, -1, 0},  // m13_02 c3530: Dragon Scale
{11320301, 1320201, 0, {33000000, 0, 0}, -1, 0},  // m13_02 c3300: Twinkling Titanite, Large Titanite Shard, Green Titanite Shard, Tit...
{11320302, 1320202, 0, {33000000, 0, 0}, -1, 0},  // m13_02 c3300: Twinkling Titanite, Large Titanite Shard, Green Titanite Shard, Tit...
{11320303, 1320203, 0, {33000000, 0, 0}, -1, 0},  // m13_02 c3300: Twinkling Titanite, Large Titanite Shard, Green Titanite Shard, Tit...
{11320304, 1320204, 0, {33000000, 0, 0}, -1, 0},  // m13_02 c3300: Twinkling Titanite, Large Titanite Shard, Green Titanite Shard, Tit...
{11320305, 1320205, 0, {33000000, 0, 0}, -1, 0},  // m13_02 c3300: Twinkling Titanite, Large Titanite Shard, Green Titanite Shard, Tit...
{11320306, 1320206, 0, {33000000, 0, 0}, -1, 0},  // m13_02 c3300: Twinkling Titanite, Large Titanite Shard, Green Titanite Shard, Tit...
{11320307, 1320207, 0, {33000000, 0, 0}, -1, 0},  // m13_02 c3300: Twinkling Titanite, Large Titanite Shard, Green Titanite Shard, Tit...
{11320308, 1320208, 0, {33000000, 0, 0}, -1, 0},  // m13_02 c3300: Twinkling Titanite, Large Titanite Shard, Green Titanite Shard, Tit...
{11320309, 1320209, 0, {33000000, 0, 0}, -1, 0},  // m13_02 c3300: Twinkling Titanite, Large Titanite Shard, Green Titanite Shard, Tit...
{11320310, 1320210, 0, {33000000, 0, 0}, -1, 0},  // m13_02 c3300: Twinkling Titanite, Large Titanite Shard, Green Titanite Shard, Tit...
{11400800, 1400700, 53400000, {0, 0, 0}, -1, 0},  // m14_00 c5340: Fire Keeper Soul
{11400850, 1400200, 0, {25300200, 0, 0}, -1, 0},  // m14_00 c2530: Purple Moss Clump, Blooming Purple Moss Clump
{11400851, 1400201, 0, {25300200, 0, 0}, -1, 0},  // m14_00 c2530: Purple Moss Clump, Blooming Purple Moss Clump
{11400852, 1400202, 0, {25300200, 0, 0}, -1, 0},  // m14_00 c2530: Purple Moss Clump, Blooming Purple Moss Clump
{11400853, 1400203, 0, {25300200, 0, 0}, -1, 0},  // m14_00 c2530: Purple Moss Clump, Blooming Purple Moss Clump
{11400854, 1400204, 0, {25300200, 0, 0}, -1, 0},  // m14_00 c2530: Purple Moss Clump, Blooming Purple Moss Clump
{11400855, 1400205, 0, {25300200, 0, 0}, -1, 0},  // m14_00 c2530: Purple Moss Clump, Blooming Purple Moss Clump
{11400856, 1400206, 0, {25300200, 0, 0}, -1, 0},  // m14_00 c2530: Purple Moss Clump, Blooming Purple Moss Clump
{11400857, 1400207, 0, {25300200, 0, 0}, -1, 0},  // m14_00 c2530: Purple Moss Clump, Blooming Purple Moss Clump
{11400858, 1400208, 0, {25300200, 0, 0}, -1, 0},  // m14_00 c2530: Purple Moss Clump, Blooming Purple Moss Clump
{11400901, 6530, 6530, {0, 0, 0}, -1, 0},  // m14_00 c0000: Butcher Knife, Humanity
{11410410, 1410400, 22310000, {0, 0, 0}, -1, 0},  // m14_01 c2231: Demon's Catalyst
{11410106, 6620, 6620, {0, 0, 0}, -1, 0},  // m14_01 c0000: Izalith Catalyst
{11410107, 1410110, 0, {33002000, 0, 0}, -1, 0},  // m14_01 c3300: Twinkling Titanite, Green Titanite Shard, Red Titanite Chunk
{11410138, 1410450, 22500200, {0, 0, 0}, -1, 0},  // m14_01 c2250: Demon's Greataxe
{11410139, 1410451, 22500200, {0, 0, 0}, -1, 0},  // m14_01 c2250: Demon's Greataxe
{11410140, 1410452, 22500200, {0, 0, 0}, -1, 0},  // m14_01 c2250: Demon's Greataxe
{11410141, 1410453, 22500200, {0, 0, 0}, -1, 0},  // m14_01 c2250: Demon's Greataxe
{11410142, 1410454, 22500200, {0, 0, 0}, -1, 0},  // m14_01 c2250: Demon's Greataxe
{11410143, 1410455, 22500200, {0, 0, 0}, -1, 0},  // m14_01 c2250: Demon's Greataxe
{11410144, 1410456, 22500200, {0, 0, 0}, -1, 0},  // m14_01 c2250: Demon's Greataxe
{11410100, 1410410, 32400000, {0, 0, 0}, -1, 0},  // m14_01 c3240: Red Titanite Chunk, White Titanite Chunk, Red Titanite Slab
{11410101, 1410411, 32400000, {0, 0, 0}, -1, 0},  // m14_01 c3240: Red Titanite Chunk, White Titanite Chunk, Red Titanite Slab
{11410102, 1410412, 32400000, {0, 0, 0}, -1, 0},  // m14_01 c3240: Red Titanite Chunk, White Titanite Chunk, Red Titanite Slab
{11410103, 1410413, 32400000, {0, 0, 0}, -1, 0},  // m14_01 c3240: Red Titanite Chunk, White Titanite Chunk, Red Titanite Slab
{11410810, 6560, 6560, {0, 0, 0}, -1, 0},  // m14_01 c0000: Barbed Straight Sword, Spiked Shield
{11410811, 6561, 6560, {0, 0, 0}, -1, 0},  // m14_01 c0000: Barbed Straight Sword, Spiked Shield
{11500900, 1500010, 27800000, {0, 0, 0}, -1, 0},  // m15_00 c2780: Symbol of Avarice, Lightning Spear
{11500860, 6600, 6600, {0, 0, 0}, -1, 0},  // m15_00 c0000: Ricard's Rapier
{11500861, 1500300, 23000200, {0, 0, 0}, -1, 0},  // m15_00 c2300: Titanite Catch Pole, Demon Titanite
{11500862, 1500301, 23000200, {0, 0, 0}, -1, 0},  // m15_00 c2300: Titanite Catch Pole, Demon Titanite
{11500863, 1500302, 23000100, {0, 0, 0}, -1, 0},  // m15_00 c2300: Titanite Catch Pole, Demon Titanite
{11500864, 1500303, 23000100, {0, 0, 0}, -1, 0},  // m15_00 c2300: Titanite Catch Pole, Demon Titanite
{11500865, 1500100, 28600000, {0, 0, 0}, -1, 0},  // m15_00 c2860: Titanite Chunk
{11500867, 1500102, 28600000, {0, 0, 0}, -1, 0},  // m15_00 c2860: Titanite Chunk
{11510850, 1510200, 27801000, {0, 0, 0}, -1, 0},  // m15_01 c2780: Symbol of Avarice, Occult Club
{11510851, 1510201, 27801010, {0, 0, 0}, -1, 0},  // m15_01 c2780: Symbol of Avarice, Crystal Halberd
{11510852, 1510202, 27801020, {0, 0, 0}, -1, 0},  // m15_01 c2780: Symbol of Avarice, Silver Coin
{11510853, 1510203, 27801030, {0, 0, 0}, -1, 0},  // m15_01 c2780: Symbol of Avarice, Gold Coin
{11510860, 1510250, 23000400, {0, 0, 0}, -1, 0},  // m15_01 c2300: Titanite Catch Pole, Demon Titanite
{11510861, 1510450, 0, {53500000, 0, 0}, -1, 0},  // m15_01 c5351: Gargoyle's Halberd, Gargoyle's Shield, Gargoyle Helm
{11510862, 1510452, 0, {53500000, 0, 0}, -1, 0},  // m15_01 c5351: Gargoyle's Halberd, Gargoyle's Shield, Gargoyle Helm
{11600810, 1600500, 0, {34200200, 0, 0}, -1, 0},  // m16_00 c3420: Dragon Scale
{11700900, 1700400, 27802000, {0, 0, 0}, -1, 0},  // m17_00 c2780: Symbol of Avarice, Enchanted Falchion
{11700901, 1700401, 27802010, {0, 0, 0}, -1, 0},  // m17_00 c2780: Symbol of Avarice, Crystal Knight Shield
{11700811, 1700450, 0, {33001000, 0, 0}, -1, 0},  // m17_00 c3300: Twinkling Titanite, Green Titanite Shard, Blue Titanite Chunk
{11700812, 1700451, 0, {33001000, 0, 0}, -1, 0},  // m17_00 c3300: Twinkling Titanite, Green Titanite Shard, Blue Titanite Chunk
{11700813, 1700452, 0, {33001000, 0, 0}, -1, 0},  // m17_00 c3300: Twinkling Titanite, Green Titanite Shard, Blue Titanite Chunk
{11700814, 1700453, 0, {33001000, 0, 0}, -1, 0},  // m17_00 c3300: Twinkling Titanite, Green Titanite Shard, Blue Titanite Chunk
{11700815, 1700190, 34610000, {0, 0, 0}, -1, 0},  // m17_00 c3461: Fang Boar Helm
{11700816, 1700191, 34610000, {0, 0, 0}, -1, 0},  // m17_00 c3461: Fang Boar Helm
{11700822, 1700150, 33300100, {0, 0, 0}, -1, 0},  // m17_00 c3330: Miracle: Soothing Sunlight
{11700823, 1700151, 33300200, {0, 0, 0}, -1, 0},  // m17_00 c3330: Miracle: Bountiful Sunlight
{11810850, 1810200, 0, {27907000, 0, 0}, -1, 0},  // m18_01 c2792: Black Knight Sword, Black Knight Shield, Red Titanite Chunk
{11810851, 1810213, 0, {27907000, 0, 0}, -1, 0},  // m18_01 c2792: Black Knight Sword, Black Knight Shield, Red Titanite Chunk
{11810900, 1810810, 22300000, {0, 0, 0}, -1, 0},  // m18_01 c2230: Titanite Slab
{2, 0, 0, {2500, 9020, 9030}, 0, 970},  // boss rewards: Blighttown Key, Twin Humanities, Homeward Bone
{11010901, 0, 0, {9000, 9030, 0}, 1, 970},  // boss rewards: Humanity, Homeward Bone
{11010902, 0, 0, {2510, 9000, 9030}, 2, 970},  // boss rewards: Key to Depths, Humanity, Homeward Bone
{3, 0, 0, {9020, 0, 0}, 3, 970},  // boss rewards: Twin Humanities
{4, 0, 0, {2520, 9020, 0}, 4, 970},  // boss rewards: Soul of Priscilla, Twin Humanities
{11200900, 0, 0, {2530, 9000, 0}, 5, 970},  // boss rewards: Soul of the Moonlight Butterfly, Humanity
{5, 0, 0, {2540, 9000, 9030}, 6, 970},  // boss rewards: Covenant of Artorias, Soul of Sif, Humanity, Homeward Bone
{6, 0, 0, {2550, 9000, 9030}, 7, 970},  // boss rewards: Rite of Kindling, Humanity, Homeward Bone
{7, 0, 0, {2560, 9000, 0}, 8, 970},  // boss rewards: Lord Soul, Humanity
{9, 0, 0, {2570, 9020, 0}, 9, 970},  // boss rewards: Soul of Quelaag, Twin Humanities
{11410900, 0, 0, {9000, 9030, 0}, 10, 970},  // boss rewards: Humanity, Homeward Bone
{11410410, 0, 0, {9000, 0, 0}, 11, 970},  // boss rewards: Humanity
{11410901, 0, 0, {9000, 9030, 0}, 12, 970},  // boss rewards: Humanity, Homeward Bone
{10, 0, 0, {2580, 9000, 0}, 13, 970},  // boss rewards: Lord Soul, Humanity
{11, 0, 0, {2590, 9000, 0}, 14, 970},  // boss rewards: Core of an Iron Golem, Humanity
{11510900, 0, 0, {2600, 0, 0}, 15, 970},  // boss rewards: Soul of Gwyndolin
{11510902, 0, 0, {2610, 9000, 0}, 16, 970},  // boss rewards: Soul of Ornstein, Humanity
{11510903, 0, 0, {2620, 9000, 0}, 17, 970},  // boss rewards: Soul of Smough, Humanity
{13, 0, 0, {2630, 9010, 0}, 18, 970},  // boss rewards: Bequeathed Lord Soul Shard, Humanity
{14, 0, 0, {2640, 9000, 0}, 19, 970},  // boss rewards: Bequeathed Lord Soul Shard, Humanity
{15, 0, 0, {2650, 0, 0}, 20, 970},  // boss rewards: Soul of Gwyn, Lord of Cinder
{16, 0, 0, {2660, 9000, 0}, 21, 970},  // boss rewards: Big Pilgrim's Key, Demon's Great Hammer, Humanity
{11810900, 0, 0, {9000, 9030, 0}, 22, 970},  // boss rewards: Humanity, Homeward Bone
{11210000, 0, 0, {2680, 9000, 0}, 23, 970},  // boss rewards: Guardian Soul, Humanity
{11210001, 0, 0, {2690, 0, 0}, 24, 970},  // boss rewards: Soul of Artorias
{17, 0, 0, {2700, 9040, 0}, 25, 970},  // boss rewards: Soul of Manus, Humanity
{11210004, 0, 0, {2710, 0, 0}, 26, 970},  // boss rewards: Calamity Ring
{11400591, 0, 0, {1280, 0, 0}, 0, 910},  // NPC gift: Egg Vermifuge
{11010591, 0, 0, {1000, 0, 0}, 0, 911},  // NPC gift: White Sign Soapstone
{11510590, 0, 0, {1010, 0, 0}, 1, 911},  // NPC gift: Tiny Being's Ring
{11700591, 0, 0, {1020, 0, 0}, 2, 911},  // NPC gift: Pierce Shield
{11000591, 0, 0, {1030, 0, 0}, 3, 911},  // NPC gift: Purging Stone
{11400590, 0, 0, {1040, 0, 0}, 4, 911},  // NPC gift: Pierce Shield
{11410594, 0, 0, {1050, 0, 0}, 5, 911},  // NPC gift: Speckled Stoneplate Ring
{11020594, 0, 0, {1060, 0, 0}, 6, 911},  // NPC gift: Miracle: Emit Force
{11020595, 0, 0, {1070, 0, 0}, 7, 911},  // NPC gift: Speckled Stoneplate Ring
{11810590, 0, 0, {1082, 0, 0}, 8, 911},  // NPC gift: Estus Flask
{11810591, 0, 0, {1080, 0, 0}, 9, 911},  // NPC gift: Undead Asylum F2 East Key, Big Pilgrim's Key, Estus Flask
{11510592, 0, 0, {1090, 0, 0}, 10, 911},  // NPC gift: Lordvessel
{11600592, 0, 0, {1100, 0, 0}, 11, 911},  // NPC gift: Key to the Seal
{11020602, 0, 0, {1110, 0, 0}, 12, 911},  // NPC gift: Pyromancy Flame
{11010594, 0, 0, {1120, 0, 0}, 13, 911},  // NPC gift: Miracle: Lightning Spear
{11010595, 0, 0, {1130, 0, 0}, 14, 911},  // NPC gift: Miracle: Great Lightning Spear
{11020599, 0, 0, {1140, 0, 0}, 15, 911},  // NPC gift: Copper Coin
{11020607, 0, 0, {1150, 0, 0}, 16, 911},  // NPC gift: Sunlight Medal
{11200592, 0, 0, {1160, 0, 0}, 17, 911},  // NPC gift: Cat Covenant Ring
{11200593, 0, 0, {1170, 0, 0}, 18, 911},  // NPC gift: Divine Blessing
{11200594, 0, 0, {1180, 0, 0}, 19, 911},  // NPC gift: Ring of Fog
{11300590, 0, 0, {1190, 0, 0}, 20, 911},  // NPC gift: Soul of a Lost Undead
{11300591, 0, 0, {1200, 0, 0}, 21, 911},  // NPC gift: Humanity
{11310590, 0, 0, {1210, 0, 0}, 22, 911},  // NPC gift: Replenishment
{11310592, 0, 0, {1220, 0, 0}, 23, 911},  // NPC gift: Gravelord Sword, Miracle: Gravelord Sword Dance
{11310593, 0, 0, {1230, 0, 0}, 24, 911},  // NPC gift: Miracle: Gravelord Greatsword Dance
{11310594, 0, 0, {1240, 0, 0}, 25, 911},  // NPC gift: Twin Humanities
{11320590, 0, 0, {1250, 0, 0}, 26, 911},  // NPC gift: Titanite Slab
{11320581, 0, 0, {1260, 0, 0}, 27, 911},  // NPC gift: Dragon Eye, Dragon Head Stone
{11320593, 0, 0, {1270, 0, 0}, 28, 911},  // NPC gift: Dragon Torso Stone
{11400592, 0, 0, {1290, 0, 0}, 29, 911},  // NPC gift: Pyromancy Flame
{11400594, 0, 0, {1300, 0, 0}, 30, 911},  // NPC gift: Pyromancy: Fire Tempest
{11400596, 0, 0, {1310, 0, 0}, 31, 911},  // NPC gift: Pyromancy: Great Chaos Fireball
{11400597, 0, 0, {1320, 0, 0}, 32, 911},  // NPC gift: Pyromancy: Chaos Fire Whip
{11400598, 0, 0, {1330, 0, 0}, 33, 911},  // NPC gift: Pyromancy: Chaos Storm
{11400599, 0, 0, {1340, 0, 0}, 34, 911},  // NPC gift: Soul of a Hero
{11510595, 0, 0, {1350, 0, 0}, 35, 911},  // NPC gift: Ring of the Sun Princess
{11510596, 0, 0, {1360, 0, 0}, 36, 911},  // NPC gift: Blue Eye Orb, Darkmoon Blade Covenant Ring
{11510597, 0, 0, {1370, 0, 0}, 37, 911},  // NPC gift: Miracle: Darkmoon Blade, Darkmoon Talisman
{11600594, 0, 0, {1380, 0, 0}, 38, 911},  // NPC gift: Dark Hand
{11600595, 0, 0, {1390, 0, 0}, 39, 911},  // NPC gift: Red Eye Orb
{11600596, 0, 0, {1400, 0, 0}, 40, 911},  // NPC gift: Darksword, Dark Mask, Dark Armor, Dark Gauntlets, Dark Leggings
{11010598, 0, 0, {1410, 0, 0}, 41, 911},  // NPC gift: Miracle: Sunlight Spear
{11210590, 0, 0, {1500, 0, 0}, 42, 911},  // NPC gift: Dark Silver Tracer, Gold Tracer
{11210593, 0, 0, {1510, 0, 0}, 43, 911},  // NPC gift: Gough's Greatbow
{11210594, 0, 0, {1520, 0, 0}, 44, 911},  // NPC gift: Elizabeth's Mushroom
{11600580, 0, 0, {1401, 0, 0}, 45, 911},  // NPC gift: Dark Mask, Dark Armor, Dark Gauntlets, Dark Leggings
{11600581, 0, 0, {1402, 0, 0}, 46, 911},  // NPC gift: Dark Armor, Dark Gauntlets, Dark Leggings
{11600582, 0, 0, {1403, 0, 0}, 47, 911},  // NPC gift: Dark Gauntlets, Dark Leggings
{11600583, 0, 0, {1404, 0, 0}, 48, 911},  // NPC gift: Dark Leggings
{11020905, 0, 0, {1800, 0, 0}, 49, 911},  // Remastered only: covenant item (goods 131) on joining (flag 11020905)
{11510905, 0, 0, {1810, 0, 0}, 50, 911},  // Remastered only: covenant item (goods 132) on joining (flag 11510905)
{11010905, 0, 0, {1820, 0, 0}, 51, 911},  // Remastered only: covenant item (goods 133) on joining (flag 11010905)
{11600905, 0, 0, {1830, 0, 0}, 52, 911},  // Remastered only: covenant item (goods 134) on joining (flag 11600905)
{11320905, 0, 0, {1840, 0, 0}, 53, 911},  // Remastered only: covenant item (goods 135) on joining (flag 11320905)
{11300906, 0, 0, {1850, 0, 0}, 54, 911},  // Remastered only: covenant item (goods 136) on joining (flag 11300906)
{11200905, 0, 0, {1860, 0, 0}, 55, 911},  // Remastered only: covenant item (goods 137) on joining (flag 11200905)
{11510906, 0, 0, {1870, 0, 0}, 56, 911},  // Remastered only: covenant item (goods 138) on joining (flag 11510906)
{11400905, 0, 0, {1880, 0, 0}, 57, 911},  // Remastered only: covenant item (goods 139) on joining (flag 11400905)
{11310580, 0, 0, {1221, 0, 0}, 0, 890},  // NPC gift: Miracle: Gravelord Sword Dance
{11510580, 0, 0, {1361, 0, 0}, 1, 890},  // NPC gift: Darkmoon Blade Covenant Ring
{11510581, 0, 0, {1371, 0, 0}, 2, 890},  // NPC gift: Darkmoon Talisman
{11320592, 0, 0, {1261, 0, 0}, 3, 890},  // NPC gift: Dragon Head Stone
