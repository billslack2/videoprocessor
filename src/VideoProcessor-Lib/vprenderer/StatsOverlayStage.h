#pragma once
#include "StatsOverlayFrames.h"
#include <StatsOverlayLayout.h>
#include <libplacebo/d3d11.h>
#include <wrl/client.h>
#include <chrono>
#include <cstring>
#include <thread>

// One optional bitmap in flight, one latest publication. Only the graphics
// thread uses the immediate context. A worker writes mapped memory and never
// touches the device. Poll once per submitted video frame, without a flush.
class StatsOverlayStage
{
    using Texture=Microsoft::WRL::ComPtr<ID3D11Texture2D>;
    using Clock=std::chrono::steady_clock;
    enum class Phase { Idle, Writing, Written, Copying };
    static constexpr int Width=StatsOverlayLayout::Width;
    static constexpr int Height=4096;
public:
    struct Counters {
        uint64_t started=0, issued=0, applied=0, stale=0, busy=0, failures=0, deferred=0;
        double cpuPeak=0, issuePeak=0, servicePeak=0, latencyPeak=0;
    } stats;

    StatsOverlayStage()=default;
    StatsOverlayStage(const StatsOverlayStage&)=delete;
    StatsOverlayStage& operator=(const StatsOverlayStage&)=delete;
    ~StatsOverlayStage() { Stop(); }

    bool Start(pl_d3d11 device) noexcept
    {
        if (!device || gpu) return false;
        gpu=device->gpu;
        device->device->GetImmediateContext(context.GetAddressOf());
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width=Width;
        desc.Height=Height;
        desc.ArraySize=desc.MipLevels=desc.SampleDesc.Count=1;
        desc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.Usage=D3D11_USAGE_DEFAULT;
        desc.BindFlags=D3D11_BIND_SHADER_RESOURCE;
        for (auto& target:targets) {
            if (FAILED(device->device->CreateTexture2D(&desc,nullptr,target.texture.GetAddressOf()))) return FailedStart();
            pl_d3d11_wrap_params wrap{};
            wrap.tex=target.texture.Get();
            target.view=pl_d3d11_wrap(gpu,&wrap);
            if (!target.view || !target.view->params.sampleable) return FailedStart();
        }
        desc.Usage=D3D11_USAGE_STAGING;
        desc.BindFlags=0;
        desc.CPUAccessFlags=D3D11_CPU_ACCESS_WRITE;
        D3D11_QUERY_DESC query{D3D11_QUERY_EVENT,0};
        if (!context || FAILED(device->device->CreateTexture2D(&desc,nullptr,staging.GetAddressOf())) ||
            FAILED(device->device->CreateQuery(&query,complete.GetAddressOf()))) return FailedStart();
        wake=CreateEventW(nullptr,FALSE,FALSE,nullptr);
        if (!wake) return FailedStart();
        quitting.store(false);
        try { thread=std::thread(&StatsOverlayStage::Run,this); }
        catch (...) { return FailedStart(); }
        stats={};
        enabled=true;
        return true;
    }

    void Stop() noexcept
    {
        enabled=false;
        quitting.store(true);
        if (wake) SetEvent(wake);
        if (thread.joinable()) thread.join();
        if (wake) CloseHandle(wake);
        wake=nullptr;
        if (mapped.pData) context->Unmap(staging.Get(),0);
        mapped={};
        phase.store(Phase::Idle);
        for (auto& target:targets) {
            if (target.view) pl_tex_destroy(gpu,&target.view);
            target.texture.Reset();
        }
        staging.Reset();
        complete.Reset();
        context.Reset();
        gpu=nullptr;
        current=0;
        waiting=false;
        serial=0;
        width=height=0;
        bitmap={};
    }

    // Render uses only a completed texture. A hide (even a fast off/on)
    // invalidates both prior publications and any outstanding upload.
    pl_tex Current(const StatsOverlayFrames& frames) const noexcept
    {
        return enabled && frames.Visible() && serial>frames.ClearedThrough() ? targets[current].view : nullptr;
    }
    int ImageWidth() const noexcept { return width; }
    int ImageHeight() const noexcept { return height; }
    uint64_t Serial() const noexcept { return serial; }

    void AfterPresent(StatsOverlayFrames& frames) noexcept
    {
        if (!enabled) return;
        const auto state=phase.load(std::memory_order_acquire);
        if (state==Phase::Writing || (state==Phase::Idle && !waiting && !frames.Pending())) return;
        const auto begin=Clock::now();
        Advance(frames,state,begin);
        stats.servicePeak=(std::max)(stats.servicePeak,Elapsed(begin));
    }

private:
    static double Elapsed(Clock::time_point start) {
        return std::chrono::duration<double,std::milli>(Clock::now()-start).count();
    }
    bool FailedStart() { Stop(); return false; }
    void Disable() { enabled=false; ++stats.failures; }

