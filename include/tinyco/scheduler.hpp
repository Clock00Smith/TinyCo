#pragma once
#include <queue>
#include <vector>
#include <map>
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
  Coroutine::State Status(int32_t coid);

  bool IsRunning() const;

 private:
  int32_t task_id{0};
  std::map<int32_t, std::unique_ptr<Coroutine>> coroutines_;
  // std::vector<int32_t> coroutines_{};
  std::priority_queue<Timer, std::vector<Timer>, std::greater<Timer>> timers_{};
  std::map<int32_t, bool> cancelled_tasks_;
  std::thread::id owner_;
  bool running_{false};
  static int32_t g_timer_id_;
  static int32_t g_co_id_;
};
}  // namespace tinyco