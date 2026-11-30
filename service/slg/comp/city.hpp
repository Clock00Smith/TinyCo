#pragma once
#include <vector>

#include "game_comp.hpp"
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

 private:
  int32_t city_id_;
  std::vector<Facility> facilities_;
};
}  // namespace slg