#pragma once
#include <string>
#include "tcp_driver.hpp"
namespace tinyserver {
class TcpConnection {
 public:
  TcpConnection(TcpDriver* driver, int fd);
  TcpConnection(const TcpConnection& other) = delete;
  TcpConnection& operator=(const TcpConnection& other) = delete;
  ~TcpConnection();

  int32_t Connect(const std::string& ip, uint16_t port);
  int32_t Recv();
  int32_t Send();
  int32_t Close();

 private:
  int32_t fd_{-1};
  TcpDriver* driver_;
};
}  // namespace tinyserver