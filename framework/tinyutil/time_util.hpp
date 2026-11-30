#pragma once
#include <chrono>

namespace tinyutil {
class TimeUtil {
 public:
  inline static int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
  }
};
}  // namespace tinyutil