#pragma once
#include <iostream>

#include "tinyserver/typed_handler.hpp"
#include "service/slg/pb/slg.pb.h"
#include "service/slg/comp/game.hpp"
#include "service/slg/data/player_store.hpp"
#include "service/slg/data/db_defs.hpp"

namespace slg {
class CityFacilitiesHandler : public tinyserver::ProtoHandler<slg::CityFacilitiesReq, slg::CityFacilitiesRes> {
 public:
  CityFacilitiesHandler(std::shared_ptr<Game> game, std::shared_ptr<PlayerStore> ps) : game_(game), db_(ps) {}
  int32_t Handle(tinyserver::MsgContext& ctx, const slg::CityFacilitiesReq& req, slg::CityFacilitiesRes& res) override {
    auto p = game_->playerMgr()->GetPlayerByConnId(ctx.conn_id());
    if (p == nullptr) {
      // 先偷懒了, 正常来说一定会有的
      return -1;
    }
    std::shared_ptr<City> city = p->main_city();
    if (city == nullptr) {
      return -1;
    }
    if (city->facilities().size() == 0) {
      // load 一下
      int32_t ret = db_->LoadCity(p->uid(), req.city_id(), *city);
      if (ret) {
        return ret;
      }
    }

    res.set_city_id(city->city_id());
    for (auto f : city->facilities()) {
      auto fac = res.add_facilities();
      fac->set_level(f.level);
      fac->set_type(f.type);
      fac->set_up_time(f.up_time);
    }
    return 0;
  }

 private:
  std::shared_ptr<Game> game_;
  std::shared_ptr<PlayerStore> db_;
};

class CityUpFacilityHandler : public tinyserver::ProtoHandler<slg::CityUpFacilityReq, slg::CityUpFacilityRes> {
 public:
  CityUpFacilityHandler(std::shared_ptr<Game> game, std::shared_ptr<PlayerStore> ps) : game_(game), db_(ps) {}
  int32_t Handle(tinyserver::MsgContext& ctx, const slg::CityUpFacilityReq& req, slg::CityUpFacilityRes& res) override {
    // 和 city.facilities / role.myProperty 一样按连接找，信封里的 uid 客户端不一定带
    auto p = game_->playerMgr()->GetPlayerByConnId(ctx.conn_id());
    if (p == nullptr) {
      std::cout << "city.upFacility failed conn=" << ctx.conn_id() << " no_player" << std::endl;
      return ctx.Reply(tinyserver::kMsgErrInternal, "");
    }

    const int32_t city_id = static_cast<int32_t>(req.city_id());
    const int32_t ftype = req.f_type();

    if (p->role() == nullptr) {
      std::cout << "city.upFacility failed uid=" << p->uid() << " no_role" << std::endl;
      return ctx.Reply(tinyserver::kMsgErrInternal, "");
    }
    // 还没从库里加载过设施就先加载，不然 HasFacility 会判 false
    auto city = p->main_city();
    if (city != nullptr && city->facilities().empty()) {
      const int32_t load_rc = db_->LoadCity(p->uid(), city_id, *city);
      if (load_rc != tinydb::kDbOk) {
        std::cout << "city.upFacility failed load_city rc=" << load_rc << std::endl;
        return ctx.Reply(tinyserver::kMsgErrInternal, "");
      }
    }
    const int32_t up_rc = p->UpgradeFac(city_id, ftype);
    if (up_rc != kUpgradeOk) {
      std::cout << "city.upFacility failed uid=" << p->uid() << " city=" << city_id
                << " ftype=" << ftype << " rc=" << up_rc
                << " (" << UpgradeCodeName(up_rc) << ")" << std::endl;
      return ctx.Reply(up_rc, "");
    }

    const int32_t db_rc = db_->SaveFacilityUpgrade(
        static_cast<int64_t>(p->role()->rid()), city_id, ftype,
        p->main_city()->GetFacilityUpTime(ftype), *p->role_res());
    if (db_rc != tinydb::kDbOk) {
      std::cout << "city.upFacility failed save db_rc=" << db_rc << std::endl;
      p->RollbackUpgradeFac(city_id, ftype);
      return ctx.Reply(tinyserver::kMsgErrInternal, "");
    }

    res.set_city_id(req.city_id());
    if (city != nullptr) {
      for (const auto& f : city->facilities()) {
        if (f.type == ftype) {
          auto* out = res.mutable_facility();
          out->set_type(f.type);
          out->set_level(f.level);
          out->set_up_time(f.up_time);
          break;
        }
      }
    }
    if (p->role_res() != nullptr) {
      res.mutable_role_res()->CopyFrom(*p->role_res());
    }
    return 0;
  }

 private:
  std::shared_ptr<Game> game_;
  std::shared_ptr<PlayerStore> db_;
};
}  // namespace slg