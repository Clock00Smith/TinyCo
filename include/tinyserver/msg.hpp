#pragma once
#include <cstdint>
#include <string>

namespace tinyserver {

// 协议错误码，走回包的 code 字段。
enum : int32_t {
  kMsgOk = 0,
  kMsgErrInternal = -1,
  kMsgErrBadRequest = -2,  // 帧/JSON 不合法
  kMsgErrUnknown = -3,     // 没有注册这个 cmd / name
};
// 业务的错误码，也走code
enum : int32_t {
  kRoleNotExist = 9,
};

// 包协议的线上头。data_len 走网络序（大端），其余字段按主机序透传。
struct Packet {
  struct Head {
    int32_t svrtype{0};  // server的类型
    int32_t svrid{0};    // server的id
    int32_t msgid{0};    // 这个msgid
    int32_t data_len{0}; // 数据长度
    int32_t uid{0};      // uid
    int32_t seq{0};      // seqid
    int32_t version{0};
    int32_t result{0};
  };
  Head head;
  const char* payload{0};
  int32_t payload_len{0};
};

// 协议无关的消息
struct Msg {
  int32_t cmd{0};      // 数字路由键（包协议的 msgid，或 name 映射到的 id）
  std::string name;    // 字符串路由键，WS 回包要用它原样回声；包协议为空
  int32_t seq{0};
  int64_t uid{0};
  std::string body;
};

}  // namespace tinyserver
