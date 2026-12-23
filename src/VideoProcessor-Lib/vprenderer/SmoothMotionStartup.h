#pragma once
#include "StartupFlipRecovery.h"
#include <array>
#include <bitset>

// Live delay experiment for progressive film on a 60 Hz output. All state belongs
// to the render thread. The existing matched-rate policy never consumes this
// evidence. One correction costs a generated refresh, never a captured source.
class SmoothMotionStartup {
public:
    // The waitable chain can return all three credits together. Dispatching
    // every insert at once puts their display waits ahead of the next source's
    // HDR histogram readback. Space the start of actual draws by display time.
    // Keep phase separate from the minimum spacing between starts. Otherwise
    // every slow draw moves the entire timeline later, accumulating FIFO age.
    // Allow a third of a refresh for new-source preprocessing vs cached draws.
    // A failed or intentionally omitted draw never consumes a clock tick.
    class DrawClock {
        int64_t step=0,next=0,firstAllowed=0;
        uint64_t generation=0,epoch=0;
    public:
        void Begin(bool enabled,uint64_t sourceGeneration,uint64_t outputEpoch,double hz) {
            const int64_t interval=enabled && hz>=59. && hz<=61. ? std::llround(1.e9/hz) : 0;
            if (!interval || generation!=sourceGeneration || epoch!=outputEpoch ||
                std::abs(step-interval)>30000) Reset();
            step=interval;
            generation=sourceGeneration;
            epoch=outputEpoch;
        }
        int64_t Due(bool newSource=false) const {
            if (!next) return 0;
            return (std::max)(firstAllowed,next-(newSource ? step/3 : 0));
        }
        void Submitted(int64_t began) {
            if (!step) return;
            if (!next || began-next>4*step) next=began;
            next+=step;
            firstAllowed=began+step-step/3;
        }
        void Reset() {next=firstAllowed=0;}
    };
    using Submission = StartupFlipRecovery::Submission;
    using Delay = StartupFlipRecovery::Delay;
    using Output = StartupFlipRecovery::Output;
    // The observer publishes about every 100 ms. On a 2/3 cadence the
    // latest display can always be an insert. Retain the first real scanout
    // only while later displays still belong to exactly that picture.
    class FirstDisplay {
        Delay first{};
    public:
        void Record(const Delay& d,bool inserted,unsigned cycles) {
            if (d.mode!=3 || !d.source || !d.screen || d.uncertainPhase || cycles!=1)
                first={};
            else if (!inserted) first=d;
            else if (!Matches(d)) first={};
        }
        bool Matches(const Delay& d) const {
            return first.screen && first.screen<=d.screen && first.source==d.source &&
                d.mode==3 && !d.uncertainPhase && first.MatchesOutput(d.generation,d.epoch,d.revision,d.viewport,d.chain);
        }
        const Delay& Get() const { return first; }
    };

    enum class Result { Waiting, Measuring, Candidate, Verified, Unverified, Expired };
    struct Receipt {
        uint64_t selected=0;
        int64_t swapEnd=0, callback=0, dequeue=0;
        double historyMs=0;
        size_t depth=0;
        unsigned buffered=2;
    };
    static bool Rates(double input, double output) {
        using PresentationConfig::MatchedSourceRate;
        // Windows reports 59.951 on the desktop used for the 59.94 trial.
        return (MatchedSourceRate(24000./1001,input) || MatchedSourceRate(24.,input)) &&
               (MatchedSourceRate(60000./1001,output) || MatchedSourceRate(60.,output));
    }
    static double History(int64_t incoming,int64_t selected,int64_t ticks) {
        return ticks>0 && selected>=0 && incoming>selected ?
            (incoming-selected)*1000./ticks : 0.;
    }
    bool Stop() {
        if (!start) return false;
        *this=SmoothMotionStartup{};
        return true;
    }
    bool Opening(int64_t ticket) const { return ticket>start; }
    bool Closed() const { return done; }
    bool Watching(int64_t ticket) const { return ticket>0 && ticket>=start && (ticket>start || !done); }
    unsigned Steps() const { return steps; }
    double TargetMs() const { return target; }
    double TotalMs() const { return observed; }
    double QueueMs() const { return queued; }
    bool Selected(uint64_t source) const { return source && source==selectedForStep; }
    bool Pending(uint64_t source) const { return source && source==pending; }

