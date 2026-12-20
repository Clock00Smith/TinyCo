#pragma once
#include <vector>

#include "game_comp.hpp"
#include "service/slg/pb/slg.pb.h"
namespace slg {
class City : public GameComp {
 public:
  struct Facility {
    int32_t type;
    int32_t level;
    int64_t up_time;
  };
  void Tick() override { return; }
  int32_t city_id() const { return city_id_; }
  const std::vector<Facility>& facilities() const { return facilities_; }

  void setFacilities(std::vector<Facility> facs) { facilities_ = std::move(facs); }
  void setCityId(int32_t city_id) { city_id_ = city_id; }
  void setCity(const slg::MapRoleCity& city) {
    city_id_ = city.city_id();
    city_.CopyFrom(city);
  }
  slg::MapRoleCity& city() {
    return city_;
  }
  int32_t GetFacLevel(int32_t ftype) const {
    for (const auto& fac : facilities_) {
      if (fac.type == ftype) {
        return fac.level;
      }
    }
    return 0;
  }
  bool HasFacility(int32_t ftype) const {
    for (const auto& fac : facilities_) {
      if (fac.type == ftype) {
        return true;
      }
    }
    return false;
  }
  int64_t GetFacilityUpTime(int32_t ftype) const {
    for (const auto& fac : facilities_) {
      if (fac.type == ftype) {
        return fac.up_time;
      }
    }
    return 0;
  }
  bool SetFacilityUpTime(int32_t ftype, int64_t up_time) {
    for (auto& fac : facilities_) {
      if (fac.type == ftype) {
        fac.up_time = up_time;
        return true;
      }
    }
    return false;
  }
  // 升级到点：等级 +1，up_time 清 0（0 = 该级已完成）。
  bool FinishFacilityUpgrade(int32_t ftype) {
    for (auto& fac : facilities_) {
      if (fac.type == ftype) {
        ++fac.level;
        fac.up_time = 0;
        return true;
      }
    }
    return false;
  }

 private:
  int32_t city_id_;
  std::vector<Facility> facilities_;
  slg::MapRoleCity city_;
};
}  // namespace slg