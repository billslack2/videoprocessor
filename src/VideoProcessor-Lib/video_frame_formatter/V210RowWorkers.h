#pragma once

#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>

// Owned by one formatter. Run and Reset are called between frames by its
// conversion thread. Helpers finish writing before the caller publishes a frame.
class V210RowWorkers
{
public:
    ~V210RowWorkers() { Reset(); }

    void Reset()
    {
        for (uint32_t i = 0; i < started; ++i) {
            Worker& worker = workers[i];
            {
                std::lock_guard<std::mutex> lock(worker.mutex);
                worker.stop = true;
            }
            worker.changed.notify_one();
        }
        for (uint32_t i = 0; i < started; ++i)
            workers[i].thread.join();
        workers.reset();
        started = 0;
        unavailable = false;
    }

    // Use groups of two rows for vertically subsampled chroma, one otherwise.
    // Borrow the caller's closure for this frame; no per-frame task allocations.
    template<typename Process>
    void Run(uint32_t height, uint32_t rowsPerGroup, uint32_t helpers, const Process& process)
    {
        helpers = (std::min)(helpers, 8u);
        const uint32_t band = height / rowsPerGroup / (helpers + 1) * rowsPerGroup;
        if (!helpers || !band || !Start(helpers)) {
            process(0, height);
            return;
        }
        auto invoke = [](const void* context, uint32_t first, uint32_t end) {
            (*static_cast<const Process*>(context))(first, end);
        };
        uint32_t first = 0;
        for (uint32_t i = 0; i < started; ++i) {
            Worker& worker = workers[i];
            {
                std::lock_guard<std::mutex> lock(worker.mutex);
                worker.job = {invoke, &process, first, first + band};
            }
            worker.changed.notify_one();
            first += band;
        }
        process(first, height);
        for (uint32_t i = 0; i < started; ++i) {
            Worker& worker = workers[i];
            std::unique_lock<std::mutex> lock(worker.mutex);
            worker.changed.wait(lock, [&] { return !worker.job.invoke; });
        }
    }

private:
    struct Job {
        void (*invoke)(const void*, uint32_t, uint32_t) = nullptr;
        const void* context = nullptr;
        uint32_t first = 0, end = 0;
    };
    struct Worker {
        std::thread thread;
        std::mutex mutex;
        std::condition_variable changed;
        Job job;
        bool stop = false;
    };
    static void Work(Worker& worker)
    {
        std::unique_lock<std::mutex> lock(worker.mutex);
        for (;;) {
            worker.changed.wait(lock, [&] { return worker.job.invoke || worker.stop; });
            if (worker.stop) return;
            const Job job = worker.job;
            lock.unlock();
            job.invoke(job.context, job.first, job.end);
            lock.lock();
            worker.job = {};
            worker.changed.notify_one();
        }
    }
    bool Start(uint32_t count)
    {
        if (unavailable) return false;
        if (started == count) return true;
        Reset();
        try {
            workers = std::make_unique<Worker[]>(count);
            for (; started < count; ++started) {
                Worker* worker = &workers[started];
                worker->thread = std::thread([worker] { Work(*worker); });
            }
            return true;
        } catch (...) {
            Reset();
            unavailable = true;
            return false;
        }
    }
    std::unique_ptr<Worker[]> workers;
    uint32_t started = 0;
    bool unavailable = false;
};
