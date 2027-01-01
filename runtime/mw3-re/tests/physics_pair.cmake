cmake_minimum_required(VERSION 3.20)

set(MW3_PAIR_SCHEMA "mw3_physics_pair_v1")
set(MW3_PAIR_SEED "1")
set(MW3_PAIR_CHILD_TIMEOUT 20)
set(MW3_PAIR_MAX_LINE_LEN 256)

include("${CMAKE_CURRENT_LIST_DIR}/physics_scheduler_checks.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/physics_shots_checks.cmake")

# Safely remove only a freshly-created per-run scratch directory.
function(mw3_pair_cleanup run_root scratch_base)
  if("${run_root}" STREQUAL "" OR "${scratch_base}" STREQUAL "")
    return()
  endif()
  string(FIND "${run_root}" ".." dotdot_pos)
  if(NOT dotdot_pos EQUAL -1)
    return()
  endif()
  set(expected_prefix "${scratch_base}/run_")
  string(LENGTH "${expected_prefix}" prefix_len)
  string(LENGTH "${run_root}" root_len)
  if(root_len GREATER prefix_len)
    string(SUBSTRING "${run_root}" 0 ${prefix_len} actual_prefix)
    if("${actual_prefix}" STREQUAL "${expected_prefix}" AND EXISTS "${run_root}")
      file(REMOVE_RECURSE "${run_root}")
    endif()
  endif()
endfunction()

# Expected total record count for each schema scenario.
function(mw3_pair_expected_record_count scenario_name out_count)
  if("${scenario_name}" STREQUAL "fixed_step_clock_v1")
    set(${out_count} 22 PARENT_SCOPE)
  elseif("${scenario_name}" STREQUAL "projectile_plate_3x30_v1")
    set(${out_count} 168 PARENT_SCOPE)
  elseif("${scenario_name}" STREQUAL "projectile_plate_0_01_v1")
    set(${out_count} 165 PARENT_SCOPE)
  elseif("${scenario_name}" STREQUAL "work_empty_30_v1"
      OR "${scenario_name}" STREQUAL "work_empty_300_v1"
      OR "${scenario_name}" STREQUAL "work_empty_3000_v1")
    set(${out_count} 6 PARENT_SCOPE)
  elseif("${scenario_name}" STREQUAL "work_shot_30_v1"
      OR "${scenario_name}" STREQUAL "work_shot_300_v1"
      OR "${scenario_name}" STREQUAL "work_shot_3000_v1")
    set(${out_count} 19 PARENT_SCOPE)
  else()
    mw3_sched_expected_record_count("${scenario_name}" count)
    if(count LESS 0)
      mw3_shots_expected_record_count("${scenario_name}" count)
    endif()
    set(${out_count} ${count} PARENT_SCOPE)
  endif()
endfunction()

