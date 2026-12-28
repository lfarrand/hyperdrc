cmake_minimum_required(VERSION 3.20)
project(hyperdrc VERSION 0.1.0 DESCRIPTION "HyperDRC: high-performance design rule checking for KiCad" LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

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
add_library(hd_clipper2 OBJECT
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
set_target_properties(hd_clipper2 PROPERTIES
  POSITION_INDEPENDENT_CODE ON
  CXX_VISIBILITY_PRESET hidden
  VISIBILITY_INLINES_HIDDEN ON
)

find_package(Threads REQUIRED)

function(hd_apply_warnings target)
  if(MSVC)
    target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8)
    target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS _USE_MATH_DEFINES)
    if(HD_WERROR)
      target_compile_options(${target} PRIVATE /WX)
    endif()
  else()
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    # No fused multiply-add contraction: ARM compilers contract by default, which changes
    # rounding. Results must be identical on every platform.
    target_compile_options(${target} PRIVATE -ffp-contract=off)
    if(HD_WERROR)
      target_compile_options(${target} PRIVATE -Werror)
    endif()
  endif()
endfunction()

add_library(hd_core_obj OBJECT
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
  src/graphic.cpp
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
  src/creepage.cpp
  src/report.cpp
  src/kicad_report.cpp
  src/check_runner.cpp
  src/cli.cpp
)
target_include_directories(hd_core_obj PUBLIC include PRIVATE src)
target_include_directories(hd_core_obj SYSTEM PRIVATE ${clipper_dir}/include)
set_target_properties(hd_core_obj PROPERTIES
  POSITION_INDEPENDENT_CODE ON
  CXX_VISIBILITY_PRESET hidden
  VISIBILITY_INLINES_HIDDEN ON
)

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
  target_link_libraries(hd_core_obj PRIVATE ${hd_font_libs})
  target_compile_definitions(hd_core_obj PRIVATE HD_HAS_OUTLINE_FONTS=1)
endif()

if(MSVC)
  # Keep the new module strict even while item 119 tracks older MSVC warnings.
  set_source_files_properties(src/polyset.cpp PROPERTIES COMPILE_OPTIONS "/WX;/fp:precise")
endif()
hd_apply_warnings(hd_core_obj)

# The coverage gate needs counters even for modules that only the tests use.
# A static archive would leave polyset.cpp and capi.cpp out of the checker.
if(NOT WIN32)
  # Share one compiled capi.cpp object between the static and shared C API
  # libraries so coverage builds only emit one capi.cpp.gcno.
  add_library(hd_capi_obj OBJECT src/capi.cpp)
  target_include_directories(hd_capi_obj PUBLIC include PRIVATE src)
  target_compile_definitions(hd_capi_obj PRIVATE HD_CAPI_EXPORTS)
  set_target_properties(hd_capi_obj PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
  )
  hd_apply_warnings(hd_capi_obj)
endif()

if(HD_COVERAGE)
  add_library(hd_core INTERFACE)
  target_sources(hd_core INTERFACE $<TARGET_OBJECTS:hd_core_obj> $<TARGET_OBJECTS:hd_clipper2>)
  if(TARGET hd_capi_obj)
    target_sources(hd_core INTERFACE $<TARGET_OBJECTS:hd_capi_obj>)
  endif()
  target_include_directories(hd_core INTERFACE include src)
  target_link_libraries(hd_core INTERFACE Threads::Threads)
else()
  add_library(hd_core STATIC $<TARGET_OBJECTS:hd_core_obj> $<TARGET_OBJECTS:hd_clipper2>)
  target_include_directories(hd_core PUBLIC include PRIVATE src)
  target_link_libraries(hd_core PUBLIC Threads::Threads)
endif()

# Self-contained C API libraries: static (libhyperdrc.a / hyperdrc_static.lib)
# and shared (libhyperdrc.so / libhyperdrc.dylib / libhyperdrc.dll).
if(TARGET hd_capi_obj)
  set(hd_capi_src $<TARGET_OBJECTS:hd_capi_obj>)
else()
  set(hd_capi_src src/capi.cpp)
endif()

add_library(hd_capi_static STATIC ${hd_capi_src} $<TARGET_OBJECTS:hd_core_obj> $<TARGET_OBJECTS:hd_clipper2>)
target_include_directories(hd_capi_static PUBLIC include PRIVATE src)
target_link_libraries(hd_capi_static PUBLIC Threads::Threads)
target_compile_definitions(hd_capi_static PUBLIC HD_CAPI_STATIC)
set_target_properties(hd_capi_static PROPERTIES
  LINKER_LANGUAGE CXX
  POSITION_INDEPENDENT_CODE ON
  CXX_VISIBILITY_PRESET hidden
  VISIBILITY_INLINES_HIDDEN ON
)
if(WIN32)
  set_target_properties(hd_capi_static PROPERTIES OUTPUT_NAME hyperdrc_static)
  hd_apply_warnings(hd_capi_static)
