# The weapon scenarios of mw3physics_pair (#1155, tests/physics_shots_pair.cpp),
# included by physics_pair.cmake after the scheduler's checks, whose helpers it uses.
#
# The expected events were worked out by hand from weapons.zrd's numbers and the
# action lists' rules, so the original's child is checked too, not only copied.

# Records per scenario: what each prints when nothing is lost.
set(MW3_SHOTS_SCENARIOS
  straight water obstacles obstacles_frames same_sample pellets long_missiles ground
  ground_no_artemis drift shot_down shootable slots air_strikes beams hidden_shooter return_fire)
set(MW3_SHOTS_RECORDS
  685 627 2643 2643 647 1193 1183 609
  609 2141 1021 2721 489 4396 564 142 897)
set(MW3_SHOTS_SPANS 30 300 3000)
set(MW3_SHOTS_LARGEST_WORK 100)

function(mw3_shots_expected_record_count scenario out_count)
  set(${out_count} -1 PARENT_SCOPE)
  if("${scenario}" MATCHES "^shots_work_idle_(30|300|3000)_one_v1$")
    set(${out_count} 34 PARENT_SCOPE)
  elseif("${scenario}" MATCHES "^shots_work_straight_(30|300|3000)_one_v1$")
    set(${out_count} 73 PARENT_SCOPE)
  elseif("${scenario}" MATCHES "^shots_work_(big_lrm|lrm|narc|srm|streak)_one_v1$")
    set(${out_count} 39 PARENT_SCOPE)
  elseif("${scenario}" STREQUAL "shots_work_tag_missile_one_v1")
    set(${out_count} 49 PARENT_SCOPE)
  elseif("${scenario}" MATCHES "^shots_([a-z_]+)_(one|split|uneven)_v1$")
    list(FIND MW3_SHOTS_SCENARIOS "${CMAKE_MATCH_1}" index)
    if(index GREATER_EQUAL 0)
      list(GET MW3_SHOTS_RECORDS ${index} count)
      set(${out_count} ${count} PARENT_SCOPE)
    endif()
  endif()
endfunction()

# The traces are long, and naming the first difference takes a walk through both.
function(mw3_shots_compare label_a records_a label_b records_b out_error)
  set(err "")
  if(NOT "${records_a}" STREQUAL "${records_b}")
    mw3_pair_compare_traces("${label_a}" "" "${records_a}" "${label_b}" "" "${records_b}" err)
  endif()
  set(${out_error} "${err}" PARENT_SCOPE)
endfunction()

# Runs a scenario as `<role>:<admission>` children, each compared with the first.
function(mw3_shots_run scenario children run_root inv_counter_var
    out_error out_gameplay out_reference_work out_candidate_work)
  set(${out_error} "" PARENT_SCOPE)
  set(idx "${${inv_counter_var}}")
  set(first_gameplay "")
  foreach(child IN LISTS children)
    string(REPLACE ":" ";" child "${child}")
    list(GET child 0 role)
    list(GET child 1 admission)
    math(EXPR idx "${idx} + 1")
    mw3_pair_run_child(
      ${idx} "shots_${scenario}_${admission}_v1" "mw3_pair_${role}" "${role}"
      "${run_root}/inv_${idx}" err nonce raw header base records
    )
    if("${err}" STREQUAL "")
      mw3_sched_split_work("${records}" gameplay work)
      set(${role}_work "${work}")
      if("${first_gameplay}" STREQUAL "")
        set(first_gameplay "${gameplay}")
      endif()
      mw3_shots_compare("first" "${first_gameplay}" "${role}_${admission}" "${gameplay}" err)
    endif()
    if(NOT "${err}" STREQUAL "")
      set(${out_error} "${scenario} child ${idx} (${role}, ${admission}): ${err}" PARENT_SCOPE)
      return()
    endif()
  endforeach()
  set(${inv_counter_var} "${idx}" PARENT_SCOPE)
  set(${out_gameplay} "${first_gameplay}" PARENT_SCOPE)
  set(${out_reference_work} "${reference_work}" PARENT_SCOPE)
  set(${out_candidate_work} "${candidate_work}" PARENT_SCOPE)
endfunction()

