# Prepare to Co-op Edition

Play all of Dark Souls together with up to three friends, from the Undead Asylum to the Kiln, without the
limits of the game's own co-op. A mod for Dark Souls: Prepare to Die Edition built on the DS1 FPS Unlock,
which it includes: its `xinput1_3.dll` is the FPS Unlock plus the co-op, switched on by
`PrepareToCoop` in `PTDE-Coop-FPS-Unlock.ini` (or the older `PTDE-FPS-Unlock.ini`). The co-op works with the FPS unlock on or off.

Since 2.9.0 the same mod runs on Dark Souls: Remastered too (`dinput8.dll`, the Remastered FPS Unlock plus the co-op,
with `DSR-Coop-FPS-Unlock.ini`), and the two editions play together. Prepare to Die Edition stays the master design:
the Remastered build is a port of it, and a bug found in either is fixed in Prepare to Die Edition first. This page
describes Prepare to Die Edition; [Dark Souls: Remastered](#dark-souls-remastered-290) below says where Remastered
differs, and how cross-play works.

It is inspired by Yui's **Seamless Co-op** mod for Dark Souls Remastered (`ds1sc.dll`, called ds1sc
below), which only exists for Remastered. Nothing of that mod is used: its behaviour was studied by reverse engineering and written again
for PTDE's engine. The goal of this first stage is a faithful port: the same items, the same rules, the same
session behaviour. Where PTDE's engine sets a hard limit, the port keeps the engine's limit; its four players were
raised to eight in 1.4.0 (`MaxPlayers`, docs/MORE-PLAYERS.md).

**Status:** release candidate for 1.0.0. Tested with up to three players on two PCs and a Steam Deck:
joining, invading, dying, resting, bosses, NPCs, area changes, cutscene travel, leaving and lost connections.

## How to play

