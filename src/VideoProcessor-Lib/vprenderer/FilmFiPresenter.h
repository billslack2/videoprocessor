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
struct WorkerMeasurements {
    unsigned jobs=0,fenceUs=0,processUs=0,totalUs=0;
    unsigned width=0,retries=0,fast=0,subframePairs=0,panCorrections=0;
    float maxCorrection=0;
};
struct LookupCounts {
    unsigned hit=0,missing=0,pending=0,policy=0,other=0;
    void Observe(Lookup result) {
        switch(result) {
            case Lookup::Hit: ++hit;break;
            case Lookup::Missing: ++missing;break;
            case Lookup::Pending: ++pending;break;
            case Lookup::Policy: ++policy;break;
            default: ++other;break;
        }
    }
};
struct WorkerWindow : WorkerMeasurements {
    // Render-thread event counts. A single ticket can be submitted, first
    // requested and collected in three different reporting intervals.
    unsigned submitted=0,busy=0,duplicates=0,rejected=0;
    unsigned providerLevel=0,earlySubmitted=0,earlyConflicts=0;
    unsigned completedGenerated=0,completedPolicy=0,onTime=0,late=0;
    uint64_t lastSubmittedTicket=0,lastCompletedTicket=0;
    unsigned nativeLookups=0,nativeBoth=0,nativeMissed=0,nativeBlendFailed=0;
    LookupCounts nativeLeft{},nativeRight{};

