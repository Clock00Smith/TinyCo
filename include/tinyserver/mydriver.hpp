#pragma once
#include "tinyserver/tcp_driver.hpp"
namespace tinyserver {
    // 这个分个codec出来好点
    struct Packet {
        struct Head {
            int32_t svrtype{0}; // server的类型
            int32_t svrid{0}; // server的id
            int32_t msgid{0}; // 这个msgid
            int32_t data_len{0}; // 数据长度
            int32_t uid{0}; // uid
            int32_t seq{0}; // seqid
            int32_t version{0};
            int32_t result{0};
        };
        Head head;
        const char* payload{0};
        int32_t payload_len{0};
    };
class MyDriver : public TcpDriver {
 public:
  MyDriver(const std::string &ip, uint16_t port, tinyco::Scheduler&);
  virtual ~MyDriver();
  virtual int32_t ParseHead(char *head, int32_t data_len);
  virtual int32_t OnMsg(TcpConnection* conn, char *data, int32_t len);
  virtual int32_t HeadLen() const;
};
}  // namespace tinyserver