# The scheduler scenarios of mw3physics_pair (#1155), included by physics_pair.cmake
# for its child runner, trace parser and comparer.
#
# The expected values here were worked out by hand from the action lists' rules
# (src/gamez/zclass/list.cpp) and from rand()'s formula, not copied from a run.

set(MW3_SCHED_ORDER_SCENARIOS
  scheduler_order_one_frame_v1 scheduler_order_split_v1 scheduler_order_irregular_v1)
set(MW3_SCHED_SPANS 30 300 3000)
set(MW3_SCHED_DORMANT_OBJECTS 1000)
set(MW3_SCHED_ADVANCES 3)

# How many records each scenario writes; -1 for a scenario that is not one of these.
function(mw3_sched_expected_record_count scenario out_count)
  if("${scenario}" IN_LIST MW3_SCHED_ORDER_SCENARIOS)
    set(${out_count} 32 PARENT_SCOPE)
  elseif("${scenario}" MATCHES "^scheduler_(idle|terminal)_(30|300|3000)_v1$")
    set(${out_count} 10 PARENT_SCOPE)
  else()
    set(${out_count} -1 PARENT_SCOPE)
  endif()
endfunction()

# Work records say what a role did to get its results, so the roles differ there.
function(mw3_sched_split_work records out_gameplay out_work)
  set(gameplay "${records}")
  list(FILTER gameplay EXCLUDE REGEX "^MW3_PAIR_RECORD [0-9]+ work ")
  set(work "${records}")
  list(FILTER work INCLUDE REGEX "^MW3_PAIR_RECORD [0-9]+ work ")
  set(${out_gameplay} "${gameplay}" PARENT_SCOPE)
  set(${out_work} "${work}" PARENT_SCOPE)
endfunction()

# The records of one phase as "observation:object=bits", in order.
function(mw3_sched_summarize records phase out_summary)
  set(summary "")
  foreach(record IN LISTS records)
    if(record MATCHES "^MW3_PAIR_RECORD ([0-9]+) ${phase} ([a-z0-9_]+) [a-z0-9_]+ ([0-9a-f]+)$")
      list(APPEND summary "${CMAKE_MATCH_1}:${CMAKE_MATCH_2}=${CMAKE_MATCH_3}")
    endif()
  endforeach()
  set(${out_summary} "${summary}" PARENT_SCOPE)
endfunction()

# What the live lists must do. On sample 2, A takes B off before its turn, puts D
# behind itself, G in front (already passed), C on list 0 (already run) and E on
# list 4 (still to come). On sample 3 the lists hold what that left.
function(mw3_sched_check_order gameplay out_error)
  set(${out_error} "" PARENT_SCOPE)
  set(expected_events
    0:a=00000000 0:d_enter=00000001 0:nested=00000002 0:d_exit=00000003 0:barrier=00000004
    0:e=00000005 0:barrier=00000006 0:observer=00000007 0:sample=00000002
    1:c=00000000 1:barrier=00000001 1:g=00000002 1:a=00000003 1:d_enter=00000004
    1:nested=00000005 1:d_exit=00000006 1:barrier=00000007 1:observer=00000008
    1:sample=00000003)
  # rand() from seed 1: 41, 18467, 6334, 26500, 19169, 15724.
  set(expected_draws
    0:a=00000029 0:nested=00004823 0:observer=000018be
    1:a=00006784 1:nested=00004ae1 1:observer=00003d6c)
  set(expected_final
    1:list_0=00000001 1:list_1=00000000 1:list_2=00000003 1:list_3=00000000
    1:list_4=00000000 1:list_5=00000000 1:rng=3d6c1037)

  mw3_sched_summarize("${gameplay}" "event" events)
  mw3_sched_summarize("${gameplay}" "rng" draws)
  mw3_sched_summarize("${gameplay}" "final" final)

  # Named apart from the order, since a lost frame update is its own mistake.
  set(barriers "${events}")
  list(FILTER barriers INCLUDE REGEX ":barrier=")
  list(LENGTH barriers barrier_count)
  if(NOT barrier_count EQUAL 4)
    set(${out_error} "frame updates after a list: got ${barrier_count}, expected 4" PARENT_SCOPE)
  elseif(NOT "${events}" STREQUAL "${expected_events}")
    set(${out_error} "event order: got '${events}', expected '${expected_events}'" PARENT_SCOPE)
  elseif(NOT "${draws}" STREQUAL "${expected_draws}")
    set(${out_error} "random draws: got '${draws}', expected '${expected_draws}'" PARENT_SCOPE)
  elseif(NOT "${final}" STREQUAL "${expected_final}")
    set(${out_error} "end state: got '${final}', expected '${expected_final}'" PARENT_SCOPE)
  endif()