1. Everyone sets the same `Password` and `PrepareToCoop = true`. Keep the other settings the same too (the
   host's world rules apply, but enemy scaling is worked out on each PC).
2. Rest at any bonfire. Each rest gives every co-op item you do not carry (as ds1sc
   does), so an existing character copied to the co-op save gets them at its first rest.

   | Item | Use | Usable |
   | --- | --- | --- |
   | Blessed Eye Orb | Create a co-operative session. Players with your password can join at any time, wherever you are. | outside a session |
   | Crystal Eye Orb | Join the session of a player with your password. You arrive at the host's last bonfire. | outside a session |
   | Chaos Eye Orb | Invade a co-operative session that allows invaders, as an evil spirit. A host (1.6.0) leads the whole party into another world together, and back (group invasions, below); again, it calls the search off. | outside a session; or hosting, with no invader in the world |
   | Abyssal Eye Orb | A guest or an invader returns home; the host disbands the session. | in a session; the host and the guests not while an invader is present |
   | Ominous Tome | Host: change the world rules (none, allies hostile, allies in teams, free for all; each use moves on). | host |
   | Dried Fingers | Host: taunt invaders; an invader searching for a world is 65% more likely to pick yours, and `InvasionCooldown` is off until the session ends. | host |
   | Cursed Pendant | Curse your own world: it counts as pure black World Tendency until you use the pendant again, and the NPC invaders come even while you are hollow. | your own world: alone or as host |
   | Crimson Blossom | Not used: one blooms with each death in a session (up to five; none when the team defeats a boss while you are down), each lowering maximum HP by 10% (`DeathDebuffs`, on by default since 1.1.0); it is given when the respawn warp goes and the reload keeps the world. The Death Knell's price gives one with `DeathDebuffs` off too (that setting is about deaths): the Blossoms held always lower the maximum HP and wither as below. They wither when anyone in the session rests (the health they took comes back), the whole team falls, or the session ends: a guest's as the trip home begins, a host's when it closes the world (Abyssal Eye Orb, Black Separation Crystal), with the health they took given back as at a rest (after the trip's load, on top of the health the guest has at home); and whenever the player is in the world with no session for 3 s (at home they lie in the own world's key array, which a visit to another world does not show, so one from a death at home came back after a visit). | never |
   | Bloody Mary (1.5.0) | Not used: the second death debuff (`BloodyMary`, on by default; the host's setting decides). The host counts the co-op deaths of its session (its own, `send_death`, and its co-op guests' `kDead`; invaders' not), up to five, and says the count in every State (`StateMore5`); any rest (its own or a guest's `kRest`) and a team wipe set it to none. The host says a new count at once (the next State goes out right away). Every game has a set of scaling rows for each count (world.cpp `g_row_sets`): maxHpRate = 1 + extra players x the health scaling + Marys x a third of `EnemyHealthScaling` (bosses: an eighth of `BossHealthScaling`), with rows of their own for a session with no other co-op player present (health x1 until a Mary comes). When the count changes, each living enemy's effect is pointed at the new count's row (`follow_count`, effect node +0x2C); the game works a living character's max HP out every frame (0xE6C850, HP above 0 only) and adds the growth to its health (+0x2F4, its growth reference), so the growth comes on top of the health it has (a buff, not a heal). An enemy at 0 HP or whose death has run (chr+0x1FF bit 5) keeps its row, so no count change touches a corpse's health in any game. A guest's enemy whose growth came on top of a host's report that had it already comes back down to the host's number (by no more than the growth). An enemy the game does not update gets the new max from `settle_max`, its wounds kept, and the growth reference moves with it, so the game does not add the growth again once it updates the enemy. The first build applied each enemy's row again instead: a new effect is not in force in its first frame, so the enemy stood at its own max for a frame and the whole scaling then grew back onto it (bosses healed to full); the games' numbers parted, and the host's HP report (SetHP with no death test) stood up copies that had died in another player's game (2026-11-03 test). The items follow the count in each game (coop.cpp `bloody_items_tick`; the Crimson Blossom's icon, a key item up to five, announced as it grows). | never |
   | Parchment of Deliverance | Retired in 1.8.0 (the user's call: a holdover from Remastered Seamless Co-op's NPC repair, and no NPC was ever lost in play). No longer given at a rest nor usable; one carried is taken out with the game's own RemoveItem (count 0: every slot, with the quick-bar cleanup) once the player stands in the world with no menu open (items.cpp `retired_tick`). Its param row and texts stay, so one in the Bottomless Box or an old save is still an item the game knows; it goes when taken out of the box. Until 1.7.0 it paid a soul level's worth of souls to set flag 755 and clear eight NPC flags, then returned the player to their last bonfire. | never |
   | Death Knell (1.5.0) | Go to another co-op player or their summon sign, for the death debuffs (knell.cpp). The ring (the Blessed Eye Orb's animation, 6060) opens the spectating view on the nearest co-op player standing in your world, else the first, 1.2 s later. From the ring the player stays down in its crouch while the view is open, and the others see it on their character: at the use (the bottom of 6060) that character's animations are held where they are (the animation set's speed, ChrCtrl+0x14 +0x64, at 0; `motion::hold_anims`), and the others hold our character the same way (`motion` kHold, let go with kRelease; held again whenever the game sets the speed back). It is still the item's own animation, so a hit lands and closes the view, and the game takes no roll and no weapon or item switch during it. The 2026-11-06 test held this with event animation 6066 instead (the dialog crouch, 6065 down, 6066 held, 6067 up): that is no crouch (the character lay on their back, twitching), took no hits, could be rolled out of, and showed no action prompt. D-pad left/right or the arrow keys choose among every co-op player of the session who stands (one in another map is named with their area; the camera stays on you), B or Esc, a hit, a boss fight or two minutes close it, from the ring on, and every close lets the crouch go (the speed put back, here and on the others' copies, so 6060 plays on and the player rises with its light); the game does not see D-pad left/right nor the left/right arrow keys meanwhile (its XInputGetState import is filtered, and so is the pad's own poll, the call at 0x643B5B, which FPS Unlock's controller follow replaces with a call of its own that reads XInput itself: until the 2026-11-06 late build the D-pad reached the game through it, and the weapon switches it asked for came out once the player could act; and so are its GetAsyncKeyState and GetKeyboardState imports and every DirectInput device's GetDeviceState and GetDeviceData, patched in dinput8's device vtables), so the weapons stay. While the view is open its prompt at the bottom of the screen (the overlay's, `overlay::set_prompt`) says "Summon yourself to <name>" (or "<name>'s summon sign"), where that is (the area, and how far away and how far up or down while it is in your world) and the buttons; A on the pad or Enter (hidden from the game meanwhile, as the arrows are) chooses. Until the 2026-11-06 evening test this was the game's own action prompt (0xD40310, the request "IF Action Button" makes every frame), which never showed during the held crouch (the game shows no action prompt during an item's use) and whose button never answered: the player could not tell whose summon sign the view was on. The choice lets the crouch go, and the bell's toll takes the player: event animation 6060, a knockdown that throws the player up into the air with a shake of the camera (6060-6067: launched, down, lying, up), which the others play on your character too (a knell animation, `motion` kKnellAnims). It was meant to be the eye orb's crouch again with its rings (the user's design), but 6060 is not the eye orb's use (that animation is the player's state machine's choice from the goods' use animation byte, among 62xx-65xx), and the rings made again on their own never showed (an effect slot from the frame tick, then in the TAE step, then a lasting effect at the feet: made and never seen), nor did the held crouch put back to its beginning bring them; the user kept the launch for 1.5.0. Any item use on the way is swallowed for 3 s. It takes you there 1.5 s later (should the knockdown not start, the player rises as before and goes 1.2 s after the choice, before they can act again); the D-pad and the arrow keys stay hidden from the game until the warp (1.2 s when the crouch was not held; until 1.5.0's crouch the press replayed the animation ChrCtrl+0x350 showed at the ring, which an item use does not set: nothing played, and the others saw a player stand and vanish): onto their character when it stands in your world on a loaded floor (its vtable +0x30C warp and their floor, as "Warp Character and Copy Floor" 2004[42] does), else a load into their map (`rules::place_next_load_at`: the placement takes the position they last reported, at most 4 s old, for the host as for a guest). The camera comes back to you there, so it never swings back and out again and the arrival is heard. You arrive with one of the game's two summon arrivals at random (6951 the summoned phantom's, with its white glow on any character, human ones too; 6952 the Warrior of Sunlight's "Praise the Sun"; the others see it from 1.5.0 on). Once it lets you act (its animation leaves ChrCtrl+0x350, or its length passes) the price comes: the stagger of a broken poise (2010, with the damage voice), a riposte's stab sound (c999999992 through the game's Play SE, 0xD6EA70), the HUD's warning line "! DEBUFFED !", one debuff picked at random (2.8.0, knell.cpp `settle_price`): a Crimson Blossom (as a death gives one; with `DeathDebuffs` off too) or a Bloody Mary for the session (the host counts it; a guest's game tells the host's with message 43, kKnellPrice; with the host's `BloodyMary` off too: both settings are about deaths), the other one when the one picked is at five (Blossoms held, `world::blossoms_held`; the session's Bloody Marys, `world::bloody`), and a Bloody Mary the host's game turns down becomes the Blossom; and your bloodstain, if one of yours lies in the world, keeps half its souls and humanity, rounded down (`rules::halve_bloodstain`: the record GameDataMan+0x1C, +0x38 souls, +0x34 humanity, that the pick-up pays from; none: nothing more). The souls and humanity you carry are kept, and a summon sign (below) costs the same as a co-operator. Up to 2.7.1 the price was a Blossom and a Bloody Mary both, and going to a co-operator took every soul and all humanity you carried (PlayerGameData `+0x8C`, `+0x7C`), as the Darksign takes them. A blade of the Darkmoon in the world it protects (`session::protecting`) pays a Crimson Blossom only: no Bloody Mary, nothing of its souls, humanity or bloodstain; its Blossoms wither when it goes home (`guest_go_home`), as any guest's. With `DeathKnellSoulLevel` a co-operator costs one soul level instead of the bloodstain's half, with "! SOUL LEVEL DRAINED !": through the game's own level-up apply (0xC75DD0) with one attribute point less, the last level Prepare to Co-op saw you gain (`PTDE-Coop-Levels.txt`, kept from 1.5.0 on; the game keeps no order), else one of the levels above your class's start at random; never below the class's starting soul level (CharaInitParam 3000-3009), and your HP kept, capped by the new maximum. **Summon signs** (1.5.0): in a session the Vigil Soapstone (below) leaves the player's summon sign where they stand, free, one per player (a new one replaces the last), not in a boss fight, a cutscene or while fallen. Each player sends theirs (message 42, kSign: map, position, facing) through the host on a change and every 5 s; one not heard of for 16 s is gone, and the session's end takes them all. The Death Knell lists the others' signs after the co-op players ("Summon yourself to <name>'s summon sign", with its area and, in your world, how far away; the camera goes to the sign, and the sign shown glows gold in your game, the Warrior of Sunlight's sign effect 118 in place of 100). The camera turns around the sign as around our character standing on it: the follow camera's target read (0xF02B68, the followed character's physics position) and the translation of the character's frame its matrix is built in (the call of 0xE72830 at 0xF04CD9) take the sign's point for our own character while the view shows a sign; the sign's map is kept loaded and the world drawn and streamed from the floor under it (its owner's floor, sent with the sign as kInfoMore5 names floors, `SignFloorMsg` after the whole of the old message; else one found by a cast), with that block's collisions loaded as ours. The bell goes onto one in a block in use here (not one the view loaded for itself) by a warp onto the collision under it (found by the floor cast below, `rules::floor_at`), else by a load placed there. Each sign is drawn in every game where its block is in use, its owner's too, with the game's own summon sign effect: `0xD34C20` (handle, 100, transform), the call the bloodstain's marker makes with its own effect (`0xDB6010`, 0x60), 100 being the white sign's (the sign manager's `0xDB1B8A`; 118 the Warrior of Sunlight's), held by its handle until it moves or goes (`0x547820`), and made again after a load. The game makes no sign of its own: the Vigil Soapstone has no effect of the game's, and the White Sign Soapstone, whose sign would offer the player to the game's own summoning, stays the game's. A co-op guest's join plays the same summon arrival (no price) in place of the game's own rise at the host's bonfire (6950, which the game plays on every guest it places, 0.15 to 1.2 s after the load): the frame that rise starts, the arrival replaces it (1.5 s standing without one, it starts by itself; a rise that still comes over it has the arrival started again), and only while the guest still stands in the host's world. The others start these animations (`motion` kAnim, sent whatever `BonfireAnimations` says) on the player's character once it can take them (session.cpp `knell_anims_tick`): active, with its physics, 0.1 s after it was first seen, its update rate then fixed to every frame (a character made a moment ago is not updated, and an event animation started on it was not shown or never ended). A joining guest's character is made in the others' games 0.5 to 0.9 s after they join (`0xD2A360` builds it the frame their player data is complete), so its arrival starts that late there; it then ends when the guest's own does (their report, which goes out the moment it changes), so the character does not stand on after them. One not started before the player's own animation would be over is let go. A Death Knell arrival comes the moment its player warped, before their next position: started at once, it played on their character still back where they rang the bell, and the arrival's light (the white glow, Praise the Sun) was made there, out of sight, while the character then jumped to them without it (2026-11-05). On a character that was here already it now waits until the character has jumped (2 m from where it stood when the message came), at most 0.4 s. The Death Knell does not go to a teammate in a cutscene or in a load: their reported position and map do not go together then (the crow's flight put the player at Firelink's landing point while their map was still the Asylum, and the load fell through the Asylum, 2026-11-04); each player's report says so (event animation 2 in a cutscene and through the load that follows one, 3 in any other load; older players take both for one they hold). **Invaders** (1.5.0, the user's design) may ring it too: the view lists the co-op players of the world (the invader's spectating list holds the other invaders; the session gives the knell the co-op players, `spectate::set_targets`), whom it only watches ("Watching <name>", no A), and the co-op players' summon signs, which it goes to (the host passes the signs on to its invaders as well, and an invader's game draws them). An invader arrives with the summoned phantom's arrival only (6951), whose glow TAE event 120 picks by the character's type: an invader is a black phantom in the host's world (the game makes them one on arrival; only a co-op guest keeps their own type), so the red glow (130) shows, in every game. A sign in a map not loaded here is reached by a load into the host's map, as for a co-op guest; an invader's leaves are the game's own, so for that one load (armed with the knell's placement, until it is over or 30 s without one) its own leaves (WarpNextStageKick and the party reset after it, the step's end, the map change, the after-load check) are skipped and it is marked as the host's world (Grok review 8fcccb69: the kick's leave ended the invasion once the load was over). That load also made the invader human (1.6.0 fix): the game keeps a phantom's own type pending in GameDataMan+0x60 for the next load, which in vanilla is always the trip home, and the knell's load applied it (chr type 2 before, 0 after: no red glow; 2026-11-07). For that load the invader's own phantom type is the pending one; once they stand it is set back on the character if it changed anyway (0x455FC0, as the game's arrival 0xEA15B0 sets it), and the earlier pending type is put back for the trip home. The others' games saw the invader's character at 0 HP for half a second during that load, and their party held it dead (entry state 5) for the rest of the invasion: a dead copy without its glow, gone from sight. Party upkeep now takes a party entry that goes dead while it watches the character for a death, as it takes 0 HP (its 1 s checks missed the half second), and rebuilds an invader's character too when the invader never died (no higher death count, no death message). A character made again keeps its entry's dead state (the game does not set it back), so an entry already dead when party upkeep begins to watch a character does not count: counted, the host's and a guest's characters were made again every 1.5 s in an invader's game after a team wipe (2026-11-07 14:43). No price: no stagger, no debuffs, no Bloody Mary, and nothing is said to anyone. An invader's game sends the Death Knell's animations (the crouch, the knockdown, the arrival), not the bonfire ones. The item descriptions hint at it ("not every ear that hears it belongs to a friend"; "a sign cannot choose who answers it"). Its icon (2159) is a cell of the atlas Icon21 the game leaves empty, painted in at load (assets/DeathKnell.png). | in a session, standing, not in a boss fight; the teammate not in one either |
   | Vigil Soapstone (1.5.0) | Leave your summon sign where you stand for the others' Death Knells (the summon signs above): free, one at a time (a new one replaces the last); the line "Summon sign placed" says so. Goods 389011, a co-op item of its own, given at every rest like the others, so that the White Sign Soapstone stays the game's own in a session too (the first 1.5.0 builds put these signs on it). The White Sign Soapstone's use effect (sfx 80) and the eye orbs' animation (6, the soapstone's too). Its icon (2160, the cell of Icon21 after the Death Knell's, painted in with it) is the White Sign Soapstone's own (EquIcon_2000, Icon20 in menu/menu_0.tpf) with its gold cord turned the Death Knell's hemp, the stone a cooler ash and two of the bell's barred feathers knotted to the cord's end (tools/paint_vigil_soapstone.py reads it from the game's archives; assets/VigilSoapstone.png). | in a session, a co-op player, not in a boss fight, a cutscene or while fallen |

   After a teleport or a load (the Death Knell, the Homeward Bone, the Darksign, the Homeward miracle, travel) the
   action prompt of what stood near the player before ("Rest at bonfire") is cancelled as the game does when the player
   walks away (0x456C40 on the action manager [0x137D7CC], MenuMan+0x814/+0x820): a bonfire's talk request stays
   registered until its own out-of-range pass cancels it, and a teleport skips that pass (1.5.0).

   The items are used like any other item (quick slot, the item animation); when one cannot be used it is
   refused the way the game refuses any item. Keyboard shortcuts do the same (`CoopHotkeys`): **Ctrl+F1**
   host, **Ctrl+F2** join, **Ctrl+F3** leave, **Ctrl+F4** invade. Each press is written to the log.
3. Another player's floating health bar shows their character's name with their soul level, ping and "lerp"
   (the smoothing their character is drawn with), or less (`OverheadPlayerDisplay`). The ping is this game's own
   round trip to that player, four times a second (1.4.0; before, a guest timed its host every 2 s and every other
   bar showed that player's own ping to their host). Everyone sees everyone's, invaders included (the
   game hides an invader's from the host and guests), except a player under Chameleon (SpEffect 1500), who has none. Joins, departures, deaths and changes to the
   world rules are told at the bottom of the screen, with character names (the game's own records of other
   players hold their Steam names). The bar is matched to its player by that record's name: by the Steam name, or by
   the record of the character matched to that player. Steam answers "[unknown]" for a player it has not heard of
   yet, as for a joiner whose hello came before they were in the lobby; that name was kept for the session, and the
   host saw the guests' Steam names on their bars instead of the line (2026-10-28). It is asked again until known.
   A record can also hold no name at all: an invader in the Kiln of the First Flame saw a 1.2.0 guest's bar with
   no name, soul level or ping (a Steam name of 22 characters, the record empty, 2026-10-29). A bar whose name names
   no one is known by its slot instead: slot *n* shows party entry *n* (`0x1012C30`), whose character is matched to
   its player as for the world rules.

**Your save.** With Prepare to Co-op on, the game uses `DRAKS0005.co2` (`SaveFileExtension`) next to
`DRAKS0005.sl2` in `Documents\NBGI\DarkSouls`. To play an existing character, copy `DRAKS0005.sl2` to
`DRAKS0005.co2` before starting. Vanilla play keeps using `.sl2`.

**Steam.** The game runs as Steam's Spacewar (app 480) while Prepare to Co-op is on. PTDE's own app (211420)
has had its Steam lobbies switched off since 2022, and Spacewar is the long-standing community route for PTDE
multiplayer. The game's own online features ride on its own Steam lobbies: each game keeps one, finds
others in it and connects to a few of them, and the messages, bloodstains, ghosts, summon signs and invasions
travel over those connections. Up to 1.8.0 the mod tagged those lobbies with the password, so all of it worked
between players with the same password. From 1.9.0 the tag is one for every Prepare to Co-op player
(`session::game_tag`, coop/steam.cpp), so messages, bloodstains and ghosts are shared by all of them, and the
game's own summon signs and invasions (and the covenants' summons, which are signs too) are off
(coop/vanillamp.cpp): the summoner's game opens no session for a player's sign (`0xDB3613`) and the sign
owner's game never joins one from the game's invitation (`0xDB481C`); the soapstones and orbs answer with a
note and are not used up. NPC signs and NPC invaders are not touched. The two tags never meet: 1.8.0 and 1.9.0
players do not see each other's ghosts or messages (co-op sessions are unaffected). `GameNetLog = true` puts the
game's own network messages (its DLNRD log, normally discarded) and its lobby calls in the log. ds1sc has no
such features (Remastered's online play needs FromSoftware's servers, which that mod replaces).

**Title screen.** While Prepare to Co-op is on, the title screen reads PREPARE TO CO-OP EDITION instead of
PREPARE TO DIE EDITION. The logo is the game's 512 x 512 `Title` texture (`menu/english/menu_local.tpf`) with new
edition lines, built into the mod from `assets/PrepareToCoop-Title.png` and swapped in as the game creates the
texture (`D3DXCreateTextureFromFileInMemory(Ex)`). To try other art, save it as `PrepareToCoop-Title.png` (or
`.dds`) next to `DARKSOULS.exe`: a 512 x 512 RGBA PNG on solid black. The game cuts "DARK SOULS" from three
pieces of it, (0,0)-(512,170), (0,170)-(512,340) and (0,340)-(155,510); leave those as they are. The edition
text lives in (155,340)-(512,510), and the original's lines fill (178,343)-(505,433), the safest fit. The
original text is about RGB 222, 203, 189. After changing the built-in PNG, run
`tools/embed_title.py` and rebuild.

Before the logo, the title screen plays `movWW/frpg_title.wmv`, which zooms the logo in and fades the edition line
in under it, ending on the texture's picture. The mod plays `PrepareToCoop-Title.wmv` in its place: the same movie
with the new edition line. Only the second line is repainted, moved, blurred and faded frame by frame the way the
original line is, and the movie ends on exactly the picture the menu then draws. The built-in copy
(`assets/PrepareToCoop-Title.wmv`) is written to the temp folder at start-up; a `PrepareToCoop-Title.wmv`
next to `DARKSOULS.exe` is used instead if there is one. `tools/build_title_movie.bat "<game>\DATA\movWW\frpg_title.wmv"`
makes it again from `assets/PrepareToCoop-Title.png` (Python with numpy, scipy, Pillow and imageio-ffmpeg);
it is encoded as WMV9 with Windows' own encoder, like the original, then built in by `build.bat`.

## What changes in a session

| Rule | Prepare to Co-op (as in ds1sc) |
| --- | --- |
| Guests | Keep their own body (human or hollow), level, items and progress. They pick up items, get their own enemy drops and boss rewards, rest at bonfires, level up and talk to NPCs. A drop the world gives once (an enemy that never comes back, a boss's rewards) reaches every player of the session: a player whose game did not roll it (loading, in a map their game had not loaded, or down when it died) gets their own roll into the inventory a few seconds later, and in a session such an enemy's floor drop goes into the inventory too (see One-time drops). The host's game decides its NPCs' deaths, and a scripted death waits while another player stands at the NPC (Oscar dies once the guest who talked to him walks away, not in the middle of the talk because the host stands in the hall). |
| Joining | A guest arrives at the host's last bonfire (where the host last rested; 2.9.0: also when the host has not rested since starting the game, where the game stands a player at that bonfire, in any map, the Undead Asylum's included: a guest rides the crow back as the host does). |
| Deaths | You respawn at your last bonfire in the host's world (the host's, until you rest at one yourself). The session goes on, the host's death included. A death keeps the world as it is: the enemies killed since the last rest stay dead in your reload, as they are for everyone else, host or guest. They come back at a rest, or for everyone after a team wipe. The enemies the others had hurt keep their wounds in your reload too. Every death is announced. After any load (a death, bonfire travel) each player's game builds the other players' characters again, and a player who died is rebuilt for the others as soon as they are back on their feet. |
| Messages | Joins, departures, deaths and the like appear in the box at the bottom of the screen that the game uses for "Phantom X summoned", and fade by themselves. The game's own summon texts and its "phantom returned home" / "sent home" boxes, which wait for a button, are not shown during a session. |
| Bosses and areas | Defeating a boss or crossing into another area no longer ends the session. Joining is never locked. Players roam the host's world freely. |
| Fog walls | The white walls that keep phantoms in the host's area are gone (boss fog stays). |
| World events | Every player's game runs the world's scripted events, not only the host's (`GuestWorldEvents`): a guest exploring alone meets the Hellkite on the Undead Burg bridge, starts boss fights, rides lifts and gets the event rewards. Progress (event flags) is shared. |
| Travel | Anyone can warp by bonfire, and everyone travels together. The host's warp takes every guest to the same bonfire. A guest's warp asks the host's game, which takes everyone there if the host's own world could: the host owns the Lordvessel and has rested at that bonfire (a guest's warp list shows the host's bonfires); otherwise the guest is told why not. A player with a menu open or in a bonfire animation (sitting, kindling) follows once it is over and is told so meanwhile; a player in a cutscene follows after it, and a player who has fallen follows once back on their feet. A guest's travel waits up to a minute for the host's menu, and the host's own warp replaces a guest's travel that is still waiting. Nobody travels while a boss fight is on (a standing teammate's included), an invader is in the world, a teammate is down (their respawn goes first), or a world is starting over after a lost boss fight. When anyone uses a Homeward Bone, the host or a co-op guest, the host goes to their last bonfire and every guest follows a moment later, as they follow a travel ("The power of the homeward bone consumes you..."); the bone waits for the same things as travel except a boss fight, which it takes everyone out of, as in single player (a teammate who fell in the fight follows once back on their feet), and takes one Homeward Bone from every co-op player when the trip goes, so one can be used only when every co-op player holds one ("Everyone needs a Homeward Bone: {name} has none"; a guest of 1.2.0 or older does not say how many they hold, and neither holds the bone back nor pays). The Homeward miracle does the same as the bone whenever the bone could be used, without a bone from anyone ("The power of Homeward consumes you..."); the game keeps it out of multiplayer, and in a session the host and the co-op guests can cast it. The Darksign does the same as the bone, without a bone, and costs every soul and all humanity, the host's and every guest's, taken when the trip goes ("The Darksign consumes your souls and humanity..."; a guest of 1.2.0 or older loses nothing). It waits for nothing but a world starting over after a lost boss fight: it can be used in a boss fight, while a teammate is down, and while an invader is in the world, whom it sends home first ("The Darksign was used in this world. Returning to your world..."; nobody wins that invasion). A guest whose death waits for a boss fight when the trip comes (spectating) respawns at once and follows once back on their feet. If the host is the one who has fallen, a guest's Darksign, or a guest's bone or miracle in a boss fight, still goes: the host's death goes ahead at once, and its respawn is at the bonfire everyone is taken to. None of them is a rest: the trip is a warp (`WarpNextStageKick`), and the enemies everyone killed stay dead, as after a bone in single player. A co-op guest's Homeward Bone, Darksign or Homeward miracle asks the host's game, which takes everyone to the host's last bonfire as for its own, at the same costs ("{name}'s Homeward Bone: its power consumes you..." on the host's screen), waiting up to a minute for the host's menu ("{name} wants to go home: close the menu to take everyone"), or tells the guest why not (a refused guest can try again at once); a trip whose guest leaves before it goes is called off and costs nobody anything; both need Prepare to Co-op 1.3.0 (with an older host the guest's items stay unusable in a session). (In ds1sc only the host travels; a guest's warp does nothing.) |
| Giving items | An item a co-op player drops from the inventory (anything the game lets them drop for other players: weapons, shields, armor, rings, souls) lies on every co-op player's floor, host's and guests' alike; the first to pick it up has it, and it is gone from every other floor (`ShareDroppedItems`, the host's decides). A player elsewhere in the world finds it on arrival. Invaders neither see these drops nor drop any for the co-op players. See Items: shared drops. |
| Bonfires | Lighting a bonfire for the first time lights it for every player. In the host's world a guest's bonfires are the host's: lit where the host's are lit, kindled as far as the host's are (the same Estus at a rest), and a guest's Kindle kindles the host's bonfire. Back home the guest's own bonfires are as they left them, plus any they lit on the way (unkindled). When anyone rests, every player's world resets (enemies respawn), and a teammate who fell and is spectating respawns. While a living teammate is in a boss fight nobody can rest (the bonfire is out of use, as with enemies nearby), so the boss is not reset in the middle of their fight. A player who sat down before the fight began stays seated with the bonfire menu (level up, attunement, the Bottomless Box, kindling, Reverse Hollowing): the rest that resets the world is behind them. Only the warp waits for the fight. If everyone in a boss fight fell while others waited outside, the rest that brings them back also reloads the world of every living player whose game had the boss awake, together with the fallen, so the boss starts over for everyone: the one who rested stays at that bonfire, another player in the area goes to their last bonfire. The reload waits until the one who rested leaves the bonfire menu (a load is not started from a menu); while the others wait, that player is told so at the bottom of the screen. The others see you sit down, rest, kindle, reverse hollowing and stand up (`BonfireAnimations`). |
| Key items | Entering another world, your key items stay at home (the game's own rule), so a guest cannot open what the host's world has not opened yet. A guest carries there the key items of their own that the host holds too, and one the host gets while you are there joins you at once if you have it at home (a 1.2.0 host). Only items that open the way and that no event takes back are carried: the keys, the Master Key, the Peculiar Doll, the boxes and the Rite of Kindling (not Embers, Lord Souls or the Lordvessel). Key items gained in the host's world come home with you, and stay with you through deaths and travel there. |
| Bloodstains | A guest who dies leaves their bloodstain where they fell, in the host's world, and finds the same stain at the same place when they are back in their own. |
| Progress | The host's world goes one way: into a joining guest's game (its state with the welcome, before the load, and again on arrival), never the guest's world into the host's: until its copy is the host's, a guest's game sends the others no flag and no run of a map event. From then on event flags changed in the session's world are shared with everyone, NPCs' included. What a guest's own game did there (its events, its talks, its pickups) is written to their own world too; a change another player's game made and only sent is not. A boss that dies while a guest is in the world counts for them wherever they stood: dead in their world too, its souls (the clear bonus, from the game that paid it) and items theirs. An NPC's step goes home only when that NPC stood at the same point in the guest's world before it (their whole range of state flags alike). A disaster of the host's world (the black phantoms of black World Tendency or the Cursed Pendant) stays there. |
| World rules | The Ominous Tome makes co-op allies hostile to each other (everyone can hurt everyone, but nobody locks on to an ally), splits them into teams (the host against the guests), or makes it free for all (everyone fights everyone and locks on to anyone, 1.4.0: a guest of an older version takes it for no rules, so the Tome skips it while one is in the world, and it ends when one arrives); invaders are always hostile. The Cursed Pendant makes the host's world pure black World Tendency (a player can also curse their own world without a session), and lifts the curse when used again: every map's disaster flag is cleared and the black phantoms of the current map die, as when the game's own events end a disaster. Each area with black phantoms starts its own disaster when a player enters it; the game checks every 600 s whether the world is still black and ends the disaster only if not, so in a cursed world the phantoms stay. The curse lasts through sessions but is not saved: after the game is restarted, or another character is loaded, the world is no longer cursed and disasters left from the curse end; otherwise white tendency events never happen and black ones only in a cursed world (with Prepare to Co-op on, world tendency is replaced in every world, as in ds1sc). In a cursed world the NPC invasions (Kirk, Paladin Leeroy, Maneater Mildred, Xanthous King Jeremiah) also come for a hollow player, whatever their covenant (the game has no covenant condition on them: their only tests are human form and the area's boss still alive); without the curse they need human form, as in the game. |
| Spectating | Bosses and invaders are fought as one team. Falling during a boss fight (yours, or a teammate's anywhere in the world) or while an invader is in the world, with another co-op player (host or guest) still standing, you do not die yet: after your fall the camera follows a living teammate in full colour, turned with your own stick (D-pad left/right or the arrow keys switch between teammates). While you watch, your game draws the world around that teammate and updates their character every frame, so a teammate far away is seen in full detail and moves smoothly. Your death ("YOU DIED", the lost souls, the respawn) goes ahead once the fight is decided: the boss is gone and no invader is left, every co-op player has fallen, someone rests at a bonfire, the host takes everyone home (Homeward Bone, Darksign, Homeward miracle; you follow once back on your feet), or after ten minutes. A boss's rewards come to the fallen too: every boss's common event 970 gives its first reward when its defeat flag turns on and the rest 5 s later, and ends at a load that finds the flag on, so the respawn waits until 7 s after a defeat flag turned on, leaving the last reward's box on screen for a moment (10 s at most after a won fight with none yet); a teammate who falls during that wait makes it a team wipe, and the respawn then waits for theirs as below. When every co-op player has fallen (a team wipe), the death text says "YOUR TEAM DIED" (every other death keeps "YOU DIED"), each respawn waits after it until everyone's death has got there, and then every game reloads at once: the boss and the enemies start over for everyone, as after a death in single player. |
| Invasions | With `AllowInvaders`, others can invade as evil spirits. While an invader is in the world, bonfires are out of use, the Abyssal Eye Orb, Homeward Bone, Humanity, Twin Humanities, Divine Blessing, Elizabeth's Mushroom and Fire Keeper Souls cannot be used; the Darksign (the host's or a co-op guest's) can, and sends the invaders home (nobody wins) before everyone goes to the host's bonfire at its usual cost. With `SealBossFogsDuringInvasions` (the host's, off by default; a guest takes it from the host's state, `StateMore2`), boss fogs stay shut for the host and the guests while an invader is in the world; off, they work as in vanilla (the host's entry sends the invader home). Nobody joins while anyone in the world is in a boss fight: an invader tries another world (a 1.3.0 invader's search passes over such a world; older invaders' searches do not list it), a co-op guest is told to come back when the fight is over. After an invasion ends, the world takes no other invader for `InvasionCooldown` minutes (default 3). An invader who finds no world that can take them is told why (a cooldown with the time left, a boss fight, a full world). An invader arrives at the game's own black invasion point for the play region the host stands in, else at the nearest one of the host's map within 30 m across and 6 m up or down, else, when the host's last bonfire is in the map the host stands in, where the game stands a player at that bonfire (the invader's game places them there, `WelcomeMore2.arrival`; for a 2.8.0 invader only the host's own rest point there), else on the host, as up to 2.8.0 (an invasion is never refused for want of a point; Firelink Shrine, the Undead Asylum and Ash Lake have no points; invasions are allowed there). A blade of the Darkmoon arrives the same way (2.8.0: always on the host). The invader wins when every co-op player has fallen (the host's death alone does not end an invasion while a guest stands; with a 1.0.0 invader it still does); when the invader dies the invasion fails. Invaders of one world are a team (1.3.0, a host of 1.3.0 or later): an invader who falls while another invader stands spectates them (spectate.cpp, with the other invaders as teammates), its death report says the invasion is not lost (`lost` 0), and the invasion is decided for all of them: every co-op player down (all win, the fallen too; a fallen one's held death then takes them home) or every invader down (each fallen one reports `lost` 2, so the co-op team earns a Humanity per invader). The fallen stay in the session, so no new invader takes their place, and InvasionCooldown starts once the last has gone. A boss that dies while an invader is in the world sends the invader home, as the game does (its boss-clear script), but an invader takes none of the boss's rewards: not the clear bonus souls (`GetClearBonus`, `0xD5DEB0`) nor the event's item awards to every player (2003[36]); an invader who arrived in a 1.2.0 host's world during a guest's Moonlight Butterfly fight was sent home 8 s later with 6500 of its souls (2026-10-26). An invader can drink from the Estus Flask (the game forbids it to invaders): up to 5 charges per invasion, any more are set aside on arrival and come back once home, so an invasion costs only what was drunk. With `InvasionRewards`, the winning side gets Humanity: the invader one per co-op player defeated (once home), or, when the invader falls, the host and every guest one each. |
| Enemy scaling | Every enemy gets more health, damage and poise per extra co-op player (`EnemyHealthScaling` ... `BossPostureScaling`, percent per player), with `VicinityScaling` (1.5.0, the host's, on by default) per extra co-op player whose game runs it: see Enemy scaling by vicinity below; bosses are the characters on team 7 and every boss with a health bar (the Bell Gargoyles are on team 6). The game's own co-op boss buff (2009[04], Lua_MultiDoping) is left out, as Remastered Seamless Co-op leaves out its ApplyMultiDoping: it came on top (the first gargoyle at 999 x 1.8 x 1.5). Enemies far from a player get the same scaled health in that player's game, so a fight ends at the same time in every game. The host's six settings are used by every game in its world (sent behind the state message, `StateMore3`): the host's game decides the enemies' health as a number, so a guest with other settings saw the host's whole Asylum Demon fill 95 % of its bar (x2.05 against x2.15, 2026-10-26). When the scaling changes (a player joins or leaves, the scaling first comes on), an enemy keeps its share of health: the game's own recompute kept the health it had lost in points (a hurt boss whole again when a player left), and the second Bell Gargoyle, which its own effect (SpEffect 5490) brings in at 48 %, came in whole. An enemy that has our scaling already is not given it anew when the player count changes: its effect is pointed at the new row and id (world.cpp `retarget`), and its share is put back in the frame the game has the new max. Taken off and applied again (until 1.5.0), the new effect was not in force for a frame, the enemy stood at its own max with its health cut down to it, the whole scaling then grew back onto it, and for up to half a second an enemy above its own max showed a full bar, which the host's HP report carried to the other games. A boss with a health bar whose fight has not begun in a player's game does not pass that game's "health at most X %" tests (X above 0): a reload's unscaled health, passed between games as a number, read 46 % on a scaled copy and brought the second gargoyle in during a Hellkite fight 200 m away. |
| NPC summons | The host and every co-op guest in human form can summon NPC phantoms (Solaire and the other white signs), and the NPC invaders come to a guest as to the host. Every other player, and an invader, sees the same phantom, also when they join later or arrive somewhere else in the world, and he fights the invader. A summon is the world's, whoever made it: it stays through anyone's death, rest or travel, through its summoner's leaving, and when the host closes the world; it ends with the NPC's death, a team wipe, or the host's Black Separation Crystal, which is the game's own phantom menu while a white NPC phantom is summoned. He does not take one of the players' places: the party list holds eight members (players and NPC summons), and an NPC can be summoned while there is room in it, also with four players or more. Every player gets a floating health bar before any NPC does; an NPC gets one of the HUD's seven when one is left (docs/MORE-PLAYERS.md). |
| NPC voice lines | What an NPC says, in a conversation or when it is hit or killed, is heard with its subtitle by every player whose character stands within 30 m of that NPC, not only by the player whose game made it speak. Each game turns the pages of its own copy (the voice ending, or its player pressing on); a listener's copy jumps ahead when the speaker presses on past it, and a page it has shown already is not said again when the speaker turns to it later. Cutting a line short carries over too. A line the NPC already says in a game is not started again there, and a game whose own player is talking to the NPC keeps its own line. |
| Shared light | Another player's Skull Lantern, Cast Light or Sunlight Maggot also lights your game. |

## How it works

### The base: the game's own session (the same base as ds1sc)

Reverse engineering `ds1sc.dll` shows that ds1sc does not replace the game's multiplayer
with its own: it builds the guest's presence out of Remastered's own session code. It creates the game's own
connection objects for each peer and feeds the game's session manager with synthetic session events; the
game's own netcode (player positions, enemies, objects, damage, event synchronisation) then runs as usual. It
replaces only the transport underneath (packet send, receive and pop by type), with Steam's
`ISteamNetworkingMessages`, because Remastered's sessions are brokered by FromSoftware's servers. A guest loads
the host's world as "someone else's world", exactly like a summoned phantom: its replacement of the game's
"own world" setter (`GameMan+0xB7F`, the twin of PTDE's `GameMan+0xB4F`) answers "someone else's" for guests,
and the event flags of that world are the host's.

PTDE's sessions are pure Steam lobbies and Steam peer-to-peer, which still work under Spacewar, so the port
needs no transport of its own for the game's traffic: the guest joins through the game's own session and
summon code and the game's own netcode runs over the game's own Steam channels. The mod's own messages (the
equivalent of ds1sc's packets `0x0B`-`0x1F`) travel on a private channel.

So the base is the same in both: the game's session, the guest in the host's world, the host's game in charge
of the world, and the mod's rules and synchronisation layered on top. Every system ds1sc
synchronises sits on this layer and can be ported:

| ds1sc feature | How it works there | PTDE port |
| --- | --- | --- |
| Enemy sync | the game's own session netcode | the game's own session netcode |
| World state (objects, doors, levers) | the game's own netcode plus event flags | the same |
| Event flags / progress | packets `0x0C` (guest to host) and `0x0B` (host to all) | flags relay (guest to host to all) |
| Activated bonfires | `Util_RequestLevelUpFirst` mirrored (`0x16`) | the same function mirrored |
| Bonfire rests | world reset mirrored (`0x14`/`0x15`) | the same |
| Host bonfire warp / Homeward Bone | `WarpNextStage_Bonfire` mirrored (`0x17`), host bonfire (`0x18`) | the same |
| Fog walls | multiplayer walls removed | the same |
| NPC quest lines | event flags shared; NPC flag repair (Parchment, retired in 1.8.0) | the same |
| Items from bosses and NPCs | each player gets their own (guest checks lifted), flags shared | the same |
| World rules, tendency, teams | own hooks on the team and tendency functions | the same functions in PTDE; teams written on the characters (PTDE inlines the team lookup) |
| World events for every player | event condition `EcTestMultiplayState`: "host" passes, "client" fails, two event lists | the same function in PTDE |
| Players after a load or a death | (part of its session emulation) | members put back on the game's character waiting list; dead copies rebuilt (in an invader's game too) |
| Spectating | the death event's dispatch held while a teammate lives (`0x1404A7740`), the HUD gauges retargeted | the same dispatch (`0xD66130` from the Lua HP test `0xD53B70`); the camera retargeted instead of the HUD |
| Six players | Remastered's six-player sessions plus patches for its character and object lists | **not possible without rebuilding PTDE's session and world limits (three remote players)** |

The one hard limit found is the player count. Everything else is a matter of porting more of the mod's rules,
not of changing the base.

### Finding and joining

The mod keeps an invisible Steam lobby (`ISteamMatchmaking`, `SteamMatchMaking009`) tagged with a hash of the
password, and talks to the other players on a private peer-to-peer channel (`ISteamNetworking`, channel 9;
the game itself uses channels 0 and 1).

Steam keeps one lobby search out at a time: a `RequestLobbyList` made while another is out cancels the one out, which
is never answered. After a load the game searches for players to link with, several times in a row (`0x722D10`), and
until 2.8.0 those searches cancelled the mod's, so a join made right after a load could fail once with "Failed to
find session". Since 2.9.0 `coop/steam.cpp` queues the mod's searches (a join's, a group's, the links', the count's,
a covenant's): one out at a time, sent only while none of the game's is out (the game's answer is seen through its
call result's handler, `0x7223C0`). One the game's search cancels goes again 0.1 s after the game's answer, the same
search asked for twice shares one answer, and one with no answer in 6 s is given up, as a lost one was.

1. The host's game opens a session the way touching a white sign does (`CreateSession`, `0xD2D4F0`). The
   room's empty-room timer and lock are kept off.
2. A guest finds the lobby, asks the host (`Hello`), and the host's game builds the same invitation it sends a
   summoned phantom (join type, flag and the session's `NRSessionSearchResult`, code at `0xDB44EE`).
3. The guest deserialises it and joins with the game's own guest code path (`JoinSession`, `0xD2D320`, as at
   `0xDB47A4`). The arrival point is where the host last rested at a bonfire. The host keeps that rest point in
   memory only, so a host who has not rested since starting the game has none; until 2.8.0 its welcome then gave the
   host's own spot, which can be inside an object (a guest stood inside Firelink Shrine's lever). Since 2.9.0 the
   welcome also names the host's last bonfire's map (`WelcomeMore2.arrival`), and the guest's game places the join's
   load with the game's own bonfire placement (`0xEFAA0C`: the bonfire's spawn point, `0xDE2150`, else the map's
   default point), once, for a load into another player's world in that bonfire's map; the host's spot goes as the
   join point only if that placement does not take. That holds for the Undead Asylum's bonfire too, which stays the
   host's last after the revisit's ride back (event 11810150 sets no respawn): a guest takes that ride as the host
   does (the event is in the list whose multiplayer tests fail, see World events). A 2.8.0 joiner, which does not
   know the placement, gets the host's rest point there when there is one, else the host's spot. The game then loads the guest
   into the host's world ("other world": separate event-flag store, own world saved for the return).
4. On arrival the game would turn the guest into a white phantom (`0xEA15B0`); the guest keeps their own
   chr type instead.

Players need the same co-op protocol: 1.0.0 to 1.4.0 speak 8, 1.5.0 speaks 9 (its scaling by vicinity, the Bloody
Mary and the Death Knell's price need every game of the session to have them). Lobbies and hellos also carry the
Prepare to Co-op version, which a later release can compare; when the protocol differs, both sides are told who
needs to update. An invader of 1.1.0 or later that finds only worlds of another protocol is told so without knocking
("Can't invade: these worlds have Prepare to Co-op 1.5.0", then "You have 1.4.0. Please update to invade them"); one
that finds a world of its own protocol goes there. A guest of 1.1.0 or later knocks, the host refuses it (welcome
status kVersion), and both are told ("Can't join: the host has ..."; "A player with ... can't join"). A 1.0.0
player finds every host by `ptdesc_ver` = 8, knocks, and says only "Failed to connect"; its host is told (an invader
as "An evil spirit with Prepare to Co-op 1.0.0 can't invade", once a minute per player at most).

Two more refusals keep the editions apart (2.9.0, `host_answer`, both games); the host turns away whichever player
comes second and is shown who and why (once a minute per player), and its "Answered" log line says it:

- **Status 7, `kEditionMix`.** A Prepare to Die Edition game of 2.8.0 or older cannot play beside a Remastered one:
  nothing of the Remastered game reaches it (game frames travel only as `kGameFrame`, which it ignores), so the two
  would share the world without seeing each other's characters, and the enemies the other game moves would stand
  still. A Remastered search never lists a 2.8.0 host (no `ptdesc_xproto`), and a 2.8.0 host refuses a Remastered
  knock by protocol (10 against 9: "Can't join: the host has Prepare to Co-op 2.9.0"). A 2.9.0 Prepare to Die
  Edition host takes both, one kind at a time; a 2.8.0 game is known by its hello (`HelloMore.arrival` 0, which every
  later hello sets; `g_pre_cross`). While a Remastered player is in its world, an older co-op guest gets `kVersion`
  (its own "Can't join: the host has Prepare to Co-op 2.9.0 ... Please update to join this host") and an older
  invader or blade `kRefused`, which sends it to another world. While a 2.8.0 player is in it, a Remastered joiner
  gets `kEditionMix` ("A player in that world needs Prepare to Co-op 2.9.0 to play with your edition"); an invader or
  a blade tries another world. A Remastered host takes only protocol 10 games, so it never holds a 2.8.0 game and
  never sends status 7.
- **Status 8, `kCrossPlayOff`.** Cross-play is always on (the user's decision U1, 2026-12-04: the two editions are
  one Prepare to Co-op Edition), and no release turns it off. The off path stays in the code behind one constant,
  `kCrossPlaySetting` in `config.h` (false: the `CrossPlay` key, which 2.9.0's test builds read, is not read; a
  `CrossPlay = false` left in an INI is only named in the log). With it read and off, a player is kept apart from the
  other edition whoever hosts, fellow guests included. A 2.9.0 hello says the joiner's setting
  (`HelloMore2.cross_off`, always 0 now; with cross-play on, a Prepare to Die Edition guest's hello to a Prepare to
  Die Edition host is the same bytes as before, and a 2.8.0 host reads the `HelloMore` part of a longer one as
  before). The host, of either edition, turns away a joiner whose hello says off while a player of the other edition
  is in the world, and a joiner of the other edition while such a player is in it. Every joiner that can get this
  status knows cross-play, and its own setting tells it which case it was: off, "A Remastered player is in that
  world, and your CrossPlay is off" (or "A Prepare to Die Edition player ..."); on, "A player in that world has
  CrossPlay off, so they can't play with your edition" (a test build's player). Invaders and blades try another
  world, and the joiner's notice comes after the next world has been tried.

The Steam lobby has room for 16 members, while a session keeps `MaxPlayers` players (8 by default since 1.4.0; the
game's own 4 before; the host and the others, guests and invaders together), which the host enforces when it answers. Players of other games that use Spacewar, or
knocks that never get through, can sit in a lobby but cannot fill it. Steam lobbies cannot remove a member.

An invader picks at random among the worlds that allow invaders. Dried Fingers make a world 1.65 times as likely
to be picked (1.5 before 1.4.0; the invader's game picks, so an older invader still weighs 1.5). Hosts from 1.1.0 on publish them as `ptdesc_fingers`: 1.0.0 invaders go to a `ptdesc_taunt` world
before any other, so with few players one host would draw all of them.

When the world picked cannot take the player (full, invaders refused there, busy for too long, gone, or no answer),
the next world the search found is tried, up to five worlds, with "Trying another world..." on screen. A host who
has had no character for 10 s (the title screen) is hidden from searches until back in the world: Steam does not
list a lobby that cannot be joined, for any version of the mod.

A lost connection to Steam (a network change) takes a player out of every lobby, and Steam deletes a lobby whose
last member left. A host whose game lost its own session at 21:34 and made it again could not be found by a search at
21:50, and had to close the world and open it again (2026-10-28). The host now makes a new lobby once two checks 5 s
apart find it out of its own (`steam::in_lobby`), or, while no other player is with it, once Steam reports the
connection back (`SteamServersDisconnected_t` / `SteamServersConnected_t`) or the game's own session had to be made
again. A guest or invader found out of the host's lobby the same way goes home at once ("Lost the connection to the
host") instead of after a minute of silence.

From 1.3.0 an invader's search lists every Prepare to Co-op lobby (`ptdesc` = 1) rather than only those with
`ptdesc_invade` = 1, and sorts them itself: a world in a boss fight (`ptdesc_boss` = 1) or on invasion cooldown
(`ptdesc_cooldown`: when it opens, in Steam's server time, `ISteamUtils::GetServerRealTime`, which every game reads
alike) is passed over without a knock; one that takes no invaders at all is left out. The answers count too: a 1.3.0
host answers a 1.3.0 invader `kBossFight` or `kCooldown` (with the seconds left, in a field behind the Welcome that
older games do not read) instead of `kRefused`. When no world can take the player, the line on screen says why:
"That world was invaded recently. Invaders can enter again in 2:15", the boss fight or full world, or for several
worlds a count of each and when the next one on cooldown opens.

`InvasionCooldown` (the host's, minutes, default 3, 0 to 10): when the last invader who arrived (`kArrived`) leaves the
host's world in any way (death, victory, the Darksign, its own leave, a lost connection, the host closing the world),
the host takes no invader for that long. Until then another invader may still join the ones in the world. The cooldown outlives the session, so a host who closes the world and opens
it again is still on cooldown. Dried Fingers (a 1.4.0 host) turn it off for the rest of the session: their use lifts
a cooldown that is running (`ptdesc_cooldown` = 0), and an invasion that ends while they are in effect starts none,
also when the host closes the world over an invader. The rules reset with the session, so the next one has
`InvasionCooldown` again.

A join whose game session ends before the load, with the joiner still at home, knocks once more by itself. In the
2026-10-25 test the first invasion of a world after an earlier invasion of it always fell through 0.5 to 3.5 s into
the join, by the game's own leave, and a second try always got in. That joiner had switched to the host's 30 updates
a second before the load; from 1.3.0 a joiner sends the game's own six a second until it stands in the host's world.
The game's leave of an invader is logged with its caller and the bytes the session has waiting for its members: the
send function leaves the session when a reliable message finds more than 1000 bytes waiting (`0xD2DAD1` ->
`0xD2D2F0`, Lua `OnIrregularLeaveSession`).

### Keeping the session

`FrpgSessionManagerImp`'s leave (`0xD2B460`) is called by many rules. The mod checks who calls it: the rule
leaves are skipped (boss kills via Lua `LeaveSession`, `WarpNextStageKick` from someone else's world, the end
of the in-game step on every load, the idle timer, the empty-room timeout, the host walking into another map
block, a load with fewer than two members, event restart warps), the party reset after three of them too
(`0xEA1CB0`); network failures, invasions and an intended leave still run. Lua `LockSession` does nothing.
The host's death would broadcast `LuaCallStart(4000, 1)`, which sends every guest home; it is not sent (an
invader gets the victory from the mod instead, once every co-op player has fallen). A guest's later loads (death, following the host) are marked
as loads into someone else's world while `MoveMapStep` (`0xEFC470`) decides which world to load.

### Spectating

The global event script registers `OnCharacterDead(99999, LOCAL_PLAYER, 'OnEvent_4000', everytime)`: the
Lua HP test (`0xD53B70`) fires it every frame while the local player is dead, through one call to the event
dispatch (`0xD66130`, stdcall kind/event/entity/extra with `esi` = the event system; kind `0xE` = dead), and
`OnEvent_4000` ignores the repeats with flag 4000. Remastered Seamless Co-op holds the same dispatch
(`0x1404A7740` from `0x1404CFAF0`) while a teammate lives during a boss fight (a boss gauge shown) or an
invasion, and lets it through once nobody is left; the game's own death sequence ("YOU DIED", the bloodstain,
the warp) then runs as usual. Prepare to Co-op does the same at `0xD53CF0` and also releases it when the fight
is over, someone rests, the session ends or after ten minutes. A living teammate's boss fight far away counts too
(their 1.1.0 player report says that a boss gauge is up in their game). In the 2026-10-18 test the host fell 60 m
from the guest's Taurus Demon fight, with no gauge of its own, and reloaded at once. The session host's game
decides every enemy's HP for the others (`0xE40FE0`: it writes each changed HP into WorldChrMan's handle table and
the guests set it), so its fresh Taurus, at full health without the scaling applied yet, went to the guest's game,
where the scaled demon (x2 for two players) dropped to half its health. Where Remastered points the HUD's HP and stamina
gauges at the spectated player (a fake `GameDataMan` for the gauge code), PTDE's camera is retargeted: the
in-game step (`0xEFD2F0`) hands ChrCam's update (`0xF14320`) the debug "player" (`[0x137D648]+0xEC`, read by
the menus and the pad too, so not usable) or else the local player (`0xEFDB1F`); the teammate's character is
handed over there instead, and the death camera's flag (`WorldChrMan+0x40`, set at `0xE8332E` when the local
player dies) reads clear for that character only (`0xF1457A`). The cameras turn by the followed character's controller input (`ChrCtrl+0x244`, else `+0x54`: the vector at
`+0x40`; `0xF04B2C`, `0xF18AFA`, and `0xF1B2AE` writing back), a remote player's being the network's; while a
teammate is followed those reads take the local player's controller, as Remastered's camera hook does. The
picture greys while the local player is dead: the in-game step (`0xEFE74B`) fades FadeMan's channel 6
(`[0x13786B8]+0x130`) to 1 while the player's dead flag is set, and the tone correction (`0xEAE930`) takes that
much saturation away; while a death waits the test reads alive and the channel is cleared. A boss gauge is EMEVD's (`2003[11]`): the
Asylum Demon's goes off when the boss dies or when the local player leaves the arena, and a dead body stays.

**Lock-on** (2.9.0). LockTgtMan's update (`0xDBACD0`, every frame) looks for targets around one character, picked
as the camera's is (`0xDBAE35`): the debug "player", else the local player. That character's position, height
(`+0x204`), facing (`ChrCtrl+0x68`..`+0x88`) and team give the range, the cone and who is hostile, and it is left out
of its own candidates; the target found goes to LockTgtMan and the camera (`LockTgtMan+0x1024`, `0x482B20`), not to
that character. So a spectator's lock-on reached only the enemies around their own body, wherever the camera was
(2026-10-18, Taurus Demon: it worked once the host came near the guest's body). While our death waits and the camera
follows a teammate, the search starts from that teammate, as their own game's does; what the update writes on the
searched character (its lock flag through `0xE67B30` and the target point `chr+0x130`/`+0x138`, all from `0xDBC846`)
still goes to our own character, the game's own choice. The death's wait only: the Death Knell's watcher stands, and
its lock-on stays its own. Remastered: the `GetCameraChr` call at `0x40B309` and a mid-hook at `0x40BC26` that puts
`[rbp-0x80]` back.

**The view around a far teammate.** A game draws the world as from the floor its own player stands on: FieldArea's
update (`0xDE85D0`) takes that floor (`+0x30`, from the local player's `chr+0x29C`) and from it every block's draw
and display groups (`0xDE2C60`: map pieces, objects, characters), the area's light and the connected blocks. A
spectator's body stays where it fell, so a teammate far away was seen in the far area's low-detail models and was
not drawn at all, and the game updated that character less often (its update rate `chr+0xF4`, lower far from the
local player), so it moved in jerks (2026-10-18). While a teammate is followed, the floor they stand on goes into
FieldArea's one-update slot (`+0x34`) every frame, when it is a collision of a block loaded and in use here
(checked every frame: the pointer can outlive its block), and their update rate is fixed at "always", as the event
command "Set Network Update Rate" (2004[34], `0xD6D780`: `chr+0x1FD` bit 0, `+0xF4` = 0) does; both stop when the
view does. The map we are in still follows our own floor.

With `SpectateStreaming` (1.5.0, on by default) the view also loads what our game has not loaded around the
teammate, and treats the characters around them as the ones around us:
- **Their map.** A teammate in a block our game has not loaded has no floor here (2026-11-03: the Undead Burg seen
  from the Asylum), so nothing around them was drawn. While they are followed, the block of the map they report is
  wanted on every WorldRes update (`rules::view_map`: its `+0x61`, before each `0xDD9E30` call, as for a cutscene's
  map), as a floor under them that connects to it would want it (in use 0.3 s later in the 2026-11-04 test).
- **Their floor there.** Another player's character gets its floor from what its physics touches (`0xE65E10`), and
  in a block loaded only for the view it touched nothing: it had no floor all along, and nothing was drawn from it
  (2026-11-04). The view finds the collision under them as the game finds the local player's when it has none
  (`0xDE8280`): a shape cast in the physics world (`[0x137D5DC]+0x14`, filter 0x28, from 0.5 m above their physics
  position straight down for 0.5 m, an `hkpAllCdPointCollector` sorted by `0x7E0FA0`), the first contact whose body
  belongs to a HitIns of a block in use, given to their character as its floor (`SetFloor 0xE6E580`, which leaves a
  player's character where it stands). It is looked for every 0.2 s while they have no floor here or stand in the
  view's own block, so it follows them, and taken back (`SetFloor(0)`, as the game does to the party's characters at
  a map switch, `0xDE36E0`) before the view lets that block go. The world is then drawn from it as above; the blocks
  it connects to load as they would for us. A block nobody wants any more is unloaded by the game two frames later,
  so it goes when the view does.
- **The characters around them.** WorldChrMan's per-frame pass (`0xE3F630`) gives every character its update rate
  from a visibility test, an overlap with the draw groups of the local player's character (`chr+0x274`, `0x456B70`,
  `0x42DB10`/`0x42DAA0`: no camera in it),
  and a rank by distance from that character (the 10 nearest every frame, the next 10 every second frame, the rest
  every fifth: `[0x137D648]+0x28` and `+0x2C`; one off screen within 40 m every fifth, else every thirtieth). Around a far teammate the enemies failed that draw group test and ranked
  behind everything near us. While a teammate is followed the pass takes their character for ours (`0xE3F68A`:
  `mov ecx,[edi+3Ch]; mov eax,[ecx+28h]`, checked to be one of WorldChrMan's players each time). Our own character
  then failed the test far from them and was updated every fifth frame (its LOD path, `vt+0xA0`), so the camera,
  which turns by our character's input, barely turned and the Death Knell's prompt missed the button (2026-11-04):
  our own rate is fixed at every frame meanwhile (`chr+0x1FD` bit 0, `+0xF4` = 0), and put back after.
- **Their area's look.** The colour grading and the other draw parameters that follow the player come from the floor
  of one character, the debug "player" (`[0x137D648]+0xEC`) or else the local player: the in-game step (`0xEFE4C3`)
  hands its floor (`chr+0x29C`) to `0xEAF340`, which sets the lens flare, shadow, depth of field, tone map and tone
  correction ids of that floor's MSB part (`HitIns+8`: the part's ids at `+0x58` `+7`..`+0xB`, made area << 8 | id
  with the area at `HitIns+0xE` by `0x42E430`), each blended in over 0.5 s (`0x10002F0`), and puts the character's
  `+0x294` (the floor's value SetFloor writes, `0xE6E68A`) in the draw state's `+0x38`. Every area's
  `a%02d_DrawParam.parambnd` is loaded with the world (`0xDE7AA0`), so a floor in another area gives that area's
  look. Far away the teammate's area was drawn with ours (2026-11-05: "the color grading / the lighting looks
  incorrect when spectating someone from far away"): while a teammate with a floor is followed (the Death Knell's
  view or after our death) both reads take their character (`0xEFE4C9` `mov eax,[esi+0xEC]`, `0xEFE4EF`
  `mov esi,[esi+0xEC]`), the debug player still first, so we see their area as they do; without a floor under them,
  ours as before.
- **The enemies there.** Around a teammate in another map the enemies were not there at all (2026-11-05). A character
  is updated, and its model placed (`0xE6AA30` hands the model its display groups), only while its map entity is
  active (`[chr+0xC]+8` == 2; WorldChrMan's pass gives any other rate -1). Every frame the streaming update
  (`0xDE7C30`) builds each block's streaming mask from the floors' draw groups (`0xDE2AE0`, needing `HitIns+0x78`
  bit 2: the floors in the extra slots at FieldArea `+0x44` and our own `+0x3C`, else what the back-read around us
  wants), writes it to that block's WorldBlockChr (WorldChrMan `+0x20`, 0x98 each, `+0x1C`), and asks for each
  character's entity (`0xE3E870`: `[chr+0xC]+0xC` = 2 when its display groups `chr+0x264` meet its block's mask; the
  entity's state machine `0xE6AC50`, run for every character from the field update `0xE3EB40`, follows the ask).
  The teammate's floor is in an extra slot while we follow them, so their block's characters should be asked for
  already; after the game's own asks (its call at `0xDE81F0`) the same rule is applied again with their floor's draw
  groups (`HitIns+0x20`) to the characters of their floor's block. The pass gives a character that fails its draw
  group test the rate of the block we stand in only (FieldArea `+0x14`, compared with `chr+0x5C` at `0xE3F966`:
  every 5th frame near the origin, every 30th farther, else none); the teammate's block counts as ours there while
  the pass takes their character. While we follow a teammate the log says every 4 s what the characters of their
  block are doing here (alive, near them, entity active, asked for, groups meeting their floor's, updated, seen, with
  a model, and the nearest one), so a test shows which step leaves them out if they still are.
  The 2026-11-05 evening test's log showed it: in New Londo seen from Darkroot the game asked for the enemies around
  the teammate itself (8 asked, none by our rule), and they stayed at entity state 1, 107 of 108 with no model; once
  we stood in New Londo, 10 went active with their models. State 1 waits for the character's resources (`vt+0x28` =
  `0xE67E30`: its load machine `[chr+0x18]+0x10` at 6) and for its floor's collision in the physics world (`0xE68DB0`:
  `[chr+0x29C]+0x50` == 6, unless `chr+0x1FD` bit 5). Which collisions are in the physics world is decided per block
  every frame by `0xDD2EE0` (from `0xDD43A0`, called by the streaming update's `0xDD1C40` with FieldArea's streaming
  floor `+0x3C` and the block we stand in `+0x14`): a collision is needed (`HitIns+0x7A`) when its groups meet the
  masks the back-read around us wants, when it is our floor (fully), or, in the block we stand in, always (its low
  collision). The teammate's block was none of these, so their enemies' floors were never loaded. While a teammate is
  followed, that call for their block (`0xDD43D7`) is given their block as the one we stand in and their floor as the
  one loaded fully: their block's collisions are in the physics world as they are for them, the enemies on them come
  in, and their floor is ready for the Death Knell's warp.
- **The hero light.** The point light the game keeps around the local player (`ChrLanternSlot`: its light from the
  floor part's lantern id, `+0xC`, updated by `0xDF9960`, on while the character is active and seen and `chr+0x1FE`
  bit 7 is set, which the in-game step sets on every player who is not a phantom) is attached in each update of the
  local player only (`0xE79770`: `vt+0xA4` is "is the local player", then `0xE05760` with `eax` = `chr+0x2B4`, its
  attach slots, and two variant flags), and a slot nobody asks for in a frame goes. Another player's character never
  had one, so a teammate followed far from us stood in the dark (2026-11-05). While a teammate is followed their
  character is given it every frame as the game gives ours (the plain light, both variants off); it goes by itself
  when the view ends.
- **The Death Knell** goes to a teammate standing in a map the view loaded for itself by a load, as it did before
  (`rules::view_only_floor`), not by a warp.

**A team wipe reloads every game at once.** Each game reloads its own world after a death, so a wipe starts the
world over in every game, but only if the games reload together. With each death going ahead on its own, the
first game to wake in its new world met the boss and the enemies from a game still in the old one: the network
went on following that game for them, and the new world's boss flags went into the old one (the Asylum Demon
already standing on the hall floor, then jumping from there and falling through it). After a wipe the respawn
warp (`WarpNextStageKick`, `0xD62930`, which every death reaches: the bonfire case of the regen switch at
`0xD763E0` for one's own world, `WarpSelfBloodMark` for a guest) waits as limbo did, and limbo's own release when
everyone has fallen waits there too. Each player reports where its respawn is for the death it reports: not at
the warp yet, waiting at the warp, or gone (message 21 on every change, and a byte in the 1.1.0 extension of the
player report every second, through the load as well). A new death starts it over. The host waits for every
fallen guest that announces the feature and is not at its warp yet, up to 15 s; a guest waits for the host's warp
to go, up to 25 s: the host's "went" (kept once seen, as the host's first report after standing up sets its phase
back), or the host standing again since the wait began. Every death's warp says it went, wipe or not, so a guest whose death reaches its warp after the
host's already went follows at once, and the host does not wait for a guest that went before it (one that died
alone). A warp that replaces the waiting one (the trip home) drops the wait. Players from before this never wait
or are waited for. A player who fell counts as dead in their reports until their respawned character exists, so a
wipe lasts through the loads. Another player's character that a load threw away is asked for again only once that player reports standing in the world: asked
for during their load, it came out invisible and could be walked through. Nor is it asked for while they still get
up at their bonfire (event animation 6950, about 2 s long, starting up to 0.6 s after a respawn or a Homeward Bone) or hold any other event
animation (up to 20 s after they stood): asked for then, it could be walked through and showed none of their attacks
for as long as it lived (the host's character on the guest, made 2.3 s after the host stood again, twice). From
1.5.0 the waits around that are margins only: a player's report goes out at once when their death or the event
animation they hold changes (and once more 0.15 s later, in case that one is lost), not only once a second; they
count as back 1 s after reporting standing (above the 0.6 s before the rise begins, so the rise is in their report
first) and as up 0.3 s after reporting no event animation; party.cpp looks four times a second, from 0.5 s after our
own load, and asks for a rebuilt character on the first look that finds the slot empty. In the 2026-11-03 test the
others' characters came 3.4 s after our own respawn, and ours in their games 5.3 s after we stood; now about 0.6 s,
and the rise plus about 0.6 s. A
character first seen while its player reports being dead or loading is rebuilt once they are back. The character
taken out for a rebuild is remembered per player slot until the slot is seen empty (5 s at most): the new one can be
made at the same address, and taken for the old one on its way out it was never checked again, so it lived through
the player's next deaths unrebuilt, invisible but for its health bar, until a team wipe (2026-10-28, twice).

Even together, one game's load ends a little before another's, and the other games' enemy positions wait in the
session's queue meanwhile; the first frame after the load takes them all (`0xE57D01`). Net handles are the same in
every load of a map, so a position from another game's last moments of the old world went to the new copy of that
enemy: the Taurus Demon stood where the team had fallen, its AI held off by its event and moved by no game, and its
entrance leap from there took it off the bridge (2026-10-25). After a reload that starts the world over (a team
wipe, a lost boss fight) the positions that come in during the load and for 1.5 s after are dropped, so the enemies
stay where the map makes them until the games send positions from the new world.

**A death keeps the world.** In vanilla a death reloads the world with every enemy back. In a session only the
game of the player who fell reloads, so the enemies the team had killed came back in that game alone: after the
host's death the host's game decided their HP for the others (`0xE40FE0`), and in the guests' games their bodies
got HP again and could be locked on to without moving or taking damage (2026-10-18); after a guest's death they
stood up in the guest's game, and the host's game, where they stayed dead, never sent anything that put them down.
The game already has what a summoned phantom needs: a list of the world's dead characters ("CHR " list, built by
WorldChrMan `0xE3E540`: per character set of a map block a key, the count and a bit per character, dead when its HP
is at most 0 and its param does not leave it out), which the host sends a joining phantom once (`0xD30910`,
packet 15) and a map load applies (`0xE40EC0` from `0xEFCE7A`: GameMan's own-world copy at `+0xBCC` in one's own
world, `GameMan+0xB4F`, else the host's copy at `+0xBC4`; each marked character is killed in its dead pose, `0xE44150`
-> `0xE6B4E0`), and then frees (`0xEB9580`). The phantom's arrival uses the host's copy up, and a death clears the
own world's (`ClearMyWorldState`, right before `WarpNextStageKick` in `SoloPlayDeath_2` and `PartyGhostDeath_2`).
Now, in a session with a co-op teammate, an individual death's respawn warp hands the game a list for the reload
(the game's own setter, `0xEB9910`, so the load frees it with the game's heap): the host's game gets its own list
merged with the guests' (dead in any game is dead), and a guest's the host's list, with its own for the map blocks
the host does not have loaded. While a co-op teammate is down, the host sends a fallen guest its list, and a guest
a fallen host its own, each time it changes (message 22, every 0.5 s at most); a list that comes during the load,
before the load takes it, replaces the one given at the warp, so a kill during the load is kept too. A team wipe
and a rest during the death start the world over as before, and a load that did not take the list drops it. Which
of the two a reload is, is decided when its warp goes, after any wait, and every game must decide the same for the
same deaths: each player's "went" (message 21 and the player report) says whether its reload keeps the world, and a
later reload follows the teammates that went before it. One that kept the world means ours keeps it too (the
second of two deaths that came seconds apart, before either player had seen the other's); one that started it over
is part of the same wipe (in a wipe the host's warp goes first, and the guests' follow it). With none gone yet, it
is a wipe when every other co-op player is down. A player from before this gets no list and brings the world's
dead back in their own game, as before.

The hurt enemies go with the dead (1.3.0). A reload makes every character it brings back whole, so an enemy a
teammate had worn down stood at full health in the fallen player's game alone while the other games went on from
where it was: the Black Knight a guest had hit before dying stood whole for the guest, and died in the host's game
part of the way through the guest's second fight (2026-10-23). While a co-op teammate is down each game also sends
them its hurt enemies (message 28: the net handle `chr+0x78` = block << 11 | place, which the game's own HP and
damage sync use to name a character in every game, with HP and max HP), and the reload that keeps the world puts
each one down to the same share of its max HP once the scaling of its health is in place (the host takes the lowest
share any guest reports). Health only goes down this way. An enemy the game does not have ready at once (its map
block not loaded, or the scaling of its health not in place yet) waits as long as the world is kept (2.9.0; up to
2.8.0 only 20 s, so a skeleton 60 m from Vamos's bonfire stood whole for a guest who respawned there): until a rest,
our next load that starts the world over, or its death here, and a further kept load (another death, the Death
Knell) carries the ones still waiting into its own list.

The scaling of an enemy's health is an effect, and the game works an enemy's max HP out of its effects only while it
updates that enemy: one far from the player of that game (its update rate) kept its unscaled max HP with the effect
on it. HP and damage go between the games as plain numbers (`0xE40FE0` sends the session host's HP, `0xE413B0` the
damage), so that copy took the same hits as a nearby, scaled one and died first: the host at Firelink saw a hollow
of the Burg die at 14/85 HP while the guest's copy stood at 43/114, each down 71. Such a copy now gets the scaled
max HP from the mod (the damage it took kept), 1.5 s after the scaling went on, as the game itself gives it once the
enemy updates again; what the mod wrote is put back when the scaling comes off while the game still has not
updated the enemy.

**A rest after a lost boss fight reloads too.** Only a load puts a boss fight back to its start: the boss, its fog
and its flags. A rest restarts some of the fight's events, but they end at once when the fight has begun (the Asylum
Demon's `11810310` while `11810314` is on, the Taurus Demon's `11015382` while its own flag is on), or put the boss to
sleep again without moving it back (most bosses' `11xx5392`), and the boss-room flag `11xx5393` and the other working
flags are cleared only by a load. In vanilla nobody rests during a fight, and a lost fight always ends in a load. In a
session every game in the map runs the fight's events (the runs are shared), so a teammate who waited outside kept
the fight going in their game after the fighters fell. In the 2026-10-18 test the host rested to bring back the guest
who fell to the Asylum Demon: in the host's game the demon stayed awake on the floor, won the network's bids against
the guest's reloaded game (where it slept on its perch with its AI off) and walked into it without a health bar or
music. Now each game notes the bosses (the 32 with a health bar) whose fight began in it since its last load: an
event switched the boss's AI on (Set Character AI State, `0xD6C3F0`; off puts it back to sleep), an event played an
animation on it (every one in the maps' events belongs to a fight), our own boss gauge shows it, or a standing
teammate reports it on theirs (`boss` in the 1.1.0 player report). The last two came from a second test: the guest
fought the Taurus Demon far from the host, whose copy of the fight's run stopped at "wait for the leap to end" (an
animation does not end on a copy the network moves), so the switch never came there and the host's rest left its
fight going. A rest, ours or another player's, while such a boss still lives reloads that game at its bonfire. It is
decided at the rest, before the rest restarts the events. Every 1.1.0 game reports its reload phase for each rest
(message 23, reliable, with the rest's id, which the rester puts in the rest's message and the host passes on): none,
waiting or ready. The player report is not used for it: it is unreliable, so one from before the rest could come
after it and read "none" for a reload that waits. A reloading game is waiting while its menus are open, until every
teammate's phase for this rest has come (one that never answers is given up after 5 s), or while a fallen player is
not at their respawn warp yet (up to 15 s), then ready. The reloads go once none of them is still waiting, and the fallen's
respawn warps go once none is pending, so every game reloads at once, as after a wipe. A fallen player waits as long
as such a teammate is heard from, with no time limit (leveling at the bonfire can take a while, and a fallen player
who reloaded first would meet the old world's boss); the teammate is told every 8 s that the others are waiting for
them to leave the bonfire (or close the menu). A guest's reload stays in the host's world and starts its copy of the
host's temporary flags over, as a death reload does.

**A death that does not reach its respawn.** A death is the global script's chain `OnEvent_4000` ("YOU DIED") ->
`SoloPlayDeath` -> `SoloPlayDeath_TextWait` -> `SoloPlayDeath_1` -> `SoloPlayDeath_2`, which asks for the respawn
warp and clears flag 4000; `OnEvent_4000` ignores the death while a return to the title is asked for
(`GetReturnState`, `[[0x13784A4]]` > 0) and starts it only while flag 4000 is off. A guest who fell after the host
once never got to the warp: no respawn for the rest of the session, and a rest changed nothing. In the 2026-10-17
evening test every guest death after a death reload stalled with flag 4000 on and no return to the title: a load at
home clears flag 4000, a guest's death reload stays in the host's world and kept it, so the next death never started.
That reload now clears it with the temporary flags, and a death that begins with it still on says so in the log. A
death that has not asked for its warp 15 s after it went ahead (not counting a wait for the fight, limbo, the team or
an open menu such as the indictment menu) first has a return to the title that never happened dropped, then is
finished with `SoloPlayDeath_2`; another player's rest finishes one that has waited over 10 s. A rest heard between
a fall and its death event (about 3 s) counts as well: the death goes ahead instead of starting to wait for the
fight that the rest has already reset.

### Invasions: arrival, boss fogs

The maps' MSBs hold one black invasion point per play region: a region named `黒侵入ポイント` with entity id
map base + 4000 + the play region's number (the Undead Burg's play regions 101000 ... 101210, the collisions'
`PlayRegionID`, have points 1014000 ... 1014210; seventeen maps checked, the range holds nothing else; Firelink
Shrine, the Undead Asylum and Ash Lake have none). The game keeps the player's play region at `PlayerIns+0x284`
and turns it into the point's id the same way (`0xD6BB50`: id / 1000 * 9000 + 4000 + id). The host picks the
point of its own play region from the loaded maps' regions (`WorldPointManImp`, `[0x137D6E8]`, as `0xD6C490`
looks one up), else the nearest point of its own map within 30 m across and 6 m up or down, else (2.9.0) its last
bonfire when that bonfire is in the map the host stands in (the invader's game places them there with the game's own
bonfire placement, as for a co-op guest; a 2.8.0 invader gets the host's rest point there), else its own position, as
up to 2.8.0: an invasion is never refused for want of a point. A blade of the Darkmoon arrives the same way (2.8.0:
always on the host's position). The host
sends it in its answer as the invader's arrival (the game's summon position, `GameMan+0xA80`/`+0xAB0`, map
`+0xAA4`). The play region's own point is the game's choice; the nearest point is the mod's, for the places that have
none (Firelink Shrine, the Undead Asylum, Ash Lake, the stretches between play regions). Until 1.3.0 it was any
point within 50 m in a straight line: from Firelink that could be one of the New Londo Ruins below, behind a lift
the host had not used yet.

A boss fog's entry is an EMEVD "Action Button - Boss Room" (`3[19]`). Its test (`EcTestActionButton`, `0xBBD7E0`)
greys the button out for a Gravelord or Path of the Dragon phantom in the party (invade types 7 and 10) or state
effect 185; any other invader leaves it open, cannot follow (the fog takes living players and white phantoms),
and is sent home by the host's entry (`2009[06]` Issue Boss Room Entry Notification: Lua 4068 `ReportBossArea`
-> `Failed_BossAreaMission` on the invader, `0xEA2C80` drops black phantoms from the party). With
`SealBossFogsDuringInvasions` (the host's, off by default; sent behind the state message in `StateMore2`, which earlier
versions do not read) Prepare to Co-op adds "an invader is in the world" to those reasons at `0xBBD86C`. Each player reports whether a boss gauge is shown in
their game (an addition behind the status message that older versions ignore); while one is, the host answers
invaders "refused" (a 1.3.0 invader "boss fight") and its lobby's `ptdesc_invade` reads `0` and `ptdesc_boss` `1`.

**Rewards** (`InvasionRewards`). The game's own rewards never come in a session: the invader's victory script
(`TextEffectEnd_PK_Success`) asks for item lot 16581, which PTDE's `ItemLotParam` does not have, and a host who
killed the invader kept 0 humanity in the 2026-10-17 test. So each game gives its own player Humanity (goods 500,
silently, with a line at the bottom of the screen), once standing in the world. An invasion has one outcome, and the
invader's game decides it: its victory gives it one Humanity per co-op player the host counted ("Defeat {} players"),
handed over once it is home; a death of its that lost the invasion is flagged in its death message (`lost`, a byte
the 1.0.0 message already had and leaves 0 for deaths), and every host and guest that hears it gets one Humanity,
fallen players included. An invader who leaves or drops gives nobody anything. Any death that loses the invasion
counts, a fall included, as the invasion's outcome already did. Only what reaches the inventory is counted and
announced: Humanity that does not fit (a full stack) is tried again every 30 s.

### The invader limit and group invasions (1.6.0)

**The invader limit** (`ExtraInvaders`, the user's design). A host of 1.6.0 takes at most N + `ExtraInvaders`
invaders at once, N being its co-op players (the host and the admitted co-op guests heard from in the last 10 s);
`ExtraInvaders` is 1 at the least, so the limit is never under N + 1. The invaders counted are the admitted ones,
fallen ones who spectate a standing teammate included (they keep their places, 1.3.0), and the places held for a
group (below). A knock over the limit is answered `kFull`; `MaxPlayers` still counts everyone together (the room check
is unchanged, the held places counted in it too). The lobby says how many more invaders the world takes now,
`min(limit - invaders - held, room - players - held)`, in `ptdesc_inv_room` (published every second when it
changes); a 1.6.0 invader's search passes over a world at 0, counted as full for the line it shows when no world can
take it. Older invaders know nothing of the key and are answered `kFull` at the door; older hosts keep no limit.

**Group invasions.** A host whose world is open (Step Hosting), with no invader in it, uses the Chaos Eye Orb or
Ctrl+F4 (`coop.cpp` lets the orb be used while hosting; `session::invade` hands it to `group_invade`). Every co-op
guest must be of 1.6.0 (their hello's version), have arrived (`kArrived`), stand, and not be in a load or a cutscene
(their report's event animation 3 or 2); the host must stand in its own world, with no boss fight in the world, no
trip of the party's pending. The search runs while the world stays open to co-op players and invaders alike, a host
alone included (the user's design: a search is no shelter from invasion; its lobby keeps `ptdesc_invade` as it was, and
the world answers knocks and other groups' asks as usual). An invasion of the world comes first (the user's: two
parties after a fight should have it, not lose it to the group's leaving): an invader admitted to the world (from its
welcome on, while it still loads too), or places the world holds for another group (a yes to its `kGroupAsk`), keeps a
search from starting and calls a running one off ("An invader came into your world: the search is called off"). Each
second those checks run again, with the group's own players; any failed one (a fall, a boss fight, a trip) calls the
search off. A player who comes in during the search is not checked and stays out of the group. The orb again calls it
off.

The search lists the worlds an invader's search finds (`ptdesc` 1) and keeps those whose host is of 1.6.0 or later
(the same protocol, and `ptdesc_mod` at least 1.6.0: an older host keeps no invader limit), that take invaders, are not
on cooldown or in a boss fight, and have room for the whole group by `ptdesc_inv_room`. The others are counted by why
they were passed over, for the line shown when none is left. One is picked as an invader's search picks (Dried
Fingers weigh 1.65), and asked: our game enters its lobby beside our own (Steam lets a user be in several lobbies; the
game's own session is one more) and sends its host message 46, `kGroupAsk` (protocol, version, the least `MaxPlayers`
among the group's games, the group's Steam ids, the host first). That host checks what it checks for an invader's knock
(AllowInvaders, InvasionCooldown, a boss fight, a load or its player down; a world whose own group is searching says
yes as well, and the places it then holds call its own search off, so the group coming in finds it there) and whether
the whole group
fits its invader limit and room, and answers with message 47, `kGroupAnswer` (a `WelcomeStatus`; the places it had).
A yes holds a place for each of the group's ids for 45 s (`kGroupHoldFor`, the user's choice): the limit and the room
count it for anyone else who knocks meanwhile, and each of the group who knocks takes their own place whatever the limit
says by then (a co-op guest of that world who left meanwhile does not undo the promise). A place is taken when its
player is admitted; one not taken within the 45 s is anyone's again, and its player, should they still come, knocks
as any invader does (admitted if the world has room by then). No answer within 2 s, or a lobby
that cannot be entered, counts as busy and the next world is asked, up to five. The host takes `kGroupAsk` and
`kGroupAnswer` from players outside its session (the asker is only in its lobby); while in another world's lobby to
ask, our host ignores the Bye of that world's players (it takes a Bye only from players it knows).

Once a world says yes, the host checks its world and group once more (no invader in it, none on the way; those the
places are held for who can still go: else the search is called off and the places there lapse), tells each of them,
message 48, `kGroupGo` (the world's lobby and the group), and closes its world as the Abyssal Eye Orb does. Only now
does the world stop taking invaders: the close hides its lobby and answers no knock (one waiting for its answer is
dropped). No invader is ever in the world as it closes, so none is sent home and no invasion is cut short. The Bye goes
after `kGroupGo` on the same channel, and a guest who is already on its way home for the group ignores the
Bye (its own line, "Your group invades another world. Going home first...", stays). The guests go home, as a join
leaves from one's own world (`guest_on_welcome` needs it), and the host's close finds them gone. Each player knocks on
the world as an evil spirit, the host 0.15 s after its world is closed (which takes at most 1.5 s when its group leaves),
a guest 0.4 s after it stands at home (the rise at its bonfire, 6950, is no reason to wait): an ordinary invader's join of
that lobby (no search), admitted on the place held for it. In the 2026-11-07 tests the second invader of every group had
its join ended before its load (session leave returning to `0xD2D0EC`), always 10.6 s after it had left its host's
session. That is the session's lone-member timer (`FrpgSessionManagerImp+0x1EC`): the member handler (`0xD2E841`) sets
it to 10 s when a session's members drop to one, `0xD2D080` counts it down and at 0 ends the session unless the join is
at step 3, then turns it off (-1). Neither a join nor a session's creation sets it back, so a join begun within 10 s of
leaving a session died at the 10th second; the group's host got in only because its own join took 9.3 to 9.6 s, and
"the first invasion after an invasion falls through" (2026-10-25) was the same timer. It is now stopped (-1) before
every join (`guest_on_welcome`) and every session we create (`host_ensure_game_session`), with its leftover logged. A
join the game still ends at home while its leave is going (state 7) waits up to 2.5 s for the leave to end and knocks
again once (`retry_join` needs state 0). Joins are not made to wait for one another (a one-at-a-time rule was tried and
left out, the user's choice). Steam lets a player's first packet through only once the receiver accepts their
session, and a request that came before the host accepted it (before Steam said they had entered its lobby) waited for
Steam to ask again, 3.4 s later (the second invader's knock arrived 3.3 s after they entered the lobby, the first's 12 ms
after). The world that holds a group's places accepts each of them at the ask, keeps its group's host accepted when it
leaves the lobby after asking, and each of the group accepts that world's host at `kGroupGo` (which names it); and every
game accepts a session request from a member of its lobby when it comes (`steam::set_accept_check`), not only once Steam
says they entered it. Accepted only, nothing sent: bbc197f also sent each of them a no-op the moment they entered the
lobby or were named at an ask (`open_link`), and with that every ask of the 2026-11-07 15:58-18:03 tests (five, three
hosts) went unanswered and Steam's link to the asked host timed out (error 4), most likely the two first packets crossing:
the ask waited past the 2 s the asker gives a world (now 4 s, `kGroupAskWait`, longer than Steam's second try), whose leave then
closed the link. Joins showed the same 3.4 s more often with it. A world that does not answer is reported as "not
answering", not "loading or fallen". There they are invaders like any
others, one team with an outcome for all (1.3.0). A knock of the host's that does not get it there (refused, the join
fell through, or not home and standing to knock within 120 s, `kGroupLeaveFor`; the same for a guest) sends message 49,
`kGroupOff`: a guest not let in yet stops knocking (one already let in
invades on), and the group gathers again as after an invasion.

Back home after the invasion (every session's end leaves the group's state as it is), the host opens its world again
0.25 s after it stands at home ("Your world is open again: your group is coming back") and sends message 50, `kGroupBack`,
with its new lobby straight to each of the group who is not in that lobby yet, every 0.75 s: no lobby joins them any more,
so each guest accepts the host's P2P session every 2 s while the group lasts (every session's end closes the channels
to its players). A guest waits at home ("Waiting for ... to open their world again...") and joins that lobby as a co-op
guest 0.4 s after it stands at home once it has the lobby, arriving at the host's last bonfire. One who gets home before
the host waits; one still invading when the host is home keeps the lobby for when it is.

The players need not get home together (Grok review a55ef919): a guest whose knock failed is home at once while the
host invades on, and a host whose connection dropped is home while the others fight on. So no side waits a fixed time
from its own return. While out (joining, invading, on its way home) the host tells the group every 5 s that it is
(`kGroupBack` with lobby 0), and each other player not yet on its way back into the host's world tells the host the
same (message 51, `kGroupHere`, which a host takes from players outside its session). A guest waiting at home gives up
after 90 s without a word from the host, counted from its own return at the earliest ("... did not open their world
again"); the host, its world open again, sends its lobby to each other player for as long as they keep saying they are
out, and lets one go after 90 s without a word from them, counted from its world's opening at the earliest. Anything else
a player starts meanwhile (an orb, a hotkey) ends the group for that player, and their silence then ends it for the
others.

A group of one (a host alone) goes the same way: its world stays open while it searches, closes for the invasion, and
opens again after it. Older guests and older worlds ignore messages 45 to 51, so a group goes only with players and into
worlds of 1.6.0 or later; the co-op protocol is unchanged (9), and 1.6.0 plays with 1.5.0 otherwise.

### When a player leaves

When a member's character is taken out of the party (`0xEA2A10`), the game looks at that member's summon type
(`0xD79380`, remote player data `+0x110`). Type 0 is the master of the world: the game shows "Disconnected
from master of world", requests a save and arms the event script's `OnLeave_Limit`, which five seconds later
sets the sign warp and sends the player back to where they were summoned from. A co-op guest keeps their own
body and has no summon type, so a host took every departing guest for the master and was warped to a summon
point that never existed: the title screen, and a save without a floor under it. The return home is no longer
armed in one's own world (nobody else is the master there) nor for a co-op guest (the session takes them
home), and `SetSosSignWarp` (`0xD5E070`) is refused in one's own world.

The host's Abyssal Eye Orb disbands the way the game ends a session after the Black Separation Crystal: the
guests are told and leave, the game's own member-left code takes their characters out of the party, and when
the host is the last member the game's own leave (`0xD2B460`) closes the session. A guest's or an invader's orb
takes them home; an invader's works while it is in the world (until 1.4.0 only its Black Separation Crystal did),
the host's and the guests' do not.

The Black Separation Crystal (goods 103, SpEffect 7) is the game's own wherever no seamless session is on, the
Lautrec invasion in Anor Londo included. The player's update (`0xE512A0`) takes a session client (`0xD2A430`) to
the Lua leave (`0xE5136A`) and anyone else to the host's phantom menu (`0xE51371`, `0xC2B4D0`). Neither fits a
seamless session (the Lua leave is skipped there, and co-op guests keep their own bodies, so the menu has nobody to
list), so in a session a guest's or an invader's crystal takes them home as the orb does, and the host's closes
the world, but for two cases where it is the game's own: an invader in the world, and a white NPC phantom
summoned (by anyone; loaded, or with its map away). The menu lists the party's loaded white phantoms
(`0xC3F0B0`: up to two, character type 1, so never a co-op guest), and "send home" (`0xC3FCF0` -> `0xEA2E90`)
shows the notice, takes the NPC out of the host's party (`0xEA2A10`) and sends packet 49 `{handle, 0}`, on which
every other game takes its copy out the same way (`0xEA2DD0`, through `0xEE30C0`). A guest's crystal never
manages them.

A player who drops off without leaving (a crash, a lost network, a Steam Deck put to sleep) is noticed by the
silence: every player sends its status each second. With nothing heard for 10 s after Steam reports the link
lost, or for 60 s in any case, the host shows "{name} lost the connection", tells the other players and stops
sending to them; a guest or invader who stops hearing the host goes home ("Lost the connection to the host").
The game itself takes the lost player's character out when Steam gives up on the link. A guest or invader who
comes back from more than a minute of sleep goes home at once (measured by the wall clock: under Proton the
game's tick count stops while a Steam Deck sleeps); after a shorter one, the host answers anything they send
with "you were dropped" and they go home. The host answers pings only from players in the session, and a pong
alone does not count as hearing from the host. Time in which a game was not running at all is not counted as
anyone's silence.

When a player leaves the lobby without a Bye (an invader the game sends home after their death), the host tells
the guests as well. The Ominous Tome, Dried Fingers and Cursed Pendant say what they did, to the host and to the
guests.

### A guest's bonfire menu

The bonfire talk (`t<map>0<nn>.esd`, the same script at every bonfire) builds its menu with
`AddTalkListData(row, text, flag)` (talk command 1:19, `0xFCF69A`): a row is only added when its flag is on.
Level Up, Kindle and Reverse Hollowing need `11810000` (set when the player leaves the Undead Asylum),
Reinforce Weapon, Reinforce Armor and Repair need `250`, `251` and `252` (the smithboxes and the Repair Box),
Attune Magic `719` and the Bottomless Box `258`; kindling past the second level asks for `257` (Rite of
Kindling) through the talk script's GetEventFlag (function 15, `0xD495EC`). These flags describe the
character, but a guest's active flag store is the host's world, so the rows were missing or followed what the
host owned. When the talk script reads one of them (return addresses `0xFCF7D6` and `0xD4966C` of the flag
getter `0xD38C40`), a guest gets the value from their own world. Nothing else reads it from there: the world's
own events in the host's world (the Asylum's, for example) keep the host's state.

Kindling and Reverse Hollowing signal through flags: the menu sets `760` while kindling and `762`/`764` during
Reverse Hollowing, and common event 763 plays the Reverse Hollowing ceremony and then the sitting loop on the
local player whenever `762` is set. Shared progress had sent those to the other players, so a guest's Reverse
Hollowing sat the host down wherever they were. Flags that describe one player are no longer shared: `250` to
`258` (owned boxes, Rite of Kindling), `702`, `706`, `710` (Lordvessel: bonfire warp), `715`, `717`, `719`, `740`
(class), and `750` to `765` except `756` (curse and parasite, Oswald's absolution and curse removal, status
messages, the bonfire ceremonies). Before, a guest's Lordvessel gave the host bonfire warp, and a host's
Bottomless Box was written into the guest's own world.

A guest keeps the chr type they joined with, and every arrival in the host's world puts it back. Reverse
Hollowing in the host's world (hollow to human) now updates that type, so the next death or bonfire warp, and
the trip home, keep the guest human.

### Bloodstains

The death penalty (`0xD78B10`, the event script's `UpDateBloodMark`) records the stain at the start of the
player's death replay (`PlayerIns+0x5E0`) in their own world, and at the place they were summoned from
(`GameMan+0xAE0`) in someone else's. A co-op guest was never summoned from anywhere. As in ds1sc, that test answers "own world" for a co-op guest, so the stain is where they fell. Creating the marker
(`0xDB6010`) and picking it up (`FrpgEventConditionSelfBlood`, `0xD5B330`) do not depend on whose world it is.

`UpDateBloodMark` is the last step of `SoloPlayDeath_2`, after `WarpNextStageKick` and the clearing of flag 4000.
While a respawn waits (a team wipe, the reload after a lost boss fight) the kick returns without a warp, the player is
still dead, and the death starts over every five seconds or so; each pass wrote the stain again with what the first
had left, 0 souls and 0 humanity (2026-10-23: a guest's 2594 souls and 2 humanity from the Taurus Demon fight were
written over three times while it waited, and the stain it picked up held nothing). One stain per death is written
now (the call at `0xD66204`); the next goes after the player has stood up again.

### NPC voice lines

An NPC's lines come from its talk script (`t<id>.esd`), and each game runs every NPC's script for its own player:
the one who talks to the NPC, or whose script reacts to a blow or a death, hears the line and sees its subtitle, and
the others did not (a Crestfallen Warrior's death line showed only in the killer's game, 2026-10-12). Each NPC with a
talk script has a talker (`0xA8` bytes, made per map by `0xD43400`): `[0x137D7C8]` keeps groups (`+0x14` count,
`+0x18` array of `0x1C`), each group its maps' talk managers (`+8` count, `+0xC` array of `0x3C`), each manager its
NPCs (`+0x18` count, `+0x14` array of `0x2C`: `+0x10` the NPC's talk id, `+0x14` its talker). The talker's player at
`+4` holds the talk id (`+0xC`), the TalkParam row of its line (`+0x10`, -1 none), the page on screen (`+0x14`), a
paused line (`+0x28`/`+0x2C`) and the NPC's handle (`+0x44`, -1: found by its talk id). The talk id is the MSB part's,
the number of its script (Oscar in the Undead Asylum: talk id 181602, `t181602.esd`, entity 6023), not the entity id.
The game finds the NPC by it with `0xE3D560` (thiscall(WorldChrMan, talk id) -> handle; each block's table `+0x58`
count, `+0x5C` pairs {talk id, handle}) and `0xE3E3F0` (esi = WorldChrMan, edx = handle). The first 1.3.0 test build
took it for an entity id: it found no character by it, so no game ever sent a line (Oscar, 2026-10-29).

TalkToPlayer (talk command 1:1, `0xFCEB24`, through `0xD46BC0`, which follows the TalkParam chain) starts a line with
`0xD455C0` (eax = row, stdcall(player, a2, a3)); the player's tick (`0xD45430`) turns the page with `0xD453D0` once the
voice ends or the player presses on; `0xD44410` stops a line that ran out, was paused or was cut short. `talk.cpp`
hooks the three (the start and the stop by detour, the tick's page call `0xD45521`): a line our game starts on an NPC,
each page it turns to and a line it cuts short (not one that ran out: the others' copy runs out as well) go to the
others as message 33 (`kNpcTalk`: talk id, the line, the row, a2, a3, and whether a line began, a page turned or the
line was cut short; the host passes a guest's on). A game whose player stands within 30 m of its own copy of that NPC
starts the same row on that NPC's talker, with the handle cleared for the call so that no character turns towards the
local player. A talker already saying a line of its own game's is left alone; one saying another game's line takes
the new row (or stops). When a game's own script then makes the NPC say the line it says already, the line is not
started again. Each copy turns its own pages, so a listener's copy goes at the voice's pace while the speaker may
press on or wait: in the host's Firelink talk with the Crestfallen Warrior the host's pages turned only when the host
pressed on, the guest's copy ran ahead by itself, and each of the host's later turns made the guest hear a page again
(2026-10-29). A listener now takes a turn only to a page its copy has not shown yet, and keeps a line its copy ran
out of for 2 minutes, so the speaker's later pages of it are not said again. The voice and the subtitle are the game's own; the item use block
while an NPC speaks (`[0x137D7C8]+0x78C`, as in a single-player conversation) comes with them.

### NPC summons

The host summons an NPC phantom (Solaire and the other white signs) in its own game: the sign's NPC (`SosSignMan`,
`0xDB3D7F`: entity at sign `+0x34`) becomes a phantom (`0xE407F0`: character type `+0x70`, team through `0xE66AB0`),
joins the party (`0xEA2510`, entry type 2), and packet 48 tells the session {character handle, two party values, the
type, the summon effect}; the host sends the same to every member who joins later (`0xEA2900` from the member-join
handler). Each other game looks the handle up (`0xE3E340`) and does the same to its own copy of the NPC. Character
handles are `0x10000000 | block << 14 | place`, the block numbered in the world's block list (WorldChrMan is made once
with room for 27 blocks), so a handle names the same character in every game that has that block loaded. In vanilla
every player stands in the host's map; a co-op guest or an invader who arrives somewhere else does not have the
block, the lookup came back empty, and the packet loop read through it (`0xEE3036`, reading address 0x70): the
guests' crash on joining a host with Solaire summoned (2026-10-23, two dumps). Now:

- packet 48 goes ahead only with a character in our world (the call at `0xEE3023`); packet 49 (an NPC phantom's state,
  `0xEA2DD0`, which looks the character up again) likewise (`0xEE30C0`);
- the host sends which NPC each of its phantoms is (message 27: entity id, handle, type, party values; on a change,
  to each newcomer, and every 3 s while there are any), and every guest's and invader's game turns its own copy into
  the same phantom as soon as that NPC is in its world, also after its own loads (a reload makes a fresh, unsummoned
  copy). An NPC the host no longer lists leaves their party the game's own way (`0xEA2A10`) after 3 s;
- the party's update (`0xEA2FD0`) reads a member's character with no check in states 1, 3 and 4; a guest who walks
  away from the NPC unloads its block, so an entry without a character waits (`0xEA2FFC`) until it is back;
- the session's end keeps the host's NPC phantoms (and its own entry) in the party, as the game is when alone with a
  summoned NPC: the Black Separation Crystal closed the world over Solaire and the mod's settling of the party took
  his entry, so his health bar went and he stayed;
- in one's own world, an NPC entry whose character is no longer a phantom (the host's own reload made it anew) leaves
  the party, as the game's party reset at that load would have done;
- no wall keeps a phantom in its area in a session and the party is not reset at a map-block change, so the NPC can
  follow the host far enough for its own map block to unload: its character is gone until the block streams back,
  as a fresh copy. The summon goes on meanwhile (the host keeps announcing it, it keeps its place and stays through
  the session's end), and the fresh copy becomes the phantom again; a real load (a death, a rest, travel) ends it;
- an NPC phantom does not take one of the game's four places (until the 2026-10-25 build it did). The party list held
  four entries, so with four players and an NPC one character had none in each game, and an NPC summoned into a
  full list none of the game's summon handling. Since 1.4.0 it holds eight (docs/MORE-PLAYERS.md, partylist.cpp),
  an NPC's sign is held to those entries rather than the players' limit, and the floating health bars come from
  every other player first and the party's NPCs after them.

An invader's game turns Solaire into a phantom too, so he is hostile to the invader there and his blows land (before,
the invader saw a plain NPC who swung and never hit). Older hosts send no list: a 1.3.0 guest then follows packet 48
alone, without the crash.

**A co-op guest's summons (1.4.0).** Every game runs the NPC signs' events (they test "host" and "human", which a
guest in human form passes), but the signs' filter (`0xDB1050`) threw a guest's away: it places no sign in a session
as a client (`SessMan+0x90 == 6`, or the scripted summon's slot `PMI+0x7C` in use, `0xD2A430`) or in another player's
world (`GameMan+0xB4F == 0`). For a co-op guest an NPC's sign (`+0x88` = the NPC's entity) now passes that test as in
the host's game (`0xDB10A0`); players' own signs keep the game's rule, and invaders get none. The game then summons
for the guest as for the host (`0xDB3BF0`: the phantom, the party, and packet 48 to the session, `0xDB3E6E`).

A summon is the world's, whoever made it. Every game that has the NPC loaded, the host's among them, makes its copy
the phantom on packet 48, and from then on the host's game holds it in its party as one of its own summons: it goes
out on the host's list (message 27), stays through its summoner's death, rest, travel and departure (the summoner's
reload makes a fresh copy, which the host's list turns into the phantom again, as for every other guest), and stays
when the host closes the world. The host is not special either: its own reloads in a session (a death, a rest,
travel) keep its party (`0xEA1CB0` is skipped), and each summon waits for its fresh copy as through its map's unload,
then is summoned in again (the kept entry, in state 3, never shows a fresh copy, and the NPC's map's load event
disables him in a host's game: m10_01 `11015100` for 6540; one still disabled 8 s on is enabled). That same event
places his sign again; no NPC's sign is placed while that NPC is summoned (the filter, `0xDB10A0`). A summon ends
with the NPC's death, the host's Black Separation Crystal (below), or a team wipe: the host's reload that starts
the world over sends every NPC phantom home first, the game's own way (`0xEA2E90`: the notice, the party leave,
packet 49 to every other game), one whose map is not loaded in the host's game leaves its party, and the emptied
list (message 27) goes out at once: the host sends none while loading, and the list a guest or an invader still
held brought the phantom back there within half a second, and onto the fresh copy after their own reload. A
visitor's game also keeps an NPC that packet 49 took out from being summoned in again from the list it holds
(packet 49 and message 27 travel apart), until a list of the host's leaves him out or 30 s. Outside a
session the game's own party reset at a load ends a summon, as in single player.

An NPC phantom follows the players anywhere in a session (no walls keep phantoms in an area), but his character
belongs to his own map: where that map unloads, he is gone from that game, and the summon waits there (his entry
stays, the party's update passes it over, the others go on seeing him where they have his map). When his map loads
again, his fresh copy, at the spot the map places him, is summoned in again. A summon away in every game (the
party travelled on without him) waits so until his map loads again for someone, or a team wipe; the host's menu
lists only loaded phantoms. The guest's
game also tells the host of each summon of its own (the party call at `0xDB3E2F`; message 35, the layout of message
27, on a change and every 3 s while there are any): packet 48 does nothing in a game without the NPC loaded, so when
the host's game did not have it, the host names the summon in its list meanwhile (the other games keep their copies)
and takes it into its party once the NPC is in its world (`0xE407F0`, `0xEA2510`, summoned in). Until the host's list
names a summon, the summoning guest's game keeps it as its own, and a load of that guest's ends it: no other world
had it. When a summon ends in the host's game, a guest's report that lags behind does not take it in again for 10 s
(counted from the end of the host's load: the host sends no list while loading). A 1.4.0 test build sent no packet 48
for a guest's summon and tied the summon to its guest (it left with the guest's load or departure); that was dropped
for this rule, under which an NPC fights on for the team when the player who touched the sign falls.

The same goes for the NPC invasions' black signs: a guest in human form who walks into Kirk's, Leeroy's, Mildred's or
Jeremiah's area is invaded in their own game, and every other player sees the dark spirit. A host before 1.4.0
ignores message 35: it has a guest's summon only if its game had the NPC loaded when packet 48 came; otherwise only
the summoning guest's game keeps the phantom.

**The Cursed Pendant and hollow players.** The same filter places no sign for a player who is not human
(`chr+0x70 != 0`) but the hollow's own sign type 3. While the world is cursed, the NPC invasions' events take a hollow
player for human (`hk_chr_type_test`), but the black sign (type 1) they then placed was thrown away here, so until
1.4.0 the curse brought no NPC invader to a hollow player, host or guest. In a cursed world a hollow player now gets
an NPC's black sign (`0xDB10E0`); white signs still need human form.

### Bonfire animations

Sitting, the sitting loop, standing up, kindling and the bonfire menu's ceremonies are event animations
(`0xE69590` starts one on a character, `0xE69470` stops it), which the player samples do not carry (they
carry the character's state machine ids). ds1sc watches the start function on the local
player and, for nineteen bonfire animations, has every other game call it on that player's character. The
port does the same and passes on the stops as well: PTDE's event script stops the sitting loop before it
plays the standing up, and the bonfire menu stops and starts animations of its own. Each player also reports
the loop they are in once a second, so a character that missed a message (it was not built yet, or its player
was already sitting) is put right.

### Messages

The mod's lines go to the action box (`MenuMan+0xEC0`, two channels of three lines, queued by `0x515B80` and
shown with `MenuMan+0xF4`, as Lua `RecallMenuEvent` does). `RecallMenuEvent`'s body (`0xD74950`, also used by
the game's own summon notices in `0xEA2510`) drops ds1sc's list of summon texts (140013,
140014, 140023, 140024, 140030, 140031, 140033, 140034, 140153, 140154, 140192) during a session. The game's
information box (`0xD4C090` opens it, `0xD4C190`/`0xD4C290` add a line) is a modal list; during a session (and
for a minute after) it opens only when its first line arrives, and the notices about phantoms going home
(20000415/416/420/421/425/435/450, 20001001/1003/1004/1020) are dropped with their box.

### The death text of a team wipe

"YOU DIED" is no string. Lua `SetTextEffect` (`0xD5E430`, queued for the menu by `0xC2A7B0`) shows
`TEXT_TYPE_Dead` (2) or `TEXT_TYPE_GhostDead` (6); their dialogs in `menu.drb`, `F23_YouDied` and
`F23_YouDide_phantom`, draw the sprite `main_text_youdied`: rows 496-596 of the 1024 x 1024 DXT5 atlas `Menu14`
(`menu/english/menu_local.tpf`), the atlas's whole width, onto 1024 x 100 of the 1280 x 720 menu screen. The band is
opaque, dark red letters on black, next to VICTORY ACHIEVED, TARGET DESTROYED and the other text effects.

For a team wipe the band is lettered "YOUR TEAM DIED" while the text shows. `assets/TeamDied.png` is made from the
game's own letters by `tools/build_team_died.py` (it reads the atlas from the game's archives): Y, O, U, D, I and E
are the band's own; R, T and A come from TARGET DESTROYED and M from BLACK PHANTOM DESTROYED (the same typeface,
crisp, set narrower and smaller), scaled across and up as measured on the letters both lines share and given the
band's colour. At the band's size the line is 856 pixels wide (YOU DIED: 475), so it fits without being squeezed.
The game creates the atlas with `D3DXCreateTextureFromFileInMemoryEx` in the managed pool; the hook on that
import (`title.cpp`) recognizes it by size and FNV-1a hash (other languages' atlases are left alone). The death
script's call to `SetTextEffect` asks `world::team_wipe_death` (the same test as the reload's,
`session::wipe_reload`); right before the next frame is presented the band's whole 4 x 4 blocks of levels 0-3 are
written from the PNG (`D3DXLoadSurfaceFromFileInMemory`, which compresses them), the game's blocks having been kept.
Two seconds after the player stands again they are put back, byte for byte.

### Other players' characters

PTDE builds a session member's character once: the member goes on the session's waiting list
(`SessMan+0x118`, pushed by `0xD2AFD0`) and the in-game step (`0xEE2B10` via `0xD2A360`) builds the character
when the member's player data is complete (`GameDataMan+0x10[slot] == 0x1F`). A map load throws every
character away and nobody goes on the list again, which is why players lost sight of each other after a
death. Every second the mod looks up each member's character (`0xE3D930`; members and slots in the list at
`SessMan+0x12C`, character name in the remote player data at `+0xA0`): a missing one is put back on the waiting
list, and a dead one whose player reports being alive again is removed the way the member-left handler does
(`0xEA2A10`, `0xE3E600`) and built again. The player messages carry the character name to match players to
characters.

The other players' characters are updated every frame wherever they stand (chr+0x1FD bit 0 fixes the update rate
chr+0xF4 at 0, as the event command "Set Network Update Rate: Always" does for the Hellkite). Otherwise WorldChrMan's
update gives a character off screen a lower rate and one whose state object is inactive none at all; vanilla never
needed more, since a phantom stays in the host's area. Not updated, an event animation played on a copy (the other
player opening a door, pulling a lever, passing a fog gate) never ended, and a copy holding an event animation has no
collision and takes no other animation: after a player went through the Firelink / Undead Burg seam their copy
could be walked through and showed no attacks. Each player also reports the event animation their own character
holds (1.2.0, behind the 1.1.0 report), and a copy still holding one 3 s after its player holds none (30 s for
players who do not report it) is stopped as the game stops its own. The rate is fixed only on a character made 2 s
ago or more: the game sets a new one up in its first frames (its entity not active yet, rate -1). From 1.5.0 it is
fixed once the character's entity is active and it has its physics, 0.5 s after it was first seen (looked at four
times a second), or 2 s after whatever it shows.

For the log, each of these characters' state (its map entity's state and flags at `[chr+0xC]+8` and `+0x14`, the
update flags `chr+0x1FD`, `chr+0x1FE`, `chr+0x3C4`, the rate, HP, floor, physics and event animation) is written
when it is first seen, with its player's report (up for how long, which event animation), and again when it
changes; a character we stand inside of (two that collide stay 0.5 m apart) is pointed out with its state.

A player who falls in their own world while joining (before the move into the host's world) has the join called
off: the death goes to their own last bonfire, as any death does.

### Network rate

The game sends its player's character (packet type 1 through the broadcast `0xD2D940`, from the PadManipulator
`0xE1DC60`: position, facing, two animation ids, HP) every 5 frames, six times a second; the FPS Unlock's ghost fix
(`[ebx+0x234]`, reloaded at `0xE1DF7F`) keeps that in real time at any frame rate. The receiver (`0xE1EDC0`) moves the
character toward each update at the speed that covers it in 1.2 times the gap since the one before (`+0x2BC`), and
turns it by a fifth of the angle left every 30 FPS frame (the shared 0.2 at `0x1160764`). Enemies' positions go in
rounds (`0xE56BC0`, packet type 3, 8 a packet, one packet every other frame) started every 0.25 s (`+0x1BC` of the
table at WorldChrMan+0x2B4); their HP from the host every 4th frame (`0xE56790`). The mod's own reports go once a
second.

Between updates: a player's character moves toward the newest update at the speed that covers it in 1.2 times the
gap (the double at `0x11E84F8`, used at `0xE1F3A1`), an enemy's (`0xE21270`, NetAIManipulator, gap `+0x288`) in 1.1
times it (`0x11E8500` at `0xE21663`) and turns by angle over gap; either jumps when the update would need more than
20 m/s (an enemy: its own limit, `+0x80`), the gap is 0, or more than 2 s passed. A player's animations (both layers,
with their time, packed by `0xE2C030`) come in the same update, so another player's roll or swing starts when the
next one arrives. An enemy's actions are messages of their own (`0xE56AB0`, packet type 0x21), sent the frame they
start whatever the rate. The update loop (`0xE1F950`) decodes every update that came for a player in a frame (pop
`0xD30140`, back to `0xE1F980`); the gap is zeroed after each, so the second of two in one frame jumps. Enemies take
only the newest position each frame (`0xE556F0` overwrites, `0xE55360` takes it once).

