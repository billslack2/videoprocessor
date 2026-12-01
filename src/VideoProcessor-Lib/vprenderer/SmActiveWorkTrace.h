#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cmath>

// Observation only: fixed storage, no GPU API, locks, allocations or I/O.
// Context age is since the first observation of the listed fields; it is not
// a guarantee that every device/profile/display transition is represented.
class SmActiveWorkTrace {
public:
    // More than two seconds at 240 Hz, so an early peak's already-resolved
    // sample normally survives until its window closes.
    static constexpr size_t ReportCapacity=4,GpuResultCapacity=16,GpuSampleCapacity=512,PendingCapacity=16;
    static constexpr uint64_t WindowMs=2000;
    static constexpr uint64_t EmissionIntervalMs=500;
    static constexpr size_t MaxReportsPerDrain=1,MaxGpuResultsPerDrain=2;
    class EmissionGate {
        uint64_t last=0;bool initialized=false;
    public:
        bool Allow(uint64_t tickMs,bool final=false) {
            if(final)return true;
            if(initialized && tickMs>=last && tickMs-last<EmissionIntervalMs)return false;
            initialized=true;last=tickMs;return true;
        }
    };
    enum class GpuStatus { NotRequested, Pending, Resolved, Evicted, Unavailable };
    struct Context {
        uint64_t generation=0,viewport=0,processingEpoch=0,outputContract=0,displayGeneration=0;
        uint64_t sourceFormat=0,analysisDomain=0,policy=0,continuity=0;
        uint64_t targetTransfer=0,targetPrimaries=0,targetRepresentation=0,targetLevels=0,targetProfile=0;
        int subtitleMode=0;
        bool mixing=false,nativeComposition=false,peakEnabled=false;
        bool operator==(const Context& b) const {
            return generation==b.generation && viewport==b.viewport && processingEpoch==b.processingEpoch &&
                outputContract==b.outputContract && displayGeneration==b.displayGeneration &&
                sourceFormat==b.sourceFormat && analysisDomain==b.analysisDomain && policy==b.policy &&
                continuity==b.continuity && targetTransfer==b.targetTransfer && targetPrimaries==b.targetPrimaries &&
                targetRepresentation==b.targetRepresentation && targetLevels==b.targetLevels && targetProfile==b.targetProfile &&
                subtitleMode==b.subtitleMode && mixing==b.mixing && nativeComposition==b.nativeComposition && peakEnabled==b.peakEnabled;
        }
    };
    struct GpuSample {
        uint64_t generation=0,source=0,submission=0,lagFrames=0;
        double totalMs=0,coreMs=0,uploadMs=0,overlayMs=0,subtitleMs=0;
    };
    struct Event {
        Context context{};
        uint64_t source=0,sourceFrame=0,floor=0,selected=0,output=0,submission=0;
        uint64_t cueId=0;
        int64_t submitQpc=0,qpcHz=0;
        int cueStatus=0; // Incoming source: 0 unknown, 1 present, 2 confirmed absent.
        bool repeat=false,gpuRequested=false,composed=false,subtitleReused=false,nlsRetry=false,fallbackActive=false;
        bool peakEnabledKnown=false,peakEnabled=false,dispatchObserved=false;
        bool previousGapKnown=false,nextGapKnown=false;
        double previousGapMs=0,nextGapMs=0,contextAgeMs=0;
        double activeMs=0,preRenderMs=0,renderLockWaitMs=0,preparationMs=0,renderMs=0,swapMs=0;
        double lookaheadMs=0,uploadMs=0,subtitleCueMs=0,subtitlePrepareMs=0;
        double drawWallMs=0,invocationWallMs=0,postRenderMs=0,hdrStatusMs=0;
        double referenceScanMs=0,continuationSeedMs=0;
        double sourceBudgetMs=0,displayBudgetMs=0,queueAgeMs=0;
        double peakCropX0=0,peakCropY0=0,peakCropX1=0,peakCropY1=0;
        unsigned drawCalls=0,queueDepth=0,peakCount=0,peakUnknown=0,peakOverflow=0,referenceSamples=0;
        unsigned candidateCount=0,candidateOverflow=0,frameCount=0,frameUnknown=0;
        unsigned callbackCount=0,missingInfo=0,tagOverflow=0,tagMismatch=0;
        uint32_t flushReasons=0;
        uint64_t packetSignature=0,floorSignature=0;
        std::array<uint64_t,8> peakSources{},peakSignatures{},peakInputSignatures{},candidates{};
        const char* cueDecision="unknown"; // process-lifetime literal only
        const char* fallbackReason="unknown"; // process-lifetime literal only
        GpuStatus gpuStatus=GpuStatus::NotRequested;
        GpuSample gpu{};
    };
    struct Report {
        Context context{};
        uint64_t firstTickMs=0,lastTickMs=0,contextAgeMs=0;
        uint64_t newCount=0,reuseCount=0,newOverBudget=0,reuseOverBudget=0;
        uint64_t newBudgetKnown=0,reuseBudgetKnown=0;
        uint64_t newValidCount=0,reuseValidCount=0,newInvalidCount=0,reuseInvalidCount=0;
        uint64_t newGpuRequested=0,reuseGpuRequested=0;
        double newActiveTotalMs=0,reuseActiveTotalMs=0;
        bool hasPeakNew=false,hasPeakReuse=false;
        Event peakNew{},peakReuse{};
    };
    struct GpuResult { Event event{}; GpuSample gpu{}; GpuStatus status=GpuStatus::Unavailable; };

