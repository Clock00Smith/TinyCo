#pragma once
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <utility>

#include "tinyserver/handler.hpp"
#include "tinyserver/tcp_driver.hpp"

namespace tinyserver {

// 协议无关的一层：cmd → handler 的分发表 + 请求生命周期的配置。
//
// 包协议（MyDriver）和 WebSocket（WsDriver）都继承它，各自只负责"把字节变成 Msg"。
// 这一层不认识 Packet、也不认识 JSON。
class HandlerDriver : public TcpDriver {
 public:
  HandlerDriver(const std::string& ip, uint16_t port, tinyco::Scheduler& sch)
      : TcpDriver(ip, port, sch) {}

  int32_t RegHandler(int32_t cmd, std::shared_ptr<Handler> handler) {
    if (handler == nullptr) {
      return -1;
    }
    if (!handler_.emplace(cmd, std::move(handler)).second) {
      return -1;  // 重复注册
    }
    return 0;
  }

  // 单请求超时（还没接 session，先留着接口）。
  void SetRequestTimeoutMs(int32_t ms) { request_timeout_ms_ = ms; }
  int32_t RequestTimeoutMs() const { return request_timeout_ms_; }

 protected:
  std::shared_ptr<Handler> FindHandler(int32_t cmd) const {
    auto itr = handler_.find(cmd);
    return itr == handler_.end() ? nullptr : itr->second;
  }

  std::map<int32_t, std::shared_ptr<Handler>> handler_;

 private:
  int32_t request_timeout_ms_{3000};
};

}  // namespace tinyserver
