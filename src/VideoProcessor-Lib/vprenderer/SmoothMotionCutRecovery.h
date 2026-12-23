#pragma once
#include "SmoothMotionStartup.h"
#include <SceneDetector.h>

// Render thread only. This addresses one missed scanout followed by a successful
// uncredited Present, not excess capture stock. No device queries, waits or pixels.
class SmoothMotionCutRecovery {
public:
    using Output=SmoothMotionStartup::Output;
    using Delay=SmoothMotionStartup::Delay;
    struct Context {
        Output output;
        uint64_t detector, format;
        int64_t cutoff, frequency;
        double inputHz, displayHz;
        bool Same(const Context& b) const {
            return output.Same(b.output) && detector==b.detector && format==b.format &&
                cutoff==b.cutoff && frequency==b.frequency &&
                PresentationConfig::MatchedSourceRate(inputHz,b.inputHz) &&
                PresentationConfig::MatchedSourceRate(displayHz,b.displayHz);
        }
    };
    struct Draw {
        uint64_t incoming, selected;
        uint32_t present, displayed;
        int64_t swapEnd;
        double pts;
        bool timeout;
    };
    enum class Result { None, Armed, Verified, Unverified };

    void Reset() { *this={}; }
    int64_t Frequency() const { return context.frequency; }
    bool Tracking() const { return last.present!=0; }
    bool AtCut(uint64_t incoming) const {
        return armed && cut && incoming==last.incoming &&
            (last.selected==cut || last.selected+1==cut);
    }
    bool Verifying() const { return verifying; }
    bool VerificationExpired(int64_t now) const {
        return verifying && now-applied>3*context.frequency;
    }
    // Never lower the normal capture floor. If the last capture needed for
    // admission has not arrived yet, require a recent contiguous tail and
    // half a refresh of margin ahead of the next normal slot.
    static bool RefillInTime(const Context& c,size_t queued,int64_t now,
                             int64_t tailCallback,bool canDequeue) {
        if (queued==c.output.reserve) return canDequeue;
        if (!queued || queued+1!=c.output.reserve || c.frequency<=0 ||
            tailCallback<=0 || now<=tailCallback || !SmoothMotionStartup::Rates(c.inputHz,c.displayHz))
            return false;
        const double untilNext=1./c.inputHz-(now-tailCallback)/double(c.frequency);
        return std::abs(untilNext)<=.5/c.displayHz;
    }
    uint64_t Cut() const { return cut; }
    double PhaseMs() const { return phase*1000./context.displayHz; }

    void Submitted(const Context& c,const Draw& d,const SceneDetectorResult& scene) {
        const auto pending=d.present-d.displayed;
        if (!c.output.chain || !c.output.monitor || !c.output.generation || !c.output.epoch ||
            c.output.reserve<2 || c.output.reserve>16 || c.frequency<=0 || c.cutoff<=0 || d.swapEnd<=c.cutoff ||
            !SmoothMotionStartup::Rates(c.inputHz,c.displayHz) ||
            !d.present || !d.displayed || pending>4 || !d.selected || d.selected+2!=d.incoming ||
            !std::isfinite(d.pts)) { Reset(); return; }
        // A skipped capture, profile switch, discontinuity or another trim destroys
        // the mapping between output PTS and scanout. Only our own omission is known.
        if (Tracking() && (!context.Same(c) || d.present!=last.present+1 ||
            d.swapEnd<=last.swapEnd || d.incoming<last.incoming || d.incoming>last.incoming+1 ||
            std::abs((d.pts-last.pts)*c.displayHz-(omitted ? 2. : 1.))>.03)) Reset();
        if (!Tracking()) context=c;
        omitted=false;
        if (d.timeout) {
            if (timeout || !baseline || d.swapEnd-baseline<c.frequency ||
                d.swapEnd-reference.screen>c.frequency/3 || lastPending!=3) {
                Reset(); return;
            }
            timeout=d.swapEnd;
        }
        if (timeout && !verifying && (d.swapEnd-timeout>30*c.frequency ||
            (pending!=4 && d.swapEnd-timeout>c.frequency/3))) { Reset(); return; }
        if (!timeout && pending!=3) baseline=0;
        last=d;
        lastPending=pending;
        receipts[d.present%receipts.size()]={d.swapEnd,d.selected,d.pts};
        // Confirmation arrives one input after the cut. Permit the third
        // blend of the last pre-cut or first post-cut picture only.
        if (cut && d.selected>cut) cut=0;
        if (armed && scene.safeBoundary && scene.hardCutConfirmed && scene.eventId &&
            scene.eventFramesBack==1 && scene.generation==c.detector &&
            scene.sourceSequence==d.incoming) cut=d.incoming-1;
    }