endfunction()

# A 32-bit value as the trace writes it.
function(mw3_sched_hex value out_hex)
  math(EXPR hex "${value}" OUTPUT_FORMAT HEXADECIMAL)
  string(SUBSTRING "${hex}" 2 -1 digits)
  string(LENGTH "${digits}" digit_count)
  math(EXPR zero_count "8 - ${digit_count}")
  string(REPEAT "0" ${zero_count} zeros)
  set(${out_hex} "${zeros}${digits}" PARENT_SCOPE)
endfunction()

# The one result of a sparse run: nothing, or a single commit on the last sample.
function(mw3_sched_check_endpoint gameplay kind span out_error)
  set(${out_error} "" PARENT_SCOPE)
  if("${kind}" STREQUAL "terminal")
    mw3_sched_hex(${span} last_sample)
    set(expected 0:terminal=00000001 "0:terminal=${last_sample}" 0:rng=0029e2c0)
  else()
    set(expected 0:terminal=00000000 0:terminal=00000000 0:rng=00000001)
  endif()
  mw3_sched_summarize("${gameplay}" "final" final)
  if(NOT "${final}" STREQUAL "${expected}")
    set(${out_error} "endpoint: got '${final}', expected '${expected}'" PARENT_SCOPE)
  endif()
endfunction()

# The candidate's work may depend on what was asked for, never on the span. The
# reference's grows with the span, which shows the counters do count.
function(mw3_sched_check_work work role kind span out_error)
  set(${out_error} "" PARENT_SCOPE)
  if("${role}" STREQUAL "candidate")
    set(idle_visits 0)
    set(advances ${MW3_SCHED_ADVANCES})
    if("${kind}" STREQUAL "terminal")
      set(requests 1)
    else()
      set(requests 0)
    endif()
    set(frame_updates ${requests})
  else()
    math(EXPR idle_visits "${span} * (${MW3_SCHED_DORMANT_OBJECTS} + 1)")
    if("${kind}" STREQUAL "terminal")
      math(EXPR idle_visits "${idle_visits} - 1")
    endif()
    math(EXPR frame_updates "${span} * 2")
    set(advances 0)
    set(requests 0)
  endif()
  # Visits, queue inserts, queue erases and retries, after the objects' own counts.
  set(expected "")
  foreach(count IN ITEMS ${idle_visits} ${frame_updates})
    mw3_sched_hex(${count} hex)
    list(APPEND expected "0:objects=${hex}")
  endforeach()
  foreach(count IN ITEMS ${advances} ${requests} ${requests} ${requests} 0)
    mw3_sched_hex(${count} hex)
    list(APPEND expected "0:scheduler=${hex}")
  endforeach()
  mw3_sched_summarize("${work}" "work" actual)
  if(NOT "${actual}" STREQUAL "${expected}")
    set(${out_error} "${role} work over ${span} samples: got '${actual}', expected '${expected}'"
      PARENT_SCOPE)
  endif()
endfunction()

