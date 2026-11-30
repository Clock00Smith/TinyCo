#pragma once
#include "tinyserver/typed_handler.hpp"
#include "service/slg/pb/slg.pb.h"
#include "service/slg/comp/game.hpp"
#include "service/slg/data/player_store.hpp"
#include "service/slg/data/db_defs.hpp"

namespace slg {
class CityFacilitiesHandler : public tinyserver::ProtoHandler<slg::CityFacilitiesReq, slg::CityFacilitiesRes> {
 public:
  CityFacilitiesHandler(std::shared_ptr<Game> game, std::shared_ptr<PlayerStore> ps) : game_(game), db_(ps) {}
  int32_t Handle(tinyserver::MsgContext& ctx, const slg::CityFacilitiesReq& req,
                 slg::CityFacilitiesRes& res) override {
    auto p = game_->playerMgr()->GetPlayerByConnId(ctx.conn_id());
    if (p == nullptr) {
      // 先偷懒了, 正常来说一定会有的
      return -1;
    }
    std::shared_ptr<City> city = p->city();
    if (city == nullptr) {
      city = std::make_shared<City>();
      city->setCityId(req.city_id());
      // load 一下
      int32_t ret = db_->LoadCity(p->uid(), req.city_id(), *city);
      if (ret) {
        return ret;
      }
      p->setCity(city);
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
  int32_t Handle(tinyserver::MsgContext& ctx, const slg::CityUpFacilityReq& req,
                 slg::CityUpFacilityRes& res) override {
    return 0;
  }

 private:
  std::shared_ptr<Game> game_;
  std::shared_ptr<PlayerStore> db_;
};
}  // namespace slg