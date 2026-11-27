#pragma once

#include <chrono>
#include <cstdint>
#include <iostream>
#include <string>

#include "service/demo/comp/game.hpp"
#include "service/demo/data/db_defs.hpp"
#include "service/demo/data/player_store.hpp"
#include "service/demo/pb/slg.pb.h"
#include "tinyserver/handler.hpp"
#include "tinyserver/typed_handler.hpp"

namespace demo {

// 当前毫秒时间戳（客户端拿它和 Date.now() 对齐）
inline int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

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
class RoleEnterServerHandler
    : public tinyserver::ProtoHandler<demo::RoleEnterServerReq, demo::RoleEnterServerRes> {
 public:
  RoleEnterServerHandler(std::shared_ptr<Game> game, std::shared_ptr<PlayerStore> db)
      : game_(game), db_(db) {}

  int32_t Handle(tinyserver::MsgContext& ctx, const demo::RoleEnterServerReq& req,
                 demo::RoleEnterServerRes& res) override {
    const int64_t now_ms = NowMs();

    auto p = game_->playerMgr()->GetPlayerBySession(req.session());
    if (p == nullptr || p->role() == nullptr) {
      // code 9 表示"没有角色"，客户端弹建角色面板；此时 msg 里也必须带 time
      return ctx.Reply(tinyserver::kRoleNotExist,
                       "{\"time\":" + std::to_string(now_ms) + "}");
    }

    std::string payload;
    const int32_t rc = db_->LoadEnterData(p->uid(), &res, &payload);
    if (rc != tinydb::kDbOk) {
      return ctx.Reply(ToReplyCode(rc), "");
    }

    if (!payload.empty() && payload.back() == '}') {
      payload.pop_back();
      payload += ",\"time\":" + std::to_string(now_ms) + ",\"token\":\"\"}";
    }
    res.set_time(now_ms);
    res.set_token("");

    return ctx.Reply(tinyserver::kMsgOk, payload);
  }

 private:
  std::shared_ptr<Game> game_;
  std::shared_ptr<PlayerStore> db_;
};

// role.create
class RoleCreateHandler
    : public tinyserver::ProtoHandler<demo::RoleCreateReq, demo::RoleCreateRes> {
 public:
  RoleCreateHandler(std::shared_ptr<Game> game, std::shared_ptr<PlayerStore> db)
      : game_(game), db_(db) {}

  int32_t Handle(tinyserver::MsgContext& ctx, const demo::RoleCreateReq& req,
                 demo::RoleCreateRes& res) override {
    auto role = std::make_shared<demo::Role>();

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

    rc = db_->CreateRole(req.uid(), role);
    if (rc != tinydb::kDbOk) {
      return ctx.Reply(ToReplyCode(rc), "");
    }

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
class RoleMyPropertyHandler
    : public tinyserver::ProtoHandler<demo::RoleMyPropertyReq, demo::RoleMyPropertyRes> {
 public:
  RoleMyPropertyHandler(std::shared_ptr<Game> game, std::shared_ptr<PlayerStore> db)
      : game_(game), db_(db) {}

  int32_t Handle(tinyserver::MsgContext& ctx, const demo::RoleMyPropertyReq& req,
                 demo::RoleMyPropertyRes& res) override {
    (void)req;  // 为啥请求体是空的？客户端问题么

    auto p = game_->playerMgr()->GetPlayerByConnId(ctx.conn_id());
    if (p == nullptr || p->role() == nullptr) {
      return ctx.Reply(tinyserver::kRoleNotExist, "");
    }

    std::string payload;
    const int32_t rc = db_->LoadMyProperty(p->uid(), &res, &payload);
    if (rc != tinydb::kDbOk) {
      return ctx.Reply(ToReplyCode(rc), "");
    }
    return ctx.Reply(tinyserver::kMsgOk, payload);
  }

 private:
  std::shared_ptr<Game> game_;
  std::shared_ptr<PlayerStore> db_;
};

}  // namespace demo
