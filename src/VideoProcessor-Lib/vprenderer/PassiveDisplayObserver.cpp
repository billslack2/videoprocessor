#include <pch.h>
#include "PassiveDisplayObserver.h"
#include "SmoothMotionStartup.h"
#include "DisplayIncidentHistory.h"
#include "PhaseForecast.h"
#include <pdh.h>
#include <pdhmsg.h>
#include <map>
#include <cwchar>
#pragma comment(lib,"pdh.lib")
#include "PassiveDisplayProtocol.h"
#include "DisplayObserverRetry.h"
#include <algorithm>
#include <DebugLog.h>
#include <evntrace.h>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

static_assert(ATOMIC_LLONG_LOCK_FREE == 2 && ATOMIC_BOOL_LOCK_FREE == 2, "x64 observer identity must be lock-free");
struct OwnedHandle {
    HANDLE value = nullptr;
    ~OwnedHandle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    OwnedHandle() = default;
    OwnedHandle(const OwnedHandle&) = delete;
    OwnedHandle& operator=(const OwnedHandle&) = delete;
    void Close() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); value = nullptr; }
};
int64_t ObserverQpc() { LARGE_INTEGER v{}; QueryPerformanceCounter(&v); return v.QuadPart; }
// One low-priority sampler per active observer. No PDH calls, foreground
// queries, waits, or log formatting on the capture/present path.
class PlaybackLoad {
public:
    struct Sample {
        int64_t at=0, loadAt=0, changed=0;
        double cpu=-1, gpu=-1;
        int foreground=-1; // 1 VP, 0 other, -1 unknown. Never save a title or PID.
    };
    Sample At(int64_t at,int64_t frequency) {
        Sample result{};
        std::unique_lock<std::mutex> lock(mutex,std::try_to_lock);
        if (lock.owns_lock()) {
            for (const auto& s:history)
                if (s.at>result.at && s.at<=at && at-s.at<=frequency) result=s;
        }
        return result;
    }

    void Run(HANDLE stop, const std::atomic<bool>& active) noexcept {
        SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_LOWEST);
        PDH_HQUERY query=nullptr;
        PDH_HCOUNTER counter=nullptr;
        Sample current{};
        HWND prior=nullptr;
        uint64_t next=0, idle=0, total=0;
        size_t pos=0;
        bool tried=false,reported=false;
        while (WaitForSingleObject(stop,100)==WAIT_TIMEOUT) {
            if (!active.load(std::memory_order_acquire) || !DebugLog::IsLoggingRequested()) {
                current={}; prior=nullptr; next=idle=total=0;
                if (query) { PdhCloseQuery(query); query=nullptr; counter=nullptr; }
                tried=false;
                continue;
            }
            const auto now=GetTickCount64();
            if (now>=next) {
                next=now+1000;
                current.cpu=current.gpu=-1;
                FILETIME id{}, kernel{}, user{};
                const auto ticks=[](FILETIME t) { return uint64_t(t.dwHighDateTime)<<32 | t.dwLowDateTime; };
                if (GetSystemTimes(&id,&kernel,&user)) {
                    const auto t=ticks(kernel)+ticks(user), freeTime=ticks(id);
                    if (total && t>total && freeTime>=idle && freeTime-idle<=t-total)
                        current.cpu=100.0*(1.0-double(freeTime-idle)/(t-total));
                    total=t; idle=freeTime;
                }
                if (!tried) {
                    tried=true;
                    if (PdhOpenQueryW(nullptr,0,&query)==ERROR_SUCCESS &&
                        PdhAddEnglishCounterW(query,L"\\GPU Engine(*)\\Utilization Percentage",0,&counter)!=ERROR_SUCCESS)
                        counter=nullptr;
                }
                if (counter && PdhCollectQueryData(query)==ERROR_SUCCESS) {
                    try { current.gpu=BusiestEngine(counter); }
                    catch (...) { counter=nullptr; }
                }
                current.loadAt=ObserverQpc();
                if (!reported && current.cpu>=0) {
                    DebugLog::Log("VP display incident monitor: history_before=6 history_after=4 throttle_ms=5000"
                        " cpu_pct=%.1f busiest_gpu_engine_pct=%.1f foreground_sample_ms=100 metadata_only=1",
                        current.cpu,current.gpu);
                    reported=true;
                }
            }
            const auto window=GetForegroundWindow();
            DWORD process=0;
            if (window) GetWindowThreadProcessId(window,&process);
            current.at=ObserverQpc();
            current.foreground=process ? int(process==GetCurrentProcessId()) : -1;
            if (prior && prior!=window) current.changed=current.at;
            prior=window;
            std::lock_guard<std::mutex> lock(mutex);
            history[pos++%history.size()]=current;
        }
        if (query) PdhCloseQuery(query);
    }
