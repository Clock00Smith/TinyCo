#include "tinyserver/ws_driver.hpp"

#include <openssl/rand.h>

#include <string>
#include <utility>

#include "tinyco/coroutine.hpp"
#include "tinyco/scheduler.hpp"
#include "tinyserver/tiny_log.hpp"
#include "tinyserver/json_envelope.hpp"
#include "tinyserver/json_msg_context.hpp"
#include "tinyserver/ws_connection.hpp"
#include <iostream>

namespace tinyserver {

namespace {

// 会话密钥：16 字节 → 32 位 hex。加解密模式（AES-128-CBC）由业务接。
std::string RandomHexKey() {
  unsigned char key[16] = {0};
  if (RAND_bytes(key, sizeof(key)) != 1) {
    return std::string();
  }
  static const char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(sizeof(key) * 2);
  for (const unsigned char byte : key) {
    out.push_back(kHex[byte >> 4]);
    out.push_back(kHex[byte & 0x0F]);
  }
  return out;
}

// 信封不合法 / 没有注册的路由：不进协程，直接回一个错误包。
void SendErrorReply(TcpConnection* conn, const std::string& name, int32_t cmd, int32_t seq, int32_t code) {
  if (conn == nullptr || conn->Fd() < 0) {
    return;
  }
  const std::string out = BuildJsonReply(name, cmd, seq, code, nullptr, 0);
  conn->Send(out.data(), static_cast<int32_t>(out.size()));
}

}  // namespace

WsDriver::WsDriver(const std::string& ip, uint16_t port, tinyco::Scheduler& sch) : HandlerDriver(ip, port, sch) {}

int32_t WsDriver::RegName(const std::string& name, std::shared_ptr<Handler> handler) {
  if (name.empty()) {
    return -1;
  }
  return name_route_.emplace(name, handler).second ? 0 : -1;
}

std::shared_ptr<Handler> WsDriver::LookupName(const std::string& name) const {
  auto itr = name_route_.find(name);
  if (itr == name_route_.end()) {
    std::cout << "cannot find route: " << name << std::endl;
    return 0;  // 0 保留为"没有路由"
  }
  return itr->second;
}

void WsDriver::OnHandshakeDone(ConnId conn_id) {
  const std::string key = RandomHexKey();
  if (key.empty()) {
    return;
  }
  // 客户端（slgclient）要求握手后立刻收到这一帧，否则不会发登录。
  const std::string frame = "{\"name\":\"handshake\",\"msg\":{\"key\":\"" + key + "\"}}";
  if (Send(conn_id, frame.data(), static_cast<int32_t>(frame.size())) < 0) {
    // 连接刚好断了，丢掉即可。
  }
}

int32_t WsDriver::OnWsMessage(WsConnection* conn, std::string& payload) {
  JsonEnvelope envelope;
  if (!ParseJsonEnvelope(payload, &envelope)) {
    SendErrorReply(conn, std::string(), 0, 0, kMsgErrBadRequest);
    return -1;
  }

  std::shared_ptr<Handler> handler = LookupName(envelope.name);
  if (handler == nullptr) {
    SendErrorReply(conn, envelope.name, 0, envelope.seq, kMsgErrUnknown);
    return -1;
  }

  Msg msg;
  msg.name = envelope.name;  // 回包用 name 原样回声
  msg.seq = envelope.seq;
  msg.uid = envelope.uid;
  msg.body = std::move(envelope.data);

  auto conn_ref = conn->weak_from_this();
  auto co = tinyco::Coroutine::Create([handler, msg = std::move(msg), conn_ref] {
    JsonMsgContext ctx(msg, conn_ref);
    tinyserver::TinyLog::getInstance().Log(ctx.name(), ctx.msg().body, true);
    const int32_t ret = handler->OnMsg(ctx);
    if (ctx.replied()) {
      return;
    }
    ctx.Reply(ret != 0 ? ret : kMsgOk, std::string());
  });
  scheduler_.Add(std::move(co));
  return 0;
}

std::shared_ptr<TcpConnection> WsDriver::MakeConnection(int fd) { return std::make_shared<WsConnection>(this, fd); }

}  // namespace tinyserver
