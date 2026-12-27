# SPDX-License-Identifier: BSD-3-Clause
#
# Fuzz targets: each fuzz_<name>.cpp defines LLVMFuzzerTestOneInput().
# With ENABLE_FUZZING (clang) each is a libFuzzer binary
# (tests/fuzz/run.sh fuzzes them); without it each is linked with
# driver.cpp, which runs its seeds once. Either way ctest runs the seeds
# in corpus/fuzz_<name>/ (libFuzzer's -runs=0: each once, no fuzzing),
# so a crash once found and added there stays fixed.

# budyk_add_fuzzer(<name> LIBS <lib>...)
function(budyk_add_fuzzer name)
    cmake_parse_arguments(F "" "" "LIBS" ${ARGN})
    if(ENABLE_FUZZING)
        add_executable(${name} ${name}.cpp)
        target_link_options(${name} PRIVATE -fsanitize=fuzzer)
    else()
        add_executable(${name} ${name}.cpp driver.cpp)
    endif()
    target_link_libraries(${name} PRIVATE ${F_LIBS})
    target_include_directories(${name} PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME ${name}_corpus
             COMMAND ${name} -runs=0 ${CMAKE_CURRENT_SOURCE_DIR}/corpus/${name})
endfunction()

budyk_add_fuzzer(fuzz_http_request  LIBS budyk_web budyk_core)
budyk_add_fuzzer(fuzz_json          LIBS budyk_web budyk_core)
budyk_add_fuzzer(fuzz_codec         LIBS budyk_storage budyk_web budyk_core)
budyk_add_fuzzer(fuzz_tui           LIBS budyk_tui budyk_core)
budyk_add_fuzzer(fuzz_alert         LIBS budyk_rules budyk_core)
budyk_add_fuzzer(fuzz_config        LIBS budyk_config budyk_scheduler budyk_core)
budyk_add_fuzzer(fuzz_router        LIBS budyk_app)
budyk_add_fuzzer(fuzz_ws_frames     LIBS budyk_web budyk_core)
budyk_add_fuzzer(fuzz_ring          LIBS budyk_storage budyk_core)
budyk_add_fuzzer(fuzz_detail        LIBS budyk_ai budyk_storage budyk_core)
budyk_add_fuzzer(fuzz_rules_yaml    LIBS budyk_rules budyk_core)
budyk_add_fuzzer(fuzz_rules_lua     LIBS budyk_rules budyk_core)
budyk_add_fuzzer(fuzz_state         LIBS budyk_rules budyk_web budyk_core)
budyk_add_fuzzer(fuzz_racct         LIBS budyk_collector budyk_core)
budyk_add_fuzzer(fuzz_gpu           LIBS budyk_app)
budyk_add_fuzzer(fuzz_zpool         LIBS budyk_app)
if(ENABLE_LLM)
    budyk_add_fuzzer(fuzz_llm_reply LIBS budyk_ai budyk_rules budyk_core)
endif()
if(BUDYK_PLATFORM STREQUAL "linux")
    budyk_add_fuzzer(fuzz_linux_parsers LIBS budyk_collector budyk_core)
endif()