private:
    std::mutex mutex;
    std::array<Sample,100> history{};
    // Windows exposes engine usage per process. Aggregate by adapter,
    // physical GPU and engine, then take the busiest engine across the system.
    static double BusiestEngine(PDH_HCOUNTER counter) {
        DWORD bytes=0,count=0;
        constexpr DWORD format=PDH_FMT_DOUBLE|PDH_FMT_NOCAP100;
        if (PdhGetFormattedCounterArrayW(counter,format,&bytes,&count,nullptr)!=PDH_MORE_DATA ||
            !bytes || bytes>1024*1024) return -1;
        std::vector<PDH_FMT_COUNTERVALUE_ITEM_W> items((bytes+sizeof(PDH_FMT_COUNTERVALUE_ITEM_W)-1)/
            sizeof(PDH_FMT_COUNTERVALUE_ITEM_W));
        if (PdhGetFormattedCounterArrayW(counter,format,&bytes,&count,items.data())!=ERROR_SUCCESS ||
            count>items.size()) return -1;
        const auto compare=[](const wchar_t* a,const wchar_t* b){return std::wcscmp(a,b)<0;};
        std::map<const wchar_t*,double,decltype(compare)> engines(compare);
        double peak=-1;
        for (DWORD k=0;k<count;++k) {
            const auto& item=items[k];
            const auto& value=item.FmtValue;
            if (!item.szName || (value.CStatus!=PDH_CSTATUS_VALID_DATA &&
                value.CStatus!=PDH_CSTATUS_NEW_DATA) || !(value.doubleValue>=0)) continue;
            const auto key=std::wcsstr(item.szName,L"_luid_");
            if (!key) continue;
            auto& busy=engines[key];
            busy+=value.doubleValue;
            peak=(std::max)(peak,busy);
        }
        return (std::min)(100.0,peak);
    }
};

class IncidentLog final : public PassiveDisplayStatistics::DisplayIncidentHistory::Sink, public PassiveDisplayStatistics::MatchListener {
    using History=PassiveDisplayStatistics::DisplayIncidentHistory;
public:
    PlaybackLoad load;
    History events{*this};
    PassiveDisplayStatistics::PhaseForecast predictor;
    SmoothMotionStartup::FirstDisplay motionFirst;
    void Matched(const PassiveDisplayStatistics::OutputIntent& i, const PassiveDisplayProtocol::Message& e,
        int64_t hz, const DisplayCountersV2& counts, uint32_t cycles, uint64_t prior,
        const PassiveDisplayStatistics::DisplayDelay& delay) noexcept override {
        if (!i.trackSources && i.perRefresh)
            motionFirst.Record(delay,i.plannedRepeat || i.repeat,cycles);
        using Kind=PassiveDisplayStatistics::PhaseForecast::Kind;
        const auto now=ObserverQpc();
        const auto r=predictor.Observe(i,e,hz,counts,cycles,prior,delay,now);
        events.Matched(i,e,hz,counts,cycles,prior,delay);
        if (r.kind==Kind::None || !DebugLog::IsLoggingRequested()) return;
        const auto name=[](int sign) { return sign>0 ? "drop" : sign<0 ? "repeat" : "none"; };
        const auto seconds=[hz](int64_t a,int64_t b) {
            return hz>0 && a && b ? static_cast<double>(a-b)/hz : 0.;
        };
        if (r.kind==Kind::Forecast) {
            DebugLog::Log("VP phase forecast: id=%lld source=%llu generation=%llu epoch=%llu early_window=1"
                " direction=%s issued_qpc=%lld half_qpc=%lld gate_qpc=%lld qpc_hz=%lld half_s=%.3f gate_s=%.3f"
                " entry_qpc=%lld entry_s=%.3f evidence_s=%.3f capture_hz=%.8f display_hz=%.8f drift_ms_s=%.6f target_ms=%.3f"
                " phase_ms=%.3f capture_to_refresh_ms=%.3f submit_lead_ms=%.3f packet_lead_ms=%.3f fifo=%u slots=%u",
                r.id,i.source,i.generation,i.outputEpoch,name(r.direction),r.issued,r.half,r.gate,hz,
                seconds(r.half,now),seconds(r.gate,now),r.entry,seconds(r.entry,now),r.evidence,r.captureHz,r.displayHz,r.slope,r.targetMs,
                r.phaseMs,r.inputPhaseMs,r.submitLeadMs,r.packetLeadMs,r.depth,r.slots);
            return;
        }
        const bool scored=r.kind==Kind::Outcome && r.id && r.observed;
        const auto status=r.kind==Kind::Cancel ? "cancelled" : r.kind==Kind::Expired ? "expired" :
            !r.observed ? "compound" : !scored ? "unforecast" :
            r.direction!=r.observed ? "wrong_direction" : "matched";
        DebugLog::Log("VP phase result: id=%lld source=%llu status=%s reason=%s predicted=%s actual=%s"
            " planned=%d prior=%llu refreshes=%u screen_qpc=%lld scored=%d lead_s=%.3f half_error_s=%.3f"
            " gate_error_s=%.3f gate_seen=%d crossing_error_s=%.3f phase_after_ms=%.3f fifo=%u slots=%u"
            " entry_seen=%d entry_error_s=%.3f entry_to_step_s=%.3f",
            r.id,i.source,status,r.reason,name(r.direction),name(r.observed),int(r.planned),prior,cycles,
            r.actual,int(scored),seconds(r.actual,r.issued),seconds(r.actual,r.half),seconds(r.actual,r.gate),
            int(r.crossed!=0),seconds(r.crossed,r.gate),delay.totalMs-i.timing.referenceMs,i.timing.depth,i.timing.slots,
            int(r.entered!=0),seconds(r.entered,r.entry),seconds(r.actual,r.entered));
    }

