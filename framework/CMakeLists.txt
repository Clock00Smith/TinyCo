# 框架层：跨项目复用，不认识任何线上格式。
#
#   tinyco      协程 / 调度器 / 栈池 / poller
#   tinyserver  包协议 + WebSocket + 分发骨架
#   tinydb      DB / MemDb / PgDb
#   tinyutil    FileUtil / TimeUtil
#
# 头文件和实现放在一起，include 根就是 framework/，所以业务代码里写
# #include "tinyserver/handler.hpp" 即可，不用关心它在哪个子目录。

# 单独 add_subdirectory 时也能用；由上层定义时沿用上层的一套。
if(NOT DEFINED MYCO_WARNING_FLAGS)
  set(MYCO_WARNING_FLAGS -Wall -Wextra -Wpedantic -Werror=return-type)
endif()
set(TINYCO_FRAMEWORK_INCLUDE "${CMAKE_CURRENT_SOURCE_DIR}")

find_package(Threads REQUIRED)
find_package(OpenSSL REQUIRED)
# libpqxx 在 Ubuntu 上没提供 CMake config，只有 pkg-config 的 libpqxx.pc。
find_package(PkgConfig REQUIRED)
pkg_check_modules(LIBPQXX REQUIRED IMPORTED_TARGET libpqxx)
# libpqxx 自己依赖 libpq（PQ* 符号在 libpq 里），显式再找一次更稳。
find_package(PostgreSQL REQUIRED)

# ---------------------------------------------------------------- tinyco
add_library(tinyco STATIC
  tinyco/coroutine.cpp
  tinyco/scheduler.cpp
  tinyco/stack_pool.cpp
  tinyco/poller.cpp
)
target_include_directories(tinyco PUBLIC "${TINYCO_FRAMEWORK_INCLUDE}")
target_link_libraries(tinyco PUBLIC Threads::Threads)
target_compile_options(tinyco PRIVATE
  ${MYCO_WARNING_FLAGS})

# ---------------------------------------------------------------- tinyutil
# 纯 leaf，不依赖 tinyco。
file(GLOB TINYUTIL_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tinyutil/*.cpp")
if(TINYUTIL_SOURCES)
  add_library(tinyutil STATIC ${TINYUTIL_SOURCES})
  target_include_directories(tinyutil PUBLIC "${TINYCO_FRAMEWORK_INCLUDE}")
  target_compile_options(tinyutil PRIVATE
    ${MYCO_WARNING_FLAGS})
  message(STATUS "tinyutil: ${TINYUTIL_SOURCES}")
else()
  add_library(tinyutil INTERFACE)
  target_include_directories(tinyutil INTERFACE "${TINYCO_FRAMEWORK_INCLUDE}")
  message(STATUS "tinyutil: 还没有 .cpp，暂时是 INTERFACE 库")
endif()

# ---------------------------------------------------------------- tinyserver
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

# ---------------------------------------------------------------- tinydb
# GLOB + CONFIGURE_DEPENDS：以后往 tinydb/ 里扔新的 .cpp，不用改这个文件。
file(GLOB TINYDB_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tinydb/*.cpp")
if(TINYDB_SOURCES)
  add_library(tinydb STATIC ${TINYDB_SOURCES})
  target_include_directories(tinydb PUBLIC "${TINYCO_FRAMEWORK_INCLUDE}")
  target_link_libraries(tinydb PUBLIC PkgConfig::LIBPQXX PostgreSQL::PostgreSQL)
  target_compile_options(tinydb PRIVATE
    ${MYCO_WARNING_FLAGS})
  message(STATUS "tinydb: ${TINYDB_SOURCES}")
else()
  add_library(tinydb INTERFACE)
  target_include_directories(tinydb INTERFACE "${TINYCO_FRAMEWORK_INCLUDE}")
  target_link_libraries(tinydb INTERFACE PkgConfig::LIBPQXX PostgreSQL::PostgreSQL)
  message(STATUS "tinydb: 还没有 .cpp，暂时是 INTERFACE 库")
endif()
