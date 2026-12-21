#pragma once
#include "PassiveDisplayStatistics.h"

// Only the observer owns the estimator. Publish a read-only window with
// exactly the matched sample it describes. No rendering deadlines here.
// A forecast belongs to the next matched step, never to a later, better fit.
namespace PassiveDisplayStatistics {
struct PhaseWindow {
    static constexpr double EntryFrames=0.525;
    int64_t id=0, screen=0, entry=0;
    double targetMs=0, projectedFrames=0;
};

class PhaseForecast {
public:
    enum class Kind { None, Forecast, Outcome, Cancel, Expired };
    struct Report {
        Kind kind=Kind::None;
        const char* reason="";
        int64_t id=0, issued=0, half=0, gate=0, actual=0, crossed=0;
        int64_t entry=0, entered=0;
        int direction=0, observed=0; // +1 drop, -1 repeat
        bool planned=false;
        double periodMs=0, captureHz=0, displayHz=0, slope=0, evidence=0;
        double phaseMs=0, targetMs=0, inputPhaseMs=0, submitLeadMs=0, packetLeadMs=-1;
        uint32_t depth=0, slots=0;
    };

    PhaseWindow Window(const DisplayDelay& d, const DisplayCountersV2& c, int64_t hz) const noexcept {
        if (!pending.id || hz<=0 || hz!=frequency || last!=d.screen || last<pending.issued ||
            !d.progress.paired || !d.progress.tracked || source!=d.source ||
            !c.fresh || c.error || c.cutoff!=cutoff || c.gaps!=gaps || d.mode!=3 ||
            d.generation!=generation || d.epoch!=epoch || d.chain!=chain) return {};
        const double elapsed=static_cast<double>(last-pending.issued)/hz;
        const double projected=(pending.phaseMs+pending.slope*elapsed)/pending.periodMs;
        return {pending.id,last,pending.entry,pending.targetMs,projected};
    }