    Result Observe(int64_t now,const Delay& f,const DisplayCountersV1& counts) {
        const auto hz=context.frequency;
        if (!Tracking()) return Result::None;
        if (VerificationExpired(now)) return Invalidate();
        if (!counts.fresh || counts.error || counts.cutoff!=context.cutoff ||
            !counts.intervals || !f.source || f.mode!=3 || f.uncertainPhase || !f.Recent(now,hz/3) ||
            f.screen<=context.cutoff || f.swapEnd>f.screen ||
            !f.MatchesOutput(context.output.generation,context.output.epoch,
                context.output.revision,context.output.viewport,context.output.chain)) return Invalidate();
        if (lastScreen && (f.screen<lastScreen || f.screen-lastScreen>hz/2 ||
            f.flipChange>lastScreen)) return Invalidate();
        const Receipt* match=nullptr;
        for (const auto& r:receipts)
            if (r.swapEnd==f.swapEnd && r.selected==f.source && r.swapEnd) { match=&r; break; }
        // On entry a valid publication can predate every receipt in the ring.
        // Warm up without clearing newer submissions on every observer tick.
        if (!match) return !lastScreen && !timeout ? Result::None : Invalidate();
        if (!timeout) {
            if (lastPending!=3) return Result::None;
            if (!baseline || !DisplayEventsUnchanged(prior,counts) ||
                counts.dxgiHeld!=prior.dxgiHeld) baseline=f.screen;
            reference={f.screen,match->pts};
            prior=counts;
            lastScreen=f.screen;
            return Result::None;
        }
        // Match both counters to one incident. Allow observer batching across
        // the timeout, but no other holds, holes, repeats or presentation changes.
        if (prior.discarded!=counts.discarded || prior.repeated!=counts.repeated ||
            prior.gaps!=counts.gaps || counts.held-prior.held>1 ||
            counts.dxgiHeld-prior.dxgiHeld>1 || counts.displayed<prior.displayed)
            return Invalidate();
        if (f.screen==lastScreen) return Result::None;
        lastScreen=f.screen;
        if (f.swapEnd<=(verifying ? applied : timeout)) return Result::None;
        // A blend has a different phase within its selected capture on every draw.
        // Compare elapsed scanout with elapsed scheduled PTS, never raw source age.
        phase=((f.screen-reference.screen)/double(hz)-(match->pts-reference.pts))*context.displayHz;
        if (counts.held!=prior.held+1 || counts.dxgiHeld!=prior.dxgiHeld+1 ||
            lastPending!=(verifying ? 3u : 4u) || std::abs(phase-(verifying ? 0. : 1.))>.20) {
            if (armed || now-(verifying ? applied : timeout)>hz) return Invalidate();
            votes=0;
            return Result::None;
        }
        if (votes++==0) firstVote=f.screen;
        if (votes<4 || f.screen-firstVote<hz/2 || armed) return Result::None;
        if (verifying) { Reset(); return Result::Verified; }
        armed=true;
        return Result::Armed;
    }

    // At the normal third slot, with two successful submissions of this same
    // picture. The caller still owns the queue lock and the real reserved slot.
    bool CanRetire(const Context& c,int64_t now,uint64_t source,double skippedPts,
        double followingPts,size_t queued,bool successorReady) const {
        return AtCut(source) && context.Same(c) && lastPending==4 &&
            std::isfinite(skippedPts) && std::isfinite(followingPts) &&
            now>=lastScreen && now-lastScreen<=c.frequency/3 && now-timeout<=30*c.frequency &&
            successorReady && queued && queued+1>=c.output.reserve && queued<=c.output.reserve &&
            std::abs((skippedPts-last.pts)*c.displayHz-1.)<.03 &&
            skippedPts+1e-8<followingPts && followingPts-skippedPts<1./c.displayHz+1e-6;
    }
    void Retired(int64_t now) {
        applied=now;
        omitted=verifying=true;
        armed=false;
        cut=0;
        votes=0;
    }
private:
    Result Invalidate() {
        const bool failed=verifying;
        Reset();
        return failed ? Result::Unverified : Result::None;
    }
    struct Receipt { int64_t swapEnd; uint64_t selected; double pts; };
    struct Reference { int64_t screen; double pts; };
    Context context{};
    Draw last{};
    std::array<Receipt,32> receipts{};
    DisplayCountersV1 prior{};
    Reference reference{};
    int64_t baseline=0,timeout=0,lastScreen=0,firstVote=0,applied=0;
    uint64_t cut=0;
    uint32_t lastPending=0,votes=0;
    double phase=0;
    bool armed=false,verifying=false,omitted=false;
};
