#pragma once

#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <memory>
#include <thread>

// One outstanding CPU job, no additional presentation queue. Only the renderer
// touches the immediate context. The worker writes mapped memory until Ready.
// Each reusable staging pair is mapped without waiting for previous GPU reads.
class D3D11PlanarStage {
    using Texture = Microsoft::WRL::ComPtr<ID3D11Texture2D>;
    using Clock = std::chrono::steady_clock;
    struct Pair {
        Texture plane[2];
        D3D11_MAPPED_SUBRESOURCE mapped[2]{};
    };
    enum class State { Idle, Writing, Ready };
public:
    struct Source {
        uint64_t generation = 0, sequence = 0;
        std::shared_ptr<const void> owner;
        const uint8_t* pixels = nullptr;
        size_t bytes = 0;

        bool Same(const Source& other) const {
            return owner && owner == other.owner && generation == other.generation &&
                sequence == other.sequence && pixels == other.pixels && bytes == other.bytes;
        }
    };
    // Try each pair at most once. A busy GPU resource is transient, but
    // another mapping failure must not be hidden by rotating the pool.
    static constexpr size_t PoolSize=3;
    template<typename TryPair>
    static HRESULT MapAvailable(size_t& cursor, TryPair tryPair) {
        for (size_t offset=0; offset<PoolSize; ++offset) {
            const size_t index=(cursor+offset)%PoolSize;
            const HRESULT hr=tryPair(index);
            if (hr==DXGI_ERROR_WAS_STILL_DRAWING) continue;
            if (SUCCEEDED(hr)) cursor=(index+1)%PoolSize;
            return hr;
        }
        return DXGI_ERROR_WAS_STILL_DRAWING;
    }
    struct Counters {
        uint64_t offered=0, copied=0, stale=0, busy=0, mapMiss=0, failures=0;
        uint64_t busyPairs=0, alternate=0, retries=0, retryOffered=0, beforeSlot=0, afterSlot=0;
        double workerPeakMs=0;
    } stats;

    D3D11PlanarStage() = default;
    D3D11PlanarStage(const D3D11PlanarStage&) = delete;
    D3D11PlanarStage& operator=(const D3D11PlanarStage&) = delete;
    ~D3D11PlanarStage() { Stop(); }

    bool Start(ID3D11Device* device, int width, int height, int chromaHeight) {
        if (!device || context || width <= 0 || width % 2 || height <= 0 ||
            width > 4096 || height > 2160 ||
            (chromaHeight != height && chromaHeight != (height+1)/2)) return false;
        device->GetImmediateContext(context.GetAddressOf());
        if (!context) return false;
        rowBytes = static_cast<unsigned>(width)*2;
        rows[0] = height;
        rows[1] = chromaHeight;
        for (int i=0; i<2; ++i) {
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width = i ? width/2 : width;
            desc.Height = rows[i];
            desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
            desc.Format = i ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R16_UNORM;
            desc.Usage = D3D11_USAGE_DEFAULT;
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(device->CreateTexture2D(&desc,nullptr,output[i].GetAddressOf()))) {
                Stop(); return false;
            }
            desc.Usage = D3D11_USAGE_STAGING;
            desc.BindFlags = 0;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            for (auto& pair : pool) {
                if (FAILED(device->CreateTexture2D(&desc,nullptr,pair.plane[i].GetAddressOf()))) {
                    Stop(); return false;
                }
            }
        }
        wake = CreateEventW(nullptr,FALSE,FALSE,nullptr);
        if (!wake) { Stop(); return false; }
        quitting.store(false);
        try { worker = std::thread(&D3D11PlanarStage::Run,this); }
        catch (...) { Stop(); return false; }
        return true;
    }

    void Stop() {
        if (worker.joinable()) {
            quitting.store(true);
            SetEvent(wake);
            worker.join();
        }
        if (wake) { CloseHandle(wake); wake=nullptr; }
        if (mapped) Unmap();
        state.store(State::Idle);
        pending={}; resident={};
        declined={}; cursor=0; stats={};
        for (auto& p : pool) for (auto& t : p.plane) t.Reset();
        for (auto& t : output) t.Reset();
        context.Reset();
    }

    bool Active() const { return wake != nullptr; }
    bool Matches(int w, int h, int ch) const {
        return Active() && w==static_cast<int>(rowBytes/2) && h==rows[0] && ch==rows[1];
    }
    ID3D11Texture2D* Plane(int index) const { return output[index].Get(); }
    bool Resident(const Source& src) const { return resident.Same(src); }

    // Render thread only. Issue the head first. If the worker is still
    // writing it, do not let an intervening Ready transition discard it.
    // Return true for one fresh snapshot after the existing DXGI wait.
    bool Advance(const Source& head, const Source& next, bool afterSlot) {
        if (afterSlot) ++stats.retries;
        if (head.owner && !Resident(head) && Issue(head)) {
            if (afterSlot) ++stats.afterSlot;
            else ++stats.beforeSlot;
        }
        if (!next.owner) return !afterSlot;
        if (pending.Same(next) || Resident(next)) return false;
        if (pending.Same(head)) {
            Decline(next,"worker_busy");
            return !afterSlot;
        }
        const auto result=TryOffer(next);
        if (afterSlot && result==OfferResult::Submitted) ++stats.retryOffered;
        return !afterSlot && result==OfferResult::Busy;
    }

    // Diagnostic only. An unready job can finish between Issue and this
    // lookup. It still missed the current source's consumption point.
    const char* FallbackReason(const Source& src) const {
        if (pending.Same(src)) return "worker_late";
        return Declined(src);
    }

    // Only offer a successor after checking the current head. If presentation
    // has moved past an optional job, its completed bytes can be discarded.
    bool Offer(const Source& next) { return TryOffer(next)==OfferResult::Submitted; }

