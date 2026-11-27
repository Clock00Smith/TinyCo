#pragma once

#include <string>

#include "tinyserver/handler.hpp"

namespace demo {

// lua 还没接，先回一个固定串
class LuaHandler : public tinyserver::Handler {
 public:
  int32_t OnMsg(tinyserver::MsgContext& ctx) override {
    return ctx.Reply(tinyserver::kMsgOk, "lua");
  }
};

}  // namespace demo
