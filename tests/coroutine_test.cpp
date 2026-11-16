#include "tinyco/coroutine.hpp"

#include <cfenv>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <xmmintrin.h>

namespace {

using tinyco::Coroutine;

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

}  // namespace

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
      {"invalid operations", InvalidOperations},
      {"thread affinity", ThreadAffinity},
      {"floating-point control", FloatingPointControl},
      {"repeated switches", RepeatedSwitches},
  };
  for (const Test& test : tests) {
    std::cout << "[ RUN ] " << test.name << std::endl;
    try {
      test.run();
    } catch (const std::exception& error) {
      std::cerr << "[ FAIL ] " << test.name << ": " << error.what() << '\n';
      return 1;
    } catch (...) {
      std::cerr << "[ FAIL ] " << test.name << ": unknown exception\n";
      return 1;
    }
    std::cout << "[ OK ] " << test.name << '\n';
  }
  std::cout << "All 8 cases passed.\n";
}
