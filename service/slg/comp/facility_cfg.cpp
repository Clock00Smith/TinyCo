#include "service/slg/comp/facility_cfg.hpp"

#include <utility>

#include <rapidjson/document.h>

#include "tinyutil/file_util.hpp"

namespace slg {

namespace {

constexpr size_t kMaxCfgBytes = 4 * 1024 * 1024;

bool ReadInt64(const rapidjson::Value& obj, const char* key, int64_t* out) {
  const auto it = obj.FindMember(key);
  if (it == obj.MemberEnd()) {
    return true;
  }
  if (!it->value.IsInt64()) {
    return false;
  }
  *out = it->value.GetInt64();
  return true;
}

bool ReadInt32(const rapidjson::Value& obj, const char* key, int32_t* out) {
  const auto it = obj.FindMember(key);
  if (it == obj.MemberEnd()) {
    return true;
  }
  if (!it->value.IsInt()) {
    return false;
  }
  *out = it->value.GetInt();
  return true;
}

}  // namespace

int32_t FacilityCfg::Init(const std::string& path) {
  table_.clear();
  type_max_level_.clear();
  max_type_ = 0;
  max_level_ = 0;
  if (path.empty()) {
    return -1;
  }

  std::string data;
  const int32_t rc = tinyutil::FileUtil::ReadAll(path, data, kMaxCfgBytes);
  if (rc != 0) {
    return rc;
  }

  rapidjson::Document doc;
  doc.Parse(data.c_str(), data.size());
  if (doc.HasParseError() || !doc.IsObject()) {
    return -4;
  }

  const auto mt = doc.FindMember("max_type");
  const auto ml = doc.FindMember("max_level");
  if (mt == doc.MemberEnd() || !mt->value.IsInt() || mt->value.GetInt() <= 0 ||
      ml == doc.MemberEnd() || !ml->value.IsInt() || ml->value.GetInt() <= 0) {
    return -5;
  }
  const int32_t max_type = mt->value.GetInt();
  const int32_t max_level = ml->value.GetInt();

  const auto ups = doc.FindMember("upgrades");
  if (ups == doc.MemberEnd() || !ups->value.IsArray()) {
    return -6;
  }

  std::unordered_map<int32_t, FacilityUpgradeCost> table;
  std::unordered_map<int32_t, int32_t> type_max_level;
  table.reserve(ups->value.Size());
  for (const auto& entry : ups->value.GetArray()) {
    if (!entry.IsObject()) {
      return -7;
    }
    const auto type = entry.FindMember("type");
    const auto level = entry.FindMember("level");
    if (type == entry.MemberEnd() || !type->value.IsInt() ||
        level == entry.MemberEnd() || !level->value.IsInt()) {
      return -7;
    }
    const int32_t t = type->value.GetInt();
    const int32_t l = level->value.GetInt();
    // level 是"目标等级"：1 是初始等级，所以要从 1..max_level 里取。
    if (t < 0 || t > max_type || l < 1 || l > max_level) {
      return -7;
    }

    FacilityUpgradeCost cost;
    if (!ReadInt64(entry, "wood", &cost.wood) ||
        !ReadInt64(entry, "iron", &cost.iron) ||
        !ReadInt64(entry, "stone", &cost.stone) ||
        !ReadInt64(entry, "grain", &cost.grain) ||
        !ReadInt32(entry, "up_time", &cost.up_time)) {
      return -7;
    }
    if (cost.wood < 0 || cost.iron < 0 || cost.stone < 0 || cost.grain < 0 ||
        cost.up_time < 0) {
      return -7;
    }
    if (!table.emplace(Key(t, l), std::move(cost)).second) {
      return -8;
    }
    auto& tmax = type_max_level[t];
    if (l > tmax) {
      tmax = l;
    }
  }

  table_ = std::move(table);
  type_max_level_ = std::move(type_max_level);
  max_type_ = max_type;
  max_level_ = max_level;
  return 0;
}

int32_t FacilityCfg::max_level(int32_t type) const {
  const auto it = type_max_level_.find(type);
  return it == type_max_level_.end() ? 0 : it->second;
}

const FacilityUpgradeCost* FacilityCfg::GetUpgrade(int32_t type,
                                                   int32_t cur_level) const {
  if (cur_level < 0 || cur_level >= max_level(type)) {
    return nullptr;
  }
  const auto it = table_.find(Key(type, cur_level + 1));
  return it == table_.end() ? nullptr : &it->second;
}

}  // namespace slg