# Parse and validate one child stdout trace. Returns error string or empty on success.
function(mw3_pair_parse_and_validate
    raw_stdout
    expected_scenario
    expected_role
    expected_case
    expected_nonce
    expected_seed
    expected_bin_sha
    expected_src_sha
    out_error
    out_header_sig
    out_base_header_sig
    out_records)
  set(${out_error} "" PARENT_SCOPE)
  set(${out_header_sig} "" PARENT_SCOPE)
  set(${out_base_header_sig} "" PARENT_SCOPE)
  set(${out_records} "" PARENT_SCOPE)

  if("${raw_stdout}" STREQUAL "")
    set(${out_error} "empty stdout" PARENT_SCOPE)
    return()
  endif()

  string(FIND "${raw_stdout}" ";" semi_pos)
  if(NOT semi_pos EQUAL -1)
    set(${out_error} "forbidden list delimiter ';' in stdout" PARENT_SCOPE)
    return()
  endif()

  string(REPLACE "\r\n" "\n" normalized "${raw_stdout}")
  string(FIND "${normalized}" "\r" cr_pos)
  if(NOT cr_pos EQUAL -1)
    set(${out_error} "stray carriage return in stdout" PARENT_SCOPE)
    return()
  endif()

  string(LENGTH "${normalized}" norm_len)
  math(EXPR last_idx "${norm_len} - 1")
  string(SUBSTRING "${normalized}" ${last_idx} 1 last_char)
  if(NOT "${last_char}" STREQUAL "\n")
    set(${out_error} "stdout missing trailing newline" PARENT_SCOPE)
    return()
  endif()

  string(SUBSTRING "${normalized}" 0 ${last_idx} trimmed)
  string(REPLACE "\n" ";" lines "${trimmed}")

  set(state "HEADER")
  # Match the writer's fixed header order, including the two per-child fields.
  set(header_keys schema scenario role nonce seed binary_sha256 source_sha)
  set(header_values "${MW3_PAIR_SCHEMA}" "${expected_scenario}" "${expected_role}"
      "${expected_nonce}" "${expected_seed}" "${expected_bin_sha}" "${expected_src_sha}")
  set(header_count 0)

  set(records "")
  set(record_count 0)
  set(last_sample -1)
  set(line_no 0)

  foreach(line IN LISTS lines)
    math(EXPR line_no "${line_no} + 1")

    string(LENGTH "${line}" line_len)
    if(line_len EQUAL 0)
      set(${out_error} "line ${line_no}: unexpected empty line" PARENT_SCOPE)
      return()
    endif()
    if(line_len GREATER ${MW3_PAIR_MAX_LINE_LEN})
      set(${out_error} "line ${line_no}: line exceeds ${MW3_PAIR_MAX_LINE_LEN} chars" PARENT_SCOPE)
      return()
    endif()
    if(NOT line MATCHES "^[ -~]+$")
      set(${out_error} "line ${line_no}: non-ASCII characters in output" PARENT_SCOPE)
      return()
    endif()

    if("${state}" STREQUAL "HEADER")
      list(GET header_keys ${header_count} key)
      list(GET header_values ${header_count} value)
      if(NOT "${line}" STREQUAL "MW3_PAIR_HEADER ${key} ${value}")
        set(${out_error} "${key} mismatch: line ${line_no} got '${line}', expected '${value}'" PARENT_SCOPE)
        return()
      endif()
      math(EXPR header_count "${header_count} + 1")
      if(header_count EQUAL 7)
        set(state "RECORDS")
      endif()

    elseif("${state}" STREQUAL "RECORDS")
      if(line MATCHES "^MW3_PAIR_RECORD ([0-9]+) ([a-z0-9_]+) ([a-z0-9_]+) ([a-z0-9_]+) ([0-9a-f]+)$")
        set(r_sample "${CMAKE_MATCH_1}")
        set(r_bits "${CMAKE_MATCH_5}")
        string(LENGTH "${r_bits}" bits_len)
        if(NOT (bits_len EQUAL 8 OR bits_len EQUAL 16))
          set(${out_error} "line ${line_no}: bits length ${bits_len} must be 8 or 16 hex chars" PARENT_SCOPE)
          return()
        endif()
        if(last_sample EQUAL -1)
          if(NOT r_sample EQUAL 0)
            set(${out_error} "line ${line_no}: first sample must be 0, got ${r_sample}" PARENT_SCOPE)
            return()
          endif()
        else()
          math(EXPR next_sample "${last_sample} + 1")
          if(NOT (r_sample EQUAL last_sample OR r_sample EQUAL next_sample))
            set(${out_error} "line ${line_no}: out-of-order sample ${r_sample} after ${last_sample}" PARENT_SCOPE)
            return()
          endif()
        endif()
        set(last_sample ${r_sample})
        math(EXPR record_count "${record_count} + 1")
        list(APPEND records "${line}")
      elseif(line MATCHES "^MW3_PAIR_END records ([0-9]+) samples ([0-9]+)$")
        set(end_records "${CMAKE_MATCH_1}")
        set(end_samples "${CMAKE_MATCH_2}")
        if(record_count EQUAL 0)
          set(${out_error} "line ${line_no}: MW3_PAIR_END reached with zero records" PARENT_SCOPE)
          return()
        endif()
        math(EXPR actual_samples "${last_sample} + 1")
        if(NOT end_records EQUAL record_count)
          set(${out_error} "line ${line_no}: footer record count ${end_records} != actual ${record_count}" PARENT_SCOPE)
          return()
        endif()
        if(NOT end_samples EQUAL actual_samples)
          set(${out_error} "line ${line_no}: footer sample count ${end_samples} != actual ${actual_samples}" PARENT_SCOPE)
          return()
        endif()
        mw3_pair_expected_record_count("${expected_scenario}" expected_records)
        if(expected_records LESS 0)
          set(${out_error} "line ${line_no}: unknown scenario '${expected_scenario}' for schema record count" PARENT_SCOPE)
          return()
        endif()
        if(NOT record_count EQUAL expected_records)
          set(${out_error} "line ${line_no}: schema record count mismatch for '${expected_scenario}': got ${record_count}, expected ${expected_records}" PARENT_SCOPE)
          return()
        endif()
        set(state "TAIL_OK")
      else()
        set(${out_error} "line ${line_no}: expected MW3_PAIR_RECORD or MW3_PAIR_END, got '${line}'" PARENT_SCOPE)
        return()
      endif()

    elseif("${state}" STREQUAL "TAIL_OK")
      set(expected_ok "ok   ${expected_case}")
      if(NOT "${line}" STREQUAL "${expected_ok}")
        set(${out_error} "line ${line_no}: expected runner ok line '${expected_ok}', got '${line}'" PARENT_SCOPE)
        return()
      endif()
      set(state "TAIL_SUMMARY")

    elseif("${state}" STREQUAL "TAIL_SUMMARY")
      set(expected_summary "1 tests, 0 failed checks")
      if(NOT "${line}" STREQUAL "${expected_summary}")
        set(${out_error} "line ${line_no}: expected runner summary '${expected_summary}', got '${line}'" PARENT_SCOPE)
        return()
      endif()
      set(state "DONE")

    elseif("${state}" STREQUAL "DONE")
      set(${out_error} "line ${line_no}: unexpected extra line after runner summary: '${line}'" PARENT_SCOPE)
      return()
    endif()
  endforeach()

  if(NOT "${state}" STREQUAL "DONE")
    if("${state}" STREQUAL "HEADER")
      set(${out_error} "incomplete header block (${header_count}/7 headers)" PARENT_SCOPE)
    elseif("${state}" STREQUAL "RECORDS")
      set(${out_error} "missing MW3_PAIR_END footer" PARENT_SCOPE)
    else()
      set(${out_error} "incomplete runner tail (stopped in state ${state})" PARENT_SCOPE)
    endif()
    return()
  endif()

  set(base_sig "schema=${MW3_PAIR_SCHEMA} seed=${expected_seed} binary_sha256=${expected_bin_sha} source_sha=${expected_src_sha}")
  set(header_sig "${base_sig} scenario=${expected_scenario}")
  set(${out_header_sig} "${header_sig}" PARENT_SCOPE)
  set(${out_base_header_sig} "${base_sig}" PARENT_SCOPE)
  set(${out_records} "${records}" PARENT_SCOPE)
endfunction()

# Compare two validated traces in emission order.
function(mw3_pair_compare_traces
    label_a header_a records_a
    label_b header_b records_b
    out_error)
  set(${out_error} "" PARENT_SCOPE)

  if(NOT "${header_a}" STREQUAL "${header_b}")
    set(${out_error} "header mismatch between ${label_a} (${header_a}) and ${label_b} (${header_b})" PARENT_SCOPE)
    return()
  endif()

  list(LENGTH records_a len_a)
  list(LENGTH records_b len_b)
  if(len_a LESS len_b)
    set(min_len ${len_a})
  else()
    set(min_len ${len_b})
  endif()

  if(min_len GREATER 0)
    math(EXPR last_idx "${min_len} - 1")
    foreach(idx RANGE 0 ${last_idx})
      list(GET records_a ${idx} rec_a)
      list(GET records_b ${idx} rec_b)
      if(NOT "${rec_a}" STREQUAL "${rec_b}")
        string(REGEX MATCH "^MW3_PAIR_RECORD ([0-9]+) ([a-z0-9_]+) ([a-z0-9_]+) ([a-z0-9_]+) ([0-9a-f]+)$" _ "${rec_a}")
        set(sa "${CMAKE_MATCH_1}")
        set(pa "${CMAKE_MATCH_2}")
        set(oa "${CMAKE_MATCH_3}")
        set(fa "${CMAKE_MATCH_4}")
        set(ba "${CMAKE_MATCH_5}")

        string(REGEX MATCH "^MW3_PAIR_RECORD ([0-9]+) ([a-z0-9_]+) ([a-z0-9_]+) ([a-z0-9_]+) ([0-9a-f]+)$" _ "${rec_b}")
        set(sb "${CMAKE_MATCH_1}")
        set(pb "${CMAKE_MATCH_2}")
        set(ob "${CMAKE_MATCH_3}")
        set(fb "${CMAKE_MATCH_4}")
        set(bb "${CMAKE_MATCH_5}")

        if("${sa}" STREQUAL "${sb}" AND "${pa}" STREQUAL "${pb}"
            AND "${oa}" STREQUAL "${ob}" AND "${fa}" STREQUAL "${fb}")
          set(${out_error}
            "divergence at record ${idx}: sample=${sa} phase=${pa} id=${oa} field=${fa} ${label_a}_bits=${ba} ${label_b}_bits=${bb}"
            PARENT_SCOPE)
        else()
          set(${out_error}
            "record structure divergence at record ${idx}: ${label_a}=(sample=${sa} phase=${pa} id=${oa} field=${fa} bits=${ba}) ${label_b}=(sample=${sb} phase=${pb} id=${ob} field=${fb} bits=${bb})"
            PARENT_SCOPE)
        endif()
        return()
      endif()
    endforeach()
  endif()

  if(NOT len_a EQUAL len_b)
    set(${out_error} "record count mismatch: ${label_a}=${len_a} vs ${label_b}=${len_b}" PARENT_SCOPE)
    return()
  endif()