    void Write(const History::Incident& event, const History::Frame& f, int relative) noexcept override {
        if (!DebugLog::IsLoggingRequested()) return;
        const auto& i=f.intent;
        const auto& t=i.timing;
        const auto hz=event.frequency;
        const auto ms=[hz](int64_t end,int64_t begin) {
            return begin>0 && end>=begin ? (end-begin)*1000.0/hz : -1.0;
        };
        const auto at=f.screen ? f.screen : i.start;
        const auto system=load.At(at,hz);
        if (!relative) {
            // Compare against the first possible refresh, not the late scanout.
            if (event.held && f.mode==3 && i.hz>0 && f.previousScreen && f.packet && i.end && hz>0)
                DebugLog::Log("VP hold timing: id=%lld refreshes=%u predicted_present_margin_ms=%.3f predicted_packet_margin_ms=%.3f",
                    event.start,f.cycles,1000./i.hz+(f.previousScreen-i.end)*1000./hz,
                    1000./i.hz+(f.previousScreen-f.packet)*1000./hz);
            if (event.held && f.mode==3) {
                const auto& d=f.dpc;
                DebugLog::Log("VP hold vsync: id=%lld vidpn_source=%u family=%s intervening_dpcs=%lld"
                    " dpc_frame_delta=%lld previous_dpc_qpc=%llu previous_screen_qpc=%lld intermediate_scan=%s",
                    event.start,i.screenSourceId,!d.stream ? "unknown" : (d.stream&1) ? "mpo" : "single",
                    event.interveningDpcs,event.dpcFrameDelta,d.prior,f.previousScreen,
                    event.intermediateScan==1 ? "same_address" : event.intermediateScan==2 ? "changed_address" : "unknown");
            }
            DebugLog::Log("VP display incident: id=%lld generation=%llu epoch=%llu source=%llu previous=%llu"
                " held=%u skipped=%llu reused=%d discarded=%d observer_gaps=%llu suppressed=%llu"
                " qpc_hz=%lld display_hz=%.6f observer_age_ms=%.3f coverage=matched",
                event.start,i.generation,i.outputEpoch,event.source,event.priorSource,
                event.held,event.skipped,int(event.reused),int(event.discarded),event.gaps,event.suppressed,
                hz,i.hz,ms(ObserverQpc(),at));
        }
        DebugLog::Log("VP display incident frame: id=%lld relative=%d source=%llu present_id=%u"
            " mode=%u previous_mode=%u refreshes=%u discarded=%d repeat=%d planned_repeat=%d planned_drop_source=%llu"
            " submit_qpc=%lld swap_end_qpc=%lld packet_end_qpc=%lld screen_qpc=%lld"
            " submit_gap_ms=%.3f screen_gap_ms=%.3f swap_ms=%.3f present_lead_ms=%.3f packet_lead_ms=%.3f"
            " prep_ms=%.3f render_ms=%.3f slot_work_ms=%.3f credit_ms=%.3f ready_to_submit_ms=%.3f"
            " fifo=%u slots=%u oldest_ms=%.3f delay_ms=%.3f target_ms=%.3f phase_valid=%d phase_ms=%.3f"
            " adjustment=%d state=%u confirmations=%u cpu_pct=%.1f busiest_gpu_engine_pct=%.1f"
            " load_age_ms=%.1f vp_foreground=%d focus_sample_age_ms=%.1f focus_change_age_ms=%.1f",
            event.start,relative,i.source,t.presentId,f.mode,f.priorMode,f.cycles,int(f.discarded),
            int(i.repeat),int(i.plannedRepeat),t.plannedDrop,i.start,i.end,f.packet,f.screen,
            ms(i.start,f.previousSubmit),ms(f.screen,f.previousScreen),ms(i.end,i.start),
            ms(f.screen,i.end),ms(f.screen,f.packet),t.preparation,t.render,i.slotWorkMs,t.credit,ms(i.start,t.ready),
            t.depth,t.slots,t.oldest,f.totalMs,t.referenceMs,int(f.totalMs>0 && t.referenceMs>0),
            f.totalMs>0 && t.referenceMs>0 ? f.totalMs-t.referenceMs : 0.0,
            t.adjustment,t.state,t.confirmations,system.cpu,system.gpu,ms(at,system.loadAt),
            system.foreground,ms(at,system.at),ms(at,system.changed));
    }
};