    static bool IsRepeat(bool repeatedTemporalOutput,bool cadenceRepeat) {
        return repeatedTemporalOutput || cadenceRepeat;
    }

    void Observe(const Event& input,uint64_t tickMs) {
        if(!hasContext || !(input.context==context) || tickMs<lastTick) {
            CloseWindow();
            context=input.context;hasContext=true;contextStart=tickMs;
            hasPrevious=false;previousOutput=0;previousQpc=previousHz=0;
        }
        lastTick=tickMs;
        Event event=input;
        event.previousGapKnown=event.nextGapKnown=false;
        event.previousGapMs=event.nextGapMs=0;
        event.contextAgeMs=static_cast<double>(tickMs-contextStart);
        ObserveGap(event.output,event.submitQpc,event.qpcHz,event.previousGapKnown,event.previousGapMs);
        if(!context.mixing)return;
        if(windowOpen && tickMs>=window.firstTickMs && tickMs-window.firstTickMs>=WindowMs)
            CloseWindow();
        if(!windowOpen) {
            window={};window.context=context;window.firstTickMs=tickMs;windowOpen=true;
        }
        window.lastTickMs=tickMs;window.contextAgeMs=tickMs-contextStart;
        const bool valid=std::isfinite(event.activeMs) && event.activeMs>=0;
        if(event.repeat) {
            ++window.reuseCount;
            if(event.gpuRequested)++window.reuseGpuRequested;
            if(valid){++window.reuseValidCount;window.reuseActiveTotalMs+=event.activeMs;}
            else ++window.reuseInvalidCount;
            if(valid && event.displayBudgetMs>0 && std::isfinite(event.displayBudgetMs)) {
                ++window.reuseBudgetKnown;
                if(event.activeMs>event.displayBudgetMs)++window.reuseOverBudget;
            }
            if(valid && (!window.hasPeakReuse || event.activeMs>window.peakReuse.activeMs)) {
                window.peakReuse=event;window.hasPeakReuse=true;
            }
        } else {
            ++window.newCount;
            if(event.gpuRequested)++window.newGpuRequested;
            if(valid){++window.newValidCount;window.newActiveTotalMs+=event.activeMs;}
            else ++window.newInvalidCount;
            if(valid && event.displayBudgetMs>0 && std::isfinite(event.displayBudgetMs)) {
                ++window.newBudgetKnown;
                if(event.activeMs>event.displayBudgetMs)++window.newOverBudget;
            }
            if(valid && (!window.hasPeakNew || event.activeMs>window.peakNew.activeMs)) {
                window.peakNew=event;window.hasPeakNew=true;
            }
        }
        ExpirePending(event.submission);
    }

    // Cached display copies have a real host submit but no fresh work timing.
    void ObserveCachedSubmit(uint64_t generation,uint64_t viewport,uint64_t output,
        int64_t submitQpc,int64_t qpcHz,uint64_t tickMs) {
        if(!hasContext || context.generation!=generation || context.viewport!=viewport || tickMs<lastTick) {
            ++unboundCached;hasPrevious=false;return;
        }
        bool known=false;double gap=0;
        ObserveGap(output,submitQpc,qpcHz,known,gap);
        lastTick=tickMs;
        // Cached-only output must not indefinitely hide the last work peak.
        if(windowOpen && tickMs>=window.firstTickMs && tickMs-window.firstTickMs>=WindowMs)
            CloseWindow();
        ExpirePending(output);
    }

    void ResolveGpu(const GpuSample& sample) {
        if(!sample.submission || !sample.generation || !sample.source){++invalidGpuSamples;return;}
        ++gpuSamplesReceived;
        gpuSamples[sample.submission%GpuSampleCapacity]=sample;
        for(auto& entry:pending) {
            if(entry.occupied && SameIdentity(entry.event,sample)) {
                PushGpuResult({entry.event,sample,GpuStatus::Resolved});
                ++gpuPeaksResolvedLate;
                entry={};
            }
        }
    }

