# Copyright (c) 2026 Adam G. Sweeney <agsweeney@gmail.com>
# SPDX-License-Identifier: BSD-3-Clause

add_executable(test_vm test_vm.c)
target_link_libraries(test_vm PRIVATE mplc_runtime mplc_hal_generic)
target_include_directories(test_vm PRIVATE
    ${CMAKE_SOURCE_DIR}/runtime/include
    ${CMAKE_SOURCE_DIR}/schema
    ${CMAKE_SOURCE_DIR}/platforms/generic
)

add_executable(test_runtime_e2e test_runtime_e2e.c)
target_link_libraries(test_runtime_e2e PRIVATE mplc_runtime mplc_hal_generic)
target_include_directories(test_runtime_e2e PRIVATE
    ${CMAKE_SOURCE_DIR}/runtime/include
    ${CMAKE_SOURCE_DIR}/schema
    ${CMAKE_SOURCE_DIR}/platforms/generic
)

add_executable(test_blink_package test_blink_package.c)
target_link_libraries(test_blink_package PRIVATE mplc_runtime mplc_hal_generic)
target_include_directories(test_blink_package PRIVATE
    ${CMAKE_SOURCE_DIR}/runtime/include
    ${CMAKE_SOURCE_DIR}/schema
    ${CMAKE_SOURCE_DIR}/platforms/generic
)

add_executable(test_dips_to_leds_package test_dips_to_leds_package.c)
target_link_libraries(test_dips_to_leds_package PRIVATE mplc_runtime mplc_hal_generic)
target_include_directories(test_dips_to_leds_package PRIVATE
    ${CMAKE_SOURCE_DIR}/runtime/include
    ${CMAKE_SOURCE_DIR}/schema
    ${CMAKE_SOURCE_DIR}/platforms/generic
)

add_executable(test_motion test_motion.c)
target_link_libraries(test_motion PRIVATE mplc_runtime mplc_hal_generic)
target_include_directories(test_motion PRIVATE
    ${CMAKE_SOURCE_DIR}/runtime/include
    ${CMAKE_SOURCE_DIR}/schema
    ${CMAKE_SOURCE_DIR}/hal/include
)

add_test(NAME motion COMMAND test_motion)

add_test(NAME dips_to_leds_package_compile COMMAND ${CMAKE_COMMAND}
    -D MPLC=$<TARGET_FILE:mplc>
    -D SRC=${CMAKE_SOURCE_DIR}/platforms/netburner/mod54415/mod_dev70_dips_to_leds.st
    -D OUT=${CMAKE_BINARY_DIR}/tests/mod_dev70_dips_to_leds.mplc
    -P ${CMAKE_SOURCE_DIR}/tests/compiler/run_compile.cmake
)
add_test(NAME dips_to_leds_package COMMAND test_dips_to_leds_package
    ${CMAKE_BINARY_DIR}/tests/mod_dev70_dips_to_leds.mplc)
set_tests_properties(dips_to_leds_package PROPERTIES DEPENDS dips_to_leds_package_compile)

add_executable(test_ld_led8_package test_ld_led8_package.c)
target_link_libraries(test_ld_led8_package PRIVATE mplc_runtime mplc_hal_generic)
target_include_directories(test_ld_led8_package PRIVATE
    ${CMAKE_SOURCE_DIR}/runtime/include
    ${CMAKE_SOURCE_DIR}/schema
    ${CMAKE_SOURCE_DIR}/platforms/generic
)
target_compile_definitions(test_ld_led8_package PRIVATE
    TEST_LD_LED8_PKG="${CMAKE_BINARY_DIR}/tests/sample_ld_led8.mplc")

add_test(NAME ld_led8_package_compile COMMAND ${CMAKE_COMMAND}
    -D MPLC=$<TARGET_FILE:mplc>
    -D SRC=${CMAKE_SOURCE_DIR}/tests/compiler/sample_ld_led8.xml
    -D OUT=${CMAKE_BINARY_DIR}/tests/sample_ld_led8.mplc
    -P ${CMAKE_SOURCE_DIR}/tests/compiler/run_compile.cmake
)
add_test(NAME ld_led8_package COMMAND test_ld_led8_package)
set_tests_properties(ld_led8_package PROPERTIES DEPENDS ld_led8_package_compile)

