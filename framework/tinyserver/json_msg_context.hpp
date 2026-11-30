#pragma once
#include <memory>
#include <string>

#include "tinyserver/msg_context.hpp"

namespace tinyserver {

class TcpConnection;

// WebSocket（JSON 信封）的 MsgContext 实现。
//
// 回包格式：{"cmd":..,"seq":..,"result":..,"data":<handler 给的原文>}
// data 为空时写 null。框架不解释 data，业务自己决定里面是什么 JSON。
class JsonMsgContext : public MsgContext {
 public:
  JsonMsgContext(const Msg& msg, std::weak_ptr<TcpConnection> conn);

  const Msg& msg() const override { return msg_; }
  int32_t Reply(int32_t result, const std::string& body) override;
  int32_t Reply(int32_t result, const char* data, int32_t len) override;
  bool replied() const override { return replied_; }

 private:
  const Msg& msg_;
  std::weak_ptr<TcpConnection> conn_;
  bool replied_{false};
};

}  // namespace tinyserver
