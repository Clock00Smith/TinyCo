#pragma once
#include "tinyserver/handler_driver.hpp"
#include "tinyutil/time_util.hpp"
namespace slg {
class Server {
 public:
  Server() {}
  ~Server() {}
  void Tick() { this_tick_s_ = tinyutil::TimeUtil::NowS(); }
  void Serve() {}
  static Server* GetInstance() {
    static Server server;
    return &server;
  }

 private:
  // 实际上多driver也是合理的，但先偷个懒
  std::unique_ptr<tinyserver::HandlerDriver> driver_;
  int64_t this_tick_s_{0};
  int64_t this_tick_ms_{0};
};
}  // namespace slg
