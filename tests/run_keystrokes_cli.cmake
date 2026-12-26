function(run_cli expected_exit expected_message)
    execute_process(
        COMMAND "${CMD}" ${ARGN}
        RESULT_VARIABLE code
        OUTPUT_VARIABLE stdout
        ERROR_VARIABLE stderr
    )
    if(NOT code STREQUAL "${expected_exit}" OR NOT "${stdout}${stderr}" MATCHES "${expected_message}")
        message(FATAL_ERROR "Unexpected result for '${ARGN}': ${code}\n${stdout}\n${stderr}")
    endif()
    set(output "${stdout}" PARENT_SCOPE)
endfunction()

# At 0x100, enable keyboard rows 0 and 6. Poll the arrows, W and Shift, and
# print changes in their combined active-low bits. Require two matching reads
# because the matrix and the modifier are sampled on separate instructions.
execute_process(
    COMMAND "${PYTHON}" -c
        "import sys; from pathlib import Path; Path(sys.argv[1]).write_bytes(bytes.fromhex('3E8A D300 3EBE D303 0EFF DB02 E6E0 47 DB01 E620 0F B0 BA C22301 B9 CA0A01 4F D3ED C30A01 57 C30A01'))"
        "${ROM}"
    COMMAND_ERROR_IS_FATAL ANY
)

run_cli(0 "EXIT at PC=" --rom "${ROM}" --run-cycles 600000
    --keystrokes "[Shift, W]:.04, .03, [AU, AR].02, .01, w, w, W:.01")
string(REGEX MATCHALL "TEST_OUT port=0xED value=0x[0-9A-F]+" reports "${output}")
string(REPLACE "TEST_OUT port=0xED value=0x" "" values "${reports}")
if(NOT values STREQUAL "60;F0;90;F0;70;F0;70;F0;70;F0")
    message(FATAL_ERROR "Unexpected keyboard states: ${values}\n${output}")
endif()
if(NOT output MATCHES "after 6000[01][0-9] cpu_cycles")
    message(FATAL_ERROR "Explicit cycle limit did not control exit:\n${output}")
endif()

run_cli(0 "after 60[01][0-9] cpu_cycles" --rom "${ROM}" --keystrokes ".002")
run_cli(1 "step 2: unknown key 'NOPE'" --keystrokes "W,Nope")
run_cli(1 "step 1: invalid duration" --keystrokes "W:.2x")
run_cli(1 "step 1: missing ']'" --keystrokes "[Shift,W")
run_cli(1 "Required parameter \"keystrokes\"" --keystrokes)
run_cli(1 "failed to load ROM file" --keystrokes "W" --rom "${ROM}.missing")
