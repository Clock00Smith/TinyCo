#pragma once

#include <string>
#include <iostream>

#include "tinyserver/handler.hpp"
#include "tinydb/mem_db.hpp"
#include "service/demo/comp/game.hpp"
#include "service/demo/data/player_store.hpp"
#include "service/demo/data/db_defs.hpp"
#include "service/demo/pb/slg.pb.h"
#include "tinyserver/typed_handler.hpp"

namespace demo {

// account.login
class AccountLoginHandler : public tinyserver::ProtoHandler<demo::AccountLoginReq, demo::AccountLoginRes> {
 public:
  AccountLoginHandler(std::shared_ptr<Game> game, std::shared_ptr<PlayerStore> db) : game_(game), db_(db) {}
  int32_t Handle(tinyserver::MsgContext& ctx, const demo::AccountLoginReq& req, demo::AccountLoginRes& res) override {
    auto player = std::make_shared<Player>(ctx.conn_id(), 1, "1234");
    game_->playerMgr()->AddPlayer(player);
    auto role = std::make_shared<demo::Role>();
    auto ret = db_->LoadRole(1, role);
    if (ret == 0) {
      player->setRole(role);
    }
    res.set_session("1234");
    res.set_uid(1);

    return 0;
  }

 private:
  std::shared_ptr<Game> game_;
  std::shared_ptr<PlayerStore> db_;
};

// account.relogin
class AccountReLoginHandler : public tinyserver::ProtoHandler<demo::AccountReLoginReq, demo::AccountReLoginRes> {
 public:
  AccountReLoginHandler(std::shared_ptr<Game> game, std::shared_ptr<PlayerStore> db) : game_(game), db_(db) {}
  int32_t Handle(tinyserver::MsgContext& ctx, const demo::AccountReLoginReq& req,
                 demo::AccountReLoginRes& res) override {
    std::string r = "{\"session\":\"1234\",\"uid\":1}";
    auto player = std::make_shared<Player>(ctx.conn_id(), 1, "1234");
    game_->playerMgr()->AddPlayer(player);
    auto role = std::make_shared<demo::Role>();
    auto ret = db_->LoadRole(1, role);
    if (ret == 0) {
      player->setRole(role);
    }
    res.set_session("1234");
    return 0;
  }

 private:
  std::shared_ptr<Game> game_;
  std::shared_ptr<PlayerStore> db_;
};

}  // namespace demo
