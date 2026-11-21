#include "tinyserver/mydriver.hpp"
#include <iostream>
#include "tinyco/scheduler.hpp"
#include "tinyserver/tcp_connection.hpp"
#include <arpa/inet.h>

namespace tinyserver {
MyDriver::MyDriver(const std::string &ip, uint16_t port, tinyco::Scheduler &sch) : TcpDriver(ip, port, sch) {}
MyDriver::~MyDriver() {}
int32_t MyDriver::HeadLen() const { return sizeof(tinyserver::Packet::Head); }
int32_t MyDriver::ParseHead(char *head, int32_t data_len) {
  if (head == nullptr || data_len < static_cast<int32_t>(sizeof(tinyserver::Packet::Head))) { 
    return -1;
  }
  Packet::Head *head_struct = reinterpret_cast<Packet::Head *>(head);
  auto body_len = ::ntohl(head_struct->data_len);
  if (body_len> 65536) {
    return -1;
  }
  return body_len;
}
int32_t MyDriver::OnMsg(TcpConnection *conn, char *data, int32_t len) {
  // msg cast.
  // decode 完 dispatch出去
  // dispatch去给handler，handler里面才协程，这里handler处理完回来encode完扔回去conn的缓存，然后返回
  // 下一次tick可写conn就send出去
  // 直接接protobuf？一步到位
  auto co = tinyco::Coroutine::Create([conn, data, len] {
    std::cout << "hello" << std::endl;
    tinyco::Coroutine::SleepFor(std::chrono::seconds(1));
    std::cout << "out" << std::endl;
    // echo
    conn->Send(data, len);
  });
  scheduler_.Add(std::move(co));
  return 0;
}
}  // namespace tinyserver