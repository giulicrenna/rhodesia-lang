# Runs one regression case and compares its output against the golden file.
#
# Usage:
#   cmake -DEXE=<rhodesia> -DCASE=<file.rho> -DBACKEND=evaluator|vm [-DUPDATE=ON] -P run_case.cmake
#
# <case>.expected        exact stdout (log timestamps read <time>), exit code must be 0
# <case>.expected_error  substring that must appear in stderr (case-insensitive),
#                        exit code must be non-zero
#
# UPDATE=ON rewrites <case>.expected with the output of the selected backend.

foreach(var EXE CASE BACKEND)
    if(NOT DEFINED ${var})
        message(FATAL_ERROR "run_case.cmake: missing -D${var}")
    endif()
endforeach()

get_filename_component(case_dir "${CASE}" DIRECTORY)
get_filename_component(case_name "${CASE}" NAME_WE)
set(expected_file "${case_dir}/${case_name}.expected")
set(expected_error_file "${case_dir}/${case_name}.expected_error")

if(BACKEND STREQUAL "vm")
    set(backend_args "")
elseif(BACKEND STREQUAL "evaluator")
    set(backend_args --eval)
else()
    message(FATAL_ERROR "run_case.cmake: unknown BACKEND '${BACKEND}'")
endif()

execute_process(
    COMMAND "${EXE}" ${backend_args} "${CASE}"
    WORKING_DIRECTORY "${case_dir}"
    OUTPUT_VARIABLE actual_out
    ERROR_VARIABLE actual_err
    RESULT_VARIABLE exit_code
    ENCODING NONE  # compare the bytes; Windows would otherwise recode them
    TIMEOUT 30
)

# Golden files are stored with LF; Windows builds print CRLF.
string(REPLACE "\r\n" "\n" actual_out "${actual_out}")
string(REPLACE "\r\n" "\n" actual_err "${actual_err}")
set(digits2 "[0-9][0-9]")
string(REGEX REPLACE "${digits2}${digits2}-${digits2}-${digits2} ${digits2}:${digits2}:${digits2}"
       "<time>" actual_out "${actual_out}")

if(UPDATE)
    if(EXISTS "${expected_error_file}")
        message(STATUS "Skipping ${case_name}: error cases are written by hand")
        return()
    endif()
    file(WRITE "${expected_file}" "${actual_out}")
    message(STATUS "Updated ${expected_file}")
    return()
endif()

if(EXISTS "${expected_error_file}")
    file(READ "${expected_error_file}" expected_error)
    string(REPLACE "\r\n" "\n" expected_error "${expected_error}")
    string(STRIP "${expected_error}" expected_error)
    string(TOLOWER "${expected_error}" expected_error)
    string(TOLOWER "${actual_err}" actual_err_lower)
    if(exit_code EQUAL 0)
        message(FATAL_ERROR "Expected a failure, but the program exited with 0.\n--- stdout ---\n${actual_out}")
    endif()
    string(FIND "${actual_err_lower}" "${expected_error}" match_pos)
    if(match_pos EQUAL -1)
        message(FATAL_ERROR "stderr does not contain \"${expected_error}\"\n--- stderr ---\n${actual_err}")
    endif()
    return()
endif()

if(NOT EXISTS "${expected_file}")
    message(FATAL_ERROR "Missing ${expected_file}")
endif()

if(NOT exit_code EQUAL 0)
    message(FATAL_ERROR "Exit code ${exit_code}\n--- stderr ---\n${actual_err}\n--- stdout ---\n${actual_out}")
endif()

file(READ "${expected_file}" expected_out)
string(REPLACE "\r\n" "\n" expected_out "${expected_out}")

if(NOT actual_out STREQUAL expected_out)
    message(FATAL_ERROR "Output mismatch\n--- expected ---\n${expected_out}\n--- actual ---\n${actual_out}\n--- stderr ---\n${actual_err}")
endif()
