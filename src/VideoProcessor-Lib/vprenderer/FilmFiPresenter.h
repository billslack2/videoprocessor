#pragma once
#include "FilmFiApi.h"
#include <libplacebo/d3d11.h>
#include <d3d11_4.h>
#include <wrl/client.h>
#include <thread>
#include <memory>
#include <atomic>
#include <cmath>
#include <string>
#include <chrono>

namespace VpFilmFi {
enum class Lookup { Hit, Missing, Pending, Policy, Phase, Strength };
struct WorkerWindow {
    unsigned jobs=0,fenceUs=0,processUs=0,totalUs=0;
    unsigned width=0,retries=0,fast=0,subframePairs=0,panCorrections=0;
    float maxCorrection=0;
};
// One job outstanding, zero pending. The render thread never waits for a
// fence, CUDA or model construction. The two mailboxes alternate so a new
// analysis can run during presentation of the previous pair.
class Presenter {
    using Clock=std::chrono::steady_clock;
    template<class T> using Ptr=Microsoft::WRL::ComPtr<T>;
    enum class State { Starting, Ready, Busy, Failed, Stopped };
    struct Session {
        Ptr<ID3D11Device> device;
        Ptr<ID3D11DeviceContext4> context;
        Ptr<ID3D11Fence> fence;
        HANDLE wake=CreateEventW(nullptr,FALSE,FALSE,nullptr);
        HANDLE done=CreateEventW(nullptr,FALSE,FALSE,nullptr);
        unsigned w=0,h=0;
        bool nativeExposure=false;
        uint64_t ticket=0;
        Surfaces images[Slots]{};
        Job jobs[Slots]{};
        std::atomic<Lookup> results[Slots]{Lookup::Missing,Lookup::Missing};
        WorkerWindow latest{};
        unsigned current=0;
        std::atomic<State> state{State::Starting};
        std::atomic<bool> stop{false};
        std::atomic<unsigned> worstUs{0};
        char error[512]{};
        std::thread thread;
        ~Session() {
            retire();
            if(thread.joinable())thread.join(); // device teardown only
            if(wake)CloseHandle(wake);
            if(done)CloseHandle(done);
        }
        void retire() {if(!stop.exchange(true)&&wake)SetEvent(wake);}
        void run() {
            const Api* api=nullptr;
            void* provider=nullptr;
            try {
                std::wstring path(32768,L'\0');
                auto len=GetModuleFileNameW(nullptr,&path[0],DWORD(path.size()));
                if(!len || len>=path.size())throw "player directory unavailable";
                path.resize(len);path.resize(path.find_last_of(L"\\/")+1);
                path+=L"filmfi";
                // Keep the optional runtime loaded for the life of the process.
                // Its extension modules can be reused by subsequent sessions.
                static const auto module=[&]() -> HMODULE {
                    auto mod=LoadLibraryExW((path+L"\\VpFilmFi.dll").c_str(),nullptr,
                        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_SYSTEM32);
                    return mod;
                }();
                auto load=module?reinterpret_cast<LoadApi>(GetProcAddress(module,"VpFilmFiV3")):nullptr;
                nativeExposure=load!=nullptr;
                if(!load && module)load=reinterpret_cast<LoadApi>(GetProcAddress(module,"VpFilmFiV2"));
                if(!load || !(api=load()))throw "provider or dependency unavailable";
                provider=api->create(device.Get(),w,h,path.c_str(),images,error,sizeof(error));
                if(!provider)throw "provider initialization failed";
                state=State::Ready;
                for(;;) {
                    if(WaitForSingleObject(wake,INFINITE)!=WAIT_OBJECT_0)throw "worker event failed";
                    if(stop.load())break;
                    const auto start=Clock::now();
                    if(FAILED(fence->SetEventOnCompletion(ticket,done))||
                       WaitForSingleObject(done,250)!=WAIT_OBJECT_0 ||
                       fence->GetCompletedValue()==UINT64_MAX)throw "D3D11 fence failed";
                    if(stop.load())break;
                    const auto processing=Clock::now();
                    Report report{};
                    const auto result=api->process(provider,&jobs[current],&report,error,sizeof(error));
                    if(result==Result::Error)throw "GPU inference failed";
                    const auto end=Clock::now();
                    const auto us=[](Clock::duration elapsed) {
                        return static_cast<unsigned>(std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count());
                    };
                    latest={1,us(processing-start),us(end-processing),us(end-start)};
                    latest.width=report.analysisWidth;
                    latest.retries=report.retry;
                    latest.fast=jobs[current].effect==Effect::Adaptive && report.analysisWidth<=512;
                    latest.subframePairs=result==Result::Generated && jobs[current].effect==Effect::Subframe;
                    latest.maxCorrection=report.correctionPixels;
                    latest.panCorrections=report.correctionPixels>.01f;
                    if(latest.totalUs>worstUs.load())worstUs=latest.totalUs;
                    results[current]=result==Result::Generated?Lookup::Hit:Lookup::Policy;
                    state=State::Ready;
                }
            } catch(const char* why) {
                if(!error[0])snprintf(error,sizeof(error),"%s",why);
                state=State::Failed;
            } catch(...) {
                snprintf(error,sizeof(error),"worker initialization failed");
                state=State::Failed;
            }
            if(provider)api->destroy(provider);
            if(stop.load())state=State::Stopped;
        }
    };
    std::unique_ptr<Session> worker;
    WorkerWindow window{};
    // Ready publishes one complete sample. Only this render thread can
    // start the next job, so drain it before reuse or on a reporting tick.
    void collect() {
        if(!worker)return;
        const auto state=worker->state.load();
        if(state!=State::Ready && state!=State::Stopped)return;
        auto& sample=worker->latest;
        if(!sample.jobs)return;
        ++window.jobs;
        window.width=sample.width;
        window.retries+=sample.retries;
        window.fast+=sample.fast;
        window.subframePairs+=sample.subframePairs;
        window.panCorrections+=sample.panCorrections;
        window.maxCorrection=(std::max)(window.maxCorrection,sample.maxCorrection);
        if(sample.fenceUs>window.fenceUs)window.fenceUs=sample.fenceUs;
        if(sample.processUs>window.processUs)window.processUs=sample.processUs;
        if(sample.totalUs>window.totalUs)window.totalUs=sample.totalUs;
        sample.jobs=0;
    }
    pl_gpu gpu=nullptr;
    struct Views {pl_tex input[2]{},output[MaxOutputs]{};} views[Slots];
    bool wrapped=false,failed=false;
    const char* message="idle";
    void release() {
        if(gpu)for(auto& v:views) {
            for(auto& t:v.input)pl_tex_destroy(gpu,&t);
            for(auto& t:v.output)pl_tex_destroy(gpu,&t);
        }
        gpu=nullptr;wrapped=false;
    }
    bool wrap() {
        auto bind=[&](pl_tex& tex,ID3D11Texture2D* image,bool input) {
            pl_d3d11_wrap_params p{};p.tex=image;
            tex=pl_d3d11_wrap(gpu,&p);
            return tex && (input?tex->params.blit_dst:tex->params.sampleable);
        };
        for(unsigned i=0;i<Slots;++i) {
            auto& src=worker->images[i];auto& dst=views[i];
            for(unsigned j=0;j<2;++j)if(!bind(dst.input[j],src.input[j],true))return false;
            for(unsigned j=0;j<MaxOutputs;++j)if(!bind(dst.output[j],src.output[j],false))return false;
        }
        return true;
    }
    bool fail(const char* why) {
        failed=true;message=why;release();
        if(worker)worker->retire();
        return false;
    }
public:
    ~Presenter(){Shutdown();}
    void Shutdown() {
        release();worker.reset();failed=false;message="idle";
    }
    void Disable() {
        release();
        if(worker)worker->retire();
        failed=false;message="disabled";
    }
    const char* Status() const {return message;}
    unsigned WorstUs() const {return worker?worker->worstUs.load():0;}
    WorkerWindow TakeWindow() {
        collect();
        const auto result=window;
        window={};
        return result;
    }
    bool Start(pl_gpu device,int width,int height) {
        if(failed)return false;
        if(worker && worker->stop.load()) {
            // A failure may be published before CUDA has retired. Reap only
            // after the thread has actually exited, even on a rapid toggle.
            if(WaitForSingleObject(worker->thread.native_handle(),0)!=WAIT_OBJECT_0)return false;
            collect();worker.reset();
        }
        if(worker && (device!=gpu||int(worker->w)!=width||int(worker->h)!=height)) {
            Disable();return false;
        }
        if(!worker) {
            const auto d=pl_d3d11_get(device);
            if(!d||d->software||width<64||height<64||width>4096||height>2160||
               (d->device->GetCreationFlags()&D3D11_CREATE_DEVICE_SINGLETHREADED))
                return fail("requires hardware D3D11 and 64..4096 by 64..2160");
            try {
                auto s=std::make_unique<Session>();
                s->device=d->device;s->w=width;s->h=height;
                Ptr<ID3D11Device5> modern;
                Ptr<ID3D11DeviceContext> ctx;
                d->device->GetImmediateContext(&ctx);
                if(!s->wake||!s->done||FAILED(s->device.As(&modern))||FAILED(ctx.As(&s->context))||
                   FAILED(modern->CreateFence(0,D3D11_FENCE_FLAG_NONE,IID_PPV_ARGS(&s->fence))))
                    return fail("D3D11 fence unavailable");
                s->thread=std::thread(&Session::run,s.get());
                worker=std::move(s);gpu=device;message="loading";
            } catch(...){return fail("worker startup failed");}
        }
        const auto state=worker->state.load();
        if(state==State::Failed)return fail(worker->error);
        if(state==State::Starting)return false;
        if(!wrapped) {
            if(!wrap())return fail("D3D11 texture wrapping failed");
            wrapped=true;
        }
        message=state==State::Ready?"ready":"processing";
        return true;
    }
    // Only the next pair, already in VP's ordinary two-source history.
    // Predict its phases on the existing display grid. A changed schedule
    // cannot reuse a result at a different phase.
    bool Submit(pl_tex a,pl_tex b,Job job) {
        if(!wrapped||failed||!job.count||job.count>MaxOutputs||
           worker->state.load()!=State::Ready)return false;
        auto& s=*worker;
        if(NativeExposure(job.effect) && !s.nativeExposure)return false;
        for(const auto& old:s.jobs)if(old.a==job.a && old.b==job.b)return false;
        job.slot=(s.current+1)%Slots;
        auto& slot=views[job.slot];
        if(!a->params.blit_src||!b->params.blit_src||
           a->params.format!=slot.input[0]->params.format||b->params.format!=a->params.format)
            return fail("processed surface format mismatch");
        pl_tex_blit_params copy{};
        copy.src=a;copy.dst=slot.input[0];pl_tex_blit(gpu,&copy);
        copy.src=b;copy.dst=slot.input[1];pl_tex_blit(gpu,&copy);
        // Also fences any previous sampling of this output mailbox.
        if(FAILED(s.context->Signal(s.fence.Get(),++s.ticket)))return fail("D3D11 signal failed");
        s.context->Flush();
        s.current=job.slot;s.jobs[job.slot]=job;
        collect();
        s.results[job.slot]=Lookup::Pending;
        s.state=State::Busy;
        if(!SetEvent(s.wake))return fail("worker notification failed");
        return true;
    }
    pl_tex Find(uint64_t a,uint64_t b,double phase,int strength,Lookup* reason=nullptr,
                const Effect* expected=nullptr) const {
        if(reason)*reason=Lookup::Missing;
        if(!wrapped||failed||phase<=1e-6||phase>1.0)return nullptr;
        for(unsigned i=0;i<Slots;++i) {
            const auto& job=worker->jobs[i];
            if(job.a!=a||job.b!=b||(expected && job.effect!=*expected))continue;
            const auto result=job.strength==strength?worker->results[i].load():Lookup::Strength;
            if(result!=Lookup::Hit) {
                if(reason)*reason=result;
                return nullptr;
            }
            for(unsigned j=0;j<job.count;++j)
                // Sub-0.05 ms grid drift can occur between measured refresh updates.
                if(std::abs(phase-job.phase[j])<1e-3) {
                    if(reason)*reason=Lookup::Hit;
                    return views[i].output[j];
                }
            if(reason)*reason=Lookup::Phase;
        }
        return nullptr;
    }
};
}
