#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>

namespace slg {

struct FacilityUpgradeCost {
  int64_t wood = 0;
  int64_t iron = 0;
  int64_t stone = 0;
  int64_t grain = 0;
  int32_t up_time = 0;  // 升到这一级要多少秒
};

// 设施升级配置表（conf/facility.json）。
//
// 一条记录描述"升到 level 这一级"的花费；查询时给的是当前等级，
// 内部去找 level = cur_level + 1 那条。
class FacilityCfg {
 public:
  // 0 成功；-1 打不开；-2 文件过大；-3 读出错；-4 JSON 语法错；
  // -5 max_type/max_level 缺失或非法；-6 upgrades 缺失或不是数组；
  // -7 某条字段非法；-8 type+level 重复。
  int32_t Init(const std::string& path);

  // 从 cur_level 升到 cur_level+1 的花费；满级或没配返回 nullptr。
  const FacilityUpgradeCost* GetUpgrade(int32_t type, int32_t cur_level) const;

  int32_t max_type() const { return max_type_; }
  int32_t max_level() const { return max_level_; }
  // 某个设施（type）自己的满级，没配返回 0。
  int32_t max_level(int32_t type) const;

 private:
  static int32_t Key(int32_t type, int32_t level) { return type * 100 + level; }

  std::unordered_map<int32_t, FacilityUpgradeCost> table_;
  std::unordered_map<int32_t, int32_t> type_max_level_;
  int32_t max_type_ = 0;
  int32_t max_level_ = 0;
};

}  // namespace slg