endfunction()

# Extract only gameplay-sample records (excluding per-frame clock_feed records).
function(mw3_pair_filter_gameplay records out_filtered)
  set(filtered "")
  foreach(rec IN LISTS records)
    if(NOT rec MATCHES "^MW3_PAIR_RECORD [0-9]+ clock_feed ")
      list(APPEND filtered "${rec}")
    endif()
  endforeach()
  set(${out_filtered} "${filtered}" PARENT_SCOPE)
endfunction()

# Independent hand-derived oracle for projectile_plate gameplay records.
function(mw3_pair_check_gameplay_oracle gameplay_records out_error)
  set(${out_error} "" PARENT_SCOPE)
  list(LENGTH gameplay_records rec_len)
  if(rec_len EQUAL 0)
    set(${out_error} "oracle empty gameplay record list" PARENT_SCOPE)
    return()
  endif()

  set(damage_events "")
  set(rng_draws "")
  set(last_rng_sample "")
  set(last_rng_state "")
  set(plate_move_idx -1)
  set(plate_move_count 0)
  set(plate_before_bits "")
  set(plate_after_bits "")
  set(b_q2_plate_idx -1)
  set(b_q2_plate_bits "")
  set(b_q2_hit_bits "")

  set(idx 0)
  foreach(rec IN LISTS gameplay_records)
    if(NOT rec MATCHES "^MW3_PAIR_RECORD ([0-9]+) ([a-z0-9_]+) ([a-z0-9_]+) ([a-z0-9_]+) ([0-9a-f]+)$")
      set(${out_error} "oracle malformed record at index ${idx}: '${rec}'" PARENT_SCOPE)
      return()
    endif()
    set(r_sample "${CMAKE_MATCH_1}")
    set(r_phase "${CMAKE_MATCH_2}")
    set(r_id "${CMAKE_MATCH_3}")
    set(r_field "${CMAKE_MATCH_4}")
    set(r_bits "${CMAKE_MATCH_5}")

    if("${r_phase}" STREQUAL "damage_cb" AND "${r_field}" STREQUAL "damage_f32")
      list(APPEND damage_events "${r_sample}:${r_id}:${r_bits}")
    elseif("${r_phase}" STREQUAL "rng_draw" AND "${r_field}" STREQUAL "draw_i32")
      list(APPEND rng_draws "${r_sample}:${r_id}:${r_bits}")
    elseif("${r_phase}" STREQUAL "post_tick" AND "${r_id}" STREQUAL "rng" AND "${r_field}" STREQUAL "state_u32")
      set(last_rng_sample "${r_sample}")
      set(last_rng_state "${r_bits}")
    elseif("${r_sample}" STREQUAL "1" AND "${r_phase}" STREQUAL "effect" AND "${r_id}" STREQUAL "plate")
      if("${r_field}" STREQUAL "plate_before_f32")
        set(plate_before_bits "${r_bits}")
      elseif("${r_field}" STREQUAL "plate_after_f32")
        set(plate_after_bits "${r_bits}")
        set(plate_move_idx ${idx})
        math(EXPR plate_move_count "${plate_move_count} + 1")
      endif()
    elseif("${r_sample}" STREQUAL "1" AND "${r_phase}" STREQUAL "seg_query" AND "${r_id}" STREQUAL "shot_b")
      if("${r_field}" STREQUAL "plate_x_f32")
        set(b_q2_plate_bits "${r_bits}")
        set(b_q2_plate_idx ${idx})
      elseif("${r_field}" STREQUAL "hit_i32")
        set(b_q2_hit_bits "${r_bits}")
      endif()
    endif()
    math(EXPR idx "${idx} + 1")
  endforeach()

  # Exact two ordered damage events: 4.0f (40800000) then 8.0f (41000000).
  set(expected_damage "1:shot_a:40800000;2:shot_b:41000000")
  if(NOT "${damage_events}" STREQUAL "${expected_damage}")
    set(${out_error}
      "oracle damage events mismatch: got '${damage_events}', expected '${expected_damage}'"
      PARENT_SCOPE)
    return()
  endif()

  # Exact two ordered RNG draws: 41 (00000029) then 18467 (00004823).
  set(expected_draws "1:shot_a:00000029;2:shot_b:00004823")
  if(NOT "${rng_draws}" STREQUAL "${expected_draws}")
    set(${out_error}
      "oracle rng draws mismatch: got '${rng_draws}', expected '${expected_draws}'"
      PARENT_SCOPE)
    return()
  endif()

  # Final RNG state: 3357800067 (c823f683) at sample 2 post_tick.
  if(NOT "${last_rng_sample}" STREQUAL "2" OR NOT "${last_rng_state}" STREQUAL "c823f683")
    set(${out_error}
      "oracle final rng state mismatch: got sample='${last_rng_sample}' state='${last_rng_state}', expected sample='2' state='c823f683'"
      PARENT_SCOPE)
    return()
  endif()

  # Plate moved (3.0f -> 5.0f) before shot_b second query (sample 1), which sees 5.0f and misses.
  if(NOT plate_move_count EQUAL 1
      OR plate_move_idx LESS 0
      OR b_q2_plate_idx LESS 0
      OR NOT plate_move_idx LESS b_q2_plate_idx
      OR NOT "${plate_before_bits}" STREQUAL "40400000"
      OR NOT "${plate_after_bits}" STREQUAL "40a00000"
      OR NOT "${b_q2_plate_bits}" STREQUAL "40a00000"
      OR NOT "${b_q2_hit_bits}" STREQUAL "00000000")
    set(${out_error}
      "oracle plate movement mismatch: move_count=${plate_move_count} move_idx=${plate_move_idx} b_q2_idx=${b_q2_plate_idx} before=${plate_before_bits} after=${plate_after_bits} b_q2_plate=${b_q2_plate_bits} b_q2_hit=${b_q2_hit_bits}"
      PARENT_SCOPE)
    return()
  endif()
