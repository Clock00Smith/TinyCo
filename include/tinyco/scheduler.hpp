#pragma once
#include <queue>
#include <vector>
#include <map>
#include "tinyco/coroutine.hpp"
namespace tinyco {
class Scheduler {
  struct Timer {
    Coroutine* coroutine;
    std::chrono::steady_clock::time_point deadline;
    int32_t task_id;

    bool operator>(const Timer& other) const { return deadline > other.deadline; }
  };

 public:
  Scheduler();
  ~Scheduler();

  void Run();
  void RunOnce();
  void Add(Coroutine& coroutine);
  void Cancel(Coroutine& coroutine);

  bool IsRunning() const;

 private:
  int32_t task_id{0};
  std::deque<Coroutine*> coroutines_{};
  std::priority_queue<Timer, std::vector<Timer>, std::greater<Timer>> timers_{};
  std::map<int32_t, bool> cancelled_tasks_;
  std::thread::id owner_;
  bool running_{false};
};
}  // namespace tinyco