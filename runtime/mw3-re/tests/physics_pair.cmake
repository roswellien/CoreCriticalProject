cmake_minimum_required(VERSION 3.20)

set(MW3_PAIR_SCHEMA "mw3_physics_pair_v1")
set(MW3_PAIR_SEED "1")
set(MW3_PAIR_CHILD_TIMEOUT 20)
set(MW3_PAIR_MAX_LINE_LEN 256)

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
  set(hdr_schema "")
  set(hdr_scenario "")
  set(hdr_role "")
  set(hdr_nonce "")
  set(hdr_seed "")
  set(hdr_bin_sha "")
  set(hdr_src_sha "")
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
      if(line MATCHES "^MW3_PAIR_HEADER ([a-z0-9_]+) ([A-Za-z0-9_.-]+)$")
        set(h_key "${CMAKE_MATCH_1}")
        set(h_val "${CMAKE_MATCH_2}")
        if("${h_key}" STREQUAL "schema")
          if(NOT "${hdr_schema}" STREQUAL "")
            set(${out_error} "line ${line_no}: duplicate header 'schema'" PARENT_SCOPE)
            return()
          endif()
          set(hdr_schema "${h_val}")
        elseif("${h_key}" STREQUAL "scenario")
          if(NOT "${hdr_scenario}" STREQUAL "")
            set(${out_error} "line ${line_no}: duplicate header 'scenario'" PARENT_SCOPE)
            return()
          endif()
          set(hdr_scenario "${h_val}")
        elseif("${h_key}" STREQUAL "role")
          if(NOT "${hdr_role}" STREQUAL "")
            set(${out_error} "line ${line_no}: duplicate header 'role'" PARENT_SCOPE)
            return()
          endif()
          set(hdr_role "${h_val}")
        elseif("${h_key}" STREQUAL "nonce")
          if(NOT "${hdr_nonce}" STREQUAL "")
            set(${out_error} "line ${line_no}: duplicate header 'nonce'" PARENT_SCOPE)
            return()
          endif()
          set(hdr_nonce "${h_val}")
        elseif("${h_key}" STREQUAL "seed")
          if(NOT "${hdr_seed}" STREQUAL "")
            set(${out_error} "line ${line_no}: duplicate header 'seed'" PARENT_SCOPE)
            return()
          endif()
          set(hdr_seed "${h_val}")
        elseif("${h_key}" STREQUAL "binary_sha256")
          if(NOT "${hdr_bin_sha}" STREQUAL "")
            set(${out_error} "line ${line_no}: duplicate header 'binary_sha256'" PARENT_SCOPE)
            return()
          endif()
          set(hdr_bin_sha "${h_val}")
        elseif("${h_key}" STREQUAL "source_sha")
          if(NOT "${hdr_src_sha}" STREQUAL "")
            set(${out_error} "line ${line_no}: duplicate header 'source_sha'" PARENT_SCOPE)
            return()
          endif()
          set(hdr_src_sha "${h_val}")
        else()
          set(${out_error} "line ${line_no}: unknown header key '${h_key}'" PARENT_SCOPE)
          return()
        endif()
        math(EXPR header_count "${header_count} + 1")
        if(header_count EQUAL 7)
          if(NOT "${hdr_schema}" STREQUAL "${MW3_PAIR_SCHEMA}")
            set(${out_error} "schema mismatch: got '${hdr_schema}', expected '${MW3_PAIR_SCHEMA}'" PARENT_SCOPE)
            return()
          endif()
          if(NOT "${hdr_scenario}" STREQUAL "${expected_scenario}")
            set(${out_error} "scenario mismatch: got '${hdr_scenario}', expected '${expected_scenario}'" PARENT_SCOPE)
            return()
          endif()
          if(NOT "${hdr_role}" STREQUAL "${expected_role}")
            set(${out_error} "role mismatch: got '${hdr_role}', expected '${expected_role}'" PARENT_SCOPE)
            return()
          endif()
          if(NOT "${hdr_nonce}" STREQUAL "${expected_nonce}")
            set(${out_error} "nonce mismatch: got '${hdr_nonce}', expected '${expected_nonce}'" PARENT_SCOPE)
            return()
          endif()
          if(NOT "${hdr_seed}" STREQUAL "${expected_seed}")
            set(${out_error} "seed mismatch: got '${hdr_seed}', expected '${expected_seed}'" PARENT_SCOPE)
            return()
          endif()
          if(NOT "${hdr_bin_sha}" STREQUAL "${expected_bin_sha}")
            set(${out_error} "binary_sha256 mismatch: got '${hdr_bin_sha}', expected '${expected_bin_sha}'" PARENT_SCOPE)
            return()
          endif()
          if(NOT "${hdr_src_sha}" STREQUAL "${expected_src_sha}")
            set(${out_error} "source_sha mismatch: got '${hdr_src_sha}', expected '${expected_src_sha}'" PARENT_SCOPE)
            return()
          endif()
          set(state "RECORDS")
        endif()
      else()
        set(${out_error} "line ${line_no}: expected MW3_PAIR_HEADER, got '${line}'" PARENT_SCOPE)
        return()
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

  set(base_sig "schema=${hdr_schema} seed=${hdr_seed} binary_sha256=${hdr_bin_sha} source_sha=${hdr_src_sha}")
  set(header_sig "${base_sig} scenario=${hdr_scenario}")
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
    set(${out_error}
      "child ${scenario_name}/${case_name} (${expected_role}) exited with '${exit_code}'; stderr: ${raw_stderr}"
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

  math(EXPR idx "${idx} + 1")
  mw3_pair_run_child(
    ${idx} "${scenario_name}" "mw3_pair_reference" "reference" "${run_root}/inv_${idx}"
    err nonce_rc_ref raw_rc_ref hdr_rc_ref base_rc_ref rec_rc_ref
  )
  if(NOT "${err}" STREQUAL "")
    set(${inv_counter_var} "${idx}" PARENT_SCOPE)
    set(${out_error} "${scenario_name} order 1 reference failed: ${err}" PARENT_SCOPE)
    return()
  endif()

  math(EXPR idx "${idx} + 1")
  mw3_pair_run_child(
    ${idx} "${scenario_name}" "mw3_pair_candidate" "candidate" "${run_root}/inv_${idx}"
    err nonce_rc_cand raw_rc_cand hdr_rc_cand base_rc_cand rec_rc_cand
  )
  if(NOT "${err}" STREQUAL "")
    set(${inv_counter_var} "${idx}" PARENT_SCOPE)
    set(${out_error} "${scenario_name} order 1 candidate failed: ${err}" PARENT_SCOPE)
    return()
  endif()

  mw3_pair_compare_traces(
    "${scenario_name}_rc_ref" "${hdr_rc_ref}" "${rec_rc_ref}"
    "${scenario_name}_rc_cand" "${hdr_rc_cand}" "${rec_rc_cand}"
    err
  )
  if(NOT "${err}" STREQUAL "")
    set(${inv_counter_var} "${idx}" PARENT_SCOPE)
    set(${out_error} "${scenario_name} order 1 comparison failed: ${err}" PARENT_SCOPE)
    return()
  endif()

  math(EXPR idx "${idx} + 1")
  mw3_pair_run_child(
    ${idx} "${scenario_name}" "mw3_pair_candidate" "candidate" "${run_root}/inv_${idx}"
    err nonce_cr_cand raw_cr_cand hdr_cr_cand base_cr_cand rec_cr_cand
  )
  if(NOT "${err}" STREQUAL "")
    set(${inv_counter_var} "${idx}" PARENT_SCOPE)
    set(${out_error} "${scenario_name} order 2 candidate failed: ${err}" PARENT_SCOPE)
    return()
  endif()

  math(EXPR idx "${idx} + 1")
  mw3_pair_run_child(
    ${idx} "${scenario_name}" "mw3_pair_reference" "reference" "${run_root}/inv_${idx}"
    err nonce_cr_ref raw_cr_ref hdr_cr_ref base_cr_ref rec_cr_ref
  )
  if(NOT "${err}" STREQUAL "")
    set(${inv_counter_var} "${idx}" PARENT_SCOPE)
    set(${out_error} "${scenario_name} order 2 reference failed: ${err}" PARENT_SCOPE)
    return()
  endif()

  mw3_pair_compare_traces(
    "${scenario_name}_cr_cand" "${hdr_cr_cand}" "${rec_cr_cand}"
    "${scenario_name}_cr_ref" "${hdr_cr_ref}" "${rec_cr_ref}"
    err
  )
  if(NOT "${err}" STREQUAL "")
    set(${inv_counter_var} "${idx}" PARENT_SCOPE)
    set(${out_error} "${scenario_name} order 2 comparison failed: ${err}" PARENT_SCOPE)
    return()
  endif()

  mw3_pair_compare_traces(
    "${scenario_name}_rc_ref" "${hdr_rc_ref}" "${rec_rc_ref}"
    "${scenario_name}_cr_ref" "${hdr_cr_ref}" "${rec_cr_ref}"
    err
  )
  if(NOT "${err}" STREQUAL "")
    set(${inv_counter_var} "${idx}" PARENT_SCOPE)
    set(${out_error} "${scenario_name} cross-order reference comparison failed: ${err}" PARENT_SCOPE)
    return()
  endif()

  mw3_pair_compare_traces(
    "${scenario_name}_rc_cand" "${hdr_rc_cand}" "${rec_rc_cand}"
    "${scenario_name}_cr_cand" "${hdr_cr_cand}" "${rec_cr_cand}"
    err
  )
  if(NOT "${err}" STREQUAL "")
    set(${inv_counter_var} "${idx}" PARENT_SCOPE)
    set(${out_error} "${scenario_name} cross-order candidate comparison failed: ${err}" PARENT_SCOPE)
    return()
  endif()

  set(${inv_counter_var} "${idx}" PARENT_SCOPE)
  set(${out_ref_nonce} "${nonce_rc_ref}" PARENT_SCOPE)
  set(${out_ref_raw} "${raw_rc_ref}" PARENT_SCOPE)
  set(${out_ref_base_hdr} "${base_rc_ref}" PARENT_SCOPE)
  set(${out_ref_records} "${rec_rc_ref}" PARENT_SCOPE)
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

macro(mw3_pair_fail msg)
  mw3_pair_cleanup("${run_root}" "${scratch_base}")
  message(FATAL_ERROR "${msg}")
endmacro()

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
# Control A: strip MW3_PAIR_END footer and require rejection.
string(REPLACE "\r\n" "\n" norm_clock_raw "${clock_raw}")
string(REGEX REPLACE "MW3_PAIR_END[^\n]*\n" "" no_footer_stdout "${norm_clock_raw}")
if("${no_footer_stdout}" STREQUAL "${norm_clock_raw}")
  mw3_pair_fail("Negative control setup failed: could not strip MW3_PAIR_END footer")
endif()
mw3_pair_parse_and_validate(
  "${no_footer_stdout}"
  "fixed_step_clock_v1"
  "reference"
  "mw3_pair_reference"
  "${clock_nonce}"
  "${MW3_PAIR_SEED}"
  "${MW3_BINARY_SHA256}"
  "${MW3_RESOLVED_SOURCE_SHA}"
  neg_footer_err neg_hdr neg_base_hdr neg_rec
)
if("${neg_footer_err}" STREQUAL "" OR NOT neg_footer_err MATCHES "MW3_PAIR_END")
  mw3_pair_fail("Negative footer control failed: got '${neg_footer_err}'")
endif()

# Control B: mismatched expected scenario header must be rejected.
mw3_pair_parse_and_validate(
  "${raw_projectile_plate_3x30_v1}"
  "projectile_plate_0_01_v1"
  "reference"
  "mw3_pair_reference"
  "${nonce_projectile_plate_3x30_v1}"
  "${MW3_PAIR_SEED}"
  "${MW3_BINARY_SHA256}"
  "${MW3_RESOLVED_SOURCE_SHA}"
  neg_scen_err neg_hdr neg_base_hdr neg_rec
)
if("${neg_scen_err}" STREQUAL "" OR NOT neg_scen_err MATCHES "scenario mismatch")
  mw3_pair_fail("Negative scenario-header control failed: got '${neg_scen_err}'")
endif()

# Control C: single-bit divergence in gameplay trace must be rejected.
set(mutated_gameplay "${gameplay_3x30}")
list(GET mutated_gameplay 0 first_gp_rec)
if(first_gp_rec MATCHES "0$")
  string(REGEX REPLACE "0$" "1" mutated_first "${first_gp_rec}")
else()
  string(REGEX REPLACE "[0-9a-f]$" "0" mutated_first "${first_gp_rec}")
endif()
list(REMOVE_AT mutated_gameplay 0)
list(INSERT mutated_gameplay 0 "${mutated_first}")
mw3_pair_compare_traces(
  "mutated_3x30" "${base_hdr_projectile_plate_3x30_v1}" "${mutated_gameplay}"
  "schedule_0_01" "${base_hdr_projectile_plate_0_01_v1}" "${gameplay_0_01}"
  neg_div_err
)
if("${neg_div_err}" STREQUAL "" OR NOT neg_div_err MATCHES "divergence at record")
  mw3_pair_fail("Negative divergence control failed: got '${neg_div_err}'")
endif()

mw3_pair_cleanup("${run_root}" "${scratch_base}")
message(STATUS "mw3physics_pair passed: ${inv_counter} isolated runs (clock + 2 interaction schedules + 6 work cases); 3 negative controls rejected")
