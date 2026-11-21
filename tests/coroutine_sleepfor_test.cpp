#include "tinyco/coroutine.hpp"
#include "tinyco/scheduler.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <csignal>
#include <exception>
#include <functional>
#include <iostream>
#include <memory>
#include <new>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {

using tinyco::Coroutine;
using tinyco::Scheduler;
using Clock = std::chrono::steady_clock;
using Milliseconds = std::chrono::milliseconds;

void Require(bool condition, const char* message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

template <class Exception, class Function>
void ExpectThrow(Function function) {
  bool caught = false;
  try {
    function();
  } catch (const Exception&) {
    caught = true;
  }
  Require(caught, "expected exception was not thrown");
}

void RunIsolated(const std::function<void()>& body) {
  std::cout.flush();
  std::cerr.flush();
  const pid_t child = ::fork();
  Require(child >= 0, "fork isolated scheduler test");
  if (child == 0) {
    const struct rlimit no_core = {0, 0};
    if (::setrlimit(RLIMIT_CORE, &no_core) != 0) {
      ::_exit(2);
    }
    ::alarm(5);
    try {
      body();
    } catch (const std::exception& error) {
      std::cerr << "[ CHILD FAIL ] " << error.what() << std::endl;
      ::_exit(1);
    } catch (...) {
      std::cerr << "[ CHILD FAIL ] unknown exception" << std::endl;
      ::_exit(1);
    }
    ::_exit(0);
  }
  int status = 0;
  pid_t waited;
  do {
    waited = ::waitpid(child, &status, 0);
  } while (waited == -1 && errno == EINTR);
  Require(waited == child, "wait for isolated scheduler test");
  if (WIFSIGNALED(status)) {
    throw std::runtime_error("isolated scheduler test terminated by signal " +
                             std::to_string(WTERMSIG(status)));
  }
  Require(WIFEXITED(status) && WEXITSTATUS(status) == 0, "isolated scheduler test failed");
}

// 协程对象归调度器所有之后，测试手里不再有 Coroutine*，只有一个 id 句柄。
// 所有观察都通过调度器转发，对象即使已被摘除也不会读到一个悬空指针。
class TaskRef {
 public:
  TaskRef() = default;
  TaskRef(Scheduler* scheduler, int64_t id) : scheduler_(scheduler), id_(id) {}

  int64_t id() const { return id_; }
  Coroutine::State GetState() const { return scheduler_->Status(id_); }
  bool HasFinished() const { return GetState() == Coroutine::State::Finished; }
  int32_t Cancel() const { return scheduler_->Cancel(id_); }

 private:
  Scheduler* scheduler_ = nullptr;
  int64_t id_ = 0;
};

// 移交所有权，换回一个 id 句柄。
// id 由 Scheduler 在 Add 时分配，所以句柄只能从 Add 的返回值拿到——
// 在 Add 之前读 GetCoId() 只会得到 -1。
TaskRef Schedule(Scheduler& scheduler, std::unique_ptr<Coroutine> coroutine) {
  const int32_t id = scheduler.Add(std::move(coroutine));
  return TaskRef(&scheduler, id);
}

void SleepForDeadline() {
  Scheduler scheduler;
  Clock::duration elapsed{};
  const Milliseconds requested(30);
  const TaskRef coroutine = Schedule(scheduler, Coroutine::Create([&] {
    const auto start = Clock::now();
    Coroutine::SleepFor(requested);
    elapsed = Clock::now() - start;
  }));
  scheduler.Run();
  Require(coroutine.HasFinished(), "Run must drive sleeping task to completion");
  Require(elapsed >= requested, "SleepFor must not return before its deadline");
  Require(Coroutine::Current() == nullptr, "sleep completion restores caller current");
}

void SleepForDoesNotBlockPeers() {
  Scheduler scheduler;
  const auto owner = std::this_thread::get_id();
  bool peer_ran = false;
  bool peer_ran_before_wakeup = false;
  bool resumed_on_owner = false;
  const TaskRef sleeper = Schedule(scheduler, Coroutine::Create([&] {
    Coroutine::SleepFor(Milliseconds(40));
    peer_ran_before_wakeup = peer_ran;
    resumed_on_owner = std::this_thread::get_id() == owner;
  }));
  const TaskRef peer = Schedule(scheduler, Coroutine::Create([&] { peer_ran = true; }));
  scheduler.Run();
  Require(sleeper.HasFinished() && peer.HasFinished(), "both scheduled tasks finish");
  Require(peer_ran_before_wakeup, "sleep must yield instead of blocking the event loop");
  Require(resumed_on_owner, "timer must resume coroutine on its owner thread");
}

void RepeatedSleepFor() {
  Scheduler scheduler;
  std::array<Clock::duration, 4> elapsed{};
  int completions = 0;
  bool current_preserved = true;
  Coroutine* pointer = nullptr;
  auto owned = Coroutine::Create([&] {
    int local = 17;
    for (std::size_t index = 0; index < elapsed.size(); ++index) {
      const auto start = Clock::now();
      Coroutine::SleepFor(Milliseconds(5));
      elapsed[index] = Clock::now() - start;
      // pointer 只在协程运行期间有效：跑完之后对象归调度器销毁。
      current_preserved = current_preserved && Coroutine::Current() == pointer &&
          pointer->GetState() == Coroutine::State::Running;
      ++local;
      ++completions;
    }
    Require(local == 21, "stack local survives repeated sleeps");
  });
  pointer = owned.get();
  const TaskRef coroutine = Schedule(scheduler, std::move(owned));
  scheduler.Run();
  Require(coroutine.HasFinished() && completions == 4, "each sleep resumes exactly once");
  Require(current_preserved, "each wakeup restores running coroutine context");
  for (const auto duration : elapsed) {
    Require(duration >= Milliseconds(5), "each new wait gets its own deadline");
  }
}

void ConcurrentSleepFor() {
  Scheduler scheduler;
  const std::size_t count = 8;
  std::array<Clock::duration, count> elapsed{};
  std::array<int, count> wakeups{};
  std::vector<TaskRef> tasks;
  tasks.reserve(count);
  for (std::size_t index = 0; index < count; ++index) {
    tasks.push_back(Schedule(scheduler, Coroutine::Create([&, index] {
      const auto start = Clock::now();
      Coroutine::SleepFor(Milliseconds(5 + static_cast<int>(index) * 2));
      elapsed[index] = Clock::now() - start;
      ++wakeups[index];
    })));
  }
  scheduler.Run();
  for (std::size_t index = 0; index < count; ++index) {
    Require(tasks[index].HasFinished() && wakeups[index] == 1, "all sleeping tasks wake exactly once");
    Require(elapsed[index] >= Milliseconds(5 + static_cast<int>(index) * 2),
            "each concurrent task observes its own deadline");
  }
}

void ZeroAndNegativeSleepFor() {
  Scheduler scheduler;
  bool zero_returned = false;
  bool negative_rejected = false;
  const TaskRef coroutine = Schedule(scheduler, Coroutine::Create([&] {
    Coroutine::SleepFor(Milliseconds(0));
    zero_returned = true;
    try {
      Coroutine::SleepFor(Milliseconds(-1));
    } catch (const std::invalid_argument&) {
      negative_rejected = true;
    }
  }));
  scheduler.Run();
  Require(coroutine.HasFinished() && zero_returned, "zero-duration sleep returns normally");
  Require(negative_rejected, "negative sleep duration must be rejected");
}

// 这个协程从未交给调度器，所以仍然由测试直接持有对象。
void SleepForRequiresScheduler() {
  ExpectThrow<std::logic_error>([] { Coroutine::SleepFor(Milliseconds(1)); });
  bool rejected = false;
  Coroutine unscheduled([&] {
    try {
      Coroutine::SleepFor(Milliseconds(1));
    } catch (const std::logic_error&) {
      rejected = true;
    }
  });
  unscheduled.Resume();
  Require(unscheduled.HasFinished() && rejected, "SleepFor requires an active scheduler");
  Require(Coroutine::Current() == nullptr, "invalid sleep preserves caller context");
}

void CancelSleepingCoroutine() {
  Scheduler scheduler;
  int live = 0;
  bool continued = false;
  bool saw_sleeping = false;
  const TaskRef sleeper = Schedule(scheduler, Coroutine::Create([&] {
    struct Lifetime {
      explicit Lifetime(int& live) : live(live) { ++live; }
      ~Lifetime() { --live; }
      int& live;
    } lifetime(live);
    Coroutine::SleepFor(std::chrono::seconds(60));
    continued = true;
  }));
  const TaskRef canceller = Schedule(scheduler, Coroutine::Create([&] {
    saw_sleeping = sleeper.GetState() == Coroutine::State::Waiting && live == 1;
    sleeper.Cancel();
  }));
  scheduler.Run();
  Require(saw_sleeping, "sleeper must be waiting with live stack locals before cancellation");
  Require(sleeper.HasFinished() && canceller.HasFinished(), "cancelled sleep finishes without waiting for deadline");
  Require(live == 0 && !continued, "cancellation unwinds locals without running task tail");
  Require(Coroutine::Current() == nullptr, "cancellation restores scheduler caller context");
  scheduler.Run();
}

void EmptySchedulerReturns() {
  Scheduler scheduler;
  scheduler.Run();
  scheduler.Run();
  Require(Coroutine::Current() == nullptr, "empty scheduler returns without changing current coroutine");
}

void SchedulerYieldRoundRobin() {
  RunIsolated([] {
    Scheduler scheduler;
    std::vector<int> order;
    const TaskRef first = Schedule(scheduler, Coroutine::Create([&] {
      for (int round = 0; round < 3; ++round) {
        order.push_back(round * 2 + 1);
        Coroutine::Yield();
      }
    }));
    const TaskRef second = Schedule(scheduler, Coroutine::Create([&] {
      for (int round = 0; round < 3; ++round) {
        order.push_back(round * 2 + 2);
        Coroutine::Yield();
      }
    }));
    scheduler.Run();
    Require(first.HasFinished() && second.HasFinished(), "scheduler must requeue ordinary yields");
    Require(order == std::vector<int>({1, 2, 3, 4, 5, 6}), "ready tasks run in FIFO round-robin order");
  });
}

void OverdueTimersWakeInDeadlineOrder() {
  RunIsolated([] {
    Scheduler scheduler;
    std::vector<int> order;
    const TaskRef longer = Schedule(scheduler, Coroutine::Create([&] {
      Coroutine::SleepFor(Milliseconds(30));
      order.push_back(0);
    }));
    const TaskRef shorter = Schedule(scheduler, Coroutine::Create([&] {
      Coroutine::SleepFor(Milliseconds(5));
      order.push_back(1);
    }));
    // 阻塞到两个期限都过期，制造「积压的到期定时器」。
    Schedule(scheduler, Coroutine::Create([] { std::this_thread::sleep_for(Milliseconds(40)); }));
    scheduler.Run();
    Require(longer.HasFinished() && shorter.HasFinished() && order.size() == 2,
            "all overdue timers wake exactly once");
    Require(order == std::vector<int>({1, 0}), "overdue timers wake by deadline, not registration order");
  });
}

void CancelWaitingFromCaller() {
  RunIsolated([] {
    Scheduler scheduler;
    bool continued = false;
    const TaskRef sleeper = Schedule(scheduler, Coroutine::Create([&] {
      Coroutine::SleepFor(std::chrono::seconds(60));
      continued = true;
    }));
    // 推进一帧就够了：异常不再用来"中途打断 Run"，观察点由调用方自己控制。
    scheduler.RunOnce();
    Require(Coroutine::Current() == nullptr && sleeper.GetState() == Coroutine::State::Waiting,
            "caller can observe a sleeping task after one frame");
    Require(sleeper.Cancel() == 0, "cancelling a waiting task must be accepted");
    Require(sleeper.HasFinished() && !continued, "caller cancellation unwinds sleeping task synchronously");
    Require(sleeper.Cancel() != 0, "cancelling an already finished task must report it is gone");
    scheduler.Run();
  });
}

void TaskFailureIsIsolated() {
  RunIsolated([] {
    Scheduler scheduler;
    bool sleeper_woke = false;
    bool failing_ran = false;
    int peer_progress = 0;
    const TaskRef sleeper = Schedule(scheduler, Coroutine::Create([&] {
      Coroutine::SleepFor(Milliseconds(5));
      sleeper_woke = true;
    }));
    const TaskRef failing = Schedule(scheduler, Coroutine::Create([&] {
      failing_ran = true;
      throw std::runtime_error("scheduled failure");
    }));
    const TaskRef peer = Schedule(scheduler, Coroutine::Create([&] {
      ++peer_progress;
      Coroutine::Yield();
      ++peer_progress;
    }));
    // 协程里的异常不再穿出调度器：Run 正常返回，由调度器记录错误码。
    scheduler.Run();
    Require(failing_ran, "failing task actually ran");
    Require(failing.HasFinished() && Coroutine::Current() == nullptr,
            "failed task finishes without disturbing the caller context");
    Require(peer.HasFinished() && peer_progress == 2,
            "one task's exception must not stop its peers in the same frame");
    Require(sleeper.HasFinished() && sleeper_woke,
            "a sleeping task still completes after a peer threw");
    Require(!scheduler.IsRunning(), "Run restores inactive state after a task failure");
  });
}

void RunThreadAffinityPreservesQueue() {
  RunIsolated([] {
    Scheduler scheduler;
    int executions = 0;
    bool rejected = false;
    std::exception_ptr unexpected;
    const TaskRef coroutine = Schedule(scheduler, Coroutine::Create([&] { ++executions; }));
    std::thread worker([&] {
      try {
        scheduler.Run();
      } catch (const std::logic_error&) {
        rejected = true;
      } catch (...) {
        unexpected = std::current_exception();
      }
    });
    worker.join();
    scheduler.Run();
    const bool retained = coroutine.HasFinished() && executions == 1;
    if (!coroutine.HasFinished()) {
      coroutine.Cancel();
    }
    if (unexpected) {
      std::rethrow_exception(unexpected);
    }
    Require(rejected && retained, "rejected cross-thread Run must not pop or lose the owner's ready task");
  });
}

void RunningFlagRestoredOnReturn() {
  RunIsolated([] {
    Scheduler scheduler;
    bool active_inside = false;
    Require(!scheduler.IsRunning(), "scheduler initially inactive");
    const TaskRef coroutine = Schedule(scheduler, Coroutine::Create([&] { active_inside = scheduler.IsRunning(); }));
    scheduler.Run();
    Require(active_inside && coroutine.HasFinished(), "Run exposes active state inside its task");
    Require(!scheduler.IsRunning(), "normal Run return restores inactive state");
    scheduler.Run();
    Require(!scheduler.IsRunning(), "empty Run return also restores inactive state");
  });
}

void RunningFlagRestoredAfterFailure() {
  RunIsolated([] {
    Scheduler scheduler;
    bool failing_ran = false;
    const TaskRef failing = Schedule(scheduler, Coroutine::Create([&] {
      failing_ran = true;
      throw std::runtime_error("run flag failure");
    }));
    // 异常被隔离，Run 不抛：这里只关心运行标志有没有复位。
    scheduler.Run();
    Require(failing_ran && failing.HasFinished() && Coroutine::Current() == nullptr,
            "failed task finishes and restores caller current");
    Require(!scheduler.IsRunning(), "Run restores inactive state after a task failure");
    scheduler.Run();
    Require(!scheduler.IsRunning(), "subsequent empty Run keeps inactive state");
  });
}

void ReentrantRunRejected() {
  RunIsolated([] {
    Scheduler scheduler;
    bool rejected = false;
    bool active_preserved = false;
    int peer_runs = 0;
    const TaskRef first = Schedule(scheduler, Coroutine::Create([&] {
      try {
        scheduler.Run();
      } catch (const std::logic_error&) {
        rejected = true;
      }
      active_preserved = scheduler.IsRunning();
    }));
    const TaskRef peer = Schedule(scheduler, Coroutine::Create([&] { ++peer_runs; }));
    scheduler.Run();
    Require(rejected && active_preserved && peer_runs == 1, "recursive Run must reject without consuming the outer queue");
    Require(first.HasFinished() && peer.HasFinished(), "recursive Run rejection leaves both tasks finished");
  });
}

void CancelReadyPreservesPeerOrder() {
  RunIsolated([] {
    Scheduler scheduler;
    bool target_ran = false;
    std::vector<int> order;
    // 注册顺序本身是断言的一部分：canceller 必须先于 target 注册，
    // 否则 target 会在被取消之前就跑掉。id 由 Add 返回，所以先占位再赋值。
    TaskRef target;
    Schedule(scheduler, Coroutine::Create([&] { target.Cancel(); }));
    const TaskRef first = Schedule(scheduler, Coroutine::Create([&] { order.push_back(1); }));
    target = Schedule(scheduler, Coroutine::Create([&] { target_ran = true; }));
    const TaskRef second = Schedule(scheduler, Coroutine::Create([&] { order.push_back(2); }));
    scheduler.Run();
    Require(target.HasFinished() && !target_ran, "queued ready cancellation must not execute entry");
    Require(first.HasFinished() && second.HasFinished() && order == std::vector<int>({1, 2}),
            "removing a middle ready task preserves all remaining peers in FIFO order");
  });
}

void SchedulerCancelRejectsWrongOwner() {
  RunIsolated([] {
    Scheduler owner;
    Scheduler other;
    int target_runs = 0;
    int peer_runs = 0;
    const TaskRef target = Schedule(owner, Coroutine::Create([&] { ++target_runs; }));
    const TaskRef peer = Schedule(other, Coroutine::Create([&] { ++peer_runs; }));
    const int32_t foreign = other.Cancel(target.id());
    owner.Run();
    other.Run();
    Require(foreign != 0, "scheduler cancellation must reject an id it does not own");
    Require(target_runs == 1 && peer_runs == 1,
            "foreign cancellation must not remove unrelated peers or the foreign task");
  });
}

void TimerProgressWithReadyPeers() {
  RunIsolated([] {
    Scheduler scheduler;
    bool timer_woke = false;
    bool peer_done_at_wakeup = true;
    bool peer_done = false;
    Schedule(scheduler, Coroutine::Create([&] {
      Coroutine::SleepFor(Milliseconds(5));
      peer_done_at_wakeup = peer_done;
      timer_woke = true;
    }));
    const TaskRef peer = Schedule(scheduler, Coroutine::Create([&] {
      // 阻塞到 sleeper 的 5ms 期限已过，再长时间占用调度器。
      std::this_thread::sleep_for(Milliseconds(6));
      for (int round = 0; round < 64; ++round) {
        Coroutine::Yield();
      }
      peer_done = true;
    }));
    scheduler.Run();
    Require(timer_woke && peer.HasFinished() && !peer_done_at_wakeup,
            "continuously ready yielding tasks must not starve due timers");
  });
}

}  // namespace

