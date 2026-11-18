#include "tinyserver/mydriver.hpp"
#include <iostream>
#include "tinyco/scheduler.hpp"

namespace tinyserver {
MyDriver::MyDriver(const std::string &ip, uint16_t port) : TcpDriver(ip, port) {}
MyDriver::~MyDriver() {}
int32_t MyDriver::ParseHead(const char *head, int32_t head_len, int32_t data_len) { 
    return 0; }
int32_t MyDriver::OnMsg(TcpConnection *conn, char *data, int32_t len) {
  // msg cast.
  // 这玩意会泄露，挪到server还是？
  auto co = tinyco::Coroutine::Create([] {
    std::cout << "hello" << std::endl;
    tinyco::Coroutine::SleepFor(std::chrono::seconds(1));
    std::cout << "out" << std::endl;
  });
  scheduler_->Add(*co);
  return 0;
}
}  // namespace tinyserver