    Result Observe(int64_t ticket,const Submission& s,const Receipt& r,
        const Delay& f,const DisplayCountersV1& counts,int64_t stats=0,bool ongoing=true)
    {
        auto previousRequest=pending;
        if (!stats) stats=ticket;
        pending=0;
        if (!Watching(ticket) || s.frequency<=0 || s.now<ticket) return Result::Waiting;
        if (ticket>start) {
            *this=SmoothMotionStartup{};
            start=ticket;
            cutoff=stats;
            activated=s.now;
            clockHz=s.frequency;
            bound=s.output;
            input=s.captureHz;
            output=s.displayHz;
        }
        // A stats reset may invalidate evidence, but cannot open a live
        // session or give an ineffective correction another attempt.
        if (stats!=cutoff) {
            if (stats<cutoff || stats>s.now) return Result::Waiting;
            cutoff=stats;
            ClearEvidence();
            previousRequest=0;
        }
        if (!ongoing && s.now-activated>=20*clockHz) {
            done=true;
            return verifying ? Result::Unverified : Result::Expired;
        }
        // Never transfer a measurement to another output. Reacquire there
        // from scratch. A profile/viewport change alone grants no new steps.
        if (clockHz!=s.frequency || bound.generation!=s.output.generation ||
            !PresentationConfig::MatchedSourceRate(input,s.captureHz) ||
            !PresentationConfig::MatchedSourceRate(output,s.displayHz)) {
            const bool inconclusive=verifying;
            Stop();
            return inconclusive ? Result::Unverified : Result::Expired;
        }
        if (!bound.Same(s.output) || (verifying && s.now-afterStep>=5*clockHz)) {
            const bool inconclusive=verifying;
            if (steps) locked=true;
            verifying=false;
            bound=s.output;
            seen=0;
            ClearEvidence();
            return inconclusive ? Result::Unverified : Result::Expired;
        }
        if (steps && !verifying && s.now-afterStep>=20*clockHz) locked=true;
        if (!s.eligible || !Rates(input,output) || s.slots!=3 || !bound.monitor || !bound.chain ||
            !bound.generation || !bound.epoch || bound.reserve<2 || bound.reserve>16 ||
            r.swapEnd!=s.now || !r.selected || !r.buffered || r.buffered>4 ||
            s.source<=r.buffered || r.selected!=s.source-r.buffered ||
            r.callback<=0 || r.callback>=r.dequeue || r.dequeue>s.now ||
            r.depth!=s.depth || r.depth+1<bound.reserve || r.depth>bound.reserve+1 ||
            !(std::abs(r.historyMs*input/1000.-r.buffered)<0.025)) {
            ClearEvidence();
            return Result::Waiting;
        }
        if (last && last+1!=s.source) ClearEvidence();
        last=s.source;
        selectedForStep=r.selected;
        receipts[r.selected%receipts.size()]=r;
        const double period=1000./input, refresh=1000./output;
        const double base=(bound.reserve-1)*period; // depth AFTER removal
        const double nowQueue=(r.dequeue-r.callback)*1000./s.frequency;
        const bool stock=Excess(r.depth,nowQueue-base,period,refresh);
        // Callback jitter near the fourth arrival alternates depth between
        // three and four. Require real extra stock on at least half of the
        // last second, as well as sustained lateness on every source.
        if (!stock) { stockSince=0; full.reset(); }
        else {
            if (!stockSince) stockSince=s.now;
            full<<=1;
            full[0]=r.depth>=bound.reserve;
        }

        // Publications can be batched, missing, or end on an inserted draw.
        // Match the exact first successful swap, not any repeat of its source.
        if (!counts.fresh || counts.error || counts.cutoff!=cutoff || !counts.intervals ||
            !f.Recent(s.now,s.frequency/3) || f.screen<=cutoff || f.screen<activated || f.mode!=3 || f.uncertainPhase ||
            !f.MatchesOutput(bound.generation,bound.epoch,bound.revision,bound.viewport,bound.chain)) {
            ResetWindow();
            return Result::Waiting;
        }
        if (votes && (!DisplayEventsUnchanged(prior,counts) || counts.displayed<prior.displayed ||
            f.screen-lastVote>s.frequency || f.screen<lastVote)) ResetWindow();
        if (!f.source || f.source>=r.selected || f.source<=seen || f.swapEnd<=afterStep) {
            // A two-draw batch cannot advance. Allow just the next batch on
            // the same still-fresh publication, without counting a new vote.
            if (!locked && previousRequest && previousRequest==evidenceSource && previousRequest+1==s.source &&
                votes && stock && stockSince && (steps || full.count()>=12) &&
                f.source==seen && f.screen==lastVote && lastVote>=s.now-s.frequency/4) {
                pending=s.source;
                return Result::Candidate;
            }
            return Result::Waiting;
        }
        const auto& a=receipts[f.source%receipts.size()];
        if (a.selected!=f.source || a.swapEnd!=f.swapEnd || a.swapEnd>f.screen) return Result::Waiting;
        seen=f.source;
        // The callback belongs to incoming N. The hardware timestamp used by
        // the observer belongs to the buffered picture. Compare only paired clocks.
        const double delivery=f.totalMs-a.historyMs-(f.screen-a.callback)*1000./s.frequency;
        const double queue=(a.dequeue-a.callback)*1000./s.frequency;
        const double lead=(f.screen-a.swapEnd)*1000./s.frequency;
        if (!(delivery>=0 && delivery<=period*.25 && lead>=refresh*.75 && lead<=refresh*3.35 &&
              std::abs(lead-f.leadMs)<.1 && queue>=base-.15*period && queue<=base+1.5*period)) {
            ResetWindow();
            return Result::Waiting;
        }
        // Allow one display interval of phase variation around a three-slot
        // first display. The receiver's audio setting is not a video target.
        target=base+a.historyMs+delivery+3*refresh;
        observed=f.totalMs;
        queued=queue;
        const bool high=stock && stockSince && a.swapEnd>=stockSince &&
            Excess(a.depth,queue-base,period,refresh) && observed>target+refresh;
        if (!verifying) {
            // Require a separate period of normal playback before allowing
            // another incident, even if feedback was lost after a trim.
            // Include the remaining fraction of a source plus the 2/3
            // cadence phase. Do not relax the initial excess test.
            const bool normal=locked && ongoing && r.depth+1==bound.reserve &&
                a.depth+1==bound.reserve && std::abs(nowQueue-base)<period*.85 &&
                std::abs(queue-base)<period*.85 && observed<=target+2*refresh;
            if (!normal && (!high || locked)) {
                ResetWindow();
                return Result::Waiting;
            }
            if (recovering!=normal) ResetWindow();
            recovering=normal;
        }
        if (!votes) firstVote=f.screen;
        prior=counts;
        lastVote=f.screen;
        ++votes;
        sumTotal+=observed;
        sumQueue+=queue;
        if (recovering) {
            if (votes>=4 && f.screen-firstVote>=3*clockHz) {
                steps=0;
                locked=false;
                ClearEvidence();
            }
            return Result::Waiting;
        }
        if (votes<4 || f.screen-firstVote<s.frequency) return Result::Measuring;
        if (verifying) {
            // Do not spend another refresh on an ineffective or unverifiable step.
            const double gain=beforeTotal-sumTotal/votes;
            const double queueGain=beforeQueue-sumQueue/votes;
            verifying=false;
            const bool verified=gain>refresh*.35 && gain<refresh*1.8 &&
                queueGain>refresh*.4 && queueGain<refresh*1.8;
            locked=steps>=2 || !verified;
            ResetWindow();
            return verified ? Result::Verified : Result::Unverified;
        }
        if (s.now-stockSince<s.frequency || (!steps && full.count()<12)) return Result::Measuring;
        pending=evidenceSource=s.source;
        return Result::Candidate;
    }