An enemy's actions (type 0x21: the states of its two animation layers, a record of two words per enemy) go out only
when they change (the AI update's test at `0xE241A8`, mark `0xE562D0`), and a copy takes a record once. The game's
own co-op never needed more, but a copy made later, by its game's own block load, a death reload or a join, or one
woken again by distance, stood in its map's starting animation until the enemy's state next changed at its owner (five
minutes for one Undead Burg hollow in testing). Since 2.9.0 (`netrate.cpp`), the game whose AI moves enemies marks
their records again, at most 32 a frame, for the game's own sender: once each time another player arrives in the map
index (block) where they are (the other player's character's floor, `HitIns+0xF`, turns to that block), and for every
block 1 s after another player's character is new here. A copy that the network moves and that wakes near us takes its
record again 0.5 s later (local; nothing sent). These are the game's own packets, so a 2.8.0 game takes them too.

`NetworkTickRate` (the host's, sent behind the state message, 1.3.0; 6 to 60, default 30) sets the player update's
reload to 30 / rate frames and the enemies' round to 0.25 x 6 / rate s in every game of the session. One update goes a
frame at most, so a game drawing fewer frames than the rate sends every frame; with the FPS Unlock's added reload its
counter then sank a little further each frame and in the end wrapped round (no update for a quarter of an hour after),
so a stub on the send test (`0xE1DDE4`) holds it at minus one reload. A round of enemy positions goes every other frame
at best (a round's first call is skipped when the last round sent the frame before, `+0x1CC`): at 30 a second, 15 to
20 rounds a second at 60 FPS and 15 at 30 FPS. (60 a second was tried before the jump test below was fixed: player animations missed steps at speed. It is allowed
again for testing; 30 stays the default.)
Above the game's own rate the
receiving side changes too (`netrate.cpp`): the pop takes every update that is waiting and keeps the newest (each
holds the whole state); the movement covers an update in at least the gap plus `NetworkSmoothing` (each player's
own, default 33 ms; stubs at `0xE1F3A1` and `0xE21663`), where the game's 20% (10%) of slack is a few ms at thirty
a second and an update a little late left the character standing; and the turn is a 30 FPS frame over the gap plus
the smoothing (stubs at `0xE1F83C` and `0xE1F8CB`, never less than the game's fifth, at most the whole turn). Since
1.4.0 the gap in the cover is at least the copy's mean gap: an update that came early (the one before late, or a short
frame on either side) was covered that much sooner, and the copy stood until the next one came at the usual time. With
`DynamicSmoothing` each copy's smoothing follows its own updates, from 25 ms (16 until the 2026-11-02 test, where
two PCs at home at sixty a second still saw the other player stand 8 to 24 times in 15 s). A
character is then drawn about one update interval plus the smoothing behind its player, plus the ping (about 66 ms
at thirty a second, against the game's 200 ms). At six a second everything is the game's own. A guest of 1.2.0 or
older keeps sending six a second.

The jump test divides the distance to the update by the gap since the one before. At the game's own rates that gap is
a sixth of a second (players) or about 0.3 s (enemies, whose limit is their `networkWarpDist`, 16 m/s for nearly
all), so only a copy metres away jumps; at thirty a second a
metre over a thirtieth reads as 30 m/s. A copy a frame or two behind (the smoothing keeps it behind on purpose) jumped
from update to update, and a fast one (the Asylum Demon's leap off its perch, the Taurus Demon's onto the bridge) at
every update: steps thirty times a second on a picture drawn far more often, standing still between them, with a run
left at a walk (2026-10-25 test: worse at sixty than at thirty, on a fast, low-latency connection). Above the game's
own rate the time in the test is at least the game's own gap (stubs at `0xE1F370` and `0xE2162B`), so a copy jumps
only when it is as far off as it would have to be at the game's own rate (players 3.3 m, most enemies 4.8 m).

### Enemy scaling by vicinity

With `VicinityScaling` (1.5.0, on by default; the host's decides, sent behind the State as `StateMore6`) an enemy is
scaled for the co-op players whose games run it, not for everyone in the session (world.cpp `enemy_level`): two
players in the Undead Burg and two in the Catacombs each fight enemies scaled for two, where the whole world was
scaled for four. "Runs it" is the test a kill's souls use (`kill_reward_here`): the enemy's update rate `chr+0xF4` is
not -1, which WorldChrMan's pass gives a character whose map entity is not active (`[chr+0xC]+8 != 2`). So an enemy
around a player counts for them, and one in a part of a loaded map far from them does not. Every game must give an
enemy the same max HP (its health goes between the games as a number: the host's HP report, the damage of hits), so
each co-op player's game sends every other game, the invaders' too, the list of the living enemies it runs: message
44 (`kNear`, straight to everyone as `kInfo` goes), a u16 count and that many net handles (`chr+0x78`, block << 11 |
place, the same enemy in every game), on a change (0.5 s apart at most) and every 2 s; a list not heard again for 6 s
counts for nothing, and a load sends an empty one. Each game counts the same lists: an enemy's level is the co-op
players running it, our own game included, less one, never above the session's; an invader's game counts the co-op
players' lists and is never counted. A level change is made as a player joining or leaving makes it (`retarget`,
`keep_share`, `regrow_check`): the enemy's effect is pointed at the new row and it keeps its share of health. An
enemy our game stops running stays on our list for 10 s, so one at the edge of what we run does not change its
scaling as we step back and forth. While we spectate (our death's view or the Death Knell's, `spectate::viewing`)
WorldChrMan's pass takes the teammate's character for ours, and what runs here is around them: our list stays as the
view found it, where our body is. Protocol 9 keeps every older version out of a 1.5.0 session; the host still turns
it on only while every other player's hello says 1.5.0 or later, the invaders too (TestVersion can say otherwise): an
older game scales every enemy for the whole session, and the games would part on the enemies' health (an older
invader is not counted, but its copies, hit by the same numbers as the others', would outlive them where the host's
HP report does not reach). The log says each change of mode, each player's first list, and every 30 s (when it
changed) how many of the living enemies here are scaled for how many players.

### Log upload

To send the game's log to Prepare to Co-op's developer (`UploadLogs`, off by default; 1.5.0): when the game closes, `coop/logupload.cpp` sends this
game's log (the FPS Unlock's `PTDE-FPS-Unlock.log`, beside the DLL) with an HTTP PUT to `UploadLogsTo`
(`https://user:password@host/folder/`, WinHTTP, basic authentication, 5 s connect and 10 s send timeouts) as
`<UploadLogsName, else the PC's name>/<the log's first line's time>.log` (the folder name: letters, digits, `-` and `_`,
anything else made `_`, 40 at most; the PC's name is `GetComputerNameW`'s, and with neither the folder is `unnamed`).
`UploadLogsTo`'s user and password are the developer's upload account (WinHTTP sends them as basic authentication;
the log line about the upload leaves them out), not the player's. The game's close is its `KERNEL32` imports
`ExitProcess` and `TerminateProcess` (of its own process), hooked in its import table; the upload runs on a thread of
its own and holds the close 12 s at most. A run that ended any other way (a crash, a kill from outside) leaves its log
as `PTDE-FPS-Unlock.log.prev` (the FPS Unlock keeps the last run's log), and the next start sends that one, unless it
was sent already (`PTDE-Coop-Log-Sent.txt` beside the DLL holds the start of the last log sent at a close) or its run
had uploads off: only a log with the line every run with uploads on writes at its start (`[coop] Log upload: on: this
log goes to ...`, read from the log's start as far as that line, 256 KiB at most) is ever sent, so the first start with
`UploadLogs` on does not send a log from before it, such as a run of the FPS Unlock alone (2.9.0; earlier versions sent it); one
line says it is not sent. Before it
sends anything, the start moves that log aside as `PTDE-Coop-Unsent-<its start>.log` (the FPS Unlock replaces the
`.prev` at every start, so a run that died while its start was still sending lost the log before it; copied there
when another program holds it and it cannot be moved; `-2`, `-3` ... after the start when a log of the same second
waits already, a name the server keeps too), sends those
oldest first and deletes each once the server has answered (one it refused would be refused again); one with no answer waits for the next start with the rest, and
only the newest five are kept. Logs above 31 MiB send their end. The server side used in testing is a copyparty volume its uploaders can only write to (no listing, no
reading), with a pre-upload hook that takes only `<name>/<YYYY-MM-DD_HH-MM-SS>.log`, size and rate limits, and no
thumbnails or tag scanning. The log holds the Steam names and ids of the players met, their characters' names and
the PC's name, so it is sent only when the player turns it on.

On Remastered the log is `DSR-FPS-Unlock.log` (the kept one `DSR-FPS-Unlock.log.prev`), and it goes to the name's
folder with `-DSR` added (`MyPC-DSR`), apart from Prepare to Die Edition's. Remastered links its C runtime as a DLL, so
its close goes through its import of `exit` (`0x137F57`, after the game's loop) and `ExitProcess` is not among its
imports: `exit` and `_exit` are watched in its place, so the log goes before the C runtime's exit handlers run (on
Prepare to Die Edition it goes after them); `TerminateProcess` is watched as on Prepare to Die Edition.

### Update check

Releases keep the co-op protocol as long as they can, so players of different versions still play together (1.0.0 to
1.4.0 did; 1.5.0 changed it, and the version notices above tell the players who cannot meet). To tell everyone else,
at each start (`CheckForUpdates`, on by default) a thread of the mod
asks GitHub's API for the repository's latest release (`api.github.com/repos/zofrea1/
DS1-Prepare-to-Coop-PTDE-Remastered/releases/latest`, WinHTTP, 5 s timeouts, drafts and pre-releases left out; up to
2.8.0 the repository was `DS1-Prepare-to-Coop-PTDE`, and GitHub answers that name's address with a 301 to the
renamed repository, which WinHTTP follows by default, so 2.8.0 and older still find the new releases as long as no
new repository takes the old name) and compares its tag with this build's
version. Since 2.9.0 one release holds both editions' zips, and a newer release counts only when it carries this
edition's (`Prepare-to-Coop-v<version>-PTDE.zip`, Remastered's `-REMASTERED.zip`), so a release made for one edition
alone is not announced to the other's players (every release up to 2.8.0 carries its `-PTDE.zip`). A newer one is announced in a box at the top of the title screen, drawn by the mod's Direct3D overlay (a
Windows message box would take the focus from a game in exclusive fullscreen), until a character is loaded. An answer
that comes after that is only logged and shown at the next start: a map load has no character either, and the game's
PlayerGameData lives from start to exit, so a later visit to the title screen cannot be told apart from a load. No
answer (offline, a firewall, an HTTP error such as the 404 before the repository has its new name) shows nothing; the
log says what happened, in one line.

### World events

Map events test the session through `EcTestMultiplayState::Test` (`0xBB3130`; the SKIP/END IF instructions call
it directly from `0xBB3200`). The game's co-op ends most events on clients, so only the host's game ran them.
As in ds1sc, during a session "host" passes and "client" fails for every event, so each
game runs the world's events; events 11005844, 11015846, ... 11810150 (the Asylum crow) fail every
multiplayer test, and 11020301, 11200005, 11200006, 11305000, 11510230, 11600200 act as in single player. The
event id is `FrpgEventIns+0x28` (constructor `0xBC4150`). `GuestWorldEvents = false` restores the game's rule.

Seventeen map events wait for the host's approval in a session (`WAIT For Network Approval`, `1000[09]`, `0xBBFBF5`):
Firelink Shrine's and New Londo's lifts, and events in the Undead Burg, Darkroot Basin, the Catacombs, Sen's Fortress
and Anor Londo. Alone the wait passes at once; the host's game approves and goes on; any other game waits up to the
event's timeout (3 s, Sen's Fortress 10 s) for the host's approval, which the host's game gives only for a run its own
copy took. With the host elsewhere, a guest waited the whole timeout on every ride. Since 2.9.0 a co-op guest's game,
and an invader's copy of a lift a co-op player's game calls for it, passes the wait as alone (the member count call at
`0xBBFC0E` answers 1). The host keeps the game's rule, and the run still reaches the other games by the event sync the
game sends when its conditions pass.

Each game bids for the enemies around it (`0xE6D250`: authority, engagement, nearness to its player) and the
session host's game hands each enemy to the highest bid; the others follow it over the network. The events switch
an enemy's AI on or off in each game by that game's own player (Set Character AI State, `ChrCtrl+0xC0` bit 0), so
the copies can differ: a game whose copy has its AI off bids the least while another player is near the enemy (a
player who fell and spectates counts: their game still runs it), and a game whose player is more than 64 m away
does not bid while another player is nearer. A game whose player fell bids the least but one while a standing
player is near the enemy: the nearness term counts from the fallen player's body, so a guest who fell in the Taurus
Demon's arena outbid the host fighting the demon 9 m away, and the demon walked back to the body until the host came
closer (2026-10-18). A standing player's game then wins, unless its copy sleeps, which still bids the least. Without the first rule the Asylum Demon, its AI off in the guest's
game after a retry, stood idle once the guest's game took it over. The AI-off copy still bids, so an enemy whose
copies all sleep is still some game's to move: at first such a game did not bid at all, and the sleeping demon on
its perch was nobody's until the session host next handed enemies out.

The host's game hands enemies out every 3 s (`WorldChrMan+0x2B4` table +0x19C, countdown +0x1A0) from the bids each
guest's game reports every 5 s (+0x1A4, countdown +0x1A8; both set by `0xE563D0`). In vanilla co-op the phantoms
stand by the host, whose game moves the area's enemies anyway. Here a guest walks on alone while the host's game, far
off, still holds the area's enemies without updating them: they stood where they were until the guest's next report
and the host's next hand-out (up to 8 s), and the guest's game then started their AI with the player already on top of
them. The armored hollows by the sewer from Firelink Shrine into the Undead Burg (no entity id, so no event: their jump
is their own AI's) skipped the jump about half the time (2026-11-01). Above the game's own network rate both periods
are 1 s. So that two players both near an enemy, whose bids differ only by a few metres, do not pass it back and forth
every second (each change starts its AI over in the other game: it stops, re-plans, turns, may take another target),
an enemy that has just come to a game stays at least 3 s, the old pace: that game bids the cap meanwhile, as for an
attack, unless its player is beyond 64 m, has fallen, or its copy sleeps. The bids themselves stay as the game makes
them (a bonus for the moving game, tried in 1.3.0 development, changed who fought whom). Positions are compared only
within an area (the map id's top byte): a player in the Undead Asylum stands in other coordinates and counts as near
nothing in the Undead Burg.

When an enemy changes hands, the game that takes it decides its next move at once: the move under way stops part way
and another begins, in every game. Players saw the Asylum Demon break off attacks in all three 2026-10-29 tests,
mostly in the wind-up but once in mid-air in its jumping slam: a second after it landed from its perch, when the guest
under it outbid the host whose game had run the leap, and in fights in which it changed hands every 3 to 9 s (the
session host hands enemies out every 3 s; with neither game's copy more engaged, the bids differ only by nearness).
Bids, targets and turning stay as the game has them; an attack animation the moving game's AI began plays to its
natural end before the enemy changes hands. While an enemy's animation is an attack (3000-4999), the game that moves
it bids the game's cap and every other game, whose copy plays the same attack from the network, bids nothing, ahead of
every other rule (a fallen player's game finishes the swing too); one animation holds the enemy at most 20 s (the same attack played again reads as one: three of the demon's 4 s swings in a row read as 12 s). A chain
of attacks is a chain of animations, each played out. The animation playing is `ChrCtrl+0x350` (the same as
`ActionCtrl+0x60`), found by scanning the demon for attack-range values during a fight: both took each attack's id in
turn in both games and left that range between attacks; `ActionCtrl+0x4F8`/`+0x518` took each attack first (the AI's
request). The log follows each awake boss's animations and says when an attack holds it.

A load at home starts every map's temporary flags (`xxxx5000`-`xxxx5999`: timers, who stands where, which runs of
the map's events are done) over. A guest's death reload stays in the host's world, whose flags the game then left
as they were: the Asylum Demon's "AI on" event (11815392) saw its condition (11815393) still done, passed at the
load ahead of the intro that switches the AI off, and the guest's copy fought the retry with its AI off. At a
guest's death reload the visited world's temporary blocks (group 1, sub-block 5 of every map) are cleared, as the
host's own reload clears them at home.

A scripted animation that moves an enemy (the Asylum Demon's leap from its perch, 9060; the Hellkite's flights)
moves it only in the game that moves the enemy; the others follow over the network. In the 2026-10-18 tests the
demon slept on its perch with its AI off in both games, so neither bid and it was nobody's. When the guest walked
in, the leap began in both games while neither moved the demon; the session host's next hand-out gave it to the
host's game 0.25 s, 0.5 s and, the third time, 2.5 s into the leap. That time the host's game played only the end
of the leap, from the perch, and the demon stayed up there (at height 213; the floor is at 198). The AI-off copies now
bid the least instead (above). Each event animation on a boss or the Hellkite is still followed in the log for 8 s
(which game moves it, where it is, whether the animation still plays, this game's bid).

In a guest's game the host's NPCs (teams 8 and 9) die only when the host's game says so (its HP report or its list
of the dead) while the host is in the same map, also while the host's game is loading and has not reported them
yet: Oscar otherwise died in the guest's game during the host's load and dropped his items under the living Oscar.

The flags below 10000 belong to no map (group 0, area 0, a block per thousand): the bosses killed (2-16), the bells
(812, 813) and every NPC's state (1000-1999). The game's join copy (`0xD30A20` -> `0xD37F30`) gives a summoned
player the host's sub-blocks 0, 1 and 5, but a co-op guest could keep what its visited-world store held already. Its
game then ran the host's world's events on that progress, and the event sync (`0xBC4000`, which moves another game's
copy of an event past a condition that passed) took the runs into the host's world: a guest with both bells rung and
the gargoyles dead arrived at Firelink Shrine, and the host's Lautrec went from his cell (1570) to Firelink (1577) and
on to "gone to Anor Londo" (1578), the state in which he has killed the Firekeeper (2026-10-25). From 1.3.0 the host
sends its sub-blocks 0 and 1 (`kWorldGlobals`) with the welcome and again on arrival; the guest's visited store takes
them, all but the flags that belong to the player (`personal_flag`), which come from the guest's own world. A guest
of 1.2.0 or older ignores the message.

An event that waits for an animation to end (Force Animation Playback with ShouldWaitForCompletion; the wait is
`0xBB9A20`, from `0xBC1CAD` and `0xBC2D2B`) waited for ever on a copy another game moves: the end only comes in the
game that plays it. The Bell Gargoyles' 11015396 brings the second gargoyle in with its animation 7001 and only then
takes its invincibility off and shows its gauge, so in the game of a player far from the fight the second gargoyle
stayed invincible, never died there and its reward (11010750, item lot 53500100) never came; when that player walked
up after the fight the event went on and showed the dead gargoyle's empty gauge, and their report put every game in a
boss fight. `0xBB9A20` makes a condition object (vtable `0x11DD04C`, entity at `+0x1C`, animation at `+0x20`) that
the event adds to its condition group and updates every frame (`vtable+4`); the group's test (`0xBBDA00`) reads bit 0
of `+8`. In a session each such wait on a character gets a copy of that vtable with our update: the game's own check
first, and when the animation ends in the game that moves the character, that game tells the others (message 31,
`kAnimDone`, through the host). In a game whose copy another game moves (an enemy on its NetAIManipulator, or another
player) the wait ends on that word, or after 10 s without one (a player of 1.2.0 or older, or a game that does not run
the event), so what the event does next happens about when it does in the game that plays the animation. Ending the
wait at once let the rest of such an event run ahead of the animation (a flag shared early, an AI switched on early),
and returning no object crashed at `0x528B6F` (Sen's Fortress 11505051, 2026-10-25). The game's own check
(`0xE6CEC0`) can call the wait over before the animation has begun: it counts the request (`[chr+0x10]+4`) only for an
enemy that is engaged (`chr+0xF4`), and the animation's slots come with the character's next update. The Asylum
Demon's drop ended at once in the game that moved it, so its event took off SpEffect 4160 (state 47: no fall damage,
`0xE7FFDC`) at the start of the 28 m drop, and the guest's copy landed 5 % down (2026-10-26). In the game that moves
the character the wait now ends only once the request is no longer that animation (up to 30 s). A gauge whose boss is dead is no fight (`world::boss_fight`, `rules::own_gauge_tick`), and one whose
bosses have all been dead for 10 s is taken down.

A boss's entry event gives it the forced network authority (`Set Network Update Authority`, 4095) in the host's game
only: the line follows "SKIP IF Multiplayer State Client" (the Taurus Demon's 11015383; also the Hellkites, the
Moonlight Butterfly, the Sanctuary Guardian, Artorias, Manus, Pinwheel and a few more). So in the game's co-op the
host's game, the only one running the events that drive those bosses, moves them the whole fight. With guests running
the world's events, every game whose player entered the fight gives the boss 4095 itself, and among those games the
bids decide by nearness, as for every other boss: the game's own bid (`0xE6D250`) has nothing that favours the game
that moves an enemy already, and the session host hands enemies out every 3 s, so a boss can change hands between
two players fighting it. Kept so: bidding without the forced authority in a guest's game (tried for 1.4.0) gave such
a boss to the host's game whenever the host was in the fight, however far back, and took it from a guest fighting
alone when the host walked in. An attack keeps its boss in the game that began it until it ends (above); the one
change of hands in the 2026-10-29 Taurus fight came two seconds after its last move ended.

A boss with no one to fight while its fight goes on: after the host fell to the gargoyles, the guest's game took the
second one, which walked back toward its perch and fought only once the guest hit it. A boss this game moves that has
had no target for 4 s (the AI's target, `0xCE3710`, the one the events' "Character Target State" test reads: none, or
a character that fell or is gone) while its AI is on, no event animation plays on it and our player stands within
40 m is turned on our player with the event scripts' ForceChangeTarget (`0xD61E00`, stdcall(entity, 10000)), at most
every 15 s per boss, and never during an attack. The target `0xCE3710` gives is the target's event entity id, not a
handle: the target accessor's vtable `+0x50` asks the character's vtable `+0x254`, which is `ChrIns+0x208`, and 10000
for the local player (`PlayerIns`, `0x470E10`). Until the evening of 2026-11-02 it was looked up as a handle, which
found no one for any target, so every boss counted as fighting no one and was turned onto the player of the game that
moved it every 15 s, in the middle of its attacks too. Until 1.4.0 every boss that passed to this game was turned so at once, at most every 10 s: bosses
that changed hands often turned and jerked in fights with nothing wrong.

Kindling is points on a bonfire's entry in that table (`FrpgNetBonfireDbItem`, `+8`): the first light
(`Util_RequestLevelUpFirst`, `0xD5D850`) and each Kindle (`Util_RequestLevelUp`, `0xD5D830`, which also costs a
humanity) are requests the bonfire's own update takes, adding 10 points through `0xBD83E0` within the game's limits, and
the level and the Estus a rest gives come from the points every frame (`0xBD9200`, `0xBD9100`). A guest's table is the
guest's own world's, so a guest in the host's world saw "Light Bonfire" at a bonfire the host had lit, and the light,
passed on for everyone, was a first light in the host's game as well: 10 more points on a lit bonfire, a kindling for
free (2026-11-02). Another player's light is now taken only for a bonfire not lit here, the host sends its points to a
co-op guest on arrival and whenever they change (message 39), the guest's game takes them while it is in the host's
world (making the entries it lacks, `0xBD8AA0`), a guest's Kindle there goes to the host (message 40), whose game adds
the points, and back home the guest's own points are put back (a bonfire lit during the visit stays lit, unkindled).

The bonfires' state is a table beside the flag stores (`[[0x137E204]+0xB48]`, a list at +0x24; an entry holds the
bonfire object at +4, two counts at +8 and +0xA, lit +0xC, state +0xD and the kindle level +0xE). A visit to another
world can leave that world's states in it: after the host invaded a world further on, their own Undead Burg bonfire
gave 15 Estus. While a player is in their own world the table is copied twice a second; back home from another world,
the bonfires whose kindling changed meanwhile get theirs back (logged), and a kindle level that changes at home is logged.

### Items

| What | Where |
| --- | --- |
| Rows | extra `EquipParamGoods` rows 389000-389008 from the goods param getter (`0xD1E3A0`): ds1sc's rows field for field (refId -100..-93, icons, the eye orb animation, the Parchment's yes/no dialog), with the flag bytes translated (Remastered inserted `enable_pvp` into the bit fields); Prepare to Co-op's own from 1.5.0 after them: 389009 the Death Knell (refId -92), 389010 the Bloody Mary (a key item, as the Crimson Blossom), 389011 the Vigil Soapstone (refId -91) |
| Can it be used? | the game's item check (`0xEADCA0`, cdecl) answered by the session rules for these ids, Homeward Bone, Black Eye Orb, Humanity, Twin Humanities, Divine Blessing, Elizabeth's Mushroom and Fire Keeper Souls |
| Homeward miracle | Magic 5210 puts on effect 580, which becomes 581 after 0.6 s: stateInfo 16, the bone's return to the bonfire (3220). Its `MagicParam` `enable_multi` (row `+0x2B` bit 0, read by the spell check `0xEAD7C0`; row from `0xD1D800`) is switched on for the host and the co-op guests while the bone could be used. The effect update (`0xE51100`) calls `0xD76390` (`WarpNextStageKick`) for the local player when `0xDC2A40` finds a stateInfo 16 effect; in a session that call (`0xE5143C`) starts the party's trip instead (`session::homeward`, `kHomeMiracle`; a guest's asks the host's game), and is dropped for an invader |
| Effect | `PlayerIns::UseGoods` (vtable slot 128) |
| Names | the game's FMG lookup (`0xD175E0`); the Parchment dialog (event text 93129700) shows the soul cost |
| Given / removed | Lua `AddInventoryItem` (`0xD664C0`) at each rest; `RemoveInventoryEquip`'s core (`0xD6D670`) for the Crimson Blossoms |

Key items: `MoveMapStep`'s constructor (`0xEFC470`) switches the inventory's key array with the world. At home it
reads the own array (`+0x120` = `+0x114`, its count at `+0x134` = `&+0x12C`); in someone else's world `0x51C520`
points it at a second array (`+0x11C`, count `+0x130`) and clears that. Keys a guest gained in the host's world went
into the second array and were gone after the trip home. Each one is now added to the own array as well (the own
array switched in for the moment), so the game's own switch brings it home, also after a crash or a quit there;
three seconds after the trip home any that is still missing is given back. The second array is cleared on every load
in another world (`0xEFC6C3`, clear argument 1), a death or a travel there included, so keys gained there are put back
after such a load. With a 1.2.0 host (message 24: the host's key items, its Lordvessel and the warp list's bonfires it
has rested at, sent when they change) a guest also gets the key items of the own array that the host holds, limited
to `items::travel_key` (an Ember, Lord Soul or the Lordvessel handed over there would stay in the own array at home).
The Crimson Blossom is a key item too, and a death's Blossom is given at its respawn warp, just before that load: a
guest's Blossoms were cleared with the second array, and their debuff never came (2026-10-28). The count is kept in
memory (`coop.cpp`, `g_blossoms_kept`; the debuff follows it at once) and the Blossoms are put back a moment after a
load in another player's world. The key poll took a guest's Blossom for a key gained in the host's world and brought
it home with the keys (2026-10-29: "gained here: 2012 2011 389007"); no co-op item counts as a world's key now.

**Shared drops** (`itemshare.cpp`, 1.4.0). The item manager (`[0x137D6BC]`) keeps floor items as 0xC0-byte objects
made from a 0x90-byte entry at +0x10: the handle (kind in the low 4 bits, an id above, given by the manager that makes
it), the position (+0x10), the floor (+0x20), the pickup radius (+0x24), flags (+0x28: 0x40 can be picked up, 0x80
"the other players' too") and up to six items (+0x2C count, +0x30 `{id with its category in the top 4 bits, -1, count,
durability}`). A drop from the inventory (`0xDC8C60` from the menus -> `0xDC88E0`, also the part of a pickup that did
not fit) is kind 1, made under the player; unless the item's param forbids it (weapon +0x104 bit 0, armor +0xDE bit 6,
ring +0x3C bit 2, goods +0x46 bit 3) it gets 0x80 and goes through `0xDC7E90`: in vanilla co-op a client asks the host
for it (packet 0x2A, kind 3) and the host makes it (`0xDC7E00` -> `0xDC7D20`) and tells its clients (kind 4), so the
phantoms see the host's drop. Prepare to Co-op runs every item manager as its own world's (kItemClientChecks, the
host's item packets dropped for a guest), so until 1.4.0 a drop stayed in its player's game. Now a 0x80 kind-1 item
that `0xDC7D20` makes under our own player is announced (message 36: its entry and map, through the host) and loses its
0x80 at once, before `0xDC7E00` reads it: with it a host's drop also went out as kind 4, and an invader's game (which
takes the host's item packets) made it and could pick it up through kinds 5 and 6, past the host's arbitration (Grok
review be211f6c). Every co-op game makes its own copy, without 0x80, with `0xDC7C80` once its player is in that map
and within 60 m (two seconds after a load at the earliest), and only while the kind-1 list has room: `0xDC7B30` takes
the oldest off the floor at 30. A copy a load took away is not made again (as a load takes the dropper's own); one
that went otherwise (the cap, a block) is made again when there is room, three times at most, and a grant for a copy
that went since the request (not by a load) makes it again and takes it. When the cap took that copy the list is still
full (`0xDC7B30` removes the oldest and then counts the new one), so the grant waits, still ours, until the list has
room with us in its map, and is made and taken then. The host's list goes to a
guest who arrives. A pickup (`0xDC9460`, stdcall(manager, handle)) of a shared copy is decided by the host: the host
takes it at once, a guest asks (message 37) and picks it up when the host says it is theirs (message 38, which every
other game answers by removing its copy with `0xDC76F0`). A host whose lobby does not say `ptdesc_items` = 1 (before
1.4.0, or `ShareDroppedItems = false`) is never asked: its guests' drops stay their own.

**The item-get window.** Items the mod gives (the co-op items at a rest, a death's Crimson Blossom, an invasion's
Humanity, a one-time drop) go into the inventory with `0xC0B700` and are then shown in the game's own item-get window
with its pickup sound: `0xC22830` (eax = the queue `[0x137E174]`, stdcall(category, id, count)), as the game's
awards (`0xDC8CD0`, after `0xDC5480` adds the item with `0xC0B700`) and pickups do. The HUD draws the queue
(`0xC23210`, up to ten lines); no dialog slot is taken. The earlier attempt used the Lua `AddInventoryItem`
(`0xD664C0`), whose information box (`0xD4BFA0`, the generic modal list in the dialog slots at `MenuMan+0x9EC`) has
no other caller in the game: called by the mod it stayed requested and was never drawn, and the action buttons and
Quit Game waited behind it (2026-10-12/13). The rest's gifts and the Blossom wait until the player stands in the
world with no menu or dialog open; a one-time drop shows when it is put in.

### Rules for guests

| What | Where |
| --- | --- |
| Enemy and object drops, scripted reward items | inlined guest checks in `0xDC80A0`, `0xDC8370`, `0xDC9170` |
| One-time drops missed in a session | flag setter hook (`rules::after_set_flag`), awards at `0xBC23C0` and `0xBC1D46`, floor drop at `0xE806BD`, roll `0x47F640` (`drops.cpp`) |
| Bonfires and NPC talk | `HasPartyMembers` (`0xD2A4B0`) at the bonfire object (`0xD58AE4`) and talk script function 0x34 (`0xD4ABFB`) |
| Multiplayer walls | Lua `GetMultiWallNum` (`0xD5DC40`) answers 0 in every co-op role: `OnEvent_4034` (`OnSessionJustIn`) raises the walls on the host's side (`IsClient()` false), which every player then meets |
| Progress | the event-flag setter (`0xD38CB0`): changes are shared, and a guest's are also written to their own world's store, except the maps' disaster flags |

### One-time drops

Some enemies never come back: their map script removes them on every load once their flag is on (Force Character
Death without souls, `0xD66600`, or disabled), and it pays for the death once, with an award into the inventory
(Award Items (Including Clients) 2003[36], Award Item Lot 2003[04]: the Black Knights, crystal lizards, drakes,
the Anor Londo gargoyles) or the enemy's own NpcParam lot (`itemLotId_1`) on the floor where it dies (Titanite
Demons, mimics, Havel, Ricard, Pinwheel's masks, the Stray Demon's slab, the Taurus and Capra Demons' weapons). The
bosses' rewards come from common event 970 when their flag turns on. Each game of a session rolls its own drops from
its own copy of the enemy: the award runs in every game whose copy dies, and the floor drop (`0xE80670`, from the
death animation) only while that game's own player is alive. A player whose game was loading, whose game had not
loaded that map (DS1 streams map blocks: the Burg and Firelink run together, Lost Izalith does not run in a game at
the Burg), or who was down (spectating) got nothing, and the enemy is gone for good in the host's world. A floor
drop also went with the next load, and a session forces loads (a teammate's Homeward Bone, a team wipe).

`drops.cpp` keeps a table of these drops (`drops_table.inc`, generated from every map's script, MSB and the params:
141 rows of {the flag that is on once it is gone, the enemy's entity, its floor lot, the lots its script awards,
the common event's slot, the common event}, common event 970's rows without an enemy and with the event's slot for
that boss), and 54 rows for the NPCs' gifts (below). The flags are shared in a session (a guest's go through the host), so
every game sees each such flag turn on, whoever killed the enemy and wherever. When one does (the setter hook,
`rules::after_set_flag`, our own scripts' or another player's applied), the row waits: 12 s for our game's own roll
(the death animation, our copy's death, event 970's second and third lots 5 s after the first), and then for the
enemy to be gone in our game (not loaded, dead, a load since, or 90 s). Our own rolls are seen at the award (the
event running it, `0xBC3AB0`'s instance: id at +0x28, slot at +0x2C, names the row; for event 970 the slot names
the boss, whose Humanity lot other bosses share) and at the floor drop (`0xE806BD`, the character matched by entity). Whatever our game did not
roll, the mod rolls with the game's own roll (`0x47F640`: the lot and the lots after it, the player's item discovery
from `0xDC9FC0`, entries already taken skipped by their one-time flag; 0x50-byte entries, decoded as `0x4810E0`
does) and puts in the inventory (`0xC0B700`, as the co-op items) with the game's item-get window (see Items),
setting the entries' flags as the award (`0xDC9170`) does, once the player stands in the world alive; the action box
adds "From a kill you missed". In a session a one-time enemy's floor drop goes into the inventory at once, so no
load can take it off the floor before it is picked up. A drop the mod gave is never given twice: our game's late
award or floor drop of it is skipped while its flag is on (a flag found off means a new playthrough), also after the
session. The rules above hold while the session runs, when the hooks tell our game's own rolls from the mod's. When
it ends, a drop still waiting is ours if its enemy is not loaded or dead in our game (a corpse whose floor drop came
while we were down never drops: `0xE80670` returns without its "dropped" bit) or if a load cut a boss's event 970
short. An enemy still standing stays waiting: if it dies here, the game pays and the hooks note it; the next load
(the trip home the session's end asks for a frame earlier, a rest, a death, a quit to the title) removes it without
a drop (`0xD66600`), so whatever is still waiting then is ours. A drawn item that does not fit in the inventory
stays owed (not rolled again) and is tried every 5 s ("No room in your inventory for ..."); the add takes a whole
stack or nothing, so as many as fit go in first. An entry's one-time flag is set only once all its items are in. A
record belongs to the world it was made in (`session::world_owner`: our own Steam id at home, the host's in theirs):
the same enemy in a guest's own world, or in another host's, is another enemy, and a record from elsewhere is
forgotten before it is used (what is owed stays). Each world's enemies drop for us; the items the game gives once per
character (boss souls, keys, the Rite of Kindling, Havel's Ring: lot entries with a getItemFlagId, kept in the
player's own save, a guest's in their own world's flags) still come once, the mod's roll skipping them as the
game's does. What is owed is kept through a return to the title
and given when the same character is back in the world. An invader's game keeps the vanilla drops. Tail cuts (the Drake Sword, the Gargoyle Tail Axe, the Moonlight Greatsword) are not
in the table: they are paid on the cut, not the death.

**NPC gifts.** An NPC's gift is given by a common event: the talk script turns a flag on (Solaire's 11010591, Oscar's
11810591, Frampt's Lordvessel 11510592, ...) and common event 911 (49 gifts), 890 (4) or 910 (1, Eingyi's Egg
Vermifuge) awards the lot with Award Items (Including Clients). Common events run in every game whatever its map, and
the flag is shared, so every player of the session gets the gift wherever they are, once per character (the lots'
own flags). A common event starts again at every load and ends at once on a flag that is already on: a player whose
game was loading when the flag came missed the gift for good (2026-10-28). The gifts are rows of the same table
(the talk flag, no enemy, the lot, the event's slot and the event), and the award is told to its row by the event and
slot. A gift our game has not awarded 12 s after its flag turned on is rolled by the mod, with "A gift you missed" in
the action box. A gift that may come again (911 slot 41 and 910) turns its flag off right after its award; a game
that gets the flag's on and off together never sees it on, so a row still waiting when its flag goes off is rolled
too. A guest who joins later gets the host's flags as a whole (the snapshot is written to the store, not through the
setter), so no gift given before they came is rolled for them. Common event 960 (a gift that needs the NPC dead too)
is not in the table.

### World rules

- **Rest:** Lua `Util_RequestRegene` (`0xD5D820`, the bonfire rest event) first gives the items and withers the
  blossoms, then tells the others, who reset their world the way a rest does (`WorldChrMan+0x2CC`) and wither their
  blossoms too (`world::wither_blossoms`). The health the debuff took comes back: once the debuff's effect is off and
  the game has raised the max HP, the player gets 10% of the new max per Blossom, up to the max. A death whose reload
  starts the world over (a team wipe, or no co-op teammate in the session) withers them when its warp goes. The bonfire's
  "enemies about" test (`0xE3DF90` from `0xD58B49`) also answers yes while a living teammate reports a boss gauge
  (the 1.1.0 player report), so nobody rests during someone else's boss fight. A rest after a lost boss fight also
  reloads every game in which the boss is awake (see Spectating). The same answer stands a sitting player up: every
  shop of the bonfire talk leaves through its closing states once the bonfire's button is unavailable (talk function
  37), the game's own way out when an enemy comes near. While the local player sits past their rest (the sitting
  loop, or kindling or Reverse Hollowing played seated, with a second's grace between them) the teammate's fight is
  not added, so a player who sat down first keeps the bonfire. Sitting down (the rest happens during it), the first
  lighting, standing up and the warp animation keep the lock.
- **Bonfires:** `WarpNextStage_Bonfire` (`0xD62CA0`, from `Lua_Warp_1`; its argument is the bonfire object - 980) and
  `Util_RequestLevelUpFirst` (`0xD5D850`) are mirrored. A guest's warp does not go ahead: it becomes a request
  (message 25) that the host's game checks against its own world (flag 710, the Lordvessel; the warp list at
  `0x12DE888`, 20 entries {flag 200-219, bonfire object, text}, whose flag a rest sets through `0xC40650`) and then
  carries out for everyone, or turns down (message 26). A guest's warp list (`0xC40A50`, count `0xC406D0`) is answered
  from the host's flags. The bonfire menu's warp rows (710, 717) stay shut during a living teammate's boss fight, and
  for a guest when the host has no Lordvessel. Every warp, the host's own and a guest's request, and the
  Homeward Bone (outside a boss fight: `session::bone_hold`) wait on `session::travel_hold` (a boss fight, an invader, a lost fight's reload here or in a teammate's
  game, a fallen teammate), so no travel load replaces a respawn or a reload that is waiting. Following waits while a
  menu is open (`world::menu_open`), in a bonfire animation, in a cutscene, or while dead (the respawn goes first,
  with its own waits); the host takes a guest's travel only out of its menus and bonfire animations, and its own warp
  (animation 7725) replaces a waiting one. A trip blocks any other for 5 s, since its load begins frames later.
  The bone's trip takes that slot the moment it is used (a guest's travel asked for in the same tick would warp the
  host twice: the messages are read before the host's tick), replaces a guest's waiting travel, and checks the
  holds again when it goes on the next tick; the costs are taken only then. The Darksign waits only on a pending
  lost fight's reload (`session::darksign_held`); with an invader in the world it sends each one message 29 first (an
  older invader, which ignores it, gets the host's goodbye 5 s later). Each guest reports its Homeward Bones behind
  the player report (1.3.0, `InfoMore3`), and the trip's message (12) carries the cost: one bone, or the Darksign's
  souls and humanity, taken by each guest's game for itself (`items::take`, the game's RemoveItem; a guest who is
  loading when the bone comes has no character to take it from, and pays once standing). The miracle's trip carries
  neither cost: a 1.3.0 message with both bytes clear (a 1.2.0 host's shorter one is its bone). A guest who is down
  when the trip comes has its held death (or limbo) let go at once, and no new hold until it lives
  (`spectate::trip_release`): its own boss gauge stays while its body lies in the arena, so the fight would never end
  for it. A guest's load
  that follows the bone or the Darksign starts the host's world's temporary flags over, as the host's load at home
  did, so a boss fight left this way starts from its beginning in every game. In a session the game's
  `UseGoods` (`0xE50C70`, which applies the bone's effect and uses it up) is skipped, so a refused trip costs nothing.
  A co-op guest's bone, Darksign or miracle (1.3.0) is message 32 to the host (its kind), sent only to a host whose
  state says it takes them (`StateMore4`); the host's game runs the same checks and trip (`start_homeward`), waits
  for its own menu or bonfire animation as for a guest's travel (its own warp replaces the waiting trip), and
  answers a refusal with message 26 (now also `kTravelNoBone`, followed by the id of the player who has no bone:
  `TravelAnswerMsg`). The guest keeps one ask open until the host's game answers it (other than "waiting"), its trip
  comes, or 5 s pass with no answer (65 s after a "waiting"); the Homeward miracle stays closed meanwhile
  (`session::trip_slot_busy`). A trip whose guest is no longer admitted is called off before any cost. A host who is
  down when a guest's Darksign, or a guest's bone or miracle in a boss fight, goes is not warped: its held death is
  let go (`spectate::trip_release`, `world::trip_release`), and that respawn is at the trip's bonfire, its own last.
- **Teams:** who may hit whom comes from the team relation table (`0x12DF268`, 19 x 19, row attacker,
  column target) and each character's team (`chr+0x74`), mostly read inline, so the mod writes the team on the
  players' characters every frame (and answers the getter `0xE68C80` the same way). ds1sc
  uses 0xF (allies hostile), 0x12 (teams) and 0x10 (invaders); Remastered has a second, more hostile relation
  table in which 0xF is hostile to every team. PTDE has only the first, where 0xF is friendly to players, so the
  port uses PTDE's team 13 (hostile to every team, itself included) for hostile allies and 16 for invaders
  (hostile to players only, as 0x10 is in Remastered). **World tendency:** `EcTestTendency` (vtable `0x11DE5F0`).
- **Limbo:** `WarpNextStageKick` (`0xD62930`), which performs the respawn warp, waits while you are dead,
  others are alive and a boss gauge (`MenuMan+0xF64/+0xF78`) or an invader is present.
- **Scaling and debuff:** ds1sc's `SpEffectParam` rows and ids (enemy 2147418000+, boss
  2147418005+, debuff 2147419000+; the param layout is identical in both games) served by the SpEffect param
  getter (`0xD1B650`) and applied with `ChrIns::ApplySpEffect` (vtable slot 125).
- **Save file:** the save manager's extension (`0x733FC0`).

## Dark Souls: Remastered (2.9.0)

The Remastered build is this page's mod ported to Remastered's 64-bit engine, module by module (`src/dsr/coop`, the
same file names as `src/coop`), with the game's functions, addresses and layouts found again in Remastered's
executable. Items, rules, messages and settings are the same, and the protocol between the games is shared
(`src/shared/protocol.h`). Prepare to Die Edition stays the master design: a difference is made only where Remastered
forces it, and a bug found in either is fixed in Prepare to Die Edition first, then in its Remastered twin. This
section lists what differs.

### Files and settings

| | Prepare to Die Edition | Remastered |
| --- | --- | --- |
| DLL | `xinput1_3.dll` (32-bit), with the PTDE FPS Unlock | `dinput8.dll` (64-bit), with the Remastered FPS Unlock |
| INI | `PTDE-Coop-FPS-Unlock.ini` (else `PTDE-FPS-Unlock.ini`) | `DSR-Coop-FPS-Unlock.ini` (else `DSR-FPS-Unlock.ini`) |
| Log, crash dump | `PTDE-FPS-Unlock.log`, `PTDE-FPS-Unlock-crash.dmp` | `DSR-FPS-Unlock.log`, `DSR-FPS-Unlock-crash.dmp` |
| Co-op save | `DRAKS0005.co2` in `Documents\NBGI\DarkSouls` | `DRAKS0005.ptc` in `Documents\NBGI\DARK SOULS REMASTERED\<number>` |
| Achievements helper | `PTC-Achievements.exe` (32-bit), runs as Dark Souls (app 211420) | `PTC-Achievements.exe` (64-bit), runs as Dark Souls: Remastered (app 570940) |
| Release zip | `Prepare-to-Coop-v<version>-PTDE.zip` | `Prepare-to-Coop-v<version>-REMASTERED.zip`, in the same release |
| Build | `build.bat` | `build_dsr.bat` |
| Logs uploaded to | `<name>/` | `<name>-DSR/` |

`tools/make_ini_dsr.ps1` writes the Remastered INI from the same `PrepareToCoop.ini`, changing only the texts
Remastered forces: the file names, the save's extension (`ptc`: on Remastered `DRAKS0005.co2` is Seamless Co-op's save,
and a co-op character never shares another mod's file), the game's own player count (6), the update check's download,
the log upload's folder, `LinkUnmoddedGames` (nothing on Remastered: unmodded Remastered players are on FromSoftware's
servers, never on Spacewar) and `GameNetLog` (Remastered's executable was built without the game's network messages;
only its lobby calls are logged). The Remastered FPS Unlock's own INI follows. Its `StartOffline` is left to the co-op
while the co-op is on (`DsrExtension.runs_networking`).

### The cut-off from FromSoftware's servers

Prepare to Die Edition's own online service was switched off in 2022, so on Prepare to Die Edition Spacewar is all
there is. Remastered's online play still runs on FromSoftware's servers, and a game whose executable protection is
switched off (below) must never reach them. So with `PrepareToCoop = true` (`coop/cutoff.cpp`):

1. Before dearxan runs (from DllMain): the game runs as Steam's Spacewar (app 480, `SteamAppId` and `SteamGameId`);
   the process's name lookups (`getaddrinfo`, `GetAddrInfoW`, `GetAddrInfoExA/W`, `gethostbyname`) refuse every
   FromSoftware host name, each refusal logged; and the game's login code is checked byte for byte, read only (Arxan is
   still on then).
2. In dearxan's callback, before any other hook: the function that gives the login request its server address
   (`0x7F67C0`, called by the login request `0x7FE2C0`) answers with an address that cannot resolve
   (`tcp://fromsoftware-login-blocked.invalid:10901`), so any login runs the game's own failed-login path, and each
   attempt is logged.
3. Once the co-op is on: the boot flow's login step takes the game's own offline path, the state the login dialog's
   Cancel leads to, without trying the login. No dialog, nothing sent; the title screen shows the game as offline. 2
   stays as the backstop for a later login (the title menu's Log In).

If 1 cannot go in, Arxan is left on and the co-op stays off. If dearxan fails, or 2 cannot go in after it, the co-op
stays off for that run with the name lookups still refused, and a message box says why; the game is never closed. With
`PrepareToCoop = false` none of this is done, and the DLL is the plain Remastered FPS Unlock.

The game's own multiplayer then has nothing to reach: the vanilla summon signs and invasions are off as on Prepare to
Die Edition (`coop/vanillamp.cpp`: the sign touch's `CreateSession` fails), and the game's network databases
(messages, bloodstains, ghosts and the rest), which FromSoftware's servers fed, are fed by the mod from other Prepare to
Co-op games (below).

### Arxan

Remastered's executable is wrapped by Arxan: parts of its code are encrypted and run through stubs, and guard routines
check its code and put patched bytes back. With the co-op on, the DLL runs dearxan 0.5.8 (by tremwil; its pinned
release library, SHA-256 checked, linked in) from its DllMain, after step 1 above. dearxan calls back at the game's
entry point, before its C runtime and `WinMain`, with Arxan neutered, and the co-op's hooks go in there, step 2 first.
If dearxan finds no Arxan, the executable is not the 1.03.1 Steam build the co-op is made for, and the co-op stays off.
The addresses the co-op uses were found in the unwrapped image, code Arxan had moved behind stubs included; mid-function
hooks use SafetyHook with Zydis. The plain FPS Unlock never neuters Arxan: it works around it as on its own.

### Sessions

On Prepare to Die Edition the game's own session traffic goes over the game's own Steam channels. Remastered's sessions
are brokered by FromSoftware's servers, and their frames may be encrypted with keys those servers give. With the
cut-off, every game frame of a session travels in the mod's own channel, between Remastered games too: the game's
low-level send and receive poll are taken at its `ISteamNetworking` interface (the vtable copy it calls), and each
frame goes reliable or unreliable as the game asked. A session that never logged in sets no keys, so its frames are
plain (the log says so once per session). The game's own session parsers therefore see only players the mod let in, so
the 2022 remote code execution cannot be reached from outside a session (and Remastered's game bounds that copy itself).

The join is Prepare to Die Edition's, with Remastered's invitation: the host's game-lobby Steam id, the join type and
flag, in place of Prepare to Die Edition's serialised search result. A joiner's game frames wait until the host's game
has made it a member. Lobbies carry `ptdesc_edition` (`ptde` or `dsr`).

- **Players.** Remastered's game holds six players (Prepare to Die Edition's four). `MaxPlayers` keeps the same range
  (2 to 64) and default (8): the party list is widened to 72 entries, and the HUD's per-piece rectangles grow with the
  floating bars.
- **Movement.** Remastered already sends its players' gait in its own packets, so the mod does not send it again; the
  two fixes Prepare to Die Edition's gait got in 2026-11 are applied to Remastered's own. `NetworkTickRate` is
  Prepare to Die Edition's `netrate.cpp` at the Remastered twins of its sites (Remastered counts 60 FPS frames where
  Prepare to Die Edition counts 30); the player update's reload is the one patch it shares with the Remastered FPS
  Unlock's ghost fix, and, as on Prepare to Die Edition, the FPS Unlock writes it (`netsample.h`).
- **Bosses.** Remastered's own co-op boss buff (`ApplyMultiDoping`) does nothing, as the mod's own scaling replaces it.
  Remastered added "IF Multiplayer Count" conditions to some events; they are answered with a count of 1, so each takes
  the branch of Prepare to Die Edition's version of that event.
- **Covenants.** Remastered's common event 911 gives each covenant's item on one of nine flags its talk scripts set on
  joining. Those nine are kept per player, as talk flags, so one player's covenant does not hand every other player its
  item.
- **The Indictment** names up to six invaders (Remastered's dialog has six lines, Prepare to Die Edition's three).
- **Shared drops.** A Remastered drop record has 12 bytes Prepare to Die Edition's lacks (its source, its dropper, a
  weapon tier); the mod's copy of another player's drop gets our own game's values there, as vagrants do. Only the
  game's pickup record reads them, and with no login it is never sent anywhere.

### Online extras

Remastered's network databases are fed by FromSoftware's servers, which the cut-off stops, so the mod feeds them from
other Prepare to Co-op games: messages, bloodstains, ghosts, curse statues, vagrants, the bells, miracle resonance and
bonfire kindling travel as the mod's own messages (`NetExtra`) between the games of a session and between linked games.
Every 60 s a Remastered game's own lobby search picks up to three other Prepare to Co-op games to link with (protocol
10 lobbies of either edition, the same version, that carry `ptdesc_links`), and publishes them as `ptdesc_links`. A
link is mutual: the games it picked, and up to eight whose lobbies name it, are let in, and they send each other only
`NetExtra`.

The Gravelord Servants' invitations are not among them, as no Prepare to Co-op game of 2.8.0 or later sends one. Either
edition's game sends its invitation (Prepare to Die Edition: to its linked nodes; Remastered: its Gravelord requests to
FromSoftware's server) only while its player has state effect 185, the Eye of Death's (SpEffect 16, which the eye's
use gives), and the mod takes the eye's use for its own knock on other worlds (2.8.0, the README's Covenants) before
the game's use runs, in both editions.

