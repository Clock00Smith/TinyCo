#pragma once
#include <cstdint>
#include <map>
#include <queue>
#include <vector>
#include <mutex>

#include "tinyco/coroutine.hpp"
namespace tinyco {
class Scheduler {
  struct Timer {
    std::chrono::steady_clock::time_point deadline;
    int32_t task_id;
    int32_t timer_id;

    bool operator>(const Timer& other) const { return deadline > other.deadline; }
  };

 public:
  Scheduler();
  ~Scheduler();

  void Run();
  int32_t RunOnce();
  int32_t Add(std::unique_ptr<Coroutine> coroutine);

  int32_t Cancel(int32_t coid);
  void Wake(int32_t coid);
  void PostWake(int32_t coid);
  void WakeAll();
  Coroutine::State Status(int32_t coid);

  bool IsRunning() const;

  size_t CoCount() const { return coroutines_.size(); }
  int64_t LastTickUs() const { return last_tick_us_; }
  int64_t MaxTickUs() const { return max_tick_us_; }

 private:
  int32_t task_id{0};
  std::map<int32_t, std::unique_ptr<Coroutine>> coroutines_;
  // std::vector<int32_t> coroutines_{};
  std::priority_queue<Timer, std::vector<Timer>, std::greater<Timer>> timers_{};

  std::vector<int32_t> wake_list_;
  std::vector<int32_t> wake_buff_;
  std::mutex wake_mu_;

  std::thread::id owner_;
  bool running_{false};
  int64_t last_tick_us_{0};
  int64_t max_tick_us_{0};
  static int32_t g_timer_id_;
  static int32_t g_co_id_;
};
}  // namespace tinyco
