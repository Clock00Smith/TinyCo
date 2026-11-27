#pragma once
#include <memory>
#include <string>
#include "tcp_driver.hpp"
#include "ring_buffer.hpp"
namespace tinyserver {
class TcpConnection : public std::enable_shared_from_this<TcpConnection> {
 public:
  static constexpr int32_t MAX_BUFFER_SIZE = 65536;

  static constexpr int32_t MAX_FRAMES_PER_RECV = 64;
  TcpConnection(TcpDriver* driver, int fd);
  TcpConnection(const TcpConnection& other) = delete;
  TcpConnection& operator=(const TcpConnection& other) = delete;
  ~TcpConnection();

  int32_t Connect(const std::string& ip, uint16_t port);
  virtual int32_t Recv();
  virtual int32_t Send(const char* data, int32_t len);
  int32_t TrySendAll();
  int32_t Close();
  int32_t ErrNo() const {return err_no_;}
  int Fd() const { return fd_; }

 protected:
  TcpDriver* driver_;  

 private:
  int32_t fd_{-1};
  char* buff_;
  int32_t cur_buff_len_{0};
  int32_t body_len_{-1};
  int32_t err_no_{0};
  char* wbuff_;
  int32_t wbuff_len_{0};
};
}  // namespace tinyserver