endfunction()

# Find first index in a record list matching regex_pattern, or -1 if absent.
function(mw3_pair_find_record_index records regex_pattern out_idx)
  set(idx 0)
  foreach(rec IN LISTS records)
    if(rec MATCHES "${regex_pattern}")
      set(${out_idx} ${idx} PARENT_SCOPE)
      return()
    endif()
    math(EXPR idx "${idx} + 1")
  endforeach()
  set(${out_idx} -1 PARENT_SCOPE)
endfunction()

# Flip the least-significant bit (XOR 1) of a record's trailing hex bits field.
function(mw3_pair_flip_lsb record_line out_mutated)
  string(LENGTH "${record_line}" rec_len)
  if(rec_len LESS 2)
    set(${out_mutated} "" PARENT_SCOPE)
    return()
  endif()
  math(EXPR prefix_len "${rec_len} - 1")
  string(SUBSTRING "${record_line}" 0 ${prefix_len} rec_prefix)
  string(SUBSTRING "${record_line}" ${prefix_len} 1 last_hex)
  set(hex_digits "0123456789abcdef")
  string(FIND "${hex_digits}" "${last_hex}" hex_pos)
  if(hex_pos LESS 0)
    set(${out_mutated} "" PARENT_SCOPE)
    return()
  endif()
  math(EXPR flipped_pos "${hex_pos} ^ 1")
  string(SUBSTRING "${hex_digits}" ${flipped_pos} 1 new_hex)
  set(${out_mutated} "${rec_prefix}${new_hex}" PARENT_SCOPE)
endfunction()

# Return a copy of list_in with element at idx replaced by new_val.
function(mw3_pair_replace_at list_in idx new_val out_list)
  list(LENGTH list_in list_len)
  if(idx LESS 0 OR NOT idx LESS list_len)
    set(${out_list} "" PARENT_SCOPE)
    return()
  endif()
  set(copy "${list_in}")
  list(REMOVE_AT copy ${idx})
  list(INSERT copy ${idx} "${new_val}")
  set(${out_list} "${copy}" PARENT_SCOPE)
endfunction()

# Run one isolated child invocation and validate its trace.
function(mw3_pair_run_child
    inv_index
    scenario_name
    case_name
    expected_role
    child_dir
    out_error
    out_nonce
    out_raw_stdout
    out_header_sig
    out_base_header_sig
    out_records)
  set(${out_error} "" PARENT_SCOPE)
  set(${out_nonce} "" PARENT_SCOPE)
  set(${out_raw_stdout} "" PARENT_SCOPE)
  set(${out_header_sig} "" PARENT_SCOPE)
  set(${out_base_header_sig} "" PARENT_SCOPE)
  set(${out_records} "" PARENT_SCOPE)

  set(work_dir "${child_dir}/work")
  set(profile_dir "${child_dir}/profile")
  set(tmp_dir "${child_dir}/tmp")
  file(MAKE_DIRECTORY "${work_dir}" "${profile_dir}" "${tmp_dir}")

  string(RANDOM LENGTH 24 ALPHABET 0123456789abcdef rand_hex)
  set(nonce "${inv_index}_${rand_hex}")
  set(${out_nonce} "${nonce}" PARENT_SCOPE)

  execute_process(
    COMMAND
      "${CMAKE_COMMAND}" -E env
      --unset=MW3_TEST
      --unset=MW3_SKIP
      --unset=MW3_VARIABLE_STEP
      --unset=MW3_TEST_TRACE
      --unset=MW3_TEST_FDS
      --unset=MW3_RUN_LEFT_OUT
      --unset=MW3_PAIR_SCENARIO
      --unset=SDL_AUDIODRIVER
      "MW3_TEST=${case_name}"
      "MW3_PAIR_SCENARIO=${scenario_name}"
      "MW3_PAIR_NONCE=${nonce}"
      "MW3_PAIR_SEED=${MW3_PAIR_SEED}"
      "MW3_PAIR_BINARY_SHA256=${MW3_BINARY_SHA256}"
      "MW3_PAIR_SOURCE_SHA=${MW3_RESOLVED_SOURCE_SHA}"
      "RE_KIT_TEST=1"
      "SDL_AUDIO_DRIVER=dummy"
      "LC_ALL=C"
      "LANG=C"
      "HOME=${profile_dir}"
      "USERPROFILE=${profile_dir}"
      "APPDATA=${profile_dir}"
      "LOCALAPPDATA=${profile_dir}"
      "XDG_CONFIG_HOME=${profile_dir}"
      "XDG_DATA_HOME=${profile_dir}"
      "XDG_CACHE_HOME=${profile_dir}"
      "TMP=${tmp_dir}"
      "TEMP=${tmp_dir}"
      "TMPDIR=${tmp_dir}"
      "${MW3TESTS_BIN}"
    WORKING_DIRECTORY "${work_dir}"
    TIMEOUT ${MW3_PAIR_CHILD_TIMEOUT}
    RESULT_VARIABLE exit_code
    OUTPUT_VARIABLE raw_stdout
    ERROR_VARIABLE raw_stderr
  )

  set(${out_raw_stdout} "${raw_stdout}" PARENT_SCOPE)

  if(NOT "${exit_code}" STREQUAL "0")
    # EXPECT writes to stdout. Keep its first failure without dumping the trace.
    string(REGEX MATCH "  FAILED [^\r\n]+" assertion "${raw_stdout}")
    set(${out_error}
      "child ${scenario_name}/${case_name} (${expected_role}) exited with '${exit_code}'${assertion}; stderr: ${raw_stderr}"
      PARENT_SCOPE)
    return()
  endif()

  mw3_pair_parse_and_validate(
    "${raw_stdout}"
    "${scenario_name}"
    "${expected_role}"
    "${case_name}"
    "${nonce}"
    "${MW3_PAIR_SEED}"
    "${MW3_BINARY_SHA256}"
    "${MW3_RESOLVED_SOURCE_SHA}"
    parse_err
    header_sig
    base_header_sig
    records
  )

  if(NOT "${parse_err}" STREQUAL "")
    set(${out_error}
      "child ${scenario_name}/${case_name} (${expected_role}) trace invalid: ${parse_err}; stderr: ${raw_stderr}"
      PARENT_SCOPE)
    return()
  endif()

  set(${out_header_sig} "${header_sig}" PARENT_SCOPE)
  set(${out_base_header_sig} "${base_header_sig}" PARENT_SCOPE)
  set(${out_records} "${records}" PARENT_SCOPE)