# The hits as "kind:sample:what:x", all in hex. `what` is the weapon for a crater,
# the node for damage, and for an effect (weapon + 1) * 16 + 1, or + 2 for a splash, + 6 for a muzzle.
function(mw3_shots_hits gameplay out_hits)
  set(hits "")
  foreach(record IN LISTS gameplay)
    if(record MATCHES " event (damage|effect|crater) ([a-z]+)_[a-z0-9]+ 0*([0-9a-f]+)$")
      if("${CMAKE_MATCH_2}" STREQUAL "sample")
        set(hit "${CMAKE_MATCH_1}:${CMAKE_MATCH_3}")
      elseif("${CMAKE_MATCH_2}" STREQUAL "what")
        string(APPEND hit ":${CMAKE_MATCH_3}")
      endif()
    elseif(record MATCHES " event (damage|effect|crater) at_x_f32 ([0-9a-f]+)$")
      list(APPEND hits "${hit}:${CMAKE_MATCH_2}")
    endif()
  endforeach()
  set(${out_hits} "${hits}" PARENT_SCOPE)
endfunction()

# rand() number `count` from seed 1.
function(mw3_shots_rand count out_hex)
  set(state 1)
  foreach(i RANGE 1 ${count})
    math(EXPR state "(${state} * 214013 + 2531011) & 0xffffffff")
  endforeach()
  math(EXPR value "(${state} >> 16) & 0x7fff")
  mw3_sched_hex(${value} hex)
  set(${out_hex} "${hex}" PARENT_SCOPE)
endfunction()

# Everything is fired in sample 1 by the mechs' list, so it flies in sample 1 too.
# Each check sets out_error when the trace is not what these rules give.
function(mw3_shots_check scenario gameplay out_error)
  set(${out_error} "" PARENT_SCOPE)
  mw3_shots_hits("${gameplay}" hits)
  set(expected_hits "")
  if("${scenario}" STREQUAL "straight")
    # A PPC shot flies 30 m a sample: the wall at 200 is in its 7th. With the
    # shooter backing away at 20 m/s it is 29.3 m, and the wall at 260 in its 9th.
    # MGUN flies 8.3 m: 95 m is in its 12th. An AC10 shell flies 13.3 m: 260 m,
    # where the wall has moved from 150 meanwhile, is in its 20th.
    set(expected_hits
      effect:1:26:0+ effect:1:66:0+ effect:1:26:0+
      effect:7:21:43480000 effect:9:21:43820000 effect:c:61:42be0000 effect:14:51:43820000)
  elseif("${scenario}" STREQUAL "water")
    # Falling 3 m for each 5 flown, an AC10 shell drops 8 m a sample. From 60 m
    # up it meets the water in its 8th, and in the next the ground 2 m below,
    # since a sample takes one recorded hit; ground 62 m below is in its 16th.
    # An LRM has flown n(n+1)/30 m after n samples: the 100 m are in its 55th.
    set(expected_hits
      effect:8:52:[0-9a-f]+ effect:8:52:[0-9a-f]+ effect:9:51:[0-9a-f]+ effect:10:51:[0-9a-f]+
      effect:37:72:[0-9a-f]+ effect:37:72:[0-9a-f]+ crater:38:6:[0-9a-f]+)
  elseif("${scenario}" STREQUAL "same_sample")
    # In sample 9 the PPC, first in weapon order, hits plate 2 at 265, which puts
    # plate 3 at 118, between the shells' 106.7 and 120. The newer shell hits it,
    # which moves it off before the older shell's turn, and plate 2 to 290 in the
    # way of the second PPC shot, whose 10th sample ends at 300.
    set(expected_hits
      effect:1:26:0+ effect:1:26:0+
      damage:9:2:43848000 effect:9:21:43848000 damage:9:3:42ec0000 effect:9:51:42ec0000
      damage:a:2:43910000 effect:a:21:43910000)
    # Until then the two PPCs' muzzle flashes drew a number each, and an SRM three
    # in each of 8 samples. The PPC's effect picks a sound between the plates' draws.
    mw3_shots_rand(27 first_draw)
    mw3_shots_rand(29 second_draw)
    mw3_sched_summarize("${gameplay}" "random" draws)
    if(NOT "${draws}" MATCHES "^1:handler=${first_draw};1:handler=${second_draw};")
      set(${out_error} "random draws: got '${draws}'" PARENT_SCOPE)
      return()
    endif()
  elseif("${scenario}" STREQUAL "pellets")
    # The shell bursts in sample 3, at its 30 m. Its pellets come before it in
    # weapon order: they do not fly in that sample, yet are one sample old.
    set(newborn "${gameplay}")
    list(FILTER newborn INCLUDE REGEX "^MW3_PAIR_RECORD 1 state shot_[0-9]+ (age|travelled)_f32 ")
    # Not the shell, the SRM and the second shell, which took the first three slots.
    list(FILTER newborn EXCLUDE REGEX "shot_[123] ")
    list(TRANSFORM newborn REPLACE "^.* " "")
    set(expected "")
    foreach(pellet RANGE 1 3)
      list(APPEND expected 00000000 3d088889)
    endforeach()
    list(FILTER hits INCLUDE REGEX "^effect:3:41:")
    list(LENGTH hits burst_count)
    if(NOT burst_count EQUAL 1 OR NOT "${newborn}" STREQUAL "${expected}")
      set(${out_error} "pellets at birth: got '${newborn}'" PARENT_SCOPE)
    endif()
    return()
  elseif("${scenario}" STREQUAL "shot_down")
    # Shots 1 and 2 reach the wall at 100 in sample 55, where the system shoots
    # shot 1: it is still on the radar in 56, though it has ended. So is the SRM,
    # shot 3, in 67.
    mw3_sched_summarize("${gameplay}" "radar" targets)
    set(expected
      "1:ams=00000004;4:ams=00000001;5:ams=00000001;7:ams=00000003;8:ams=00000000")
    if(NOT "${targets}" STREQUAL "${expected}")
      set(${out_error} "radar targets: got '${targets}'" PARENT_SCOPE)
    endif()
    return()
  else()
    return()
  endif()
  if(NOT "${hits}" MATCHES "^${expected_hits}$")
    set(${out_error} "hits: got '${hits}', expected '${expected_hits}'" PARENT_SCOPE)
  endif()
