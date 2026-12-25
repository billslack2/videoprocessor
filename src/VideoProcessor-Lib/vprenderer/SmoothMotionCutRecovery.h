#pragma once
#include "SmoothMotionStartup.h"
#include <SceneDetector.h>

// Render thread only. Recover one missed scanout, with or without a DXGI
// slot timeout. Never change capture stock. No device queries, waits or pixels.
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
        uint32_t refresh=0; // DXGI PresentRefreshCount paired with displayed
        double activeMs=0.;
        int64_t displayedSync=0; // QPC only when SyncRefreshCount matches PresentRefreshCount
    };
    enum class Result { None, Armed, Verified, Unverified };

    void Reset() { *this={}; }
    int64_t Frequency() const { return context.frequency; }
    bool Tracking() const { return last.present!=0; }
    bool UnseenStep() const { return !incident && cumulative>prior.dxgiHeld && last.refresh; }
    double StableMs() const { return stableSince && context.frequency ? 1000.*(lastScreen-stableSince)/context.frequency : 0.; }
    bool PendingHold() const { return incident && !verifying; }
    bool NewStep() const { return newStep; }
    uint32_t StepSpan() const { return stepSpan; }
    uint32_t CumulativeHolds() const { return cumulative; }
    bool Armed() const { return armed; }
    // Without a timeout there is no borrowed credit. Keep the reserved
    // slot for the next source instead of consuming another signal.
    bool KeepCredit() const { return creditedHold; }
    // A final vote can still arrive during the normal third-slot wait.
    // Only CanRetire authorizes the omission after checking that vote.
    bool AtCut(uint64_t incoming) const {
        return cut && incoming==last.incoming &&
            (last.selected==cut || last.selected+1==cut);
    }
    bool Verifying() const { return verifying; }
    bool VerificationExpired(int64_t now) const {
        return verifying && now-applied>3*context.frequency;
    }
    // The capture floor is unchanged. Admission still waits for a real
    // successor, regardless of this estimate for the last refill.
    struct Admission {
        double ageMs=0,incidentMs=0,refillMs=0,leadMs=0,step=0,next=0,phaseMs=0;
        double peakMs=0,requiredMs=0;
        uint32_t pending=0,reserve=0;
        size_t queued=0;
    };
    // Only a borderline queued cut may use measured work. Require the
    // entire recent receipt history, three pending flips and two intervals
    // of projected lead. Keep a quarter refresh beyond the slowest draw
    // and never budget less than a full interval plus that guard.
    double RequiredSeconds(const Context& c,double lead,Admission& sample) const {
        const double interval=1./c.displayHz;
        const double normal=1.5*interval;
        if (!armed || !creditedHold || !last.refresh || lastPending<3 ||
            c.output.reserve!=4 || lead<2*interval) return normal;
        double peak=0.;
        for (const auto& r:receipts) {
            if (!r.swapEnd || !(r.activeMs>0.) || !std::isfinite(r.activeMs)) return normal;
            peak=(std::max)(peak,r.activeMs);
        }
        sample.peakMs=peak;
        return (std::min)(normal,(std::max)(interval,peak*.001)+.25*interval);
    }
    const char* RefillBlock(const Context& c,size_t queued,int64_t now,int64_t tailCallback,
                            bool canDequeue,double skippedPts,Admission& sample) const {
        if (c.frequency<=0 || !SmoothMotionStartup::Rates(c.inputHz,c.displayHz)) return "rate";
        sample.pending=lastPending;
        sample.reserve=c.output.reserve;
        sample.queued=queued;
        sample.ageMs=1000.*(now-lastScreen)/c.frequency;
        sample.incidentMs=1000.*(now-incident)/c.frequency;
        sample.phaseMs=PhaseMs();
        sample.step=(skippedPts-last.pts)*c.displayHz;
        const double lead=skippedPts-lastPts-(now-lastScreen)/double(c.frequency);
        sample.leadMs=1000.*lead;
        double refill=0.;
        if (queued==c.output.reserve) {
            if (!canDequeue) return "dequeue";
        } else {
            if (!queued || queued+1!=c.output.reserve) return "stock";
            if (tailCallback<=0 || now<=tailCallback) return "tail_time";
            refill=1./c.inputHz-(now-tailCallback)/double(c.frequency);
            sample.refillMs=1000.*refill;
            if (refill<-.5/c.displayHz) return "refill_overdue";
        }
        if (!creditedHold) return refill<=.5/c.displayHz ? nullptr : "timeout_refill";
        // Never wait for refill. Only use current, independently confirmed evidence.
        if (!lastScreen) return "no_scanout";
        if (refill>1.5/c.displayHz) return "refill_late";
        const double required=RequiredSeconds(c,lead,sample);
        sample.requiredMs=1000.*required;
        return lead-(std::max)(0.,refill)>=required ? nullptr : "scanout_margin";
    }
    bool RefillInTime(const Context& c,size_t queued,int64_t now,int64_t tailCallback,
                      bool canDequeue,double skippedPts) const {
        Admission sample{};
        return !RefillBlock(c,queued,now,tailCallback,canDequeue,skippedPts,sample);
    }
    uint64_t Cut() const { return cut; }
    bool DarkBoundary() const { return cut && dark; }
    double PhaseMs() const { return phase*1000./context.displayHz; }

    void Submitted(const Context& c,const Draw& d,const SceneDetectorResult& scene) {
        confirmedSlot=0;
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
        // Only this film-to-60 tracker consumes aggregate DXGI evidence.
        // Several presents can complete between samples. The refresh count
        // belongs to the displayed ID, not the latest submitted ID. Exact
        // duplicates add nothing. Do not bridge a reset, discard or long gap.
        newStep=false;
        if (Tracking() && (d.refresh || last.refresh)) {
            const auto ids=d.displayed-last.displayed;
            const auto ticks=d.refresh-last.refresh;
            if (!d.refresh || !last.refresh || d.displayed<last.displayed || d.refresh<last.refresh ||
                ids>4 || ticks<ids || ticks>ids+1 || (!ids && ticks)) {
                Reset();
                context=c;
            } else if (ticks>ids) {
                ++cumulative;
                newStep=true;
                stepSpan=ids;
            }
        }
        omitted=false;
        if (d.timeout) {
            if (incident || !baseline || d.swapEnd-baseline<c.frequency ||
                d.swapEnd-reference.screen>c.frequency/3 || lastPending!=3) {
                Reset(); return;
            }
            incident=d.swapEnd;
        }
        if (incident && !verifying && (d.swapEnd-incident>30*c.frequency ||
            (!creditedHold && pending!=4 && d.swapEnd-incident>c.frequency/3))) { Reset(); return; }
        if (!incident && pending!=3) baseline=0;
        if (!Tracking()) started=d.swapEnd;
        last=d;
        lastPending=pending;
        receipts[d.present%receipts.size()]={d.swapEnd,d.selected,d.pts,d.activeMs};
        // Confirmation arrives one input after the cut. Permit the third
        // blend of the last pre-cut or first post-cut picture only.
        if (cut && d.selected>cut) cut=0;
        // The final display vote can arrive on this same submission. A
        // confirmed boundary expires normally and cannot be spent until armed.
        if ((armed || (creditedHold && votes && !verifying)) &&
            scene.safeBoundary && scene.eventId && scene.generation==c.detector &&
            scene.sourceSequence==d.incoming) {
            if (scene.hardCutConfirmed && scene.eventFramesBack==1) {
                cut=d.incoming-1;
                dark=false;
            } else if (creditedHold && !cut && scene.nearBlackEntry && !scene.eventFramesBack &&
                !scene.hardCutConfirmed && !scene.hardCutCandidate && scene.differenceEvaluated &&
                scene.averageLuma<=96 && scene.sampleCount && scene.changedSampleCount<=scene.sampleCount/5) {
                // A sparse fade into black is reported on the entry itself.
                // Local permission to shorten a blend, never a synthetic cut.
                cut=d.incoming;
                dark=true;
            }
        }
    }

    Result Observe(int64_t now,const Delay& f,const DisplayCountersV1& observed) {
        // Preserve the observer's per-present statistics for all other users.
        // Do not add the two counters together. Both can see the same hold.
        confirmedSlot=0;
        auto counts=observed;
        if (last.refresh) counts.dxgiHeld=cumulative;
        const auto hz=context.frequency;
        if (!Tracking()) return Result::None;
        if (VerificationExpired(now)) return Invalidate();
        if (!counts.fresh || counts.error || counts.cutoff!=context.cutoff ||
            !counts.intervals || !f.source || f.mode!=3 || f.uncertainPhase ||
            !f.Recent(now,(last.refresh || f.screen==lastScreen) ? hz/2 : hz/3) ||
            f.screen<=context.cutoff || f.swapEnd>f.screen ||
            !f.MatchesOutput(context.output.generation,context.output.epoch,
                context.output.revision,context.output.viewport,context.output.chain)) return Invalidate();
        if (lastScreen && (f.screen<lastScreen || f.screen-lastScreen>hz/2 ||
            f.flipChange>lastScreen)) return Invalidate();
        // At 59.94 Hz the twentieth slot is just beyond 1/3 s. Only corroborate
        // an already armed hold at a queued hard cut. This is not
        // another vote and cannot arm, extend or verify an incident.
        if (armed && creditedHold && !dark && cut && last.refresh && lastPending==3 &&
            counts.held==prior.held+1 && counts.dxgiHeld==prior.dxgiHeld+1 &&
            counts.gaps==prior.gaps && counts.discarded==prior.discarded && counts.repeated==prior.repeated &&
            counts.intervals>=prior.intervals && counts.displayed>=prior.displayed &&
            counts.dxgiIntervals>=prior.dxgiIntervals && ConfirmedTwentieth(now,f)) confirmedSlot=now;
        // A first delivery at the slot still goes through every normal
        // receipt, continuity, counter and phase check below.
        if (last.refresh && !f.Recent(now,hz/3) && !confirmedSlot) return Result::None;
        const Receipt* match=nullptr;
        for (const auto& r:receipts)
            if (r.swapEnd==f.swapEnd && r.selected==f.source && r.swapEnd) { match=&r; break; }
        // On entry a valid publication can predate every receipt in the ring.
        // Warm up without clearing newer submissions on every observer tick.
        if (!match) return !lastScreen && !incident ? Result::None : Invalidate();
        // A second distinct step can precede the first safe boundary.
        // Retain the original baseline only if ETW already confirmed the
        // first step and all submission receipts passed. Measure the next
        // step independently. Never accept a single two-refresh jump.
        if (last.refresh && creditedHold && votes && !verifying && !paired && !residual && !reanchored &&
            counts.dxgiHeld-prior.dxgiHeld==2 && counts.held-prior.held>=1 &&
            counts.held-prior.held<=2 && std::abs(phase-1.)<=.20 && now-incident<=2*hz) {
            original=reference;
            reference={lastScreen,lastPts};
            ++prior.held;
            ++prior.dxgiHeld;
            paired=true;
            armed=false;
            votes=0;
            cut=0;
            phase=0;
        }
        if (lastScreen && (prior.discarded!=counts.discarded || prior.repeated!=counts.repeated ||
            prior.gaps!=counts.gaps || counts.held-prior.held>1 || counts.dxgiHeld-prior.dxgiHeld>1 ||
            counts.displayed<prior.displayed || counts.intervals<prior.intervals ||
            counts.dxgiIntervals<prior.dxgiIntervals)) return Invalidate();

        // DXGI can report the missed refresh before the corresponding ETW
        // publication. Keep both pre-hold counters until they agree.
        if (!incident && lastScreen && (counts.held!=prior.held || counts.dxgiHeld!=prior.dxgiHeld)) {
            // With raw DXGI feedback require half a second of continuous
            // ETW history plus a second of uninterrupted submission receipts.
            if (!stableSince || (lastScreen-stableSince<hz &&
                (!last.refresh || lastScreen-stableSince<hz/2 || !started || now-started<hz)))
                return Invalidate();
            incident=now;
            creditedHold=true;
        }
        // Re-reading a publication grants no vote. A new sample and actual
        // verification still require feedback no older than a third of a second.
        if (f.screen==lastScreen) return match->pts==lastPts ? Result::None : Invalidate();
        if (lastScreen && match->pts<=lastPts) return Invalidate();
        lastScreen=f.screen;
        lastPts=match->pts;
        // A blend has a different phase within its selected capture on every draw.
        // Compare elapsed scanout with elapsed scheduled PTS, never raw source age.
        phase=reference.screen ?
            ((f.screen-reference.screen)/double(hz)-(match->pts-reference.pts))*context.displayHz : 0.;
        if (!incident) {
            if (!stableSince || std::abs(phase)>.20) stableSince=f.screen;
            // Bound immediate follow-ups to one until another full second
            // of continuous normal scanout has established a fresh baseline.
            if (reanchored && f.screen-stableSince>=hz) reanchored=false;
            if (lastPending==3 && !baseline) baseline=f.screen;
            reference={f.screen,match->pts};
            prior=counts;
            return Result::None;
        }
        if ((verifying && f.swapEnd<=applied) ||
            (!verifying && !creditedHold && f.swapEnd<=incident)) return Result::None;
        // DXGI can be several publications ahead of ETW. Keep the nearest
        // proven pre-hold PTS so its receipts cannot age out while catching up.
        if (creditedHold && !verifying && !votes && counts.held==prior.held && std::abs(phase)<=.20)
            reference={f.screen,match->pts};
        const bool aligned=std::abs(phase-(verifying ? 0. : 1.))<=.20;
        if (counts.held!=prior.held+1 || counts.dxgiHeld!=prior.dxgiHeld+1 ||
            (!creditedHold && lastPending!=(verifying ? 3u : 4u)) || !aligned) {
            if (armed || (creditedHold && votes) || now-(verifying ? applied : incident)>hz)
                return Invalidate();
            votes=0;
            return Result::None;
        }
        if (creditedHold && !verifying && !votes && !residual && !QueuedBeforeScanout(*match)) return Invalidate();
        if (confirmedSlot) return Result::None;
        if (votes++==0) firstVote=f.screen;
        // A cut can arrive about half a second after a hold. The observer
        // already lags by ~250 ms. Require three distinct, sustained samples
        // for a queued hold. Keep the longer timeout and verification windows.
        const bool queued=creditedHold && !verifying;
        if (armed || votes<(queued ? 3u : 4u) || f.screen-firstVote<(queued ? 3*hz/20 : hz/2))
            return Result::None;
        if (verifying) {
            if (!paired) {
                // Four distinct post-trim observations over at least half a second
                // confirm alignment. A second DXGI step can arrive on the very
                // next submission, before ETW publishes it. Keep the measured
                // origin and the continuous receipt history, never the old vote.
                if (creditedHold && last.refresh && !residual && !reanchored) {
                    prior=counts;
                    reference={f.screen,match->pts};
                    stableSince=firstVote;
                    reanchored=true;
                    baseline=incident=firstVote=applied=0;
                    cut=votes=0;
                    phase=0.;
                    creditedHold=dark=armed=verifying=false;
                } else Reset();
                return Result::Verified;
            }
            // First correction returned to the intermediate baseline.
            // Require fresh votes and a different cut for the remainder.
            reference=original;
            phase=((f.screen-reference.screen)/double(hz)-(match->pts-reference.pts))*context.displayHz;
            if (std::abs(phase-1.)>.20 || now-incident>30*hz) return Invalidate();
            paired=false;
            residual=true;
            verifying=false;
            votes=0;
            applied=0;
            return Result::Verified;
        }
        armed=true;
        return Result::Armed;
    }

    // At the normal third slot, with two successful submissions of this same
    // picture. The caller still owns the queue lock and the real reserved slot.
    const char* RetirementBlock(const Context& c,int64_t now,uint64_t source,double skippedPts,
                                double followingPts,size_t queued,bool successorReady) const {
        if (!armed) return "votes";
        if (creditedHold && last.refresh && cumulative-prior.dxgiHeld!=1) return "hold_count";
        if (!AtCut(source)) return "boundary";
        if (!context.Same(c)) return "context_change";
        if (creditedHold ? lastPending<2 : lastPending!=4) return "pending_flips";
        if (!std::isfinite(skippedPts) || !std::isfinite(followingPts)) return "invalid_pts";
        if (now<lastScreen) return "future_feedback";
        if (now-lastScreen>c.frequency/3 &&
            (!confirmedSlot || now<confirmedSlot || now-confirmedSlot>c.frequency/4000 ||
             !TwentiethSlot(now,lastScreen))) return "feedback_age";
        if (now-incident>30*c.frequency) return "expired";
        if (!successorReady) return "successor";
        if (!queued || queued+1<c.output.reserve || queued>c.output.reserve) return "queue_depth";
        if (!(std::abs((skippedPts-last.pts)*c.displayHz-1.)<.03)) return "pts_step";
        if (!(skippedPts+1e-8<followingPts)) return "next_already_due";
        if (!(followingPts-skippedPts<1./c.displayHz+1e-6)) return "next_too_far";
        return nullptr;
    }
    bool CanRetire(const Context& c,int64_t now,uint64_t source,double skippedPts,
                   double followingPts,size_t queued,bool successorReady) const {
        return !RetirementBlock(c,now,source,skippedPts,followingPts,queued,successorReady);
    }
    void Retired(int64_t now) {
        applied=now;
        omitted=verifying=true;
        armed=false;
        cut=0;
        votes=0;
    }
