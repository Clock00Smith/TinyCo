#include "tinyco/coroutine.hpp"
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <utility>
extern "C" void swap_context(void** from, void** to) asm("swap_context");
extern "C" void trampoline() asm("trampoline");
// 保存下现场到from，然后load一下之前的到to，把retptr塞上，然后ret
// from 在rdi, to在rsi

asm(R"(
swap_context: 
# 存一下现在的现场
subq $8, %rsp # 跳一下，这个地方call压了个返回地址
fnstcw 4(%rsp) # 存一下ctrlword
stmxcsr (%rsp) # 存一下mxcsr
pushq %r15 # 几个caller save
pushq %r14
pushq %r13
pushq %r12
pushq %rbp
pushq %rbx

movq %rsp, (%rdi) # 把栈指针rsp存到from
movq (%rsi), %rsp # 把to存起来的那个拉出来到rsp

# 把to里面的东西读出来
# 和存的时候反过来
popq %rbx
popq %rbp
popq %r12
popq %r13
popq %r14
popq %r15
ldmxcsr (%rsp) # 恢复mxcsr
fldcw 4(%rsp) # 恢复ctrlword
addq $8, %rsp
# 这里有个call压的返回地址
ret)");

asm(R"(
trampoline:
movq %r12, %rdi
call *%r13

)");
namespace tinyco {
/* low
0               64
+----------------+
| rbx            |
| rbp            |
| r12            |
| r13            |
| r14            |
| r15            |
| rsp            |
| rip            |
| mscsr| x87     |
+----------------+
high
实际上是反过来的从高到低
*/
struct Context {
  uint64_t rbx;
  uint64_t rbp;
  uint64_t r12;
  uint64_t r13;
  uint64_t r14;
  uint64_t r15;
  uint32_t mxcsr;
  uint16_t x87;
  uint16_t padding;
  uint64_t return_adress;
};
Coroutine* Coroutine::current_ = nullptr;
int32_t Coroutine::g_co_id_ = 0;

Coroutine* Coroutine::Current() { return current_; }
Coroutine::Coroutine(std::function<void()> entry, int32_t stack_size) : entry_(std::move(entry)), co_id_(g_co_id_++) {
  if (stack_size < 65536) {
    stack_size = 65536;
  }
  const long page_size_result = ::sysconf(_SC_PAGESIZE);
  const size_t page_size = page_size_result == -1 ? 4096 : page_size_result;
  stack_size_ = (stack_size + page_size - 1) / page_size * page_size;
  map_size_ = stack_size_ + page_size;
  mapping_addr_ = ::mmap(nullptr, map_size_, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  ::mprotect(mapping_addr_, page_size, PROT_NONE);
  auto tmp_mapping_addr_ = reinterpret_cast<uint8_t*>(mapping_addr_);
  auto top = tmp_mapping_addr_ + map_size_;  // 翻过来
  tinyco::Context context{};
  __asm__ volatile("stmxcsr %0" : "=m"(context.mxcsr));
  __asm__ volatile("fnstcw %0" : "=m"(context.x87));
  context.r12 = reinterpret_cast<uint64_t>(this);
  context.r13 = reinterpret_cast<uint64_t>(&Coroutine::Entry);
  context.return_adress = reinterpret_cast<uint64_t>(&trampoline);
  stack_ = reinterpret_cast<void*>(top - sizeof(context));  // 栈顶,塞进去context
  std::memcpy(stack_, &context, sizeof(context));

  state_ = State::Ready;
}

void Coroutine::Resume() {
  if (state_ == State::Ready || state_ == State::Suspended) {
    state_ = State::Running;
    auto prev = current_;
    current_ = this;
    swap_context(&caller_stack_, &stack_);
    current_ = prev;
  }
}
void Coroutine::Entry(void* co) noexcept {
  Coroutine* self = reinterpret_cast<Coroutine*>(co);
  self->entry_();

  self->entry_ = nullptr;
  self->state_ = State::Finished;

  swap_context(&self->stack_, &self->caller_stack_);
}

void Coroutine::Yield() {
  Coroutine* cur_ = current_;
  current_->state_ = State::Suspended;
  swap_context(&cur_->stack_, &cur_->caller_stack_);
}

bool Coroutine::HasFinished() const { return state_ == State::Finished; }

Coroutine::~Coroutine() {
  if (mapping_addr_ != nullptr) {
    ::munmap(mapping_addr_, map_size_);
  }
}
int32_t Coroutine::StackSize() const { return map_size_; }
Coroutine::State Coroutine::GetState() const { return state_; }
}  // namespace tinyco
