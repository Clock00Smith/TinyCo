#pragma once
#include <cstdint>

namespace tinyserver {
class RingBuffer {
 public:
  RingBuffer(int32_t size) : size_(size) {};

 private:
  char* buff_;
  int32_t start_, end_, size_;
};
}  // namespace tinyserver