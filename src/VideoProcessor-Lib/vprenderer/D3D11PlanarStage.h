#pragma once

#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <array>
#include <atomic>
#include "DxgiFlipQueue.h"
#include <PresentationRates.h>
#include <cstdint>
#include <cstring>
#include <memory>
#include <thread>

// One outstanding CPU job, no additional presentation queue. Only the renderer
// touches the immediate context. The worker writes mapped memory until Ready.
// Each reusable staging pair is mapped without waiting for previous GPU reads.
class D3D11PlanarStage {
    using Texture = Microsoft::WRL::ComPtr<ID3D11Texture2D>;
    struct Pair {
        Texture plane[2];
        D3D11_MAPPED_SUBRESOURCE mapped[2]{};
        bool preMapped=false; // renderer only, transferred to the first job
        bool warming=false;   // worker only after Start
        uint64_t uses=0;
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
    static HRESULT MapAvailable(size_t& cursor, TryPair tryPair, bool haveSpare=false) {
        for (size_t offset=0; offset<PoolSize; ++offset) {
            const size_t index=(cursor+offset)%PoolSize;
            const HRESULT hr=tryPair(index);
            if (hr==DXGI_ERROR_WAS_STILL_DRAWING) continue;
            if (SUCCEEDED(hr)) cursor=(index+1)%PoolSize;
            return hr;
        }
        // Leave the normal rotation unchanged. Only try the spare when
        // every ordinary pair is still in use by an earlier GPU copy.
        return haveSpare ? tryPair(PoolSize) : DXGI_ERROR_WAS_STILL_DRAWING;
    }
    struct CopyCost {
        unsigned pair=0;
        uint64_t use=0, cycles=0;
        double cpuMs=-1;
        bool warmed=false;
    };
    struct Warmup {
        unsigned mapped=0, warmed=0, claimed=0;
        double ms[PoolSize+1]{};
    };
    // Read only after publication. The worker never modifies the report again.
    bool WarmupResult(Warmup& result) const {
        if (!warmDone.load(std::memory_order_acquire)) return false;
        result=warm;
        return true;
    }
    bool TakeWarmup(Warmup& result) {
        if (warmReported || !WarmupResult(result)) return false;
        warmReported=true;
        return true;
    }
    struct Counters {
        CopyCost peakCost{}, staleCost{}, spareCost{};
        uint64_t spareSequence=0;
        double spareMs=0, spareWakeMs=0;
        uint64_t offered=0, copied=0, stale=0, busy=0, mapMiss=0, failures=0;
        uint64_t busyPairs=0, alternate=0, retries=0, retryOffered=0, beforeSlot=0, afterSlot=0;
        uint64_t lockMiss=0, headBefore=0, headAfter=0, missingHead=0, missingNext=0;
        uint64_t lateAttempts=0, lateOffers=0;
        uint64_t aheadOffers=0, fallbackOffers=0, spareOffers=0, residentRetries=0;
        uint64_t peakGeneration=0, peakSequence=0;
        int64_t peakOffer=0, peakWake=0, peakReady=0;
        uint64_t staleGeneration=0, staleSequence=0;
        int64_t staleOffer=0, staleWake=0, staleReady=0;
        double workerPeakMs=0, wakePeakMs=0, readyPeakMs=0, waitPeakMs=0, latePeakMs=0;
    } stats;

    struct Timing {
        int64_t offer=0, wake=0, ready=0, issue=0;
        const char* first="none";
        const char* last="none";
        const char* pass="none";
        CopyCost cost{};
    };

    // A retry belongs to one render-loop iteration. Never keep a successor
    // across a skip, a replacement of the converted buffer or a source reset.
    struct Retry {
        Source head{}, next{};
        template<class Offer>
        bool Consume(const Source& current, Offer offer) {
            const bool valid=head.Same(current) && next.owner && next.generation==current.generation &&
                next.sequence && next.sequence==current.sequence+1;
            head={};
            Source candidate=std::move(next);
            return valid && offer(candidate);
        }
    };

    D3D11PlanarStage() = default;
    D3D11PlanarStage(const D3D11PlanarStage&) = delete;
    D3D11PlanarStage& operator=(const D3D11PlanarStage&) = delete;
    ~D3D11PlanarStage() { Stop(); }

