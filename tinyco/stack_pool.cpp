#include "tinyco/stack_pool.hpp"

#include <sys/mman.h>
#include <unistd.h>

#include <cstdint>
#include <limits>
#include <system_error>

namespace tinyco {

StackPool& StackPool::GetInstance() {
  thread_local StackPool instance_;
  return instance_;
}

StackPool::~StackPool() { DrainAll(); }

void StackPool::SetCapacityAndPrepare(size_t cap) {
  if (cap > kMaxCapacity) {
    cap = kMaxCapacity;
  }
  DrainAll();
  cap_ = cap;
  free_stacks_.reserve(cap_);
  for (size_t i = 0; i < cap_; ++i) {
    free_stacks_.push_back(CreateCoStack(kPooledStackSize));
  }
}

CoStack* StackPool::CreateCoStack(size_t stack_size) {
  const long page_size_result = ::sysconf(_SC_PAGESIZE);
  const size_t page_size = page_size_result == -1 ? 4096 : page_size_result;
  const size_t max_size = std::numeric_limits<size_t>::max();
  if (stack_size > max_size - (page_size - 1)) {
    throw std::length_error("coroutine stack size overflows");
  }

  CoStack* stack = new CoStack{};
  stack->stack_size_ = (stack_size + page_size - 1) / page_size * page_size;
  if (stack->stack_size_ > max_size - page_size) {
    delete stack;
    throw std::length_error("coroutine stack size overflows");
  }
  stack->map_size_ = stack->stack_size_ + page_size;

  void* addr = ::mmap(nullptr, stack->map_size_, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (addr == MAP_FAILED) {
    delete stack;
    throw std::bad_alloc();
  }
  if (::mprotect(addr, page_size, PROT_NONE) == -1) {
    ::munmap(addr, stack->map_size_);
    delete stack;
    throw std::system_error(EACCES, std::system_category());
  }
  stack->mapping_addr_ = addr;
  stack->stack_ = static_cast<char*>(addr) + page_size;
  return stack;
}

void StackPool::Destroy(CoStack* stack) {
  if (stack == nullptr) {
    return;
  }
  if (stack->mapping_addr_ != nullptr) {
    ::munmap(stack->mapping_addr_, stack->map_size_);
  }
  delete stack;
}

CoStack* StackPool::Acquire(size_t stack_size) {
  while (!free_stacks_.empty()) {
    CoStack* stack = free_stacks_.back();
    free_stacks_.pop_back();
    return stack;
  }
  return CreateCoStack(stack_size);
}

void StackPool::Release(CoStack* stack) {
  if (stack == nullptr) {
    return;
  }
  if (free_stacks_.size() < cap_) {
    free_stacks_.push_back(stack);
    return;
  }
  Destroy(stack);
}

void StackPool::DrainAll() {
  for (CoStack* stack : free_stacks_) {
    Destroy(stack);
  }
  free_stacks_.clear();
}

size_t StackPool::CachedBytes() const {
  size_t total = 0;
  for (const CoStack* stack : free_stacks_) {
    total += stack->map_size_;
  }
  return total;
}

}  // namespace tinyco