    // Called before waiting for a third slot, under the existing queue lock.
    // A request expires on the next source even if the next packet was late.
    bool Advance(int64_t ticket,const Output& current,uint64_t source,int64_t now,
        size_t draws,size_t submitted,bool samePicture,bool successorReady,int64_t stats=0)
    {
        if (locked || !Pending(source) || (stats ? stats : ticket)!=cutoff || ticket!=start || !current.Same(bound) || !successorReady ||
            !samePicture || draws!=3 || submitted!=2 || clockHz<=0 || now<lastVote ||
            now-lastVote>clockHz/3 || (steps && now-afterStep>=20*clockHz)) return false;
        beforeTotal=sumTotal/votes;
        beforeQueue=sumQueue/votes;
        afterStep=now;
        ++steps;
        verifying=true;
        ClearEvidence();
        return true;
    }
private:
    bool Excess(size_t depth,double excess,double period,double refresh) const {
        return depth+1>=bound.reserve && excess>(steps ? refresh*1.1 : period*.85);
    }
    void ResetWindow() {
        recovering=false;
        votes=0;
        firstVote=lastVote=0;
        sumTotal=sumQueue=0;
        pending=0;
    }
    void ClearEvidence() {
        ResetWindow();
        receipts={};
        stockSince=0;
        full.reset();
        last=0;
    }
    std::bitset<24> full{};
    std::array<Receipt,16> receipts{};
    Output bound{};
    DisplayCountersV1 prior{};
    int64_t clockHz=0,start=0,activated=0,cutoff=0,stockSince=0,afterStep=0,firstVote=0,lastVote=0;
    uint64_t pending=0,selectedForStep=0,last=0,seen=0,evidenceSource=0;
    double input=0,output=0,observed=0,queued=0,target=0;
    double beforeTotal=0,beforeQueue=0,sumTotal=0,sumQueue=0;
    unsigned steps=0,votes=0;
    bool verifying=false,done=false,locked=false,recovering=false;
};
