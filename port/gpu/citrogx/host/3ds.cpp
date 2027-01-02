// The calls of 3ds.h on a computer: threads, memory and the frame of an application.
#include "3ds.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <new>
#include <system_error>
#include <thread>

// ---- Threads ----

struct Thread_tag {
    std::thread thread;
};

namespace {

// All events and semaphores share one condition. The engine has only two threads.
std::mutex gStateLock;
std::condition_variable gStateChange;

} // namespace

void LightLock_Init(LightLock* lock) {
    __atomic_store_n(lock, 1, __ATOMIC_RELEASE);
}
void LightLock_Lock(LightLock* lock) {
    LightLock open = 1;
    while (!__atomic_compare_exchange_n(lock, &open, 0, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        open = 1;
        std::this_thread::yield();
    }
}
void LightLock_Unlock(LightLock* lock) {
    __atomic_store_n(lock, 1, __ATOMIC_RELEASE);
}

void LightEvent_Init(LightEvent* event, ResetType reset) {
    const std::lock_guard hold(gStateLock);
    *event = {0, reset};
}
void LightEvent_Signal(LightEvent* event) {
    {
        const std::lock_guard hold(gStateLock);
        event->signaled = 1;
    }
    gStateChange.notify_all();
}
void LightEvent_Wait(LightEvent* event) {
    std::unique_lock hold(gStateLock);
    gStateChange.wait(hold, [&] { return event->signaled; });
    if (event->reset == RESET_ONESHOT) {
        event->signaled = 0;
    }
}

void LightSemaphore_Init(LightSemaphore* semaphore, s16 count, s16 most) {
    const std::lock_guard hold(gStateLock);
    *semaphore = {count, most};
}
void LightSemaphore_Acquire(LightSemaphore* semaphore, s32 count) {
    std::unique_lock hold(gStateLock);
    gStateChange.wait(hold, [&] { return semaphore->count >= count; });
    semaphore->count -= count;
}
void LightSemaphore_Release(LightSemaphore* semaphore, s32 count) {
    {
        const std::lock_guard hold(gStateLock);
        semaphore->count = std::min(semaphore->count + count, semaphore->most);
    }
    gStateChange.notify_all();
}

Thread threadCreate(ThreadFunc entry, void* argument, size_t, int, int, bool detached) {
    if (detached) {
        return nullptr; // The engine joins its threads.
    }
    try {
        return new Thread_tag{std::thread(entry, argument)};
    } catch (const std::system_error&) {
        return nullptr;
    }
}
Result threadJoin(Thread thread, u64) {
    if (!thread || !thread->thread.joinable()) {
        return -1;
    }
    thread->thread.join();
    return 0;
}
void threadFree(Thread thread) {
    delete thread;
}

u64 svcGetSystemTick(void) {
    static const auto start = std::chrono::steady_clock::now();
    const std::chrono::duration<double> passed = std::chrono::steady_clock::now() - start;
    return u64(passed.count() * SYSCLOCK_ARM11);
}
void svcSleepThread(s64 nanoseconds) {
    std::this_thread::sleep_for(std::chrono::nanoseconds(nanoseconds));
}

// ---- Memory ----

namespace {

constexpr std::size_t kPage = 4096, kBankBytes = 3 << 20, kVideoBytes = 2 * kBankBytes;
constexpr u32 kVideoPhysical = 0x18000000, kLinearPhysical = 0x20000000;

// Take the first gap that is large enough.
class Pool {
public:
    void place(u8* start, std::size_t size) { start_ = start, size_ = size; }

    void* take(std::size_t bytes, std::size_t alignment) {
        const auto up = [&](std::size_t at) { return (at + alignment - 1) / alignment * alignment; };
        std::size_t at = 0;
        for (const auto& [offset, used] : used_) {
            if (up(at) + bytes <= offset) {
                break;
            }
            at = offset + used;
        }
        at = up(at);
        if (!bytes || at > size_ || bytes > size_ - at) {
            return nullptr;
        }
        used_[at] = bytes;
        return start_ + at;
    }
    bool give(const void* p) {
        const auto* at = static_cast<const u8*>(p);
        return at >= start_ && at < start_ + size_ && used_.erase(std::size_t(at - start_));
    }
    std::size_t left() const {
        std::size_t bytes = size_;
        for (const auto& [offset, used] : used_) {
            bytes -= used;
        }
        return bytes;
    }

private:
    u8* start_{};
    std::size_t size_{};
    std::map<std::size_t, std::size_t> used_; // The size of each block by offset.
};

std::size_t gLinearBytes = 64 << 20;
bool gHeapMade;

struct Heap {
    std::mutex lock;
    u8* bytes;
    Pool bank[2], linear;

    Heap() : bytes(static_cast<u8*>(std::aligned_alloc(kPage, kVideoBytes + gLinearBytes))) {
        if (!bytes) {
            std::abort();
        }
        // The console does not clear its memory. Noise shows a read of data that nobody wrote.
        u32 noise = 1;
        for (std::size_t at = 0; at < kVideoBytes + gLinearBytes; at += sizeof noise) {
            noise ^= noise << 13, noise ^= noise >> 17, noise ^= noise << 5;
            std::memcpy(bytes + at, &noise, sizeof noise);
        }
        bank[0].place(bytes, kBankBytes);
        bank[1].place(bytes + kBankBytes, kBankBytes);
        linear.place(bytes + kVideoBytes, gLinearBytes);
        gHeapMade = true;
    }
};
Heap& heap() {
    static Heap h; // The process owns it until exit, as on the console.
    return h;
}

} // namespace

bool hostLinear(size_t bytes) {
    if (gHeapMade || !bytes || bytes > 0x60000000) {
        return false;
    }
    gLinearBytes = (bytes + kPage - 1) / kPage * kPage;
    return true;
}
u8* hostMemory(void) {
    return heap().bytes;
}
size_t hostLinearSize(void) {
    return gLinearBytes;
}

namespace {

// As in libctru, a block that may go in both banks goes in the bank with more free memory.
void* video(size_t size, size_t alignment, unsigned banks) {
    Heap& h = heap();
    const std::lock_guard hold(h.lock);
    const unsigned first =
        banks == VRAM_ALLOC_ANY ? h.bank[0].left() < h.bank[1].left() : banks == VRAM_ALLOC_B;
    void* p = h.bank[first].take(size, std::max<size_t>(alignment, 16));
    return !p && banks == VRAM_ALLOC_ANY ? h.bank[!first].take(size, std::max<size_t>(alignment, 16))
                                         : p;
}

} // namespace

void* vramMemAlign(size_t size, size_t alignment) {
    return video(size, alignment, VRAM_ALLOC_ANY);
}
void* vramAllocAt(size_t size, vramAllocPos bank) {
    return video(size, 128, bank);
}
void* vramAlloc(size_t size) {
    return vramAllocAt(size, VRAM_ALLOC_ANY);
}
void vramFree(void* memory) {
    Heap& h = heap();
    const std::lock_guard hold(h.lock);
    if (!h.bank[0].give(memory)) {
        h.bank[1].give(memory);
    }
}
u32 vramSpaceFree(void) {
    Heap& h = heap();
    const std::lock_guard hold(h.lock);
    return u32(h.bank[0].left() + h.bank[1].left());
}
void* linearMemAlign(size_t size, size_t alignment) {
    Heap& h = heap();
    const std::lock_guard hold(h.lock);
    return h.linear.take(size, std::max<size_t>(alignment, 16));
}
void* linearAlloc(size_t size) {
    return linearMemAlign(size, 128);
}
void linearFree(void* memory) {
    Heap& h = heap();
    const std::lock_guard hold(h.lock);
    h.linear.give(memory);
}
u32 linearSpaceFree(void) {
    Heap& h = heap();
    const std::lock_guard hold(h.lock);
    return u32(h.linear.left());
}

u32 osConvertVirtToPhys(const void* p) {
    const auto offset =
        reinterpret_cast<std::uintptr_t>(p) - reinterpret_cast<std::uintptr_t>(heap().bytes);
    if (offset < kVideoBytes) {
        return kVideoPhysical + u32(offset);
    }
    return offset < kVideoBytes + gLinearBytes ? kLinearPhysical + u32(offset - kVideoBytes) : 0;
}

Result GSPGPU_FlushDataCache(const void*, u32) {
    return 0;
}

// ---- Application frame ----

namespace {

unsigned gFramesLeft = 1, gScans;
std::map<unsigned, u32> gKeys;
u32 gDown;

} // namespace

void hostFrames(unsigned count) {
    gFramesLeft = count;
}
void hostKeys(unsigned frame, u32 keys) {
    gKeys[frame] = keys;
}

void gfxInit(GSPGPU_FramebufferFormat, GSPGPU_FramebufferFormat, bool) {
}
void gfxExit(void) {
}
PrintConsole* consoleInit(gfxScreen_t, PrintConsole* console) {
    return console;
}
void gspWaitForVBlank(void) {
}
void hidScanInput(void) {
    const auto found = gKeys.find(gScans++);
    gDown = found == gKeys.end() ? 0 : found->second;
}
u32 hidKeysDown(void) {
    return gDown;
}
void hidCircleRead(circlePosition* position) {
    *position = {};
}
bool aptMainLoop(void) {
    return gFramesLeft && gFramesLeft--;
}
void aptHook(aptHookCookie* cookie, aptHookFn callback, void*) {
    cookie->callback = callback;
}
void aptUnhook(aptHookCookie* cookie) {
    cookie->callback = nullptr;
}
