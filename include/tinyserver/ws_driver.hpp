#pragma once
#include <cstdint>
#include <map>
#include <memory>
#include <string>

#include "tinyserver/handler_driver.hpp"
#include "tinyserver/tcp_connection.hpp"

namespace tinyserver {

class WsConnection;

// WebSocket 入口。
//
// 客户端协议（slgclient 侧）：
//   服务端握手后先推  {"name":"handshake","msg":{"key":"<hex>"}}
//   客户端请求        {"name":"account.login","seq":1,"msg":{...}}
//   服务端回包        {"name":"account.login","seq":1,"code":0,"msg":{...}}
//
// 框架只解析信封（name/cmd/seq/uid），msg 原样交给 handler。
class WsDriver : public HandlerDriver {
 public:
  WsDriver(const std::string& ip, uint16_t port, tinyco::Scheduler& sch);

  // 字符串路由 → 数字 handler id，和 RegHandler 共用同一张 handler 表。
  int32_t RegName(const std::string& name, std::shared_ptr<Handler> handler);

  // 由 WsConnection 调用；payload 是完整的 JSON 文本（会被移动）。
  int32_t OnWsMessage(WsConnection* conn, std::string& payload);

  // 101 已发出、可以发业务包的时点。默认推一帧握手（下发会话密钥）。
  // 业务要加自己的欢迎消息，覆写它并先调 WsDriver::OnHandshakeDone。
  virtual void OnHandshakeDone(ConnId conn_id);

  // TcpDriver 目前仍要求这三个包协议接口（TcpConnection 的帧解析在用）。
  // WS 不走这条路，实现成"不可用"：误用会立刻失败，而不是返回一个假的 32 字节头。
  int32_t HeadLen() const override { return 0; }
  int32_t ParseHead(char*, int32_t) override { return -1; }
  int32_t OnMsg(TcpConnection*, char*, int32_t) override { return -1; }

 protected:
  std::shared_ptr<TcpConnection> MakeConnection(int fd) override;

 private:
  std::shared_ptr<Handler> LookupName(const std::string& name) const;

  std::map<std::string, std::shared_ptr<Handler>> name_route_;
};

}  // namespace tinyserver
