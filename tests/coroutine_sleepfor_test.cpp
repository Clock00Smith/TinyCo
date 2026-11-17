#include "tinyco/coroutine.hpp"
#include "tinyco/scheduler.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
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

class CoroutinePage {
 public:
  explicit CoroutinePage(std::function<void()> entry) {
    const long page_size = ::sysconf(_SC_PAGESIZE);
    Require(page_size > 0, "query object page size");
    size_ = (sizeof(Coroutine) + static_cast<std::size_t>(page_size) - 1) /
        static_cast<std::size_t>(page_size) * static_cast<std::size_t>(page_size);
    mapping_ = ::mmap(nullptr, size_, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    Require(mapping_ != MAP_FAILED, "map coroutine object page");
    try {
      coroutine_ = new (mapping_) Coroutine(std::move(entry));
    } catch (...) {
      ::munmap(mapping_, size_);
      throw;
    }
  }
  ~CoroutinePage() {
    if (coroutine_ != nullptr) {
      if (!coroutine_->HasFinished()) {
        coroutine_->Cancel();
      }
      coroutine_->~Coroutine();
    }
    ::munmap(mapping_, size_);
  }
  CoroutinePage(const CoroutinePage&) = delete;
  CoroutinePage& operator=(const CoroutinePage&) = delete;
  Coroutine& Get() { return *coroutine_; }
  void DestroyAndProtect() {
    Require(coroutine_ != nullptr && coroutine_->HasFinished(), "destroy only completed coroutine objects");
    coroutine_->~Coroutine();
    coroutine_ = nullptr;
    Require(::mprotect(mapping_, size_, PROT_NONE) == 0, "protect destroyed coroutine object page");
  }

 private:
  void* mapping_ = nullptr;
  std::size_t size_ = 0;
  Coroutine* coroutine_ = nullptr;
};

struct PauseRun {};

void SleepForDeadline() {
  Scheduler scheduler;
  Clock::duration elapsed{};
  const Milliseconds requested(30);
  Coroutine coroutine([&] {
    const auto start = Clock::now();
    Coroutine::SleepFor(requested);
    elapsed = Clock::now() - start;
  });
  scheduler.Add(coroutine);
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
  Coroutine sleeper([&] {
    Coroutine::SleepFor(Milliseconds(40));
    peer_ran_before_wakeup = peer_ran;
    resumed_on_owner = std::this_thread::get_id() == owner;
  });
  Coroutine peer([&] { peer_ran = true; });
  scheduler.Add(sleeper);
  scheduler.Add(peer);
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
  Coroutine coroutine([&] {
    int local = 17;
    for (std::size_t index = 0; index < elapsed.size(); ++index) {
      const auto start = Clock::now();
      Coroutine::SleepFor(Milliseconds(5));
      elapsed[index] = Clock::now() - start;
      current_preserved = current_preserved && Coroutine::Current() == pointer &&
          pointer->GetState() == Coroutine::State::Running;
      ++local;
      ++completions;
    }
    Require(local == 21, "stack local survives repeated sleeps");
  });
  pointer = &coroutine;
  scheduler.Add(coroutine);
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
  std::vector<std::unique_ptr<Coroutine>> tasks;
  tasks.reserve(count);
  for (std::size_t index = 0; index < count; ++index) {
    tasks.emplace_back(new Coroutine([&, index] {
      const auto start = Clock::now();
      Coroutine::SleepFor(Milliseconds(5 + static_cast<int>(index) * 2));
      elapsed[index] = Clock::now() - start;
      ++wakeups[index];
    }));
    scheduler.Add(*tasks.back());
  }
  scheduler.Run();
  for (std::size_t index = 0; index < count; ++index) {
    Require(tasks[index]->HasFinished() && wakeups[index] == 1, "all sleeping tasks wake exactly once");
    Require(elapsed[index] >= Milliseconds(5 + static_cast<int>(index) * 2),
            "each concurrent task observes its own deadline");
  }
}

void ZeroAndNegativeSleepFor() {
  Scheduler scheduler;
  bool zero_returned = false;
  bool negative_rejected = false;
  Coroutine coroutine([&] {
    Coroutine::SleepFor(Milliseconds(0));
    zero_returned = true;
    try {
      Coroutine::SleepFor(Milliseconds(-1));
    } catch (const std::invalid_argument&) {
      negative_rejected = true;
    }
  });
  scheduler.Add(coroutine);
  scheduler.Run();
  Require(coroutine.HasFinished() && zero_returned, "zero-duration sleep returns normally");
  Require(negative_rejected, "negative sleep duration must be rejected");
}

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
  Coroutine sleeper([&] {
    struct Lifetime {
      explicit Lifetime(int& live) : live(live) { ++live; }
      ~Lifetime() { --live; }
      int& live;
    } lifetime(live);
    Coroutine::SleepFor(std::chrono::seconds(60));
    continued = true;
  });
  Coroutine canceller([&] {
    saw_sleeping = sleeper.GetState() == Coroutine::State::Waiting && live == 1;
    sleeper.Cancel();
  });
  scheduler.Add(sleeper);
  scheduler.Add(canceller);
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
    Coroutine first([&] {
      for (int round = 0; round < 3; ++round) {
        order.push_back(round * 2 + 1);
        Coroutine::Yield();
      }
    });
    Coroutine second([&] {
      for (int round = 0; round < 3; ++round) {
        order.push_back(round * 2 + 2);
        Coroutine::Yield();
      }
    });
    scheduler.Add(first);
    scheduler.Add(second);
    scheduler.Run();
    Require(first.HasFinished() && second.HasFinished(), "scheduler must requeue ordinary yields");
    Require(order == std::vector<int>({1, 2, 3, 4, 5, 6}), "ready tasks run in FIFO round-robin order");
  });
}