add_executable(test_ld_ton_delay test_ld_ton_delay.c)
target_link_libraries(test_ld_ton_delay PRIVATE mplc_runtime mplc_hal_generic)
target_include_directories(test_ld_ton_delay PRIVATE
    ${CMAKE_SOURCE_DIR}/runtime/include
    ${CMAKE_SOURCE_DIR}/schema
    ${CMAKE_SOURCE_DIR}/platforms/generic
)
target_compile_definitions(test_ld_ton_delay PRIVATE
    TEST_LD_TON_PKG="${CMAKE_BINARY_DIR}/tests/sample_ld_ton5s.mplc")

add_test(NAME ld_ton_delay_compile COMMAND ${CMAKE_COMMAND}
    -D MPLC=$<TARGET_FILE:mplc>
    -D SRC=${CMAKE_SOURCE_DIR}/tests/compiler/sample_ld_ton5s.xml
    -D OUT=${CMAKE_BINARY_DIR}/tests/sample_ld_ton5s.mplc
    -P ${CMAKE_SOURCE_DIR}/tests/compiler/run_compile.cmake
)
add_test(NAME ld_ton_delay COMMAND test_ld_ton_delay)
set_tests_properties(ld_ton_delay PROPERTIES DEPENDS ld_ton_delay_compile)

add_executable(test_ld_set_reset test_ld_set_reset.c)
target_link_libraries(test_ld_set_reset PRIVATE mplc_runtime mplc_hal_generic)
target_include_directories(test_ld_set_reset PRIVATE
    ${CMAKE_SOURCE_DIR}/runtime/include
    ${CMAKE_SOURCE_DIR}/schema
    ${CMAKE_SOURCE_DIR}/platforms/generic
)

add_test(NAME ld_set_reset_compile COMMAND ${CMAKE_COMMAND}
    -D MPLC=$<TARGET_FILE:mplc>
    -D SRC=${CMAKE_SOURCE_DIR}/tests/compiler/sample_ld_set_reset.xml
    -D OUT=${CMAKE_BINARY_DIR}/tests/sample_ld_set_reset.mplc
    -P ${CMAKE_SOURCE_DIR}/tests/compiler/run_compile.cmake
)
add_test(NAME ld_set_reset COMMAND test_ld_set_reset ${CMAKE_BINARY_DIR}/tests/sample_ld_set_reset.mplc)
set_tests_properties(ld_set_reset PROPERTIES DEPENDS ld_set_reset_compile)

add_executable(test_ld_ton_set_reset test_ld_ton_set_reset.c)
target_link_libraries(test_ld_ton_set_reset PRIVATE mplc_runtime mplc_hal_generic)
target_include_directories(test_ld_ton_set_reset PRIVATE
    ${CMAKE_SOURCE_DIR}/runtime/include
    ${CMAKE_SOURCE_DIR}/schema
    ${CMAKE_SOURCE_DIR}/platforms/generic
)
target_compile_definitions(test_ld_ton_set_reset PRIVATE
    TEST_LD_TON_SET_RESET_PKG="${CMAKE_BINARY_DIR}/tests/sample_ld_ton_set_reset.mplc")

add_test(NAME ld_ton_set_reset_compile COMMAND ${CMAKE_COMMAND}
    -D MPLC=$<TARGET_FILE:mplc>
    -D SRC=${CMAKE_SOURCE_DIR}/tests/compiler/sample_ld_ton_set_reset.xml
    -D OUT=${CMAKE_BINARY_DIR}/tests/sample_ld_ton_set_reset.mplc
    -P ${CMAKE_SOURCE_DIR}/tests/compiler/run_compile.cmake
)
add_test(NAME ld_ton_set_reset COMMAND test_ld_ton_set_reset)
set_tests_properties(ld_ton_set_reset PROPERTIES DEPENDS ld_ton_set_reset_compile)