int main() {
  struct Test {
    const char* name;
    void (*run)();
  };
  const Test tests[] = {
      {"sleep deadline", SleepForDeadline},
      {"sleep does not block peers", SleepForDoesNotBlockPeers},
      {"repeated sleep", RepeatedSleepFor},
      {"concurrent sleep", ConcurrentSleepFor},
      {"zero and negative sleep", ZeroAndNegativeSleepFor},
      {"sleep requires scheduler", SleepForRequiresScheduler},
      {"cancel sleeping coroutine", CancelSleepingCoroutine},
      {"empty scheduler returns", EmptySchedulerReturns},
      {"scheduler yield round-robin", SchedulerYieldRoundRobin},
      {"overdue timer order", OverdueTimersWakeInDeadlineOrder},
      {"cancel waiting from caller", CancelWaitingFromCaller},
      {"task failure is isolated", TaskFailureIsIsolated},
      {"Run thread affinity preserves queue", RunThreadAffinityPreservesQueue},
      {"running flag restored on return", RunningFlagRestoredOnReturn},
      {"running flag restored after failure", RunningFlagRestoredAfterFailure},
      {"reentrant Run rejected", ReentrantRunRejected},
      {"cancel ready preserves peer order", CancelReadyPreservesPeerOrder},
      {"scheduler Cancel rejects wrong owner", SchedulerCancelRejectsWrongOwner},
      {"timer progress with ready peers", TimerProgressWithReadyPeers},
  };
  std::size_t passed = 0;
  for (const Test& test : tests) {
    std::cout << "[ RUN ] " << test.name << std::endl;
    try {
      test.run();
    } catch (const std::exception& error) {
      std::cerr << "[ FAIL ] " << test.name << ": " << error.what() << '\n';
      continue;
    } catch (...) {
      std::cerr << "[ FAIL ] " << test.name << ": unknown exception\n";
      continue;
    }
    ++passed;
    std::cout << "[ OK ] " << test.name << '\n';
  }
  const std::size_t total = sizeof(tests) / sizeof(tests[0]);
  std::cout << passed << '/' << total << " cases passed.\n";
  return passed == total ? 0 : 1;
}
