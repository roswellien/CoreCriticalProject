function(check_cli expected_status expected_stderr)
  execute_process(COMMAND "${MW3}" ${ARGN}
                  RESULT_VARIABLE status ERROR_VARIABLE stderr)
  if(NOT status STREQUAL "${expected_status}")
    message(FATAL_ERROR "Unexpected result for ${ARGN} (exit ${status}): ${stderr}")
  endif()
  foreach(pattern IN LISTS expected_stderr)
    if(NOT stderr MATCHES "${pattern}")
      message(FATAL_ERROR "Missing diagnostic for ${ARGN}: ${stderr}")
    endif()
  endforeach()
endfunction()

# This command exits before opening SDL or reading any game assets when
# --install is absent. Reaching it proves the preceding options parsed.
foreach(value IN ITEMS 0 1)
  check_cli(1 "mech-source-v1: --install STOCK is required"
            --cc-lens-flare "${value}" --check-mech-source unused)
endforeach()
check_cli(2 "--cc-lens-flare supports 0 or 1" --cc-lens-flare 2)
check_cli(2 "--cc-lens-flare supports 0 or 1" --cc-lens-flare)

foreach(value IN ITEMS original modern)
  check_cli(1 "--cc-flare-style is deprecated and ignored;--install STOCK is required"
            --cc-flare-style "${value}" --check-mech-source unused)
endforeach()
check_cli(2 "--cc-flare-style requires a value" --cc-flare-style)
check_cli(2 "--cc-flare-style requires a value" --cc-flare-style --cc-lens-flare 1)
