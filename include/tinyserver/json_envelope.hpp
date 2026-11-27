#pragma once
#include <cstdint>
#include <string>

namespace tinyserver {

// WS 请求的信封。框架只认这几个顶层字段，msg/data 原样交给业务。
//
//   {"name":"account.login","seq":1,"msg":{...}}     ← 客户端用 name 路由
//   {"cmd":1000,"seq":1,"data":{...}}                ← 也可以用数字 cmd
//
// name 和 path 等价（path 是早期写法，留着兼容）；msg 和 data 等价。
struct JsonEnvelope {
  bool has_cmd{false};
  int32_t cmd{0};
  std::string name;  // 字符串路由："account.login" 之类
  bool has_seq{false};
  int32_t seq{0};
  bool has_uid{false};
  int64_t uid{0};
  bool has_data{false};
  std::string data;  // msg/data 的原样 JSON 文本（字符串会带引号）
};

// 只解析顶层字段，不做业务解读。
// 返回 false：不是合法 JSON 对象、顶层重复字段、或嵌套过深。
bool ParseJsonEnvelope(const std::string& text, JsonEnvelope* out);

// 生成回包信封：{"name":..,"seq":..,"code":..,"msg":<原样>}。
// name 非空就回 name，否则回 cmd；msg 为空时是 null。
std::string BuildJsonReply(const std::string& name, int32_t cmd, int32_t seq, int32_t code,
                           const char* data, int32_t len);

}  // namespace tinyserver
