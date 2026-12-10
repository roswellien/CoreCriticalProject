function(check_cli expected_status expected_stderr)
  execute_process(COMMAND "${MW3}" ${ARGN} TIMEOUT 10
                  RESULT_VARIABLE status ERROR_VARIABLE stderr)
  if(NOT status STREQUAL "${expected_status}" OR NOT stderr MATCHES "${expected_stderr}")
    message(FATAL_ERROR "Unexpected result for ${ARGN} (exit ${status}): ${stderr}")
  endif()
endfunction()

set(sun_test_diagnostic "--cc-sun-test requires STRENGTH AMBIENT DISC_DEGREES")
check_cli(2 "${sun_test_diagnostic}" --cc-sun-test)
check_cli(2 "${sun_test_diagnostic}" --cc-sun-test 1)
check_cli(2 "${sun_test_diagnostic}" --cc-sun-test 1 0.5)
check_cli(2 "${sun_test_diagnostic}" --cc-sun-test --mission c1m2 ignored)
check_cli(2 "${sun_test_diagnostic}" --cc-sun-test 1 --mission c1m2)
check_cli(2 "${sun_test_diagnostic}" --cc-sun-test 1 0.5 --mission c1m2)
check_cli(2 "${sun_test_diagnostic}" --cc-sun-test nan 0.5 1 --check-mech-source unused)
check_cli(2 "${sun_test_diagnostic}" --cc-sun-test 1 1.01 1 --check-mech-source unused)
check_cli(2 "${sun_test_diagnostic}" --cc-sun-test 1 0.5 0.009 --check-mech-source unused)

# The mech-source command reaches its own install check without starting SDL.
check_cli(1 "mech-source-v1: --install STOCK is required"
          --cc-vulkan --cc-sun-test -0 -0 -0 --check-mech-source unused)
check_cli(1 "mech-source-v1: --install STOCK is required"
          --cc-vulkan --cc-sun-test 4 1 0.01 --check-mech-source unused)