endfunction()

# One count of a work trace, as a decimal number.
function(mw3_shots_work_count work object field out_count)
  set(${out_count} -1 PARENT_SCOPE)
  foreach(record IN LISTS work)
    if(record MATCHES " work ${object} ${field}_u32 ([0-9a-f]+)$")
      math(EXPR count "0x${CMAKE_MATCH_1}")
      set(${out_count} ${count} PARENT_SCOPE)
    endif()
  endforeach()
endfunction()

# Sleeping through any span costs the same; `kind` is idle or straight.
function(mw3_shots_check_span_work work kind span out_error)
  set(${out_error} "" PARENT_SCOPE)
  if("${kind}" STREQUAL "idle")
    set(expected "queries_count=0;weapons_visits=0;weapons_updates=0;weapons_steps=0")
    list(APPEND expected queue_inserts=1)  # the observation at the end
  else()
    # The last skipped sample is flown in full, after one jump. The queue holds
    # the shooting, the shot's end of range and the observation.
    set(expected "queries_count=0;weapons_visits=0;weapons_updates=0;weapons_steps=1")
    list(APPEND expected queue_inserts=3)
  endif()
  set(actual "")
  foreach(item IN LISTS expected)
    string(REGEX MATCH "^([a-z]+)_([a-z]+)" name "${item}")
    mw3_shots_work_count("${work}" "${CMAKE_MATCH_1}" "${CMAKE_MATCH_2}" count)
    list(APPEND actual "${name}=${count}")
  endforeach()
  mw3_shots_work_count("${work}" weapons rounds rounds)
  if(NOT "${actual}" STREQUAL "${expected}")
    set(${out_error} "work over ${span} samples: got '${actual}'" PARENT_SCOPE)
  elseif(rounds LESS 0 OR rounds GREATER MW3_SHOTS_LARGEST_WORK)
    set(${out_error} "work over ${span} samples: ${rounds} jump rounds" PARENT_SCOPE)
  endif()
endfunction()

