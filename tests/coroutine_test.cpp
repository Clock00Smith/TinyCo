#include "tinyco/coroutine.hpp"

#include <array>
#include <atomic>
#include <cerrno>
#include <cfenv>
#include <csignal>
#include <cstdlib>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#include <xmmintrin.h>

extern "C" void* __real_mmap(void*, std::size_t, int, int, int, off_t);
extern "C" int __real_munmap(void*, std::size_t);
extern "C" int __real_mprotect(void*, std::size_t, int);

namespace {

using tinyco::Coroutine;

void Require(bool condition, const char* message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

struct MappingRecord {
  void* address;
  std::size_t length;
};

struct MappingTracker {
  bool enabled;
  bool invalid_release;
  bool capacity_exceeded;
  bool fail_next_mmap;
  bool fail_next_mprotect;
  std::size_t created;
  std::size_t released;
  std::size_t live_bytes;
  std::array<MappingRecord, 32> records;
};

MappingTracker mapping_tracker{};

struct MappingTrackingScope {
  MappingTrackingScope() {
    Require(!mapping_tracker.enabled, "mapping tracking scopes must not overlap");
    mapping_tracker = MappingTracker{};
    mapping_tracker.enabled = true;
  }
  ~MappingTrackingScope() { mapping_tracker.enabled = false; }
  MappingTrackingScope(const MappingTrackingScope&) = delete;
  MappingTrackingScope& operator=(const MappingTrackingScope&) = delete;
};

void RequireNoStackMappings() {
  Require(!mapping_tracker.invalid_release, "stack mapping released with wrong address, length or failed munmap");
  Require(!mapping_tracker.capacity_exceeded, "mapping tracker capacity exceeded");
  Require(mapping_tracker.created == mapping_tracker.released && mapping_tracker.live_bytes == 0,
          "all stack mmap allocations must be matched by successful full-range munmap");
}

volatile sig_atomic_t guard_report_fd = -1;
std::atomic<std::uintptr_t> guard_begin{0};
std::atomic<std::uintptr_t> guard_end{0};

void GuardFaultHandler(int signal, siginfo_t* info, void*) {
  const std::uintptr_t address = reinterpret_cast<std::uintptr_t>(info->si_addr);
  if (signal != SIGSEGV || info->si_code != SEGV_ACCERR ||
      address < guard_begin.load(std::memory_order_relaxed) ||
      address >= guard_end.load(std::memory_order_relaxed)) {
    ::_exit(3);
  }
  const unsigned char marker = 0xa5;
  if (::write(guard_report_fd, &marker, sizeof(marker)) != sizeof(marker) ||
      ::kill(::getpid(), SIGSEGV) != 0) {
    ::_exit(4);
  }
}

void RunInChild(const std::function<void()>& body, int expected_signal = 0) {
  std::cout.flush();
  std::cerr.flush();
  int report_pipe[2];
  Require(::pipe(report_pipe) == 0, "create child result pipe");
  const pid_t child = ::fork();
  if (child == -1) {
    ::close(report_pipe[0]);
    ::close(report_pipe[1]);
    throw std::runtime_error("fork test child");
  }
  if (child == 0) {
    ::close(report_pipe[0]);
    guard_report_fd = report_pipe[1];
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

  ::close(report_pipe[1]);
  int status = 0;
  pid_t waited;
  do {
    waited = ::waitpid(child, &status, 0);
  } while (waited == -1 && errno == EINTR);
  unsigned char marker = 0;
  ssize_t received = -1;
  if (waited == child) {
    do {
      received = ::read(report_pipe[0], &marker, sizeof(marker));
    } while (received == -1 && errno == EINTR);
  }
  ::close(report_pipe[0]);
  Require(waited == child, "wait for test child");
  if (expected_signal != 0) {
    Require(WIFSIGNALED(status) && WTERMSIG(status) == expected_signal,
            "test child must terminate with the expected signal");
    if (expected_signal == SIGSEGV) {
      Require(received == sizeof(marker) && marker == 0xa5,
              "SIGSEGV must be verified as an access fault inside the guard page");
    }
  } else {
    Require(WIFEXITED(status) && WEXITSTATUS(status) == 0, "isolated resource test failed in child");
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

struct Lifetime {
  explicit Lifetime(int& count) : count(count) { ++count; }
  ~Lifetime() { --count; }
  Lifetime(const Lifetime&) = delete;
  Lifetime& operator=(const Lifetime&) = delete;
  int& count;
};

void Interleaving() {
  std::vector<int> order;
  Coroutine a([&] {
    order.push_back(1);
    Coroutine::Yield();
    order.push_back(3);
  });
  Coroutine b([&] {
    order.push_back(2);
    Coroutine::Yield();
    order.push_back(4);
  });

  Require(a.GetState() == Coroutine::State::Ready, "initial state");
  a.Resume();
  Require(a.GetState() == Coroutine::State::Suspended, "yield state");
  b.Resume();
  a.Resume();
  b.Resume();
  Require(order == std::vector<int>({1, 2, 3, 4}), "execution order");
  Require(a.HasFinished() && b.HasFinished(), "completion state");
  Require(Coroutine::Current() == nullptr, "main current context");
}

void StackLocals() {
  int live = 0;
  Coroutine coroutine([&] {
    Lifetime lifetime(live);
    std::vector<std::string> values(64, std::string(100, 'x'));
    const std::string* saved = values.data();
    int local = 41;
    Coroutine::Yield();
    Require(values.data() == saved && values[37].size() == 100,
            "heap objects on suspended stack");
    ++local;
    Coroutine::Yield();
    Require(local == 42 && values[37][13] == 'x', "stack locals");
  }, 65537);

  Require(coroutine.StackSize() >= 65537, "rounded stack size");
  coroutine.Resume();
  Require(live == 1, "objects live while suspended");
  coroutine.Resume();
  Require(live == 1, "objects live across repeated yield");
  coroutine.Resume();
  Require(live == 0 && coroutine.HasFinished(), "normal stack unwinding");
}

void NestedResume() {
  std::vector<int> order;
  Coroutine* parent_pointer = nullptr;
  Coroutine parent([&] {
    Require(Coroutine::Current() == parent_pointer, "parent current");
    Coroutine* child_pointer = nullptr;
    Coroutine child([&] {
      Require(Coroutine::Current() == child_pointer, "child current");
      order.push_back(2);
      Coroutine::Yield();
      Require(Coroutine::Current() == child_pointer, "restored child current");
      order.push_back(4);
    });
    child_pointer = &child;
    order.push_back(1);
    child.Resume();
    Require(Coroutine::Current() == parent_pointer, "restored parent current");
    order.push_back(3);
    Coroutine::Yield();
    child.Resume();
    order.push_back(5);
  });
  parent_pointer = &parent;

  parent.Resume();
  Require(Coroutine::Current() == nullptr, "main restored after nested yield");
  parent.Resume();
  Require(order == std::vector<int>({1, 2, 3, 4, 5}), "nested execution order");
}

void Exceptions() {
  int live = 0;
  Coroutine coroutine([&] {
    Lifetime lifetime(live);
    Coroutine::Yield();
    throw std::runtime_error("task failure");
  });
  coroutine.Resume();
  bool caught = false;
  try {
    coroutine.Resume();
  } catch (const std::runtime_error& error) {
    caught = std::string(error.what()) == "task failure";
  }
  Require(caught, "exception transfer to caller");
  Require(live == 0 && coroutine.HasFinished(), "exception stack unwinding");
  Require(Coroutine::Current() == nullptr, "current restored before rethrow");
  ExpectThrow<std::logic_error>([&] { coroutine.Resume(); });
}

void ImmediateException() {
  struct TaskError : std::runtime_error {
    explicit TaskError(int code) : std::runtime_error("immediate failure"), code(code) {}
    int code;
  };

  int live = 0;
  int executions = 0;
  Coroutine coroutine([&] {
    Lifetime lifetime(live);
    ++executions;
    throw TaskError(73);
  });

  bool caught = false;
  try {
    coroutine.Resume();
  } catch (const TaskError& error) {
    caught = error.code == 73 && std::string(error.what()) == "immediate failure";
    Require(Coroutine::Current() == nullptr, "current restored inside caller catch");
  }
  Require(caught, "first resume preserves exception type and payload");
  Require(live == 0 && executions == 1, "first resume unwinds local objects");
  Require(coroutine.HasFinished(), "immediate exception finishes coroutine");
  ExpectThrow<std::logic_error>([&] { coroutine.Resume(); });
  Require(executions == 1, "failed task must not execute twice");
}

void NonStandardExceptions() {
  Coroutine integer_task([] { throw 42; });
  bool caught_integer = false;
  try {
    integer_task.Resume();
  } catch (int value) {
    caught_integer = value == 42;
  }
  Require(caught_integer && integer_task.HasFinished(), "integer exception transfer");

  struct Payload {
    int code;
    std::string message;
  };
  Coroutine payload_task([] {
    Coroutine::Yield();
    throw Payload{17, "payload failure"};
  });
  payload_task.Resume();
  bool caught_payload = false;
  try {
    payload_task.Resume();
  } catch (const Payload& error) {
    caught_payload = error.code == 17 && error.message == "payload failure";
  }
  Require(caught_payload && payload_task.HasFinished(), "non-standard payload transfer");
  Require(Coroutine::Current() == nullptr, "current after non-standard exceptions");
}

void ThrowFromRecursiveFrames(int depth, int& live, std::vector<int>& destruction_order) {
  struct RecordDestruction {
    int depth;
    std::vector<int>& order;
    ~RecordDestruction() { order.push_back(depth); }
  };
  Lifetime lifetime(live);
  RecordDestruction record{depth, destruction_order};
  if (depth == 0) {
    Coroutine::Yield();
    throw std::runtime_error("recursive failure");
  }
  ThrowFromRecursiveFrames(depth - 1, live, destruction_order);
}

void ExceptionUnwindOrder() {
  int live = 0;
  std::vector<int> destruction_order;
  destruction_order.reserve(5);
  Coroutine coroutine([&] { ThrowFromRecursiveFrames(4, live, destruction_order); });
  coroutine.Resume();
  Require(live == 5 && destruction_order.empty(), "recursive frames live while suspended");
  ExpectThrow<std::runtime_error>([&] { coroutine.Resume(); });
  Require(live == 0, "all recursive frames unwind on exception");
  Require(destruction_order == std::vector<int>({0, 1, 2, 3, 4}), "inner frames destroyed first");
  Require(coroutine.HasFinished(), "recursive exception finishes coroutine");
}

void NestedExceptionCaught() {
  int parent_live = 0;
  int child_live = 0;
  bool caught = false;
  bool continued = false;
  Coroutine* parent_pointer = nullptr;
  Coroutine parent([&] {
    Lifetime parent_lifetime(parent_live);
    Coroutine child([&] {
      Lifetime child_lifetime(child_live);
      Coroutine::Yield();
      throw std::runtime_error("child failure");
    });
    child.Resume();
    Require(Coroutine::Current() == parent_pointer, "parent restored after child yield");
    Coroutine::Yield();
    try {
      child.Resume();
    } catch (const std::runtime_error& error) {
      caught = std::string(error.what()) == "child failure";
      Require(Coroutine::Current() == parent_pointer, "parent restored before child rethrow");
    }
    Require(caught && child.HasFinished(), "parent catches child failure");
    Require(child_live == 0 && parent_live == 1, "only child objects unwind");
    Coroutine::Yield();
    continued = true;
  });
  parent_pointer = &parent;

  parent.Resume();
  Require(parent_live == 1 && child_live == 1, "parent and child suspended lifetimes");
  parent.Resume();
  Require(caught && !continued && parent_live == 1, "parent can yield after catching failure");
  Require(Coroutine::Current() == nullptr, "main restored after parent catches failure");
  parent.Resume();
  Require(continued && parent.HasFinished(), "parent continues after child failure");
  Require(parent_live == 0 && child_live == 0, "nested completion cleans up objects");
}

void NestedExceptionPropagation() {
  int parent_live = 0;
  int child_live = 0;
  Coroutine parent([&] {
    Lifetime parent_lifetime(parent_live);
    Coroutine child([&] {
      Lifetime child_lifetime(child_live);
      throw std::runtime_error("propagated child failure");
    });
    child.Resume();
  });

  bool caught = false;
  try {
    parent.Resume();
  } catch (const std::runtime_error& error) {
    caught = std::string(error.what()) == "propagated child failure";
    Require(Coroutine::Current() == nullptr, "main restored after nested rethrow");
  }
  Require(caught && parent.HasFinished(), "uncaught child failure propagates through parent");
  Require(parent_live == 0 && child_live == 0, "nested propagation unwinds both stacks");
}

void ExceptionIsolation() {
  int progress = 0;
  Coroutine failing([] {
    Coroutine::Yield();
    throw std::runtime_error("isolated failure");
  });
  Coroutine healthy([&] {
    ++progress;
    Coroutine::Yield();
    ++progress;
    Coroutine::Yield();
    ++progress;
  });

  failing.Resume();
  healthy.Resume();
  ExpectThrow<std::runtime_error>([&] { failing.Resume(); });
  Require(Coroutine::Current() == nullptr, "failed task restores caller context");
  Require(healthy.GetState() == Coroutine::State::Suspended, "failure leaves peer suspended");
  healthy.Resume();
  healthy.Resume();
  Require(progress == 3 && healthy.HasFinished(), "peer continues after another task fails");
  ExpectThrow<std::logic_error>([&] { failing.Resume(); });
}

void InvalidOperations() {
  ExpectThrow<std::logic_error>([] { Coroutine::Yield(); });
  ExpectThrow<std::invalid_argument>([] {
    Coroutine coroutine{std::function<void()>()};
  });
  ExpectThrow<std::invalid_argument>([] { Coroutine coroutine([] {}, 1); });
  ExpectThrow<std::length_error>([] {
    Coroutine coroutine([] {}, std::numeric_limits<std::size_t>::max());
  });

  bool executed = false;
  {
    Coroutine never_started([&] { executed = true; });
  }
  Require(!executed, "destroying a ready task must not run it");

  Coroutine* pointer = nullptr;
  Coroutine coroutine([&] {
    ExpectThrow<std::logic_error>([&] { pointer->Resume(); });
    Require(Coroutine::Current() == pointer, "reentrant resume state");
    Coroutine::Yield();
  });
  pointer = &coroutine;
  coroutine.Resume();
  coroutine.Resume();
  ExpectThrow<std::logic_error>([&] { coroutine.Resume(); });
}

void ThreadAffinity() {
  Coroutine coroutine([] {});
  bool rejected = false;
  std::exception_ptr unexpected;
  std::thread worker([&] {
    try {
      coroutine.Resume();
    } catch (const std::logic_error&) {
      rejected = true;
    } catch (...) {
      unexpected = std::current_exception();
    }
  });
  worker.join();
  if (unexpected) {
    std::rethrow_exception(unexpected);
  }
  Require(rejected, "cross-thread resume must be rejected");
  Require(coroutine.GetState() == Coroutine::State::Ready, "rejected resume state");
  coroutine.Resume();
  Require(coroutine.HasFinished(), "owner thread can still resume");
}

void FloatingPointControl() {
  struct RestoreRounding {
    RestoreRounding() : original(std::fegetround()) {}
    ~RestoreRounding() { std::fesetround(original); }
    int original;
  } restore;

  Require(std::fesetround(FE_TONEAREST) == 0, "set main rounding");
  Coroutine coroutine([] {
    Require(std::fegetround() == FE_TONEAREST, "initial x87 control");
    Require((_mm_getcsr() & _MM_ROUND_MASK) == _MM_ROUND_NEAREST,
            "initial MXCSR control");
    Require(std::fesetround(FE_DOWNWARD) == 0, "set task rounding");
    Coroutine::Yield();
    Require(std::fegetround() == FE_DOWNWARD, "restore x87 control");
    Require((_mm_getcsr() & _MM_ROUND_MASK) == _MM_ROUND_DOWN,
            "restore MXCSR control");
  });
  coroutine.Resume();
  Require(std::fegetround() == FE_TONEAREST, "preserve caller x87 control");
  Require((_mm_getcsr() & _MM_ROUND_MASK) == _MM_ROUND_NEAREST,
          "preserve caller MXCSR control");
  Require(std::fesetround(FE_UPWARD) == 0, "change caller rounding");
  coroutine.Resume();
  Require(std::fegetround() == FE_UPWARD, "restore updated caller x87 control");
  Require((_mm_getcsr() & _MM_ROUND_MASK) == _MM_ROUND_UP,
          "restore updated caller MXCSR control");
}

void RepeatedSwitches() {
  const int rounds = 20000;
  std::uint64_t observed = 0;
  Coroutine coroutine([&] {
    std::uint64_t a = 3;
    std::uint64_t b = 5;
    std::uint64_t c = 7;
    std::uint64_t d = 11;
    for (int i = 0; i < rounds; ++i) {
      a += 1;
      b += 2;
      c += 3;
      d += 4;
      observed = a + b + c + d;
      Coroutine::Yield();
      Require(a + b + c + d == observed, "values across repeated switches");
    }
  });
  for (int i = 0; i < rounds; ++i) {
    coroutine.Resume();
    Require(observed == 26 + 10 * static_cast<std::uint64_t>(i + 1),
            "repeated switch progress");
  }
  coroutine.Resume();
  Require(coroutine.HasFinished(), "stress task completion");
}

void CompletionAndCaptureLifetime() {
  int live = 0;
  int executions = 0;
  std::weak_ptr<Lifetime> weak;
  {
    auto resource = std::make_shared<Lifetime>(live);
    weak = resource;
    Coroutine never_started([resource, &executions] { ++executions; });
    resource.reset();
    Require(live == 1 && !weak.expired(), "ready coroutine owns captured object");
  }
  Require(live == 0 && weak.expired() && executions == 0, "ready destruction releases capture without execution");

  {
    auto resource = std::make_shared<Lifetime>(live);
    weak = resource;
    Coroutine* pointer = nullptr;
    Coroutine coroutine([resource, &executions, &pointer] {
      Require(resource != nullptr, "capture available during execution");
      Require(Coroutine::Current() == pointer, "current inside immediate completion");
      Require(pointer->GetState() == Coroutine::State::Running, "running state inside entry");
      ++executions;
    });
    pointer = &coroutine;
    resource.reset();
    coroutine.Resume();
    Require(coroutine.HasFinished() && executions == 1, "completion without yield");
    Require(live == 0 && weak.expired(), "completion releases capture before coroutine destruction");
    ExpectThrow<std::logic_error>([&] { coroutine.Resume(); });
  }

  {
    auto resource = std::make_shared<Lifetime>(live);
    weak = resource;
    Coroutine coroutine([resource] {
      Require(resource != nullptr, "capture available before failure");
      throw std::runtime_error("captured failure");
    });
    resource.reset();
    ExpectThrow<std::runtime_error>([&] { coroutine.Resume(); });
    Require(live == 0 && weak.expired(), "failure releases capture before coroutine destruction");
  }
  Require(Coroutine::Current() == nullptr, "main current after capture lifetime cases");
}

void ManyCoroutinesIsolation() {
  const std::size_t count = 16;
  const int max_steps = 11;
  std::vector<int> progress(count, 0);
  std::vector<std::unique_ptr<Coroutine>> tasks;
  tasks.reserve(count);
  for (std::size_t index = 0; index < count; ++index) {
    tasks.emplace_back(new Coroutine([&, index] {
      std::array<std::uint64_t, 32> values{};
      for (std::size_t slot = 0; slot < values.size(); ++slot) {
        values[slot] = index * 1000 + slot;
      }
      const int steps = 5 + static_cast<int>(index % 7);
      for (int step = 0; step < steps; ++step) {
        Require(Coroutine::Current() == tasks[index].get(), "current in round-robin task");
        Require(tasks[index]->GetState() == Coroutine::State::Running, "round-robin running state");
        ++progress[index];
        Coroutine::Yield();
        for (std::size_t slot = 0; slot < values.size(); ++slot) {
          Require(values[slot] == index * 1000 + slot, "peer switching preserves independent stacks");
        }
      }
    }));
  }

  for (int round = 0; round <= max_steps; ++round) {
    for (std::size_t index = 0; index < count; ++index) {
      if (!tasks[index]->HasFinished()) {
        tasks[index]->Resume();
      }
      const int steps = 5 + static_cast<int>(index % 7);
      const int expected = round < steps ? round + 1 : steps;
      Require(progress[index] == expected, "round-robin progress with unequal task lengths");
      Require(Coroutine::Current() == nullptr, "main restored after each round-robin resume");
    }
  }
  for (const auto& task : tasks) {
    Require(task->HasFinished(), "all round-robin tasks finish");
  }
}

void VerifyRecursiveFrames(int depth, int& yields) {
  std::array<std::uint64_t, 32> values{};
  for (std::size_t index = 0; index < values.size(); ++index) {
    values[index] = static_cast<std::uint64_t>(depth) * 100 + index;
  }
  if (depth == 0) {
    for (int round = 0; round < 3; ++round) {
      ++yields;
      Coroutine::Yield();
    }
  } else {
    VerifyRecursiveFrames(depth - 1, yields);
  }
  for (std::size_t index = 0; index < values.size(); ++index) {
    Require(values[index] == static_cast<std::uint64_t>(depth) * 100 + index, "recursive frame locals survive yields");
  }
}

void RecursiveStackFrames() {
  int yields = 0;
  Coroutine coroutine([&] { VerifyRecursiveFrames(12, yields); });
  for (int round = 1; round <= 3; ++round) {
    coroutine.Resume();
    Require(yields == round, "recursive yield progress");
    Require(coroutine.GetState() == Coroutine::State::Suspended, "recursive yield state");
  }
  coroutine.Resume();
  Require(coroutine.HasFinished(), "recursive calls return normally after yields");
}

void AlignedStackLocals() {
  Coroutine coroutine([] {
    alignas(64) std::array<std::uint64_t, 8> cache_line{};
    alignas(16) float output[4] = {};
    Require(reinterpret_cast<std::uintptr_t>(cache_line.data()) % 64 == 0, "64-byte aligned stack local");
    Require(reinterpret_cast<std::uintptr_t>(output) % 16 == 0, "16-byte aligned SIMD stack local");
    cache_line.fill(123);
    __m128 value = _mm_set_ps(4.0f, 3.0f, 2.0f, 1.0f);
    for (int round = 1; round <= 3; ++round) {
      Coroutine::Yield();
      value = _mm_add_ps(value, _mm_set1_ps(1.0f));
      _mm_store_ps(output, value);
      for (std::size_t index = 0; index < cache_line.size(); ++index) {
        Require(cache_line[index] == 123, "aligned local preserved across yield");
      }
      for (int index = 0; index < 4; ++index) {
        Require(output[index] == static_cast<float>(index + round + 1), "SIMD computation after yield");
      }
    }
  });
  for (int round = 0; round < 4; ++round) {
    coroutine.Resume();
  }
  Require(coroutine.HasFinished(), "aligned local task finishes");
}

void StackSizeBoundaries() {
  const long page_size_result = ::sysconf(_SC_PAGESIZE);
  Require(page_size_result > 0, "query page size for stack boundary checks");
  const std::size_t page_size = static_cast<std::size_t>(page_size_result);
  ExpectThrow<std::invalid_argument>([] { Coroutine coroutine([] {}, 0); });
  ExpectThrow<std::invalid_argument>([] { Coroutine coroutine([] {}, 65535); });
  const std::size_t requests[] = {65536, 65537, 65536 + page_size - 1, 65536 + page_size, 131073};
  for (std::size_t requested : requests) {
    Coroutine coroutine([] {}, requested);
    const std::size_t expected = (requested + page_size - 1) / page_size * page_size;
    const std::size_t actual = static_cast<std::size_t>(coroutine.StackSize());
    const std::string message = "usable stack size excludes guard page: requested=" +
        std::to_string(requested) + ", expected=" + std::to_string(expected) +
        ", actual=" + std::to_string(actual);
    Require(actual == expected, message.c_str());
    coroutine.Resume();
    Require(coroutine.HasFinished(), "page-rounded stack can execute entry");
  }
}

void CurrentThreadIsolation() {
  Coroutine* pointer = nullptr;
  Coroutine coroutine([&] {
    Require(Coroutine::Current() == pointer, "owner current before worker observation");
    Coroutine* worker_current = nullptr;
    std::thread worker([&] { worker_current = Coroutine::Current(); });
    worker.join();
    Require(worker_current == nullptr, "Current must not expose another thread's running coroutine");
    Require(Coroutine::Current() == pointer, "worker observation does not alter owner current");
  });
  pointer = &coroutine;
  coroutine.Resume();
  Require(Coroutine::Current() == nullptr, "main current after thread isolation check");
}

void SuspendedThreadAffinity() {
  int progress = 0;
  Coroutine coroutine([&] {
    ++progress;
    Coroutine::Yield();
    ++progress;
  });
  coroutine.Resume();
  bool rejected = false;
  std::exception_ptr unexpected;
  std::thread worker([&] {
    try {
      coroutine.Resume();
    } catch (const std::logic_error&) {
      rejected = true;
    } catch (...) {
      unexpected = std::current_exception();
    }
  });
  worker.join();
  if (unexpected) {
    std::rethrow_exception(unexpected);
  }
  Require(rejected && progress == 1, "cross-thread suspended resume rejected before execution");
  Require(coroutine.GetState() == Coroutine::State::Suspended, "rejected resume preserves suspended state");
  Require(Coroutine::Current() == nullptr, "rejected worker resume preserves main current");
  coroutine.Resume();
  Require(progress == 2 && coroutine.HasFinished(), "owner can resume after worker rejection");
}

__attribute__((noinline)) void ConsumeStack(unsigned int depth) {
  volatile unsigned char frame[1024];
  for (std::size_t index = 0; index < sizeof(frame); ++index) {
    frame[index] = static_cast<unsigned char>(depth + index);
  }
  if (depth != 0) {
    ConsumeStack(depth - 1);
  }
  if (frame[0] != static_cast<unsigned char>(depth)) {
    ::_exit(5);
  }
}

void GuardPageStackOverflow() {
  RunInChild([] {
    MappingTrackingScope tracking;
    const long page_size_result = ::sysconf(_SC_PAGESIZE);
    Require(page_size_result >= 1024, "page size must cover a single overflow frame");
    Coroutine coroutine([] { ConsumeStack(256); }, 65536);
    Require(mapping_tracker.created == 1, "overflow coroutine owns one stack mapping");
    const auto& mapping = mapping_tracker.records[0];
    const std::uintptr_t begin = reinterpret_cast<std::uintptr_t>(mapping.address);
    Require(guard_begin.is_lock_free() && guard_end.is_lock_free(), "guard signal handler requires lock-free atomics");
    guard_begin.store(begin, std::memory_order_relaxed);
    guard_end.store(begin + static_cast<std::size_t>(page_size_result), std::memory_order_relaxed);

    std::vector<unsigned char> signal_stack(128 * 1024);
    stack_t alternate{};
    alternate.ss_sp = signal_stack.data();
    alternate.ss_size = signal_stack.size();
    Require(::sigaltstack(&alternate, nullptr) == 0, "install alternate signal stack");
    struct sigaction action{};
    action.sa_sigaction = GuardFaultHandler;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESETHAND;
    Require(::sigemptyset(&action.sa_mask) == 0, "initialize signal handler mask");
    Require(::sigaction(SIGSEGV, &action, nullptr) == 0, "install guard fault handler");
    sigset_t unblocked;
    Require(::sigemptyset(&unblocked) == 0 && ::sigaddset(&unblocked, SIGSEGV) == 0,
            "initialize guard signal mask");
    Require(::sigprocmask(SIG_UNBLOCK, &unblocked, nullptr) == 0, "unblock guard signal");
    coroutine.Resume();
  }, SIGSEGV);
}

struct HeapResource {
  explicit HeapResource(int& live) : live(live), payload(32 * 1024, 'x') { ++live; }
  ~HeapResource() { --live; }
  HeapResource(const HeapResource&) = delete;
  HeapResource& operator=(const HeapResource&) = delete;
  int& live;
  std::vector<unsigned char> payload;
};

void StackMappingsReclaimed() {
  MappingTrackingScope tracking;
  for (std::size_t round = 0; round < 128; ++round) {
    {
      Coroutine ready([] {});
      Require(mapping_tracker.created == round * 4 + 1 && mapping_tracker.live_bytes > 0,
              "ready coroutine mapping recorded before destruction");
    }
    RequireNoStackMappings();
    {
      Coroutine completed([] { Coroutine::Yield(); });
      completed.Resume();
      completed.Resume();
      Require(completed.HasFinished(), "mapping test coroutine completed");
    }
    RequireNoStackMappings();
    {
      Coroutine failed([] { throw std::runtime_error("mapping test failure"); });
      ExpectThrow<std::runtime_error>([&] { failed.Resume(); });
    }
    RequireNoStackMappings();
    {
      Coroutine suspended([] { Coroutine::Yield(); });
      suspended.Resume();
      Require(suspended.GetState() == Coroutine::State::Suspended, "mapping test coroutine suspended");
      suspended.Cancel();
      Require(suspended.HasFinished(), "cancelled task finishes before stack mapping destruction");
    }
    RequireNoStackMappings();
  }
  Require(mapping_tracker.created == 512, "all repeated stack allocation paths exercised");
}

void HeapResourcesReclaimed() {
  MappingTrackingScope tracking;
  int live = 0;
  for (int round = 0; round < 128; ++round) {
    for (int mode = 0; mode < 4; ++mode) {
      std::weak_ptr<HeapResource> captured_weak;
      std::weak_ptr<HeapResource> local_weak;
      {
        auto captured = std::make_shared<HeapResource>(live);
        captured_weak = captured;
        Coroutine coroutine([captured, &live, &local_weak, mode] {
          auto local = std::make_shared<HeapResource>(live);
          local_weak = local;
          Coroutine::Yield();
          if (mode == 2) {
            throw std::runtime_error("resource stress failure");
          }
        });
        captured.reset();
        Require(live == 1, "ready task owns captured heap resource");
        if (mode != 0) {
          coroutine.Resume();
          Require(live == 2 && !local_weak.expired(), "suspended task retains local and captured resources");
          if (mode == 2) {
            ExpectThrow<std::runtime_error>([&] { coroutine.Resume(); });
          } else if (mode == 3) {
            coroutine.Cancel();
          } else {
            coroutine.Resume();
          }
          Require(coroutine.HasFinished(), "resource stress task finishes");
          Require(live == 0 && captured_weak.expired() && local_weak.expired(),
                  "normal, exceptional or cancelled completion releases heap payloads");
        }
      }
      Require(live == 0 && captured_weak.expired() && local_weak.expired(),
              "repeated task destruction must not retain heap resources");
      RequireNoStackMappings();
    }
  }
}

void SuspendedCaptureReclaimed() {
  MappingTrackingScope tracking;
  int live = 0;
  for (int round = 0; round < 64; ++round) {
    std::weak_ptr<HeapResource> weak;
    {
      auto captured = std::make_shared<HeapResource>(live);
      weak = captured;
      Coroutine suspended([captured] { Coroutine::Yield(); });
      captured.reset();
      suspended.Resume();
      Require(live == 1 && !weak.expired(), "capture remains owned while task is suspended");
      suspended.Cancel();
      Require(suspended.HasFinished(), "cancelled capture task finishes");
      Require(live == 0 && weak.expired(), "cancellation releases entry capture before destruction");
    }
    Require(live == 0 && weak.expired(), "cancelled destruction does not retain entry capture");
    RequireNoStackMappings();
  }
}

void ExceptionPayloadReclaimed() {
  struct PayloadError : std::runtime_error {
    explicit PayloadError(std::shared_ptr<HeapResource> resource)
        : std::runtime_error("owned exception payload"), resource(std::move(resource)) {}
    std::shared_ptr<HeapResource> resource;
  };

  MappingTrackingScope tracking;
  int live = 0;
  for (int round = 0; round < 64; ++round) {
    std::weak_ptr<HeapResource> weak;
    {
      Coroutine coroutine([&] {
        auto resource = std::make_shared<HeapResource>(live);
        weak = resource;
        throw PayloadError(resource);
      });
      bool caught = false;
      try {
        coroutine.Resume();
      } catch (const PayloadError& error) {
        caught = error.resource->payload.size() == 32 * 1024;
      }
      Require(caught && coroutine.HasFinished(), "owned exception payload transferred");
      Require(live == 1 && !weak.expired(), "stored exception_ptr retains its payload");
    }
    Require(live == 0 && weak.expired(), "coroutine destruction releases exception_ptr payload");
    RequireNoStackMappings();
  }
}

void SuspendedStackResourceReclaimed() {
  RunInChild([] {
    MappingTrackingScope tracking;
    int live = 0;
    bool continued = false;
    std::weak_ptr<HeapResource> weak;
    {
      Coroutine suspended([&] {
        auto local = std::make_shared<HeapResource>(live);
        weak = local;
        Coroutine::Yield();
        continued = true;
      });
      suspended.Resume();
      Require(live == 1 && !weak.expired(), "local heap resource lives on suspended stack");
      suspended.Cancel();
      Require(suspended.HasFinished() && !continued, "cancellation unwinds instead of executing task tail");
      Require(live == 0 && weak.expired(), "cancellation destroys suspended stack-local heap resource");
      Require(Coroutine::Current() == nullptr, "caller restored after cancellation");
    }
    RequireNoStackMappings();
  });
}

void CancelReady() {
  RunInChild([] {
    MappingTrackingScope tracking;
    int live = 0;
    bool executed = false;
    std::weak_ptr<HeapResource> weak;
    {
      auto captured = std::make_shared<HeapResource>(live);
      weak = captured;
      Coroutine coroutine([captured, &executed] {
        executed = true;
        Coroutine::Yield();
      });
      captured.reset();
      coroutine.Cancel();
      Require(!executed && coroutine.HasFinished(), "ready cancellation must not execute entry");
      Require(live == 0 && weak.expired(), "ready cancellation releases entry capture");
      coroutine.Cancel();
      ExpectThrow<std::logic_error>([&] { coroutine.Resume(); });
      Require(Coroutine::Current() == nullptr, "ready cancellation leaves caller current unchanged");
    }
    RequireNoStackMappings();
  });
}

void CancelFinished() {
  RunInChild([] {
    int executions = 0;
    Coroutine completed([&] { ++executions; });
    completed.Resume();
    completed.Cancel();
    completed.Cancel();
    Require(completed.HasFinished() && executions == 1, "finished cancellation is idempotent");
    ExpectThrow<std::logic_error>([&] { completed.Resume(); });

    Coroutine failed([] { throw std::runtime_error("finished task failure"); });
    ExpectThrow<std::runtime_error>([&] { failed.Resume(); });
    failed.Cancel();
    failed.Cancel();
    Require(failed.HasFinished(), "cancelling a failed task must not replay its exception");
    Require(Coroutine::Current() == nullptr, "finished cancellation preserves caller current");
  });
}

void CancellationUnwindsRecursiveFrames() {
  RunInChild([] {
    int live = 0;
    std::vector<int> destruction_order;
    destruction_order.reserve(5);
    Coroutine coroutine([&] { ThrowFromRecursiveFrames(4, live, destruction_order); });
    coroutine.Resume();
    Require(live == 5 && destruction_order.empty(), "recursive frames live before cancellation");
    coroutine.Cancel();
    Require(coroutine.HasFinished() && live == 0, "cancellation unwinds all recursive frames");
    Require(destruction_order == std::vector<int>({0, 1, 2, 3, 4}), "cancellation preserves destruction order");
    Require(Coroutine::Current() == nullptr, "recursive cancellation restores caller current");
    coroutine.Cancel();
    Require(destruction_order.size() == 5, "repeated cancellation must not destroy objects twice");
  });
}

void NestedCancellation() {
  RunInChild([] {
    int parent_live = 0;
    int child_live = 0;
    bool child_continued = false;
    bool parent_continued = false;
    bool child_cancelled = false;
    Coroutine* parent_pointer = nullptr;
    Coroutine parent([&] {
      Lifetime parent_lifetime(parent_live);
      Coroutine child([&] {
        Lifetime child_lifetime(child_live);
        Coroutine::Yield();
        child_continued = true;
      });
      child.Resume();
      child.Cancel();
      Require(child.HasFinished() && child_live == 0 && !child_continued, "parent cancels child without executing child tail");
      Require(Coroutine::Current() == parent_pointer && parent_live == 1, "child cancellation restores running parent");
      child_cancelled = true;
      Coroutine::Yield();
      parent_continued = true;
    });
    parent_pointer = &parent;
    parent.Resume();
    Require(child_cancelled && parent_live == 1, "parent remains suspended after cancelling child");
    parent.Cancel();
    Require(parent.HasFinished() && parent_live == 0 && !parent_continued, "parent cancellation unwinds remaining parent frame");
    Require(Coroutine::Current() == nullptr, "nested cancellation restores main current");
  });
}

void RunningCancellationRequest() {
  RunInChild([] {
    int live = 0;
    bool requested = false;
    bool continued = false;
    Coroutine* pointer = nullptr;
    Coroutine coroutine([&] {
      Lifetime lifetime(live);
      pointer->Cancel();
      Require(Coroutine::Current() == pointer && pointer->GetState() == Coroutine::State::Running,
              "running cancellation registers a request without reentrant resume");
      requested = true;
      Coroutine::Yield();
      continued = true;
    });
    pointer = &coroutine;
    coroutine.Resume();
    Require(requested && Coroutine::Current() == nullptr, "running cancellation returns to caller");
    if (!coroutine.HasFinished()) {
      Require(coroutine.GetState() == Coroutine::State::Suspended, "pending cancellation reaches a yield checkpoint");
      coroutine.Resume();
    }
    Require(coroutine.HasFinished() && live == 0 && !continued, "pending request cancels at yield checkpoint");
  });
}

void CancelReadyThreadAffinity() {
  RunInChild([] {
    bool executed = false;
    bool rejected = false;
    std::exception_ptr unexpected;
    Coroutine coroutine([&] { executed = true; });
    std::thread worker([&] {
      try {
        coroutine.Cancel();
      } catch (const std::logic_error&) {
        rejected = true;
      } catch (...) {
        unexpected = std::current_exception();
      }
    });
    worker.join();
    if (unexpected) {
      std::rethrow_exception(unexpected);
    }
    Require(rejected, "cross-thread ready cancellation must be rejected");
    Require(coroutine.GetState() == Coroutine::State::Ready && !executed,
            "rejected cancellation must preserve ready state and entry");
    coroutine.Resume();
    Require(executed && coroutine.HasFinished(), "owner can execute task after rejected cancellation");
  });
}

void CancelSuspendedThreadAffinity() {
  RunInChild([] {
    int progress = 0;
    bool rejected = false;
    std::exception_ptr unexpected;
    Coroutine coroutine([&] {
      ++progress;
      Coroutine::Yield();
      ++progress;
    });
    coroutine.Resume();
    std::thread worker([&] {
      try {
        coroutine.Cancel();
      } catch (const std::logic_error&) {
        rejected = true;
      } catch (...) {
        unexpected = std::current_exception();
      }
    });
    worker.join();
    const Coroutine::State rejected_state = coroutine.GetState();
    const int rejected_progress = progress;
    if (coroutine.GetState() == Coroutine::State::Suspended) {
      coroutine.Resume();
    }
    if (unexpected) {
      std::rethrow_exception(unexpected);
    }
    Require(rejected && rejected_state == Coroutine::State::Suspended && rejected_progress == 1,
            "cross-thread cancellation must reject without executing task");
    Require(progress == 2 && coroutine.HasFinished(), "rejected cancellation must not leave a cancellation request behind");
    Require(Coroutine::Current() == nullptr, "rejected cancellation preserves owner caller current");
  });
}

void SuspendedDestructionRejected() {
  RunInChild([] {
    std::set_terminate([] { std::abort(); });
    Coroutine suspended([] { Coroutine::Yield(); });
    suspended.Resume();
    if (suspended.GetState() != Coroutine::State::Suspended) {
      ::_exit(6);
    }
  }, SIGABRT);
}

void CoroutineMustNotBeCopied() {
  Require(!std::is_copy_constructible<Coroutine>::value &&
              !std::is_copy_assignable<Coroutine>::value,
          "copying a coroutine duplicates stack ownership and saved this pointers");
}

void StackAllocationFailure() {
  RunInChild([] {
    MappingTrackingScope tracking;
    int live = 0;
    std::weak_ptr<HeapResource> weak;
    bool rejected = false;
    {
      auto resource = std::make_shared<HeapResource>(live);
      weak = resource;
      mapping_tracker.fail_next_mmap = true;
      try {
        Coroutine coroutine([resource] {});
      } catch (const std::system_error& error) {
        rejected = error.code().value() == ENOMEM;
      } catch (const std::bad_alloc&) {
        rejected = true;
      }
    }
    Require(rejected, "mmap ENOMEM must throw rather than write through MAP_FAILED");
    Require(!mapping_tracker.fail_next_mmap && live == 0 && weak.expired(),
            "failed stack allocation releases entry captures");
    RequireNoStackMappings();
  });
}

void GuardProtectionFailure() {
  RunInChild([] {
    MappingTrackingScope tracking;
    int live = 0;
    std::weak_ptr<HeapResource> weak;
    bool rejected = false;
    {
      auto resource = std::make_shared<HeapResource>(live);
      weak = resource;
      mapping_tracker.fail_next_mprotect = true;
      try {
        Coroutine coroutine([resource] {});
      } catch (const std::system_error& error) {
        rejected = error.code().value() == EACCES;
      }
    }
    Require(rejected, "failed guard protection must throw, not return an unprotected coroutine");
    Require(!mapping_tracker.fail_next_mprotect && live == 0 && weak.expired(),
            "guard protection failure releases entry captures");
    Require(mapping_tracker.created == 1, "guard protection failed after allocating one mapping");
    RequireNoStackMappings();
  });
}

void StackGuardSizeOverflow() {
  RunInChild([] {
    MappingTrackingScope tracking;
    const long page_size_result = ::sysconf(_SC_PAGESIZE);
    Require(page_size_result > 0, "query page size for mapping overflow");
    const std::size_t page_size = static_cast<std::size_t>(page_size_result);
    const std::size_t request = std::numeric_limits<std::size_t>::max() - (page_size - 1);
    ExpectThrow<std::length_error>([&] { Coroutine coroutine([] {}, request); });
    Require(mapping_tracker.created == 0, "guard page addition overflow rejected before mmap");
    RequireNoStackMappings();
  });
}

void StackStoredSizeOverflow() {
  RunInChild([] {
    MappingTrackingScope tracking;
    const std::size_t request = static_cast<std::size_t>(std::numeric_limits<std::size_t>::max());
    ExpectThrow<std::length_error>([&] { Coroutine coroutine([] {}, request); });
    Require(mapping_tracker.created == 0, "page rounding must not truncate int32 stack and mapping sizes");
    RequireNoStackMappings();
  });
}

void FloatingPointControlOnUnwind() {
  RunInChild([] {
    for (int mode = 0; mode < 2; ++mode) {
      Require(std::fesetround(FE_UPWARD) == 0, "set caller rounding before unwind test");
      bool task_control_observed = false;
      Coroutine coroutine([&] {
        struct ObserveControl {
          bool& observed;
          ~ObserveControl() {
            observed = std::fegetround() == FE_DOWNWARD &&
                (_mm_getcsr() & _MM_ROUND_MASK) == _MM_ROUND_DOWN;
          }
        } observer{task_control_observed};
        Require(std::fesetround(FE_DOWNWARD) == 0, "set task rounding before unwind");
        if (mode == 0) {
          throw std::runtime_error("control unwind failure");
        }
        Coroutine::Yield();
      });
      if (mode == 0) {
        ExpectThrow<std::runtime_error>([&] { coroutine.Resume(); });
      } else {
        coroutine.Resume();
        Require(std::fesetround(FE_UPWARD) == 0, "set caller rounding before cancellation");
        coroutine.Cancel();
      }
      Require(task_control_observed && coroutine.HasFinished(), "destructors run with task floating-point control");
      Require(std::fegetround() == FE_UPWARD && (_mm_getcsr() & _MM_ROUND_MASK) == _MM_ROUND_UP,
              "exception and cancellation restore caller floating-point control");
    }
  });
}

}  // namespace

extern "C" void* __wrap_mmap(void* address, std::size_t length, int protection,
                              int flags, int fd, off_t offset) {
  if (mapping_tracker.enabled && mapping_tracker.fail_next_mmap) {
    mapping_tracker.fail_next_mmap = false;
    errno = ENOMEM;
    return MAP_FAILED;
  }
  void* result = __real_mmap(address, length, protection, flags, fd, offset);
  if (!mapping_tracker.enabled || result == MAP_FAILED) {
    return result;
  }
  ++mapping_tracker.created;
  mapping_tracker.live_bytes += length;
  for (auto& record : mapping_tracker.records) {
    if (record.length == 0) {
      record = MappingRecord{result, length};
      return result;
    }
  }
  mapping_tracker.capacity_exceeded = true;
  return result;
}

extern "C" int __wrap_munmap(void* address, std::size_t length) {
  const int result = __real_munmap(address, length);
  if (!mapping_tracker.enabled) {
    return result;
  }
  if (result == 0) {
    for (auto& record : mapping_tracker.records) {
      if (record.length != 0 && record.address == address && record.length == length) {
        ++mapping_tracker.released;
        mapping_tracker.live_bytes -= length;
        record = MappingRecord{};
        return result;
      }
    }
  }
  mapping_tracker.invalid_release = true;
  return result;
}

extern "C" int __wrap_mprotect(void* address, std::size_t length, int protection) {
  if (mapping_tracker.enabled && mapping_tracker.fail_next_mprotect) {
    mapping_tracker.fail_next_mprotect = false;
    errno = EACCES;
    return -1;
  }
  return __real_mprotect(address, length, protection);
}

int main() {
  struct Test {
    const char* name;
    void (*run)();
  };
  const Test tests[] = {
      {"interleaving", Interleaving},
      {"stack locals and RAII", StackLocals},
      {"nested resume", NestedResume},
      {"exception transfer", Exceptions},
      {"immediate exception", ImmediateException},
      {"non-standard exceptions", NonStandardExceptions},
      {"exception unwind order", ExceptionUnwindOrder},
      {"nested exception caught", NestedExceptionCaught},
      {"nested exception propagation", NestedExceptionPropagation},
      {"exception isolation", ExceptionIsolation},
      {"invalid operations", InvalidOperations},
      {"thread affinity", ThreadAffinity},
      {"floating-point control", FloatingPointControl},
      {"repeated switches", RepeatedSwitches},
      {"completion and capture lifetime", CompletionAndCaptureLifetime},
      {"many coroutines isolation", ManyCoroutinesIsolation},
      {"recursive stack frames", RecursiveStackFrames},
      {"aligned stack locals", AlignedStackLocals},
      {"stack size boundaries", StackSizeBoundaries},
      {"current thread isolation", CurrentThreadIsolation},
      {"suspended thread affinity", SuspendedThreadAffinity},
      {"guard page stack overflow", GuardPageStackOverflow},
      {"stack mappings reclaimed", StackMappingsReclaimed},
      {"heap resources reclaimed", HeapResourcesReclaimed},
      {"suspended capture reclaimed", SuspendedCaptureReclaimed},
      {"exception payload reclaimed", ExceptionPayloadReclaimed},
      {"suspended stack resource reclaimed", SuspendedStackResourceReclaimed},
      {"cancel ready", CancelReady},
      {"cancel finished", CancelFinished},
      {"cancellation unwinds recursive frames", CancellationUnwindsRecursiveFrames},
      {"nested cancellation", NestedCancellation},
      {"running cancellation request", RunningCancellationRequest},
      {"cancel ready thread affinity", CancelReadyThreadAffinity},
      {"cancel suspended thread affinity", CancelSuspendedThreadAffinity},
      {"suspended destruction rejected", SuspendedDestructionRejected},
      {"coroutine must not be copied", CoroutineMustNotBeCopied},
      {"stack allocation failure", StackAllocationFailure},
      {"guard protection failure", GuardProtectionFailure},
      {"stack guard size overflow", StackGuardSizeOverflow},
      {"stack stored size overflow", StackStoredSizeOverflow},
      {"floating-point control on unwind", FloatingPointControlOnUnwind},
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