endfunction()

# Run one scenario in both child orders (ref->cand and cand->ref) and cross-compare.
function(mw3_pair_run_both_orders
    scenario_name
    run_root
    inv_counter_var
    out_error
    out_ref_nonce
    out_ref_raw
    out_ref_base_hdr
    out_ref_records)
  set(${out_error} "" PARENT_SCOPE)
  set(idx "${${inv_counter_var}}")
  # Comparing every child to the first makes both order and role differences visible.
  set(first TRUE)
  foreach(role IN ITEMS reference candidate candidate reference)
    math(EXPR idx "${idx} + 1")
    mw3_pair_run_child(
      ${idx} "${scenario_name}" "mw3_pair_${role}" "${role}" "${run_root}/inv_${idx}"
      err nonce raw header base records
    )
    if("${err}" STREQUAL "")
      if(first)
        set(first FALSE)
        set(first_header "${header}")
        set(first_records "${records}")
        set(${out_ref_nonce} "${nonce}" PARENT_SCOPE)
        set(${out_ref_raw} "${raw}" PARENT_SCOPE)
        set(${out_ref_base_hdr} "${base}" PARENT_SCOPE)
        set(${out_ref_records} "${records}" PARENT_SCOPE)
      else()
        mw3_pair_compare_traces(
          "first_reference" "${first_header}" "${first_records}"
          "${role}_${idx}" "${header}" "${records}" err
        )
      endif()
    endif()
    if(NOT "${err}" STREQUAL "")
      set(${out_error} "${scenario_name} child ${idx} (${role}) failed: ${err}" PARENT_SCOPE)
      return()
    endif()
  endforeach()
  set(${inv_counter_var} "${idx}" PARENT_SCOPE)
endfunction()

# --- Main CTest driver ---

if(NOT DEFINED MW3TESTS_BIN OR "${MW3TESTS_BIN}" STREQUAL "")
  message(FATAL_ERROR "MW3TESTS_BIN must be specified")
endif()
if(NOT EXISTS "${MW3TESTS_BIN}" OR IS_DIRECTORY "${MW3TESTS_BIN}")
  message(FATAL_ERROR "MW3TESTS_BIN does not point to an executable file: ${MW3TESTS_BIN}")
endif()
if(NOT DEFINED MW3_BUILD_DIR OR "${MW3_BUILD_DIR}" STREQUAL "")
  message(FATAL_ERROR "MW3_BUILD_DIR must be specified")
endif()

if(NOT DEFINED MW3_SOURCE_SHA OR "${MW3_SOURCE_SHA}" STREQUAL "")
  set(MW3_RESOLVED_SOURCE_SHA "unknown")
else()
  set(MW3_RESOLVED_SOURCE_SHA "${MW3_SOURCE_SHA}")
endif()
if(NOT MW3_RESOLVED_SOURCE_SHA MATCHES "^[A-Za-z0-9_.-]+$")
  message(FATAL_ERROR "MW3_SOURCE_SHA contains invalid characters: ${MW3_RESOLVED_SOURCE_SHA}")
endif()

file(SHA256 "${MW3TESTS_BIN}" MW3_BINARY_SHA256)
string(LENGTH "${MW3_BINARY_SHA256}" bin_sha_len)
if(NOT bin_sha_len EQUAL 64 OR NOT MW3_BINARY_SHA256 MATCHES "^[0-9a-f]+$")
  message(FATAL_ERROR "Failed to compute SHA256 for ${MW3TESTS_BIN}")
endif()

set(scratch_base "${MW3_BUILD_DIR}/physics_pair_scratch")
string(TIMESTAMP run_stamp "%Y%m%d_%H%M%S" UTC)
string(RANDOM LENGTH 16 ALPHABET 0123456789abcdef run_rand)
set(run_root "${scratch_base}/run_${run_stamp}_${run_rand}")
if(EXISTS "${run_root}")
  message(FATAL_ERROR "Scratch directory already exists: ${run_root}")
endif()
file(MAKE_DIRECTORY "${run_root}")

# A function, not a macro: a macro reads the message as code again, and the
# backslashes of a Windows path in it are then a syntax error.
function(mw3_pair_fail msg)
  mw3_pair_cleanup("${run_root}" "${scratch_base}")
  message(FATAL_ERROR "${msg}")
endfunction()

set(inv_counter 0)

# 1. Step 2 clock fixture (always runs in both orders).
mw3_pair_run_both_orders(
  "fixed_step_clock_v1" "${run_root}" inv_counter
  err clock_nonce clock_raw clock_base_hdr clock_records
)
if(NOT "${err}" STREQUAL "")
  mw3_pair_fail("${err}")
endif()

# 2. Step 3 projectile interaction schedules (pair identical inputs in both orders first).
foreach(sched IN ITEMS "projectile_plate_3x30_v1" "projectile_plate_0_01_v1")
  mw3_pair_run_both_orders(
    "${sched}" "${run_root}" inv_counter
    err s_nonce s_raw s_base_hdr s_records
  )
  if(NOT "${err}" STREQUAL "")
    mw3_pair_fail("${err}")
  endif()
  set("nonce_${sched}" "${s_nonce}")
  set("raw_${sched}" "${s_raw}")
  set("base_hdr_${sched}" "${s_base_hdr}")
  set("records_${sched}" "${s_records}")
endforeach()

