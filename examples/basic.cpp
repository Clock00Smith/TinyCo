#include "tinyco/coroutine.hpp"

#include <iostream>

int main() {
  tinyco::Coroutine a([] {
    int local = 10;
    for (int step = 1; step <= 3; ++step) {
      std::cout << "A: step=" << step << ", local=" << local++ << '\n';
      if (step < 3) {
        tinyco::Coroutine::Yield();
      }
    }
  });

  tinyco::Coroutine b([] {
    int local = 100;
    for (int step = 1; step <= 3; ++step) {
      std::cout << "B: step=" << step << ", local=" << local++ << '\n';
      if (step < 3) {
        tinyco::Coroutine::Yield();
      }
    }
  });

  while (!a.HasFinished() || !b.HasFinished()) {
    if (!a.HasFinished()) {
      a.Resume();
    }
    if (!b.HasFinished()) {
      b.Resume();
    }
  }

  std::cout << "Both coroutines finished on the calling thread.\n";
}
