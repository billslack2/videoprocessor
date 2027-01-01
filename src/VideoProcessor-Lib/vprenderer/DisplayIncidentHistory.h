#pragma once
#include "PassiveDisplayStatistics.h"

// Called only for observer-matched presentations, in submission order.
// Retain a small neighborhood of the 512-slot correlation queue, not pixels.
namespace PassiveDisplayStatistics {
class DisplayIncidentHistory final : public MatchListener {
public:
    struct Frame {
        OutputIntent intent{};
        int64_t screen=0, packet=0, previousScreen=0, previousSubmit=0;
        double totalMs=0;
        uint32_t mode=0, priorMode=0, cycles=0;
        bool discarded=false;
        PassiveDisplayProtocol::VSyncDpc dpc{};
    };
    struct Incident {
        uint64_t source=0, priorSource=0, gaps=0, suppressed=0;
        int64_t start=0, frequency=0;
        uint32_t held=0;
        uint64_t skipped=0;
        bool discarded=false, reused=false;
        int64_t interveningDpcs=-1, dpcFrameDelta=-1;
        uint32_t intermediateScan=0;
    };
    struct Sink {
        virtual void Write(const Incident&, const Frame&, int relative) noexcept=0;
    protected:
        ~Sink()=default;
    };
    explicit DisplayIncidentHistory(Sink& output) : sink(output) {}
    void Matched(const OutputIntent& i, const PassiveDisplayProtocol::Message& e,
        int64_t frequency, const DisplayCountersV2& counts, uint32_t cycles,
        uint64_t pairedSource, const DisplayDelay& delay) noexcept override {
        if (frequency<=0 || !i.source) { Clear(); return; }
        if (size) {
            const auto& prior=frames[(cursor+Before-1)%Before].intent;
            if (prior.generation!=i.generation || prior.outputEpoch!=i.outputEpoch ||
                prior.swapchain!=i.swapchain || prior.threadId!=i.threadId ||
                prior.screenSourceId!=i.screenSourceId || cutoff!=counts.cutoff ||
                gaps!=counts.gaps || prior.start>=i.start || hz!=frequency)
                Clear();
        }
        cutoff=counts.cutoff;
        gaps=counts.gaps;
        hz=frequency;
        const bool discard=e.disposition==2;
        const int64_t screen=discard ? 0 : static_cast<int64_t>(e.screen);
        const int64_t packet=e.packetEnd>=e.start && e.packetEnd<=uint64_t(INT64_MAX) &&
            (discard || e.packetEnd<=e.screen) ? static_cast<int64_t>(e.packetEnd) : 0;
        const Frame row{i,screen,packet,previousScreen,previousSubmit,delay.totalMs,
            e.mode,previousMode,cycles,discard,
            !discard && !e.flags && e.screenSourceId==i.screenSourceId &&
                i.screenSourceId!=UINT32_MAX ? e.dpc : PassiveDisplayProtocol::VSyncDpc{}};
        const bool reused=!discard && !i.plannedRepeat &&
            (i.repeat || (pairedSource && i.source==pairedSource));
        const bool planned=pairedSource && i.timing.plannedDrop==pairedSource+1 &&
            i.source==pairedSource+2;
        const uint64_t skipped=pairedSource && i.source>pairedSource+1 && !planned ?
            i.source-pairedSource-1 : 0;
        const uint32_t held=cycles>1 ? cycles-1 : 0;
        if (discard || held || reused || skipped) {
            if (i.start>=nextReport && !following) {
                incident={i.source,pairedSource,gaps,suppressed,i.start,frequency,held,skipped,discard,reused};
                if (held && size && pairedSource)
                    DescribeDpcs(incident,frames[(cursor+Before-1)%Before],row);
                suppressed=0;
                nextReport=i.start+5*frequency;
                for (size_t n=size;n>0;--n)
                    sink.Write(incident,frames[(cursor+Before-n)%Before],-static_cast<int>(n));
                sink.Write(incident,row,0);
                following=After;
            } else {
                ++suppressed;
                Follow(row);
            }
        } else Follow(row);
        frames[cursor]=row;
        cursor=(cursor+1)%Before;
        if (size<Before) ++size;
        previousSubmit=i.start;
        if (screen) { previousScreen=screen; previousMode=e.mode; }
    }
private:
    static constexpr size_t Before=6;
    static constexpr int After=4;
    Sink& sink;
    std::array<Frame,Before> frames{};
    Incident incident{};
    size_t size=0, cursor=0;
    int following=0;
    int64_t previousScreen=0, previousSubmit=0, cutoff=0, hz=0, nextReport=0;
    uint64_t gaps=0, suppressed=0;
    uint32_t previousMode=0;
    // Diagnostic only. An intervening ETW report can corroborate a hold.
    // Zero reports cannot establish what the monitor physically scanned.
    static void DescribeDpcs(Incident& event, const Frame& a, const Frame& b) noexcept {
        const auto& x=a.dpc;
        const auto& y=b.dpc;
        if (a.mode!=3 || b.mode!=3 || !a.screen || a.screen!=b.previousScreen ||
            a.intent.source!=event.priorSource || !x.stream || x.stream!=y.stream ||
            y.ordinal<=x.ordinal || y.prior>=uint64_t(b.screen)) return;
        const auto between=y.ordinal-x.ordinal-1;
        if (between ? y.prior<=uint64_t(a.screen) : y.prior!=uint64_t(a.screen)) return;
        event.interveningDpcs=between;
        event.dpcFrameDelta=uint32_t(y.frame-x.frame);
        if (between==1 && !(y.stream&1)) event.intermediateScan=y.priorScan;
    }
    void Clear() noexcept {
        size=cursor=0;
        previousScreen=previousSubmit=0;
        previousMode=0;
        following=0;
    }
    void Follow(const Frame& row) noexcept {
        if (following) {
            sink.Write(incident,row,After-following+1);
            --following;
        }
    }
};
}
