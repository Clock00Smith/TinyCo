#include "service/slg/comp/player.hpp"

#include <iostream>
#include <utility>
#include <vector>

#include "service/slg/comp/city.hpp"
#include "service/slg/comp/facility_cfg.hpp"
#include "service/slg/pb/slg.pb.h"
#include "tinyutil/time_util.hpp"

namespace slg {

Player::Player(int32_t conn_id, int32_t uid, const std::string& session,
               const FacilityCfg* facility_cfg)
    : conn_id_(conn_id), uid_(uid), session_(session), facility_cfg_(facility_cfg) {}

Player::~Player() = default;

void Player::Tick() {
  const int64_t now_ms = tinyutil::TimeUtil::NowMs();
  if (now_ms - last_tick_ms_ < 1000) {
    return;
  }

  // 20s 结算一次
  if (now_ms - last_settle_ts_ > 20 * 1000) {
    UpdateRes(now_ms);
  }

  // 设施升级到点了
  CheckFacilityUpgrade(now_ms);

  last_tick_ms_ = now_ms;
  std::cout << "Tick " << uid_ << " " << last_settle_ts_ << std::endl;
}

void Player::setRole(std::shared_ptr<Role> role) { role_ = std::move(role); }

void Player::setMainCity(std::shared_ptr<City> city) {
  main_city_ = std::move(city);
  main_city_id_ = main_city_ != nullptr ? main_city_->city_id() : 0;
}

void Player::setMainCity(const slg::MapRoleCity& city) {
  if (main_city_ == nullptr) {
    main_city_ = std::make_shared<City>();
  }
  main_city_id_ = city.city_id();
  main_city_->setCity(city);
}

void Player::setRoleRes(std::shared_ptr<RoleRes> role_res) {
  role_res_ = std::move(role_res);
  if (role_res_ != nullptr) {
    last_settle_ts_ = role_res_->last_settle_ts();
  }
}

void Player::setRoleRes(const slg::RoleRes& role_res) {
  if (role_res_ == nullptr) {
    role_res_ = std::make_shared<RoleRes>();
  }
  role_res_->CopyFrom(role_res);
  last_settle_ts_ = role_res.last_settle_ts();
}

void Player::UpdateRes(int64_t now_ms) {
  if (role_res_ == nullptr || last_settle_ts_ < 0) {
    return;
  }
  if (now_ms - last_settle_ts_ > 20 * 1000) {
    role_res_->set_grain(role_res_->grain() + role_res_->grain_yield());
    role_res_->set_iron(role_res_->iron() + role_res_->iron_yield());
    role_res_->set_gold(role_res_->gold() + role_res_->gold_yield());
    role_res_->set_wood(role_res_->wood() + role_res_->wood_yield());
    role_res_->set_stone(role_res_->stone() + role_res_->stone_yield());
    last_settle_ts_ = now_ms;
    role_res_->set_last_settle_ts(now_ms);
    std::cout << "Update res" << std::endl;
  }
}

void Player::CheckFacilityUpgrade(int64_t now_ms) {
  if (main_city_ == nullptr || facility_cfg_ == nullptr) {
    return;
  }
  const int64_t now_sec = now_ms / 1000;

  std::vector<int32_t> done;
  for (const auto& fac : main_city_->facilities()) {
    if (fac.up_time == 0) {
      continue;
    }
    const FacilityUpgradeCost* cost = facility_cfg_->GetUpgrade(fac.type, fac.level);
    if (cost == nullptr) {
      continue;
    }
    if (now_sec < fac.up_time + cost->up_time) {
      continue;
    }
    done.push_back(fac.type);
  }
  for (int32_t ftype : done) {
    if (main_city_->FinishFacilityUpgrade(ftype)) {
      std::cout << "Facility upgrade done " << uid_ << " type=" << ftype
                << " level=" << main_city_->GetFacLevel(ftype) << std::endl;
      facility_done_.push_back(FacilityDone{main_city_id_, ftype,
                                            main_city_->GetFacLevel(ftype)});
    }
  }
}

std::vector<Player::FacilityDone> Player::TakeFacilityDone() {
  std::vector<FacilityDone> out;
  out.swap(facility_done_);
  return out;
}

const char* UpgradeCodeName(int32_t code) {
  switch (code) {
    case kUpgradeOk: return "ok";
    case kUpgradeNoCity: return "no_city";
    case kUpgradeNoCfg: return "no_cfg";
    case kUpgradeCityMismatch: return "city_mismatch";
    case kUpgradeBadType: return "bad_type";
    case kUpgradeNoFacility: return "no_facility";
    case kUpgradeInProgress: return "in_progress";
    case kUpgradeMaxLevel: return "max_level";
    case kUpgradeNoConfig: return "no_config";
    case kUpgradeNoRoleRes: return "no_role_res";
    case kUpgradeNoWood: return "not_enough_wood";
    case kUpgradeNoIron: return "not_enough_iron";
    case kUpgradeNoStone: return "not_enough_stone";
    case kUpgradeNoGrain: return "not_enough_grain";
    default: return "unknown";
  }
}

int32_t Player::CanUpgradeFac(int32_t city_id, int32_t ftype) const {
  if (main_city_ == nullptr) {
    return kUpgradeNoCity;
  }
  if (facility_cfg_ == nullptr) {
    return kUpgradeNoCfg;
  }
  if (main_city_id_ != city_id) {
    return kUpgradeCityMismatch;
  }
  if (ftype < 0 || ftype > facility_cfg_->max_type()) {
    return kUpgradeBadType;
  }
  if (!main_city_->HasFacility(ftype)) {
    return kUpgradeNoFacility;
  }
  // 这个设施已经在升级了
  if (main_city_->GetFacilityUpTime(ftype) != 0) {
    return kUpgradeInProgress;
  }
  const int32_t fac_level = GetFacLevel(city_id, ftype);
  const int32_t max_level = facility_cfg_->max_level(ftype);
  if (max_level <= 0) {
    return kUpgradeNoConfig;
  }
  if (fac_level < 0 || fac_level >= max_level) {
    return kUpgradeMaxLevel;
  }
  const FacilityUpgradeCost* cost = facility_cfg_->GetUpgrade(ftype, fac_level);
  if (cost == nullptr) {
    return kUpgradeNoConfig;
  }
  if (role_res_ == nullptr) {
    return kUpgradeNoRoleRes;
  }
  if (role_res_->wood() < cost->wood) {
    return kUpgradeNoWood;
  }
  if (role_res_->iron() < cost->iron) {
    return kUpgradeNoIron;
  }
  if (role_res_->stone() < cost->stone) {
    return kUpgradeNoStone;
  }
  if (role_res_->grain() < cost->grain) {
    return kUpgradeNoGrain;
  }
  return kUpgradeOk;
}

int32_t Player::UpgradeFac(int32_t city_id, int32_t ftype) {
  const int32_t rc = CanUpgradeFac(city_id, ftype);
  if (rc != kUpgradeOk) {
    return rc;
  }
  const int32_t cur_level = GetFacLevel(city_id, ftype);
  const FacilityUpgradeCost* cost = facility_cfg_->GetUpgrade(ftype, cur_level);
  if (cost == nullptr) {
    return kUpgradeNoConfig;
  }

  role_res_->set_wood(role_res_->wood() - cost->wood);
  role_res_->set_iron(role_res_->iron() - cost->iron);
  role_res_->set_stone(role_res_->stone() - cost->stone);
  role_res_->set_grain(role_res_->grain() - cost->grain);

  if (!main_city_->SetFacilityUpTime(ftype, tinyutil::TimeUtil::NowMs() / 1000)) {
    role_res_->set_wood(role_res_->wood() + cost->wood);
    role_res_->set_iron(role_res_->iron() + cost->iron);
    role_res_->set_stone(role_res_->stone() + cost->stone);
    role_res_->set_grain(role_res_->grain() + cost->grain);
    return kUpgradeNoFacility;
  }
  return kUpgradeOk;
}

void Player::RollbackUpgradeFac(int32_t city_id, int32_t ftype) {
  if (main_city_ == nullptr || role_res_ == nullptr || facility_cfg_ == nullptr) {
    return;
  }
  const int32_t cur_level = GetFacLevel(city_id, ftype);
  const FacilityUpgradeCost* cost = facility_cfg_->GetUpgrade(ftype, cur_level);
  if (cost != nullptr) {
    role_res_->set_wood(role_res_->wood() + cost->wood);
    role_res_->set_iron(role_res_->iron() + cost->iron);
    role_res_->set_stone(role_res_->stone() + cost->stone);
    role_res_->set_grain(role_res_->grain() + cost->grain);
  }
  main_city_->SetFacilityUpTime(ftype, 0);
}

int32_t Player::GetFacLevel(int32_t city_id, int32_t ftype) const {
  (void)city_id;
  return main_city_->GetFacLevel(ftype);
}

}  // namespace slg
