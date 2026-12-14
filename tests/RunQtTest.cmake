# Runs one Qt Test executable (TEST_EXE) with its log in TEST_LOG, prints the
# log, and passes only if Qt Test reached its own summary with nothing failed.
# The exit code alone is not enough: some plugins end the process with
# exit(0) on a fatal error, which would otherwise look like a pass.
# The gate (tools/verify.ps1) may run only the test functions a change
# touches: GIGCHAIN_TEST_FUNCTIONS_<program> lists them (`a;b`). Unset (CI,
# a plain ctest run): every function.
get_filename_component(program "${TEST_EXE}" NAME_WE)
set(functions "$ENV{GIGCHAIN_TEST_FUNCTIONS_${program}}")
execute_process(COMMAND "${TEST_EXE}" ${functions} -o "${TEST_LOG},txt" RESULT_VARIABLE code)
set(log "")
if(EXISTS "${TEST_LOG}")
    file(READ "${TEST_LOG}" log)
    message("${log}")
endif()
if(NOT log MATCHES "Totals: [0-9]+ passed, 0 failed")
    message(FATAL_ERROR "${TEST_EXE} stopped before its summary or had failures (exit code ${code}). "
                        "If the log ends mid-test, something ended the process (for example a plugin's fatal error).")
endif()
if(NOT code EQUAL 0)
    message(FATAL_ERROR "${TEST_EXE} exited with code ${code}")
endif()
