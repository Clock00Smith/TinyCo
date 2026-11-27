#pragma once

#include <cstdint>
#include <fstream>
#include <string>
#include <utility>
#include "game_comp.hpp"
namespace demo {

class GameMap : public GameComp {
 public:
  static constexpr size_t kMaxConfigBytes = 64 * 1024 * 1024;

  explicit GameMap(std::string cfg) : map_config_path_(std::move(cfg)) {}
  ~GameMap() override {}
  int32_t Init() {
    if (map_config_path_.empty()) {
      return -1;
    }
    std::ifstream config(map_config_path_, std::ios::in | std::ios::binary);
    if (!config.is_open()) {
      return -1;
    }

    std::string data;
    char buf[64 * 1024];
    for (;;) {
      config.read(buf, sizeof(buf));
      const size_t got = static_cast<size_t>(config.gcount());
      if (got == 0) {
        break;
      }
      if (data.size() + got > kMaxConfigBytes) {
        map_config_.clear();
        return -2;
      }
      data.append(buf, got);
    }
    if (config.bad()) {
      map_config_.clear();
      return -3;
    }

    map_config_ = std::move(data);
    return 0;
  }

  const std::string& Raw() const { return map_config_; }
  size_t Size() const { return map_config_.size(); }
  const std::string& Path() const { return map_config_path_; }
  bool Empty() const { return map_config_.empty(); }

  void Tick() override { return; }

 private:
  std::string map_config_path_;
  std::string map_config_;
};

}  // namespace demo