Messages, bloodstains, ghosts and curse statues were the server's lists on Remastered: the game asked for them while
online and registered its own there (`pulldb.cpp`). Every item goes in Prepare to Die Edition's node packet layout, at
most 0x400 bytes, and a malformed one, or one whose author is not the game that sent it first, is dropped. A replay (a
bloodstain's or a ghost's) goes as Prepare to Die Edition's form, stored uncompressed in a zlib stream that both games'
inflate reads, and each side converts it.

- **Our own.** The game's register and upload requests build nothing, so nothing goes to a server. Writing a message,
  leaving a bloodstain at death and touching one work offline: the game's own connection tests are jumped past there
  (the game itself stays offline), and the message menu's write, which the game set up only while online, is set up
  offline too. Our messages (the game keeps six), our last bloodstain, our newest ghost (the game records one every
  25 s) and our curse statues go once to every linked game, and on from there, up to three links away from ours.
- **The others'.** Messages and bloodstains are kept as the server kept them and handed to the game as its list
  replies were, at the game's own list interval and with its per-area counts, the map we are in first; curse statues
  the same, every 120 s, eight a round. A ghost lasts 40 s, so it goes into the game's list as it arrives. The game's
  own checks run on each, and it plays, places and drops them by its own rules.
- **Not carried:** a message's rating, which the game sends to the server by the message's server id.
- **How long the others' stay** (D84, the user's decision of 2026-12-04). As on FromSoftware's servers, which held a
  player's messages while the player was offline, a kept item ends only by its writer's own list (an erased message,
  the oldest of the game's own, a newer bloodstain), the bounds of the kept lists, or the game's own expiry: never
  because its writer's game went away or a link changed. Up to the 2.9.0 test builds the Prepare to Die Edition side
  stopped handing a Remastered writer's messages to its game 300 s after that writer's game was last heard from; it
  now hands every kept one again every 20 s. Left as it is: a writer who loads another character sends that
  character's list of its own messages, so the readers drop the first character's (the list says only which ids the
  game holds now; the server kept them).
- **Areas.** Every item carries the area it was left in (a trailing word), as Remastered counts it (`PlayerIns+0x358`),
  and a Remastered game counts messages and bloodstains per area, those of its own area first, and shows ghosts and
  statues in their area. Remastered gives a floor whose MSB id is below 0 an area from a per-map table keyed by the
  collision's index (`0x3E1980` -> `0x3E56F0`, tables `0x141A2CA60`..`0x141A2D718`), which a reader cannot look up from
  the id. A Prepare to Die Edition game works it out before it sends (`floor_area`): the floor's collision index, block
  and id against `src/shared/floorareas.h` (383 entries, generated from those tables and both games' MSBs, keyed by
  Prepare to Die Edition's collision index; an entry acts only on the id it was made for), so Firelink Shrine's -2
  floors go as area 102000. A floor the tables leave below 0 keeps its id, and a Remastered reader counts such an item,
  like one with no area (a message from before 2.9.0), for its whole map.

A Prepare to Die Edition game sends its own messages, last bloodstain, newest ghost and curse
statues to its Remastered links and gives theirs to its game as a linked game's node packet; a Remastered game's curse
statue is given again every 20 s, as a linked game sends its list.

The links live in the world's lobby while the game hosts (its world open). Alone in its own world with the world closed,
the game keeps an extras-only lobby for them instead (2.9.0): `ptdesc_extras` 1, the link keys, its edition
(`ptdesc_edition`), its version and its owner's Steam id (`ptdesc_host`, as a world's lobby carries it), never `ptdesc`
1 or `ptdesc_key`, so no search for a world to join, invade or help lists it; only the link searches and the usage
census find it. The link searches know a lobby's game by its `ptdesc_host`: Steam tells a lobby's owner only to its
members. It links exactly as a world's lobby does. It gives way to the world's lobby when the world opens, and closes
when the game goes into another world (from the game session's join on; a search, or a world that turns it away, keeps
it) and at the title screen (no character for 10 seconds). So every 2.9.0 game in its own world gets the other Prepare
to Co-op players' extras, of both editions, whether its world is open or not.

A Prepare to Die Edition game links with Remastered games only: in its world's lobby while
it hosts, else in its own extras-only lobby. It sends `NetExtra` only to Remastered games: between Prepare to Die
Edition games the extras stay on the game's own network, byte for byte as in 2.8.0 (copies there could not be told from
the game's own deliveries, so bells would toll twice and vagrants be copied instead of handed on). Every game of either
edition gets the extras of both.

Vagrants from a Prepare to Die Edition game: its network tick (`0xBD3F90`) hands a vagrant on only to a game on its
node list (`+0x10`), which holds no Remastered game, so with Remastered games alone linked each vagrant stayed until the
game closed (and `VagrantPassOnAtQuit` found no game to pass them to). The game now hands them to its Remastered links
itself, as the tick does for a linked game: the list's first once its stay has run out, its wander count one higher,
then the game's own delete of its copy, with the tick's budget (the first at once to a new link, then one each 120 s,
at most one each), and before Quit Game. With a Prepare to Die Edition game linked nothing changes.

### Title screen and art

Remastered's logo is the texture `Title` (2048 x 512, BC3), with REMASTERED under DARK SOULS. The mod swaps
PREPARE TO CO-OP EDITION in for REMASTERED, lettered from Prepare to Die Edition's edition lines and evenly spaced, as
block patches applied as the game creates the texture (its Direct3D 11 `CreateTexture2D`). The opening movie,
`frpg_title.bik`, is the game's own: no movie file is made. The game decodes it into Y, Cr and Cb planes and uploads
them, and the mod paints the edition line into each decoded Y plane before the upload, with REMASTERED's own fade,
scale and drift for that frame (fitted by `tools/title_movie_dsr.py`), so the movie ends on the logo. The Death Knell
and Vigil Soapstone icons and the YOUR TEAM DIED band are made the same way, at twice Prepare to Die Edition's size, from
Remastered's own atlases.

### Closing the game

Remastered's game shuts the Steam API down after its loop, and Steam then unloads its DLLs while the process still runs
its exit. The co-op's threads that call Steam (its network thread, and SteamPauseGuard's canary and queue) are stopped
first: the game's `SteamAPI_Shutdown` import is hooked, and the original is called once they have ended (up to 2 s
for each).
The game's own crash as it closes, a use of its physics' freed constraint filter, is the FPS Unlock's `FixExitCrash`.

