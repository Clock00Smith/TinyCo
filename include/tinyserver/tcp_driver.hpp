#pragma once
#include <memory>
#include <string>
#include <unordered_map>
#include "tcp_poller.hpp"
#include "tinyco/scheduler.hpp"
namespace tinyserver {

using ConnId = uint64_t;
class TcpConnection;
class TcpListener;
class TcpDriver {
 public:
  TcpDriver(const std::string &ip, uint16_t port, tinyco::Scheduler &);
  virtual ~TcpDriver();
  // int32_t Send(const char *data, int len);
  // int32_t Recv(char *data, int len);
  int32_t Bind();
  int32_t Listen();
  char *GetBuff();
  tinyco::Poller *Poller() { return poller_.get(); }

 public:
  virtual int32_t HeadLen() const = 0;
  virtual int32_t ParseHead(char *head, int32_t data_len) = 0;
  virtual int32_t OnMsg(TcpConnection *conn, char *data, int32_t len) = 0;
  int32_t Update();

  int32_t Send(ConnId conn_id, const char* data, int32_t len);

  void SetMaxConnections(size_t max_connections) { max_connections_ = max_connections; }
  size_t ConnectionCount() const { return connections_.size(); }

 protected:
  virtual std::shared_ptr<TcpConnection> MakeConnection(int fd);

  virtual void OnConnectionClosed(ConnId conn_id) { (void)conn_id; }

  void RemoveConnection(ConnId conn_id);

  std::string ip_;
  uint16_t port_;
  char *buff_;
  std::unordered_map<ConnId, std::shared_ptr<TcpConnection>> connections_;
  tinyco::Scheduler &scheduler_;
  size_t max_connections_{4096};
  std::unique_ptr<tinyco::Poller> poller_;
  std::unique_ptr<TcpListener> listener_;
};
}  // namespace tinyserver