# Compare just the three admitted gameplay samples across schedules.
mw3_pair_filter_gameplay("${records_projectile_plate_3x30_v1}" gameplay_3x30)
mw3_pair_filter_gameplay("${records_projectile_plate_0_01_v1}" gameplay_0_01)
list(LENGTH gameplay_3x30 gp_len_3x30)
list(LENGTH gameplay_0_01 gp_len_0_01)
if(gp_len_3x30 EQUAL 0 OR gp_len_0_01 EQUAL 0)
  mw3_pair_fail("Cross-schedule gameplay filter produced empty record list")
endif()

mw3_pair_compare_traces(
  "schedule_3x30_gameplay" "${base_hdr_projectile_plate_3x30_v1}" "${gameplay_3x30}"
  "schedule_0_01_gameplay" "${base_hdr_projectile_plate_0_01_v1}" "${gameplay_0_01}"
  err
)
if(NOT "${err}" STREQUAL "")
  mw3_pair_fail("Cross-schedule gameplay comparison failed: ${err}")
endif()

mw3_pair_check_gameplay_oracle("${gameplay_3x30}" err)
if(NOT "${err}" STREQUAL "")
  mw3_pair_fail("Independent gameplay oracle failed: ${err}")
endif()

# 3. Separate baseline work runs (omit plate and intermediate snapshots).
foreach(work_case IN ITEMS
    "work_empty_30_v1"
    "work_empty_300_v1"
    "work_empty_3000_v1"
    "work_shot_30_v1"
    "work_shot_300_v1"
    "work_shot_3000_v1")
  mw3_pair_run_both_orders(
    "${work_case}" "${run_root}" inv_counter
    err w_nonce w_raw w_hdr w_records
  )
  if(NOT "${err}" STREQUAL "")
    mw3_pair_fail("${err}")
  endif()
endforeach()

# 4. Automated negative controls.
function(mw3_pair_expect_parse_reject label raw_in scenario_in role_in case_in nonce_in expected_regex)
  mw3_pair_parse_and_validate(
    "${raw_in}"
    "${scenario_in}"
    "${role_in}"
    "${case_in}"
    "${nonce_in}"
    "${MW3_PAIR_SEED}"
    "${MW3_BINARY_SHA256}"
    "${MW3_RESOLVED_SOURCE_SHA}"
    neg_err neg_hdr neg_base_hdr neg_rec
  )
  if("${neg_err}" STREQUAL "" OR NOT neg_err MATCHES "${expected_regex}")
    mw3_pair_fail("Negative parser control '${label}' failed: got '${neg_err}', expected /${expected_regex}/")
  endif()
endfunction()

function(mw3_pair_expect_cmp_reject label lbl_a hdr_a rec_a lbl_b hdr_b rec_b expected_regex)
  mw3_pair_compare_traces("${lbl_a}" "${hdr_a}" "${rec_a}" "${lbl_b}" "${hdr_b}" "${rec_b}" neg_err)
  if("${neg_err}" STREQUAL "" OR NOT neg_err MATCHES "${expected_regex}")
    mw3_pair_fail("Negative compare control '${label}' failed: got '${neg_err}', expected /${expected_regex}/")
  endif()
endfunction()

function(mw3_pair_expect_equal_corrupt_oracle label hdr_in bad_records expected_regex)
  mw3_pair_compare_traces("corrupt_a" "${hdr_in}" "${bad_records}" "corrupt_b" "${hdr_in}" "${bad_records}" eq_err)
  if(NOT "${eq_err}" STREQUAL "")
    mw3_pair_fail("Equal-corrupt setup '${label}' failed: identical copies did not compare equal: ${eq_err}")
  endif()
  mw3_pair_check_gameplay_oracle("${bad_records}" neg_err)
  if("${neg_err}" STREQUAL "" OR NOT neg_err MATCHES "${expected_regex}")
    mw3_pair_fail("Negative oracle control '${label}' failed: got '${neg_err}', expected /${expected_regex}/")
  endif()
endfunction()

# 4a. Parser negative controls (missing footer, scenario, role, nonce, truncated, empty, schema count).
string(REPLACE "\r\n" "\n" norm_clock_raw "${clock_raw}")
string(REGEX REPLACE "MW3_PAIR_END[^\n]*\n" "" no_footer_stdout "${norm_clock_raw}")
if("${no_footer_stdout}" STREQUAL "${norm_clock_raw}")
  mw3_pair_fail("Negative control setup failed: could not strip MW3_PAIR_END footer")
endif()
mw3_pair_expect_parse_reject(
  "missing_footer" "${no_footer_stdout}"
  "fixed_step_clock_v1" "reference" "mw3_pair_reference" "${clock_nonce}"
  "^line 30: expected MW3_PAIR_RECORD or MW3_PAIR_END, got 'ok   mw3_pair_reference'$"
)

mw3_pair_expect_parse_reject(
  "scenario_mismatch" "${raw_projectile_plate_3x30_v1}"
  "projectile_plate_0_01_v1" "reference" "mw3_pair_reference" "${nonce_projectile_plate_3x30_v1}"
  "^scenario mismatch:"
)

string(REPLACE "MW3_PAIR_HEADER role reference\n" "MW3_PAIR_HEADER role candidate\n" bad_role_stdout "${norm_clock_raw}")
if("${bad_role_stdout}" STREQUAL "${norm_clock_raw}")
  mw3_pair_fail("Negative control setup failed: could not mutate role header")
endif()
mw3_pair_expect_parse_reject(
  "role_mismatch" "${bad_role_stdout}"
  "fixed_step_clock_v1" "reference" "mw3_pair_reference" "${clock_nonce}"
  "^role mismatch:"
)

string(REPLACE "MW3_PAIR_HEADER nonce ${clock_nonce}\n" "MW3_PAIR_HEADER nonce ${clock_nonce}x\n" bad_nonce_stdout "${norm_clock_raw}")
if("${bad_nonce_stdout}" STREQUAL "${norm_clock_raw}")
  mw3_pair_fail("Negative control setup failed: could not mutate nonce header")
endif()
mw3_pair_expect_parse_reject(
  "nonce_mismatch" "${bad_nonce_stdout}"
  "fixed_step_clock_v1" "reference" "mw3_pair_reference" "${clock_nonce}"
  "^nonce mismatch:"
)