void OverdueTimersWakeInDeadlineOrder() {
  RunIsolated([] {
    Scheduler scheduler;
    std::vector<int> order;
    Coroutine longer([&] {
      Coroutine::SleepFor(Milliseconds(30));
      order.push_back(0);
    });
    Coroutine shorter([&] {
      Coroutine::SleepFor(Milliseconds(5));
      order.push_back(1);
    });
    Coroutine barrier([&] {
      std::this_thread::sleep_until(std::max(longer.GetDeadLine(), shorter.GetDeadLine()) + Milliseconds(1));
    });
    scheduler.Add(longer);
    scheduler.Add(shorter);
    scheduler.Add(barrier);
    scheduler.Run();
    Require(longer.HasFinished() && shorter.HasFinished() && order.size() == 2, "all overdue timers wake exactly once");
    const std::array<Clock::time_point, 2> deadlines = {{longer.GetDeadLine(), shorter.GetDeadLine()}};
    Require(deadlines[order[0]] <= deadlines[order[1]], "overdue timers wake by deadline, not registration order");
  });
}

void CancelNonTopTimerAndDestroy() {
  RunIsolated([] {
    Scheduler scheduler;
    bool cancelled_tail = false;
    bool survivor_woke = false;
    CoroutinePage cancelled([&] {
      Coroutine::SleepFor(std::chrono::seconds(60));
      cancelled_tail = true;
    });
    Coroutine survivor([&] {
      Coroutine::SleepFor(Milliseconds(5));
      survivor_woke = true;
    });
    Coroutine canceller([&] {
      Require(survivor.GetDeadLine() < cancelled.Get().GetDeadLine(), "cancelled timer is not the earliest timer");
      cancelled.Get().Cancel();
      cancelled.DestroyAndProtect();
    });
    scheduler.Add(cancelled.Get());
    scheduler.Add(survivor);
    scheduler.Add(canceller);
    scheduler.Run();
    Require(survivor.HasFinished() && survivor_woke && !cancelled_tail, "cancelled non-top timer cannot wake a destroyed coroutine");
    scheduler.Run();
  });
}

void CancelWaitingFromCaller() {
  RunIsolated([] {
    Scheduler scheduler;
    bool continued = false;
    Coroutine sleeper([&] {
      Coroutine::SleepFor(std::chrono::seconds(60));
      continued = true;
    });
    Coroutine pause([] { throw PauseRun{}; });
    scheduler.Add(sleeper);
    scheduler.Add(pause);
    ExpectThrow<PauseRun>([&] { scheduler.Run(); });
    Require(Coroutine::Current() == nullptr && sleeper.GetState() == Coroutine::State::Waiting,
            "caller can observe a sleeping task after Run pauses");
    sleeper.Cancel();
    Require(sleeper.HasFinished() && !continued, "caller cancellation unwinds sleeping task synchronously");
    scheduler.Run();
  });
}

