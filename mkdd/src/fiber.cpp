#include "fiber.hpp"

#include <cstdint>
#include <cstdlib>
#include <system_error>
#include <thread>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <pthread.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

// The sanitizers follow stack switches only when told of them.
#if defined(__SANITIZE_ADDRESS__)
#define MKDD_FIBER_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define MKDD_FIBER_ASAN 1
#endif
#endif
#if defined(__SANITIZE_THREAD__)
#define MKDD_FIBER_TSAN 1
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define MKDD_FIBER_TSAN 1
#endif
#endif
#if defined(MKDD_FIBER_TSAN) && !defined(_WIN32)
extern "C" void* __tsan_get_current_fiber();
extern "C" void* __tsan_create_fiber(unsigned flags);
extern "C" void __tsan_destroy_fiber(void* fiber);
extern "C" void __tsan_switch_to_fiber(void* fiber, unsigned flags);
#endif
#if defined(MKDD_FIBER_ASAN) && !defined(_WIN32)
extern "C" void __asan_unpoison_memory_region(const volatile void* at, size_t size);
extern "C" void __sanitizer_start_switch_fiber(void** fake_stack_save, const void* bottom, size_t size);
extern "C" void __sanitizer_finish_switch_fiber(void* fake_stack_save, const void** bottom_old, size_t* size_old);
#endif

