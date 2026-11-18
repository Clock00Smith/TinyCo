cmake_minimum_required(VERSION 3.16)
project(myco VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_compile_options(-g)

include(CTest)
set(MYCO_SOURCES "tinyco/coroutine.cpp" "tinyco/scheduler.cpp")

if(NOT MYCO_SOURCES)
  message(STATUS "No implementation supplied; examples and tests are disabled")
  message(STATUS "Set MYCO_SOURCES to your implementation source files to enable them")
  return()
endif()

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
  message(FATAL_ERROR "The existing tests support Linux only")
endif()
if(NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$" OR
   NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "The existing tests require x86-64 LP64")
endif()

enable_language(ASM)
find_package(Threads REQUIRED)

add_library(tinyco STATIC ${MYCO_SOURCES})
target_include_directories(tinyco PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(tinyco PUBLIC Threads::Threads)
target_compile_options(tinyco PRIVATE
  "$<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra;-Wpedantic>"
)

add_executable(coroutine_demo examples/basic.cpp)
target_link_libraries(coroutine_demo PRIVATE tinyco)
target_compile_options(coroutine_demo PRIVATE -Wall -Wextra -Wpedantic)

set(MYCO_TCP_SOURCES
  tinyserver/tcp_driver.cpp
  tinyserver/tcp_connection.cpp
  tinyserver/tcp_listener.cpp
  tinyserver/mydriver.cpp
  tinyco/poller.cpp
)

add_executable(tcpserver examples/tcpserver.cpp ${MYCO_TCP_SOURCES})
target_link_libraries(tcpserver PRIVATE tinyco)
target_compile_options(tcpserver PRIVATE -Wall -Wextra -Wpedantic)

if(BUILD_TESTING)
  option(MYCO_ENABLE_LSAN "Enable LeakSanitizer for coroutine tests" OFF)
  add_executable(coroutine_test tests/coroutine_test.cpp)
  target_link_libraries(coroutine_test PRIVATE tinyco)
  target_compile_options(coroutine_test PRIVATE -Wall -Wextra -Wpedantic)
  target_link_options(coroutine_test PRIVATE -Wl,--wrap=mmap -Wl,--wrap=munmap -Wl,--wrap=mprotect)
  if(MYCO_ENABLE_LSAN)
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang)$")
      message(FATAL_ERROR "MYCO_ENABLE_LSAN requires GCC or Clang")
    endif()
    target_compile_options(coroutine_test PRIVATE -fsanitize=leak -fno-omit-frame-pointer)
    target_link_options(coroutine_test PRIVATE -fsanitize=leak)
  endif()
  add_test(NAME coroutine_test COMMAND coroutine_test)
  set_tests_properties(coroutine_test PROPERTIES TIMEOUT 15)

  add_executable(coroutine_sleepfor_test tests/coroutine_sleepfor_test.cpp)
  target_link_libraries(coroutine_sleepfor_test PRIVATE tinyco)
  target_compile_options(coroutine_sleepfor_test PRIVATE -Wall -Wextra -Wpedantic)
  add_test(NAME coroutine_sleepfor_test COMMAND coroutine_sleepfor_test)
  set_tests_properties(coroutine_sleepfor_test PROPERTIES TIMEOUT 15)

  add_executable(tcpserver_test tests/tcpserver_test.cpp ${MYCO_TCP_SOURCES})
  target_link_libraries(tcpserver_test PRIVATE tinyco)
  target_include_directories(tcpserver_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
  target_compile_options(tcpserver_test PRIVATE -Wall -Wextra -Wpedantic)
  target_link_options(tcpserver_test PRIVATE -Wl,--wrap=listen)
  add_test(NAME tcpserver_test COMMAND tcpserver_test)
  set_tests_properties(tcpserver_test PROPERTIES TIMEOUT 45)
endif()