### Cross-play

Prepare to Die Edition and Remastered players of 2.9.0 join each other's sessions, with either edition hosting.

- **Protocol.** A Prepare to Die Edition game keeps protocol 9 toward Prepare to Die Edition players, so 1.5.0 to
  2.8.0 still play with it, and speaks protocol 10 only with Remastered players. A host's lobby carries
  `ptdesc_xproto` (the protocol it speaks with the other edition) and, from a Remastered host, `ptdesc_xplay` (the
  version of its translation tables, which a joiner echoes); a hello says which game the sender runs.
- **Membership.** Membership never crosses between the games: each build makes the members that come from the other
  game itself, at its own session layer. The Remastered build makes synthetic members for Prepare to Die Edition
  players; the Prepare to Die Edition build makes a Remastered player a member through the game's own accept
  (`0x72B6E0`), and a Prepare to Die Edition guest joins a Remastered host through its own game's join, fed the
  lobby entry it waits for (`LobbyEnter_t`) by the mod.
- **Game frames.** They cross in the mod's channel in Prepare to Die Edition's layout. Every conversion of layouts,
  handles and animations is done by the Remastered build (`coop/crossplay.cpp`, with tables generated from both games'
  data): each packet type passes, is converted, has its handles remapped, or is dropped. Hits on another player are
  converted. Types 13, 32 and 36 have no reader or no sender in Remastered and are dropped both ways, and so is
  every Remastered type above Prepare to Die Edition's highest (59) but those converted (76, a SpEffect on the
  sender's own player, becomes 34) or answered for the Prepare to Die Edition player (68, 75). Fields only Remastered
  has get the values Remastered's own game writes, never blind zeros, with one exception: a Prepare to Die Edition
  player's item drop carries no dropper, so Remastered's weapon-tier pickup rule never blocks it.