else()
  set_target_properties(hd_capi_static PROPERTIES OUTPUT_NAME hyperdrc)
endif()

if(NOT HD_FUZZ)
  add_library(hd_capi SHARED ${hd_capi_src} $<TARGET_OBJECTS:hd_core_obj> $<TARGET_OBJECTS:hd_clipper2>)
  target_include_directories(hd_capi PUBLIC include PRIVATE src)
  target_link_libraries(hd_capi PRIVATE Threads::Threads)
  set_target_properties(hd_capi PROPERTIES
    LINKER_LANGUAGE CXX
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
    VERSION ${PROJECT_VERSION}
    SOVERSION ${PROJECT_VERSION_MAJOR}
  )
  if(WIN32)
    target_compile_definitions(hd_capi PRIVATE HD_CAPI_EXPORTS)
    set_target_properties(hd_capi PROPERTIES OUTPUT_NAME libhyperdrc)
    hd_apply_warnings(hd_capi)
  else()
    set_target_properties(hd_capi PROPERTIES OUTPUT_NAME hyperdrc)
  endif()
endif()

if(HD_OUTLINE_FONTS)
  # All three libraries use the same core objects. hd_core is an interface
  # library in coverage builds, so its consumers must link the font libraries.
  target_link_libraries(hd_core INTERFACE ${hd_font_libs})
  target_compile_definitions(hd_core INTERFACE HD_HAS_OUTLINE_FONTS=1)
  target_link_libraries(hd_capi_static PUBLIC ${hd_font_libs})
  if(TARGET hd_capi)
    target_link_libraries(hd_capi PRIVATE ${hd_font_libs})
  endif()
endif()

if(HD_COVERAGE AND NOT MSVC)
  # Atomic counters: the checker is multithreaded, and racy counters give gcovr negative hits.
  target_compile_options(hd_core_obj PRIVATE --coverage -O0 -g -fprofile-update=atomic)
  if(TARGET hd_capi_obj)
    target_compile_options(hd_capi_obj PRIVATE --coverage -O0 -g -fprofile-update=atomic)
  else()
    target_compile_options(hd_capi_static PRIVATE --coverage -O0 -g -fprofile-update=atomic)
    if(TARGET hd_capi)
      target_compile_options(hd_capi PRIVATE --coverage -O0 -g -fprofile-update=atomic)
    endif()
  endif()
  target_compile_options(hd_core INTERFACE --coverage -O0 -g -fprofile-update=atomic)
  target_link_options(hd_core INTERFACE --coverage)
  target_link_options(hd_capi_static PUBLIC --coverage)
  if(TARGET hd_capi)
    target_link_options(hd_capi PRIVATE --coverage)
  endif()
endif()

add_executable(hyperdrc src/main.cpp)
target_link_libraries(hyperdrc PRIVATE hd_core)
install(TARGETS hyperdrc hd_capi_static RUNTIME DESTINATION bin ARCHIVE DESTINATION lib)
if(TARGET hd_capi)
  install(TARGETS hd_capi LIBRARY DESTINATION lib ARCHIVE DESTINATION lib RUNTIME DESTINATION bin)
endif()
install(FILES include/hd/capi.h DESTINATION include/hd)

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
  set(hd_lto_targets hd_core_obj hd_clipper2 hd_capi_static hyperdrc hd_dump_pads polyset_compare hd_length_probe)
  if(TARGET hd_capi_obj)
    list(APPEND hd_lto_targets hd_capi_obj)
  endif()
  if(NOT HD_COVERAGE)
    list(APPEND hd_lto_targets hd_core)
  endif()
  if(TARGET hd_capi)
    list(APPEND hd_lto_targets hd_capi)
  endif()
  set_property(TARGET ${hd_lto_targets} PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
endif()

if(HD_BUILD_TESTS)
  target_compile_definitions(hd_core_obj PRIVATE HD_RULE_REFERENCE)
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
  target_compile_options(hd_core_obj PRIVATE -fsanitize=fuzzer-no-link,address,undefined)
  if(TARGET hd_capi_obj)
    target_compile_options(hd_capi_obj PRIVATE -fsanitize=fuzzer-no-link,address,undefined)
  else()
    target_compile_options(hd_capi_static PRIVATE -fsanitize=fuzzer-no-link,address,undefined)
  endif()
  if(HD_COVERAGE)
    target_link_options(hd_core INTERFACE -fsanitize=address,undefined)
  else()
    target_link_options(hd_core PUBLIC -fsanitize=address,undefined)
  endif()
  target_link_options(hd_capi_static PUBLIC -fsanitize=address,undefined)
  add_subdirectory(fuzz)
endif()