    void ObserveNative(Lookup left,Lookup right,bool blended) {
        ++nativeLookups;
        nativeLeft.Observe(left);
        nativeRight.Observe(right);
        if(left==Lookup::Hit && right==Lookup::Hit) {
            ++nativeBoth;
            if(!blended)++nativeBlendFailed;
        } else if(left==Lookup::Missing || left==Lookup::Pending ||
                  right==Lookup::Missing || right==Lookup::Pending)++nativeMissed;
    }
};
struct NativeOutput {
    unsigned index=0;
    bool early=false;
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
        unsigned providerLevel=0;
        unsigned outputIndex[Slots]{};
        uint64_t ticket=0;
        Surfaces images[Slots]{};
        Job jobs[Slots]{};
        Processing policies[Slots]{};
        std::atomic<Lookup> results[Slots]{Lookup::Missing,Lookup::Missing};
        WorkerMeasurements latest{};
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
                if(!module)throw "provider or dependency unavailable";
                const auto load5=reinterpret_cast<LoadApiV5>(GetProcAddress(module,"VpFilmFiV5"));
                const ApiV5* advanced=load5?load5():nullptr;
                if(advanced && (!advanced->processAdvanced || !advanced->v4.processAt ||
                   !advanced->v4.base.create || !advanced->v4.base.process || !advanced->v4.base.destroy))
                    advanced=nullptr;
                const auto load4=reinterpret_cast<LoadApiV4>(GetProcAddress(module,"VpFilmFiV4"));
                const ApiV4* extended=advanced?&advanced->v4:load4?load4():nullptr;
                if(extended && extended->processAt && extended->base.create &&
                   extended->base.process && extended->base.destroy) {
                    api=&extended->base;
                    providerLevel=advanced?5:4;
                } else {
                    auto load=reinterpret_cast<LoadApi>(GetProcAddress(module,"VpFilmFiV3"));
                    providerLevel=load?3:2;
                    if(!load)load=reinterpret_cast<LoadApi>(GetProcAddress(module,"VpFilmFiV2"));
                    if(!load || !(api=load()))throw "provider or dependency unavailable";
                }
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
                    const auto index=outputIndex[current];
                    const auto result=advanced?
                        advanced->processAdvanced(provider,&jobs[current],index,&policies[current],&report,error,sizeof(error)):
                        index?
                        extended->processAt(provider,&jobs[current],index,&report,error,sizeof(error)):
                        api->process(provider,&jobs[current],&report,error,sizeof(error));
                    if(result==Result::Error)throw "GPU inference failed";
                    const auto end=Clock::now();
                    const auto us=[](Clock::duration elapsed) {
                        return static_cast<unsigned>(std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count());
                    };
                    latest={1,us(processing-start),us(end-processing),us(end-start)};
                    latest.width=report.analysisWidth;
                    latest.retries=report.retry;
                    latest.fast=(jobs[current].effect==Effect::Adaptive || !policies[current].analysisWidth)
                                && report.analysisWidth<=512;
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
    // Diagnostic IDs survive a worker restart. Keep them independent of the
    // session's D3D fence values. Only one ticket can be outstanding.
    uint64_t ticketSerial=0;
    bool demanded[Slots]{};
    // Ready publishes one complete sample. Only this render thread can
    // start the next job, so drain it before reuse or on a reporting tick.
    void collect() {
        if(!worker)return;
        const auto state=worker->state.load();
        if(state!=State::Ready && state!=State::Stopped)return;
        auto& sample=worker->latest;
        if(!sample.jobs)return;
        ++window.jobs;
        window.lastCompletedTicket=ticketSerial;
        if(worker->results[worker->current].load()==Lookup::Hit)++window.completedGenerated;
        else ++window.completedPolicy;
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
        // Distinct libplacebo views can wrap the same D3D texture. Check
        // V4's resource identity contract once, before permitting overlap.
        if(worker->providerLevel>=4) {
            ID3D11Texture2D* seen[Slots*(2+MaxOutputs)]{};
            unsigned count=0;
            const auto unique=[&](ID3D11Texture2D* image) {
                if(!image)return false;
                for(unsigned n=0;n<count;++n)if(seen[n]==image)return false;
                seen[count++]=image;
                return true;
            };
            for(const auto& images:worker->images) {
                for(auto* image:images.input)if(!unique(image))return false;
                for(auto* image:images.output)if(!unique(image))return false;
            }
        }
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
    void ObserveNative(Lookup left,Lookup right,bool blended) {
        window.ObserveNative(left,right,blended);
    }
    WorkerWindow TakeWindow() {
        collect();
        window.providerLevel=wrapped?worker->providerLevel:0;
        const auto result=window;
        window={};
        return result;
    }
    bool Start(pl_gpu device,int width,int height,const Processing& policy={}) {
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
        if(worker->providerLevel<5 && policy!=Processing{}) {
            message="advanced processing requires a compatible V5 provider";
            return false;
        }
        message=state==State::Ready?"ready":"processing";
        return true;
    }
    bool ViewsAvailable() const { return wrapped && !failed; }
    NativeOutput NextNativeOutput(pl_tex left,pl_tex right) {
        if(!ViewsAvailable() || worker->providerLevel<4)return {};
        static_assert(MaxOutputs>=2,"Native overlap requires two outputs per slot");
        // Alternate within each input slot. Rejected submissions never
        // change the mapping. Only the render thread can advance current.
        const unsigned slot=(worker->current+1)%Slots;
        const unsigned index=worker->jobs[slot].count?1u-worker->outputIndex[slot]:0u;
        if(!left || !right || worker->state.load()!=State::Ready)return {index,false};
        const auto target=views[slot].output[index];
        if(target==left || target==right) {
            ++window.earlyConflicts;
            return {index,false};
        }
        return {index,true};
    }
    // Only the next pair, already in VP's ordinary two-source history.
    // Predict its phases on the existing display grid. A changed schedule
    // cannot reuse a result at a different phase.
    bool Submit(pl_tex a,pl_tex b,Job job,NativeOutput destination={},const Processing& policy={}) {
        const auto reject=[&](const char* failure=nullptr) {
            ++window.rejected;
            return failure?fail(failure):false;
        };
        if(!wrapped||failed||!job.count||job.count>MaxOutputs)return reject();
        auto& s=*worker;
        const auto state=s.state.load();
        if(state!=State::Ready && state!=State::Busy)return reject();
        if(!policy.valid() || (s.providerLevel<5 && policy!=Processing{})) {
            message="advanced processing requires a compatible V5 provider";
            return reject();
        }
        if(NativeExposure(job.effect) && s.providerLevel<3)return reject();
        if((destination.index || destination.early) &&
           (s.providerLevel<4 || destination.index>1 || job.count!=1 ||
            job.phase[0]!=.5 || job.strength!=100 ||
            (job.effect!=Effect::Standard && !NativeExposure(job.effect))))return reject();
        // Film interpolation requests the same pair on several display
        // ticks. Classify these as duplicates even while CUDA is busy.
        for(const auto& old:s.jobs)if(old.a==job.a && old.b==job.b &&
            old.effect==job.effect && s.policies[old.slot]==policy) {
            ++window.duplicates;
            return false;
        }
        if(state==State::Busy) {++window.busy;return false;}
        job.slot=(s.current+1)%Slots;
        auto& slot=views[job.slot];
        if(!a->params.blit_src||!b->params.blit_src||
           a->params.format!=slot.input[0]->params.format||b->params.format!=a->params.format)
            return reject("processed surface format mismatch");
        pl_tex_blit_params copy{};
        copy.src=a;copy.dst=slot.input[0];pl_tex_blit(gpu,&copy);
        copy.src=b;copy.dst=slot.input[1];pl_tex_blit(gpu,&copy);
        // Also fences all previous draws sampling the output destination.
        // An early V4 launch writes a different surface from both reads
        // the render thread is about to enqueue for this center.
        if(FAILED(s.context->Signal(s.fence.Get(),++s.ticket)))return reject("D3D11 signal failed");
        s.context->Flush();
        collect(); // Complete the previous ticket before replacing its slot identity.
        s.current=job.slot;s.jobs[job.slot]=job;
        s.policies[job.slot]=policy;
        s.outputIndex[job.slot]=destination.index;
        demanded[job.slot]=false;
        s.results[job.slot]=Lookup::Pending;
        s.state=State::Busy;
        if(!SetEvent(s.wake))return reject("worker notification failed");
        ++window.submitted;
        if(destination.early)++window.earlySubmitted;
        window.lastSubmittedTicket=++ticketSerial;
        return true;
    }
    pl_tex Find(uint64_t a,uint64_t b,double phase,int strength,Lookup* reason=nullptr,
                const Effect* expected=nullptr,const Processing& policy={}) {
        if(reason)*reason=Lookup::Missing;
        if(!wrapped||failed||phase<=1e-6||phase>1.0)return nullptr;
        for(unsigned i=0;i<Slots;++i) {
            const auto& job=worker->jobs[i];
            if(job.a!=a||job.b!=b||(expected && job.effect!=*expected)||
               worker->policies[i]!=policy)continue;
            const auto result=job.strength==strength?worker->results[i].load():Lookup::Strength;
            for(unsigned j=0;j<job.count;++j)
                // Sub-0.05 ms grid drift can occur between measured refresh updates.
                if(std::abs(phase-job.phase[j])<1e-3) {
                    // Use the same atomic sample as presentation. At the first
                    // exact lookup, a policy veto is a completed decision. A
                    // pending result missed this deadline even if later reused.
                    if(!demanded[i] && result!=Lookup::Strength && result!=Lookup::Missing) {
                        demanded[i]=true;
                        if(result==Lookup::Pending)++window.late;
                        else ++window.onTime;
                    }
                    if(reason)*reason=result;
                    return result==Lookup::Hit?views[i].output[worker->outputIndex[i]+j]:nullptr;
                }
            if(reason)*reason=result==Lookup::Hit?Lookup::Phase:result;
            if(result!=Lookup::Hit)return nullptr;
        }
        return nullptr;
    }
};
}