    // Upload staging is independent of queue reserve, scene corrections and
    // early HDR. Only 1:1 progressive Native 60 can borrow the planes until
    // Capture has queued its own copies into immutable history textures.
    static bool NativeHistoryEligible(bool native60, bool filmActive, bool canCopy,
                                      double inputHz, double displayHz) {
        return native60 && filmActive && canCopy &&
            PresentationConfig::MatchedCaptureRate(inputHz,displayHz);
    }
    static bool SupportsHistoryViews(ID3D11Device* device) {
        if (!device || device->GetFeatureLevel()<D3D_FEATURE_LEVEL_11_0) return false;
        for (const auto format : {DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_R16G16_UNORM}) {
            UINT flags=0;
            if (FAILED(device->CheckFormatSupport(format,&flags)) ||
                !(flags & D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW)) return false;
        }
        return true;
    }

    bool Start(ID3D11Device* device, int width, int height, int chromaHeight,
               bool sceneSpare=false, bool historyViews=false) {
        if (!device || context || width <= 0 || width % 2 || height <= 0 ||
            width > 4096 || height > 2160 ||
            (chromaHeight != height && chromaHeight != (height+1)/2)) return false;
        device->GetImmediateContext(context.GetAddressOf());
        if (!context) return false;
        rowBytes = static_cast<unsigned>(width)*2;
        rows[0] = height;
        rows[1] = chromaHeight;
        // On FL11+ libplacebo exposes blit_src for wrapped SRV+UAV resources.
        // Never bind the staging pool itself as shader or compute output.
        const bool history=historyViews && SupportsHistoryViews(device);
        D3D11_TEXTURE2D_DESC staging[2]{};
        for (int i=0; i<2; ++i) {
            auto& desc=staging[i];
            desc.Width = i ? width/2 : width;
            desc.Height = rows[i];
            desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
            desc.Format = i ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R16_UNORM;
            desc.Usage = D3D11_USAGE_DEFAULT;
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            if (history) desc.BindFlags |= D3D11_BIND_UNORDERED_ACCESS;
            if (FAILED(device->CreateTexture2D(&desc,nullptr,output[i].GetAddressOf()))) {
                Stop(); return false;
            }
            desc.Usage = D3D11_USAGE_STAGING;
            desc.BindFlags = 0;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            for (size_t index=0; index<PoolSize; ++index) {
                if (FAILED(device->CreateTexture2D(&desc,nullptr,pool[index].plane[i].GetAddressOf()))) {
                    Stop(); return false;
                }
            }
        }
        // Allocate optional upload space last so it cannot crowd out either
        // destination or any of the three normal staging pairs.
        if (sceneSpare) {
            for (int i=0; i<2; ++i) {
                if (FAILED(device->CreateTexture2D(&staging[i],nullptr,pool.back().plane[i].GetAddressOf()))) {
                    for (auto& plane : pool.back().plane) plane.Reset();
                    break;
                }
            }
        }
        wake = CreateEventW(nullptr,FALSE,FALSE,nullptr);
        if (!wake) { Stop(); return false; }
        quitting.store(false);
        try {
            if (sceneSpare) {
                completion=std::make_shared<DxgiFlipQueue::Signal>();
                completion->handle=CreateEventW(nullptr,FALSE,FALSE,nullptr);
                if (!completion->handle) completion.reset();
            }
            // New resources only. Mapping stays on the context owner. A
            // declined pre-map simply takes the usual path on first offer.
            if (sceneSpare) {
                for (size_t k=0; k<pool.size(); ++k) {
                    auto& pair=pool[k];
                    if (!pair.plane[1] || FAILED(MapPair(pair))) continue;
                    pair.preMapped=pair.warming=true;
                    warm.mapped|=1u<<k;
                }
            }
            warmEnabled=sceneSpare;
            worker = std::thread(&D3D11PlanarStage::Run,this);
        }
        catch (...) { Stop(); return false; }
        return true;
    }

