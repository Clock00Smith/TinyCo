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
find_package(Threads REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(Protobuf REQUIRED)

# ---------------------------------------------------------------- 存储层依赖
# libpqxx 在 Ubuntu 上没提供 CMake config，只有 pkg-config 的 libpqxx.pc。
find_package(PkgConfig REQUIRED)
pkg_check_modules(LIBPQXX REQUIRED IMPORTED_TARGET libpqxx)
# libpqxx 自己依赖 libpq（PQ* 符号在 libpq 里），显式再找一次更稳。
find_package(PostgreSQL REQUIRED)

# ---------------------------------------------------------------- 框架层
# 跨项目复用，不认识任何线上格式。
add_library(tinyco STATIC
  tinyco/coroutine.cpp
  tinyco/scheduler.cpp
  tinyco/stack_pool.cpp
  tinyco/poller.cpp
)
target_include_directories(tinyco PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(tinyco PUBLIC Threads::Threads)
target_compile_options(tinyco PRIVATE
  ${MYCO_WARNING_FLAGS})

# ---------------------------------------------------------------- 协议层
# 一个项目一份：包协议 + WebSocket。业务只 include 这里的 handler/msg 接口。
add_library(tinyserver STATIC
  tinyserver/tcp_driver.cpp
  tinyserver/tcp_connection.cpp
  tinyserver/tcp_listener.cpp
  tinyserver/mydriver.cpp
  tinyserver/packet_msg_context.cpp
  tinyserver/json_envelope.cpp
  tinyserver/json_msg_context.cpp
  tinyserver/ws_codec.cpp
  tinyserver/ws_handshake.cpp
  tinyserver/ws_connection.cpp
  tinyserver/ws_driver.cpp
)
target_link_libraries(tinyserver PUBLIC tinyco OpenSSL::Crypto)
target_compile_options(tinyserver PRIVATE
  ${MYCO_WARNING_FLAGS})

# ---------------------------------------------------------------- 存储层
# include/tinydb/*.hpp 是接口（DB / MemDb / PgDb），tinydb/*.cpp 是实现。
# 用 GLOB + CONFIGURE_DEPENDS：以后往 tinydb/ 里扔新的 .cpp，不用改这个文件。
file(GLOB TINYDB_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tinydb/*.cpp")
if(TINYDB_SOURCES)
  add_library(tinydb STATIC ${TINYDB_SOURCES})
  target_include_directories(tinydb PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
  target_link_libraries(tinydb PUBLIC PkgConfig::LIBPQXX PostgreSQL::PostgreSQL)
  target_compile_options(tinydb PRIVATE
    ${MYCO_WARNING_FLAGS}  )
  message(STATUS "tinydb: ${TINYDB_SOURCES}")
else()
  add_library(tinydb INTERFACE)
  target_include_directories(tinydb INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/include")
  target_link_libraries(tinydb INTERFACE PkgConfig::LIBPQXX PostgreSQL::PostgreSQL)
  message(STATUS "tinydb: 还没有 .cpp，暂时是 INTERFACE 库")
endif()

# ---------------------------------------------------------------- .proto
# .proto 由 protoc 生成到 build/generated/，保留 service/demo/pb/ 这段路径，
# 这样源码里的 #include "service/demo/pb/slg.pb.h" 不用改。
set(PB_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
set(PB_PROTO "${CMAKE_CURRENT_SOURCE_DIR}/service/demo/pb/slg.proto")

add_custom_command(
  OUTPUT
    "${PB_GEN_DIR}/service/demo/pb/slg.pb.cc"
    "${PB_GEN_DIR}/service/demo/pb/slg.pb.h"
  COMMAND "${CMAKE_COMMAND}" -E make_directory "${PB_GEN_DIR}/service/demo/pb"
  COMMAND protobuf::protoc "--cpp_out=${PB_GEN_DIR}"
          -I "${CMAKE_CURRENT_SOURCE_DIR}" "service/demo/pb/slg.proto"
  DEPENDS "${PB_PROTO}"
  COMMENT "protoc service/demo/pb/slg.proto"
  VERBATIM
)

# 生成的 pb 只编一次，两个可执行共享；include 目录跟着 PUBLIC 传下去。
add_library(demo_pb STATIC "${PB_GEN_DIR}/service/demo/pb/slg.pb.cc")
target_link_libraries(demo_pb PUBLIC ${Protobuf_LIBRARIES})
target_include_directories(demo_pb PUBLIC
  ${PB_GEN_DIR}                     # 生成的头优先，避免出现旧的同名副本
  ${Protobuf_INCLUDE_DIRS}
)

# ---------------------------------------------------------------- 业务层
# service/demo 下所有 .cpp 收成一个库，排除各入口的 main_*.cpp。
# 这样以后加 store / handler 的实文件（service/demo/store/*.cpp 之类）不用改这里。
file(GLOB_RECURSE DEMO_SOURCES CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/service/demo/*.cpp")
list(FILTER DEMO_SOURCES EXCLUDE REGEX "/main_[^/]*\\.cpp$")
if(DEMO_SOURCES)
  add_library(demo_service STATIC ${DEMO_SOURCES})
  target_include_directories(demo_service PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
  target_link_libraries(demo_service PUBLIC tinyserver tinydb demo_pb)
  target_compile_options(demo_service PRIVATE
    ${MYCO_WARNING_FLAGS}  )
  message(STATUS "demo_service: ${DEMO_SOURCES}")
else()
  add_library(demo_service INTERFACE)
  target_include_directories(demo_service INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}")
  target_link_libraries(demo_service INTERFACE tinyserver tinydb demo_pb)
endif()

# ---------------------------------------------------------------- 示例 / 入口
add_executable(coroutine_demo examples/basic.cpp)
target_link_libraries(coroutine_demo PRIVATE tinyco)

# 业务入口：main.cpp 是唯一知道"怎么组装"的地方。
# add_executable(demo_tcp service/demo/main_tcp.cpp)
# target_link_libraries(demo_tcp PRIVATE demo_service)

add_executable(demo_ws service/demo/main_ws.cpp)
target_link_libraries(demo_ws PRIVATE demo_service)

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