string(LENGTH "${norm_clock_raw}" norm_clock_len)
math(EXPR norm_clock_trim_len "${norm_clock_len} - 1")
string(SUBSTRING "${norm_clock_raw}" 0 ${norm_clock_trim_len} norm_clock_trimmed)
string(REPLACE "\n" ";" clock_raw_lines "${norm_clock_trimmed}")
list(LENGTH clock_raw_lines clock_raw_lines_len)
if(clock_raw_lines_len LESS 12)
  mw3_pair_fail("Negative control setup failed: clock trace too short (${clock_raw_lines_len} lines)")
endif()
list(SUBLIST clock_raw_lines 0 10 trunc_clock_lines)
list(JOIN trunc_clock_lines "\n" trunc_clock_body)
set(trunc_clock_stdout "${trunc_clock_body}\n")
mw3_pair_expect_parse_reject(
  "truncated_stream" "${trunc_clock_stdout}"
  "fixed_step_clock_v1" "reference" "mw3_pair_reference" "${clock_nonce}"
  "^missing MW3_PAIR_END footer$"
)

mw3_pair_expect_parse_reject(
  "empty_stream" ""
  "fixed_step_clock_v1" "reference" "mw3_pair_reference" "${clock_nonce}"
  "^empty stdout$"
)

# Self-consistent truncated and extra-data streams must fail schema record count checks.
string(REPLACE "\r\n" "\n" norm_3x30_raw "${raw_projectile_plate_3x30_v1}")
string(LENGTH "${norm_3x30_raw}" norm_3x30_len)
math(EXPR norm_3x30_trim_len "${norm_3x30_len} - 1")
string(SUBSTRING "${norm_3x30_raw}" 0 ${norm_3x30_trim_len} norm_3x30_trimmed)
string(REPLACE "\n" ";" raw_3x30_lines "${norm_3x30_trimmed}")
mw3_pair_find_record_index("${raw_3x30_lines}" "^MW3_PAIR_END records 168 samples 3$" end_3x30_idx)
if(end_3x30_idx LESS 8)
  mw3_pair_fail("Negative control setup failed: could not locate MW3_PAIR_END in 3x30 trace")
endif()
math(EXPR last_rec_3x30_idx "${end_3x30_idx} - 1")
list(GET raw_3x30_lines ${last_rec_3x30_idx} last_rec_3x30_line)

set(sc_trunc_lines "${raw_3x30_lines}")
list(REMOVE_AT sc_trunc_lines ${last_rec_3x30_idx})
math(EXPR sc_trunc_end_idx "${end_3x30_idx} - 1")
mw3_pair_replace_at("${sc_trunc_lines}" ${sc_trunc_end_idx} "MW3_PAIR_END records 167 samples 3" sc_trunc_lines)
list(JOIN sc_trunc_lines "\n" sc_trunc_body)
mw3_pair_expect_parse_reject(
  "self_consistent_truncated" "${sc_trunc_body}\n"
  "projectile_plate_3x30_v1" "reference" "mw3_pair_reference" "${nonce_projectile_plate_3x30_v1}"
  "schema record count mismatch for 'projectile_plate_3x30_v1': got 167, expected 168"
)

set(sc_extra_lines "${raw_3x30_lines}")
list(INSERT sc_extra_lines ${end_3x30_idx} "${last_rec_3x30_line}")
math(EXPR sc_extra_end_idx "${end_3x30_idx} + 1")
mw3_pair_replace_at("${sc_extra_lines}" ${sc_extra_end_idx} "MW3_PAIR_END records 169 samples 3" sc_extra_lines)
list(JOIN sc_extra_lines "\n" sc_extra_body)
mw3_pair_expect_parse_reject(
  "self_consistent_extra" "${sc_extra_body}\n"
  "projectile_plate_3x30_v1" "reference" "mw3_pair_reference" "${nonce_projectile_plate_3x30_v1}"
  "schema record count mismatch for 'projectile_plate_3x30_v1': got 169, expected 168"
)

# 4b. Isolated pair comparison controls with well-formed one-sided gameplay mutations.
mw3_pair_find_record_index("${gameplay_3x30}" "^MW3_PAIR_RECORD 1 damage_cb shot_a damage_f32 " idx_dmg_a)
mw3_pair_find_record_index("${gameplay_3x30}" "^MW3_PAIR_RECORD 2 damage_cb shot_b damage_f32 " idx_dmg_b)
mw3_pair_find_record_index("${gameplay_3x30}" "^MW3_PAIR_RECORD 1 rng_draw shot_a draw_i32 " idx_draw_a)
mw3_pair_find_record_index("${gameplay_3x30}" "^MW3_PAIR_RECORD 2 post_tick rng state_u32 " idx_rng_final)
mw3_pair_find_record_index("${gameplay_3x30}" "^MW3_PAIR_RECORD 1 effect plate plate_after_f32 " idx_plate_after)
if(idx_dmg_a LESS 0 OR idx_dmg_b LESS 0 OR idx_draw_a LESS 0 OR idx_rng_final LESS 0 OR idx_plate_after LESS 0
    OR NOT idx_dmg_a LESS idx_dmg_b)
  mw3_pair_fail("Negative control setup failed: missing expected gameplay records")
endif()

list(GET gameplay_3x30 ${idx_dmg_a} rec_dmg_a)
list(GET gameplay_3x30 ${idx_dmg_b} rec_dmg_b)
list(GET gameplay_3x30 ${idx_draw_a} rec_draw_a)
list(GET gameplay_3x30 ${idx_rng_final} rec_rng_final)
list(GET gameplay_3x30 ${idx_plate_after} rec_plate_after)

# One-bit float change.
mw3_pair_flip_lsb("${rec_dmg_a}" rec_dmg_a_flipped)
if("${rec_dmg_a_flipped}" STREQUAL "" OR "${rec_dmg_a_flipped}" STREQUAL "${rec_dmg_a}")
  mw3_pair_fail("Negative control setup failed: could not flip float LSB")
endif()
mw3_pair_replace_at("${gameplay_3x30}" ${idx_dmg_a} "${rec_dmg_a_flipped}" mut_float)
mw3_pair_expect_cmp_reject(
  "one_bit_float"
  "mut_float" "${base_hdr_projectile_plate_3x30_v1}" "${mut_float}"
  "clean" "${base_hdr_projectile_plate_3x30_v1}" "${gameplay_3x30}"
  "^divergence at record ${idx_dmg_a}: sample=1 phase=damage_cb id=shot_a field=damage_f32 mut_float_bits=40800001 clean_bits=40800000$"
)

