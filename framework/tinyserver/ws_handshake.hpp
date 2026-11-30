#pragma once
#include <string>

namespace tinyserver {

// 解析 HTTP 升级请求，生成 101 响应。
// 成功返回 true，response 是完整的 101 报文；失败返回 false，response 是 400/426 报文，
// 调用方发完后应该直接关连接。
bool BuildHandshakeResponse(const std::string& request, std::string* response);

}  // namespace tinyserver
