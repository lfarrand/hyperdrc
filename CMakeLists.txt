cmake_minimum_required(VERSION 3.20)
project(hyperdrc VERSION 0.1.0 DESCRIPTION "HyperDRC: high-performance design rule checking for KiCad" LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(HD_BUILD_TESTS "Build unit tests (fetches Catch2 if not installed)" ON)
option(HD_COVERAGE "Instrument for coverage (GCC/Clang)" OFF)
option(HD_WERROR "Treat warnings as errors" OFF)
option(HD_LTO "Enable link-time optimisation (LTO)" OFF)
option(HD_FUZZ "Build the libFuzzer harness (Clang only)" OFF)
option(HD_OUTLINE_FONTS "Enable optional FreeType/HarfBuzz/Fontconfig outline font rendering" OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# KiCad 10.0.9 has its own copy of Clipper2 2.0.1. Only use paths with straight edges.
set(clipper_dir third_party/clipper2/Clipper2Lib)
add_library(hd_clipper2 STATIC
  ${clipper_dir}/src/clipper.engine.cpp
  ${clipper_dir}/src/clipper.offset.cpp
)
target_include_directories(hd_clipper2 SYSTEM PUBLIC ${clipper_dir}/include)
# clipper.core.h uses std::back_inserter without including <iterator> (libc++ 23).
if(MSVC)
  target_compile_options(hd_clipper2 PRIVATE /FIiterator /fp:precise /W4 /WX)
else()
  target_compile_options(hd_clipper2 PRIVATE -include iterator -ffp-contract=off)
endif()

# The coverage gate needs counters even for modules that only the tests use.
# A static archive would leave polyset.cpp out of the checker.
if(HD_COVERAGE)
  set(hd_core_type OBJECT)
else()
  set(hd_core_type STATIC)
endif()
add_library(hd_core ${hd_core_type}
  src/file_text.cpp
  src/scan.cpp
  src/sexpr.cpp
  src/geometry.cpp
  src/machining.cpp
  src/board.cpp
  src/input.cpp
  src/item_kinds.cpp
  src/rules.cpp
  src/kicad_text.cpp
  src/netlist.cpp
  src/schematic_parity.cpp
  src/json.cpp
  src/project.cpp
  src/polygon.cpp
  src/polyset.cpp
  src/sliver.cpp
  src/connection_width.cpp
  src/pad.cpp
  src/mask_curves.cpp
  src/graphic.cpp
  src/text.cpp
  src/areas.cpp
  src/assertions.cpp
  src/courtyard.cpp
  src/connectivity.cpp
  src/thermal.cpp
  src/length.cpp
  src/dangling.cpp
  src/diffpair.cpp

  src/via_centre.cpp
  src/kicad_int.cpp
  src/kicad_collide.cpp
  src/kicad_marker.cpp
  src/exclusions.cpp
  src/kicad_arc_collide.cpp
  src/track_checks.cpp
  src/kicad_poly.cpp
  src/padstack.cpp
  src/dru.cpp
  src/constraints.cpp
  src/margins.cpp
  src/checks.cpp
  src/creepage_board.cpp
  src/kicad_arc.cpp
  src/kicad_creep.cpp
  src/kicad_groove.cpp
  src/kicad_shapes.cpp
  src/outline.cpp
  src/zone_outline.cpp
  src/outline_font.cpp
  src/drc.cpp
  src/text_vars.cpp
  src/creepage.cpp
  src/report.cpp
  src/kicad_report.cpp
  src/cli.cpp
)
target_include_directories(hd_core PUBLIC include PRIVATE src)
find_package(Threads REQUIRED)
target_link_libraries(hd_core PUBLIC Threads::Threads PRIVATE hd_clipper2)

if(HD_OUTLINE_FONTS)
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(HD_FREETYPE REQUIRED IMPORTED_TARGET freetype2)
    pkg_check_modules(HD_HARFBUZZ REQUIRED IMPORTED_TARGET harfbuzz)
    pkg_check_modules(HD_FONTCONFIG REQUIRED IMPORTED_TARGET fontconfig)
    set(hd_font_libs
      PkgConfig::HD_FREETYPE
      PkgConfig::HD_HARFBUZZ
      PkgConfig::HD_FONTCONFIG
    )
  else()
    find_package(Freetype REQUIRED)
    find_package(harfbuzz CONFIG REQUIRED)
    find_package(Fontconfig REQUIRED)
    set(hd_font_libs
      Freetype::Freetype
      harfbuzz::harfbuzz
      Fontconfig::Fontconfig
    )
  endif()
  target_link_libraries(hd_core PRIVATE ${hd_font_libs})
  target_compile_definitions(hd_core PUBLIC HD_HAS_OUTLINE_FONTS=1)
endif()

if(MSVC)
  target_compile_options(hd_core PRIVATE /W4 /permissive- /utf-8)
  # Keep the new module strict even while item 119 tracks older MSVC warnings.
  set_source_files_properties(src/polyset.cpp PROPERTIES COMPILE_OPTIONS "/WX;/fp:precise")
  target_compile_definitions(hd_core PRIVATE _CRT_SECURE_NO_WARNINGS _USE_MATH_DEFINES)
  if(HD_WERROR)
    target_compile_options(hd_core PRIVATE /WX)
  endif()
else()
  target_compile_options(hd_core PRIVATE -Wall -Wextra -Wpedantic)
  # No fused multiply-add contraction: ARM compilers contract by default, which changes
  # rounding. Results must be identical on every platform.
  # Consumers also compile inline geometry. The linker may select their
  # EdgeOrder::split instead of the copy compiled in hd_core.
  target_compile_options(hd_core PUBLIC -ffp-contract=off)
  if(HD_WERROR)
    target_compile_options(hd_core PRIVATE -Werror)
  endif()
endif()

if(HD_COVERAGE AND NOT MSVC)
  # Atomic counters: the checker is multithreaded, and racy counters give gcovr negative hits.
  target_compile_options(hd_core PUBLIC --coverage -O0 -g -fprofile-update=atomic)
  target_link_options(hd_core PUBLIC --coverage)
endif()

add_executable(hyperdrc src/main.cpp)
target_link_libraries(hyperdrc PRIVATE hd_core)
install(TARGETS hyperdrc RUNTIME DESTINATION bin)

# Developer tool, not installed: dumps the pads as read (tests/kicad/check_pads.py).
add_executable(hd_dump_pads tools/dump_pads.cpp)
target_link_libraries(hd_dump_pads PRIVATE hd_core)

# The comparison tool uses the same implementation as the checker.
add_executable(polyset_compare tools/polyset/polyset_compare.cpp tools/polyset/compare.cpp)
target_link_libraries(polyset_compare PRIVATE hd_core)
target_include_directories(polyset_compare PRIVATE tests)

# Developer probe for the matched-length calculation (plan item 72).
add_executable(hd_length_probe tests/length/probe.cpp)
target_link_libraries(hd_length_probe PRIVATE hd_core)

if(HD_LTO)
  include(CheckIPOSupported)
  check_ipo_supported(RESULT HD_IPO_SUPPORTED OUTPUT HD_IPO_OUTPUT)
  if(NOT HD_IPO_SUPPORTED)
    message(FATAL_ERROR "HD_LTO=ON requires IPO/LTO support: ${HD_IPO_OUTPUT}")
  endif()
  set_property(TARGET hd_core hyperdrc hd_dump_pads polyset_compare hd_length_probe PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
endif()

if(HD_BUILD_TESTS)
  target_compile_definitions(hd_core PRIVATE HD_RULE_REFERENCE)
  enable_testing()
  find_package(Catch2 3 QUIET)
  if(NOT Catch2_FOUND)
    include(FetchContent)
    FetchContent_Declare(Catch2 GIT_REPOSITORY https://github.com/catchorg/Catch2.git GIT_TAG v3.7.1 GIT_SHALLOW TRUE)
    FetchContent_MakeAvailable(Catch2)
  endif()
  add_subdirectory(tests)
endif()

if(HD_FUZZ)
  if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "HD_FUZZ needs Clang (libFuzzer)")
  endif()
  # The library must be instrumented too, for coverage-guided fuzzing and the sanitizers.
  target_compile_options(hd_clipper2 PRIVATE -fsanitize=fuzzer-no-link,address,undefined)
  target_compile_options(hd_core PRIVATE -fsanitize=fuzzer-no-link,address,undefined)
  target_link_options(hd_core PUBLIC -fsanitize=address,undefined)
  add_subdirectory(fuzz)
endif()
