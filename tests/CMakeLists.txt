add_executable(hd_tests
  test_sexpr.cpp
  test_numbers.cpp
  test_scan.cpp
  test_file_text.cpp
  test_geometry.cpp
  test_polygon.cpp
  test_polyset.cpp
  test_curves.cpp
  test_sliver.cpp
  ../tools/polyset/compare.cpp
  test_pad.cpp
  test_graphic.cpp
  test_machining.cpp
  test_board.cpp
  test_item_kinds.cpp
  test_rules.cpp
  test_kicad_text.cpp
  test_netlist.cpp
  test_schematic_parity.cpp
  test_json.cpp
  test_project.cpp
  test_dru.cpp
  test_constraints.cpp
  test_margins.cpp
  test_checks.cpp
  test_connectivity.cpp
  test_length.cpp
  test_tuning.cpp
  test_dangling.cpp
  test_drc.cpp
  test_drc_pads.cpp
  test_via_centre.cpp
  test_kicad_arc.cpp
  test_kicad_collide.cpp
  test_exclusions.cpp
  test_kicad_poly.cpp
  test_padstack.cpp
  test_kicad_arc_collide.cpp
  test_drc_zones.cpp
  test_areas.cpp
  test_courtyard.cpp
  test_drc_areas.cpp
  test_drc_assertions.cpp
  test_disabled_layers.cpp
  test_drc_courtyards.cpp
  test_drc_creepage.cpp
  test_kicad_creep.cpp
  test_kicad_groove.cpp
  test_zone_outline.cpp
  test_kicad_ties.cpp
  test_track_checks.cpp
  test_connection_width.cpp
  test_kicad_shapes.cpp
  test_outline.cpp
  test_via_count.cpp
  test_diffpair.cpp
  test_text.cpp
  test_creepage.cpp
  test_report.cpp
  test_limits.cpp
  test_sarif.cpp
  test_kicad_report.cpp
  test_cli.cpp
  test_severity.cpp
  test_baseline.cpp
  test_timing.cpp
  test_fuzz.cpp
  test_sexpr_mutator.cpp
  test_incremental.cpp
)
target_link_libraries(hd_tests PRIVATE hd_core Catch2::Catch2WithMain)
if(HD_LTO)
  set_property(TARGET hd_tests PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
endif()
target_include_directories(hd_tests PRIVATE ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/fuzz ${CMAKE_SOURCE_DIR}/tools/polyset ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(hd_tests PRIVATE HD_TEST_TMP="${CMAKE_CURRENT_BINARY_DIR}/tmp"
                           HD_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
                           HD_TEST_KICAD="${CMAKE_CURRENT_SOURCE_DIR}/kicad")
set_source_files_properties(test_dru.cpp PROPERTIES COMPILE_DEFINITIONS HD_ROOT="${CMAKE_SOURCE_DIR}")
include(Catch)
catch_discover_tests(hd_tests)

# Pure C tests for include/hd/capi.h: C99 against static lib, C11 against shared lib.
add_executable(test_capi_static test_capi.c)
target_link_libraries(test_capi_static PRIVATE hd_capi_static Threads::Threads)
set_target_properties(test_capi_static PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
if(MSVC)
  target_compile_options(test_capi_static PRIVATE /W4)
  target_compile_definitions(test_capi_static PRIVATE _CRT_SECURE_NO_WARNINGS)
  if(HD_WERROR)
    target_compile_options(test_capi_static PRIVATE /WX)
  endif()
else()
  target_compile_options(test_capi_static PRIVATE -Wall -Wextra -Wpedantic -Wstrict-prototypes)
  if(HD_WERROR)
    target_compile_options(test_capi_static PRIVATE -Werror)
  endif()
endif()
add_test(NAME capi_static COMMAND test_capi_static)
set_tests_properties(capi_static PROPERTIES
  ENVIRONMENT "HD_CLI_BIN=$<TARGET_FILE:hyperdrc>;HD_FIXTURE_DIR=${CMAKE_SOURCE_DIR}/tests/kicad"
)

if(TARGET hd_capi)
  add_executable(test_capi_shared test_capi.c)
  target_link_libraries(test_capi_shared PRIVATE hd_capi Threads::Threads)
  set_target_properties(test_capi_shared PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
  if(MSVC)
    target_compile_options(test_capi_shared PRIVATE /W4)
    target_compile_definitions(test_capi_shared PRIVATE _CRT_SECURE_NO_WARNINGS)
    if(HD_WERROR)
      target_compile_options(test_capi_shared PRIVATE /WX)
    endif()
  else()
    target_compile_options(test_capi_shared PRIVATE -Wall -Wextra -Wpedantic -Wstrict-prototypes)
    if(HD_WERROR)
      target_compile_options(test_capi_shared PRIVATE -Werror)
    endif()
  endif()
  if(WIN32)
    add_custom_command(TARGET test_capi_shared POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:hd_capi> $<TARGET_FILE_DIR:test_capi_shared>)
  endif()
  add_test(NAME capi_shared COMMAND test_capi_shared)
  set_tests_properties(capi_shared PROPERTIES
    ENVIRONMENT "HD_CLI_BIN=$<TARGET_FILE:hyperdrc>;HD_FIXTURE_DIR=${CMAKE_SOURCE_DIR}/tests/kicad"
  )
endif()

find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
  add_test(NAME python_polyset_compare COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/polyset/test_compare_cli.py $<TARGET_FILE:polyset_compare>)
  add_test(NAME python_kicad_union COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_kicad_union.py)
  add_test(NAME python_curve_points COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_curve_points.py)
  add_test(NAME python_tools COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_tools.py)
  set_tests_properties(python_tools PROPERTIES ENVIRONMENT "HD_BIN=$<TARGET_FILE:hyperdrc>")
  add_test(NAME python_check_severity COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_check_severity.py)
  add_test(NAME python_plugin COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_plugin.py)
  set_tests_properties(python_plugin PROPERTIES ENVIRONMENT "HD_BIN=$<TARGET_FILE:hyperdrc>")
  add_test(NAME python_check_pcm COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_check_pcm.py)
  set_tests_properties(python_check_pcm PROPERTIES ENVIRONMENT "HD_BIN=$<TARGET_FILE:hyperdrc>")
  add_test(NAME python_ipc_plugin COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_ipc_plugin.py)
  set_tests_properties(python_ipc_plugin PROPERTIES ENVIRONMENT "HD_BIN=$<TARGET_FILE:hyperdrc>")
  add_test(NAME python_ipc_board_timing COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_ipc_board_timing.py)
  set_tests_properties(python_ipc_board_timing PROPERTIES ENVIRONMENT "HD_BIN=$<TARGET_FILE:hyperdrc>")
  add_test(NAME python_background COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_background.py)
  set_tests_properties(python_background PROPERTIES ENVIRONMENT "HD_BIN=$<TARGET_FILE:hyperdrc>")
  add_test(NAME python_release_gate COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_release_gate.py)
  add_test(NAME python_check_release_zip COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_check_release_zip.py)
  set_tests_properties(python_check_release_zip PROPERTIES ENVIRONMENT "HD_BIN=$<TARGET_FILE:hyperdrc>")
  add_test(NAME python_kicad_version COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_kicad_version.py)
  add_test(NAME python_kicad_types COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_kicad_types.py)
  add_test(NAME python_kicad_properties COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_kicad_properties.py)
  add_test(NAME python_kicad_io COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_kicad_io.py)
  add_test(NAME python_parity_fuzz COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_parity_fuzz.py)
  set_tests_properties(python_parity_fuzz PROPERTIES ENVIRONMENT "HD_BIN=$<TARGET_FILE:hyperdrc>")
  add_test(NAME python_compare_builds COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_compare_builds.py)
  set_tests_properties(python_compare_builds PROPERTIES ENVIRONMENT "HD_BIN=$<TARGET_FILE:hyperdrc>")
  add_test(NAME python_old_formats COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_old_formats.py)
  set_tests_properties(python_old_formats PROPERTIES ENVIRONMENT "HD_BIN=$<TARGET_FILE:hyperdrc>")
  add_test(NAME python_stage_compare COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_stage_compare.py)
  set_tests_properties(python_stage_compare PROPERTIES ENVIRONMENT "HD_BIN=$<TARGET_FILE:hyperdrc>")
  add_test(NAME python_thread_sweep COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_thread_sweep.py)
  set_tests_properties(python_thread_sweep PROPERTIES ENVIRONMENT "HD_BIN=$<TARGET_FILE:hyperdrc>")
  add_test(NAME python_board_changes COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_board_changes.py)
  set_tests_properties(python_board_changes PROPERTIES ENVIRONMENT "HD_BIN=$<TARGET_FILE:hyperdrc>")
  add_test(NAME python_bench_history COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_bench_history.py)
  add_test(NAME python_platform_reports COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_platform_reports.py)
  set_tests_properties(python_platform_reports PROPERTIES ENVIRONMENT "HD_BIN=$<TARGET_FILE:hyperdrc>")
  add_test(NAME python_serve COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_serve.py)
  set_tests_properties(python_serve PROPERTIES ENVIRONMENT "HD_BIN=$<TARGET_FILE:hyperdrc>" TIMEOUT 180)
  add_test(NAME python_protocol_schema COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_protocol_schema.py)
  set_tests_properties(python_protocol_schema PROPERTIES ENVIRONMENT "HD_BIN=$<TARGET_FILE:hyperdrc>" TIMEOUT 180)
  add_test(NAME python_edit_bench COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_edit_bench.py)
  set_tests_properties(python_edit_bench PROPERTIES ENVIRONMENT "HD_BIN=$<TARGET_FILE:hyperdrc>" TIMEOUT 180)
  add_test(NAME python_metamorphic COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_metamorphic.py)
  set_tests_properties(python_metamorphic PROPERTIES ENVIRONMENT "HD_BIN=$<TARGET_FILE:hyperdrc>")
  # The 200 seeds of the tests by transformation, in four parts that can run at the same time.
  foreach(seeds 0:50 50:100 100:150 150:200)
    string(REPLACE ":" "_" part ${seeds})
    add_test(NAME python_metamorphic_seeds_${part} COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/metamorphic.py run
             --hyperdrc $<TARGET_FILE:hyperdrc> --seeds ${seeds} --out ${CMAKE_CURRENT_BINARY_DIR}/metamorphic-out)
  endforeach()
  add_test(NAME python_compared_coverage COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_compared_coverage.py)
  add_test(NAME python_corpus COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_corpus.py)
  add_test(NAME python_shrink_board COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_shrink_board.py)
  set_tests_properties(python_shrink_board PROPERTIES ENVIRONMENT "HD_BIN=$<TARGET_FILE:hyperdrc>")
  add_test(NAME python_sarif COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_sarif.py)
  set_tests_properties(python_sarif PROPERTIES ENVIRONMENT "HD_BIN=$<TARGET_FILE:hyperdrc>")
  add_test(NAME python_baseline COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_baseline.py)
  set_tests_properties(python_baseline PROPERTIES ENVIRONMENT "HD_BIN=$<TARGET_FILE:hyperdrc>")
  add_test(NAME python_kicad_report COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_kicad_report.py)
  set_tests_properties(python_kicad_report PROPERTIES ENVIRONMENT "HD_BIN=$<TARGET_FILE:hyperdrc>")
  add_test(NAME python_ci COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_ci.py)
  set_tests_properties(python_ci PROPERTIES ENVIRONMENT "HD_BIN=$<TARGET_FILE:hyperdrc>")
  add_test(NAME python_docs COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_docs.py)
  add_test(NAME python_plan_graph COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_plan_graph.py)
  # The scripts of tests/kicad. These tests do not run KiCad.
  add_test(NAME python_make_boards COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_make_boards.py)
  add_test(NAME python_check_kicad COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_check_kicad.py)
  add_test(NAME python_check_pads COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_check_pads.py)
endif()
