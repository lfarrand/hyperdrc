add_executable(hd_tests
  test_sexpr.cpp
  test_numbers.cpp
  test_scan.cpp
  test_file_text.cpp
  test_geometry.cpp
  test_polygon.cpp
  test_pad.cpp
  test_board.cpp
  test_rules.cpp
  test_json.cpp
  test_project.cpp
  test_dru.cpp
  test_constraints.cpp
  test_margins.cpp
  test_drc.cpp
  test_drc_pads.cpp
  test_kicad_int.cpp
  test_kicad_arc.cpp
  test_kicad_collide.cpp
  test_exclusions.cpp
  test_drc_zones.cpp
  test_areas.cpp
  test_drc_areas.cpp
  test_drc_creepage.cpp
  test_kicad_creep.cpp
  test_kicad_ties.cpp
  test_track_checks.cpp
  test_creepage.cpp
  test_report.cpp
  test_sarif.cpp
  test_kicad_report.cpp
  test_cli.cpp
  test_severity.cpp
  test_baseline.cpp
  test_timing.cpp
  test_fuzz.cpp
  test_sexpr_mutator.cpp
)
target_link_libraries(hd_tests PRIVATE hd_core Catch2::Catch2WithMain)
target_include_directories(hd_tests PRIVATE ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/fuzz)
target_compile_definitions(hd_tests PRIVATE HD_TEST_TMP="${CMAKE_CURRENT_BINARY_DIR}/tmp" HD_SOURCE_DIR="${CMAKE_SOURCE_DIR}" HD_TEST_KICAD="${CMAKE_CURRENT_SOURCE_DIR}/kicad")
include(Catch)
catch_discover_tests(hd_tests)

find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
  add_test(NAME python_tools COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_tools.py)
  set_tests_properties(python_tools PROPERTIES ENVIRONMENT "HD_BIN=$<TARGET_FILE:hyperdrc>")
  add_test(NAME python_check_severity COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_check_severity.py)
  add_test(NAME python_plugin COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_plugin.py)
  set_tests_properties(python_plugin PROPERTIES ENVIRONMENT "HD_BIN=$<TARGET_FILE:hyperdrc>")
  add_test(NAME python_release_gate COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_release_gate.py)
  add_test(NAME python_kicad_version COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_kicad_version.py)
  add_test(NAME python_kicad_types COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_kicad_types.py)
  add_test(NAME python_kicad_io COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_kicad_io.py)
  add_test(NAME python_parity_fuzz COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_parity_fuzz.py)
  set_tests_properties(python_parity_fuzz PROPERTIES ENVIRONMENT "HD_BIN=$<TARGET_FILE:hyperdrc>")
  add_test(NAME python_compare_builds COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_compare_builds.py)
  set_tests_properties(python_compare_builds PROPERTIES ENVIRONMENT "HD_BIN=$<TARGET_FILE:hyperdrc>")
  add_test(NAME python_old_formats COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_old_formats.py)
  set_tests_properties(python_old_formats PROPERTIES ENVIRONMENT "HD_BIN=$<TARGET_FILE:hyperdrc>")
  add_test(NAME python_stage_compare COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_stage_compare.py)
  set_tests_properties(python_stage_compare PROPERTIES ENVIRONMENT "HD_BIN=$<TARGET_FILE:hyperdrc>")
  add_test(NAME python_board_changes COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_board_changes.py)
  set_tests_properties(python_board_changes PROPERTIES ENVIRONMENT "HD_BIN=$<TARGET_FILE:hyperdrc>")
  add_test(NAME python_bench_history COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_bench_history.py)
  add_test(NAME python_platform_reports COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_platform_reports.py)
  set_tests_properties(python_platform_reports PROPERTIES ENVIRONMENT "HD_BIN=$<TARGET_FILE:hyperdrc>")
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
