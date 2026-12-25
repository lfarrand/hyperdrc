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
option(HD_FUZZ "Build the libFuzzer harness (Clang only)" OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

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
  src/board.cpp
  src/rules.cpp
  src/json.cpp
  src/project.cpp
  src/polygon.cpp
  src/pad.cpp
  src/areas.cpp
  src/connectivity.cpp
  src/kicad_int.cpp
  src/kicad_arc.cpp
  src/track_checks.cpp
  src/dru.cpp
  src/constraints.cpp
  src/margins.cpp
  src/creepage_board.cpp
  src/kicad_creep.cpp
  src/drc.cpp
  src/creepage.cpp
  src/report.cpp
  src/check_runner.cpp
  src/cli.cpp
)
target_include_directories(hd_core_obj PUBLIC include PRIVATE src)
set_target_properties(hd_core_obj PROPERTIES
  POSITION_INDEPENDENT_CODE ON
  CXX_VISIBILITY_PRESET hidden
  VISIBILITY_INLINES_HIDDEN ON
)
hd_apply_warnings(hd_core_obj)

add_library(hd_core STATIC $<TARGET_OBJECTS:hd_core_obj>)
target_include_directories(hd_core PUBLIC include PRIVATE src)
target_link_libraries(hd_core PUBLIC Threads::Threads)

# Self-contained C API libraries: static (libhyperdrc.a / hyperdrc_static.lib)
# and shared (libhyperdrc.so / libhyperdrc.dylib / libhyperdrc.dll).
add_library(hd_capi_static STATIC src/capi.cpp $<TARGET_OBJECTS:hd_core_obj>)
target_include_directories(hd_capi_static PUBLIC include PRIVATE src)
target_link_libraries(hd_capi_static PUBLIC Threads::Threads)
target_compile_definitions(hd_capi_static PUBLIC HD_CAPI_STATIC)
set_target_properties(hd_capi_static PROPERTIES
  POSITION_INDEPENDENT_CODE ON
  CXX_VISIBILITY_PRESET hidden
  VISIBILITY_INLINES_HIDDEN ON
)
if(WIN32)
  set_target_properties(hd_capi_static PROPERTIES OUTPUT_NAME hyperdrc_static)
else()
  set_target_properties(hd_capi_static PROPERTIES OUTPUT_NAME hyperdrc)
endif()
hd_apply_warnings(hd_capi_static)

if(NOT HD_FUZZ)
  add_library(hd_capi SHARED src/capi.cpp $<TARGET_OBJECTS:hd_core_obj>)
  target_include_directories(hd_capi PUBLIC include PRIVATE src)
  target_link_libraries(hd_capi PRIVATE Threads::Threads)
  target_compile_definitions(hd_capi PRIVATE HD_CAPI_EXPORTS)
  set_target_properties(hd_capi PROPERTIES
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
    VERSION ${PROJECT_VERSION}
    SOVERSION ${PROJECT_VERSION_MAJOR}
  )
  if(WIN32)
    set_target_properties(hd_capi PROPERTIES OUTPUT_NAME libhyperdrc)
  else()
    set_target_properties(hd_capi PROPERTIES OUTPUT_NAME hyperdrc)
  endif()
  hd_apply_warnings(hd_capi)
endif()

if(HD_COVERAGE AND NOT MSVC)
  # Atomic counters: the checker is multithreaded, and racy counters give gcovr negative hits.
  target_compile_options(hd_core_obj PRIVATE --coverage -O0 -g -fprofile-update=atomic)
  target_compile_options(hd_core PUBLIC --coverage -O0 -g -fprofile-update=atomic)
  target_link_options(hd_core PUBLIC --coverage)
  target_compile_options(hd_capi_static PRIVATE --coverage -O0 -g -fprofile-update=atomic)
  target_link_options(hd_capi_static PUBLIC --coverage)
  if(TARGET hd_capi)
    target_compile_options(hd_capi PRIVATE --coverage -O0 -g -fprofile-update=atomic)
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
  target_compile_options(hd_core_obj PRIVATE -fsanitize=fuzzer-no-link,address,undefined)
  target_compile_options(hd_capi_static PRIVATE -fsanitize=fuzzer-no-link,address,undefined)
  target_link_options(hd_core PUBLIC -fsanitize=address,undefined)
  target_link_options(hd_capi_static PUBLIC -fsanitize=address,undefined)
  add_subdirectory(fuzz)
endif()