    void Stop() {
        if (worker.joinable()) {
            quitting.store(true);
            SetEvent(wake);
            worker.join();
        }
        completion.reset();
        if (wake) { CloseHandle(wake); wake=nullptr; }
        if (mapped) Unmap();
        state.store(State::Idle);
        pending={}; resident={}; parked=nullptr; prepared={}; preparedJob={};
        declined={}; cursor=0; stats={}; job={}; issued={};
        for (auto& p : pool) {
            if (p.preMapped) for (auto& plane : p.plane) context->Unmap(plane.Get(),0);
            p=Pair{};
        }
        warmDone.store(false);
        warmEnabled=warmReported=false;
        warm={}; warmRow=0; warmPlane=0; warmIndex=0;
        for (auto& t : output) t.Reset();
        context.Reset();
    }

    bool Active() const { return wake != nullptr; }
    bool HasSpare() const { return pool.back().plane[1].Get()!=nullptr; }
    bool Matches(int w, int h, int ch) const {
        return Active() && w==static_cast<int>(rowBytes/2) && h==rows[0] && ch==rows[1];
    }
    ID3D11Texture2D* Plane(int index) const { return output[index].Get(); }
    bool Resident(const Source& src) const { return resident.Same(src); }

    // Readiness does not issue a copy or change the resident planes. A scene
    // decision may still be cancelled before the renderer spends its credit.
    bool Ready(const Source& src) const {
        return Resident(src) || prepared.Same(src) || (pending.Same(src) &&
            state.load(std::memory_order_acquire)==State::Ready);
    }

    // Render thread only. Issue the head first. If the worker is still
    // writing it, do not let an intervening Ready transition discard it.
    // True requests the next bounded opportunity. A hard failure, an
    // existing offer or a successful handoff always ends the attempts.
    bool Advance(const Source& head, const Source& next, bool afterSlot) {
        if (afterSlot) ++stats.retries;
        if (head.owner && !Resident(head) && Issue(head)) {
            if (afterSlot) ++stats.afterSlot;
            else ++stats.beforeSlot;
        }
        if (!head.owner) { ++stats.missingHead; return !afterSlot; }
        if (!next.owner) { ++stats.missingNext; return !afterSlot; }
        if (pending.Same(next) || Resident(next)) return false;
        if (pending.Same(head)) {
            if (afterSlot) ++stats.headAfter;
            else ++stats.headBefore;
            Decline(next,"head_pending");
            return true;
        }
        const auto result=TryOffer(next,afterSlot ? "slot" : "early");
        if (afterSlot && result==OfferResult::Submitted) ++stats.retryOffered;
        return result==OfferResult::Busy;
    }

    // Render thread, once before releasing the lock for a DXGI wait. Clear
    // an old notification first, then cover a publish racing that reset.
    // The lease outlives a stage reset while the render lock is released.
    DxgiFlipQueue::Lease WatchPending() const {
        if (!completion || !pending.owner) return {};
        ResetEvent(completion->handle);
        if (state.load(std::memory_order_acquire)==State::Ready) SetEvent(completion->handle);
        return completion;
    }

    // Only while already waiting for DXGI. The normal slot retry still runs
    // on a miss. Never replace a different worker job or cross a source gap.
    bool AdvanceWhileWaiting(const Source& head, const Source& next) {
        if (!head.owner || !next.owner || !next.sequence || next.generation!=head.generation ||
            next.sequence!=head.sequence+1 || parked) return false;
        if (Resident(head)) {
            // Issuing the head can succeed before any pair is free for the
            // successor. Retry on the existing wake, without issuing twice
            // or letting TryOffer retire a different completed job.
            if (pending.owner || state.load(std::memory_order_acquire)!=State::Idle) return false;
            ++stats.residentRetries;
        } else {
            if (!pending.Same(head) || !Issue(head)) return false;
            ++stats.beforeSlot;
        }
        if (TryOffer(next,"ahead")!=OfferResult::Submitted) return false;
        ++stats.aheadOffers;
        return true;
    }

    // At matched rates the pacing wait can occur inside the current draw,
    // leaving no slot wait to prepare a possible cut replacement. Preserve
    // the completed next source in its existing staging pair and offer the
    // following source to the same worker. No GPU copy until Issue selects
    // that exact payload. A busy pool just uses the normal next-frame path.
    bool PrepareCut(const Source& next, const Source& following) {
        if (parked || !resident.owner || !next.sequence || !following.sequence ||
            resident.generation!=next.generation || next.generation!=following.generation ||
            resident.sequence+1!=next.sequence || next.sequence+1!=following.sequence ||
            !following.owner || !pending.Same(next) ||
            state.load(std::memory_order_acquire)!=State::Ready) return false;
        parked=mapped;
        preparedJob=job;
        Unmap();
        prepared=std::move(pending);
        state.store(State::Idle,std::memory_order_release);
        if (TryOffer(following,"cut")!=OfferResult::Submitted) return false;
        ++stats.aheadOffers;
        return true;
    }