    void Advance(StatsOverlayFrames& frames, Phase state, Clock::time_point begin)
    {
        if (state==Phase::Copying) {
            const auto result=context->GetData(complete.Get(),nullptr,0,D3D11_ASYNC_GETDATA_DONOTFLUSH);
            if (result==S_FALSE) { ++stats.deferred; return; }
            if (result!=S_OK) { Disable(); return; }
            if (bitmap.serial>frames.ClearedThrough()) {
                current=1-current;
                width=bitmap.width;
                height=bitmap.height;
                serial=bitmap.serial;
                ++stats.applied;
                stats.latencyPeak=(std::max)(stats.latencyPeak,Elapsed(started));
            } else ++stats.stale;
            phase.store(Phase::Idle);
            return;
        }
        if (state==Phase::Written) {
            stats.cpuPeak=(std::max)(stats.cpuPeak,cpuMs);
            context->Unmap(staging.Get(),0);
            mapped={};
            if (bitmap.serial<=frames.ClearedThrough()) {
                ++stats.stale;
                phase.store(Phase::Idle);
                return;
            }
            const D3D11_BOX region{0,0,0,copyWidth,copyHeight,1};
            context->CopySubresourceRegion(targets[1-current].texture.Get(),0,0,0,0,staging.Get(),0,&region);
            context->End(complete.Get());
            phase.store(Phase::Copying);
            ++stats.issued;
            stats.issuePeak=(std::max)(stats.issuePeak,Elapsed(begin));
            return;
        }
        if (frames.TakeLatest(bitmap)) waiting=!bitmap.pixels.empty();
        if (!waiting || bitmap.serial<=frames.ClearedThrough()) { waiting=false; return; }
        if (bitmap.width>Width || bitmap.height>Height) {
            ++stats.failures;
            serial=0;
            waiting=false;
            return;
        }
        D3D11_MAPPED_SUBRESOURCE next{};
        const auto hr=context->Map(staging.Get(),0,D3D11_MAP_WRITE,D3D11_MAP_FLAG_DO_NOT_WAIT,&next);
        if (hr==DXGI_ERROR_WAS_STILL_DRAWING) { ++stats.busy; return; }
        if (FAILED(hr)) { Disable(); return; }
        mapped=next;
        waiting=false;
        started=begin;
        phase.store(Phase::Writing,std::memory_order_release);
        if (!SetEvent(wake)) { Disable(); return; }
        ++stats.started;
    }

    void Run()
    {
        SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_BELOW_NORMAL);
        while (WaitForSingleObject(wake,INFINITE)==WAIT_OBJECT_0 && !quitting.load()) {
            if (phase.load(std::memory_order_acquire)!=Phase::Writing) continue;
            const auto begin=Clock::now();
            // Swizzle BGRA to canonical RGBA. Extend edge texels for bilinear
            // sampling of a shorter panel inside the fixed-size texture.
            copyWidth=(std::min)(Width,bitmap.width+1);
            copyHeight=(std::min)(Height,bitmap.height+1);
            for (unsigned y=0;y<copyHeight;++y) {
                const auto* in=bitmap.pixels.data()+size_t((std::min)(int(y),bitmap.height-1))*bitmap.stride;
                auto* out=static_cast<uint8_t*>(mapped.pData)+size_t(y)*mapped.RowPitch;
                for (unsigned x=0;x<copyWidth;++x,out+=4) {
                    uint32_t bgra;
                    std::memcpy(&bgra,in+4*(std::min)(int(x),bitmap.width-1),4);
                    const uint32_t rgba=(bgra&0xff00ff00u)|((bgra&0xffu)<<16)|((bgra>>16)&0xffu);
                    std::memcpy(out,&rgba,4);
                }
            }
            cpuMs=Elapsed(begin);
            phase.store(Phase::Written,std::memory_order_release);
        }
    }

    struct Target { Texture texture; pl_tex view=nullptr; } targets[2];
    Texture staging;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    Microsoft::WRL::ComPtr<ID3D11Query> complete;
    pl_gpu gpu=nullptr;
    D3D11_MAPPED_SUBRESOURCE mapped{};
    std::thread thread;
    HANDLE wake=nullptr;
    std::atomic<bool> quitting{false};
    std::atomic<Phase> phase{Phase::Idle};
    StatsOverlayFrames::Frame bitmap;
    Clock::time_point started{};
    double cpuMs=0;
    unsigned copyWidth=0,copyHeight=0;
    int current=0,width=0,height=0;
    uint64_t serial=0;
    bool enabled=false,waiting=false;
};
