#pragma once
#include <windows.h>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <mutex>

// All ordinary waits use the same condition variable. Only the render thread
// can arm the optional one-shot timer while waiting for the next capture.
// The queue mutex protects the predicate and the handoff to the event.
class FrameQueueSignal final {
    HANDLE interrupt = nullptr;
    HANDLE timer = nullptr;
    std::atomic<bool> armed{false};

    std::condition_variable changed;
public:
    template<class Predicate>
    void wait(std::unique_lock<std::mutex>& lock, Predicate ready) {
        changed.wait(lock, ready);
    }
    void wait_for(std::unique_lock<std::mutex>& lock, std::chrono::nanoseconds duration) {
        changed.wait_for(lock, duration);
    }

    enum class Wake { Deadline, Interrupted, Unavailable };

    explicit FrameQueueSignal(bool precise = true) {
        if (!precise) return;
        timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                       TIMER_MODIFY_STATE | SYNCHRONIZE);
        if (timer) interrupt = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    }
    FrameQueueSignal(const FrameQueueSignal&) = delete;
    FrameQueueSignal& operator=(const FrameQueueSignal&) = delete;
    ~FrameQueueSignal() {
        // The owner has joined the capture and render paths before teardown.
        if (interrupt) CloseHandle(interrupt);
        if (timer) CloseHandle(timer);
    }
    void notify_all() noexcept {
        changed.notify_all();
        if (armed.load(std::memory_order_acquire)) SetEvent(interrupt);
    }

    template<class Predicate>
    Wake WaitForHdr(std::unique_lock<std::mutex>& lock, double ms, Predicate interrupted) {
        return WaitForDeadline(lock, ms, interrupted);
    }

    template<class Predicate>
    Wake WaitForDeadline(std::unique_lock<std::mutex>& lock, double ms, Predicate interrupted) {
        if (interrupted()) return Wake::Interrupted;
        if (!(ms >= 0.0 && ms <= 50.0)) return Wake::Unavailable;
        if (ms == 0.0) return Wake::Deadline;
        if (!interrupt || !timer) return Wake::Unavailable;

        // One relative deadline, even if conversion or an unrelated queue
        // notification wakes us early. Never create a second input-period wait.
        LARGE_INTEGER due{};
        due.QuadPart = -static_cast<LONGLONG>(std::ceil(ms * 10000.0));
        using Clock = std::chrono::steady_clock;
        const auto end = Clock::now() + std::chrono::duration<double, std::milli>(ms);
        if (!SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE))
            return Wake::Unavailable;
        HANDLE handles[] = {interrupt, timer};
        armed.store(true, std::memory_order_release);
        Wake result = Wake::Unavailable;
        for (;;) {
            const auto left = end - Clock::now();
            if (left.count() <= 0) {
                result = Wake::Deadline;
                break;
            }
            const auto bound = std::ceil(std::chrono::duration<double, std::milli>(left).count());
            lock.unlock();
            const auto status = WaitForMultipleObjects(2, handles, FALSE, static_cast<DWORD>(bound));
            lock.lock();
            // Recheck under the lock even if the timer and input raced.
            if (interrupted()) {
                result = Wake::Interrupted;
                break;
            }
            if (status == WAIT_OBJECT_0 + 1) {
                result = Wake::Deadline;
                break;
            }
            // A millisecond timeout can fire before the one-shot timer.
            // Like a spurious queue wake, recheck the original absolute
            // deadline above. Never re-arm the timer or restart the interval.
            if (status != WAIT_OBJECT_0 && status != WAIT_TIMEOUT) break;
        }
        armed.store(false, std::memory_order_release);
        if (result != Wake::Deadline) CancelWaitableTimer(timer);
        return result;
    }
};
