cmake_minimum_required(VERSION 3.20)
project(mw3re LANGUAGES C CXX)
if(WIN32)
  enable_language(RC)  # the version resource and icon (tools/windows/version.rc.in)
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# The install the tests and the tools read (any MW3 data version; assets.md,
# Data versions): -DMW3_GAME_DIR=... for another, e.g. game/mw3-1.0.
set(MW3_GAME_DIR "${CMAKE_SOURCE_DIR}/game/mw3-1.2" CACHE PATH "The MechWarrior 3 install the tests and tools read")

# A build for other players (tools/windows/package.cmd): mw3 and mw3import
# get no development copy to fall back on, only the player's own install.
option(MW3_PACKAGE "Build mw3 and mw3import for players: no MW3_GAME_DIR in them" OFF)
if(MW3_PACKAGE)
  # A player's build: the family folder's one-time move from MicroProse (data_folder_start.h) happens only here.
  add_compile_definitions(MW3_PACKAGE_BUILD)
endif()
# The version mw3 --version and the Windows version resource give: git's
# describe (a tag, or the commit) and the commit count.
execute_process(COMMAND git describe --tags --match "v[0-9]*" --always --dirty WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
                OUTPUT_VARIABLE MW3_VERSION OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
execute_process(COMMAND git rev-list --count HEAD WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
                OUTPUT_VARIABLE MW3_BUILD_NUMBER OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
execute_process(COMMAND git rev-parse HEAD WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
                OUTPUT_VARIABLE MW3_SOURCE_SHA OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if(NOT MW3_VERSION)
  set(MW3_VERSION "unknown")
endif()
if(NOT MW3_BUILD_NUMBER)
  set(MW3_BUILD_NUMBER 0)
endif()

if(MSVC)
  add_compile_options(/W4 "$<$<COMPILE_LANGUAGE:CXX>:/EHsc>")  # build.cmd's own flags replace CMake's default
  # A Debug build of the Vulkan renderer's frame_renderer.cpp passes MSVC's
  # default object-file section limit (C1128); /bigobj raises it.
  add_compile_options(/bigobj)
else()
  add_compile_options(-Wall -Wextra -Wpedantic)
endif()

# The rebuilt game and engine. No platform or engine types in here: the front end
# (SDL3, with Godot as the fallback) talks to it through src/platform.
add_library(cc_geometry_resources STATIC
  src/frontend/core_critical/renderer/geometry/resource.cpp
  src/frontend/core_critical/renderer/geometry/terrain_detail.cpp)
target_compile_features(cc_geometry_resources PUBLIC cxx_std_17)
# The setup kit's tinfl (miniz's inflate, extern/re-kit) inflates the
# terrain sidecars' meshes (#1011). rekit_core, as mw3core links: the kit
# allows a program rekit or rekit_core, never both.
target_link_libraries(cc_geometry_resources PRIVATE rekit_core)
if(MSVC)
  target_compile_options(cc_geometry_resources PRIVATE /EHsc)
endif()
# The games catalog (ours, docs/launcher-split.md b0): src/upgrades/update/games.json built into the launcher as text,
# written again when the file changes (a configure re-run). One raw literal: MSVC takes up to 16380 bytes in one.
set(MW3_CATALOG_JSON ${CMAKE_CURRENT_SOURCE_DIR}/src/upgrades/update/games.json)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${MW3_CATALOG_JSON})
file(READ ${MW3_CATALOG_JSON} MW3_CATALOG_TEXT)
string(LENGTH "${MW3_CATALOG_TEXT}" MW3_CATALOG_SIZE)
if(MW3_CATALOG_SIZE GREATER 16000 OR MW3_CATALOG_TEXT MATCHES "\\)mw3catalog\"")
  message(FATAL_ERROR "games.json: ${MW3_CATALOG_SIZE} bytes, or it holds the literal's end: split the literal")
endif()
file(CONFIGURE OUTPUT ${CMAKE_BINARY_DIR}/games_catalog.cpp
     CONTENT "// Written by CMake from src/upgrades/update/games.json: do not edit.\nnamespace upgrades::update {\nextern const char kBuiltinCatalog[];\nconst char kBuiltinCatalog[] = R\"mw3catalog(@MW3_CATALOG_TEXT@)mw3catalog\";\n}  // namespace upgrades::update\n"
     @ONLY)
# The known-files table (ours, 2026-11-29; tools/package/known_files.py): the files releases before
# rebuild-files.sha256 shipped, by name and sum, built into mw3 for the old installs at its start
# (mw3_old_installs.cpp). Raw literals of 12000 bytes at most, one after another (MSVC: 16380 a literal).
set(MW3_KNOWN_FILES ${CMAKE_CURRENT_SOURCE_DIR}/tools/package/known-files.txt)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${MW3_KNOWN_FILES})
file(READ ${MW3_KNOWN_FILES} MW3_KF_TEXT)
if(MW3_KF_TEXT MATCHES "\\)mw3kf\"")
  message(FATAL_ERROR "known-files.txt holds the literal's end")
endif()
string(LENGTH "${MW3_KF_TEXT}" MW3_KF_SIZE)
set(MW3_KF_PARTS "")
set(MW3_KF_AT 0)
while(MW3_KF_AT LESS MW3_KF_SIZE)
  string(SUBSTRING "${MW3_KF_TEXT}" ${MW3_KF_AT} 12000 MW3_KF_PART)
  string(APPEND MW3_KF_PARTS "R\"mw3kf(${MW3_KF_PART})mw3kf\"\n")
  math(EXPR MW3_KF_AT "${MW3_KF_AT} + 12000")
endwhile()
file(CONFIGURE OUTPUT ${CMAKE_BINARY_DIR}/known_files.cpp
     CONTENT "// Written by CMake from tools/package/known-files.txt: do not edit.\nnamespace sdlfe {\nextern const char kMw3KnownFiles[];\nconst char kMw3KnownFiles[] =\n@MW3_KF_PARTS@;\n}  // namespace sdlfe\n"
     @ONLY)
# The update check and the games catalog (ours, src/upgrades/update; launcher split b6): no game code, so the launcher
# links it alone; mw3core links it for the mods' needs (mod_needs.cpp).
add_library(mw3update STATIC
  src/upgrades/update/update.cpp
  src/upgrades/update/games.cpp
  ${CMAKE_BINARY_DIR}/games_catalog.cpp)  # games.json built in (above)
target_include_directories(mw3update PUBLIC src)
set_target_properties(mw3update PROPERTIES POSITION_INDEPENDENT_CODE ON)
add_library(mw3core STATIC
  src/mech3/world_mesh.cpp  # ours: mw3view's world loader, shared with the replay viewer (#289)
  src/frontend/sdl/arena_benchmark.cpp
  src/mech3/replay_log.cpp  # ours (#289): an arena match log read for replay
  src/mech3/replay_terrain.cpp  # ours (#289): an arena map seen from above
  src/mech3/replay_puppet.cpp  # ours (#289): a logged mech posed by the game's own animation
  src/mech3/replay_run.cpp  # ours (#289): mw3 --replay3d's log, map checks and session
  src/mech3/replay_hooks.cpp  # ours (#289): what a 3D replay changes in the game's frame
  src/gamez/zmodel/gmod_cockpit.cpp
  src/gamez/zmodel/gmod_geometry.cpp
  src/gamez/zmodel/gmod_detail.cpp
  src/platform/prepared_visuals.cpp
  src/platform/prepared_hud.cpp
  src/platform/prepared_menu_background.cpp
  src/crt/msvc_math.cpp
  src/crt/msvc_rand.cpp
  src/crt/msvc_string.cpp
  src/gamez/zerror/zerr.cpp
  src/gamez/zvideo/zvid_dd.cpp
  src/gamez/zvideo/zvid_ddd3d.cpp
  src/gamez/zvideo/zvid_format.cpp
  src/gamez/zutil/ztimer.cpp
  src/gamez/zinput/zin_init.cpp
  src/gamez/zinput/zin_kbd.cpp
  src/gamez/zinput/zin_mouse.cpp
  src/gamez/zinput/zin_cmdmap.cpp
  src/gamez/zinput/zin_joy.cpp
  src/gamez/znetwork/znet_object.cpp
  src/gamez/znetwork/znet_view.cpp
  src/gamez/znetwork/znet_session.cpp
  src/gamez/znetwork/znet_dplay.cpp
  src/gamez/zutil/zutl_msg.cpp
  src/gamez/zutil/zutl_msgdll.cpp
  src/gamez/zutil/zutl_path.cpp
  src/gamez/zutil/zutl_winnames.cpp
  src/gamez/zutil/zutl_reg.cpp
  src/platform/reg_file.cpp
  src/platform/mipmaps.cpp
  src/platform/render_record.cpp
  src/mech3/data_folder.cpp
  src/mech3/data_version.cpp
  src/mech3/patch12.cpp
  src/mech3/patch12_edits.cpp
  src/mech3/patch12_force.cpp
  src/mech3/patch12_hud.cpp
  src/mech3/patch12_text.cpp
  src/mech3/patch12_tree.cpp
  src/mech3/patch12_world.cpp
  src/mech3/patch_import.cpp
  src/mech3/disc_install.cpp
  src/mech3/source_map.cpp
  src/mech3/compact.cpp
  src/mech3/source_install.cpp
  src/mech3/game_setup.cpp
  src/gamez/zutil/zutl_zar.cpp
  src/gamez/zutil/zutl_zip.cpp
  src/gamez/zutil/zutl_json.cpp
  src/upgrades/mods/named_overlays.cpp
  src/upgrades/mods/mech_stock_shares.cpp
  src/upgrades/mods/mech_source.cpp
  src/upgrades/mods/mech_donor_export.cpp
  src/upgrades/mods/mech_donor_command.cpp
  src/gamez/zsave/zsave.cpp
  src/gamez/zclass/camera.cpp
  src/gamez/zclass/class.cpp
  src/gamez/zclass/cls_di.cpp
  src/gamez/zclass/cls_mechlib.cpp
  src/gamez/zclass/cls_mechlib_json.cpp
  src/gamez/zclass/cls_node.cpp
  src/gamez/zclass/interp.cpp  # ours (#485): drawing between fixed simulation steps
  src/gamez/zclass/cls_util.cpp
  src/gamez/zclass/cls_world.cpp
  src/gamez/zclass/cls_zbd.cpp
  src/upgrades/json/gamez_json.cpp
  src/gamez/zclass/display.cpp
  src/gamez/zclass/light.cpp
  src/gamez/zclass/lod.cpp
  src/gamez/zclass/list.cpp
  src/gamez/zclass/seq.cpp
  src/gamez/zclass/object3d.cpp
  src/gamez/zclass/sound.cpp
  src/gamez/zclass/window.cpp
  src/gamez/zdeclient/zdec_init.cpp
  src/gamez/zdeclient/zdec_crater.cpp
  src/gamez/zdeclient/zdec_qsand.cpp
  src/gamez/zgeometry/zgeo_model.cpp
  src/gamez/zgeometry/zgeo_weiler.cpp
  src/gamez/zgeometry/zgeo_convexify.cpp
  src/gamez/zeffect/zeff_anim_init.cpp
  src/gamez/zeffect/zeff_anim_json.cpp
  src/gamez/zentity/zent_init.cpp
  src/gamez/zentity/zent_manager.cpp
  src/gamez/zeffect/zeff_anim_puffer.cpp
  src/gamez/zeffect/zeff_anim_events.cpp
  src/gamez/zeffect/zeff_anim_run.cpp
  src/gamez/zeffect/zeff_anim_save.cpp
  src/gamez/zeffect/zeff_init.cpp
  src/gamez/zimage/zimg_library.cpp
  src/gamez/zimage/zimg_shot.cpp
  src/gamez/zinterp/zinterp.cpp
  src/gamez/zinterp/zinterp_parse.cpp
  src/gamez/zinterp/zinterp_console.cpp
  src/gamez/zimage/zimg_texture.cpp
  src/gamez/zimage/zimg_fonts.cpp
  src/gamez/zmath/zmth_matrix.cpp
  src/gamez/zmath/zmth_vector.cpp
  src/gamez/zmath/zmth_unused.cpp
  src/gamez/zmodel/gmod_bake.cpp
  src/gamez/zmodel/gmod_clip2d.cpp
  src/gamez/zmodel/gmod_clip3d.cpp
  src/gamez/zmodel/gmod_clipfrustum.cpp
  src/gamez/zmodel/gmod_const.cpp
  src/gamez/zmodel/gmod_cull.cpp
  src/gamez/zmodel/gmod_draw.cpp
  src/gamez/zmodel/gmod_fogcalc.cpp
  src/gamez/zmodel/gmod_fog.cpp
  src/gamez/zmodel/gmod_hit.cpp
  src/gamez/zmodel/gmod_init.cpp
  src/gamez/zmodel/gmod_light.cpp
  src/gamez/zmodel/gmod_matl.cpp
  src/gamez/zmodel/gmod_puff.cpp
  src/gamez/zmodel/gmod_shadows.cpp
  src/gamez/zmodel/gmod_strip.cpp
  src/gamez/zmodel/gmod_screen.cpp
  src/gamez/zreader/zreader.cpp
  src/gamez/zreader/zreader_json.cpp
  src/gamez/zsiscript/si_script.cpp
  src/gamez/zsiscript/si_script_json.cpp
  src/gamez/zgame/zgameapp.cpp
  src/gamez/zsound/zsnd_cd.cpp
  src/gamez/zrender/zrndr_draw.cpp
  src/gamez/zrender/zrndr_flare.cpp
  src/gamez/zsound/zsnd_3d.cpp
  src/gamez/zsound/zsnd_create.cpp
  src/gamez/zsound/zsnd_grp.cpp
  src/gamez/zsound/zsnd_init.cpp
  src/gamez/zsound/zsnd_parm.cpp
  src/gamez/zsound/zsnd_play.cpp
  src/gamez/zweapon/zweapon.cpp
  src/gamez/zweapon/zwep_shot.cpp
  src/gamez/zweapon/zwep_beam.cpp
  src/gamez/zweapon/zwep_init.cpp
  src/gamez/zrender/zrndr_fog.cpp
  src/gamez/zrender/zrndr_span.cpp
  src/gamez/zrender/zrndr_tint.cpp
  src/gamez/zrender/zrndr_ripple.cpp
  src/gamez/zrender/zrndr_blur.cpp
  src/gamez/zfmv/fmv_script.cpp
  src/gamez/zfmv/fmv_stream.cpp
  src/gamez/zrender/zrndr_prim2d.cpp
  src/gamez/zrender/zrndr_blit.cpp
  src/gamez/ztwod/twod_console.cpp
  src/gamez/ztwod/twod_lines.cpp
  src/gamez/ztwod/twod_control.cpp
  src/gamez/ztwod/twod_dialog.cpp
  src/gamez/ztwod/twod_editbar.cpp
  src/gamez/ztwod/twod_shapes.cpp
  src/gamez/ztwod/twod_host.cpp
  src/gamez/ztwod/twod_list.cpp
  src/gamez/ztwod/twod_msgbox.cpp
  src/gamez/ztwod/twod_object.cpp
  src/gamez/ztwod/twod_weather.cpp
  src/gamez/ztwod/twod_textbox.cpp
  src/gamez/ztwod/twod_wintext.cpp
  src/mech3/mech.cpp
  src/mech3/mech3_interp.cpp
  src/mech3/controls_cfg.cpp
  src/mech3/mech_config.cpp
  src/mech3/mech_control.cpp
  src/mech3/mouse_torso.cpp
  src/mech3/mech_damage.cpp
  src/mech3/mech_repair.cpp
  src/mech3/mech_repair_store.cpp
  src/mech3/mech_data.cpp
  src/mech3/mech_lib.cpp
  src/mech3/mech_names.cpp
  src/mech3/mech_parts.cpp
  src/mech3/mech_lod.cpp
  src/mech3/mech_dead.cpp
  src/mech3/mech_part_update.cpp
  src/mech3/mech_wake.cpp
  src/mech3/sound_extra.cpp
  src/mech3/mech_pose.cpp
  src/mech3/mech_move.cpp
  src/mech3/mech_skis.cpp
  src/mech3/mech_build.cpp
  src/mech3/mech_part_build.cpp
  src/mech3/mech_update.cpp
  src/mech3/landmines.cpp
  src/mech3/entity_bind.cpp
  src/mech3/mech_collide.cpp
  src/mech3/mech_place.cpp
  src/mech3/mech_command.cpp
  src/mech3/lance_orders.cpp
  src/mech3/mech_pocket.cpp
  src/mech3/pocket_panel.cpp
  src/mech3/cockpit_sound.cpp
  src/mech3/mech_objective.cpp
  src/mech3/mech_shade.cpp
  src/mech3/veh_basic.cpp
  src/mech3/turret.cpp
  src/mech3/teleport.cpp
  src/mech3/veh_basic_object.cpp
  src/mech3/mech_fieldbase.cpp
  src/mech3/mech_fieldbase_dock.cpp
  src/mech3/mech_fieldbase_cut.cpp
  src/mech3/mech_waynet.cpp
  src/mech3/veh_controls.cpp
  src/mech3/veh_move.cpp
  src/mech3/step_log.cpp  # ours (#485): --step-log, one record per simulation step
  src/mech3/fixed_step.cpp  # ours (#485): the mission simulation's fixed 1/30 s step
  src/mech3/veh_stealth.cpp
  src/mech3/veh_basic_controls.cpp
  src/mech3/game_editor.cpp
  src/mech3/game_editor_net.cpp
  src/mech3/game_editor_tree.cpp
  src/mech3/game_editor_vehicles.cpp
  src/upgrades/sounds/menu_sounds.cpp
  src/upgrades/clock/blend.cpp
  src/upgrades/clock/clock_check.cpp
  src/upgrades/clock/fixed_clock.cpp
  src/upgrades/lance/repair_wait.cpp
  src/upgrades/lab/lab_drag.cpp
  src/upgrades/gyro/gyro.cpp
  src/upgrades/messages/messages.cpp
  src/upgrades/lance/order_log.cpp
  src/upgrades/editor/ddx.cpp
  src/upgrades/editor/form.cpp
  src/upgrades/editor/help.cpp
  src/upgrades/editor/help_menus.cpp
  src/upgrades/editor/help_nets.cpp
  src/upgrades/editor/help_vehicles.cpp
  src/upgrades/editor/help_weapons.cpp
  src/upgrades/editor/mods_edit.cpp
  src/upgrades/editor/save_as.cpp
  src/upgrades/editor/node_params.cpp
  src/upgrades/editor/add_vehicle.cpp
  src/upgrades/editor/new_weapon.cpp
  src/upgrades/editor/teleport.cpp
  src/upgrades/editor/mission_settings.cpp
  src/upgrades/editor/aiv_save.cpp
  src/mech3/mech_anim.cpp
  src/mech3/mech_net.cpp
  src/mech3/mech_reader.cpp
  src/mech3/mech_salvage.cpp
  src/mech3/mech_skin.cpp
  src/mech3/mission.cpp
  src/mech3/mission_launch.cpp
  src/mech3/player.cpp
  src/mech3/player_view.cpp
  src/mech3/hud.cpp
  src/mech3/message_panel.cpp
  src/mech3/dev_text.cpp
  src/mech3/debug_keys.cpp
  src/mech3/debug_dialogs.cpp
  src/mech3/node_vehicle_dlg.cpp
  src/mech3/editor_conform.cpp
  src/mech3/net_node_dlg.cpp
  src/mech3/mech_hud.cpp
  src/mech3/app_cheats.cpp
  src/mech3/app_hud.cpp
  src/mech3/app_keys.cpp
  src/mech3/pilot.cpp
  src/mech3/pilot_games.cpp
  src/mech3/pilot_menu.cpp
  src/mech3/action_menu.cpp
  src/mech3/mp_connect.cpp
  src/mech3/mp_lobby.cpp
  src/mech3/dedicated_return_file.cpp
  src/mech3/dedicated_lobby_view.cpp
  src/mech3/dedicated_map_text.cpp
  src/mech3/dedicated_round.cpp
  src/mech3/dedicated_mech.cpp
  src/mech3/dedicated_loadout.cpp
  src/mech3/dedicated_mech_lab.cpp
  src/mech3/dedicated_start_display.cpp
  src/mech3/lab_weapon_data.cpp
  src/mech3/dedicated_damage.cpp
  src/mech3/dedicated_weapons.cpp
  src/mech3/dedicated_opponent.cpp
  src/mech3/dedicated_score.cpp
  src/mech3/condition_correction.cpp
  src/mech3/dedicated_drive.cpp
  src/mech3/pose_correction.cpp
  src/mech3/chat_panel.cpp
  src/mech3/cheats.cpp
  src/mech3/briefing.cpp
  src/mech3/debriefing.cpp
  src/mech3/salvage_screen.cpp
  src/mech3/mission_map.cpp
  src/mech3/mission_world.cpp
  src/mech3/options.cpp
  src/mech3/weapon.cpp
  src/mech3/weapon_planner.cpp
  src/mech3/zai_params.cpp
  src/mech3/zai_target.cpp
  src/mech3/zai_anim_owner.cpp
  src/mech3/zai_list.cpp
  src/mech3/entity_classes.cpp
  src/mech3/sensors.cpp
  src/mech3/zai_valve.cpp
  src/mech3/zai_brain.cpp
  src/mech3/zai_steps.cpp
  src/mech3/zai_firing.cpp
  src/mech3/zai_attack.cpp
  src/mech3/zai_nav.cpp
  src/mech3/zai_hunt.cpp
  src/mech3/arena_setup.cpp
  src/mech3/arena_catalog.cpp
  src/mech3/arena.cpp
  src/mech3/arena_camera.cpp  # ours (#529): spectator camera motion
  src/mech3/photo_camera.cpp  # Ours (#781): pure detached photo-camera math
  src/mech3/photo_mode.cpp  # Ours (#781): mission-owned clock and sound lifecycle
  src/mech3/app_photo.cpp  # Ours (#781): frozen photo-frame rendering and camera borrowing
  src/mech3/arena_log.cpp
  src/mech3/zai_repair.cpp
  src/mech3/zai_node.cpp
  src/mech3/zai_path.cpp
  src/mech3/zainet.cpp
  src/mech3/zainet105.cpp
  src/mech3/zainetedit.cpp
  src/mech3/zainet_inout.cpp
  src/mech3/zainet_inout_view.cpp
  src/mech3/zainet_region.cpp
  src/mech3/zainet_node.cpp
  src/mech3/zrdrainet.cpp
  src/mech3/net_save.cpp
  src/mech3/zrdraiv.cpp
  src/mech3/zrdrvalve.cpp
  src/mech3/app.cpp
  src/mech3/app_hooks.cpp
  src/mech3/app_states.cpp
  src/mech3/mech_lab.cpp
  src/mech3/lab_view.cpp
  src/mech3/lab_screen.cpp
  src/mech3/app_engine.cpp
  src/mech3/app_force.cpp
  src/mech3/force_feedback.cpp
  src/mech3/app_fmv.cpp
  src/mech3/app_movie.cpp
  src/mech3/hd_movie.cpp
  src/mech3/load_watch.cpp
  src/mech3/movie_shape.cpp
  src/mech3/movie_shape_table.cpp
  src/mech3/mods.cpp
  src/mech3/new_game.cpp
  src/mech3/mod_rows_file.cpp
  src/mech3/mod_campaign.cpp
  third_party/pl_mpeg/pl_mpeg.c
  src/mech3/app_mission.cpp
  src/mech3/app_hook_census.cpp
  src/mech3/app_turret.cpp
  src/mech3/app_vehicle.cpp
  src/mech3/app_view.cpp
  src/mech3/app_mech.cpp
  src/mech3/app_pocket.cpp
  src/mech3/app_weapons.cpp
  src/mech3/missile_exhaust.cpp
  src/mech3/blast.cpp
  src/mech3/world_rain.cpp
  src/mech3/app_sensors.cpp
  src/mech3/app_menus.cpp
  src/mech3/mainmenu.cpp
  src/mech3/menu_widgets.cpp
  src/mech3/menu_states.cpp
  src/mech3/credits.cpp
  src/mech3/options_menu.cpp
  src/mech3/mods_menu.cpp
  src/mech3/mod_install.cpp
  src/upgrades/mods/mod_export.cpp
  src/upgrades/mods/anim_defs.cpp
  src/upgrades/mods/save_mods.cpp
  src/upgrades/mods/import_folder.cpp
  src/upgrades/mods/import_texts.cpp
  src/upgrades/mods/import_loadout.cpp
  src/upgrades/mods/salvage_chance.cpp
  src/upgrades/mods/turret_pitch.cpp
  src/upgrades/mods/loadout_fallback.cpp
  src/upgrades/mods/entry_archives.cpp
  src/upgrades/mods/bz2_read.cpp
  src/upgrades/mods/installer_read.cpp
  src/upgrades/settings/upgrades.cpp
  src/upgrades/settings/rumble.cpp
  src/upgrades/settings/reset.cpp
  src/upgrades/saves/save_archive.cpp
  src/upgrades/valve_map/valve_map.cpp
  src/upgrades/mods/mod_report.cpp
  src/upgrades/mods/found_worlds.cpp
  src/upgrades/mods/mod_test.cpp
  src/upgrades/mods/mod_needs.cpp
  src/upgrades/mods/campaign_entries.cpp
  src/upgrades/mods/content_report.cpp
  src/upgrades/mods/mod_declaration.cpp
  src/upgrades/hud/hud_records.cpp
  src/upgrades/hud/hud_resolver.cpp
  src/upgrades/hud/hud_startup.cpp
  src/upgrades/mods/pack_manifest.cpp
  src/upgrades/mods/pack_visuals_selection.cpp
  src/platform/prepared_pack_visuals.cpp
  src/upgrades/mods/entry_pilot_copy.cpp
  src/upgrades/mods/entry_run.cpp
  src/upgrades/mods/mods_delete.cpp
  src/upgrades/mods/marked_remove.cpp
  src/upgrades/mods/entry_pilots.cpp
  src/upgrades/mods/mods_tick_list.cpp
  src/upgrades/mods/screen_fit.cpp
  src/upgrades/mods/ia_mods_menu.cpp
  src/upgrades/mods/mp_mods.cpp
  src/upgrades/mods/starter_mods.cpp
  src/upgrades/reference/reference.cpp
  src/upgrades/reference/reference_mods.cpp
  src/upgrades/reference/reference_weapons.cpp
  src/upgrades/reference/reference_dfn.cpp
  src/upgrades/reference/reference_mission.cpp
  src/upgrades/reference/reference_interp.cpp
  src/upgrades/reference/reference_others.cpp
  src/upgrades/reference/reference_dialogs.cpp
  src/upgrades/reference/reference_json.cpp
  src/mech3/pause_menu.cpp
  src/mech3/quit_box.cpp
  src/mech3/lab_items.cpp
  src/mech3/controls_menu.cpp
  src/mech3/music.cpp
)
target_include_directories(mw3core PUBLIC src)
target_link_libraries(mw3core PUBLIC cc_geometry_resources)
if(WIN32)
  target_link_libraries(mw3core PRIVATE ole32 windowscodecs)
  # The HD movies' decoder (#559, docs/fmv.md section 9): Windows' own Media
  # Foundation, nothing bundled; elsewhere hd_movie.cpp reports none.
  target_sources(mw3core PRIVATE src/mech3/hd_movie_mf.cpp)
  target_compile_definitions(mw3core PRIVATE MW3_HD_MOVIE_MF=1)
  target_link_libraries(mw3core PRIVATE mfplat mfreadwrite mfuuid)
endif()
if(MSVC)
  target_compile_options(mw3core PRIVATE /EHsc)
endif()
target_include_directories(mw3core PRIVATE third_party)
if(MSVC)
  target_compile_options(mw3core PRIVATE /EHsc)
endif()
# pl_mpeg (third_party/pl_mpeg): as written, its warnings not ours.
set_source_files_properties(third_party/pl_mpeg/pl_mpeg.c PROPERTIES COMPILE_OPTIONS "$<IF:$<C_COMPILER_ID:MSVC>,/w,-w>")
# ENet (third_party/enet, MIT): the multiplayer transport (docs/multiplayer-port.md),
# unmodified, its warnings not ours. unix.c's feature macros as its own build
# finds them on macOS and Linux (no gethostby*_r: it falls back).
add_library(enet STATIC
  third_party/enet/callbacks.c third_party/enet/compress.c third_party/enet/host.c third_party/enet/list.c
  third_party/enet/packet.c third_party/enet/peer.c third_party/enet/protocol.c third_party/enet/unix.c
  third_party/enet/win32.c)

if(NOT EMSCRIPTEN)
  add_library(mw3net STATIC src/frontend/sdl/net_enet.cpp src/frontend/sdl/dedicated_session.cpp)
  target_include_directories(mw3net PUBLIC src)
  target_link_libraries(mw3net PUBLIC enet)

  add_library(mw3server_core STATIC
    src/server/preflight.cpp
    src/server/lobby_start.cpp
    src/server/map_rotation.cpp
    src/server/match.cpp
    src/server/round_host.cpp
    src/server/server_settings.cpp
    src/server/stock_variants.cpp)
  target_include_directories(mw3server_core PUBLIC src)
  target_include_directories(mw3server_core SYSTEM PRIVATE third_party/tomlplusplus)
  target_link_libraries(mw3server_core PUBLIC mw3net)

  # The server starts its rounds' programs with the means of Windows or of Linux.
  set(_mw3_can_run_rounds OFF)
  if(WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(_mw3_can_run_rounds ON)
  endif()
  option(MW3_DEDICATED_ROUNDS "Build mw3server with rounds, and their tests"
         ${_mw3_can_run_rounds})
  if(MW3_DEDICATED_ROUNDS)
    add_library(mw3world_core STATIC
      src/server/control_queue.cpp
      src/server/round_rules.cpp
      src/server/round_world.cpp
      src/server/round_world_mech.cpp
      src/server/round_world_weapons.cpp
      src/server/world_loop.cpp)
    target_include_directories(mw3world_core PUBLIC src)
    target_link_libraries(mw3world_core PUBLIC mw3core)
    if(WIN32)
      target_link_libraries(mw3world_core PRIVATE winmm)  # timeBeginPeriod
    endif()
    if(MSVC)
      target_compile_options(mw3world_core PRIVATE /EHsc)
    endif()

    add_executable(mw3world src/server/world_main.cpp)
    if(WIN32)
      target_sources(mw3world PRIVATE tools/windows/utf8.manifest)
    endif()
    target_link_libraries(mw3world PRIVATE mw3world_core)

    # Measures how long a step of the world takes with many mechs on this computer.
    add_executable(mw3world_trial EXCLUDE_FROM_ALL tests/world_trial.cpp)
    target_link_libraries(mw3world_trial PRIVATE mw3world_core)
    if(WIN32)
      target_link_libraries(mw3world_trial PRIVATE psapi)
    endif()
    if(MSVC)
      target_compile_options(mw3world_trial PRIVATE /EHsc)
    endif()
    if(MSVC)
      target_compile_options(mw3world PRIVATE /EHsc)
    endif()

    add_library(mw3world_supervisor STATIC
      src/server/world_process.cpp
      src/server/world_starter.cpp)
    if(WIN32)
      target_sources(mw3world_supervisor PRIVATE src/server/world_process_win.cpp)
    else()
      target_sources(mw3world_supervisor PRIVATE src/server/world_process_posix.cpp)
    endif()
    target_include_directories(mw3world_supervisor PUBLIC src)
    find_package(Threads REQUIRED)  # world_starter.cpp
    target_link_libraries(mw3world_supervisor PUBLIC Threads::Threads)
    if(MSVC)
      target_compile_options(mw3world_supervisor PRIVATE /EHsc)
    endif()
  endif()

  add_executable(mw3server src/server/main.cpp)
  if(WIN32)
    target_sources(mw3server PRIVATE tools/windows/utf8.manifest)
  endif()
  target_link_libraries(mw3server PRIVATE mw3net mw3server_core)
  if(MW3_DEDICATED_ROUNDS)
    target_sources(mw3server PRIVATE src/server/round_supervisor.cpp)
    target_link_libraries(mw3server PRIVATE mw3world_supervisor)
    target_compile_definitions(mw3server PRIVATE MW3_DEDICATED_ROUNDS=1)
    add_dependencies(mw3server mw3world)
    if(MSVC)
      target_compile_options(mw3server PRIVATE /EHsc)
    endif()

    add_executable(server_world_peer tests/server_world_peer.cpp)
    if(WIN32)
      target_sources(server_world_peer PRIVATE tools/windows/utf8.manifest)
    endif()
    target_link_libraries(server_world_peer PRIVATE mw3net)
    if(MSVC)
      target_compile_options(server_world_peer PRIVATE /EHsc)
    endif()
  endif()
endif()
target_include_directories(enet PUBLIC third_party/enet/include)
target_compile_options(enet PRIVATE "$<IF:$<C_COMPILER_ID:MSVC>,/w,-w>")
if(WIN32)
  target_link_libraries(enet PUBLIC ws2_32 winmm)
else()
  target_compile_definitions(enet PRIVATE HAS_FCNTL=1 HAS_POLL=1 HAS_GETADDRINFO=1 HAS_GETNAMEINFO=1
                             HAS_INET_PTON=1 HAS_INET_NTOP=1 HAS_MSGHDR_FLAGS=1 HAS_SOCKLEN_T=1)
endif()
# miniupnpc 2.2.8 (third_party/miniupnpc, BSD-3-Clause): the host's UDP port
# opened on the router over UPnP (docs/multiplayer-port.md, piece 9c),
# unmodified, its warnings not ours; its definitions as its own build sets
# them, its miniupnpcstrings.h made from its template.
set(_mw3_project_version "${PROJECT_VERSION}")
set(PROJECT_VERSION 2.2.8)
configure_file(third_party/miniupnpc/miniupnpcstrings.h.cmake ${CMAKE_BINARY_DIR}/miniupnpc/miniupnpcstrings.h)
set(PROJECT_VERSION "${_mw3_project_version}")
add_library(miniupnpc STATIC
  third_party/miniupnpc/src/igd_desc_parse.c third_party/miniupnpc/src/miniupnpc.c
  third_party/miniupnpc/src/minixml.c third_party/miniupnpc/src/minisoap.c third_party/miniupnpc/src/minissdpc.c
  third_party/miniupnpc/src/miniwget.c third_party/miniupnpc/src/upnpcommands.c third_party/miniupnpc/src/upnpdev.c
  third_party/miniupnpc/src/upnpreplyparse.c third_party/miniupnpc/src/upnperrors.c
  third_party/miniupnpc/src/connecthostport.c third_party/miniupnpc/src/portlistingparse.c
  third_party/miniupnpc/src/receivedata.c third_party/miniupnpc/src/addr_is_reserved.c)
target_include_directories(miniupnpc PUBLIC third_party/miniupnpc/include
                           PRIVATE third_party/miniupnpc/src ${CMAKE_BINARY_DIR}/miniupnpc)
target_compile_definitions(miniupnpc PUBLIC MINIUPNP_STATICLIB)
target_compile_options(miniupnpc PRIVATE "$<IF:$<C_COMPILER_ID:MSVC>,/w,-w>")
if(WIN32)
  target_compile_definitions(miniupnpc PRIVATE _WIN32_WINNT=0x0501 _CRT_SECURE_NO_WARNINGS _WINSOCK_DEPRECATED_NO_WARNINGS)
  target_link_libraries(miniupnpc PUBLIC ws2_32 iphlpapi)
else()
  target_compile_definitions(miniupnpc PRIVATE MINIUPNPC_SET_SOCKET_TIMEOUT MINIUPNPC_GET_SRC_ADDR _BSD_SOURCE _DEFAULT_SOURCE)
  if(APPLE)
    target_compile_definitions(miniupnpc PRIVATE _DARWIN_C_SOURCE)
  else()
    target_compile_definitions(miniupnpc PRIVATE _XOPEN_SOURCE=600)
  endif()
endif()
# SETUP's archives (docs/setup-sources.md): libarchive with zlib and liblzma.
# The release's are static, from tools/deps (build_deps.sh, the PC's
# tools/windows/build_deps_archive.cmd into deps\archive); a development
# Mac may use Homebrew's (brew install libarchive). Without it the game
# builds and SETUP takes folders, drives, .iso and .cue only.
find_path(LIBARCHIVE_INCLUDE archive.h
          HINTS "${CMAKE_SOURCE_DIR}/deps/archive/include" /opt/homebrew/opt/libarchive/include /usr/local/opt/libarchive/include)
find_library(LIBARCHIVE_LIB NAMES archive archive_static
             HINTS "${CMAKE_SOURCE_DIR}/deps/archive/lib" /opt/homebrew/opt/libarchive/lib /usr/local/opt/libarchive/lib)
if(LIBARCHIVE_INCLUDE AND LIBARCHIVE_LIB)
  target_include_directories(mw3core PUBLIC "${LIBARCHIVE_INCLUDE}")
  target_link_libraries(mw3core PUBLIC "${LIBARCHIVE_LIB}")
  if(LIBARCHIVE_LIB MATCHES "\\.(a|lib)$")  # static: its own libraries beside it
    target_compile_definitions(mw3core PUBLIC LIBARCHIVE_STATIC)  # the tests write archives with it too
    find_library(MW3_LZMA_LIB NAMES lzma liblzma HINTS "${CMAKE_SOURCE_DIR}/deps/archive/lib")
    find_library(MW3_Z_LIB NAMES z zlibstatic zlib zs HINTS "${CMAKE_SOURCE_DIR}/deps/archive/lib")
    target_link_libraries(mw3core PUBLIC ${MW3_LZMA_LIB} ${MW3_Z_LIB})
    if(WIN32)
      target_link_libraries(mw3core PUBLIC bcrypt)
    endif()
  endif()
  target_compile_definitions(mw3core PUBLIC MW3_HAVE_LIBARCHIVE=1)
  message(STATUS "libarchive: ${LIBARCHIVE_LIB}")
else()
  target_compile_definitions(mw3core PUBLIC MW3_HAVE_LIBARCHIVE=0)  # mod_export.cpp reads it as a value
  message(STATUS "libarchive not found: SETUP reads folders, drives, .iso and .cue only")
endif()
# The shared setup kit (extern/re-kit, a submodule; DESIGN.md there): SETUP's archive reader, the cue
# sheets' CD audio, InstallShield 5, ZIP and deflate (miniz's tinfl, its third_party/miniz), SHA-256 and MD5. It takes the libarchive found above.
set(REKIT_LIBARCHIVE_INCLUDE "${LIBARCHIVE_INCLUDE}" CACHE PATH "" FORCE)
set(REKIT_LIBARCHIVE_LIB "${LIBARCHIVE_LIB}" CACHE FILEPATH "" FORCE)
# Ours: a static libarchive's zlib and liblzma, as found (or given: the runtime staging's -DMW3_Z_LIB/-DMW3_LZMA_LIB)
# above, are the kit's too, so rekit links the same pinned files rather than searching again.
if(MW3_Z_LIB)
  set(REKIT_Z_LIB "${MW3_Z_LIB}" CACHE FILEPATH "" FORCE)
endif()
if(MW3_LZMA_LIB)
  set(REKIT_LZMA_LIB "${MW3_LZMA_LIB}" CACHE FILEPATH "" FORCE)
endif()
if(NOT EXISTS "${CMAKE_SOURCE_DIR}/extern/re-kit/CMakeLists.txt")
  message(FATAL_ERROR "extern/re-kit is empty: run git submodule update --init")
endif()
add_subdirectory(extern/re-kit EXCLUDE_FROM_ALL)
if(WIN32 AND LIBARCHIVE_LIB MATCHES "\\.(a|lib)$")
  # A static libarchive's BCryptGenRandom: on the kit's targets, as mw3core has it, so the launcher (no mw3core) links.
  target_link_libraries(rekit PUBLIC bcrypt)
  target_link_libraries(rekit_core PUBLIC bcrypt)
endif()
# BT-124: the kit's core and only the modules MW3 reads: disc images (its disc), CD audio (a cue's tracks), cabinets
# (patch_import's InstallShield 5). mw3_main and map_source call rekit::register_disc_images().
target_link_libraries(mw3core PUBLIC rekit_core rekit_disc rekit_cdaudio rekit_cabinets mw3update)

# The x87 never fuses a multiply and an add; clang does by default on arm64,
# which rounds differently from the original (CLAUDE.md, FPU precision).
if(NOT MSVC)
  target_compile_options(mw3core PRIVATE -ffp-contract=off)
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang")  # clang-cl
  target_compile_options(mw3core PRIVATE /clang:-ffp-contract=off)
endif()

# Linked into the shared probe below: position-independent (the Mac's default;
# GCC on Linux needs it asked for, docs/linux.md).
set_target_properties(mw3core PROPERTIES POSITION_INDEPENDENT_CODE ON)

# A C interface over a few ported functions, for the differential tests that run
# the original x86 code in an emulator and compare (tests/differential).
add_library(mw3probe SHARED
  tests/probe.cpp
  tests/probe_clip3d.cpp
  tests/probe_clipfrustum.cpp
  tests/probe_zmodel_unused.cpp
  tests/probe_clip2d.cpp
  tests/probe_fogsort.cpp
  tests/probe_lighting.cpp
  tests/probe_drawtable.cpp
  tests/probe_matrix.cpp
  tests/probe_zmath_unused.cpp
  tests/probe_zimg_fonts.cpp
  tests/probe_s14_misc.cpp
  tests/probe_s21.cpp
  tests/probe_screen.cpp
  tests/probe_strips.cpp
  tests/probe_ripple.cpp
  tests/probe_cycle.cpp
  tests/probe_cockpit_sound.cpp
  tests/probe_objectives.cpp
  tests/probe_shade.cpp
  tests/probe_skins.cpp
  tests/probe_world.cpp
  tests/probe_modeldraw.cpp
  tests/probe_bake.cpp
  tests/probe_texload.cpp
  tests/probe_scenewalk.cpp
  tests/probe_damage.cpp
  tests/probe_interp.cpp
  tests/probe_app.cpp
  tests/probe_options.cpp
  tests/probe_states.cpp
  tests/probe_shadows.cpp
  tests/probe_shadow_image.cpp
  tests/probe_puffers.cpp
  tests/probe_move.cpp
  tests/probe_skis.cpp
  tests/probe_jets.cpp
  tests/probe_actions.cpp
  tests/probe_sound.cpp
  tests/probe_weapons.cpp
  tests/probe_weapons_run.cpp
  tests/probe_weapons_hit.cpp
  tests/probe_weapons_fly.cpp
  tests/probe_twod.cpp
  tests/probe_dev_text.cpp
  tests/probe_debug_keys.cpp
  tests/probe_shot.cpp
  tests/probe_motion_text.cpp
  tests/probe_mainmenu.cpp
  tests/probe_pocket_panel.cpp
  tests/probe_menus.cpp
  tests/probe_lab_list.cpp
  tests/probe_ctlscreen.cpp
  tests/probe_loadsave.cpp
  tests/probe_pilot.cpp
  tests/probe_zsave.cpp
  tests/probe_pilotscreen.cpp
  tests/probe_actionscreen.cpp
  tests/probe_briefing.cpp
  tests/probe_debriefing.cpp
  tests/probe_salvage_screen.cpp
  tests/probe_lab.cpp
  tests/probe_salvage.cpp
  tests/probe_update.cpp
  tests/probe_di.cpp
  tests/probe_inout.cpp
  tests/probe_place.cpp
  tests/probe_shotq.cpp
  tests/probe_command.cpp
  tests/probe_lance.cpp
  tests/probe_pocket.cpp
  tests/probe_entities.cpp
  tests/probe_collide.cpp
  tests/probe_anim_run.cpp
  tests/probe_action_lists.cpp
  tests/probe_mechanim.cpp
  tests/probe_pose.cpp
  tests/probe_parts.cpp
  tests/probe_controls.cpp
  tests/probe_ctlcfg.cpp
  tests/probe_ai.cpp
  tests/probe_zdec.cpp
  tests/probe_zgeo.cpp
  tests/probe_weiler.cpp
  tests/probe_convexify.cpp
  tests/probe_gmod_add.cpp
  tests/probe_ski.cpp
  tests/probe_crater.cpp
  tests/probe_sound_extra.cpp
  tests/probe_deaths.cpp
  tests/probe_ai_net.cpp
  tests/probe_ai_netwrite.cpp
  tests/probe_net_view.cpp
  tests/probe_net_cache.cpp
  tests/probe_aiv_edit.cpp
  tests/probe_vehicle_ddx.cpp
  tests/probe_inout_view.cpp
  tests/probe_aiv_save.cpp
  tests/probe_new_weapon.cpp
  tests/probe_aiv_add.cpp
  tests/probe_zinput.cpp
  tests/probe_settings.cpp
  tests/probe_mission.cpp
  tests/probe_player.cpp
  tests/probe_mech_build.cpp
  tests/probe_veh_basic.cpp
  tests/probe_veh_fieldbase.cpp
  tests/probe_veh_stealth.cpp
  tests/probe_basic_controls.cpp
  tests/probe_basic_follow.cpp
  tests/probe_script_cmds.cpp
  tests/probe_veh_dock.cpp
  tests/probe_veh_waynet.cpp
  tests/probe_bz2.cpp
  tests/probe_mech_repair.cpp
  tests/probe_mech_repair_store.cpp
  tests/probe_field_cut.cpp
  tests/probe_veh_controls.cpp
  tests/probe_ai_brain.cpp
  tests/probe_ai_orders.cpp
  tests/probe_ai_valve.cpp
  tests/probe_ai_target.cpp
  tests/probe_turret.cpp
  tests/probe_net105.cpp
  tests/probe_effects.cpp
  tests/probe_sensors.cpp
  tests/probe_anim_owner.cpp
  tests/probe_ai_lists.cpp
  tests/probe_glow.cpp
  tests/probe_camera_zone.cpp
  tests/probe_landmines.cpp
  tests/probe_entity_bind.cpp
  tests/probe_flares.cpp
  tests/probe_weather.cpp
  tests/probe_movie2d.cpp
  tests/probe_tint.cpp
  tests/probe_decal.cpp
  tests/probe_static.cpp
  tests/probe_entity_classes.cpp
  tests/probe_model_fx.cpp
  tests/probe_mix_fog.cpp
  tests/probe_gfx_flags.cpp
  tests/probe_fade.cpp
  tests/probe_fmv.cpp
  tests/probe_znet.cpp
  tests/probe_mech_net.cpp
  tests/probe_frame.cpp
  tests/probe_view.cpp
  tests/probe_hud.cpp
  tests/probe_mech_data.cpp
  tests/probe_debug_dialogs.cpp
  tests/probe_node_vehicle.cpp
  tests/probe_net_links.cpp
)
target_link_libraries(mw3probe PRIVATE mw3core)

enable_testing()
find_package(Threads REQUIRED)
add_executable(mw3render_worker_checks tests/test_render_worker.cpp)
target_include_directories(mw3render_worker_checks PRIVATE src)
target_link_libraries(mw3render_worker_checks PRIVATE Threads::Threads)
if(MSVC)
  target_compile_options(mw3render_worker_checks PRIVATE /EHsc)
endif()
add_test(NAME mw3render_worker_checks COMMAND mw3render_worker_checks)
set_tests_properties(mw3render_worker_checks PROPERTIES TIMEOUT 15)
add_executable(mw3game_health_checks tests/test_game_health.cpp)
target_include_directories(mw3game_health_checks PRIVATE src)
# The header lines' shared format sample, read by the launcher's checks too (#521).
target_compile_definitions(mw3game_health_checks PRIVATE
  "MW3_HEADER_SAMPLE=\"${CMAKE_CURRENT_SOURCE_DIR}/../../tests/fixtures/game_header_lines.txt\"")
if(MSVC)
  target_compile_options(mw3game_health_checks PRIVATE /EHsc)
endif()
add_test(NAME mw3game_health_checks COMMAND mw3game_health_checks)
set_tests_properties(mw3game_health_checks PROPERTIES TIMEOUT 15)
# Log line stamping, the problems log and MW3_LOG repeat counts (#521).
add_executable(mw3log_lines_checks tests/test_log_lines.cpp)
target_include_directories(mw3log_lines_checks PRIVATE src)
if(MSVC)
  target_compile_options(mw3log_lines_checks PRIVATE /EHsc)
endif()
add_test(NAME mw3log_lines_checks COMMAND mw3log_lines_checks)
set_tests_properties(mw3log_lines_checks PROPERTIES TIMEOUT 15)
# RunLog with real pipes: the drain before a fast exit (#521).
add_executable(mw3run_log_checks tests/test_run_log.cpp src/frontend/sdl/run_log.cpp
                                 src/frontend/sdl/log_start.cpp src/frontend/sdl/restart_parent.cpp)
target_include_directories(mw3run_log_checks PRIVATE src)
target_link_libraries(mw3run_log_checks PRIVATE Threads::Threads)
target_compile_definitions(mw3run_log_checks PRIVATE MW3_TEST_TMP="${CMAKE_CURRENT_BINARY_DIR}/test-tmp")
if(MSVC)
  target_compile_options(mw3run_log_checks PRIVATE /EHsc)
endif()
add_test(NAME mw3run_log_checks COMMAND mw3run_log_checks)
set_tests_properties(mw3run_log_checks PROPERTIES TIMEOUT 15)
# A restarted start closes the process it comes from when that one is stuck in its exit (restart_parent.h).
add_executable(mw3restart_parent_checks tests/test_restart_parent.cpp src/frontend/sdl/restart_parent.cpp)
target_include_directories(mw3restart_parent_checks PRIVATE src)
target_compile_definitions(mw3restart_parent_checks PRIVATE MW3_TEST_TMP="${CMAKE_CURRENT_BINARY_DIR}/test-tmp")
add_test(NAME mw3restart_parent_checks COMMAND mw3restart_parent_checks)
set_tests_properties(mw3restart_parent_checks PROPERTIES TIMEOUT 60)
add_executable(mw3derived_cache_checks tests/test_derived_cache.cpp)
target_include_directories(mw3derived_cache_checks PRIVATE src)
target_link_libraries(mw3derived_cache_checks PRIVATE Threads::Threads)
if(MSVC)
  target_compile_options(mw3derived_cache_checks PRIVATE /EHsc)
endif()
add_test(NAME mw3derived_cache_checks COMMAND mw3derived_cache_checks)
set_tests_properties(mw3derived_cache_checks PROPERTIES TIMEOUT 30)
add_executable(mw3performance_monitor_checks tests/test_performance_monitor.cpp)
target_include_directories(mw3performance_monitor_checks PRIVATE src)
target_compile_features(mw3performance_monitor_checks PRIVATE cxx_std_20)
add_test(NAME mw3performance_monitor_checks COMMAND mw3performance_monitor_checks)
add_executable(mw3prepared_checks tests/test_prepared_visuals.cpp)
target_include_directories(mw3prepared_checks PRIVATE third_party)
target_link_libraries(mw3prepared_checks PRIVATE mw3core)
if(MSVC)
  target_compile_options(mw3prepared_checks PRIVATE /EHsc)
endif()
add_test(NAME mw3prepared_checks COMMAND mw3prepared_checks)
# How the renderer reports and stores textures (#518); pure code, no GPU needed.
add_executable(mw3texture_checks tests/test_texture_storage.cpp)
target_include_directories(mw3texture_checks PRIVATE src)
if(MSVC)
  target_compile_options(mw3texture_checks PRIVATE /EHsc)
endif()
add_test(NAME mw3texture_checks COMMAND mw3texture_checks)
set_tests_properties(mw3texture_checks PROPERTIES TIMEOUT 30)
add_executable(mw3menu_background_checks tests/test_prepared_menu_background.cpp)
target_link_libraries(mw3menu_background_checks PRIVATE mw3core)
if(MSVC)
  target_compile_options(mw3menu_background_checks PRIVATE /EHsc)
endif()
add_test(NAME mw3menu_background_checks COMMAND mw3menu_background_checks)
# Measured local runtime is about 0.04 s; leave headroom for slow and debug CI runners.
set_tests_properties(mw3menu_background_checks PROPERTIES TIMEOUT 120)
add_library(mw3ground_export STATIC tools/analysis/ground_targets.cpp)
target_include_directories(mw3ground_export PRIVATE third_party)
target_link_libraries(mw3ground_export PUBLIC mw3core)
add_executable(mw3ground_targets tools/analysis/export_ground_targets.cpp)
target_link_libraries(mw3ground_targets PRIVATE mw3ground_export)
add_executable(mw3tests
  tests/main.cpp
  tests/test_donor_gaits.cpp
  tests/test_fixture_source_lifetime.cpp
  tests/test_forget_lock.cpp
  tests/test_model_bound.cpp
  tests/test_znet.cpp
  tests/test_cue.cpp
  tests/test_mipmaps.cpp
  tests/test_zimg_fonts.cpp
  tests/test_mech.cpp
  tests/test_mech_reader.cpp
  tests/test_msvc_rand.cpp
  tests/test_ztimer.cpp
  tests/test_fixed_step.cpp
  tests/test_physics_scheduler.cpp
  tests/physics_scheduler.cpp
  tests/test_physics_flight.cpp
  tests/physics_flight.cpp
  tests/test_physics_shots.cpp
  tests/physics_shots.cpp
  tests/physics_shots_pair.cpp
  tests/physics_firing_range.cpp
  tests/test_core_critical_updates.cpp  # ours: upstream's updates off in Core Critical builds (#766)
  tests/test_interp.cpp
  tests/test_shadow_plan.cpp
  tests/test_texture_rgba.cpp
  tests/test_fixed_clock.cpp
  tests/test_zgameapp.cpp
  tests/test_app.cpp
  tests/test_mainmenu.cpp
  tests/test_menus.cpp
  tests/test_zsnd_cd.cpp
  tests/test_zrndr_span.cpp
  tests/test_fixes.cpp
  tests/test_visual_distance.cpp
  tests/test_camera_visual_far.cpp
  tests/test_cockpit_hook.cpp  # Ours (#971): the HD cockpit scene-walk hook
  tests/test_thor_shot.cpp  # Ours (#1231): Thor LB10X shot presentation hooks
  tests/test_lance.cpp
  tests/test_nav.cpp
  tests/test_hunt.cpp
  tests/test_arena.cpp
  tests/test_arena_camera.cpp
  tests/test_photo_camera.cpp
  tests/test_photo_mode.cpp  # Ours (#781): freeze, resume and retirement lifecycle
  tests/test_arena_benchmark.cpp
  tests/test_replay.cpp
  tests/test_replay_game.cpp
  tests/test_arena_game.cpp
  tests/test_setup_sources.cpp
  tests/test_update.cpp
  tests/test_data_folder.cpp
  tests/test_patch12.cpp
  tests/test_video_device.cpp
  tests/test_debug_tools.cpp
  tests/test_resolution.cpp
  tests/test_zreader.cpp
  tests/test_controls_cfg.cpp
  tests/test_pilot_names.cpp
  tests/test_program.cpp
  tests/test_editor.cpp
  tests/test_load_watch.cpp
  tests/test_movie_shape.cpp
  tests/test_fmv_stream.cpp
  tests/test_hd_movie.cpp
  tests/test_mods.cpp
  tests/test_mech_stock_shares.cpp
  tests/test_complete_mech.cpp
  tests/test_mech_donor_export.cpp
  tests/test_mech_source_inventory.cpp
  src/upgrades/mods/tests/test_pack_library.cpp
  src/upgrades/mods/tests/test_content_report.cpp
  src/upgrades/hud/test_hud_records.cpp
  src/upgrades/hud/test_hud_startup.cpp
  tests/test_mod_install.cpp
  tests/test_import_folder.cpp
  tests/test_save_archive.cpp
  tests/test_found_worlds.cpp
  tests/test_mod_export_world.cpp
  tests/test_entry_archives.cpp
  tests/test_installer_read.cpp
  tests/test_reference.cpp
  tests/test_mod_campaign_pilots.cpp
  tests/test_campaign_entries.cpp
  tests/test_mods_delete.cpp
  tests/test_entry_pilot_copy.cpp
  tests/test_mod_copy_report.cpp
  tests/test_net_save.cpp
  tests/test_save_entry.cpp
  tests/test_weapon_save.cpp
  tests/test_new_weapon.cpp
  tests/test_salvage_chance.cpp
  tests/test_loadout_fallback.cpp
  tests/test_teleport.cpp
  tests/test_bounded_readers.cpp
  tests/test_anim_events.cpp
  tests/test_bounded_media.cpp
  tests/test_hooks.cpp
  tests/place_survey.cpp
  tests/producer_view_header_contract.cpp
  tests/test_producer_view.cpp
)
if(WIN32)
  target_sources(mw3tests PRIVATE tools/windows/utf8.manifest)
endif()
target_link_libraries(mw3tests PRIVATE mw3core mw3ground_export Threads::Threads
                                       rekit_test_build)  # the kit's test build: never the real /Applications (rekit/test_build.h)
# The physics tests repeat the game's arithmetic: rounded as mw3core rounds it.
if(NOT MSVC)
  target_compile_options(mw3tests PRIVATE -ffp-contract=off)
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang")  # clang-cl
  target_compile_options(mw3tests PRIVATE /clang:-ffp-contract=off)
endif()
target_include_directories(mw3tests PRIVATE third_party tests)  # nlohmann-json and the shared test runner
target_include_directories(mw3tests PRIVATE extern/re-kit/tests)  # own_home.h, the main's watch (BT-119)
# Tests that read the player's install skip themselves when it is not there.
target_compile_definitions(mw3tests PRIVATE MW3_GAME_DIR="${MW3_GAME_DIR}"
                                          MW3_TEST_TMP_ROOT="${CMAKE_BINARY_DIR}"
                                          MW3_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
add_test(NAME mw3tests COMMAND mw3tests)
# A test that ends the program early must not count as a pass. CTest ignores the exit code once it matches
# output, so the exit code and the message are two tests of one program.
add_executable(mw3early_exit_checks tests/main.cpp tests/test_early_exit.cpp)
target_link_libraries(mw3early_exit_checks PRIVATE mw3core rekit_test_build)
target_include_directories(mw3early_exit_checks PRIVATE tests extern/re-kit/tests)
target_compile_definitions(mw3early_exit_checks PRIVATE MW3_TEST_TMP_ROOT="${CMAKE_BINARY_DIR}")
add_test(NAME mw3early_exit_code COMMAND mw3early_exit_checks)
set_tests_properties(mw3early_exit_code PROPERTIES WILL_FAIL TRUE)
add_test(NAME mw3early_exit_message COMMAND mw3early_exit_checks)
set_tests_properties(mw3early_exit_message PROPERTIES
  PASS_REGULAR_EXPRESSION "FAILED early_exit_is_reported_as_a_failure ended the test program")
# A test filter meant for mw3tests, inherited from the shell, would leave the aborting test out.
set_tests_properties(mw3early_exit_code mw3early_exit_message PROPERTIES TIMEOUT 15
  ENVIRONMENT "MW3_TEST=early_exit_is_reported_as_a_failure;MW3_SKIP=")
if(NOT EMSCRIPTEN)
  target_sources(mw3tests PRIVATE
    tests/test_net_enet.cpp
    tests/test_server_preflight.cpp
    tests/test_server_match.cpp
    tests/test_server_settings.cpp
    tests/test_lobby_start.cpp
    tests/test_map_rotation.cpp
    tests/test_round_host.cpp
    tests/scripted_pilot.cpp
    tests/mech_misfortunes.cpp
    tests/test_dedicated_lobby_view.cpp
    tests/test_dedicated_map_text.cpp
    tests/test_dedicated_round.cpp
    tests/test_dedicated_drive.cpp
    tests/test_condition_correction.cpp
    tests/test_pose_correction.cpp
    tests/test_dedicated_round_game.cpp)
  target_link_libraries(mw3tests PRIVATE mw3net mw3server_core)
  if(MW3_DEDICATED_ROUNDS)
    target_sources(mw3tests PRIVATE
      tests/test_control_queue.cpp
      tests/test_dedicated_compare.cpp
      tests/test_dedicated_fight.cpp
      tests/test_dedicated_loadout.cpp
      tests/test_dedicated_mechs.cpp
      tests/test_many_mechs.cpp
      tests/test_new_pilots.cpp
      tests/test_dedicated_scoring.cpp
      tests/stepped_world.cpp
      tests/test_round_rules.cpp
      tests/test_round_world.cpp
      tests/test_round_duels.cpp
      tests/test_world_process.cpp)
    target_link_libraries(mw3tests PRIVATE mw3world_core mw3world_supervisor)
    add_dependencies(mw3tests mw3world)

    # The server's world for tests that hold the client's in their own process.
    add_executable(mw3stepped_world
      tests/stepped_world_main.cpp tests/stepped_world.cpp tests/mech_misfortunes.cpp)
    target_include_directories(mw3stepped_world PRIVATE tests)
    target_link_libraries(mw3stepped_world PRIVATE mw3world_core mw3world_supervisor)
    if(MSVC)
      target_compile_options(mw3stepped_world PRIVATE /EHsc)
    endif()
    add_dependencies(mw3tests mw3stepped_world)
  endif()
endif()

if(NOT EMSCRIPTEN AND NOT CMAKE_CROSSCOMPILING)
  target_sources(mw3tests PRIVATE tests/physics_pair.cpp tests/physics_scheduler_pair.cpp)
  add_test(
    NAME mw3physics_pair
    COMMAND
      "${CMAKE_COMMAND}"
      "-DMW3TESTS_BIN=$<TARGET_FILE:mw3tests>"
      "-DMW3_SOURCE_SHA=${MW3_SOURCE_SHA}"
      "-DMW3_BUILD_DIR=${CMAKE_CURRENT_BINARY_DIR}"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/physics_pair.cmake"
  )
  set_tests_properties(mw3physics_pair PROPERTIES TIMEOUT 180)
endif()

add_executable(mw3geometry_checks tests/test_geometry_handoff.cpp)
target_link_libraries(mw3geometry_checks PRIVATE mw3core)
if(MSVC)
  target_compile_options(mw3geometry_checks PRIVATE /EHsc)
endif()
add_test(NAME mw3geometry_checks COMMAND mw3geometry_checks)
# Draw-only terrain sidecars, one per operation world (#1011).
add_executable(mw3terrain_detail_checks tests/test_terrain_detail.cpp)
target_link_libraries(mw3terrain_detail_checks PRIVATE cc_geometry_resources)
target_include_directories(mw3terrain_detail_checks PRIVATE src)
if(MSVC)
  target_compile_options(mw3terrain_detail_checks PRIVATE /EHsc)
endif()
add_test(NAME mw3terrain_detail_checks COMMAND mw3terrain_detail_checks)
# The HD movie decoder on a clip it makes itself (#559); 77, CTest's skip,
# when this Windows can't encode H.264/AAC.
if(WIN32)
  add_executable(mw3hd_movie_checks tests/test_hd_movie_mf.cpp)
  target_link_libraries(mw3hd_movie_checks PRIVATE mw3core ole32 mfplat mfreadwrite mfuuid)
  if(MSVC)
    target_compile_options(mw3hd_movie_checks PRIVATE /EHsc)
  endif()
  add_test(NAME mw3hd_movie_checks COMMAND mw3hd_movie_checks)
  set_tests_properties(mw3hd_movie_checks PROPERTIES SKIP_RETURN_CODE 77)
endif()

# The browser build (docs/web-trial.md), a feasibility test: Emscripten only
# (emcmake cmake -B build-web), SDL3 and SDL3_ttf from Emscripten's ports.
# Two builds from the same objects: mw3-jspi.js (JSPI, the browser's own stack
# switching: smaller and faster) and mw3.js (Asyncify, every browser); the page
# loads the first where the browser has JSPI (docs/web-trial.md, How the loop runs).
if(EMSCRIPTEN)
  add_library(mw3web_objs OBJECT
    src/frontend/web/web_main.cpp
    src/frontend/web/web_render3d.cpp
    src/frontend/web/web_files.cpp
    src/frontend/web/web_input.cpp
    src/frontend/web/web_saves.cpp
    src/frontend/web/web_music.cpp
    src/upgrades/web/web_install.cpp
    src/frontend/sdl/campaign_chain.cpp
    src/frontend/sdl/sdl_input.cpp
    src/frontend/sdl/sdl_platform.cpp
    src/frontend/sdl/sdl_twod_host.cpp
    src/frontend/sdl/font_search.cpp
    src/frontend/sdl/gdi_font_size.cpp
    src/frontend/sdl/held_keys.cpp
    src/frontend/sdl/sdl_focus.cpp
    src/frontend/sdl/sdl_sound.cpp)
  target_compile_options(mw3web_objs PRIVATE --use-port=sdl3 --use-port=sdl3_ttf)
  target_link_libraries(mw3web_objs PRIVATE mw3core)
  foreach(variant mw3web mw3web_jspi)
    add_executable(${variant} $<TARGET_OBJECTS:mw3web_objs>)
    target_link_libraries(${variant} PRIVATE mw3core)
    # The native builds' main thread has megabytes of stack; the game's frames need it.
    target_link_options(${variant} PRIVATE --use-port=sdl3 --use-port=sdl3_ttf -sSTACK_SIZE=8MB
                        -sMIN_WEBGL_VERSION=2 -sMAX_WEBGL_VERSION=2 -Wl,--wrap=fopen -lidbfs.js -sALLOW_MEMORY_GROWTH -sMAXIMUM_MEMORY=4GB -sFORCE_FILESYSTEM
                        -sEXPORTED_RUNTIME_METHODS=FS,IDBFS,UTF8ToString,stringToNewUTF8,HEAPU8,addRunDependency,removeRunDependency)
  endforeach()
  target_link_options(mw3web PRIVATE -sASYNCIFY -sASYNCIFY_STACK_SIZE=1MB)
  target_link_options(mw3web_jspi PRIVATE -sJSPI)
  set_target_properties(mw3web PROPERTIES OUTPUT_NAME mw3 SUFFIX ".js" RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/web")
  set_target_properties(mw3web_jspi PROPERTIES OUTPUT_NAME mw3-jspi SUFFIX ".js" RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/web")
  foreach(f index.html game-folder.js mw3-page.js read-test.html)
    configure_file(src/frontend/web/page/${f} "${CMAKE_BINARY_DIR}/web/${f}" COPYONLY)
  endforeach()
  # The launcher's two fonts and their licence, for the page's look (docs/web-trial.md, The page).
  foreach(f font.ttf font_body.ttf font-OFL.txt)
    configure_file(assets/launcher/${f} "${CMAKE_BINARY_DIR}/web/${f}" COPYONLY)
  endforeach()
endif()

# The SDL3 front end and the programs on it. Not in the web build, which
# has its own above: Emscripten's ports cache holds an SDL3 package once the
# ports are built, and finding it would configure these native programs
# (and require glslangValidator on its UNIX).
option(MW3_CORE_CRITICAL_VULKAN "Build the experimental Core Critical Vulkan/DXGI renderer" OFF)
# Core Critical: its launcher updates the game, so upstream's in-game update check, update offer and install counts
# are left out (src/frontend/sdl/core_critical_updates.h). Directory-wide, like MW3_PACKAGE_BUILD, so mw3tests sees it.
option(MW3_CORE_CRITICAL_NO_UPSTREAM_UPDATES "Leave out upstream mech3-re's own update check and counts" ON)
if(MW3_CORE_CRITICAL_NO_UPSTREAM_UPDATES)
  add_compile_definitions(MW3_CORE_CRITICAL_NO_UPSTREAM_UPDATES=1)
endif()
if(NOT EMSCRIPTEN)
  find_package(SDL3 CONFIG QUIET)
  # SDL before 3.4.14 breaks its list of open audio devices when the default output changes while two are open, and
  # can then crash as the game quits (#1204). docs/deps.md names the version the releases use.
  set(MW3_SDL3_MINIMUM 3.4.14)
  if(SDL3_FOUND AND SDL3_VERSION VERSION_LESS MW3_SDL3_MINIMUM)
    message(FATAL_ERROR "SDL ${SDL3_VERSION} (${SDL3_DIR}) can crash the game as it quits. "
                        "Use SDL ${MW3_SDL3_MINIMUM} or later; docs/deps.md has the pinned release.")
  endif()
  if(MW3_CORE_CRITICAL_VULKAN)
    if(NOT WIN32 OR NOT SDL3_FOUND)
      message(FATAL_ERROR "The Core Critical Vulkan renderer requires Windows x64 and SDL3")
    endif()
    include(CheckCXXSourceCompiles)
    check_cxx_source_compiles("#if !defined(_M_X64) && !defined(__x86_64__)\n#error x64 required\n#endif\nint main() {}" MW3_CC_TARGET_X64)
    if(NOT MW3_CC_TARGET_X64)
      message(FATAL_ERROR "The Core Critical Vulkan renderer requires an x64 target")
    endif()
  endif()
endif()
if(NOT EMSCRIPTEN AND SDL3_FOUND)
  # Platform implementations on SDL (docs/program.md): window and message
  # pump, input, render3d, sound, music; the debug world loader.
  add_library(mw3sdl STATIC
    src/frontend/debug_world.cpp
    src/frontend/sdl/sdl_input.cpp
    src/frontend/sdl/sdl_force.cpp
    src/frontend/sdl/sdl_install.cpp
    src/frontend/sdl/held_keys.cpp
    src/frontend/sdl/sdl_music.cpp
    src/frontend/sdl/sdl_platform.cpp
    src/frontend/sdl/sdl_loading.cpp
    src/frontend/sdl/gpu_hud.cpp
    src/frontend/sdl/gpu_hud_menu_sprites.cpp
    src/frontend/sdl/hud_selection_adapter.cpp
    src/frontend/sdl/sdl_mods.cpp
    src/frontend/sdl/editor_context.cpp
    src/frontend/sdl/editor_forms_imgui.cpp
    src/frontend/sdl/sdl_render3d.cpp
    src/frontend/sdl/screenshot.cpp  # Ours (#781): owned PNG publication
    src/frontend/sdl/sdl_sound.cpp
    src/frontend/sdl/sdl_vfw.cpp
    src/frontend/sdl/net_upnp.cpp
    src/frontend/sdl/sdl_child.cpp
    src/frontend/sdl/sdl_focus.cpp
    src/frontend/sdl/log_start.cpp
    src/frontend/sdl/editor_imgui.cpp
  )
  # Ours: mw3net (which links enet) in place of enet alone.
  target_link_libraries(mw3sdl PUBLIC mw3core SDL3::SDL3 mw3net miniupnpc rekit_sdl_core)  # the setup kit's pickers and helpers, over rekit_core (BT-124)
  if(MSVC)
    target_compile_options(mw3sdl PRIVATE /EHsc)
  endif()
  # Ours (issue #15): the Mac's RAW MOUSE through GameController's GCMouse
  # (sdl_rawmouse.h); SDL's Cocoa motion is the system's curve.
  if(APPLE)
    enable_language(OBJCXX)
    target_sources(mw3sdl PRIVATE src/frontend/sdl/sdl_rawmouse_mac.mm)
    target_link_libraries(mw3sdl PUBLIC "-framework GameController" "-framework Foundation" "-framework CoreGraphics")
  endif()
  target_link_libraries(mw3sdl PUBLIC ${CMAKE_DL_LIBS})  # held_keys.cpp: X11 opened when there (Linux)
  # Dear ImGui (third_party/imgui, VERSION.txt): the game editor's dialogs only
  # (docs/editor.md); in the programs through mw3sdl, never in mw3core or the probes.
  add_library(mw3imgui STATIC
    third_party/imgui/imgui.cpp
    third_party/imgui/imgui_draw.cpp
    third_party/imgui/imgui_tables.cpp
    third_party/imgui/imgui_widgets.cpp
    third_party/imgui/backends/imgui_impl_sdl3.cpp
    third_party/imgui/backends/imgui_impl_sdlgpu3.cpp
  )
  target_include_directories(mw3imgui PUBLIC third_party/imgui)
  target_link_libraries(mw3imgui PUBLIC SDL3::SDL3)
  target_compile_options(mw3imgui PRIVATE "$<IF:$<CXX_COMPILER_ID:MSVC>,/w,-w>")
  target_link_libraries(mw3sdl PUBLIC mw3imgui)
  if(MW3_CORE_CRITICAL_VULKAN)
    find_path(MW3_VULKAN_HEADERS vulkan/vulkan_core.h REQUIRED
      HINTS ENV VULKAN_SDK PATH_SUFFIXES Include include)
    target_sources(mw3imgui PRIVATE third_party/imgui/backends/imgui_impl_vulkan.cpp)
    target_include_directories(mw3imgui PRIVATE "${MW3_VULKAN_HEADERS}")
    target_compile_definitions(mw3imgui PRIVATE IMGUI_IMPL_VULKAN_NO_PROTOTYPES)
    add_subdirectory(src/frontend/core_critical)
    target_link_libraries(mw3ccvulkan PRIVATE mw3imgui)
    target_link_libraries(mw3sdl PRIVATE mw3ccvulkan)
    target_compile_definitions(mw3sdl PRIVATE CC_MW3_RE_ADAPTER=1)
  endif()
  # RmlUi (third_party/rmlui, VERSION.txt): the launcher's screens (docs/launcher.md, How it is drawn); its fonts by
  # FreeType, the one SDL3_ttf is built with.
  find_package(Freetype REQUIRED)
  file(GLOB_RECURSE rmlui_sources CONFIGURE_DEPENDS third_party/rmlui/Source/Core/*.cpp)
  add_library(mw3rmlui STATIC ${rmlui_sources})
  target_include_directories(mw3rmlui PUBLIC third_party/rmlui/Include)
  target_compile_definitions(mw3rmlui PUBLIC RMLUI_STATIC_LIB PRIVATE RMLUI_FONT_ENGINE_FREETYPE RMLUI_VERSION="6.3")
  target_compile_options(mw3rmlui PRIVATE "$<IF:$<CXX_COMPILER_ID:MSVC>,/w,-w>")
  target_link_libraries(mw3rmlui PRIVATE Freetype::Freetype)
  # Windows: the Direct3D 12 shaders (sdl_render3d.hlsl), DXIL by the
  # Windows SDK's dxc, as headers the renderer includes.
  if(WIN32)
    find_program(DXC dxc REQUIRED)
    set(hlsl ${CMAKE_SOURCE_DIR}/src/frontend/sdl/sdl_render3d.hlsl)
    set(dxil_dir ${CMAKE_BINARY_DIR}/dxil)
    set(dxil_headers)
    foreach(stage vs:vs_6_0 fs_tex:ps_6_0 fs_flat:ps_6_0)
      string(REPLACE ":" ";" pair ${stage})
      list(GET pair 0 entry)
      list(GET pair 1 profile)
      add_custom_command(OUTPUT ${dxil_dir}/${entry}.h
                         COMMAND ${CMAKE_COMMAND} -E make_directory ${dxil_dir}
                         COMMAND ${DXC} -nologo -T ${profile} -E ${entry} -Fh ${dxil_dir}/${entry}.h -Vn kDxil_${entry} ${hlsl}
                         DEPENDS ${hlsl} VERBATIM)
      list(APPEND dxil_headers ${dxil_dir}/${entry}.h)
    endforeach()
    target_sources(mw3sdl PRIVATE ${dxil_headers})
    target_include_directories(mw3sdl PRIVATE ${dxil_dir})
    target_compile_definitions(mw3sdl PRIVATE MW3_HAVE_DXIL=1)
  endif()
  # Vulkan (Linux; anywhere glslangValidator is found): the shaders'
  # GLSL twin (sdl_render3d.glsl), SPIR-V by Khronos's glslangValidator, as
  # headers of uint32_t words. Linux has no other GPU format, so there it
  # is required.
  if(UNIX AND NOT APPLE)
    find_program(GLSLANG glslangValidator REQUIRED)
  else()
    find_program(GLSLANG glslangValidator)
  endif()
  if(GLSLANG)
    set(glsl ${CMAKE_SOURCE_DIR}/src/frontend/sdl/sdl_render3d.glsl)
    set(spv_dir ${CMAKE_BINARY_DIR}/spirv)
    set(spv_headers)
    foreach(stage vs:vert:VS fs_tex:frag:FS_TEX fs_flat:frag:FS_FLAT)
      string(REPLACE ":" ";" parts ${stage})
      list(GET parts 0 entry)
      list(GET parts 1 kind)
      list(GET parts 2 define)
      add_custom_command(OUTPUT ${spv_dir}/spv_${entry}.h
                         COMMAND ${CMAKE_COMMAND} -E make_directory ${spv_dir}
                         COMMAND ${GLSLANG} -V -S ${kind} -D${define} --quiet --vn kSpv_${entry} -o ${spv_dir}/spv_${entry}.h ${glsl}
                         DEPENDS ${glsl} VERBATIM)
      list(APPEND spv_headers ${spv_dir}/spv_${entry}.h)
    endforeach()
    target_sources(mw3sdl PRIVATE ${spv_headers})
    target_include_directories(mw3sdl PRIVATE ${spv_dir})
    target_compile_definitions(mw3sdl PRIVATE MW3_HAVE_SPIRV=1)
  endif()
  # Music files other than .wav decode with SDL3_sound (brew install sdl3_sound;
  # Windows: its -devel-VC.zip in deps\, found through SDL3_sound_ROOT).
  find_package(SDL3_sound CONFIG QUIET)
  if(SDL3_sound_FOUND)
    target_link_libraries(mw3sdl PUBLIC SDL3_sound::SDL3_sound)
    target_compile_definitions(mw3sdl PRIVATE MW3_HAVE_SDL_SOUND=1)
  else()
    message(STATUS "SDL3_sound not found: music plays .wav tracks only")
  endif()
  # The game, and its front end's tests: the 2D text needs SDL3_ttf.
  find_package(SDL3_ttf CONFIG QUIET)
  if(SDL3_ttf_FOUND)
    add_library(mw3text STATIC src/frontend/sdl/sdl_twod_host.cpp src/frontend/sdl/font_search.cpp
                src/frontend/sdl/gdi_font_size.cpp
                src/frontend/sdl/text_fit.cpp src/frontend/sdl/launcher_notes.cpp src/frontend/sdl/movie_import.cpp
                src/frontend/sdl/mw3_recipe.cpp
                src/frontend/sdl/mw3_old_installs.cpp ${CMAKE_BINARY_DIR}/known_files.cpp
                src/frontend/sdl/vulkan_check.cpp)
    target_link_libraries(mw3text PUBLIC mw3sdl SDL3_ttf::SDL3_ttf)
    if(NOT MW3_PACKAGE)
      target_compile_definitions(mw3text PRIVATE MW3_ASSETS_DIR="${CMAKE_SOURCE_DIR}/assets")
    endif()
    add_executable(mw3
      src/frontend/sdl/mw3_main.cpp
      src/frontend/sdl/sdl_restart.cpp
      src/frontend/sdl/win_cmdline.cpp
      src/frontend/sdl/run_log.cpp
      src/frontend/sdl/restart_parent.cpp
      src/frontend/sdl/crash_report.cpp
      src/frontend/sdl/launcher.cpp
      src/frontend/sdl/launcher_ui.cpp
      src/frontend/sdl/launcher_own.cpp
      src/frontend/sdl/launcher_folder.cpp
      src/frontend/sdl/launcher_mw3_setup.cpp
      src/frontend/sdl/sdl_update.cpp
      src/frontend/sdl/sdl_games.cpp
      src/frontend/sdl/sdl_catalog.cpp
      src/frontend/sdl/debug_states.cpp
      src/frontend/sdl/campaign_chain.cpp
      src/frontend/sdl/modes_chain.cpp
      src/frontend/sdl/first_run_import.cpp
      src/frontend/sdl/replay_view.cpp
      src/frontend/sdl/replay_ui.cpp
      src/frontend/sdl/replay3d_view.cpp
      src/frontend/sdl/photo_mode_view.cpp  # Ours (#781): mission photo controls
      src/frontend/sdl/arena_camera_view.cpp  # ours (#529): the watched arena's spectator camera
      src/frontend/sdl/watch_launch.cpp
    )
    target_link_libraries(mw3 PRIVATE mw3rmlui mw3text mw3sdl mw3core SDL3::SDL3)
    add_test(NAME mw3_lens_flare_cli
             COMMAND "${CMAKE_COMMAND}" "-DMW3=$<TARGET_FILE:mw3>"
                     -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_lens_flare_cli.cmake")
    add_test(NAME mw3_sun_test_cli
             COMMAND "${CMAKE_COMMAND}" "-DMW3=$<TARGET_FILE:mw3>"
                     -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_sun_test_cli.cmake")
    if(MSVC)
      target_compile_options(mw3text PRIVATE /EHsc)
      target_compile_options(mw3 PRIVATE /EHsc)
      if(WIN32)
        # Preserve optimized code generation while keeping a PDB for crash RVA symbolization.
        target_compile_options(mw3core PRIVATE /Zi)
        target_compile_options(cc_geometry_resources PRIVATE /Zi)
        target_compile_options(mw3sdl PRIVATE /Zi)
        target_compile_options(enet PRIVATE /Zi)
        target_compile_options(miniupnpc PRIVATE /Zi)
        target_compile_options(mw3imgui PRIVATE /Zi)
        target_compile_options(mw3text PRIVATE /Zi)
        target_compile_options(mw3 PRIVATE /Zi)
        if(MW3_CORE_CRITICAL_VULKAN)
          target_compile_options(mw3ccvulkan PRIVATE /Zi)
        endif()
        target_link_options(mw3 PRIVATE /DEBUG /OPT:REF /OPT:ICF
                            "/PDB:$<TARGET_FILE_DIR:mw3>/mw3.pdb")
      endif()
    endif()
    if(MW3_CORE_CRITICAL_VULKAN)
      target_compile_definitions(mw3 PRIVATE CC_MW3_RE_ADAPTER=1)
    endif()
    target_compile_definitions(mw3 PRIVATE MW3_SOURCE_SHA="${MW3_SOURCE_SHA}" MW3_VERSION="${MW3_VERSION}")
    # The games' own find screen until d1 (docs/launcher-split.md): launcher.cpp's older path (finding, checking and
    # copying in the game files itself) is built into mw3 (and mw3pm), not into mw3launcher.
    target_compile_definitions(mw3 PRIVATE MW3_GAME_FIND_SCREEN=1)
    # The launcher's art (assets/launcher) in a development build; a package
    # carries it beside the exe (tools/windows/package.cmd) or in the app's
    # Resources (tools/macos/make_app.sh), and keeps no path of this machine.
    if(NOT MW3_PACKAGE)
      target_compile_definitions(mw3 PRIVATE MW3_ASSETS_DIR="${CMAKE_SOURCE_DIR}/assets")
      target_compile_definitions(mw3 PRIVATE MW3_GAME_DIR="${MW3_GAME_DIR}")
    endif()
    # Windows: the version resource and our placeholder icon (tools/windows).
    if(WIN32)
      set(MW3_RC_NAME "MechWarrior 3 rebuild")
      set(MW3_RC_FILE "mw3.exe")
      set(MW3_RC_ICON "ICON_MAIN ICON \"${CMAKE_SOURCE_DIR}/tools/windows/mw3.ico\"")
      configure_file(tools/windows/version.rc.in ${CMAKE_BINARY_DIR}/mw3.rc)
      target_sources(mw3 PRIVATE ${CMAKE_BINARY_DIR}/mw3.rc)
      target_sources(mw3 PRIVATE tools/windows/utf8.manifest)
    endif()
    # A package build is a Windows GUI program: no console window beside the
    # game, its output in the write dir's mw3.log (mw3_main.cpp); `main` stays
    # the entry. The development build keeps its console.
    if(WIN32 AND MW3_PACKAGE)
      if(MSVC)
        target_link_options(mw3 PRIVATE /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup)
      else()
        target_link_options(mw3 PRIVATE -mwindows)
      endif()
    endif()
    # Windows: the DLLs mw3.exe links (SDL3, SDL3_ttf, SDL3_sound) copied beside it.
    if(WIN32 AND NOT CMAKE_VERSION VERSION_LESS 3.21)
      add_custom_command(TARGET mw3 POST_BUILD
                         COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_RUNTIME_DLLS:mw3> $<TARGET_FILE_DIR:mw3>
                         COMMAND_EXPAND_LISTS)
    endif()
    # The setup kit's settings file (rekit/settings.h; docs/in-game-menu.md), beside mw3 as in every package, so a
    # development run reads it too; copied again whenever it changes.
    set(MW3_KIT_SETTINGS_OUT ${CMAKE_BINARY_DIR}/setup-kit-settings.json)
    add_custom_command(OUTPUT ${MW3_KIT_SETTINGS_OUT}
                       COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_SOURCE_DIR}/assets/setup-kit-settings.json ${MW3_KIT_SETTINGS_OUT}
                       DEPENDS ${CMAKE_SOURCE_DIR}/assets/setup-kit-settings.json)
    # The game's badge for the menu's header (menu_theme), beside mw3 as in every package.
    set(MW3_BADGE_OUT ${CMAKE_BINARY_DIR}/badge_mw3.png)
    add_custom_command(OUTPUT ${MW3_BADGE_OUT}
                       COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_SOURCE_DIR}/assets/launcher/badge_mw3.png ${MW3_BADGE_OUT}
                       DEPENDS ${CMAKE_SOURCE_DIR}/assets/launcher/badge_mw3.png)
    add_custom_target(mw3_kit_settings DEPENDS ${MW3_KIT_SETTINGS_OUT} ${MW3_BADGE_OUT})
    add_dependencies(mw3 mw3_kit_settings)
    # The launcher (docs/launcher.md, The two programs; games-layout.md): the
    # main icon, its own program; MECHWARRIOR 3 starts mw3 beside it.
    add_executable(mw3launcher
      src/frontend/sdl/launcher_main.cpp
      src/frontend/sdl/launcher.cpp
      src/frontend/sdl/launcher_ui.cpp
      src/frontend/sdl/launcher_own.cpp
      src/frontend/sdl/launcher_folder.cpp
      src/frontend/sdl/sdl_update.cpp
      src/frontend/sdl/sdl_games.cpp
      src/frontend/sdl/sdl_catalog.cpp
      src/frontend/sdl/run_log.cpp
      src/frontend/sdl/restart_parent.cpp
      src/frontend/sdl/crash_report.cpp
      # No game code, built in the game's libraries too (mw3sdl, mw3text): the launcher's own copies of them.
      src/frontend/sdl/log_start.cpp
      src/frontend/sdl/sdl_child.cpp
      src/frontend/sdl/sdl_focus.cpp
      src/frontend/sdl/text_fit.cpp
      src/frontend/sdl/vulkan_check.cpp
    )
    # No game code (launcher split b6, docs/launcher-split.md): the setup kit (rekit_sdl, rekit with it), RmlUi, the
    # update check and SDL.
    target_link_libraries(mw3launcher PRIVATE mw3rmlui mw3update rekit_sdl SDL3::SDL3)
    if(APPLE)
      target_link_libraries(mw3launcher PRIVATE "-framework Foundation")  # sdl_games' Dock and Finder calls (objc)
    elseif(NOT WIN32)
      # Linux: launcher.cpp's font_path searches the system's fonts (font_search, which opens them through SDL_ttf).
      target_sources(mw3launcher PRIVATE src/frontend/sdl/font_search.cpp)
      target_link_libraries(mw3launcher PRIVATE SDL3_ttf::SDL3_ttf)
    endif()
    target_compile_definitions(mw3launcher PRIVATE MW3_VERSION="${MW3_VERSION}")
    if(NOT MW3_PACKAGE)
      target_compile_definitions(mw3launcher PRIVATE MW3_ASSETS_DIR="${CMAKE_SOURCE_DIR}/assets")
    endif()
    if(WIN32)
      set(MW3_RC_NAME "MW3 Rebuild")
      set(MW3_RC_FILE "mw3launcher.exe")
      set(MW3_RC_ICON "ICON_MAIN ICON \"${CMAKE_SOURCE_DIR}/tools/windows/mw3.ico\"")
      configure_file(tools/windows/version.rc.in ${CMAKE_BINARY_DIR}/mw3launcher.rc)
      target_sources(mw3launcher PRIVATE ${CMAKE_BINARY_DIR}/mw3launcher.rc)
      target_sources(mw3launcher PRIVATE tools/windows/utf8.manifest)
      # No console, in every build: it is only ever a window (its log is
      # mw3launcher.log in the write dir).
      if(MSVC)
        target_link_options(mw3launcher PRIVATE /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup)
      else()
        target_link_options(mw3launcher PRIVATE -mwindows)
      endif()
      if(NOT CMAKE_VERSION VERSION_LESS 3.21)
        add_custom_command(TARGET mw3launcher POST_BUILD
                           COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_RUNTIME_DLLS:mw3launcher> $<TARGET_FILE_DIR:mw3launcher>
                           COMMAND_EXPAND_LISTS)
      endif()
    endif()
    # The Indeo helper's stand-in for the tests (tools/indeo; the real
    # mw3indeo.exe is 32-bit Windows, built by tools/windows/build.cmd).
    add_executable(mw3indeo_fake tools/indeo/mw3indeo_fake.cpp)
    target_link_libraries(mw3indeo_fake PRIVATE mw3core)
    add_executable(mw3sdltests
      tests/main.cpp
      tests/test_quiet_music.cpp  # ours: no music aloud in a run no player hears
      tests/test_sdl_frontend.cpp
      tests/test_input_bindings.cpp
      tests/test_photo_mode_view.cpp  # Ours (#781): actual pump/controller regression
      src/frontend/sdl/photo_mode_view.cpp
      src/frontend/sdl/replay_ui.cpp
      tests/test_loading.cpp
      tests/test_sdl_new_world.cpp
      tests/test_win_cmdline.cpp
      tests/test_log_start.cpp
      tests/test_screenshot.cpp  # Ours (#781): authored pixels and real writer failures
      src/frontend/sdl/sdl_update.cpp
      src/frontend/sdl/sdl_games.cpp
      src/frontend/sdl/sdl_catalog.cpp
      src/frontend/sdl/launcher_own.cpp
      src/frontend/sdl/launcher_folder.cpp
      src/frontend/sdl/sdl_restart.cpp
      src/frontend/sdl/crash_report.cpp
      src/frontend/sdl/run_log.cpp
      src/frontend/sdl/restart_parent.cpp
      src/frontend/sdl/win_cmdline.cpp
      tests/test_net_enet.cpp
      tests/test_net_upnp.cpp
    )
    target_link_libraries(mw3sdltests PRIVATE mw3text mw3sdl mw3core SDL3::SDL3 rekit_test_build)  # the kit's test build (rekit/test_build.h)
    if(WIN32)
      target_link_libraries(mw3sdltests PRIVATE ws2_32)  # the kit's count_server.h (the counts' stand-in server)
    endif()
    # The kit's test keys (signed catalogs in the original files' check; Monocypher is in rekit).
    target_include_directories(mw3sdltests PRIVATE extern/re-kit/tests extern/re-kit/third_party)
    add_executable(mw3frontend_lifetime_checks tests/test_frontend_lifetime.cpp)
    target_link_libraries(mw3frontend_lifetime_checks PRIVATE mw3text mw3sdl mw3core SDL3::SDL3)
    target_compile_definitions(mw3frontend_lifetime_checks PRIVATE
      MW3_LIFETIME_TEST_ROOT="${CMAKE_CURRENT_BINARY_DIR}")
    if(MSVC)
      target_compile_options(mw3frontend_lifetime_checks PRIVATE /EHsc)
    endif()
    add_test(NAME mw3frontend_lifetime_checks COMMAND mw3frontend_lifetime_checks)
    if(WIN32 AND NOT CMAKE_VERSION VERSION_LESS 3.21)
      add_custom_command(TARGET mw3frontend_lifetime_checks POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_RUNTIME_DLLS:mw3frontend_lifetime_checks> $<TARGET_FILE_DIR:mw3frontend_lifetime_checks>
        COMMAND_EXPAND_LISTS)
    endif()
    add_executable(mw3hud_checks tests/test_gpu_hud.cpp)
    target_link_libraries(mw3hud_checks PRIVATE mw3text mw3sdl mw3core SDL3::SDL3)
    if(MSVC)
      target_compile_options(mw3hud_checks PRIVATE /EHsc)
    endif()
    add_test(NAME mw3hud_checks COMMAND mw3hud_checks)
    add_test(NAME mw3hud_geometry_checks COMMAND mw3hud_checks --geometry-only)
    if(WIN32 AND NOT CMAKE_VERSION VERSION_LESS 3.21)
      add_custom_command(TARGET mw3hud_checks POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_RUNTIME_DLLS:mw3hud_checks> $<TARGET_FILE_DIR:mw3hud_checks>
        COMMAND_EXPAND_LISTS)
    endif()
    # HD menu stage D: menu text and sprites at output resolution (menu_sprites.h).
    add_executable(mw3menu_sprite_checks tests/test_menu_sprites.cpp)
    target_link_libraries(mw3menu_sprite_checks PRIVATE mw3text mw3sdl mw3core SDL3::SDL3)
    if(MSVC)
      target_compile_options(mw3menu_sprite_checks PRIVATE /EHsc)
    endif()
    add_test(NAME mw3menu_sprite_checks COMMAND mw3menu_sprite_checks)
    if(WIN32 AND NOT CMAKE_VERSION VERSION_LESS 3.21)
      add_custom_command(TARGET mw3menu_sprite_checks POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_RUNTIME_DLLS:mw3menu_sprite_checks> $<TARGET_FILE_DIR:mw3menu_sprite_checks>
        COMMAND_EXPAND_LISTS)
    endif()
    target_compile_definitions(mw3sdltests PRIVATE MW3_SDL_TESTS=1 MW3_GAME_DIR="${MW3_GAME_DIR}"
                                                 MW3_TEST_TMP_ROOT="${CMAKE_BINARY_DIR}"
                                                 MW3_BIN="$<TARGET_FILE:mw3>"
                                                 MW3_LAUNCHER_BIN="$<TARGET_FILE:mw3launcher>"
                                                 MW3_ASSETS_FOR_TESTS="${CMAKE_SOURCE_DIR}/assets"
                                                 MW3_FAKE_INDEO="$<TARGET_FILE:mw3indeo_fake>"
                                                 MW3_IMPORT_BIN="$<TARGET_FILE_DIR:mw3>/mw3import")
    add_dependencies(mw3sdltests mw3indeo_fake)
    add_dependencies(mw3sdltests mw3)
    add_dependencies(mw3sdltests mw3launcher)
    add_test(NAME mw3sdltests COMMAND mw3sdltests)
  else()
    message(STATUS "SDL3_ttf not found: mw3 is not built (brew install sdl3_ttf)")
  endif()
  # Development tools (not part of the port): the world viewer.
  add_executable(mw3view tools/viewer/viewer.cpp)
  target_link_libraries(mw3view PRIVATE mw3core mw3sdl SDL3::SDL3)
  target_compile_definitions(mw3view PRIVATE MW3_GAME_DIR="${MW3_GAME_DIR}")
  # Each mech of the player's own mechlib.zbd as an STL, posed, for 3D printing (tools/viewer/mw3stl.cpp).
  # Ours (#289): the viewer's scene.cpp is mw3core's src/mech3/world_mesh.cpp, so mw3stl takes it from there.
  add_executable(mw3stl tools/viewer/mw3stl.cpp)
  target_link_libraries(mw3stl PRIVATE mw3core)
  # The importer's movies (docs/fmv.md, The imported movies): only with FFmpeg's
  # libraries (Indeo 5 decoding, the MPEG-1 encoder); not needed to build the game.
  # pkg-config's (brew install ffmpeg), else a prebuilt shared build's include\
  # and lib\ (Windows: deps\ffmpeg-*-shared*, or -DFFMPEG_DIR; docs/windows.md).
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(FFMPEG IMPORTED_TARGET libavformat libavcodec libswscale libavutil)
  endif()
  set(MW3_FFMPEG "")
  if(FFMPEG_FOUND)
    set(MW3_FFMPEG PkgConfig::FFMPEG)
  else()
    if(NOT FFMPEG_DIR)
      file(GLOB _ffmpeg_dirs "${CMAKE_SOURCE_DIR}/deps/ffmpeg-*shared*")
      if(_ffmpeg_dirs)
        list(GET _ffmpeg_dirs 0 FFMPEG_DIR)
      endif()
    endif()
    if(FFMPEG_DIR AND EXISTS "${FFMPEG_DIR}/include/libavformat/avformat.h")
      add_library(mw3_ffmpeg INTERFACE)
      target_include_directories(mw3_ffmpeg INTERFACE "${FFMPEG_DIR}/include")
      foreach(_lib avformat avcodec swscale avutil)
        find_library(_ffmpeg_${_lib} NAMES ${_lib} PATHS "${FFMPEG_DIR}/lib" NO_DEFAULT_PATH)
        target_link_libraries(mw3_ffmpeg INTERFACE ${_ffmpeg_${_lib}})
      endforeach()
      set(MW3_FFMPEG mw3_ffmpeg)
      file(GLOB MW3_FFMPEG_DLLS "${FFMPEG_DIR}/bin/*.dll")
    endif()
  endif()
  if(MW3_FFMPEG)
    add_executable(mw3import tools/import/mw3import.cpp)
    if(WIN32)
      target_sources(mw3import PRIVATE tools/windows/utf8.manifest)
    endif()
    target_link_libraries(mw3import PRIVATE mw3core ${MW3_FFMPEG} SDL3::SDL3)
    # FFmpeg's headers by -I, not -isystem: a stray FFmpeg in /usr/local/include
    # (another major version) otherwise wins over them and the structs disagree.
    set_target_properties(mw3import PROPERTIES NO_SYSTEM_FROM_IMPORTED ON)
    target_compile_definitions(mw3import PRIVATE MW3_VERSION="${MW3_VERSION}")
    if(NOT MW3_PACKAGE)
      target_compile_definitions(mw3import PRIVATE MW3_GAME_DIR="${MW3_GAME_DIR}")
    endif()
    if(WIN32)
      set(MW3_RC_NAME "MechWarrior 3 rebuild: movie and music importer")
      set(MW3_RC_FILE "mw3import.exe")
      set(MW3_RC_ICON "")
      configure_file(tools/windows/version.rc.in ${CMAKE_BINARY_DIR}/mw3import.rc)
      target_sources(mw3import PRIVATE ${CMAKE_BINARY_DIR}/mw3import.rc)
    endif()
    if(MW3_FFMPEG_DLLS)  # the DLLs beside mw3import.exe, as SDL3.dll is beside mw3.exe
      add_custom_command(TARGET mw3import POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different ${MW3_FFMPEG_DLLS}
                         $<TARGET_FILE_DIR:mw3import>)
    endif()
  else()
    message(STATUS "FFmpeg's libraries not found: mw3import is not built (brew install ffmpeg; Windows: docs/windows.md)")
  endif()
  # A renderer recording played into the SDL GPU renderer (docs/web-trial.md, The renderers compared).
  add_executable(mw3r3dreplay tools/r3dreplay/r3dreplay.cpp)
  target_link_libraries(mw3r3dreplay PRIVATE mw3core mw3sdl SDL3::SDL3)
  # Plays one game sound through zSound and SDL audio (docs/sound.md).
  add_executable(mw3soundcheck tools/soundcheck/soundcheck.cpp)
  target_link_libraries(mw3soundcheck PRIVATE mw3core mw3sdl SDL3::SDL3)
  target_compile_definitions(mw3soundcheck PRIVATE MW3_GAME_DIR="${MW3_GAME_DIR}")
endif()
