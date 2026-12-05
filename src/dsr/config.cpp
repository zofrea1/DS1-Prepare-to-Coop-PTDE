// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 zofrea1. Prepare to Co-op Edition; see LICENSE and NOTICE.md.
#include "config.h"

#include "settings.h"  // the Remastered FPS Unlock's INI reader (fps-unlock/src/dsr/settings.h)

#include <cctype>
#include <cstdlib>
#include <cstring>
#include <string>

CoopConfig coop_config_load(const wchar_t* dll_path) {
    CoopConfig c;
    settings_read_keys(dll_path, [&c](const std::string& key, const std::string& val) {
        if (key == "preparetocoop" || key == "seamlesscoop") {  // old name kept
            c.enabled = settings_parse_bool(val);
        } else if (key == "password" || key == "cooppassword") {
            std::strncpy(c.password, val.c_str(), sizeof(c.password) - 1);
        } else if (key == "steamappid") {
            c.app_id = std::atoi(val.c_str());
        } else if (key == "allowinvaders") {
            c.allow_invaders = settings_parse_bool(val);
        } else if (key == "invasionrewards") {
            c.invasion_rewards = settings_parse_bool(val);
        } else if (key == "darkmoonprotectors") {
            const int n = std::atoi(val.c_str());
            c.darkmoon_protectors = n < 0 ? 0 : n > 4 ? 4 : n;
        } else if (key == "covenantsummons") {
            c.covenant_summons = settings_parse_bool(val);
        } else if (key == "covenantitems") {
            c.covenant_items = settings_parse_bool(val);
        } else if (key == "invasioncooldown") {
            // Minutes, fractions allowed (1.5 = 90 s), 0 to 10.
            const double minutes = std::atof(val.c_str());
            c.invasion_cooldown_s = minutes <= 0 ? 0 : minutes >= 10 ? 600 : static_cast<int>(minutes * 60 + 0.5);
        } else if (key == "extrainvaders") {
            c.extra_invaders = std::atoi(val.c_str());  // 1 at the least (session.cpp)
        } else if (key == "sealbossfogsduringinvasions") {
            c.seal_boss_fogs = settings_parse_bool(val);
        } else if (key == "bloodymary") {
            c.bloody_mary = settings_parse_bool(val);
        } else if (key == "deathdebuffs") {
            c.death_debuffs = settings_parse_bool(val);
        } else if (key == "guestworldevents") {
            c.guest_world_events = settings_parse_bool(val);
        } else if (key == "bonfireanimations") {
            c.bonfire_animations = settings_parse_bool(val);
        } else if (key == "jollycooperation") {
            c.jolly_cooperation = settings_parse_bool(val);
        } else if (key == "jollytest") {
            c.jolly_test = settings_parse_bool(val);
        } else if (key == "spectatestreaming") {
            c.spectate_streaming = settings_parse_bool(val);
        } else if (key == "enemiesnearotherplayers") {
            c.enemies_near_others = settings_parse_bool(val);
        } else if (key == "deathknellsoullevel") {
            c.knell_soul_level = settings_parse_bool(val);
        } else if (key == "sharedroppeditems") {
            c.share_items = settings_parse_bool(val);
        } else if (key == "footikplayers") {
            c.foot_ik_players = settings_parse_bool(val);
        } else if (key == "playerlights") {
            c.player_lights = settings_parse_bool(val);
        } else if (key == "phantomlights") {
            c.phantom_lights = settings_parse_bool(val);
        } else if (key == "overheadplayerdisplay") {
            c.overhead_display = std::atoi(val.c_str());
        } else if (key == "networktickrate") {
            c.net_rate = std::atoi(val.c_str());
        } else if (key == "networksmoothing") {
            c.net_smoothing = std::atoi(val.c_str());
        } else if (key == "maxplayers") {
            c.max_players = std::atoi(val.c_str());
        } else if (key == "dynamicsmoothing") {
            c.dynamic_smoothing = settings_parse_bool(val);
        } else if (key == "vicinityscaling") {
            c.vicinity_scaling = settings_parse_bool(val);
        } else if (key == "enemyhealthscaling") {
            c.enemy_health = std::atoi(val.c_str());
        } else if (key == "enemydamagescaling") {
            c.enemy_damage = std::atoi(val.c_str());
        } else if (key == "enemyposturescaling") {
            c.enemy_posture = std::atoi(val.c_str());
        } else if (key == "bosshealthscaling") {
            c.boss_health = std::atoi(val.c_str());
        } else if (key == "bossdamagescaling") {
            c.boss_damage = std::atoi(val.c_str());
        } else if (key == "bossposturescaling") {
            c.boss_posture = std::atoi(val.c_str());
        } else if (key == "savefileextension") {
            std::string ext = val;
            if (!ext.empty() && ext[0] == '.') ext.erase(0, 1);
            std::string clean;
            for (char ch : ext) {
                if (std::isalnum(static_cast<unsigned char>(ch))) clean += ch;
            }
            if (!clean.empty()) {
                std::memset(c.save_extension, 0, sizeof(c.save_extension));
                std::strncpy(c.save_extension, clean.c_str(), sizeof(c.save_extension) - 1);
            }
        } else if (key == "coophotkeys") {
            c.hotkeys = settings_parse_bool(val);
        } else if (key == "checkforupdates") {
            c.check_updates = settings_parse_bool(val);
        } else if (key == "uploadlogs") {
            c.upload_logs = settings_parse_bool(val);
        } else if (key == "uploadlogsto") {
            std::strncpy(c.upload_logs_to, val.c_str(), sizeof(c.upload_logs_to) - 1);
        } else if (key == "uploadlogsname") {
            std::strncpy(c.upload_logs_name, val.c_str(), sizeof(c.upload_logs_name) - 1);
        } else if (key == "gamenetlog") {
            c.game_net_log = settings_parse_bool(val);
        } else if (key == "networkeventlog") {
            c.network_event_log = settings_parse_bool(val);
        } else if (key == "linkunmoddedgames") {
            c.link_unmodded_games = settings_parse_bool(val);
        } else if (key == "crossplay") {
            // Read only with kCrossPlaySetting (config.h, U1); else a CrossPlay = false is only noted for the log.
            if (kCrossPlaySetting) {
                c.cross_play = settings_parse_bool(val);
            } else {
                c.cross_play_key_off = !settings_parse_bool(val);
            }
        } else if (key == "vagrantwanders") {
            c.vagrant_wanders = std::atoi(val.c_str());
        } else if (key == "vagrantstay") {
            c.vagrant_stay = std::atoi(val.c_str());
        } else if (key == "vagrantpassonatquit") {
            c.vagrant_pass_on_at_quit = settings_parse_bool(val);
        } else if (key == "vagrantspotsfirelink") {
            c.vagrant_spots_firelink = settings_parse_bool(val);
        } else if (key == "vagrantcooldown") {
            c.vagrant_cooldown = std::atoi(val.c_str());
        } else if (key == "vagranthumanity") {
            c.vagrant_humanity = std::atoi(val.c_str());
        } else if (key == "vagrantcheckonarrival") {
            c.vagrant_check_on_arrival = settings_parse_bool(val);
        } else if (key == "steamachievements") {
            c.steam_achievements = settings_parse_bool(val);
        } else if (key == "testprotocol") {
            c.test_protocol = std::atoi(val.c_str());
        } else if (key == "testversion") {
            std::strncpy(c.test_version, val.c_str(), sizeof(c.test_version) - 1);
        } else if (key == "testrefusal") {  // Remastered only (config.h)
            for (size_t i = 0; i < val.size() && i + 1 < sizeof(c.test_refusal); ++i) {
                c.test_refusal[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(val[i])));
            }
        }
    });
    return c;
}
