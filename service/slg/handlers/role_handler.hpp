#pragma once

#include <chrono>
#include <cstdint>
#include <iostream>
#include <string>

#include "service/slg/comp/game.hpp"
#include "service/slg/data/db_defs.hpp"
#include "service/slg/data/player_store.hpp"
#include "service/slg/pb/slg.pb.h"
#include "tinyserver/handler.hpp"
#include "tinyserver/typed_handler.hpp"
#include "tinyutil/time_util.hpp"

namespace slg {

// tinydb 返回码 → 协议回包码
inline int32_t ToReplyCode(int32_t rc) {
  switch (rc) {
    case tinydb::kDbOk:
      return tinyserver::kMsgOk;
    case tinydb::kDbNotFound:
    case tinydb::kDbDuplicate:
      return tinyserver::kRoleNotExist;
    default:
      return tinyserver::kMsgErrInternal;
  }
}

// role.enterServer
class RoleEnterServerHandler : public tinyserver::ProtoHandler<slg::RoleEnterServerReq, slg::RoleEnterServerRes> {
 public:
  RoleEnterServerHandler(std::shared_ptr<Game> game, std::shared_ptr<PlayerStore> db) : game_(game), db_(db) {}

  int32_t Handle(tinyserver::MsgContext& ctx, const slg::RoleEnterServerReq& req,
                 slg::RoleEnterServerRes& res) override {
    const int64_t now_ms = tinyutil::TimeUtil::NowMs();

    auto p = game_->playerMgr()->GetPlayerBySession(req.session());
    if (p == nullptr || p->role() == nullptr) {
      // code 9 表示"没有角色"，客户端弹建角色面板；此时 msg 里也必须带 time
      return ctx.Reply(tinyserver::kRoleNotExist, "{\"time\":" + std::to_string(now_ms) + "}");
    }
    std::string payload;
    if (p->role_res() == nullptr) {
      slg::RoleMyPropertyRes pres;
      const int32_t rc = db_->LoadMyProperty(p->uid(), &pres, &payload);
      if (rc != tinydb::kDbOk) {
        return ctx.Reply(ToReplyCode(rc), "");
      }
      p->setRoleRes(pres.role_res());
      auto city = std::make_shared<slg::City>();
      city->setCityId(pres.citys()[0].city_id());
      city->setCity(pres.citys()[0]);
      p->setMainCity(city);
    }
    // 更新下资源
    p->UpdateRes(now_ms);
    // 进服节点：结算后的资源写回一次（tick 里不每 20s 刷库）
    if (p->role() != nullptr && p->role_res() != nullptr) {
      const int32_t save_rc = db_->SaveRoleRes(
          static_cast<int64_t>(p->role()->rid()), *p->role_res());
      if (save_rc != tinydb::kDbOk) {
        std::cout << "SaveRoleRes failed " << save_rc << std::endl;
      }
    }
    res.mutable_role()->CopyFrom(*p->role());
    res.mutable_role_res()->CopyFrom(*p->role_res());
    res.set_time(now_ms);
    res.set_token("");
    std::string raw;
    pbu::MessageToJsonString(res, &raw);
    std::cout << raw << std::endl;  

    return 0;
  }

 private:
  std::shared_ptr<Game> game_;
  std::shared_ptr<PlayerStore> db_;
};

// role.create
class RoleCreateHandler : public tinyserver::ProtoHandler<slg::RoleCreateReq, slg::RoleCreateRes> {
 public:
  RoleCreateHandler(std::shared_ptr<Game> game, std::shared_ptr<PlayerStore> db) : game_(game), db_(db) {}

  int32_t Handle(tinyserver::MsgContext& ctx, const slg::RoleCreateReq& req, slg::RoleCreateRes& res) override {
    auto role = std::make_shared<slg::Role>();

    int32_t rc = db_->LoadRole(req.uid(), role);
    if (rc == tinydb::kDbOk) {
      return ctx.Reply(tinyserver::kRoleNotExist, "");  // 已经有角色了
    }
    if (rc != tinydb::kDbNotFound) {
      return ctx.Reply(ToReplyCode(rc), "");  // 超时 / DB 错误
    }

    role->set_uid(req.uid());
    role->set_nick_name(req.nick_name());
    role->set_sex(req.sex());
    role->set_head_id(req.head_id());

    slg::PlayerStore::CityPlacement place;
    auto [x, y] = game_->gameMap()->RandNewCity();
    place.x = x;
    place.y = y;
    rc = db_->CreateRole(req.uid(), role, place);
    if (rc != tinydb::kDbOk) {
      return ctx.Reply(ToReplyCode(rc), "");
    }

    // 感觉应该先标一下，后续入库之后再更新实际的，但也先偷懒了
    game_->gameMap()->ApplyOwner(place.x, place.y, static_cast<int64_t>(role->rid()), place.city_id, 1);

    auto p = game_->playerMgr()->GetPlayerByUid(req.uid());
    if (p != nullptr) {
      p->setRole(role);
    }
    *res.mutable_role() = *role;
    return 0;
  }

 private:
  std::shared_ptr<Game> game_;
  std::shared_ptr<PlayerStore> db_;
};

// role.myProperty
class RoleMyPropertyHandler : public tinyserver::ProtoHandler<slg::RoleMyPropertyReq, slg::RoleMyPropertyRes> {
 public:
  RoleMyPropertyHandler(std::shared_ptr<Game> game, std::shared_ptr<PlayerStore> db) : game_(game), db_(db) {}

  int32_t Handle(tinyserver::MsgContext& ctx, const slg::RoleMyPropertyReq& req, slg::RoleMyPropertyRes& res) override {
    (void)req;  // 为啥请求体是空的？客户端问题么

    const int64_t now_ms = tinyutil::TimeUtil::NowMs();
    auto p = game_->playerMgr()->GetPlayerByConnId(ctx.conn_id());
    if (p == nullptr || p->role() == nullptr) {
      return ctx.Reply(tinyserver::kRoleNotExist, "");
    }
    std::string payload;
    if (p->role_res() == nullptr) {
      const int32_t rc = db_->LoadMyProperty(p->uid(), &res, &payload);
      std::cout << payload << std::endl;
      if (rc != tinydb::kDbOk) {
        return rc;
      }
      p->setRoleRes(res.role_res());
      p->setMainCity(res.citys()[0]);
    }
    // 更新下资源
    p->UpdateRes(now_ms);
    res.mutable_role_res()->CopyFrom(*p->role_res());
    auto main_city = res.add_citys();
    main_city->set_city_id(p->main_city_id());
    main_city->CopyFrom(p->main_city()->city());
    return 0;
  }

 private:
  std::shared_ptr<Game> game_;
  std::shared_ptr<PlayerStore> db_;
};

}  // namespace slg
