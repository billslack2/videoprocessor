#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace VpFilmFi {
// The compositor may grant DXGI credits slightly slower than the monitor's
// VBlank clock. Measure backpressure on the render thread, independently of
// source eligibility, worker time, and the reported physical refresh rate.
class Cadence {
    static constexpr unsigned SlotsPerWindow=120;
    static constexpr double Limit=.0015;
    struct Window {
        unsigned slots=0,waits=0,first=0,last=0;
        int64_t origin=0;
        double sumOffsets=0,sumSlots=0;
    } window;
    struct Center {
        int64_t qpc=0;
        double slot=0;
    } prior;
    uint64_t generation=0,epoch=0;
    int64_t frequency=0,lastSubmit=0;
    double nominal=0,previousHz=0,measured=0,pace=0;

    unsigned lastWaits=0;
    double windowHz=0;
    void FinishWindow() {
        // Average the ordinal as well as the timestamp. A different subset
        // of a 2/3 draw pattern may block in each window. Counting just those
        // waits, or comparing only the endpoints, would bias the estimate.
        const auto w=window;
        lastWaits=w.waits;
        windowHz=0;
        window={};
        if(w.waits<20 || w.last-w.first<SlotsPerWindow/2) {
            prior={};
            previousHz=measured=0;
            return;
        }
        const Center current{w.origin+std::llround(w.sumOffsets/w.waits),w.sumSlots/w.waits};
        if(prior.qpc && current.qpc>prior.qpc) {
            const double hz=(SlotsPerWindow+current.slot-prior.slot)*frequency/(current.qpc-prior.qpc);
            windowHz=hz;
            // Two adjacent spans must agree. Missed slots, overload and
            // abrupt changes invalidate the fit instead of being clamped.
            if(std::abs(hz-nominal)<=nominal*Limit &&
               std::abs(hz-previousHz)<=nominal*.00015) {
                const double sample=(previousHz+hz)*.5;
                measured=measured>0 ? measured+.25*(sample-measured) : sample;
            } else measured=0;
            previousHz=std::abs(hz-nominal)<=nominal*Limit ? hz : 0;
        }
        prior=current;
    }
public:
    void Reset() { *this=Cadence{}; }
    unsigned WindowWaits() const { return lastWaits; }
    double WindowHz() const { return windowHz; }
    double MeasuredHz() const { return measured; }

    // Call before scheduling each FilmFI batch. Only the next tick spacing
    // changes. The existing PTS and the monitor clock remain independent.
    double Hz(double displayHz,uint64_t sourceGeneration,uint64_t outputEpoch) {
        if(!(displayHz>=47 && displayHz<=61)) {
            Reset();
            return displayHz;
        }
        if(generation!=sourceGeneration || epoch!=outputEpoch ||
           std::abs(displayHz-nominal)>displayHz*.00025) {
            Reset();
            generation=sourceGeneration;
            epoch=outputEpoch;
            nominal=displayHz;
        }
        // Faster service can drain to the normal preview reserve. Never
        // increase the requested output rate, or chase small timestamp noise.
        const bool slower=measured>=47 && measured>=displayHz*(1-Limit) &&
            measured<displayHz*(1-.000075);
        if(!slower && !pace)return displayHz;
        // The worker may already have projected the next packet's phases.
        // Slew by at most 75 ppm per input instead of jumping between clocks.
        const double step=displayHz*.000075;
        if(!pace)pace=displayHz;
        pace=(std::max)(pace-step,(std::min)(pace+step,slower ? measured : displayHz));
        pace=(std::max)(displayHz*(1-Limit),(std::min)(displayHz,pace));
        if(pace==displayHz)pace=0;
        return pace ? pace : displayHz;
    }

    // Once per successful present, including repeated outputs. Reset on
    // bypass/timeout, a failed present, or leaving the live FilmFI path.
    void Observe(int64_t readyQpc,int64_t submitQpc,int64_t qpcHz,double creditWaitMs) {
        if(!nominal || qpcHz<=0 || readyQpc<=0 || submitQpc<readyQpc ||
           (frequency && frequency!=qpcHz) || submitQpc<=lastSubmit || readyQpc<lastSubmit ||
           (lastSubmit && (submitQpc-lastSubmit)*nominal>3.*qpcHz)) {
            window={};
            prior={};
            frequency=lastSubmit=0;
            previousHz=measured=0;
            return;
        }
        frequency=qpcHz;
        lastSubmit=submitQpc;
        auto& w=window;
        // Immediate polls, preview holds and busy draws still consume an
        // ordinal. They cannot supply a timestamp for display backpressure.
        if(creditWaitMs>=1. && creditWaitMs*nominal<=1250. &&
           (submitQpc-readyQpc)*nominal<=.9*frequency) {
            if(!w.waits) { w.origin=readyQpc; w.first=w.slots; }
            ++w.waits;
            w.last=w.slots;
            w.sumOffsets+=static_cast<double>(readyQpc-w.origin);
            w.sumSlots+=w.slots;
        }
        if(++w.slots==SlotsPerWindow)FinishWindow();
    }
};
}
