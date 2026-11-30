cmake_minimum_required(VERSION 3.16)
project(myco VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17) 
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# 不给 build type 时 CMake 是 -O0，压测数字没意义。默认 RelWithDebInfo：
# -O2 -g -DNDEBUG。要断言就 -DCMAKE_BUILD_TYPE=Debug（代码里目前没有 assert）。
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

add_compile_options(-g)

# 统一的告警级别。
#
# -Werror=return-type：非 void 函数执行到末尾没有 return。这条一定要开着 ——
# 实测会生成 ud2 非法指令（SIGILL，退出码 132），在 -O2 下还会被重排成 SIGSEGV，
# 崩溃点飘到完全不相干的地方（曾经误判成 libpqxx 的 bug）。
#
# -Wunused-parameter 只是警告、不升级为错误：框架层的占位参数（tcp_connection 的
# ip/port、pg_db 的空实现）会大面积命中，逼着写一堆 (void)x; 反而更脏。
# 它对"出参忘了赋值"这类 bug 也只是弱提示（(void)out; 就能消掉）。
set(MYCO_WARNING_FLAGS
  -Wall
  -Wextra
  -Wpedantic
  -Werror=return-type
)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include(CTest)

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
  message(FATAL_ERROR "The existing tests support Linux only")
endif()
if(NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$" OR
   NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "The existing tests require x86-64 LP64")
endif()

enable_language(ASM)
find_package(Protobuf REQUIRED)

# ---------------------------------------------------------------- 框架层
# tinyco / tinyserver / tinydb / tinyutil 的 target 定义在 framework/CMakeLists.txt。
# 头文件在 framework/<lib>/ 下，include 根是 framework/，所以
# #include "tinyserver/handler.hpp" 这种写法不用带 framework 前缀。
add_subdirectory(framework)

# ---------------------------------------------------------------- .proto
# .proto 由 protoc 生成到 build/generated/，保留 service/slg/pb/ 这段路径，
# 这样源码里的 #include "service/slg/pb/slg.pb.h" 不用改。
set(PB_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
set(PB_PROTO "${CMAKE_CURRENT_SOURCE_DIR}/service/slg/pb/slg.proto")

add_custom_command(
  OUTPUT
    "${PB_GEN_DIR}/service/slg/pb/slg.pb.cc"
    "${PB_GEN_DIR}/service/slg/pb/slg.pb.h"
  COMMAND "${CMAKE_COMMAND}" -E make_directory "${PB_GEN_DIR}/service/slg/pb"
  COMMAND protobuf::protoc "--cpp_out=${PB_GEN_DIR}"
          -I "${CMAKE_CURRENT_SOURCE_DIR}" "service/slg/pb/slg.proto"
  DEPENDS "${PB_PROTO}"
  COMMENT "protoc service/slg/pb/slg.proto"
  VERBATIM
)

# 生成的 pb 只编一次，两个可执行共享；include 目录跟着 PUBLIC 传下去。
add_library(slg_pb STATIC "${PB_GEN_DIR}/service/slg/pb/slg.pb.cc")
target_link_libraries(slg_pb PUBLIC ${Protobuf_LIBRARIES})
target_include_directories(slg_pb PUBLIC
  ${PB_GEN_DIR}                     # 生成的头优先，避免出现旧的同名副本
  ${Protobuf_INCLUDE_DIRS}
)

# ---------------------------------------------------------------- 业务层
# service/slg 下所有 .cpp 收成一个库，排除各入口的 main_*.cpp。
# 这样以后加 store / handler 的实文件（service/slg/store/*.cpp 之类）不用改这里。
file(GLOB_RECURSE SLG_SOURCES CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/service/slg/*.cpp")
list(FILTER SLG_SOURCES EXCLUDE REGEX "/main_[^/]*\\.cpp$")
if(SLG_SOURCES)
  add_library(slg_service STATIC ${SLG_SOURCES})
  target_include_directories(slg_service PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
  target_link_libraries(slg_service PUBLIC tinyserver tinydb slg_pb tinyutil)
  target_compile_options(slg_service PRIVATE
    ${MYCO_WARNING_FLAGS}  )
  message(STATUS "slg_service: ${SLG_SOURCES}")
else()
  add_library(slg_service INTERFACE)
  target_include_directories(slg_service INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}")
  target_link_libraries(slg_service INTERFACE tinyserver tinydb slg_pb tinyutil)
endif()

# ---------------------------------------------------------------- 示例 / 入口
add_executable(coroutine_demo examples/basic.cpp)
target_link_libraries(coroutine_demo PRIVATE tinyco)

# 业务入口：main.cpp 是唯一知道"怎么组装"的地方。
# add_executable(slg_tcp service/slg/main_tcp.cpp)
# target_link_libraries(slg_tcp PRIVATE slg_service)

add_executable(slg_ws service/slg/main_ws.cpp)
target_link_libraries(slg_ws PRIVATE slg_service)

if(BUILD_TESTING)
  option(MYCO_ENABLE_LSAN "Enable LeakSanitizer for coroutine tests" OFF)
  add_executable(coroutine_test tests/coroutine_test.cpp)
  target_link_libraries(coroutine_test PRIVATE tinyco)
  target_compile_options(coroutine_test PRIVATE ${MYCO_WARNING_FLAGS})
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
  target_compile_options(coroutine_sleepfor_test PRIVATE ${MYCO_WARNING_FLAGS})
  add_test(NAME coroutine_sleepfor_test COMMAND coroutine_sleepfor_test)
  set_tests_properties(coroutine_sleepfor_test PROPERTIES TIMEOUT 15)

  add_executable(tcpserver_test tests/tcpserver_test.cpp)
  target_link_libraries(tcpserver_test PRIVATE tinyserver)
  target_compile_options(tcpserver_test PRIVATE ${MYCO_WARNING_FLAGS})
  target_link_options(tcpserver_test PRIVATE -Wl,--wrap=listen)
  add_test(NAME tcpserver_test COMMAND tcpserver_test)
  set_tests_properties(tcpserver_test PROPERTIES TIMEOUT 45)

  # msgdispatch 骨架：请求数据自持有、连接先断、未知 msgid。
  add_executable(dispatch_test tests/dispatch_test.cpp)
  target_link_libraries(dispatch_test PRIVATE tinyserver)
  target_compile_options(dispatch_test PRIVATE ${MYCO_WARNING_FLAGS})
  add_test(NAME dispatch_test COMMAND dispatch_test)
  set_tests_properties(dispatch_test PROPERTIES TIMEOUT 30)
endif()
