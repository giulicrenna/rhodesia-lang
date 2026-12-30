# MinGW's std::filesystem goes through junctions, so a careless recursive remove
# deletes what they point to. Everything here stays inside WORK.
#
# Usage: cmake -DEXE=<rhodesia> -DBACKEND=evaluator|vm -DWORK=<dir> -P junction.cmake

set(sandbox "${WORK}/junction_${BACKEND}")
file(REMOVE_RECURSE "${sandbox}")
file(MAKE_DIRECTORY "${sandbox}/tree" "${sandbox}/victim")
file(WRITE "${sandbox}/victim/precious.txt" "keep")
file(TO_NATIVE_PATH "${sandbox}/tree/junction" link)
file(TO_NATIVE_PATH "${sandbox}/victim" target)
execute_process(COMMAND cmd /c mklink /J "${link}" "${target}"
                RESULT_VARIABLE linked OUTPUT_QUIET)
if(NOT linked EQUAL 0)
    message(FATAL_ERROR "cannot create the junction")
endif()

set(backend_args "")
if(BACKEND STREQUAL "evaluator")
    set(backend_args --eval)
endif()
execute_process(
    COMMAND "${EXE}" ${backend_args} "${CMAKE_CURRENT_LIST_DIR}/fixtures/junction.rho"
    WORKING_DIRECTORY "${sandbox}"
    OUTPUT_VARIABLE actual
    ERROR_VARIABLE errors
    RESULT_VARIABLE exit_code
    TIMEOUT 30
)
string(REPLACE "\r\n" "\n" actual "${actual}")
set(expected "true\narr[0]()\narr[1](tree/junction)\n1\narr[1](tree/)\ncopy refused:  1\ntrue\n")

if(NOT EXISTS "${sandbox}/victim/precious.txt")
    message(FATAL_ERROR "the content behind the junction was deleted")
endif()
if(NOT exit_code EQUAL 0 OR NOT actual STREQUAL expected)
    message(FATAL_ERROR "exit ${exit_code}\n--- expected ---\n${expected}--- actual ---\n${actual}${errors}")
endif()
file(REMOVE_RECURSE "${sandbox}")
