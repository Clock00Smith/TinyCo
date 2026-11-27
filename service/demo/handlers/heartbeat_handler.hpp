#pragma once

#include <string>
#include <iostream>

#include "tinyserver/handler.hpp"
namespace demo {
class HeartbeatHandler : public tinyserver::Handler {
 public:
  HeartbeatHandler() {}
  int32_t OnMsg(tinyserver::MsgContext& ctx) override {
    return ctx.Reply(tinyserver::kMsgOk, ctx.msg().body);
  }
};
}  // namespace demo