// The address belongs to the actual host/DLL containing this observer. Never
// search PATH/current-directory for a helper or inherit a command interpreter.
std::wstring ObserverExecutable() {
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
        GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCWSTR>(&ObserverExecutable), &module)) return {};
    wchar_t path[32768]{};
    const DWORD size = GetModuleFileNameW(module, path, _countof(path));
    if (!size || size >= _countof(path)) return {};
    std::wstring result(path, size);
    const auto slash = result.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return {};
#if defined(VP_SCENE_CORRECTION)
    return result.substr(0, slash + 1) + L"VideoProcessorSceneObserver.exe";
#else
    return result.substr(0, slash + 1) + L"VideoProcessorDisplayObserver.exe";
#endif
}
ULONG StopOwnedTrace(const std::wstring& name) {
    struct Properties { EVENT_TRACE_PROPERTIES base; wchar_t name[128]; } p{};
    p.base.Wnode.BufferSize = sizeof(p);
    p.base.LoggerNameOffset = offsetof(Properties, name);
    // This name was generated by this worker and handed only to its child.
    // Never enumerate/stop other ETW sessions.
    return ControlTraceW(0, name.c_str(), &p.base, EVENT_TRACE_CONTROL_STOP);
}
// Ensures helper/trace cleanup even if parsing/publication throws. Pipe closure
// releases a helper blocked on stdout; only this background worker can wait.
struct ChildShutdown {
    HANDLE process, stop;
    OwnedHandle& inputWriter;
    OwnedHandle& outputReader;
    const std::wstring& session;
    bool finished=false;
    ULONG result=ERROR_SUCCESS;
    ULONG Finish() noexcept {
        if(finished) return result;
        finished=true;
        SetEvent(stop);
        inputWriter.Close(); outputReader.Close();
        if(WaitForSingleObject(process,1500)!=WAIT_OBJECT_0) {
            StopOwnedTrace(session);
            if(WaitForSingleObject(process,500)!=WAIT_OBJECT_0) TerminateProcess(process,ERROR_TIMEOUT);
        }
        result=StopOwnedTrace(session);
        return result;
    }
    ~ChildShutdown() { Finish(); }
};
}

struct PassiveDisplayObserver::State {
    PassiveDisplayStatistics::Meter meter;
    IncidentLog incidents;
    std::thread sampler;
    OwnedHandle stop;
    std::thread worker;
    std::atomic<bool> accepting{false};
    // One writer (dialog thread). Odd is hidden. Keep the revision as well
    // as visibility so a hide/show between worker polls still retires the trace.
    std::atomic<uint64_t> previewRevision{0};
    std::atomic<uintptr_t> targetSwapchain{0};
    std::atomic<uint32_t> targetThread{0};
    std::atomic<bool> cutUpdate{false};
    mutable std::mutex publicationMutex;
    DisplayCountersV2 publication;
    PresentationHeadroomV5 publishedHeadroom{};
    DisplayCadenceV1 publishedCadence{};
    PassiveDisplayStatistics::PhaseWindow publishedWindow{};
    int64_t publishedFrequency = 0;
    PassiveDisplayStatistics::DisplayDelay publishedDelay{}, loggedDelay{}, publishedMotionFirst{};
    int64_t frequency = 0;
    uint64_t lastStatusTick = 0;
    DisplayObserverRetry retry;
    uint64_t lastClockLog = 0, lastRejected = 0, lastRecovery = 0;
    uint64_t eventsLost = 0, buffersLost = 0, overflows = 0;
    uint32_t error = ERROR_NOT_READY;
    bool hello = false, haveHealth = false;
    void Publish(bool running) {
        auto next = meter.Snapshot();
        next.error = error;
        const auto now = GetTickCount64();
        next.fresh = running && hello && haveHealth && !error && lastStatusTick &&
            now >= lastStatusTick && now - lastStatusTick <= 2000;
        const auto& recovery=meter.RecoveredClock();
        if (lastRecovery!=recovery.count) {
            DebugLog::Log("VP screen clock recovered: count=%llu generation=%llu source=%llu first_ms=%.3f second_ms=%.3f",
                recovery.count,recovery.generation,recovery.source,recovery.firstMs,recovery.secondMs);
            lastRecovery=recovery.count;
        }
        const auto& rejected = meter.RejectedClock();
        if (rejected.count != lastRejected && (!lastClockLog || now - lastClockLog >= 1000)) {
            DebugLog::Log("VP screen clock rejected: count=%llu generation=%llu source=%llu expected=%u received=%u reason=%s interval_ms=%.3f target_hz=%.6f following_ms=%.3f",
                rejected.count, rejected.generation, rejected.source, rejected.expected, rejected.received,
                rejected.reason, rejected.intervalMs, rejected.hz, rejected.followingMs);
            lastClockLog = now;
            lastRejected = rejected.count;
        }
        auto delay = meter.LatestDelay();
        const auto headroom = meter.Headroom();
        const auto cadence = meter.Cadence();
        const auto current = ObserverQpc();
        if (!next.fresh || frequency <= 0 || current < delay.screen ||
            current - delay.screen > 3 * frequency) delay = {};
        if (delay.screen && (delay.generation != loggedDelay.generation ||
            delay.epoch != loggedDelay.epoch || delay.mode != loggedDelay.mode ||
            delay.screen - loggedDelay.screen >= frequency * (DebugLog::IsEnhancedLoggingEnabled() ? 1 : 60))) {
            DebugLog::Log("VP observed display delay: generation=%llu epoch=%llu source=%llu mode=%u swap_end_qpc=%lld screen_qpc=%lld present_ms=%.3f total_ms=%.3f headroom_samples=%u work_min_ms=%.3f flip_min_ms=%.3f display_wait_ms=%.3f callback_screen_ms=%.3f callback_dequeue_ms=%.3f render_samples_5s=%u render_avg_ms=%.3f render_max_ms=%.3f headroom_avg_ms=%.3f headroom_worst_ms=%.3f submit_avg_ms=%.3f packet_lag_avg_ms=%.3f",
                delay.generation, delay.epoch, delay.source, delay.mode, delay.swapEnd, delay.screen,
                delay.leadMs, delay.totalMs, headroom.samples, headroom.workMs, headroom.flipMs, meter.LastDisplayWaitMs(),
                delay.callbackToScreenMs, delay.callbackToDequeueMs, headroom.frameSamples,
                headroom.average.usedMs, headroom.peak.usedMs, headroom.average.remainingMs,
                headroom.worstRemainingMs, headroom.submitAverage.usedMs, headroom.packetLagAverageMs);
            loggedDelay = delay;
        }
        std::lock_guard<std::mutex> lock(publicationMutex);
        publishedWindow = incidents.predictor.Window(delay,next,frequency);
        publication = next;
        publishedHeadroom = headroom;
        publishedCadence = cadence;
        publishedDelay = delay;
        if (incidents.motionFirst.Matches(delay)) publishedMotionFirst=incidents.motionFirst.Get();
        else publishedMotionFirst.screen=0;
        publishedFrequency = frequency;
    }