namespace mkdd {

namespace {
thread_local Fiber* tl_running = nullptr;
}

#if defined(_WIN32)

struct Fiber {
    void* handle = nullptr;
    void (*fn)(void*) = nullptr;
    void* arg = nullptr;
    bool made = false;
};

namespace {
void CALLBACK fiber_main(void* p) {
    const Fiber* const f = static_cast<const Fiber*>(p);
    f->fn(f->arg);
    std::abort();  // (fn never returns: its fiber's end would end the thread)
}
}  // namespace

Fiber* fiber_of_this_thread() {
    thread_local Fiber own;
    if (!own.handle) {
        own.handle = IsThreadAFiber() ? GetCurrentFiber() : ConvertThreadToFiberEx(nullptr, FIBER_FLAG_FLOAT_SWITCH);
        if (!own.handle) return nullptr;
        tl_running = &own;
    }
    return &own;
}
Fiber* make_fiber(std::size_t size, void (*fn)(void*), void* arg) {
    auto* const f = new Fiber{nullptr, fn, arg, true};
    f->handle = CreateFiberEx(64u << 10, size, FIBER_FLAG_FLOAT_SWITCH, fiber_main, f);
    if (f->handle) return f;
    delete f;
    return nullptr;
}
void switch_fiber(Fiber*, Fiber* to, bool) {
    tl_running = to;
    SwitchToFiber(to->handle);
}
void free_fiber(Fiber* f) {
    if (!f || !f->made) return;
    DeleteFiber(f->handle);
    delete f;
}

#else

struct Fiber {
    void* sp = nullptr;    // where it left off, while it isn't running
    void* map = nullptr;   // the mapping, its guard page at the bottom (null: the thread's own stack)
    std::size_t mapped = 0;
    void (*fn)(void*) = nullptr;
    void* arg = nullptr;
#if defined(MKDD_FIBER_ASAN)
    void* fake = nullptr;
    const void* bottom = nullptr;
    size_t usable = 0;
#endif
#if defined(MKDD_FIBER_TSAN)
    void* told = nullptr;  // the sanitizer's name for it
#endif
};

#if defined(__APPLE__)
#define MKDD_ASM_NAME(name) "_" name
#else
#define MKDD_ASM_NAME(name) name
#endif

// mkdd_switch_stack(save, to): the registers a call must keep, and the floating-point control word,
// onto this stack; its pointer into *save; then the same off the stack `to`.
// mkdd_fiber_start: where a new stack's first switch lands, its function and argument in two of
// those registers. The unwinder is told that nothing is above it.
extern "C" void mkdd_switch_stack(void** save, void* to);
extern "C" void mkdd_fiber_start();

#if defined(__x86_64__)
__asm__(
    ".text\n"
    ".p2align 4\n"
    ".globl " MKDD_ASM_NAME("mkdd_switch_stack") "\n"
    MKDD_ASM_NAME("mkdd_switch_stack") ":\n"
    "  pushq %rbp\n"
    "  pushq %rbx\n"
    "  pushq %r12\n"
    "  pushq %r13\n"
    "  pushq %r14\n"
    "  pushq %r15\n"
    "  subq $8, %rsp\n"
    "  stmxcsr (%rsp)\n"
    "  fnstcw 4(%rsp)\n"
    "  movq %rsp, (%rdi)\n"
    "  movq %rsi, %rsp\n"
    "  ldmxcsr (%rsp)\n"
    "  fldcw 4(%rsp)\n"
    "  addq $8, %rsp\n"
    "  popq %r15\n"
    "  popq %r14\n"
    "  popq %r13\n"
    "  popq %r12\n"
    "  popq %rbx\n"
    "  popq %rbp\n"
    "  ret\n"
    ".p2align 4\n"
    ".globl " MKDD_ASM_NAME("mkdd_fiber_start") "\n"
    MKDD_ASM_NAME("mkdd_fiber_start") ":\n"
    "  .cfi_startproc\n"
    "  .cfi_undefined %rip\n"
    "  movq %r13, %rdi\n"
    "  xorl %ebp, %ebp\n"
    "  call *%r12\n"
    "  ud2\n"
    "  .cfi_endproc\n");
namespace {
constexpr std::size_t kFrame = 8 * 8;  // the control words, r15, r14, r13, r12, rbx, rbp, the return address
void first_frame(uint64_t* at, void (*fn)(void*), void* arg) {
    uint32_t mxcsr = 0;
    uint16_t x87 = 0;
    __asm__ volatile("stmxcsr %0\n\tfnstcw %1" : "=m"(mxcsr), "=m"(x87));
    at[0] = uint64_t{x87} << 32 | mxcsr;
    at[1] = at[2] = 0;
    at[3] = reinterpret_cast<uint64_t>(arg);
    at[4] = reinterpret_cast<uint64_t>(fn);
    at[5] = at[6] = 0;
    at[7] = reinterpret_cast<uint64_t>(&mkdd_fiber_start);
}
}  // namespace
#elif defined(__aarch64__)
__asm__(
    ".text\n"
    ".p2align 4\n"
    ".globl " MKDD_ASM_NAME("mkdd_switch_stack") "\n"
    MKDD_ASM_NAME("mkdd_switch_stack") ":\n"
    "  sub sp, sp, #176\n"
    "  stp x19, x20, [sp]\n"
    "  stp x21, x22, [sp, #16]\n"
    "  stp x23, x24, [sp, #32]\n"
    "  stp x25, x26, [sp, #48]\n"
    "  stp x27, x28, [sp, #64]\n"
    "  stp x29, x30, [sp, #80]\n"
    "  stp d8, d9, [sp, #96]\n"
    "  stp d10, d11, [sp, #112]\n"
    "  stp d12, d13, [sp, #128]\n"
    "  stp d14, d15, [sp, #144]\n"
    "  mrs x9, fpcr\n"
    "  str x9, [sp, #160]\n"
    "  mov x9, sp\n"
    "  str x9, [x0]\n"
    "  mov sp, x1\n"
    "  ldr x9, [sp, #160]\n"
    "  msr fpcr, x9\n"
    "  ldp x19, x20, [sp]\n"
    "  ldp x21, x22, [sp, #16]\n"
    "  ldp x23, x24, [sp, #32]\n"
    "  ldp x25, x26, [sp, #48]\n"
    "  ldp x27, x28, [sp, #64]\n"
    "  ldp x29, x30, [sp, #80]\n"
    "  ldp d8, d9, [sp, #96]\n"
    "  ldp d10, d11, [sp, #112]\n"
    "  ldp d12, d13, [sp, #128]\n"
    "  ldp d14, d15, [sp, #144]\n"
    "  add sp, sp, #176\n"
    "  ret\n"
    ".p2align 4\n"
    ".globl " MKDD_ASM_NAME("mkdd_fiber_start") "\n"
    MKDD_ASM_NAME("mkdd_fiber_start") ":\n"
    "  .cfi_startproc\n"
    "  .cfi_undefined x30\n"
    "  mov x0, x20\n"
    "  mov x29, #0\n"
    "  mov x30, #0\n"
    "  blr x19\n"
    "  brk #0\n"
    "  .cfi_endproc\n");
namespace {
constexpr std::size_t kFrame = 176;
void first_frame(uint64_t* at, void (*fn)(void*), void* arg) {
    for (std::size_t i = 0; i < kFrame / 8; ++i) at[i] = 0;
    at[0] = reinterpret_cast<uint64_t>(fn);
    at[1] = reinterpret_cast<uint64_t>(arg);
    at[11] = reinterpret_cast<uint64_t>(&mkdd_fiber_start);
    uint64_t fpcr = 0;
    __asm__ volatile("mrs %0, fpcr" : "=r"(fpcr));
    at[20] = fpcr;
}
}  // namespace
#else
#error "this processor's stack switch is still to be written (mkdd_switch_stack, above)"
#endif

namespace {
// The first thing a stack runs: the sanitizer hears that the switch to it is over.
void fiber_main(void* p) {
    Fiber* const f = static_cast<Fiber*>(p);
#if defined(MKDD_FIBER_ASAN)
    __sanitizer_finish_switch_fiber(nullptr, nullptr, nullptr);
#endif
    f->fn(f->arg);
    std::abort();
}
}  // namespace

Fiber* fiber_of_this_thread() {
    thread_local Fiber own;
    if (!tl_running) {
        tl_running = &own;
#if defined(MKDD_FIBER_TSAN)
        own.told = __tsan_get_current_fiber();
#endif
#if defined(MKDD_FIBER_ASAN)
        pthread_attr_t a;
#if defined(__APPLE__)
        own.usable = pthread_get_stacksize_np(pthread_self());
        own.bottom = static_cast<const char*>(pthread_get_stackaddr_np(pthread_self())) - own.usable;
        (void)a;
#else
        if (pthread_getattr_np(pthread_self(), &a) == 0) {
            void* low = nullptr;
            size_t size = 0;
            if (pthread_attr_getstack(&a, &low, &size) == 0) own.bottom = low, own.usable = size;
            pthread_attr_destroy(&a);
        }
#endif
#endif
    }
    return &own;
}

// Below each stack, never to be touched. More than the one page a system gives its threads: a function
// with a frame larger than that could step over it, into the stack that lies below.
constexpr std::size_t kGuard = 256u << 10;

Fiber* make_fiber(std::size_t size, void (*fn)(void*), void* arg) {
    const long system_page = sysconf(_SC_PAGESIZE);
    const std::size_t page = system_page > 0 ? static_cast<std::size_t>(system_page) : 4096;
    const std::size_t all = ((size + page - 1) & ~(page - 1)) + kGuard;
    int flags = MAP_PRIVATE | MAP_ANONYMOUS;
#if defined(MAP_NORESERVE)
    flags |= MAP_NORESERVE;
#endif
#if defined(MAP_STACK)
    flags |= MAP_STACK;
#endif
    void* const map = mmap(nullptr, all, PROT_READ | PROT_WRITE, flags, -1, 0);
    if (map == MAP_FAILED) return nullptr;
    if (mprotect(map, kGuard, PROT_NONE) != 0) {  // (without it an overflow would write into another stack)
        munmap(map, all);
        return nullptr;
    }
#if defined(MADV_NOHUGEPAGE)
    // A few pages of the sixteen megabytes are used: not 2 MB at the first touch.
    (void)madvise(map, all, MADV_NOHUGEPAGE);
#endif
    auto* const f = new Fiber;
    f->map = map, f->mapped = all, f->fn = fn, f->arg = arg;
    auto* const top = static_cast<unsigned char*>(map) + all;  // (page aligned: more than the 16 bytes a call needs)
    // The frame of the first switch, right below the top: once it is popped, the stack pointer is the top.
    f->sp = top - kFrame;
    first_frame(reinterpret_cast<uint64_t*>(f->sp), fiber_main, f);
#if defined(MKDD_FIBER_ASAN)
    f->bottom = static_cast<unsigned char*>(map) + kGuard, f->usable = all - kGuard;
#endif
#if defined(MKDD_FIBER_TSAN)
    f->told = __tsan_create_fiber(0);
#endif
    return f;
}

void switch_fiber(Fiber* from, Fiber* to, [[maybe_unused]] bool last) {
    tl_running = to;
#if defined(MKDD_FIBER_ASAN)
    __sanitizer_start_switch_fiber(last ? nullptr : &from->fake, to->bottom, to->usable);
#endif
#if defined(MKDD_FIBER_TSAN)
    __tsan_switch_to_fiber(to->told, 0);
#endif
    mkdd_switch_stack(&from->sp, to->sp);
#if defined(MKDD_FIBER_ASAN)
    __sanitizer_finish_switch_fiber(from->fake, nullptr, nullptr);
#endif
}

void free_fiber(Fiber* f) {
    if (!f || !f->map) return;
#if defined(MKDD_FIBER_TSAN)
    __tsan_destroy_fiber(f->told);
#endif
#if defined(MKDD_FIBER_ASAN)
    // (Its last frames never returned: what they marked would stay on whatever is mapped here next.)
    __asan_unpoison_memory_region(f->bottom, f->usable);
#endif
    munmap(f->map, f->mapped);
    delete f;
}

#endif

bool on_made_stack() {
#if defined(_WIN32)
    return tl_running && tl_running->made;
#else
    return tl_running && tl_running->map;
#endif
}

void on_thread_stack(void (*fn)(void*), void* arg) {
    if (on_made_stack()) {
        try {
            std::thread(fn, arg).join();
            return;
        } catch (const std::system_error&) {}  // (no thread to be had: here, then)
    }
    fn(arg);
}

}  // namespace mkdd