- **Event syncs** (type 47). Of the 62 events the two games run differently, 31 differ only by instructions
  Remastered inserted (its Multiplayer Count condition, extra flag tests) and are mapped through generated tables;
  the other 31 (each map's events 0 and 50, 11005033 and 11005391 in the Depths, 11015103 in the Undead Burg,
  11315398 in the Tomb of the Giants, 11515381 in Anor Londo, the Kiln's event 21, and 21 of the Battle of Stoicism
  arena's events in `m12_01`, 11210100 to 11210890) are dropped between the
  editions, as are the syncs of events only one game has. Each game then runs those events by itself, and the mod's
  own flag and event-end sharing still carries their outcome.
- **Remaps.** The two games' maps list their enemies in the same order, except the Catacombs (`m13_00`: one more
  character at place 4) and the Artorias of the Abyss areas (`m12_01`: six more at place 8); objects differ in
  `m10_01`, `m12_01`, `m13_00` and `m16_00`, collisions in `m10_01`, `m10_02`, `m12_01` and `m14_01`. Enemy net handles (the game's
  packets 3, 4, 19, 33, 39 and 50, and the mod's own messages that name enemies, places or floors) are remapped by
  themselves, and what names a part only Remastered has is dropped toward Prepare to Die Edition. The game's packets
  20/21 (which game moves which enemy), 48/49 (NPC summons) and 53 are dropped between the editions while `m12_01` or
  `m13_00` is in use in the Remastered game.
- **Remastered-only content** (its changed Battle of Stoicism arena, the Character Fade Out events) is not part of
  mixed sessions: the arena's events run in each game by itself, as above, and its matches need FromSoftware's
  servers in any case.
- **Always on.** There is no setting (U1). The off path stays behind `kCrossPlaySetting` (`config.h`), for a one-line
  return of the `CrossPlay` key: with it off, a Prepare to Die Edition host publishes no `ptdesc_xproto` and answers
  a protocol 10 hello that its version is not taken, and its searches leave Remastered worlds out; a Remastered
  game's searches skip Prepare to Die Edition lobbies, and Prepare to Die Edition joiners are refused; in another
  player's world, the host keeps that player and the other edition apart, fellow guests included (status 8,
  `kCrossPlayOff`, under Finding and joining). A 2.8.0 Prepare to Die Edition game and a Remastered game never share
  a world (status 7, `kEditionMix`).