    bool Line(const char* line) {
        PassiveDisplayProtocol::Message message;
        if(!PassiveDisplayProtocol::Parse(line,message)) return false;
        using PassiveDisplayProtocol::Kind;
        if(message.kind==Kind::Hello) {
            LARGE_INTEGER nativeHz{}; QueryPerformanceFrequency(&nativeHz);
            if(hello || (message.version<1 || message.version>5) || message.frequency!=static_cast<uint64_t>(nativeHz.QuadPart)) return false;
            frequency=nativeHz.QuadPart; hello=true; error=ERROR_NOT_READY;
            return true;
        }
        if(message.kind==Kind::Error) { error=message.status ? message.status : ERROR_INVALID_DATA; return false; }
        if(message.kind==Kind::Status) {
            if(!hello) return false;
            if(message.status || !message.lossKnown || message.eventsLost!=eventsLost ||
                message.buffersLost!=buffersLost || message.overflows!=overflows) meter.ReportGap();
            // A failed/unknown health query cannot overwrite known loss counters
            // with either zero or unsigned -1. Keep prior evidence visible.
            if(message.lossKnown) {
                eventsLost=message.eventsLost; buffersLost=message.buffersLost; overflows=message.overflows;
            }
            error=message.status ? message.status : message.lossKnown ? ERROR_SUCCESS : ERROR_NOT_READY;
            haveHealth=!error; lastStatusTick=GetTickCount64();
            retry.Health(lastStatusTick,haveHealth);
            return true;
        }
        if(!hello || message.kind!=Kind::Event) return false;
        // Keep only VP video. UI and splash windows can present at the same time.
        if (message.processId == GetCurrentProcessId() && message.address &&
            message.address == targetSwapchain.load(std::memory_order_acquire) &&
            message.threadId == targetThread.load(std::memory_order_acquire)) {
            if (!haveHealth) message.flags |= 1;
            meter.ObserveEvent(message);
        }
        return true;
    }

    void IdleUnavailable() {
        accepting.store(true, std::memory_order_release);
        do {
            meter.Drain(frequency, false);
            Publish(false);
        } while (WaitForSingleObject(stop.value, 100) == WAIT_TIMEOUT);
    }