    // Diagnostic only. An unready job can finish between Issue and this
    // lookup. It still missed the current source's consumption point.
    const char* FallbackReason(const Source& src) const {
        if (pending.Same(src)) return "worker_late";
        return Declined(src);
    }

    // Called only after Issue(current) succeeds. The resident output cannot
    // be overwritten by this offer. Only the CPU staging pair is handed off.
    void FinishHandoff(const Source& current, Retry& retry) {
        if (!Resident(current)) return;
        retry.Consume(current,[&](const Source& next) {
            if (pending.Same(next) || Resident(next)) return false;
            ++stats.lateAttempts;
            const auto start=DxgiFlipQueue::Now();
            const bool accepted=TryOffer(next,"draw")==OfferResult::Submitted;
            const auto ms=DxgiFlipQueue::Ms(DxgiFlipQueue::Now()-start);
            if (ms>stats.latePeakMs) stats.latePeakMs=ms;
            if (accepted) ++stats.lateOffers;
            return accepted;
        });
    }

    // After a successful direct upload the late copy of this exact source
    // can be retired. Do not issue it over the resident planes. TryOffer only
    // reclaims completed mappings and never waits for an active writer.
    void FinishFallback(const Source& current, Retry& retry) {
        if (!pending.Same(current) || state.load(std::memory_order_acquire)!=State::Ready) return;
        retry.Consume(current,[&](const Source& next) {
            if (TryOffer(next,"fallback")!=OfferResult::Submitted) return false;
            ++stats.fallbackOffers;
            return true;
        });
    }

