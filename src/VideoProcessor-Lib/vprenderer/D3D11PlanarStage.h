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
    struct Counters {
        uint64_t offered=0, copied=0, stale=0, busy=0, mapMiss=0, failures=0;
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

    // Only offer a successor after checking the current head. If presentation
    // has moved past an optional job, its completed bytes can be discarded.
    bool Offer(const Source& next) {
        if (!Active() || !next.owner || !next.pixels || !next.generation || !next.sequence ||
            next.bytes < size_t(rowBytes)*(rows[0]+rows[1]) || Resident(next)) return false;
        const auto s=state.load(std::memory_order_acquire);
        if (s==State::Writing) { ++stats.busy; return false; }
        if (s==State::Ready) {
            if (pending.Same(next)) return false;
            Unmap();
            pending={};
            ++stats.stale;
            state.store(State::Idle,std::memory_order_release);
        }
        auto& pair=pool[cursor++ % pool.size()];
        for (int i=0; i<2; ++i) {
            const HRESULT hr=context->Map(pair.plane[i].Get(),0,D3D11_MAP_WRITE,
                D3D11_MAP_FLAG_DO_NOT_WAIT,&pair.mapped[i]);
            if (FAILED(hr) || !pair.mapped[i].pData || pair.mapped[i].RowPitch<rowBytes) {
                if (SUCCEEDED(hr)) context->Unmap(pair.plane[i].Get(),0);
                if (i) context->Unmap(pair.plane[0].Get(),0);
                if (hr==DXGI_ERROR_WAS_STILL_DRAWING) ++stats.mapMiss;
                else ++stats.failures;
                return false;
            }
        }
        pending=next;
        mapped=&pair;
        state.store(State::Writing,std::memory_order_release);
        ++stats.offered;
        SetEvent(wake);
        return true;
    }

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

    std::array<Pair,3> pool{};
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
