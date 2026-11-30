#include "tinyserver/json_msg_context.hpp"

#include <string>
#include <utility>

#include "tinyserver/json_envelope.hpp"
#include "tinyserver/tcp_connection.hpp"
#include "tinyserver/tiny_log.hpp"
#include <iostream>

namespace tinyserver {

JsonMsgContext::JsonMsgContext(const Msg& msg, std::weak_ptr<TcpConnection> conn) : msg_(msg), conn_(std::move(conn)) {}

int32_t JsonMsgContext::Reply(int32_t result, const std::string& body) {
  return Reply(result, body.data(), static_cast<int32_t>(body.size()));
}

int32_t JsonMsgContext::Reply(int32_t result, const char* data, int32_t len) {
  if (replied_) {
    return -1;
  }
  auto conn = conn_.lock();
  if (!conn || conn->Fd() < 0) {
    return -1;  // 对端已经断了，丢掉这次回包
  }
  const std::string out = BuildJsonReply(msg_.name, msg_.cmd, msg_.seq, result, data, len);
  replied_ = true;
  if (len < 100) {
    tinyserver::TinyLog::getInstance().Log(msg_.name, data, false);
  } else {
    tinyserver::TinyLog::getInstance().Log(msg_.name, "its too long", false);
  }
  if (conn->Send(out.data(), static_cast<int32_t>(out.size())) < 0) {
    return -1;
  }
  return 0;
}

}  // namespace tinyserver