    void Run() noexcept {
        SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_BELOW_NORMAL);
#if defined(VP_SCENE_CORRECTION)
        try {
            for (;;) {
                Collect();
                if (WaitForSingleObject(stop.value,0)!=WAIT_TIMEOUT) return;
                meter.ReportGap();
                Publish(false);
                if (error!=WAIT_TIMEOUT && error!=ERROR_BROKEN_PIPE) {
                    DebugLog::Log("VP display observer stopped: error=%lu",error);
                    IdleUnavailable();
                    return;
                }
                // No old intents can be matched by a new trace. Consume
                // them with observation disabled during the capped backoff.
                const unsigned delay = retry.BackoffSeconds();
                DebugLog::Log("VP display observer interrupted: error=%lu retry_seconds=%u",error,delay);
                for (unsigned i=0;i<10u*delay;++i) {
                    meter.Drain(frequency,false);
                    if (WaitForSingleObject(stop.value,100)!=WAIT_TIMEOUT) return;
                }
                meter.Drain(frequency,false);
                hello=haveHealth=false;
                frequency=lastStatusTick=eventsLost=buffersLost=overflows=0;
                error=ERROR_NOT_READY;
            }
        }
#else
        try { Collect(); }
#endif
        catch (...) { error=ERROR_UNHANDLED_EXCEPTION; IdleUnavailable(); }
    }

    void Collect() {
        for (;;) {
            auto revision = previewRevision.load(std::memory_order_acquire);
            while (revision & 1) {
                if (WaitForSingleObject(stop.value, 50) != WAIT_TIMEOUT) return;
                revision = previewRevision.load(std::memory_order_acquire);
            }
            CollectSession(revision);
            if (WaitForSingleObject(stop.value, 0) != WAIT_TIMEOUT ||
                previewRevision.load(std::memory_order_acquire) == revision) return;

            // An idle BitBlt interval can leave PresentMon correlating display
            // events one refresh late per restore. A meter reset alone cannot
            // clear the consumer's history. End only our own session, off the
            // video path, and start a fresh one when the preview is visible.
            accepting.store(false, std::memory_order_release);
            meter.Drain(frequency, false);
            hello = haveHealth = false;
            retry.Health(0,false);
            frequency = lastStatusTick = eventsLost = buffersLost = overflows = 0;
            error = ERROR_NOT_READY;
            Publish(false);
            DebugLog::Log("VP preview display trace retired: revision=%llu", revision);
        }
    }

    void CollectSession(uint64_t revision) {
        const auto executable=ObserverExecutable();
        if(executable.empty() || GetFileAttributesW(executable.c_str())==INVALID_FILE_ATTRIBUTES) {
            error=ERROR_FILE_NOT_FOUND; IdleUnavailable(); return;
        }
        SECURITY_ATTRIBUTES security{sizeof(security),nullptr,TRUE};
        OwnedHandle inputRead,inputWrite,outputRead,outputWrite,parent,childStop;
        childStop.value=CreateEventW(&security,TRUE,FALSE,nullptr);
        if(!childStop.value) { error=GetLastError(); IdleUnavailable(); return; }
        if(!CreatePipe(&inputRead.value,&inputWrite.value,&security,0) ||
           !CreatePipe(&outputRead.value,&outputWrite.value,&security,65536) ||
           !SetHandleInformation(inputWrite.value,HANDLE_FLAG_INHERIT,0) ||
           !SetHandleInformation(outputRead.value,HANDLE_FLAG_INHERIT,0)) {
            error=GetLastError(); IdleUnavailable(); return;
        }
        parent.value=OpenProcess(SYNCHRONIZE,TRUE,GetCurrentProcessId());
        if(!parent.value) { error=GetLastError(); IdleUnavailable(); return; }
        const auto session=L"VPDisplay_"+std::to_wstring(GetCurrentProcessId())+L"_"+std::to_wstring(ObserverQpc());
        std::wstring command=L"\""+executable+L"\" --pid "+std::to_wstring(GetCurrentProcessId())+
            L" --seconds 0 --packet-time 3 --vsync-dpc 1 --parent-handle "+std::to_wstring(reinterpret_cast<uintptr_t>(parent.value))+
            L" --stop-handle "+std::to_wstring(reinterpret_cast<uintptr_t>(childStop.value))+L" --session-name "+session;
        HANDLE inherited[]={inputRead.value,outputWrite.value,childStop.value,parent.value};
        SIZE_T attributeBytes=0;
        InitializeProcThreadAttributeList(nullptr,1,0,&attributeBytes);
        std::vector<unsigned char> attributes(attributeBytes);
        auto list=reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
        if(!InitializeProcThreadAttributeList(list,1,0,&attributeBytes)) {
            error=GetLastError(); IdleUnavailable(); return;
        }
        STARTUPINFOEXW startup{}; startup.StartupInfo.cb=sizeof(startup);
        startup.StartupInfo.dwFlags=STARTF_USESTDHANDLES|STARTF_USESHOWWINDOW;
        startup.StartupInfo.wShowWindow=SW_HIDE;
        startup.StartupInfo.hStdInput=inputRead.value;
        startup.StartupInfo.hStdOutput=outputWrite.value;
        startup.StartupInfo.hStdError=outputWrite.value;
        startup.lpAttributeList=list;
        PROCESS_INFORMATION process{};
        const bool configured=UpdateProcThreadAttribute(list,0,PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
            inherited,sizeof(inherited),nullptr,nullptr)!=FALSE;
#if defined(VP_SCENE_CORRECTION)
        constexpr DWORD helperPriority = NORMAL_PRIORITY_CLASS;
#else
        constexpr DWORD helperPriority = BELOW_NORMAL_PRIORITY_CLASS;
#endif
        const bool created=configured && CreateProcessW(executable.c_str(),&command[0],nullptr,nullptr,TRUE,
            CREATE_NO_WINDOW|helperPriority|EXTENDED_STARTUPINFO_PRESENT,nullptr,nullptr,
            &startup.StartupInfo,&process)!=FALSE;
        const DWORD creationError=created ? ERROR_SUCCESS : GetLastError();
        DeleteProcThreadAttributeList(list);
        if(!created) { error=creationError; IdleUnavailable(); return; }
        OwnedHandle child,childThread; child.value=process.hProcess; childThread.value=process.hThread;
        ChildShutdown shutdown{child.value,childStop.value,inputWrite,outputRead,session};
        childThread.Close(); inputRead.Close(); outputWrite.Close(); parent.Close();
        accepting.store(true,std::memory_order_release);
        char line[256]{}; size_t lineLength=0;
        bool protocolValid=true;
        const uint64_t started=GetTickCount64();
        uint64_t nextPublish=0;
#if defined(VP_SCENE_CORRECTION)
        uint64_t lastPoll=started, lastRead=started, peakPoll=0;
#endif
        while(WaitForSingleObject(stop.value,20)==WAIT_TIMEOUT) {
            if (previewRevision.load(std::memory_order_acquire) != revision) break;
            meter.Drain(frequency);
            DWORD available=0;
            if(!PeekNamedPipe(outputRead.value,nullptr,0,nullptr,&available,nullptr)) break;
            // Bound each iteration even if the collector floods/stalls/restarts.
#if defined(VP_SCENE_CORRECTION)
            const auto poll=GetTickCount64();
            peakPoll=(std::max)(peakPoll,poll-lastPoll);
            lastPoll=poll;
            if (available) lastRead=poll;
#endif
            DWORD remaining=(std::min)(available,DWORD(65536));
            while(remaining && protocolValid) {
                char chunk[4096]; DWORD read=0;
                if(!ReadFile(outputRead.value,chunk,(std::min)(remaining,DWORD(sizeof(chunk))),&read,nullptr) || !read) {
                    protocolValid=false; break;
                }
                remaining-=read;
                for(DWORD i=0;i<read;++i) {
                    if(chunk[i]=='\r') continue;
                    if(chunk[i]=='\n') {
                        line[lineLength]='\0'; protocolValid=Line(line); lineLength=0;
                        if(!protocolValid) break;
                    } else if(lineLength+1<sizeof(line)) line[lineLength++]=chunk[i];
                    else { protocolValid=false; break; }
                }
            }
            if(!protocolValid) { if(!error || error==ERROR_NOT_READY) error=ERROR_INVALID_DATA; break; }
            meter.Drain(frequency);
            const uint64_t now=GetTickCount64();
            // Keep the regular observer cadence. While film recovery is
            // armed, publish available feedback on the existing worker poll
            // instead of making the next cut wait for a 100 ms boundary.
            const bool requested=cutUpdate.load(std::memory_order_relaxed) &&
                cutUpdate.exchange(false,std::memory_order_relaxed);
            if(now>=nextPublish) { Publish(true); nextPublish=now+100; }
            else if(requested) Publish(true);
            if((!hello && now-started>5000) || (hello && ((!lastStatusTick && now-started>5000) || (lastStatusTick && now-lastStatusTick>5000)))) {
#if defined(VP_SCENE_CORRECTION)
                const auto last=meter.Snapshot().lastPresent;
                DebugLog::Log("VP display observer timeout: hello=%d status_age_ms=%llu pipe_idle_ms=%llu poll_peak_ms=%llu matched_age_ms=%.1f",
                    int(hello),now-(lastStatusTick ? lastStatusTick : started),now-lastRead,peakPoll,
                    last && frequency ? (ObserverQpc()-last)*1000.0/frequency : -1.0);
#endif
                error=WAIT_TIMEOUT; break;
            }
            if(WaitForSingleObject(child.value,0)==WAIT_OBJECT_0) break;
        }
        const ULONG cleanup=shutdown.Finish(); // cleanup before entering unavailable/reset-only mode
        if(cleanup!=ERROR_SUCCESS && cleanup!=ERROR_WMI_INSTANCE_NOT_FOUND) error=cleanup;
        if (previewRevision.load(std::memory_order_acquire) != revision) return;
        if(!error) error=ERROR_BROKEN_PIPE;
#if !defined(VP_SCENE_CORRECTION)
        IdleUnavailable();
#endif
    }
};

