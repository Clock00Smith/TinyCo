#pragma once
#include <memory>
#include <string>
#include <unordered_map>
#include "tcp_poller.hpp"
#include "tinyco/scheduler.hpp"
namespace tinyserver {
class TcpConnection;
class TcpListener;
class TcpDriver {
 public:
  TcpDriver(const std::string &ip, uint16_t port);
  virtual ~TcpDriver();
  // int32_t Send(const char *data, int len);
  // int32_t Recv(char *data, int len);
  int32_t Bind();
  int32_t Listen();
  char *GetBuff();

 public:
  virtual int32_t ParseHead(const char *head, int32_t head_len, int32_t data_len) = 0;
  virtual int32_t OnMsg(TcpConnection *conn, char *data, int32_t len) = 0;
  int32_t Update();

 protected:
  std::string ip_;
  uint16_t port_;
  char *buff_;
  std::unordered_map<uint64_t, std::shared_ptr<TcpConnection>> connections_;
  std::unique_ptr<tinyco::Scheduler> scheduler_;
  std::unique_ptr<tinyco::Poller> poller_;
  std::unique_ptr<TcpListener> listener_;
};
}  // namespace tinyserver