# A missile's flight is worked out once per sample and looked up in the world only
# when something could happen.
# `is_shootable` for LRM_BG, which other shots can hit in any sample.
function(mw3_shots_check_missile_work reference_work candidate_work is_shootable out_error)
  set(${out_error} "" PARENT_SCOPE)
  mw3_shots_work_count("${reference_work}" queries count original_queries)
  mw3_shots_work_count("${candidate_work}" queries count queries)
  mw3_shots_work_count("${candidate_work}" weapons steps steps)
  mw3_shots_work_count("${candidate_work}" weapons updates updates)
  # The original looks in every sample but the last, which ends at the range.
  math(EXPR flight "${original_queries} + 1")
  math(EXPR worked_out "${steps} + ${updates}")
  set(most_updates 20)
  if(is_shootable)
    set(most_updates ${flight})
  endif()
  if(NOT worked_out EQUAL flight OR updates GREATER most_updates
      OR queries GREATER most_updates)
    set(${out_error}
      "missile work: ${steps} steps, ${updates} updates, ${queries} queries over ${flight} samples"
      PARENT_SCOPE)
  endif()
endfunction()

# Swaps the first records matching the two patterns.
function(mw3_shots_swap gameplay pattern_a pattern_b out_gameplay)
  mw3_pair_find_record_index("${gameplay}" "${pattern_a}" index_a)
  mw3_pair_find_record_index("${gameplay}" "${pattern_b}" index_b)
  if(index_a LESS 0 OR index_b LESS 0)
    mw3_pair_fail("Shots control setup failed: no '${pattern_a}' or no '${pattern_b}'")
  endif()
  list(GET gameplay ${index_a} record_a)
  list(GET gameplay ${index_b} record_b)
  mw3_pair_replace_at("${gameplay}" ${index_a} "${record_b}" swapped)
  mw3_pair_replace_at("${swapped}" ${index_b} "${record_a}" swapped)
  set(${out_gameplay} "${swapped}" PARENT_SCOPE)
endfunction()

