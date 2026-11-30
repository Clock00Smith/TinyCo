#include "tinyserver/packet_msg_context.hpp"

#include <arpa/inet.h>

#include <cstring>
#include <string>
#include <utility>

#include "tinyserver/tcp_connection.hpp"

namespace tinyserver {

namespace {

void EncodeReply(const Packet::Head& request, int32_t result, const char* body, int32_t body_len,
                 std::string* out) {
  Packet::Head head = request;
  head.result = result;
  head.data_len = static_cast<int32_t>(htonl(static_cast<uint32_t>(body_len)));

  out->resize(sizeof(Packet::Head) + static_cast<size_t>(body_len));
  std::memcpy(&(*out)[0], &head, sizeof(Packet::Head));
  if (body_len > 0) {
    std::memcpy(&(*out)[sizeof(Packet::Head)], body, static_cast<size_t>(body_len));
  }
}

}  // namespace

PacketMsgContext::PacketMsgContext(const Msg& msg, const Packet::Head& head,
                                   std::weak_ptr<TcpConnection> conn)
    : msg_(msg), head_(head), conn_(std::move(conn)) {}

int32_t PacketMsgContext::Reply(int32_t result, const std::string& body) {
  return Reply(result, body.data(), static_cast<int32_t>(body.size()));
}

int32_t PacketMsgContext::Reply(int32_t result, const char* data, int32_t len) {
  if (replied_) {
    return -1;
  }
  auto conn = conn_.lock();
  if (!conn || conn->Fd() < 0) {
    return -1;  // 对端已经断了，丢掉这次回包
  }
  std::string out;
  EncodeReply(head_, result, data, len, &out);
  replied_ = true;  
  if (conn->Send(out.data(), static_cast<int32_t>(out.size())) < 0) {
    return -1;  // 写缓冲满了/出错
  }
  return 0;
}

}  // namespace tinyserver
