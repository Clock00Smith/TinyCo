#pragma once
#include <cstdint>
#include <string>

#include "tinyserver/handler_driver.hpp"
#include "tinyserver/msg.hpp"

namespace tinyserver {

// 包协议入口：32 字节定长头 + body，按 msgid 分发。
class MyDriver : public HandlerDriver {
 public:
  MyDriver(const std::string& ip, uint16_t port, tinyco::Scheduler& sch);
  virtual ~MyDriver();

  virtual int32_t ParseHead(char* head, int32_t data_len);
  virtual int32_t OnMsg(TcpConnection* conn, char* data, int32_t len);
  virtual int32_t HeadLen() const;
};

}  // namespace tinyserver
