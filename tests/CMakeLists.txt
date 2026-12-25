add_executable(hd_tests
  test_sexpr.cpp
  test_geometry.cpp
  test_polygon.cpp
  test_polyset.cpp
  ../tools/polyset/compare.cpp
  test_pad.cpp
  test_graphic.cpp
  test_board.cpp
  test_item_kinds.cpp
  test_rules.cpp
  test_json.cpp
  test_project.cpp
  test_dru.cpp
  test_constraints.cpp
  test_drc.cpp
  test_drc_pads.cpp
  test_kicad_int.cpp
  test_kicad_arc.cpp
  test_drc_zones.cpp
  test_areas.cpp
  test_drc_areas.cpp
  test_drc_creepage.cpp
  test_kicad_creep.cpp
  test_kicad_ties.cpp
  test_track_checks.cpp
  test_text.cpp
  test_silk.cpp
  test_creepage.cpp
  test_report.cpp
  test_cli.cpp
  test_timing.cpp
  test_fuzz.cpp
)
target_link_libraries(hd_tests PRIVATE hd_core Catch2::Catch2WithMain)
target_include_directories(hd_tests PRIVATE ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/tools/polyset ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(hd_tests PRIVATE HD_TEST_TMP="${CMAKE_CURRENT_BINARY_DIR}/tmp")
include(Catch)
catch_discover_tests(hd_tests)

find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
  add_test(NAME python_polyset_compare COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/polyset/test_compare_cli.py $<TARGET_FILE:polyset_compare>)
  add_test(NAME python_kicad_union COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_kicad_union.py)
  add_test(NAME python_tools COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_tools.py)
  set_tests_properties(python_tools PROPERTIES ENVIRONMENT "HD_BIN=$<TARGET_FILE:hyperdrc>")
  add_test(NAME python_plugin COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_plugin.py)
  set_tests_properties(python_plugin PROPERTIES ENVIRONMENT "HD_BIN=$<TARGET_FILE:hyperdrc>")
  add_test(NAME python_release_gate COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_release_gate.py)
  add_test(NAME python_kicad_version COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_kicad_version.py)
  add_test(NAME python_kicad_types COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_kicad_types.py)
  add_test(NAME python_kicad_io COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_kicad_io.py)
  add_test(NAME python_parity_fuzz COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_parity_fuzz.py)
  set_tests_properties(python_parity_fuzz PROPERTIES ENVIRONMENT "HD_BIN=$<TARGET_FILE:hyperdrc>")
  add_test(NAME python_docs COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_docs.py)
  add_test(NAME python_plan_graph COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/python/test_plan_graph.py)
endif()