private:
    // For the third blend with three flips pending, the last submitted ID
    // is 22 past the feedback receipt. DXGI must confirm the 19th scanout
    // and admission must fall on the 20th. Allow 250 us of QPC jitter at
    // each edge, never a whole additional refresh or a slower display.
    bool TwentiethSlot(int64_t now,int64_t screen) const {
        const double hz=context.displayHz;
        return hz>=59.9 && hz<=60.1 &&
            std::abs((now-screen)/double(context.frequency)-20./hz)<=.00025;
    }
    bool ConfirmedTwentieth(int64_t now,const Delay& f) const {
        if (!TwentiethSlot(now,f.screen) || last.present<=22 || last.displayedSync<=f.screen ||
            last.displayedSync>last.swapEnd || last.swapEnd>now) return false;
        const auto& receipt=receipts[(last.present-22)%receipts.size()];
        if (receipt.swapEnd!=f.swapEnd || receipt.selected!=f.source) return false;
        // A batch arriving during the slot wait may advance the last accepted
        // receipt by at most one film picture's worth of output (1-3 draws).
        // Require the same number of elapsed scanouts and scheduled draws.
        const double hz=context.displayHz;
        if (f.screen==lastScreen) {
            if (receipt.pts!=lastPts) return false;
        } else {
            const double draws=(receipt.pts-lastPts)*hz;
            const double nearest=std::round(draws);
            if (!(nearest>=1 && nearest<=3 && std::abs(draws-nearest)<.03 &&
                std::abs((f.screen-lastScreen)/double(context.frequency)-nearest/hz)<=.00025)) return false;
        }
        return std::abs((last.pts-receipt.pts)*hz-22.)<.03 &&
            std::abs((last.displayedSync-f.screen)/double(context.frequency)-19./hz)<=.00025;
    }
    int64_t confirmedSlot=0;
    Result Invalidate() {
        const bool failed=verifying;
        Reset();
        return failed ? Result::Unverified : Result::None;
    }
    struct Receipt { int64_t swapEnd; uint64_t selected; double pts,activeMs; };
    struct Reference { int64_t screen; double pts; };
    // No timeout means there is no uncredited submission to identify.
    // Require positive submission lead for every draw. With a directly
    // observed DXGI step accept up to one marginal receipt in the span.
    // Only the subsequent sustained ETW phase and fresh refill can spend it.
    bool QueuedBeforeScanout(const Receipt& end) const {
        const double hz=context.displayHz;
        const auto expected=std::llround((end.pts-reference.pts)*hz);
        int64_t found=0;
        unsigned marginal=0;
        for (const auto& r:receipts) {
            if (!r.swapEnd || r.pts<=reference.pts || r.pts>end.pts) continue;
            const double lead=(r.pts-reference.pts) - (r.swapEnd-reference.screen)/double(context.frequency);
            if (lead*hz<.25 && (!last.refresh || lead*hz<.125 || ++marginal>1)) return false;
            ++found;
        }
        return expected>0 && found==expected;
    }
    Context context{};
    Draw last{};
    // At 60 Hz a 1/3 s publication age, four pending flips and a
    // 1/2 s gap to the previous publication can span 54 submissions.
    // Retain identities and times only, never pictures or flip credits.
    std::array<Receipt,64> receipts{};
    DisplayCountersV1 prior{};
    Reference reference{},original{};
    bool paired=false,residual=false,reanchored=false;
    int64_t started=0,baseline=0,stableSince=0,incident=0,lastScreen=0,firstVote=0,applied=0;
    uint64_t cut=0;
    uint32_t lastPending=0,votes=0;
    double phase=0,lastPts=0;
    uint32_t cumulative=0,stepSpan=0;
    bool newStep=false;
    bool creditedHold=false, dark=false;
    bool armed=false,verifying=false,omitted=false;
};