# Swap events.
mw3_pair_replace_at("${gameplay_3x30}" ${idx_dmg_a} "${rec_dmg_b}" mut_swap)
mw3_pair_replace_at("${mut_swap}" ${idx_dmg_b} "${rec_dmg_a}" mut_swap)
mw3_pair_expect_cmp_reject(
  "swap_events"
  "mut_swap" "${base_hdr_projectile_plate_3x30_v1}" "${mut_swap}"
  "clean" "${base_hdr_projectile_plate_3x30_v1}" "${gameplay_3x30}"
  "^record structure divergence at record ${idx_dmg_a}: mut_swap=\\(sample=2 phase=damage_cb id=shot_b field=damage_f32 bits=41000000\\) clean=\\(sample=1 phase=damage_cb id=shot_a field=damage_f32 bits=40800000\\)$"
)

# Insert a draw.
set(mut_ins_draw "${gameplay_3x30}")
math(EXPR idx_draw_ins "${idx_draw_a} + 1")
list(INSERT mut_ins_draw ${idx_draw_ins} "${rec_draw_a}")
mw3_pair_expect_cmp_reject(
  "insert_draw"
  "mut_ins_draw" "${base_hdr_projectile_plate_3x30_v1}" "${mut_ins_draw}"
  "clean" "${base_hdr_projectile_plate_3x30_v1}" "${gameplay_3x30}"
  "^record structure divergence at record ${idx_draw_ins}: mut_ins_draw=\\(sample=1 phase=rng_draw id=shot_a field=draw_i32 bits=00000029\\) clean=\\(sample=1 phase=rng_draw id=shot_a field=state_u32 bits=0029e2c0\\)$"
)

# Drop a draw.
set(mut_drop_draw "${gameplay_3x30}")
list(REMOVE_AT mut_drop_draw ${idx_draw_a})
mw3_pair_expect_cmp_reject(
  "drop_draw"
  "mut_drop_draw" "${base_hdr_projectile_plate_3x30_v1}" "${mut_drop_draw}"
  "clean" "${base_hdr_projectile_plate_3x30_v1}" "${gameplay_3x30}"
  "^record structure divergence at record ${idx_draw_a}: mut_drop_draw=\\(sample=1 phase=rng_draw id=shot_a field=state_u32 bits=0029e2c0\\) clean=\\(sample=1 phase=rng_draw id=shot_a field=draw_i32 bits=00000029\\)$"
)

# Duplicate an impact.
set(mut_dup_impact "${gameplay_3x30}")
math(EXPR idx_dup_dmg "${idx_dmg_a} + 1")
list(INSERT mut_dup_impact ${idx_dup_dmg} "${rec_dmg_a}")
mw3_pair_expect_cmp_reject(
  "duplicate_impact"
  "mut_dup_impact" "${base_hdr_projectile_plate_3x30_v1}" "${mut_dup_impact}"
  "clean" "${base_hdr_projectile_plate_3x30_v1}" "${gameplay_3x30}"
  "^record structure divergence at record ${idx_dup_dmg}: mut_dup_impact=\\(sample=1 phase=damage_cb id=shot_a field=damage_f32 bits=40800000\\) clean=\\(sample=1 phase=rng_draw id=shot_a field=draw_i32 bits=00000029\\)$"
)

# 4c. Independent oracle controls on both-identical corrupted gameplay lists.
mw3_pair_expect_equal_corrupt_oracle(
  "equal_corrupt_damage_bits" "${base_hdr_projectile_plate_3x30_v1}" "${mut_float}"
  "^oracle damage events mismatch:"
)
mw3_pair_expect_equal_corrupt_oracle(
  "equal_corrupt_damage_order" "${base_hdr_projectile_plate_3x30_v1}" "${mut_swap}"
  "^oracle damage events mismatch:"
)

mw3_pair_flip_lsb("${rec_draw_a}" rec_draw_a_flipped)
if("${rec_draw_a_flipped}" STREQUAL "" OR "${rec_draw_a_flipped}" STREQUAL "${rec_draw_a}")
  mw3_pair_fail("Negative control setup failed: could not flip RNG draw LSB")
endif()
mw3_pair_replace_at("${gameplay_3x30}" ${idx_draw_a} "${rec_draw_a_flipped}" mut_draw_bits)
mw3_pair_expect_equal_corrupt_oracle(
  "equal_corrupt_rng_draw" "${base_hdr_projectile_plate_3x30_v1}" "${mut_draw_bits}"
  "^oracle rng draws mismatch:"
)

mw3_pair_flip_lsb("${rec_rng_final}" rec_rng_final_flipped)
if("${rec_rng_final_flipped}" STREQUAL "" OR "${rec_rng_final_flipped}" STREQUAL "${rec_rng_final}")
  mw3_pair_fail("Negative control setup failed: could not flip final RNG state LSB")
endif()
mw3_pair_replace_at("${gameplay_3x30}" ${idx_rng_final} "${rec_rng_final_flipped}" mut_rng_state)
mw3_pair_expect_equal_corrupt_oracle(
  "equal_corrupt_rng_state" "${base_hdr_projectile_plate_3x30_v1}" "${mut_rng_state}"
  "^oracle final rng state mismatch:"
)

string(REPLACE " 40a00000" " 40400000" rec_plate_unmoved "${rec_plate_after}")
if("${rec_plate_unmoved}" STREQUAL "${rec_plate_after}")
  mw3_pair_fail("Negative control setup failed: could not mutate plate_after_f32")
endif()
mw3_pair_replace_at("${gameplay_3x30}" ${idx_plate_after} "${rec_plate_unmoved}" mut_plate_move)
mw3_pair_expect_equal_corrupt_oracle(
  "equal_corrupt_plate_move" "${base_hdr_projectile_plate_3x30_v1}" "${mut_plate_move}"
  "^oracle plate movement mismatch:"
)

# 5. The test-only scheduler against the original's action lists.
mw3_sched_run_all()
mw3_shots_run_all()

mw3_pair_cleanup("${run_root}" "${scratch_base}")
message(STATUS "mw3physics_pair passed: ${inv_counter} isolated runs (clock + 2 interaction schedules + 6 work cases + 3 scheduler orders + 6 scheduler work cases + 17 weapon scenarios + 12 weapon work cases); 18 negative and ${sched_controls} scheduler and weapon controls rejected")