void CancelWaitingFromDifferentScheduler() {
  RunIsolated([] {
    Scheduler owner;
    Scheduler other;
    bool continued = false;
    CoroutinePage sleeper([&] {
      Coroutine::SleepFor(std::chrono::seconds(60));
      continued = true;
    });
    Coroutine pause([] { throw PauseRun{}; });
    owner.Add(sleeper.Get());
    owner.Add(pause);
    ExpectThrow<PauseRun>([&] { owner.Run(); });
    Coroutine canceller([&] {
      sleeper.Get().Cancel();
      sleeper.DestroyAndProtect();
    });
    other.Add(canceller);
    other.Run();
    owner.Run();
    Require(canceller.HasFinished() && !continued, "cancellation invalidates the target scheduler timer");
  });
}

void SchedulerExceptionRecovery() {
  RunIsolated([] {
    Scheduler scheduler;
    bool sleeper_woke = false;
    int peer_progress = 0;
    Coroutine sleeper([&] {
      Coroutine::SleepFor(Milliseconds(5));
      sleeper_woke = true;
    });
    Coroutine failing([] { throw std::runtime_error("scheduled failure"); });
    Coroutine peer([&] {
      ++peer_progress;
      Coroutine::Yield();
      ++peer_progress;
    });
    scheduler.Add(sleeper);
    scheduler.Add(failing);
    scheduler.Add(peer);
    ExpectThrow<std::runtime_error>([&] { scheduler.Run(); });
    Require(failing.HasFinished() && Coroutine::Current() == nullptr, "task failure restores scheduler caller context");
    scheduler.Run();
    Require(sleeper.HasFinished() && sleeper_woke && peer.HasFinished() && peer_progress == 2,
            "Run can resume remaining ready and sleeping tasks after a task exception");
    scheduler.Run();
  });
}

void DuplicateAddRejected() {
  RunIsolated([] {
    Scheduler scheduler;
    bool rejected = false;
    std::vector<int> order;
    Coroutine first([&] {
      order.push_back(1);
      Coroutine::Yield();
      order.push_back(3);
    });
    Coroutine second([&] { order.push_back(2); });
    scheduler.Add(first);
    try {
      scheduler.Add(first);
    } catch (const std::logic_error&) {
      rejected = true;
    }
    scheduler.Add(second);
    scheduler.Run();
    Require(rejected, "duplicate Add must be rejected before queuing a second entry");
    Require(order == std::vector<int>({1, 2, 3}), "rejected registration preserves FIFO scheduling");
  });
}

void CrossSchedulerAddRejected() {
  RunIsolated([] {
    Scheduler owner;
    Scheduler other;
    int executions = 0;
    bool rejected = false;
    Coroutine coroutine([&] { ++executions; });
    owner.Add(coroutine);
    try {
      other.Add(coroutine);
    } catch (const std::logic_error&) {
      rejected = true;
    }
    const bool binding_preserved = coroutine.scheduler_ == &owner;
    owner.Run();
    other.Run();
    Require(rejected && binding_preserved, "another scheduler must not overwrite task ownership");
    Require(executions == 1 && coroutine.HasFinished(), "owner executes its registered task exactly once");
  });
}

