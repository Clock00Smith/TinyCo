#pragma once

#include <string>
#include <iostream>

#include "tinyserver/handler.hpp"
#include "tinydb/mem_db.hpp"
#include "service/slg/comp/game.hpp"
#include "service/slg/data/player_store.hpp"
#include "service/slg/data/db_defs.hpp"
#include "service/slg/pb/slg.pb.h"
#include "tinyserver/typed_handler.hpp"

namespace slg {

// account.login
class AccountLoginHandler : public tinyserver::ProtoHandler<slg::AccountLoginReq, slg::AccountLoginRes> {
 public:
  AccountLoginHandler(std::shared_ptr<Game> game, std::shared_ptr<PlayerStore> db) : game_(game), db_(db) {}
  int32_t Handle(tinyserver::MsgContext& ctx, const slg::AccountLoginReq& req, slg::AccountLoginRes& res) override {
    auto player = std::make_shared<Player>(ctx.conn_id(), 1, "1234", &game_->facilityCfg());
    game_->playerMgr()->AddPlayer(player);
    auto role = std::make_shared<slg::Role>();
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
class AccountReLoginHandler : public tinyserver::ProtoHandler<slg::AccountReLoginReq, slg::AccountReLoginRes> {
 public:
  AccountReLoginHandler(std::shared_ptr<Game> game, std::shared_ptr<PlayerStore> db) : game_(game), db_(db) {}
  int32_t Handle(tinyserver::MsgContext& ctx, const slg::AccountReLoginReq& req, slg::AccountReLoginRes& res) override {
    //也先凑数，后面搞个AES
    std::string r = "{\"session\":\"1234\",\"uid\":1}";
    auto player = std::make_shared<Player>(ctx.conn_id(), 1, "1234", &game_->facilityCfg());
    game_->playerMgr()->AddPlayer(player);
    auto role = std::make_shared<slg::Role>();
    // 这个东西也应该放enter里面，以后拆gateway就只剩下login拿session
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

}  // namespace slg
