#pragma once
#include <cstdint>
#include <string>

#include "tinyserver/msg.hpp"

namespace tinyserver {

// handler 面向的唯一接口：一条消息 + 一个一次性的回包口子。
//
// 这一层不依赖具体线上格式：包协议（32 字节头）用 PacketMsgContext，
// WebSocket（JSON 信封）用 JsonMsgContext；handler 只看见这个接口。
class MsgContext {
 public:
  virtual ~MsgContext() {}

  virtual const Msg& msg() const = 0;

  // 同一次请求只有第一次 Reply 生效，重复调用返回 <0。
  // 连接已断或请求已超时同样返回 <0，且不会有任何数据发出去。
  virtual int32_t Reply(int32_t result, const std::string& body) = 0;
  virtual int32_t Reply(int32_t result, const char* data, int32_t len) = 0;

  virtual bool replied() const = 0;

  int32_t cmd() const { return msg().cmd; }
  const std::string& name() const { return msg().name; }
  int32_t seq() const { return msg().seq; }
  int64_t uid() const { return msg().uid; }
  int32_t conn_id() const { return conn_id_; }

 private:
  int32_t conn_id_{-1};
};

}  // namespace tinyserver
