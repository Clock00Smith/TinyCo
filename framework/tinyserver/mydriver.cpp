#include "tinyserver/mydriver.hpp"

#include <arpa/inet.h>

#include <cstring>
#include <string>

#include "tinyco/coroutine.hpp"
#include "tinyco/scheduler.hpp"
#include "tinyserver/packet_msg_context.hpp"
#include "tinyserver/tcp_connection.hpp"

namespace tinyserver {

namespace {

constexpr int32_t kMaxBodyLen = 65536;

}  // namespace

MyDriver::MyDriver(const std::string& ip, uint16_t port, tinyco::Scheduler& sch)
    : HandlerDriver(ip, port, sch) {}

MyDriver::~MyDriver() {}

int32_t MyDriver::HeadLen() const { return sizeof(tinyserver::Packet::Head); }

int32_t MyDriver::ParseHead(char* head, int32_t data_len) {
  if (head == nullptr || data_len < static_cast<int32_t>(sizeof(tinyserver::Packet::Head))) {
    return -1;
  }
  Packet::Head* head_struct = reinterpret_cast<Packet::Head*>(head);
  const int32_t body_len =
      static_cast<int32_t>(::ntohl(static_cast<uint32_t>(head_struct->data_len)));
  if (body_len < 0 || body_len > kMaxBodyLen) {
    return -1;
  }
  return body_len;
}

int32_t MyDriver::OnMsg(TcpConnection* conn, char* data, int32_t len) {
  if (conn == nullptr || data == nullptr || len < HeadLen()) {
    return -1;
  }

  Packet::Head head{};
  std::memcpy(&head, data, sizeof(head));
  const int32_t body_len = len - HeadLen();
  if (body_len < 0 || body_len > kMaxBodyLen) {
    return -1;
  }

  std::shared_ptr<Handler> handler = FindHandler(head.msgid);
  if (handler == nullptr) {
    return -1;
  }

  Msg msg;
  msg.cmd = head.msgid;
  msg.seq = head.seq;
  msg.uid = head.uid;
  if (body_len > 0) {
    msg.body.assign(data + HeadLen(), static_cast<size_t>(body_len));
  }

  auto conn_ref = conn->weak_from_this();
  // 一包一协程，现在是64k+4k的内存一个
  auto co = tinyco::Coroutine::Create([handler, msg = std::move(msg), head, conn_ref] {
    PacketMsgContext ctx(msg, head, conn_ref);
    const int32_t ret = handler->OnMsg(ctx);
    if (ctx.replied()) {
      return;
    }
    ctx.Reply(ret != 0 ? ret : kMsgOk, std::string());
  });
  scheduler_.Add(std::move(co));
  return 0;
}

}  // namespace tinyserver