    Timing Describe(const Source& src) const {
        if (Resident(src)) return issued;
        Timing info{};
        // Worker-owned wake/ready fields are unreadable until Ready.
        if (pending.Same(src)) {
            info.offer=job.offer;
            info.pass=job.pass;
        }
        if (const auto* m=FindMiss(src)) { info.first=m->first; info.last=m->last; }
        return info;
    }

private:
    enum class OfferResult { Submitted, Busy, Rejected };
    OfferResult TryOffer(const Source& next, const char* pass) {
        if (!Active() || !next.owner || !next.pixels || !next.generation || !next.sequence ||
            next.bytes < size_t(rowBytes)*(rows[0]+rows[1]) || Resident(next)) return OfferResult::Rejected;
        // A hard map failure also ends the remaining wait, slot and draw
        // attempts for this exact payload. A busy GPU is retryable.
        const auto* miss=FindMiss(next);
        if (miss && miss->mapFailed) return OfferResult::Rejected;
        const auto s=state.load(std::memory_order_acquire);
        if (s==State::Writing) {
            ++stats.busy;
            Decline(next,"worker_busy");
            return OfferResult::Busy;
        }
        if (s==State::Ready) {
            if (pending.Same(next)) return OfferResult::Rejected;
            stats.staleGeneration=pending.generation;
            stats.staleSequence=pending.sequence;
            stats.staleOffer=job.offer;
            stats.staleWake=job.wake;
            stats.staleReady=job.ready;
            stats.staleCost=job.cost;
            Unmap();
            pending={};
            ++stats.stale;
            state.store(State::Idle,std::memory_order_release);
        }
        const size_t first=cursor;
        const HRESULT result=MapAvailable(cursor,[&](size_t index) {
            auto& pair=pool[index];
            if (&pair==parked) return DXGI_ERROR_WAS_STILL_DRAWING;
            if (!pair.preMapped) {
                const HRESULT hr=MapPair(pair);
                if (FAILED(hr)) {
                    if (hr==DXGI_ERROR_WAS_STILL_DRAWING) ++stats.busyPairs;
                    return hr;
                }
            }
            pair.preMapped=false;
            mapped=&pair;
            if (index==PoolSize) ++stats.spareOffers;
            else if (index!=first) ++stats.alternate;
            return S_OK;
        },HasSpare());
        if (FAILED(result)) {
            if (result==DXGI_ERROR_WAS_STILL_DRAWING) {
                ++stats.mapMiss;
                Decline(next,"pool_busy");
                return OfferResult::Busy;
            } else {
                ++stats.failures;
                Decline(next,"map_error",true);
            }
            return OfferResult::Rejected;
        }
        pending=next;
        job={};
        if (miss) { job.first=miss->first; job.last=miss->last; }
        job.pass=pass;
        job.offer=DxgiFlipQueue::Now();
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
        Pair* pair=parked;
        if (pair && prepared.Same(src)) {
            issued=preparedJob;
            resident=std::move(prepared);
            parked=nullptr;
        } else {
            // A skipped or replaced head cannot lend readiness to a new owner.
            parked=nullptr;
            prepared={};
            if (state.load(std::memory_order_acquire)!=State::Ready || !pending.Same(src)) return false;
            issued=job;
            pair=mapped;
            Unmap();
            resident=std::move(pending);
            state.store(State::Idle,std::memory_order_release);
        }
        issued.issue=DxgiFlipQueue::Now();
        const double wait=DxgiFlipQueue::Ms(issued.issue-issued.ready);
        if (wait>stats.waitPeakMs) stats.waitPeakMs=wait;
        for (int i=0; i<2; ++i) context->CopyResource(output[i].Get(),pair->plane[i].Get());
        ++stats.copied;
        return true;
    }

private:
    void Unmap() {
        for (auto& plane : mapped->plane) context->Unmap(plane.Get(),0);
        if (job.ready) {
            const double wakeMs=DxgiFlipQueue::Ms(job.wake-job.offer);
            const double copyMs=DxgiFlipQueue::Ms(job.ready-job.wake);
            const double totalMs=DxgiFlipQueue::Ms(job.ready-job.offer);
            if (job.cost.pair==PoolSize && (!stats.spareSequence || copyMs>stats.spareMs)) {
                stats.spareCost=job.cost;
                stats.spareSequence=pending.sequence;
                stats.spareMs=copyMs;
                stats.spareWakeMs=wakeMs;
            }
            if (wakeMs>stats.wakePeakMs) stats.wakePeakMs=wakeMs;
            if (copyMs>stats.workerPeakMs) stats.workerPeakMs=copyMs;
            if (totalMs>stats.readyPeakMs) {
                stats.readyPeakMs=totalMs;
                stats.peakGeneration=pending.generation;
                stats.peakSequence=pending.sequence;
                stats.peakOffer=job.offer;
                stats.peakWake=job.wake;
                stats.peakReady=job.ready;
                stats.peakCost=job.cost;
            }
        }
        mapped=nullptr;
    }

    HRESULT MapPair(Pair& pair) {
        for (int i=0; i<2; ++i) {
            const HRESULT hr=context->Map(pair.plane[i].Get(),0,D3D11_MAP_WRITE,
                D3D11_MAP_FLAG_DO_NOT_WAIT,&pair.mapped[i]);
            if (FAILED(hr) || !pair.mapped[i].pData || pair.mapped[i].RowPitch<rowBytes) {
                if (SUCCEEDED(hr)) context->Unmap(pair.plane[i].Get(),0);
                if (i) context->Unmap(pair.plane[0].Get(),0);
                return FAILED(hr) ? hr : E_FAIL;
            }
        }
        return S_OK;
    }

    Warmup warm{};
    std::atomic<bool> warmDone{false};
    bool warmEnabled=false, warmReported=false;
    size_t warmIndex=0;
    int warmPlane=0, warmRow=0;

    // Same writer as real copies. Touch the rarely used spare first. Yield
    // between small chunks and permanently retire a pair on its first job,
    // even when that job interrupts a partial warmup. Never map or issue here.
    void WarmIdle() {
        while (warmIndex<pool.size()) {
            const auto k=(warmIndex+PoolSize)%pool.size();
            auto& pair=pool[k];
            if (pair.warming) {
                const auto begin=DxgiFlipQueue::Now();
                const auto& dest=pair.mapped[warmPlane];
                const int chunk=static_cast<int>(65536/rowBytes);
                const int end=(std::min)(rows[warmPlane],warmRow+chunk);
                for (; warmRow<end; ++warmRow)
                    std::memset(static_cast<uint8_t*>(dest.pData)+size_t(warmRow)*dest.RowPitch,0,rowBytes);
                if (end==rows[warmPlane]) {
                    warmRow=0;
                    if (++warmPlane==2) {
                        std::atomic_thread_fence(std::memory_order_seq_cst);
                        pair.warming=false;
                        warm.warmed|=1u<<k;
                    }
                }
                warm.ms[k]+=DxgiFlipQueue::Ms(DxgiFlipQueue::Now()-begin);
            }
            if (!pair.warming) { ++warmIndex; warmPlane=warmRow=0; }
            if (quitting.load() || state.load(std::memory_order_acquire)==State::Writing) return;
        }
        warmDone.store(true,std::memory_order_release);
    }

