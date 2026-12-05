// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#pragma once

// Remastered: the twin of src/config.h, the same keys. The [PrepareToCoop] settings live in DSR-Coop-FPS-Unlock.ini
// (or DSR-FPS-Unlock.ini when there is none) beside the Remastered FPS Unlock's own, which ignores
// them; this reads them through the FPS Unlock's INI reader (settings_read_keys). Section headers carry no
// meaning, as for the FPS Unlock's keys.

// Cross-play is always on (the user's decision U1, 2026-12-04: "The Prepare to Co-op Edition is meant to be one edition
// of the game"), and the CrossPlay key is not read. true reads it again: CrossPlay = false then keeps a player's
// sessions to their own edition, as in 2.9.0's test builds (the code for it stays: session.cpp, the Remastered
// steam.cpp's search filter, status 8 kCrossPlayOff). Bringing the key back is this line, its text in PrepareToCoop.ini
// and the README's.
constexpr bool kCrossPlaySetting = false;

struct CoopConfig {
    bool enabled = false;
    // Players with the same password find each other.
    char password[64] = {};
    // Steam app id the game runs as. PTDE's own (211420) has had its lobbies switched off since 2022,
    // so co-op runs under Spacewar (480), like the community's other PTDE multiplayer tools. Remastered: Spacewar as
    // well, part of the FromSoftware server cut-off (coop/cutoff.h); Remastered's own 570940 is refused.
    int app_id = 480;
    // Others may join as evil spirits (invaders) to hunt the party.
    bool allow_invaders = true;
    // Humanity for the side that wins an invasion (the invader: one per co-op player defeated; else each co-op player).
    bool invasion_rewards = true;
    // 2.8.0, host: while an invader is in the world, this many blades of the Darkmoon may come to its aid without
    // the password (DarkmoonProtectors, 0 to 4; 0: none).
    int darkmoon_protectors = 2;
    // 2.8.0: the covenant summons (CovenantSummons, also on the settings page's Co-op tab): in the Forest Hunter or
    // the Blade of the Darkmoon covenant, alone in our own world (no session, or our world open with nobody in it),
    // we are summoned when a world calls for our covenant, as the covenant's ring did in the game when worn. The
    // Blue Eye Orb looks for a world under invasion at once either way.
    bool covenant_summons = true;
    // 2.8.0: the game's own covenant orbs start the mod's invasions (CovenantItems): the Red Eye Orb, the Cracked Red
    // Eye Orb and the Dragon Eye invade as the Chaos Eye Orb does, the Blue Eye Orb answers a world under invasion.
    bool covenant_items = true;
    // Host: after an invasion of the world ends, no other invader comes in for this long (InvasionCooldown, in minutes
    // in the INI: 0 to 10).
    int invasion_cooldown_s = 180;
    // 1.6.0, host: the world takes at most its co-op players (the host and the guests) plus this many invaders at once
    // (ExtraInvaders; 1 at the least, so never fewer than N + 1).
    int extra_invaders = 1;
    // Host: while an invader is in the world, the boss fogs stay shut for the host and the guests (off by default:
    // vanilla shuts them only for covenant invaders, see world.cpp).
    bool seal_boss_fogs = false;
    // Each death in a session adds a Crimson Blossom (up to five), lowering maximum HP until anyone in the session
    // rests or the whole team falls (on by default since 1.1.0).
    bool death_debuffs = true;
    // 1.5.0: each co-op death in a session gives everyone a Bloody Mary (up to five), raising the enemies' health by a
    // third of EnemyHealthScaling and the bosses' by an eighth of BossHealthScaling each, until anyone rests or the whole
    // team falls. The host's setting decides for its world.
    bool bloody_mary = true;
    // Guests run the world's events in their own game as the host does (Remastered Seamless Co-op's
    // rule): bosses, lifts, cutscenes, scripted enemies. false = the game's own co-op (host only).
    bool guest_world_events = true;
    // The other players see your bonfire animations (sitting, kindling, Reverse Hollowing).
    bool bonfire_animations = true;
    // 1.9.0: two co-op players who Praise the Sun together, side by side, each get Replenishment's warmth (jolly.cpp).
    bool jolly_cooperation = true;
    // Hidden test key JollyTest: Beckon counts as Praise the Sun and as a teammate's too (one game, no session).
    bool jolly_test = false;
    // 1.5.0: spectating a teammate (after our death, or with the Death Knell) loads their map when our game has not, and
    // draws the world and the characters around them as if we stood there.
    bool spectate_streaming = true;
    // 2.3.1: the enemies around another player in our map are moved and drawn here however far from us (their game runs
    // them; ours only shows them: no bids, no souls for their kills). farenemies.cpp.
    bool enemies_near_others = true;
    // 1.5.0: the Death Knell to a teammate takes a soul level (its first price) instead of every soul and all humanity;
    // the debuffs (a Crimson Blossom, a Bloody Mary for the session) are its price either way. Off by default.
    bool knell_soul_level = false;
    // An item a co-op player drops lies on every co-op player's floor; the first to pick it up has it (itemshare.cpp).
    // The host's decides for its session.
    bool share_items = true;
    // The other players' characters (co-operators, invaders) place their feet on stairs and slopes as yours does
    // (the FPS Unlock's foot placement for other characters, footik.h; FootIkNpcs does the NPCs). Each game's own
    // choice, for what it draws.
    bool foot_ik_players = true;
    // The other players' characters (co-operators, invaders) carry the player light the game gives only yours (the
    // point light around your character, world.cpp), not only while they use Cast Light or a lantern. Each game's own
    // choice, for what it draws; live from the Co-op page.
    bool player_lights = true;
    // The same light on another player drawn as a phantom (white, the Sunlight's gold, blue, red, black, dark).
    bool phantom_lights = true;
    // Text over other players: 0 name only, 1 ping, 2 soul level, 3 deaths, 4 soul level and ping, 5 soul level,
    // ping and the smoothing their character is drawn with.
    int overhead_display = 5;
    // Host: how many times a second every game of the session sends its player's character and the enemies it moves
    // (6, the game's own, to 60). Guests and invaders use their host's.
    int net_rate = 60;
    // Each player's own: above the game's rate, the ms other players' characters (and the enemies other games move)
    // stay behind their updates as a margin for late ones (0 to 200). 33 ms is about a frame at 30 FPS.
    int net_smoothing = 33;
    // Each player's own: the smoothing follows each other player's (and each enemy copy's) connection, from 25 ms on
    // an even one up to 200 ms on a poor one, starting at NetworkSmoothing. false = NetworkSmoothing for all.
    bool dynamic_smoothing = true;
    // Players in a session, the host and every guest and invader together (2 to 8, 8 by default since 1.4.0). The
    // game holds 4; above that the co-op makes room for more (players.cpp). NPC summons do not count.
    int max_players = 8;
    // 1.5.0: each enemy is scaled for the co-op players whose games run it (those near it), not for everyone in the
    // session. The host's setting decides for its world.
    bool vicinity_scaling = true;
    // Enemy and boss scaling per extra player, in percent.
    int enemy_health = 100;
    int enemy_damage = 0;
    int enemy_posture = 50;
    int boss_health = 175;
    int boss_damage = 0;
    int boss_posture = 50;
    // Co-op characters live in their own save file (DRAKS0005.<extension>) so vanilla saves stay apart. Remastered's
    // default is ptc, not PTDE's co2: DRAKS0005.co2 is Yui's Seamless Co-op's save on Remastered (D63).
    char save_extension[16] = "ptc";
    // Keyboard shortcuts as well as the co-op items (Ctrl+F1 host, Ctrl+F2 join, Ctrl+F3 leave).
    bool hotkeys = true;
    // At each start, ask GitHub for the latest release and say on the title screen when a newer one is out.
    bool check_updates = true;
    // 1.5.0: when the game closes, send its log to UploadLogsTo (https://user:password@host/folder/), into a folder
    // named UploadLogsName or after the PC (coop/logupload.h). Off by default, and nothing is sent without an address.
    bool upload_logs = false;
    char upload_logs_to[256] = {};
    char upload_logs_name[48] = {};
    // 1.9.0: the game's own network messages (lobbies, connections to other players for ghosts, messages and
    // bloodstains) and its lobby calls in the log (coop/steam.cpp), for finding out why players do not meet.
    bool game_net_log = false;
    // The online extras other players' games send (bells, vagrants, miracle resonance, curse statues, Gravelord,
    // bonfire kindling, arena, rankings; messages, bloodstains and ghosts summed up), as they arrive (coop/netlog.cpp).
    bool network_event_log = true;
    // Our game also looks for unmodded PTDE games on Spacewar to link with (steam.cpp; the user, 2026-11-26).
    bool link_unmodded_games = true;
    // Cross-play (D72): our world takes players of the other Dark Souls (Prepare to Die Edition / Remastered) and we
    // join theirs; off keeps our sessions to our own game. Always on unless kCrossPlaySetting (above) reads the key.
    bool cross_play = true;
    // The INI still says CrossPlay = false (left from a 2.9.0 test build) while the key is not read: the log says
    // that it no longer counts (coop.cpp).
    bool cross_play_key_off = false;
    // Vagrants (coop/vagrants.cpp; the user's choice, 2026-11-25): how many players' games a lost item passes through
    // before it can come as a vagrant enemy (2..10, the game's own 10), how long each game keeps one (10..300 s, the
    // game's 300), and whether a game passes on what it holds before Quit Game or a close (the game ends them).
    int vagrant_wanders = 2;
    int vagrant_stay = 150;
    bool vagrant_pass_on_at_quit = true;
    // Firelink Shrine's map gets vagrant spots at two places (vagrants.cpp).
    bool vagrant_spots_firelink = true;
    // More vagrants (the user, 2026-11-26): the world's rest after one came, the humanity a lost bloodstain needs, and
    // a check at once for one that arrives while its map is loaded (vagrants.cpp).
    int vagrant_cooldown = 300;
    int vagrant_humanity = 1;
    bool vagrant_check_on_arrival = true;
    // Dark Souls' Steam achievements unlock while the game runs as Spacewar (achievements.cpp): a helper runs as Dark
    // Souls for them.
    bool steam_achievements = true;
    // Hidden test keys (not in the shipped INI): TestProtocol / TestVersion make this game speak another co-op
    // protocol and report another version. TestProtocol shows the version mismatch notices between two copies of
    // one build; versions alone are not compared for now (session.cpp, kRequireSameVersion). The update check
    // compares the latest release with TestVersion too, so an older one shows its notice.
    int test_protocol = 0;
    char test_version[16] = {};
    // Remastered, hidden test key TestRefusal (diagnostics builds only, src/dsr/extension.cpp): the shell's refusals that
    // cannot be brought about otherwise. "late": the co-op's install fails after its early hooks (coop_install, RC
    // review platform #4); "entry": dearxan's callback counts as not at the game's entry point (platform suggestion 2).
    char test_refusal[16] = {};
};

// Reads the keys from DSR-Coop-FPS-Unlock.ini next to the DLL, or DSR-FPS-Unlock.ini when there is none (any
// letter case; missing keys keep their defaults).
CoopConfig coop_config_load(const wchar_t* dll_path);