void RunThreadAffinityPreservesQueue() {
  RunIsolated([] {
    Scheduler scheduler;
    int executions = 0;
    bool rejected = false;
    std::exception_ptr unexpected;
    Coroutine coroutine([&] { ++executions; });
    scheduler.Add(coroutine);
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

void CancelQueuedTaskAndDestroy() {
  RunIsolated([] {
    Scheduler scheduler;
    bool continued = false;
    CoroutinePage task([&] {
      Coroutine::Yield();
      continued = true;
    });
    Coroutine canceller([&] {
      Require(task.Get().GetState() == Coroutine::State::Suspended, "task is queued after ordinary yield");
      task.Get().Cancel();
      task.DestroyAndProtect();
    });
    scheduler.Add(task.Get());
    scheduler.Add(canceller);
    scheduler.Run();
    Require(canceller.HasFinished() && !continued, "cancelled queued task cannot be resumed after destruction");
  });
}

void SleepRequiresRunningScheduler() {
  RunIsolated([] {
    Scheduler scheduler;
    bool rejected = false;
    bool continued = false;
    Coroutine coroutine([&] {
      Coroutine::SleepFor(Milliseconds(5));
      continued = true;
    });
    scheduler.Add(coroutine);
    try {
      coroutine.Resume();
    } catch (const std::logic_error&) {
      rejected = true;
    }
    scheduler.Run();
    const bool handled = rejected || (coroutine.HasFinished() && continued);
    if (!coroutine.HasFinished()) {
      coroutine.Cancel();
    }
    scheduler.Run();
    Require(handled, "manual Resume must reject scheduler sleep or transfer its wait to the scheduler, not lose it");
  });
}

void RunningFlagRestoredOnReturn() {
  RunIsolated([] {
    Scheduler scheduler;
    bool active_inside = false;
    Require(!scheduler.IsRunning(), "scheduler initially inactive");
    Coroutine coroutine([&] { active_inside = scheduler.IsRunning(); });
    scheduler.Add(coroutine);
    scheduler.Run();
    Require(active_inside && coroutine.HasFinished(), "Run exposes active state inside its task");
    Require(!scheduler.IsRunning(), "normal Run return restores inactive state");
    scheduler.Run();
    Require(!scheduler.IsRunning(), "empty Run return also restores inactive state");
  });
}

void RunningFlagRestoredOnException() {
  RunIsolated([] {
    Scheduler scheduler;
    Coroutine failing([] { throw std::runtime_error("run flag failure"); });
    scheduler.Add(failing);
    ExpectThrow<std::runtime_error>([&] { scheduler.Run(); });
    Require(failing.HasFinished() && Coroutine::Current() == nullptr, "task failure restores caller current");
    Require(!scheduler.IsRunning(), "exceptional Run return restores inactive state");
  });
}

void ReentrantRunRejected() {
  RunIsolated([] {
    Scheduler scheduler;
    bool rejected = false;
    bool active_preserved = false;
    int peer_runs = 0;
    Coroutine first([&] {
      try {
        scheduler.Run();
      } catch (const std::logic_error&) {
        rejected = true;
      }
      active_preserved = scheduler.IsRunning();
    });
    Coroutine peer([&] { ++peer_runs; });
    scheduler.Add(first);
    scheduler.Add(peer);
    scheduler.Run();
    Require(rejected && active_preserved && peer_runs == 1, "recursive Run must reject without consuming the outer queue");
  });
}

void AddThreadAffinityPreservesBinding() {
  RunIsolated([] {
    Scheduler scheduler;
    bool rejected = false;
    std::exception_ptr unexpected;
    int executions = 0;
    Coroutine coroutine([&] { ++executions; });
    std::thread worker([&] {
      try {
        scheduler.Add(coroutine);
      } catch (const std::logic_error&) {
        rejected = true;
      } catch (...) {
        unexpected = std::current_exception();
      }
    });
    worker.join();
    const bool unbound = coroutine.scheduler_ == nullptr;
    if (unbound) {
      scheduler.Add(coroutine);
    }
    scheduler.Run();
    if (unexpected) {
      std::rethrow_exception(unexpected);
    }
    Require(rejected && unbound && coroutine.HasFinished() && executions == 1,
            "foreign-thread Add must reject before binding or queuing the task");
  });
}

void FinishedTaskAddRejected() {
  RunIsolated([] {
    Scheduler scheduler;
    Coroutine coroutine([] {});
    coroutine.Resume();
    bool rejected = false;
    try {
      scheduler.Add(coroutine);
    } catch (const std::logic_error&) {
      rejected = true;
    }
    scheduler.Run();
    Require(rejected && coroutine.scheduler_ == nullptr, "Add must reject finished tasks without leaving a binding");
  });
}

void SchedulerDestructionUnbindsReadyTask() {
  RunIsolated([] {
    int executions = 0;
    Coroutine coroutine([&] { ++executions; });
    {
      Scheduler scheduler;
      scheduler.Add(coroutine);
    }
    Require(coroutine.scheduler_ == nullptr && coroutine.GetState() == Coroutine::State::Ready,
            "destroying a non-owning scheduler detaches unstarted tasks");
    Scheduler replacement;
    replacement.Add(coroutine);
    replacement.Run();
    Require(coroutine.HasFinished() && executions == 1, "detached task can be registered with a new scheduler");
  });
}

void CompletedTaskUnbound() {
  RunIsolated([] {
    Coroutine coroutine([] {});
    {
      Scheduler scheduler;
      scheduler.Add(coroutine);
      scheduler.Run();
    }
    Require(coroutine.HasFinished() && coroutine.scheduler_ == nullptr,
            "completed task must not retain a destroyed scheduler pointer");
  });
}

void FailedTaskUnbound() {
  RunIsolated([] {
    for (int mode = 0; mode < 3; ++mode) {
      Coroutine coroutine([mode] {
        if (mode == 1) {
          Coroutine::Yield();
        } else if (mode == 2) {
          Coroutine::SleepFor(Milliseconds(1));
          throw 73;
        }
        throw std::runtime_error("failed task detach");
      });
      {
        Scheduler scheduler;
        scheduler.Add(coroutine);
        bool caught = false;
        try {
          scheduler.Run();
        } catch (const std::runtime_error& error) {
          caught = mode != 2 && std::string(error.what()) == "failed task detach";
        } catch (int value) {
          caught = mode == 2 && value == 73;
        }
        Require(caught, "detaching a failed task preserves exception type and payload");
        Require(coroutine.HasFinished() && coroutine.scheduler_ == nullptr,
                "failed task must detach before Run rethrows to its caller");
        Require(!scheduler.IsRunning() && Coroutine::Current() == nullptr,
                "failed task detach restores scheduler and caller context");
        scheduler.Run();
      }
      Require(coroutine.scheduler_ == nullptr,
              "failed task must not retain a destroyed scheduler pointer");
    }
  });
}

void CancelReadyPreservesPeerOrder() {
  RunIsolated([] {
    Scheduler scheduler;
    bool target_ran = false;
    std::vector<int> order;
    Coroutine target([&] { target_ran = true; });
    Coroutine canceller([&] { target.Cancel(); });
    Coroutine first([&] { order.push_back(1); });
    Coroutine second([&] { order.push_back(2); });
    scheduler.Add(canceller);
    scheduler.Add(first);
    scheduler.Add(target);
    scheduler.Add(second);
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
    bool rejected = false;
    Coroutine target([&] { ++target_runs; });
    Coroutine peer([&] { ++peer_runs; });
    owner.Add(target);
    other.Add(peer);
    try {
      other.Cancel(target);
    } catch (const std::logic_error&) {
      rejected = true;
    }
    owner.Run();
    other.Run();
    Require(rejected && target_runs == 1 && peer_runs == 1,
            "scheduler cancellation must reject foreign tasks without removing unrelated peers");
  });
}

void TimerProgressWithReadyPeers() {
  RunIsolated([] {
    Scheduler scheduler;
    bool timer_woke = false;
    bool peer_done_at_wakeup = true;
    bool peer_done = false;
    Coroutine sleeper([&] {
      Coroutine::SleepFor(Milliseconds(5));
      peer_done_at_wakeup = peer_done;
      timer_woke = true;
    });
    Coroutine peer([&] {
      std::this_thread::sleep_until(sleeper.GetDeadLine() + Milliseconds(1));
      for (int round = 0; round < 64; ++round) {
        Coroutine::Yield();
      }
      peer_done = true;
    });
    scheduler.Add(sleeper);
    scheduler.Add(peer);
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
      {"cancel non-top timer and destroy", CancelNonTopTimerAndDestroy},
      {"cancel waiting from caller", CancelWaitingFromCaller},
      {"cancel waiting from different scheduler", CancelWaitingFromDifferentScheduler},
      {"scheduler exception recovery", SchedulerExceptionRecovery},
      {"duplicate Add rejected", DuplicateAddRejected},
      {"cross-scheduler Add rejected", CrossSchedulerAddRejected},
      {"Run thread affinity preserves queue", RunThreadAffinityPreservesQueue},
      {"cancel queued task and destroy", CancelQueuedTaskAndDestroy},
      {"sleep requires running scheduler", SleepRequiresRunningScheduler},
      {"running flag restored on return", RunningFlagRestoredOnReturn},
      {"running flag restored on exception", RunningFlagRestoredOnException},
      {"reentrant Run rejected", ReentrantRunRejected},
      {"Add thread affinity preserves binding", AddThreadAffinityPreservesBinding},
      {"finished task Add rejected", FinishedTaskAddRejected},
      {"scheduler destruction unbinds ready task", SchedulerDestructionUnbindsReadyTask},
      {"completed task unbound", CompletedTaskUnbound},
      {"failed task unbound", FailedTaskUnbound},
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
