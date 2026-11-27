#pragma once

#include <string>
#include <iostream>

#include "tinyserver/handler.hpp"
#include "service/demo/comp/game.hpp"

namespace demo {

class NationHandler : public tinyserver::Handler {
 public:
  NationHandler(std::shared_ptr<Game> game) : game_(game) {}
  int32_t OnMsg(tinyserver::MsgContext& ctx) override {
    return ctx.Reply(tinyserver::kMsgOk, game_->gameMap()->Raw());
  }

 private:
  std::shared_ptr<Game> game_;
};

}  // namespace demo
