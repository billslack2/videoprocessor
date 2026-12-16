#pragma once
#include <RendererLiveness.h>
#include <Windows.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <mutex>

// Accumulation belongs to the render thread. Only a small completed POD snapshot
// crosses to the UI; no renderer lock, GPU query, allocation or wait is needed.
// RecordDraw receives total active draw CPU/wait time; RecordPreparation is its
// per-call subtitle preparation subset, with an independent denominator.
class ProcessingPerformanceWindow {
public:
    struct Context {
        uint64_t generation=0, processingEpoch=0, mode=0;
        bool operator==(const Context& other) const {
            return generation==other.generation && processingEpoch==other.processingEpoch && mode==other.mode;
        }
    };
    static constexpr uint64_t WindowMilliseconds=2000, MaximumAgeMilliseconds=4000;
    // GetThreadTimes is coarse on Windows. Accumulate unclipped deltas over
    // the entire cohort. A per-frame subtraction or CPU peak would be misleading.
    struct ThreadCpu {
        int64_t ticks = -1;
        static ThreadCpu Read() {
            FILETIME created{},exited{},kernel{},user{};
            if(!GetThreadTimes(GetCurrentThread(),&created,&exited,&kernel,&user))return {};
            const auto units=[](FILETIME t) { return (int64_t(t.dwHighDateTime)<<32)+t.dwLowDateTime; };
            return {units(kernel)+units(user)};
        }
        double Since(ThreadCpu earlier) const {
            return earlier.ticks<0 || ticks<earlier.ticks ? -1.0 : double(ticks-earlier.ticks)/10000.0;
        }
        static double Sum(double a,double b) { return a<0 || b<0 ? -1.0 : a+b; }
    };
    void RecordPreparation(Context context,uint64_t now,double milliseconds,double cpuMs) {
        Begin(context,now);preparation.Add(milliseconds,cpuMs);PublishIfDue(now);
    }
    void RecordDraw(Context context,uint64_t now,bool reused,double milliseconds,double cpuMs) {
        Begin(context,now);(reused?repeat:source).Add(milliseconds,cpuMs);PublishIfDue(now);
    }
    void PublishIfDue(uint64_t now) {
        if(!initialized || now<start || now-start<WindowMilliseconds)return;
        RendererProcessingPerformance next;
        next.available=preparation.count+source.count+repeat.count>0;
        next.windowMilliseconds=now-start;
        next.preparationCalls=preparation.count;next.sourceDraws=source.count;next.reusedDraws=repeat.count;
        next.preparation=preparation.Snapshot();next.sourceDraw=source.Snapshot();next.reusedDraw=repeat.Snapshot();
        { std::lock_guard<std::mutex> lock(publicationMutex);published=next;publishedTick=now; }
        preparation={};source={};repeat={};start=now;
    }
    RendererProcessingPerformance Snapshot(uint64_t now) const {
        std::unique_lock<std::mutex> lock(publicationMutex,std::try_to_lock);
        if(!lock.owns_lock() || !published.available || now<publishedTick ||
            now-publishedTick>MaximumAgeMilliseconds)return {};
        return published;
    }
private:
    struct Cost {
        uint64_t count=0;double total=0,last=0,peak=0;
        double cpuTotal=0;
        bool cpuValid=true;
        void Add(double ms,double cpuMs) {
            if(!std::isfinite(ms)||ms<0)return;
            ++count;total+=ms;last=ms;peak=(std::max)(peak,ms);
            if(!std::isfinite(cpuMs) || cpuMs<0)cpuValid=false;
            else cpuTotal+=cpuMs;
        }
        RendererProcessingPerformance::Cost Snapshot() const {
            RendererProcessingPerformance::Cost result;
            result.wall.last=last;result.wall.average=count?total/count:0;result.wall.peak=peak;
            // A failed counter or inconsistent total cannot establish a wait.
            // Keep the measured wall data available even for those windows.
            if(count && cpuValid && cpuTotal<=total) {
                result.splitAvailable=true;
                result.cpuAverageMs=cpuTotal/count;
                result.waitAverageMs=(total-cpuTotal)/count;
            }
            return result;
        }
    };
    void Begin(Context next,uint64_t now) {
        if(!initialized || !(context==next) || now<lastTick) {
            initialized=true;context=next;start=now;preparation={};source={};repeat={};
            std::lock_guard<std::mutex> lock(publicationMutex);published={};publishedTick=0;
        }
        lastTick=now;
    }
    bool initialized=false;Context context;uint64_t start=0,lastTick=0;
    Cost preparation,source,repeat;
    mutable std::mutex publicationMutex;
    RendererProcessingPerformance published;uint64_t publishedTick=0;
};