# Runs both roles, in both orders, and compares every gameplay trace to the first.
function(mw3_sched_run_pair scenario run_root inv_counter_var
    out_error out_header out_gameplay out_reference_work out_candidate_work)
  set(${out_error} "" PARENT_SCOPE)
  set(idx "${${inv_counter_var}}")
  set(first TRUE)
  foreach(role IN ITEMS reference candidate candidate reference)
    math(EXPR idx "${idx} + 1")
    mw3_pair_run_child(
      ${idx} "${scenario}" "mw3_pair_${role}" "${role}" "${run_root}/inv_${idx}"
      err nonce raw header base records
    )
    if("${err}" STREQUAL "")
      mw3_sched_split_work("${records}" gameplay work)
      if(first)
        set(first FALSE)
        set(first_header "${header}")
        set(first_gameplay "${gameplay}")
      else()
        mw3_pair_compare_traces(
          "first_reference" "${first_header}" "${first_gameplay}"
          "${role}_${idx}" "${header}" "${gameplay}" err
        )
      endif()
      if("${err}" STREQUAL "" AND DEFINED ${role}_work AND NOT "${${role}_work}" STREQUAL "${work}")
        set(err "work differs between two ${role} runs: '${${role}_work}' and '${work}'")
      endif()
      set(${role}_work "${work}")
    endif()
    if(NOT "${err}" STREQUAL "")
      set(${out_error} "${scenario} child ${idx} (${role}) failed: ${err}" PARENT_SCOPE)
      return()
    endif()
  endforeach()
  set(${inv_counter_var} "${idx}" PARENT_SCOPE)
  set(${out_header} "${base}" PARENT_SCOPE)
  set(${out_gameplay} "${first_gameplay}" PARENT_SCOPE)
  set(${out_reference_work} "${reference_work}" PARENT_SCOPE)
  set(${out_candidate_work} "${candidate_work}" PARENT_SCOPE)
endfunction()

# A check that must refuse this input, and for this reason.
function(mw3_sched_expect_reject label expected_regex error)
  if("${error}" STREQUAL "" OR NOT "${error}" MATCHES "${expected_regex}")
    mw3_pair_fail("Scheduler control '${label}' failed: got '${error}', expected /${expected_regex}/")
  endif()
  math(EXPR rejected "${sched_controls} + 1")
  set(sched_controls ${rejected} PARENT_SCOPE)
endfunction()

# The record matching `pattern`, which a control is about to change.
macro(mw3_sched_find pattern out_idx)
  mw3_pair_find_record_index("${sched_gameplay}" "^MW3_PAIR_RECORD ${pattern}" ${out_idx})
  if(${out_idx} LESS 0)
    mw3_pair_fail("Scheduler control setup failed: no record '${pattern}'")
  endif()
endmacro()