add_executable(test_ld_ton_cold_start test_ld_ton_cold_start.c)
target_link_libraries(test_ld_ton_cold_start PRIVATE mplc_runtime mplc_hal_generic)
target_include_directories(test_ld_ton_cold_start PRIVATE
    ${CMAKE_SOURCE_DIR}/runtime/include
    ${CMAKE_SOURCE_DIR}/schema
    ${CMAKE_SOURCE_DIR}/platforms/generic
)
target_compile_definitions(test_ld_ton_cold_start PRIVATE
    TEST_LD_TON_COLD_START_PKG="${CMAKE_BINARY_DIR}/tests/sample_ld_ton_set_reset.mplc")

add_test(NAME ld_ton_cold_start COMMAND test_ld_ton_cold_start)
set_tests_properties(ld_ton_cold_start PROPERTIES DEPENDS ld_ton_set_reset_compile)

function(mplc_add_ld_runtime_test target src pkg_var sample)
    add_executable(${target} ${src})
    target_link_libraries(${target} PRIVATE mplc_runtime mplc_hal_generic)
    target_include_directories(${target} PRIVATE
        ${CMAKE_SOURCE_DIR}/runtime/include
        ${CMAKE_SOURCE_DIR}/schema
        ${CMAKE_SOURCE_DIR}/platforms/generic
    )
    target_compile_definitions(${target} PRIVATE
        ${pkg_var}="${CMAKE_BINARY_DIR}/tests/${sample}.mplc")
    add_test(NAME ${target}_compile COMMAND ${CMAKE_COMMAND}
        -D MPLC=$<TARGET_FILE:mplc>
        -D SRC=${CMAKE_SOURCE_DIR}/tests/compiler/${sample}.xml
        -D OUT=${CMAKE_BINARY_DIR}/tests/${sample}.mplc
        -P ${CMAKE_SOURCE_DIR}/tests/compiler/run_compile.cmake
    )
    add_test(NAME ${target} COMMAND ${target})
    set_tests_properties(${target} PROPERTIES DEPENDS ${target}_compile)
endfunction()

mplc_add_ld_runtime_test(test_ld_pn_edge test_ld_pn_edge.c
    TEST_LD_PN_EDGE_PKG sample_ld_pn_edge)
mplc_add_ld_runtime_test(test_ld_jump test_ld_jump.c
    TEST_LD_JUMP_PKG sample_ld_jump)
mplc_add_ld_runtime_test(test_ld_en_eno test_ld_en_eno.c
    TEST_LD_EN_ENO_PKG sample_ld_en_eno)

add_executable(test_st_iec_suite test_st_iec_suite.c)
target_link_libraries(test_st_iec_suite PRIVATE mplc_runtime mplc_hal_generic)
target_include_directories(test_st_iec_suite PRIVATE
    ${CMAKE_SOURCE_DIR}/runtime/include
    ${CMAKE_SOURCE_DIR}/schema
    ${CMAKE_SOURCE_DIR}/platforms/generic
)
target_compile_definitions(test_st_iec_suite PRIVATE
    TEST_ST_IEC_SUITE_PKG="${CMAKE_BINARY_DIR}/tests/st_iec_suite.mplc")

add_test(NAME st_iec_suite COMMAND test_st_iec_suite)
set_tests_properties(st_iec_suite PROPERTIES DEPENDS compiler_st_iec_suite)

add_executable(test_st_retain test_st_retain.c)
target_link_libraries(test_st_retain PRIVATE mplc_runtime mplc_hal_generic)
target_include_directories(test_st_retain PRIVATE
    ${CMAKE_SOURCE_DIR}/runtime/include
    ${CMAKE_SOURCE_DIR}/schema
    ${CMAKE_SOURCE_DIR}/platforms/generic
)
target_compile_definitions(test_st_retain PRIVATE
    TEST_ST_RETAIN_PKG="${CMAKE_BINARY_DIR}/tests/st_retain.mplc")

add_test(NAME st_retain COMMAND test_st_retain)
set_tests_properties(st_retain PROPERTIES DEPENDS compiler_st_retain)

add_executable(test_ld_branch_ton_or test_ld_branch_ton_or.c)
target_link_libraries(test_ld_branch_ton_or PRIVATE mplc_runtime mplc_hal_generic)
target_include_directories(test_ld_branch_ton_or PRIVATE
    ${CMAKE_SOURCE_DIR}/runtime/include
    ${CMAKE_SOURCE_DIR}/schema
    ${CMAKE_SOURCE_DIR}/platforms/generic
)
target_compile_definitions(test_ld_branch_ton_or PRIVATE
    TEST_LD_BRANCH_TON_OR_PKG="${CMAKE_BINARY_DIR}/tests/sample_ld_branch_ton_or.mplc")