# Runs at file scope in physics_pair.cmake, after mw3_sched_run_all, whose count of
# refused controls it continues.
macro(mw3_shots_run_all)
  # 1. Every scenario, with its samples admitted at once, one by one and unevenly.
  set(shots_children
    reference:one candidate:one candidate:split candidate:uneven reference:split)
  foreach(shots_scenario IN LISTS MW3_SHOTS_SCENARIOS)
    mw3_shots_run("${shots_scenario}" "${shots_children}" "${run_root}" inv_counter
      err shots_gameplay_${shots_scenario} shots_reference_work shots_candidate_work)
    if("${err}" STREQUAL "")
      mw3_shots_check("${shots_scenario}" "${shots_gameplay_${shots_scenario}}" err)
    endif()
    if(NOT "${err}" STREQUAL "")
      mw3_pair_fail("shots ${shots_scenario}: ${err}")
    endif()
  endforeach()

  # 2. Work.
  foreach(shots_kind IN ITEMS idle straight)
    foreach(shots_span IN LISTS MW3_SHOTS_SPANS)
      mw3_shots_run("work_${shots_kind}_${shots_span}" "reference:one;candidate:one"
        "${run_root}" inv_counter err shots_gameplay shots_reference_work shots_candidate_work)
      if("${err}" STREQUAL "")
        mw3_shots_check_span_work("${shots_candidate_work}" ${shots_kind} ${shots_span} err)
      endif()
      if(NOT "${err}" STREQUAL "")
        mw3_pair_fail("shots ${shots_kind} work: ${err}")
      endif()
    endforeach()
  endforeach()
  mw3_shots_check_span_work("${shots_reference_work}" straight 3000 err)
  mw3_sched_expect_reject("shots_sweep_every_sample" "^work over 3000 samples:" "${err}")
  foreach(shots_missile IN ITEMS big_lrm lrm narc srm streak tag_missile)
    mw3_shots_run("work_${shots_missile}" "reference:one;candidate:one"
      "${run_root}" inv_counter err shots_gameplay shots_reference_work shots_candidate_work)
    if("${err}" STREQUAL "")
      set(shots_is_shootable FALSE)
      if("${shots_missile}" STREQUAL "big_lrm")
        set(shots_is_shootable TRUE)
      endif()
      mw3_shots_check_missile_work("${shots_reference_work}" "${shots_candidate_work}"
        ${shots_is_shootable} err)
    endif()
    if(NOT "${err}" STREQUAL "")
      mw3_pair_fail("shots ${shots_missile} work: ${err}")
    endif()
  endforeach()
  mw3_shots_check_missile_work("${shots_reference_work}" "${shots_reference_work}" FALSE err)
  mw3_sched_expect_reject("shots_look_every_sample" "^missile work:" "${err}")

  # 3. Controls: both children wrong in the same way still fail.
  # The AC10 shell hits before the PPC.
  mw3_shots_swap("${shots_gameplay_same_sample}"
    " event damage what_u32 00000002$" " event damage what_u32 00000003$" shots_bad)
  mw3_shots_check(same_sample "${shots_bad}" err)
  mw3_sched_expect_reject("shots_swapped_weapons" "^hits:" "${err}")

  # A handler draws before the drifting missile has drawn its three.
  mw3_shots_rand(24 shots_early_draw)
  set(shots_bad "${shots_gameplay_same_sample}")
  mw3_pair_find_record_index("${shots_bad}" " random handler " shots_index)
  mw3_pair_replace_at("${shots_bad}" ${shots_index}
    "MW3_PAIR_RECORD 1 random handler draw_i32 ${shots_early_draw}" shots_bad)
  mw3_shots_check(same_sample "${shots_bad}" err)
  mw3_sched_expect_reject("shots_draw_before_missiles" "^random draws:" "${err}")

  # The missile has drawn for the PPC's sample too, before the PPC's turn in it.
  mw3_shots_rand(30 shots_late_draw)
  mw3_pair_replace_at("${shots_bad}" ${shots_index}
    "MW3_PAIR_RECORD 1 random handler draw_i32 ${shots_late_draw}" shots_bad)
  mw3_shots_check(same_sample "${shots_bad}" err)
  mw3_sched_expect_reject("shots_missiles_past_their_turn" "^random draws:" "${err}")

  # The shell goes through the water without a splash.
  set(shots_bad "${shots_gameplay_water}")
  list(TRANSFORM shots_bad REPLACE " effect what_u32 00000052$" " effect what_u32 00000051")
  mw3_shots_check(water "${shots_bad}" err)
  mw3_sched_expect_reject("shots_missed_water" "^hits:" "${err}")

  # A wall hit one sample late.
  set(shots_bad "${shots_gameplay_straight}")
  list(TRANSFORM shots_bad REPLACE " effect sample_u32 00000007$" " effect sample_u32 00000008")
  mw3_shots_check(straight "${shots_bad}" err)
  mw3_sched_expect_reject("shots_late_hit" "^hits:" "${err}")

  # Pellets that have not aged in the sample of their birth.
  set(shots_bad "${shots_gameplay_pellets}")
  list(TRANSFORM shots_bad REPLACE " age_f32 3d088889$" " age_f32 00000000")
  mw3_shots_check(pellets "${shots_bad}" err)
  mw3_sched_expect_reject("shots_pellet_not_aged" "^pellets at birth:" "${err}")

  # A radar that forgets a missile the moment it ends.
  set(shots_bad "${shots_gameplay_shot_down}")
  list(TRANSFORM shots_bad REPLACE "^(MW3_PAIR_RECORD 5 radar ams target_u32) .*$" "\\1 00000003")
  mw3_shots_check(shot_down "${shots_bad}" err)
  mw3_sched_expect_reject("shots_skipped_radar_entry" "^radar targets:" "${err}")

  # One bit of one missile's place, in one child only.
  mw3_pair_find_record_index("${shots_gameplay_drift}" " shot_1 position_y_f32 " shots_index)
  list(GET shots_gameplay_drift ${shots_index} shots_record)
  mw3_pair_flip_lsb("${shots_record}" shots_record)
  mw3_pair_replace_at("${shots_gameplay_drift}" ${shots_index} "${shots_record}" shots_bad)
  mw3_shots_compare("a" "${shots_gameplay_drift}" "b" "${shots_bad}" err)
  mw3_sched_expect_reject("shots_one_bit" "^divergence at record ${shots_index}:" "${err}")
endmacro()
