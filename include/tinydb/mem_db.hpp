#pragma once
#include <map>
#include "tinyco/coroutine.hpp"
#include "db.hpp"
namespace tinydb {
class MemDb : public DB {
 public:
  MemDb() {}
  ~MemDb() override {}
  int32_t Init() override { return 0; }
  int32_t Load(const std::string& table, int64_t key, std::string& data) override {
    tinyco::Coroutine::SleepFor(std::chrono::milliseconds(20));
    auto table_itr = db_.find(table);
    if (table_itr == db_.end()) {
      return -1;
    }
    auto itr = table_itr->second.find(key);
    if (itr == table_itr->second.end()) {
      return -1;
    }
    data = itr->second;
    return 0;
  }

  int32_t Save(const std::string& table, int64_t key, const std::string& data) override {
    tinyco::Coroutine::SleepFor(std::chrono::milliseconds(20));
    auto table_itr = db_.find(table);
    if (table_itr == db_.end()) {
      db_[table] = std::map<int32_t, std::string>();
    }
    db_[table][key] = data;
    return 0;
  }

 private:
  std::map<std::string, std::map<int32_t, std::string>> db_;
};
}  // namespace tinydb