    bool PopReport(Report& value) {
        if(!reportCount)return false;
        value=reports[reportRead];reportRead=(reportRead+1)%ReportCapacity;--reportCount;return true;
    }
    bool PopGpuResult(GpuResult& value) {
        if(!gpuResultCount)return false;
        value=gpuResults[gpuResultRead];gpuResultRead=(gpuResultRead+1)%GpuResultCapacity;--gpuResultCount;return true;
    }
    void Flush() {
        CloseWindow();
        for(auto& entry:pending)if(entry.occupied) {
            PushGpuResult({entry.event,{},GpuStatus::Unavailable});entry={};
        }
    }
    uint64_t ReportDropCount() const { return reportDrops; }
    uint64_t GpuResultDropCount() const { return gpuResultDrops; }
    uint64_t PendingEvictedCount() const { return pendingEvicted; }
    uint64_t UnboundCachedCount() const { return unboundCached; }
    uint64_t GpuSamplesReceivedCount() const { return gpuSamplesReceived; }
    uint64_t InvalidGpuSamplesCount() const { return invalidGpuSamples; }
    uint64_t GpuPeaksResolvedLateCount() const { return gpuPeaksResolvedLate; }

private:
    struct Pending { bool occupied=false;uint64_t ordinal=0;Event event{}; };
    Context context{};bool hasContext=false,windowOpen=false,hasPrevious=false;
    uint64_t contextStart=0,lastTick=0,previousOutput=0,pendingOrdinal=0;
    int64_t previousQpc=0,previousHz=0;
    Report window{};
    std::array<Report,ReportCapacity> reports{};
    size_t reportRead=0,reportWrite=0,reportCount=0;
    std::array<GpuResult,GpuResultCapacity> gpuResults{};
    size_t gpuResultRead=0,gpuResultWrite=0,gpuResultCount=0;
    std::array<GpuSample,GpuSampleCapacity> gpuSamples{};
    std::array<Pending,PendingCapacity> pending{};
    uint64_t reportDrops=0,gpuResultDrops=0,pendingEvicted=0,unboundCached=0;
    uint64_t gpuSamplesReceived=0,invalidGpuSamples=0,gpuPeaksResolvedLate=0;

    static bool SameIdentity(const Event& event,const GpuSample& gpu) {
        return event.context.generation==gpu.generation && event.source==gpu.source &&
            event.submission!=0 && event.submission==gpu.submission;
    }
    void PushGpuResult(const GpuResult& value) {
        if(gpuResultCount==GpuResultCapacity){++gpuResultDrops;return;}
        gpuResults[gpuResultWrite]=value;gpuResultWrite=(gpuResultWrite+1)%GpuResultCapacity;++gpuResultCount;
    }
    void AddPending(const Event& event) {
        Pending* chosen=nullptr;
        for(auto& entry:pending)if(!entry.occupied){chosen=&entry;break;}
        if(!chosen) {
            chosen=&*std::min_element(pending.begin(),pending.end(),[](const Pending& a,const Pending& b){return a.ordinal<b.ordinal;});
            ++pendingEvicted;PushGpuResult({chosen->event,{},GpuStatus::Evicted});
        }
        *chosen={true,++pendingOrdinal,event};
    }
    void ExpirePending(uint64_t submission) {
        if(!submission)return;
        for(auto& entry:pending)if(entry.occupied && submission>entry.event.submission &&
            submission-entry.event.submission>=GpuSampleCapacity) {
            ++pendingEvicted;PushGpuResult({entry.event,{},GpuStatus::Evicted});entry={};
        }
    }
    void AttachGpu(Event& event) {
        if(!event.gpuRequested){event.gpuStatus=GpuStatus::NotRequested;return;}
        const auto& sample=gpuSamples[event.submission%GpuSampleCapacity];
        if(SameIdentity(event,sample)){event.gpuStatus=GpuStatus::Resolved;event.gpu=sample;}
        else {event.gpuStatus=GpuStatus::Pending;AddPending(event);}
    }
    void CloseWindow() {
        if(!windowOpen)return;
        if(reportCount==ReportCapacity)++reportDrops;
        else {
            if(window.hasPeakNew)AttachGpu(window.peakNew);
            if(window.hasPeakReuse)AttachGpu(window.peakReuse);
            reports[reportWrite]=window;reportWrite=(reportWrite+1)%ReportCapacity;++reportCount;
        }
        window={};windowOpen=false;
    }
    void ObserveGap(uint64_t output,int64_t qpc,int64_t hz,bool& known,double& milliseconds) {
        known=hasPrevious && output==previousOutput+1 && qpc>previousQpc && hz>0 && hz==previousHz;
        milliseconds=known?double(qpc-previousQpc)*1000.0/double(hz):0;
        if(known && windowOpen) {
            if(window.hasPeakNew && window.peakNew.output==previousOutput) {
                window.peakNew.nextGapKnown=true;window.peakNew.nextGapMs=milliseconds;
            }
            if(window.hasPeakReuse && window.peakReuse.output==previousOutput) {
                window.peakReuse.nextGapKnown=true;window.peakReuse.nextGapMs=milliseconds;
            }
        }
        previousOutput=output;previousQpc=qpc;previousHz=hz;hasPrevious=output && qpc>0 && hz>0;
    }
};
