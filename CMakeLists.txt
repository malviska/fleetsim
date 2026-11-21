cmake_minimum_required(VERSION 3.20)

project(fleetsim
  VERSION 1.0.0
  DESCRIPTION "High-concurrency GT06 GPS tracker fleet simulator"
  LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(FLEETSIM_BUILD_TESTS "Build the unit and end-to-end tests" ON)
option(FLEETSIM_WERROR "Treat compiler warnings as errors" OFF)
set(FLEETSIM_SANITIZE "" CACHE STRING "Sanitizers to enable, e.g. address,undefined or thread")

find_package(Threads REQUIRED)

# Shared warning / sanitizer settings for every target.
add_library(fleetsim_options INTERFACE)
target_compile_options(fleetsim_options INTERFACE -Wall -Wextra -Wpedantic -Wshadow)
if(FLEETSIM_WERROR)
  target_compile_options(fleetsim_options INTERFACE -Werror)
endif()
if(FLEETSIM_SANITIZE)
  target_compile_options(fleetsim_options INTERFACE
    -fsanitize=${FLEETSIM_SANITIZE} -fno-omit-frame-pointer -fno-sanitize-recover=all)
  target_link_options(fleetsim_options INTERFACE -fsanitize=${FLEETSIM_SANITIZE})
endif()

add_library(fleetcore STATIC
  src/config.cpp
  src/gt06.cpp
  src/hex.cpp
  src/imei.cpp
  src/log.cpp
  src/metrics.cpp
  src/net.cpp
  src/poller.cpp
  src/replay.cpp
  src/simulator.cpp
  src/sink.cpp
  src/worker.cpp)
target_include_directories(fleetcore PUBLIC include)
target_compile_definitions(fleetcore PUBLIC FLEETSIM_VERSION="${PROJECT_VERSION}")
target_link_libraries(fleetcore PUBLIC Threads::Threads fleetsim_options)

add_executable(fleetsim apps/fleetsim.cpp)
target_link_libraries(fleetsim PRIVATE fleetcore)

add_executable(fleetsink apps/fleetsink.cpp)
target_link_libraries(fleetsink PRIVATE fleetcore)

install(TARGETS fleetsim fleetsink RUNTIME DESTINATION bin)

if(FLEETSIM_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