    Report Observe(const OutputIntent& i, const PassiveDisplayProtocol::Message& e,
        int64_t hz, const DisplayCountersV2& counts, uint32_t cycles, uint64_t prior,
        const DisplayDelay& d, int64_t now) noexcept {
        const auto at=static_cast<int64_t>(e.screen);
        if (e.disposition==2) return End(Kind::Cancel,"discard");
        if (hz<=0 || !i.trackSources || !i.perRefresh || e.mode!=3 || !prior ||
            !cycles || !i.source || i.source<prior || at<=0 || i.capture<0 ||
            i.clock.ticksPerSecond<=0 || !(i.hz>=10 && i.hz<=500))
            return End(Kind::Cancel,"unpaired");
        if (last && (at<=last || hz!=frequency || ticks!=i.clock.ticksPerSecond ||
            counts.gaps!=gaps || counts.cutoff!=cutoff || generation!=i.generation ||
            epoch!=i.outputEpoch || chain!=i.swapchain || display!=i.screenSourceId ||
            source!=prior || !PresentationConfig::MatchedSourceRate(rate,i.hz)))
            return End(Kind::Cancel,"discontinuity");

        const auto advance=i.source-prior;
        if (cycles!=1 || advance!=1) {
            const bool single=(cycles==1 && (advance==0 || advance==2)) ||
                (cycles==2 && advance==1);
            const bool planned=(advance==0 && i.repeat && i.plannedRepeat) ||
                (advance==2 && i.timing.plannedDrop==prior+1);
            const char* reason=!single ? "compound" : (cycles==2 ? "hold" :
                (advance==0 ? "reuse" : "skip"));
            Report r=End(Kind::Outcome,reason);
            r.actual=at;
            r.observed=single ? (advance==2 ? 1 : -1) : 0;
            r.planned=single && planned;
            // A delayed ETW batch may already contain this event at issue time.
            if (r.id && r.issued>=at) { r.reason="already_displayed"; r.kind=Kind::Cancel; }
            return r;
        }
        if (!(i.timing.referenceMs>0 && d.screen==at && d.totalMs>0) ||
            (last && (std::abs(target-i.timing.referenceMs)>0.01 ||
                i.capture<=lastCapture ||
                std::abs((i.capture-lastCapture)*i.hz/ticks-1)>0.08)))
            return End(Kind::Cancel,"clock_or_target");

        const double phase=d.totalMs-i.timing.referenceMs;
        if (!last) {
            frequency=hz; ticks=i.clock.ticksPerSecond; rate=i.hz;
            gaps=counts.gaps; cutoff=counts.cutoff; generation=i.generation;
            epoch=i.outputEpoch; chain=i.swapchain; display=i.screenSourceId;
            target=i.timing.referenceMs;
        }
        last=at; lastCapture=i.capture; source=i.source;
        // Keep continuity, but do not use a displaced middle tick to
        // certify a crossing or bias a clock fit.
        if (d.uncertainPhase) return {};
        if (pending.id) {
            if (!pending.entered && pending.direction*phase>=pending.periodMs*PhaseWindow::EntryFrames)
                pending.entered=at;
            if (!pending.crossed && pending.direction*phase>=
                pending.periodMs*PresentationConfig::SceneCorrectionFrames)
                pending.crossed=at;
            if (at-pending.gate>60*hz) return End(Kind::Expired,"no_step");
            return {};
        }

        // Fit elapsed input and refresh periods between two block means.
        // Two-second means suppress interrupt jitter. Rotate the early block
        // on long sessions so a slow clock change isn't hidden indefinitely.
        if (!block.count) block.start=at;
        block.Add(i,at,phase);
        if (at-block.start<2*hz) return {};
        const auto tail=block.Mean();
        block={};
        if (!anchor.screen || tail.screen-anchor.screen>120.0*hz) {
            anchor=tail;
            return {};
        }
        const double seconds=(tail.screen-anchor.screen)/hz;
        if (seconds<15 || now<at || now-at>hz/2) return {};
        const double intervals=tail.source-anchor.source;
        const double captureSeconds=(tail.capture-anchor.capture)/ticks;
        if (intervals<=0 || captureSeconds<=0) return {};
        const double screenHz=intervals/seconds;
        const double inputHz=intervals/captureSeconds;
        if (!PresentationConfig::MatchedSourceRate(rate,screenHz) ||
            !PresentationConfig::MatchedCaptureRate(inputHz,screenHz)) return {};
        const double period=1000.0/screenHz;
        const double slope=(seconds-captureSeconds)*1000/seconds;
        // Independent consistency check against the converted delay pair.
        if (std::abs(slope)<0.002 ||
            std::abs((tail.phase-anchor.phase)-slope*seconds)>0.25) return {};
        const int direction=slope>0 ? 1 : -1;
        const double projected=tail.phase+slope*((now-tail.screen)/hz);
        const double half=(direction*0.5*period-projected)/slope;
        const double gate=(direction*PresentationConfig::SceneCorrectionFrames*period-projected)/slope;
        if (!(half>=2 && half<=300 && gate>half && gate<=600)) return {};
        pending.kind=Kind::Forecast;
        pending.reason="phase";
        pending.id=at; pending.issued=now;
        pending.half=now+static_cast<int64_t>(half*hz);
        const double entry=(direction*PhaseWindow::EntryFrames*period-projected)/slope;
        pending.entry=now+static_cast<int64_t>(entry*hz);
        pending.gate=now+static_cast<int64_t>(gate*hz);
        pending.direction=direction; pending.periodMs=period;
        pending.captureHz=inputHz; pending.displayHz=screenHz;
        pending.slope=slope; pending.evidence=seconds;
        pending.phaseMs=projected; pending.targetMs=target;
        pending.inputPhaseMs=std::fmod(d.totalMs,period);
        pending.submitLeadMs=(at-i.start)*1000.0/hz;
        if (e.packetEnd>=e.start && e.packetEnd<=e.screen)
            pending.packetLeadMs=(at-static_cast<int64_t>(e.packetEnd))*1000.0/hz;
        pending.depth=i.timing.depth; pending.slots=i.timing.slots;
        return pending;
    }
private:
    struct Point { double screen=0,capture=0,source=0,phase=0; };
    struct Block {
        Point sum{};
        int64_t start=0;
        int count=0;
        void Add(const OutputIntent& i,int64_t at,double phase) noexcept {
            ++count;
            sum.screen+=static_cast<double>(at);
            sum.capture+=static_cast<double>(i.capture);
            sum.source+=static_cast<double>(i.source);
            sum.phase+=phase;
        }
        Point Mean() const noexcept {
            return {sum.screen/count,sum.capture/count,sum.source/count,sum.phase/count};
        }
    };
    Report End(Kind kind,const char* reason) noexcept {
        auto r=pending;
        if (r.id || kind==Kind::Outcome) { r.kind=kind; r.reason=reason; }
        *this=PhaseForecast{};
        return r;
    }
    Block block{};
    Point anchor{};
    Report pending{};
    int64_t frequency=0,ticks=0,last=0,lastCapture=0,cutoff=0;
    uint64_t source=0,gaps=0,generation=0,epoch=0;
    uintptr_t chain=0;
    uint32_t display=0;
    double target=0,rate=0;
};
}
