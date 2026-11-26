cmake_minimum_required(VERSION 3.20)
project(sil VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Warnings apply to project targets only, never to GoogleTest.
add_library(sil_warnings INTERFACE)
target_compile_options(sil_warnings INTERFACE -Wall -Wextra -Wpedantic -Werror
  # No fused multiply-add: clang contracts by default on FMA targets, gcc does not,
  # and bit-identical results across compilers are a requirement.
  -ffp-contract=off)

# The only external dependency, pinned to an exact release.
include(FetchContent)
FetchContent_Declare(googletest
  GIT_REPOSITORY https://github.com/google/googletest.git
  GIT_TAG        v1.15.2
  GIT_SHALLOW    TRUE)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

add_library(sil_core STATIC
  src/version.cpp
  src/clock.cpp
  src/scheduler.cpp
  src/fault_confinement.cpp
  src/in_process_bus.cpp
  src/candump_logger.cpp
  src/plant.cpp
  src/ecu.cpp
  src/isotp.cpp
  src/uds_server.cpp
  src/tester.cpp
  src/ini.cpp
  src/scenario.cpp
  src/time_sync.cpp
  src/simulation.cpp)

# SocketCAN exists only on Linux; elsewhere the class is simply not built.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  target_sources(sil_core PRIVATE src/socketcan_bus.cpp)
  target_compile_definitions(sil_core PUBLIC SIL_HAVE_SOCKETCAN=1)
endif()
target_include_directories(sil_core PUBLIC include)
target_link_libraries(sil_core PRIVATE sil_warnings)

add_executable(sil_run tools/sil_run.cpp)
target_link_libraries(sil_run PRIVATE sil_core sil_warnings)

enable_testing()
include(GoogleTest)

add_executable(sil_tests
  tests/smoke_test.cpp
  tests/dbc_test.cpp
  tests/scheduler_test.cpp
  tests/fault_confinement_test.cpp
  tests/bus_test.cpp
  tests/candump_test.cpp
  tests/socketcan_test.cpp
  tests/plant_test.cpp
  tests/ecu_test.cpp
  tests/isotp_test.cpp
  tests/diag_test.cpp
  tests/scenario_test.cpp
  tests/time_sync_test.cpp
  tests/simulation_test.cpp)
target_compile_definitions(sil_tests PRIVATE
  SIL_TESTDATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/testdata"
  SIL_SCENARIO_DIR="${CMAKE_CURRENT_SOURCE_DIR}/scenarios")
target_link_libraries(sil_tests PRIVATE sil_core sil_warnings GTest::gtest_main)
gtest_discover_tests(sil_tests DISCOVERY_TIMEOUT 60)

add_test(NAME determinism_two_runs
  COMMAND ${CMAKE_COMMAND}
    -DSIL_RUN=$<TARGET_FILE:sil_run>
    -DSCENARIO_DIR=${CMAKE_CURRENT_SOURCE_DIR}/scenarios
    -DWORKDIR=${CMAKE_CURRENT_BINARY_DIR}/determinism
    -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/determinism.cmake)
set_tests_properties(determinism_two_runs PROPERTIES TIMEOUT 300)

# A short real-time run: only checks that it completes and writes its outputs.
add_test(NAME realtime_smoke
  COMMAND ${CMAKE_COMMAND}
    -DSIL_RUN=$<TARGET_FILE:sil_run>
    -DSCENARIO=${CMAKE_CURRENT_SOURCE_DIR}/scenarios/nominal.ini
    -DWORKDIR=${CMAKE_CURRENT_BINARY_DIR}/realtime
    -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/realtime_smoke.cmake)
set_tests_properties(realtime_smoke PROPERTIES TIMEOUT 60)