    static uint64_t ThreadCpu() {
        FILETIME creation,exit,kernel,user;
        if (!GetThreadTimes(GetCurrentThread(),&creation,&exit,&kernel,&user)) return UINT64_MAX;
        const auto ticks=[](FILETIME t) { return (uint64_t(t.dwHighDateTime)<<32)|t.dwLowDateTime; };
        return ticks(kernel)+ticks(user);
    }

    void Run() {
        for (;;) {
            if (warmEnabled && !warmDone.load() && !quitting.load() &&
                state.load(std::memory_order_acquire)!=State::Writing) WarmIdle();
            if (WaitForSingleObject(wake,INFINITE)!=WAIT_OBJECT_0) return;
            if (quitting.load()) return;
            if (state.load(std::memory_order_acquire)!=State::Writing) continue;
            job.wake=DxgiFlipQueue::Now();
            auto& cost=job.cost;
            cost.pair=static_cast<unsigned>(mapped-pool.data());
            cost.use=++mapped->uses;
            cost.warmed=(warm.warmed & (1u<<cost.pair))!=0;
            if (mapped->warming) {
                mapped->warming=false;
                warm.claimed|=1u<<cost.pair;
            }
            ULONG64 cycles=0, endCycles=0;
            const auto cpu=ThreadCpu();
            const bool measured=QueryThreadCycleTime(GetCurrentThread(),&cycles)!=FALSE;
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
            if (measured && QueryThreadCycleTime(GetCurrentThread(),&endCycles))
                cost.cycles=endCycles-cycles;
            const auto endCpu=ThreadCpu();
            if (endCpu!=UINT64_MAX && endCpu>=cpu) cost.cpuMs=(endCpu-cpu)/10000.0;
            job.ready=DxgiFlipQueue::Now();
            state.store(State::Ready,std::memory_order_release);
            if (completion) SetEvent(completion->handle);
        }
    }

    // Track refusals without retaining the current or successor payload.
    struct Miss {
        uint64_t generation=0, sequence=0;
        std::weak_ptr<const void> owner;
        const char* first=nullptr;
        const char* last=nullptr;
        const uint8_t* pixels=nullptr;
        size_t bytes=0;
        bool mapFailed=false;
    };
    std::array<Miss,2> declined{};
    void Decline(const Source& src, const char* reason, bool mapFailed=false) {
        auto& miss=declined[src.sequence%declined.size()];
        if (!FindMiss(src)) miss={src.generation,src.sequence,src.owner,reason,reason,src.pixels,src.bytes};
        if (!miss.mapFailed) {
            miss.last=reason;
            miss.mapFailed=mapFailed;
        }
    }
    const Miss* FindMiss(const Source& src) const {
        const auto& miss=declined[src.sequence%declined.size()];
        return miss.last && miss.generation==src.generation && miss.sequence==src.sequence &&
            miss.pixels==src.pixels && miss.bytes==src.bytes && miss.owner.lock()==src.owner ? &miss : nullptr;
    }
    const char* Declined(const Source& src) const {
        const auto* m=FindMiss(src);
        return m ? m->last : "unoffered";
    }
    std::array<Pair,PoolSize+1> pool{};
    size_t cursor=0;
    Texture output[2];
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    unsigned rowBytes=0;
    int rows[2]{};
    Pair* mapped=nullptr;
    Pair* parked=nullptr;
    Source prepared{};
    Timing preparedJob{};
    Source pending{}, resident{};
    std::thread worker;
    HANDLE wake=nullptr;
    DxgiFlipQueue::Lease completion;
    std::atomic<State> state{State::Idle};
    std::atomic<bool> quitting{false};
    Timing job{}, issued{};
};