PassiveDisplayObserver::PassiveDisplayObserver() noexcept {
    try { state.reset(new State); } catch (...) { /* Optional diagnostics must not prevent renderer creation. */ }
}
PassiveDisplayObserver::~PassiveDisplayObserver() {
    if(!state) return;
    if(state->stop.value) SetEvent(state->stop.value);
    if(state->worker.joinable()) state->worker.join();
    if(state->sampler.joinable()) state->sampler.join();
}
void PassiveDisplayObserver::Start() {
    if(!state) return;
    if(state->worker.joinable()) return;
    wchar_t enabled[8]{};
    if(GetEnvironmentVariableW(L"VP_DISPLAY_OBSERVER",enabled,_countof(enabled)) == 1 && enabled[0] == L'0') return;
    state->stop.Close();
    state->stop.value=CreateEventW(nullptr,TRUE,FALSE,nullptr);
    if(!state->stop.value) { state->error=GetLastError(); state->Publish(false); return; }
    state->meter.Listen(&state->incidents);
    try { state->worker=std::thread([this]{state->Run();}); }
    catch (...) { state->error=ERROR_NOT_ENOUGH_MEMORY; state->Publish(false); return; }
    try { state->sampler=std::thread([this]{
        state->incidents.load.Run(state->stop.value,state->accepting);
    }); }
    catch (...) { /* Timing remains available without system load samples. */ }
}
void PassiveDisplayObserver::Submit(const PassiveDisplayStatistics::OutputIntent& intent) noexcept {
    if(!state || !state->accepting.load(std::memory_order_acquire)) return;
    state->targetSwapchain.store(intent.swapchain,std::memory_order_release);
    state->targetThread.store(intent.threadId,std::memory_order_release);
    state->meter.SubmitIntent(intent);
}
PassiveDisplayStatistics::DisplayDelay PassiveDisplayObserver::LatestDelay() const {
    if (!state) return {};
    std::lock_guard<std::mutex> lock(state->publicationMutex);
    if (state->publication.cutoff != state->meter.Cutoff()) return {};
    return state->publishedDelay;
}
void PassiveDisplayObserver::RequestCutUpdate() const noexcept {
    if (state) state->cutUpdate.store(true,std::memory_order_relaxed);
}
// No wait and no I/O from startup recovery or scene correction. On contention the current source advances.
bool PassiveDisplayObserver::TrySample(PassiveDisplayStatistics::DisplayDelay& frame,
    DisplayCountersV1& counts, int64_t& hz, PassiveDisplayStatistics::PhaseWindow* window,
    const char** failure,bool firstMotion) const {
    const auto miss=[failure](const char* why) {
        if (failure) *failure=why;
        return false;
    };
    if (window) *window={};
    if (!state || !state->accepting.load(std::memory_order_acquire)) return miss("observer_inactive");
    std::unique_lock<std::mutex> guard(state->publicationMutex, std::try_to_lock);
    if (!guard.owns_lock()) return miss("publication_busy");
    if (!state->publication.fresh) return miss(state->publication.error ? "observer_error" : "observer_stale");
    if (state->publication.cutoff != state->meter.Cutoff()) return miss("publication_cutoff");
    counts = state->publication;
    if (firstMotion && !state->publishedMotionFirst.screen) return miss("no_first_motion_display");
    frame = firstMotion ? state->publishedMotionFirst : state->publishedDelay;
    hz = state->publishedFrequency;
    if (window) *window=state->publishedWindow;
    return true;
}
void PassiveDisplayObserver::SetPreviewSuspended(bool suspended) noexcept {
    if (!state) return;
    const auto revision = state->previewRevision.load(std::memory_order_relaxed);
    if (bool(revision & 1) == suspended) return;
    state->meter.RequestReset(ObserverQpc());
    state->previewRevision.store(revision + 1, std::memory_order_release);
}
// UI only. This mutex protects a short snapshot copy and never touches
// the render producer. The cutoff makes delayed pre-reset events harmless.
DisplayCountersV2 PassiveDisplayObserver::Snapshot(bool reset, PresentationHeadroomV5* headroom,
    DisplayCadenceV1* cadence) const {
    if (headroom) *headroom = {};
    if (cadence) *cadence = {};
    if (!state) return {};
    if (reset) state->meter.RequestReset(ObserverQpc());
    const auto floor = state->meter.Cutoff();
    std::lock_guard<std::mutex> lock(state->publicationMutex);
    auto result = state->publication;
    if (result.cutoff != floor) {
        result = {};
        result.cutoff = floor;
    }
    if (result.fresh) {
        LARGE_INTEGER hz{};
        QueryPerformanceFrequency(&hz);
        const auto age = ObserverQpc() - result.lastPresent;
        // A healthy Windows batch can cover two seconds of display time.
        // Mark stale asynchronously without retiring pending submissions.
        if (age < 0 || age > 3 * hz.QuadPart) result.fresh = false;
        else if (headroom) *headroom = state->publishedHeadroom;
    }
    if (cadence && state->publication.cutoff == floor) {
        *cadence = state->publishedCadence;
        if (!result.fresh) cadence->ClearCurrent();
    }
    return result;
}
