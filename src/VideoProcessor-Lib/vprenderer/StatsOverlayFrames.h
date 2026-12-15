#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <utility>
#include <vector>

// One producer scratch buffer, the latest complete publication and one
// render-owned bitmap. The producer never touches pixels used by an upload.
// The reader never waits for a bitmap or copies it under the shared lock.
class StatsOverlayFrames
{
public:
    struct Frame {
        std::vector<uint8_t> pixels;
        int width=0, height=0, stride=0;
        uint64_t serial=0;
    };

    bool Publish(const uint8_t* pixels, size_t bytes, int width, int height, int stride)
    {
        if (pixels && (width<=0 || height<=0 || stride<=0 || width>stride/4 ||
            static_cast<size_t>(height)>bytes/static_cast<size_t>(stride))) return false;
        std::lock_guard<std::mutex> writer(writerMutex);
        if (pixels) {
            const size_t length=static_cast<size_t>(height)*stride;
            staging.pixels.assign(pixels,pixels+length);
        } else {
            staging.pixels.clear();
        }
        staging.width=pixels ? width : 0;
        staging.height=pixels ? height : 0;
        staging.stride=pixels ? stride : 0;
        staging.serial=++serial;
        {
            std::lock_guard<std::mutex> guard(publicationMutex);
            std::swap(staging,published);
            if (!pixels) clearedThrough.store(serial,std::memory_order_release);
            visible.store(pixels!=nullptr,std::memory_order_release);
            pending.store(true,std::memory_order_release);
        }
        return true;
    }

    // A null publication clears the overlay, even if a still-unread update
    // preceded it. If a swap is in progress, try again on the next draw.
    bool TakeLatest(Frame& current)
    {
        if (!pending.load(std::memory_order_acquire)) return false;
        std::unique_lock<std::mutex> guard(publicationMutex,std::try_to_lock);
        if (!guard.owns_lock()) return false;
        std::swap(current,published);
        pending.store(false,std::memory_order_release);
        return true;
    }

    uint64_t ClearedThrough() const { return clearedThrough.load(std::memory_order_acquire); }
    bool Pending() const { return pending.load(std::memory_order_acquire); }
    bool Visible() const { return visible.load(std::memory_order_acquire); }

private:
    std::mutex writerMutex, publicationMutex;
    Frame staging, published;
    std::atomic<uint64_t> clearedThrough{0};
    uint64_t serial=0;
    std::atomic<bool> pending{false}, visible{false};
};
