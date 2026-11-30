#pragma once
#include <memory>
#include <string>

#include "tinyserver/msg_context.hpp"

namespace tinyserver {

class TcpConnection;

// 包协议（32 字节定长头 + body）的 MsgContext 实现。
// 回包沿用请求头、只覆盖 result 和 data_len；连接用 weak_ptr 持有，
// 让出期间对端断了就静默丢弃，不会踩已释放的连接。
class PacketMsgContext : public MsgContext {
 public:
  PacketMsgContext(const Msg& msg, const Packet::Head& head, std::weak_ptr<TcpConnection> conn);

  const Msg& msg() const override { return msg_; }
  int32_t Reply(int32_t result, const std::string& body) override;
  int32_t Reply(int32_t result, const char* data, int32_t len) override;
  bool replied() const override { return replied_; }

 private:
  const Msg& msg_;
  Packet::Head head_;  // 回包要沿用请求的 svrtype/svrid/msgid/uid/seq/version
  std::weak_ptr<TcpConnection> conn_;
  bool replied_{false};
};

}  // namespace tinyserver