add_test(NAME ld_branch_ton_or_compile COMMAND ${CMAKE_COMMAND}
    -D MPLC=$<TARGET_FILE:mplc>
    -D SRC=${CMAKE_SOURCE_DIR}/tests/compiler/sample_ld_branch_ton_or.xml
    -D OUT=${CMAKE_BINARY_DIR}/tests/sample_ld_branch_ton_or.mplc
    -P ${CMAKE_SOURCE_DIR}/tests/compiler/run_compile.cmake
)
add_test(NAME ld_branch_ton_or COMMAND test_ld_branch_ton_or)
set_tests_properties(ld_branch_ton_or PROPERTIES DEPENDS ld_branch_ton_or_compile)

# Instruction budgets and reload safety.
add_executable(test_runtime_limits test_runtime_limits.c)
target_link_libraries(test_runtime_limits PRIVATE mplc_runtime mplc_hal_generic)
target_include_directories(test_runtime_limits PRIVATE ${CMAKE_SOURCE_DIR}/platforms/generic)
add_test(NAME runtime_limits COMMAND test_runtime_limits)
set_tests_properties(runtime_limits PROPERTIES TIMEOUT 60)

# The same limits on real compiler output.
foreach(sample st_runaway_main st_runaway_nested)
    add_test(NAME ${sample}_compile COMMAND ${CMAKE_COMMAND}
        -D MPLC=$<TARGET_FILE:mplc>
        -D SRC=${CMAKE_SOURCE_DIR}/tests/compiler/${sample}.st
        -D OUT=${CMAKE_BINARY_DIR}/tests/${sample}.mplc
        -P ${CMAKE_SOURCE_DIR}/tests/compiler/run_compile.cmake)
endforeach()
add_test(NAME runaway_main COMMAND test_runtime_limits runaway ${CMAKE_BINARY_DIR}/tests/st_runaway_main.mplc)
add_test(NAME runaway_nested COMMAND test_runtime_limits runaway ${CMAKE_BINARY_DIR}/tests/st_runaway_nested.mplc)
set_tests_properties(runaway_main PROPERTIES DEPENDS st_runaway_main_compile TIMEOUT 20)
set_tests_properties(runaway_nested PROPERTIES DEPENDS st_runaway_nested_compile TIMEOUT 20)

# Names and source locations; also proves the package does not depend on them.
add_executable(test_manifest ${CMAKE_SOURCE_DIR}/tests/compiler/test_manifest.c)
target_link_libraries(test_manifest PRIVATE mplc_compiler)
function(manifest_test name source)
    add_test(NAME manifest_${name} COMMAND test_manifest
        ${CMAKE_SOURCE_DIR}/tests/compiler/${source} ${CMAKE_BINARY_DIR}/tests/manifest_${name} ${ARGN})
endfunction()
manifest_test(ladder sample_ld_ton5s.xml
    "\"name\": \"Input\", \"type\": \"BOOL\", \"scalar\": true, \"storage\": \"data\", \"offset\": 0, \"size\": 1, \"direction\": \"input\", \"channel\": 0, \"line\": 11"
    "\"id\": 2, \"kind\": \"block\", \"name\": \"TON\", \"rung\": 1, \"line\": 15"
    ", 14, 1" ", 15, 2" ", 18, 3")
manifest_test(ladder_branch sample_ld_branch_ton_or.xml)
manifest_test(ladder_edge sample_ld_pn_edge.xml)
manifest_test(ladder_en_eno sample_ld_en_eno.xml)
manifest_test(ladder_jump sample_ld_jump.xml)
manifest_test(nested st_runaway_nested.st
    "\"scope\": \"Main\", \"name\": \"o.i.v\", \"type\": \"DINT\", \"scalar\": true, \"storage\": \"data\""
    "\"scope\": \"Inner\", \"name\": \"v\", \"type\": \"DINT\", \"scalar\": true, \"storage\": \"instance\""
    ", 13, 0")
manifest_test(iec_suite st_iec_suite.st)
manifest_test(features st_features.st)