private:
    enum class OfferResult { Submitted, Busy, Rejected };
    OfferResult TryOffer(const Source& next) {
        if (!Active() || !next.owner || !next.pixels || !next.generation || !next.sequence ||
            next.bytes < size_t(rowBytes)*(rows[0]+rows[1]) || Resident(next)) return OfferResult::Rejected;
        const auto s=state.load(std::memory_order_acquire);
        if (s==State::Writing) {
            ++stats.busy;
            Decline(next,"worker_busy");
            return OfferResult::Busy;
        }
        if (s==State::Ready) {
            if (pending.Same(next)) return OfferResult::Rejected;
            Unmap();
            pending={};
            ++stats.stale;
            state.store(State::Idle,std::memory_order_release);
        }
        const size_t first=cursor;
        const HRESULT result=MapAvailable(cursor,[&](size_t index) {
            auto& pair=pool[index];
            for (int i=0; i<2; ++i) {
                const HRESULT hr=context->Map(pair.plane[i].Get(),0,D3D11_MAP_WRITE,
                    D3D11_MAP_FLAG_DO_NOT_WAIT,&pair.mapped[i]);
                if (FAILED(hr) || !pair.mapped[i].pData || pair.mapped[i].RowPitch<rowBytes) {
                    if (SUCCEEDED(hr)) context->Unmap(pair.plane[i].Get(),0);
                    if (i) context->Unmap(pair.plane[0].Get(),0);
                    if (hr==DXGI_ERROR_WAS_STILL_DRAWING) ++stats.busyPairs;
                    return FAILED(hr) ? hr : E_FAIL;
                }
            }
            mapped=&pair;
            if (index!=first) ++stats.alternate;
            return S_OK;
        });
        if (FAILED(result)) {
            if (result==DXGI_ERROR_WAS_STILL_DRAWING) {
                ++stats.mapMiss;
                Decline(next,"pool_busy");
                return OfferResult::Busy;
            } else {
                ++stats.failures;
                Decline(next,"map_error");
            }
            return OfferResult::Rejected;
        }
        pending=next;
        state.store(State::Writing,std::memory_order_release);
        ++stats.offered;
        SetEvent(wake);
        return OfferResult::Submitted;
    }

public:
    // The immediate context orders copies after prior draws and before this
    // source's draw. No query, Flush or GPU fence is needed for consumption.
    bool Issue(const Source& src) {
        if (Resident(src)) return true;
        if (state.load(std::memory_order_acquire)!=State::Ready || !pending.Same(src)) return false;
        Pair* pair=mapped;
        Unmap();
        for (int i=0; i<2; ++i) context->CopyResource(output[i].Get(),pair->plane[i].Get());
        resident=std::move(pending);
        ++stats.copied;
        state.store(State::Idle,std::memory_order_release);
        return true;
    }

private:
    void Unmap() {
        for (auto& plane : mapped->plane) context->Unmap(plane.Get(),0);
        if (workerMs>stats.workerPeakMs) stats.workerPeakMs=workerMs;
        mapped=nullptr;
    }

    void Run() {
        while (WaitForSingleObject(wake,INFINITE)==WAIT_OBJECT_0) {
            if (quitting.load()) return;
            if (state.load(std::memory_order_acquire)!=State::Writing) continue;
            const auto start=Clock::now();
            const uint8_t* src=pending.pixels;
            for (int i=0; i<2; ++i) {
                const auto& dest=mapped->mapped[i];
                auto* out=static_cast<uint8_t*>(dest.pData);
                if (dest.RowPitch==rowBytes) {
                    const size_t bytes=size_t(rows[i])*rowBytes;
                    std::memcpy(out,src,bytes);
                    src+=bytes;
                } else {
                    for (int y=0; y<rows[i]; ++y) {
                        std::memcpy(out,src,rowBytes);
                        out+=dest.RowPitch;
                        src+=rowBytes;
                    }
                }
            }
            // Publish writes to mapping memory before another thread unmaps it.
            std::atomic_thread_fence(std::memory_order_seq_cst);
            workerMs=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
            state.store(State::Ready,std::memory_order_release);
        }
    }

    // Keep only diagnostic identity for the current and successor offers.
    // Never retain a converted buffer to explain a missed upload.
    struct Miss {
        uint64_t generation=0, sequence=0;
        std::weak_ptr<const void> owner;
        const char* reason=nullptr;
    };
    std::array<Miss,2> declined{};
    void Decline(const Source& src, const char* reason) {
        declined[src.sequence%declined.size()]={src.generation,src.sequence,src.owner,reason};
    }
    const char* Declined(const Source& src) const {
        const auto& miss=declined[src.sequence%declined.size()];
        return miss.reason && miss.generation==src.generation && miss.sequence==src.sequence &&
            miss.owner.lock()==src.owner ? miss.reason : "unoffered";
    }
    std::array<Pair,PoolSize> pool{};
    size_t cursor=0;
    Texture output[2];
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    unsigned rowBytes=0;
    int rows[2]{};
    Pair* mapped=nullptr;
    Source pending{}, resident{};
    std::thread worker;
    HANDLE wake=nullptr;
    std::atomic<State> state{State::Idle};
    std::atomic<bool> quitting{false};
    double workerMs=0;
};
