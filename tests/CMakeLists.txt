find_package(GTest QUIET)
if(NOT GTest_FOUND)
  include(FetchContent)
  if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
  endif()
  FetchContent_Declare(googletest
    URL https://github.com/google/googletest/archive/refs/tags/v1.14.0.tar.gz
    URL_HASH SHA256=8ad598c73ad796e0d8280b082cebd82a630d73e73cd3c70057938a6501bba5d7)
  set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
  set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
  FetchContent_MakeAvailable(googletest)
endif()

include(GoogleTest)

add_executable(fleetsim_tests
  test_config.cpp
  test_end_to_end.cpp
  test_gt06.cpp
  test_hex_imei.cpp
  test_histogram.cpp
  test_replay.cpp
  test_timer_queue.cpp)
target_link_libraries(fleetsim_tests PRIVATE fleetcore GTest::gtest_main)
target_compile_options(fleetsim_tests PRIVATE -Wno-shadow)  # gtest macros shadow freely
gtest_discover_tests(fleetsim_tests DISCOVERY_TIMEOUT 30 PROPERTIES TIMEOUT 60)