# Runs at file scope in physics_pair.cmake, whose counters and scratch folder it uses.
macro(mw3_sched_run_all)
  set(sched_controls 0)

  # 1. Live order, the same three samples admitted by one frame, three and four.
  foreach(sched_scenario IN LISTS MW3_SCHED_ORDER_SCENARIOS)
    mw3_sched_run_pair("${sched_scenario}" "${run_root}" inv_counter
      err sched_header sched_gameplay sched_reference_work sched_candidate_work)
    if("${err}" STREQUAL "")
      mw3_sched_check_order("${sched_gameplay}" err)
    endif()
    if("${err}" STREQUAL "" AND DEFINED sched_first_gameplay)
      mw3_pair_compare_traces(
        "one_frame" "${sched_header}" "${sched_first_gameplay}"
        "${sched_scenario}" "${sched_header}" "${sched_gameplay}" err)
    endif()
    if(NOT "${err}" STREQUAL "")
      mw3_pair_fail("${sched_scenario}: ${err}")
    endif()
    if(NOT DEFINED sched_first_gameplay)
      set(sched_first_gameplay "${sched_gameplay}")
    endif()
  endforeach()

  # 2. Controls: both children wrong in the same way still fail, for the named reason.
  mw3_sched_find("0 event a order_u32 " sched_idx_a)
  mw3_sched_find("0 event d_enter order_u32 " sched_idx_d)
  list(GET sched_gameplay ${sched_idx_a} sched_record_a)
  list(GET sched_gameplay ${sched_idx_d} sched_record_d)
  mw3_pair_replace_at("${sched_gameplay}" ${sched_idx_a} "${sched_record_d}" sched_bad)
  mw3_pair_replace_at("${sched_bad}" ${sched_idx_d} "${sched_record_a}" sched_bad)
  mw3_sched_check_order("${sched_bad}" err)
  mw3_sched_expect_reject("reversed_tie" "^event order:" "${err}")

  mw3_sched_find("0 event barrier order_u32 00000006" sched_idx_barrier)
  set(sched_bad "${sched_gameplay}")
  list(REMOVE_AT sched_bad ${sched_idx_barrier})
  mw3_sched_check_order("${sched_bad}" err)
  mw3_sched_expect_reject("skipped_barrier" "^frame updates after a list: got 3" "${err}")

  mw3_sched_find("0 rng nested draw_i32 " sched_idx_draw)
  list(GET sched_gameplay ${sched_idx_draw} sched_record_draw)
  set(sched_bad "${sched_gameplay}")
  list(INSERT sched_bad ${sched_idx_draw} "${sched_record_draw}")
  mw3_sched_check_order("${sched_bad}" err)
  mw3_sched_expect_reject("duplicate_draw" "^random draws:" "${err}")

  mw3_sched_find("1 final list_2 count_u32 " sched_idx_list)
  list(GET sched_gameplay ${sched_idx_list} sched_record_list)
  mw3_pair_flip_lsb("${sched_record_list}" sched_record_list)
  mw3_pair_replace_at("${sched_gameplay}" ${sched_idx_list} "${sched_record_list}" sched_bad)
  mw3_sched_check_order("${sched_bad}" err)
  mw3_sched_expect_reject("wrong_end_state" "^end state:" "${err}")

  # 3. Sparse work over spans 100 times apart.
  foreach(sched_kind IN ITEMS idle terminal)
    foreach(sched_span IN LISTS MW3_SCHED_SPANS)
      set(sched_scenario "scheduler_${sched_kind}_${sched_span}_v1")
      mw3_sched_run_pair("${sched_scenario}" "${run_root}" inv_counter
        err sched_header sched_gameplay sched_reference_work sched_candidate_work)
      if("${err}" STREQUAL "")
        mw3_sched_check_endpoint("${sched_gameplay}" "${sched_kind}" ${sched_span} err)
      endif()
      if("${err}" STREQUAL "")
        mw3_sched_check_work(
          "${sched_reference_work}" reference "${sched_kind}" ${sched_span} err)
      endif()
      if("${err}" STREQUAL "")
        mw3_sched_check_work(
          "${sched_candidate_work}" candidate "${sched_kind}" ${sched_span} err)
      endif()
      if(NOT "${err}" STREQUAL "")
        mw3_pair_fail("${sched_scenario}: ${err}")
      endif()
    endforeach()
  endforeach()

  # 4. Controls on the last run, one event at sample 3000.
  mw3_sched_check_work("${sched_reference_work}" candidate terminal 3000 err)
  mw3_sched_expect_reject("sweep_every_sample" "^candidate work over 3000 samples:" "${err}")

  set(sched_bad "${sched_candidate_work}")
  list(TRANSFORM sched_bad REPLACE "visits_u32 00000001$" "visits_u32 00000bb8")
  mw3_sched_check_work("${sched_bad}" candidate terminal 3000 err)
  mw3_sched_expect_reject("periodic_empty_visits" "^candidate work over 3000 samples:" "${err}")

  set(sched_bad "${sched_gameplay}")
  list(TRANSFORM sched_bad REPLACE "commits_u32 00000001$" "commits_u32 00000000")
  mw3_sched_check_endpoint("${sched_bad}" terminal 3000 err)
  mw3_sched_expect_reject("missing_endpoint" "^endpoint:" "${err}")
endmacro()