## Differences from the Remastered mod

- **Eight players, not six:** PTDE's engine keeps three remote players in a world; 1.4.0 widens it to seven
  (`MaxPlayers`, docs/MORE-PLAYERS.md). On Remastered (2.9.0) the game's own six are widened the same way.
- **Party HP across areas** (ds1sc shows the HP of players in other areas) is not implemented yet.
- **Invasion rewards:** the Remastered mod's covenant reward for a winning invader is not reproduced; the side that
  wins an invasion gets Humanity instead (`InvasionRewards`).
- **Item descriptions** are written for the port; names, one-line infos and icons are the original's.
- Ghosts, messages and bloodstains of every Prepare to Co-op player appear, whatever the password (ds1sc has none); the game's own summoning and invading are off.
- The Remastered mod's GitHub ban list is not used.
- **Teams** ("allies in teams") put the host against the guests; the Remastered mod's exact team split could
  not be reproduced with PTDE's team table.
- **Free for all** (1.4.0) is a fourth world rule of the port's: the allies of friendly fire on team 13, with the
  lock-on and the bonfire's enemy check left on that team (as in teams mode) instead of the game's own teams.
- The Remastered mod's character-type condition list (`EcTestChrType`) is not decoded yet.
- **The Cursed Pendant** also works without a session, and its curse lasts until the pendant lifts it (the
  Remastered mod's curse ends with the session).
- **Posture scaling works** (1.3.0): an enemy's poise grows by `EnemyPostureScaling` / `BossPostureScaling`
  percent of its own poise per extra player. The Remastered mod writes the posture into its rows'
  `changeSuperArmorPoint` as `(short)(1 + n * percent)`, a point or two, and leaves their `stateInfo` at 0,
  while the game adds that field only for effects of type 155 (the Wolf Ring's), so its posture setting
  changes nothing. The port keeps those rows and replaces the poise sum (`0xDBF700`: the effects' poise
  points, added to the character's own, vtable `+0x160`, NpcParam `+0x118` for an enemy) so that our rows add
  their percent of the enemy's own poise.

## Troubleshooting

`PTDE-FPS-Unlock.log` has `[coop]` lines for every step (Steam ready, session state, joins, kept sessions,
each item used, each hotkey press). A `Tick running` line every minute shows the co-op module is alive. If
any hook does not match the executable (it expects the 2015 Steam build), Prepare to Co-op turns itself off and
says which.
