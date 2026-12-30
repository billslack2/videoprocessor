#pragma once

#include "AlphaCadenceCorrectionPolicy.h"
#include "PhaseForecast.h"
#include <PresentationRates.h>
#include <algorithm>
#include <cmath>

// Experimental scene correction. Owns no video or clocks. Observe the age of a displayed
// source, never elapsed wall time or the number of slots that happen to be full.
class SceneCutCorrection
{
public:
    struct Sample {
        PassiveDisplayStatistics::DisplayDelay frame{};
        DisplayCountersV1 counts{};
        int64_t frequency = 0;
        PassiveDisplayStatistics::PhaseWindow window{};
    };
    struct Context {
        uint64_t generation, revision, viewport;
        uintptr_t chain;
        int64_t now;
        bool readyNext, spaceForRepeat;
        bool dropPrepared=true, repeatPrepared=true;
        uintptr_t monitor=0;
        uint64_t format=0;
        int64_t liveStart=0;
        bool allowLearning=true, startupActive=false;
        int64_t lateRefillSince=0;
        int expectedMs=0;
        bool settledLate=false;
        // Zero for direct presentation. Otherwise this is the actual distance
        // from the incoming source to the selected packet on a single tick.
        unsigned motionFrames=0, eventFramesBack=0;
    };
    void Reset() { *this = {}; }
    // Only the queue owner can account for a hole in input sequence. Preserve
    // the measured target, never a cut, confirmation or outstanding correction.
    void AfterRecovery(uint64_t submitted, size_t removed, uint64_t retained)
    {
        if (!base || !submitted || lastInput != submitted || !removed ||
            retained <= submitted || retained - submitted - 1 != removed) {
            Reset();
            return;
        }
        PauseForEvidence();
        lastInput = retained - 1;
        recoveryFloor = retained;
    }
    void Reject() {
        if (adjustment.state==SceneAdjustment::Checking) adjustment.state=SceneAdjustment::Unconfirmed;
        locked = true;
        pending = AlphaCadenceAction::None;
    }
    SceneAdjustment Adjustment() const { return adjustment; }
    // A scheduling hint only. The next observation and a fresh scene must
    // still authorize a correction. No additional timer or display wait.
    bool PreparingDrop() const {
        return !locked && pending==AlphaCadenceAction::None &&
            (preparingEarlyDrop || (candidate==AlphaCadenceAction::Drop && streak>=2));
    }
    bool RepeatQueued() const { return pending == AlphaCadenceAction::Repeat; }
    bool Recheck(const Sample& s, int64_t now, double captureHz, double displayHz) {
        // A repeat reserves the following slot. Both clocks may have switched
        // together since the cut, even before a new observer sample arrives.
        if (!PresentationConfig::SameCaptureMode(captureHz, displayHz, referenceHz)) {
            Reset();
            return false;
        }
        // No waiting for ETW. Cancel an unsubmitted action if the observer has
        // lost continuity, Windows has already acted, or the delay has recovered.
        const auto& c = s.counts;
        const auto& f = s.frame;
        const bool eligible = pending != AlphaCadenceAction::None && s.frequency > 0 &&
            c.fresh && !c.error && c.cutoff == counts.cutoff &&
            (!motionFrames || (f.mode==3 && f.progress.tracked && f.progress.paired)) &&
            DisplayEventsUnchanged(counts, c) && counts.dxgiHeld==c.dxgiHeld &&
            (!actedTracked || (f.progress.tracked && f.progress.paired && f.progress.serial==actedSerial)) &&
            f.screen >= lastScreen && f.Recent(now, s.frequency / 2) &&
            f.source >= lastObserved && f.mode == mode &&
            f.MatchesOutput(actedGeneration, actedEpoch, revision, viewport, chain) &&
            ValidDelay(f);
        const double residual = (base - f.totalMs) * static_cast<int>(pending);
        // Do not let an early proposal outlive its evidence, even if the
        // replacement publication looks like a valid correction by itself.
        const bool sameForecast = !actedWindow || (s.window.id==actedWindow &&
            InWindow(s, now, actedPeriod) && f.screen>=s.window.entry);
        if (eligible && sameForecast &&
            WithinCorrectionRange(residual / actedPeriod, f, s.frequency, actedWindow!=0) &&
            (std::abs(actedPhase)<=3.5 || std::abs(residual / actedPeriod - std::abs(actedPhase)) <= 0.25) &&
            (pending != AlphaCadenceAction::Drop || f.leadMs >= actedDropLead)) {
            adjustment={static_cast<int>(pending),SceneAdjustment::Checking,actedSource};
            return true;
        }
        // No submission took place. Do not lock out the session or let the
        // same cut retry. Only fresh post-event measurements can arm a new cut.
        pending = AlphaCadenceAction::None;
        streak = 0;
        quietUntil = now + 3 * actedFrequency;
        return false;
    }
    // The first draw of a new viewport publishes its startup context
    // *after* Evaluate. Follow just that publication, never a later resize,
    // output invalidation, or an intervening UI request.
    bool PublishViewport(uint64_t priorRevision, uint64_t serial, uint64_t source) {
        if (!source || source!=viewportSource || source!=lastInput ||
            priorRevision!=revision || serial!=viewport) return false;
        ++revision;
        viewportSource=0;
        return true;
    }
    double Baseline() const { return base; }
    // Called by the render owner when publishing its nonblocking OSD snapshot.
    // A retained reference during a mode detour must not leak to another output.
    double ReferenceForDisplay(uint64_t gen, uint64_t outputEpoch, uint64_t rev,
        uint64_t view, uintptr_t swapchain, uintptr_t display, double hz, int64_t& cutoff) const
    {
        cutoff = counts.cutoff;
        return base && !locked && !detour && !recoveryFloor && mode == 3 &&
            gen == queueGeneration && outputEpoch == epoch && rev == revision && view == viewport &&
            swapchain == chain && display == monitor && PresentationConfig::MatchedSourceRate(referenceHz, hz)
            ? base : 0.0;
    }
    bool Reacquiring() const { return reacquiring; }
    unsigned Learning() const { return learn; }
    unsigned Confirmed() const { return streak; }

    AlphaCadenceCorrectionDecision Evaluate(const AlphaCadenceCorrectionInput& i,
        const Sample& s, const Context& ctx)
    {
        preparingEarlyDrop=false;
        AlphaCadenceCorrectionDecision d;
        d.timingStatus = AlphaCadenceTimingStatus::Incompatible;
        auto& diag = d.diagnostic;
        diag.policyGeneration = i.generation;
        diag.detectorGeneration = i.detectorGeneration;
        diag.presentationGeneration = i.presentationGeneration;
        const uint64_t selected = i.sourceSequence>ctx.motionFrames ? i.sourceSequence-ctx.motionFrames : 0;
        diag.sourceSequence = selected;
        diag.lastPresentId = i.lastPresentId;
        diag.queueDepth = i.queueDepth;
        diag.desiredQueueDepth = i.desiredQueueDepth;
        diag.oldestQueuedAgeMs = i.oldestQueuedAgeMs;
        diag.displayRateHz = i.displayRateHz;
        diag.captureRateHz = i.captureRateHz;
        diag.presentationEvidence = i.presentationEvidence;
        diag.safeSceneBoundary = i.safeSceneBoundary;
        diag.sceneEventId = i.sceneEventId;
        if (!i.enabled || i.presentationEvidence != AlphaPresentationEvidence::Stable ||
            !i.generation || !ctx.generation || !ctx.chain || !selected ||
            !i.desiredQueueDepth || !PresentationConfig::MatchedCaptureRate(i.captureRateHz, i.displayRateHz)) {
            Reset();
            return d;
        }
        const bool sameStream = generation == i.generation && queueGeneration == ctx.generation &&
            epoch == i.presentationGeneration && monitor == ctx.monitor && format == ctx.format &&
            chain == ctx.chain && reserve == i.desiredQueueDepth && motionFrames == ctx.motionFrames &&
            PresentationConfig::MatchedSourceRate(referenceHz, i.displayRateHz) &&
            lastInput && i.sourceSequence == lastInput + 1;
        // ApplyViewportTarget advances both serials, including for a live
        // framing change on the same display. Keep the physical delay target
        // and any verification obligation, never the votes or a missed cut.
        // MatchesOutput below excludes reports still in flight for the old view.
        if (sameStream && base && mode==3 && monitor && format && !recoveryFloor &&
            ctx.viewport>viewport && ctx.revision>revision && ctx.liveStart==liveStart) {
            revision=ctx.revision;
            gapStart=0;
            viewportSource=i.sourceSequence;
            boundarySource=boundaryEvent=0;
            viewport=ctx.viewport;
            candidate=AlphaCadenceAction::None;
            streak=0;
        }
        if (!sameStream || revision != ctx.revision || viewport != ctx.viewport) {
            Reset();
            generation = i.generation;
            queueGeneration = ctx.generation;
            epoch = i.presentationGeneration;
            monitor = ctx.monitor;
            format = ctx.format;
            revision = ctx.revision;
            viewport = ctx.viewport;
            chain = ctx.chain;
            reserve = i.desiredQueueDepth;
            motionFrames = ctx.motionFrames;
            // Baseline delay is in milliseconds. Never spend a previous
            // refresh rate's delay or armed cut in a new mode.
            referenceHz = i.displayRateHz;
            streamAt = ctx.now;
        }
        liveStart = ctx.liveStart;
        lastInput = i.sourceSequence;
        d.ratesCompatible = true;
        d.timingStatus = AlphaCadenceTimingStatus::Measuring;
        // A cut is consumable on this source only. Missing evidence never
        // leaves a cut cached for use in some later shot.
        if (motionFrames) {
            // The detector sees incoming pixels before they reach the screen.
            // Its cooldown exceeds the bounded packet history. Keep one event
            // only, never a frame, and spend it on the exact cut packet.
            if (i.safeSceneBoundary && i.sceneEventId>lastCut &&
                ctx.eventFramesBack<=1 && ctx.eventFramesBack<=motionFrames) {
                boundarySource=i.sourceSequence-ctx.eventFramesBack;
                boundaryEvent=i.sceneEventId;
            }
            diag.sceneEventId=selected==boundarySource ? boundaryEvent : 0;
            diag.safeSceneBoundary=diag.sceneEventId!=0;
            if (selected>=boundarySource) boundaryEvent=boundarySource=0;
        }
        const bool cut = diag.safeSceneBoundary && diag.sceneEventId>lastCut;
        if (cut) lastCut = diag.sceneEventId;
        diag.sceneEventFresh = cut;
        const auto& f = s.frame;
        const auto& c = s.counts;
        if (lastScreen && s.frequency > 0 && c.cutoff == counts.cutoff &&
            (c.held != counts.held || c.discarded != counts.discarded)) {
            gapStart = 0;
            streak = 0;
            quietUntil = ctx.now + 3 * s.frequency;
        }
        if (!c.fresh || c.error || !c.intervals || c.cutoff <= 0 || s.frequency <= 0 ||
            !f.MatchesOutput(ctx.generation, i.presentationGeneration, revision, viewport, chain) ||
            !f.mode || !f.source || f.source >= selected ||
            (motionFrames && (f.swapEnd<=streamAt || !f.progress.tracked)) ||
            f.screen <= c.cutoff || !f.Recent(ctx.now, s.frequency) || !ValidDelay(f)) {
            streak = 0;
            stableStart = 0;
            return d;
        }
        const double period = 1000.0 / i.displayRateHz;
        // A manual stats clear changes the observation cutoff alone. A real
        // acquisition issues a positive live-start ticket, even at the same Hz.
        const bool clearStats = lastScreen && c.cutoff > counts.cutoff && !ctx.liveStart;
        if (lastScreen && ((!clearStats && c.cutoff != counts.cutoff) || f.screen < lastScreen ||
            f.source < lastObserved)) {
            Reset();
            return d;
        }
        if (clearStats) {
            PauseForEvidence();
            counts = c;
            quietUntil = ctx.now + 3 * s.frequency;
        }
        // Windows publishes in batches. Do not start the quiet period or vote
        // on the old frames that were in flight when we retired the backlog.
        if (recoveryFloor) {
            if (f.source < recoveryFloor) return d;
            recoveryFloor = 0;
            quietUntil = ctx.now + 3 * s.frequency;
        }
        // A composition detour can add a whole frame without moving
        // the FIFO. Never correct in the other mode. On a short return to
        // the original chain, keep its reference but require fresh evidence.
        if (base && mode != f.mode) {
            if (!detour) detour = ctx.now;
            streak = 0;
            // Keep the reference while the original screen and epoch
            // are intact. A sustained composition change needs a new reference.
            lastScreen = f.screen;
            lastObserved = f.source;
            if (ctx.now - detour > 8 * s.frequency) Reset();
            return d;
        }
        // Sparse ETW delivery is not a new clock origin. Stale samples
        // cannot vote. Require a fresh run after any observation break.
        // Do not replace an established delay with accumulated drift.
        const bool interrupted = lastScreen && f.screen - lastScreen > 3 * s.frequency;
        if (lastScreen && (interrupted || detour || c.gaps != counts.gaps || mode != f.mode)) {
            // A lost observer interval can hide the result of a submitted
            // action. Retire its ID as inconclusive. Never replay its cut or
            // count the disappearance of evidence as a successful step.
            if (!locked && pending != AlphaCadenceAction::None && !detour &&
                mode == 3 && f.mode == 3 && c.gaps >= counts.gaps &&
                s.frequency == actedFrequency) {
                d.verificationCompleted = true;
                d.verificationAction = pending;
                d.lastVerificationValid = false;
                adjustment={static_cast<int>(pending),SceneAdjustment::Unconfirmed,actedSource};
                pending = AlphaCadenceAction::None;
                reacquiring = true;
            }
            // A telemetry gap alone need not cost the next cut. Preserve
            // existing cooldowns and never accelerate an unverified step,
            // a Windows action, a mode change or a queue recovery.
            const bool observationOnly = base && !locked && !reacquiring && !detour &&
                !ctx.startupActive && ctx.now >= quietUntil && pending == AlphaCadenceAction::None &&
                mode == 3 && f.mode == 3 && monitor && format && c.gaps > counts.gaps &&
                c.cutoff == counts.cutoff && c.held == counts.held && c.repeated == counts.repeated &&
                c.discarded == counts.discarded && c.dxgiHeld == counts.dxgiHeld &&
                c.displayed > counts.displayed && c.intervals > counts.intervals &&
                f.screen > lastScreen && f.source > lastObserved && f.Recent(ctx.now,s.frequency/2);
            // A single extra film refresh can still fall inside the broad
            // legacy Present band. Remember only a measured, partially
            // learned pre-gap age, never its votes or its pending cut.
            preGapAge = !base && !motionFrames && !learningExtra && learn>=3 &&
                !interrupted && !detour && mode==3 && f.mode==3 &&
                c.cutoff==counts.cutoff && c.gaps>counts.gaps ? mean : 0;
            if (reacquiring) stableStart = 0;
            PauseForEvidence();
            detour = 0;
            gapStart = observationOnly ? f.screen : 0;
            quietUntil = (std::max)(quietUntil,ctx.now + 3 * s.frequency);
        }
        // Windows holds and source skips can cancel out inside one ETW
        // batch. They invalidate outstanding votes, not the measured target.
        const bool changed = f.progress.tracked && f.progress.serial!=lastSerial;
        lastSerial=f.progress.serial;
        const bool natural = lastScreen && (changed || c.held != counts.held ||
            c.discarded != counts.discarded || c.repeated != counts.repeated ||
            c.dxgiHeld != counts.dxgiHeld);
        if (c.dxgiHeld != counts.dxgiHeld) gapStart = 0;
        mode = f.mode;
        counts = c;
        if (natural) {
            if (!base) learn = 0;
            streak = 0;
            quietUntil = ctx.now + 3 * s.frequency;
        }
        const bool fresh = f.screen > lastScreen && f.source > lastObserved;
        if (fresh) {
            lastScreen = f.screen;
            lastObserved = f.source;
        }
        // Learn the resting delay after the OSD warm-up. No absolute
        // millisecond threshold assumes a particular driver or display queue.
        if (!base && motionFrames) {
            // Windows already timed the selected packet, including lookahead.
            // Do not add it again, or use callback/dequeue times belonging to
            // the newer input. Learn only on a continuous independent flip.
            if (!monitor || !format || reserve<2 || f.mode!=3 || !f.progress.paired ||
                ctx.startupActive || !ctx.allowLearning || natural || ctx.now<quietUntil ||
                f.screen-(std::max)(streamAt,c.cutoff)<2*s.frequency ||
                !f.Recent(ctx.now,s.frequency/2)) {
                learn=0;
                return d;
            }
            if (!fresh) return d;
            // Motion dequeues at target depth, without the extra protected
            // input used by the direct uploader. An extra refresh can be
            // upstream in that FIFO or downstream between Present and scanout.
            // Require a sustained full step in addition to the high total.
            const bool normal=i.queueDepth==reserve-1;
            const bool queued=i.queueDepth==reserve && i.oldestQueuedAgeMs>=(reserve-1.25)*period;
            const bool excess=(normal || queued) && f.totalMs>=(reserve+motionFrames+1.75)*period &&
                f.leadMs>=DropLead(period,normal);
            if (!normal && !excess) {
                learn=0;
                return d;
            }
            LearnRestingAge(f,period,s.frequency,excess,ctx.expectedMs);
            return d;
        }
        if (!base) {
            // A measured hold can precede startup classification. The raised
            // plateau may itself pass the normal startup band. Recover only
            // the verified pre-hold age, never a correction vote or a cut.
            if (f.mode==3 && monitor && format && c.held && f.reserve==reserve &&
                f.heldAt>c.cutoff && streamAt>0 && f.heldAt>streamAt && f.heldAt<=f.screen &&
                f.preHoldMs>0 && std::abs((f.totalMs-f.preHoldMs)/period-1.0)<=0.10) {
                learn=0;
                // Do not race startup corrections. An inconclusive Present
                // lead after startup does not invalidate the paired evidence.
                if (!ctx.startupActive && fresh && i.queueDepth==reserve &&
                    f.screen-f.heldAt>=s.frequency/2 && f.screen-c.cutoff>=2*s.frequency &&
                    f.Recent(ctx.now,s.frequency/2)) {
                    base=f.preHoldMs;
                    quietUntil=ctx.now+3*s.frequency;
                }
                return d;
            }
            // The settled check covered the interval before streamAt.
            // Seed only a target. Discard this cut and collect new votes.
            if (ctx.settledLate && fresh && !ctx.startupActive && !natural &&
                monitor && format && i.queueDepth==reserve && f.reserve==reserve &&
                f.mode==3 && f.totalMs>period && f.Recent(ctx.now,s.frequency/2)) {
                learn=0;
                base=f.totalMs-period;
                quietUntil=ctx.now+3*s.frequency;
                return d;
            }
            // If the last startup check proved an extra refresh but ran
            // out of time, do not learn that plateau as normal. Only the
            // same uninterrupted episode can seed the reachable earlier edge.
            // A fresh prepared cut and ordinary verification are still required.
            if (ctx.lateRefillSince>0 && f.offTargetSince==ctx.lateRefillSince &&
                f.mode==3 && monitor && format && f.reserve==reserve && !f.heldAt &&
                f.offTargetSince>streamAt && f.phaseSince && f.phaseSince<=f.offTargetSince &&
                f.screen>=f.offTargetSince && f.screen-f.offTargetSince>=2*s.frequency) {
                const auto t=RefillPhase::Target(f.totalMs,f.callbackToScreenMs,f.callbackToDequeueMs,
                    reserve,i.displayRateHz,ctx.expectedMs);
                if (t.retry && std::abs(t.error-period)<=t.tolerance &&
                    std::abs(f.callbackToDequeueMs/period-reserve)<0.125) {
                    learn=0;
                    if (!ctx.startupActive && fresh && i.queueDepth==reserve &&
                        f.leadMs>=MinimumDropLead(period) && f.Recent(ctx.now,s.frequency/2)) {
                        base=f.totalMs-period;
                        quietUntil=ctx.now+3*s.frequency;
                    }
                    return d;
                }
            }
            // If a film output changed before a reference was established,
            // recover only the phase proven by the current uninterrupted run.
            // Seed no votes and never spend the cut that supplied the proof.
            if ((!ctx.allowLearning || preGapAge>0) && !ctx.startupActive && !ctx.lateRefillSince &&
                !natural && fresh && !locked && ctx.now>=quietUntil && c.gaps &&
                monitor && format && i.queueDepth==reserve && f.reserve==reserve &&
                f.mode==3 && f.progress.tracked && f.progress.paired && !f.uncertainPhase &&
                !f.heldAt && f.offTargetSince>c.cutoff && f.phaseSince>0 && f.stableSince>0 &&
                f.Recent(ctx.now,s.frequency/2) && i.displayRateHz<30) {
                const double reference=InterruptedFilmReference(f,i.displayRateHz,reserve,ctx.expectedMs);
                if (reference>0 && (!ctx.allowLearning || std::abs(reference-preGapAge)<=0.10*period)) {
                    learn=streak=0;
                    const auto since=(std::max)((std::max)(streamAt,f.phaseSince),
                        (std::max)(f.stableSince,f.offTargetSince));
                    if (f.screen-since>=3*s.frequency) base=reference;
                    return d;
                }
            }
            // A post-startup output interruption can also leave a full
            // FIFO one edge late before a baseline was learned. Require
            // fresh, uninterrupted paired evidence independent of the gap.
            if (!ctx.allowLearning && !ctx.startupActive && !ctx.lateRefillSince &&
                !natural && fresh && !locked && ctx.now>=quietUntil && c.gaps &&
                monitor && format && f.mode==3 && i.queueDepth==reserve && f.reserve==reserve &&
                f.phaseSince>0 && f.offTargetSince>c.cutoff && !f.heldAt &&
                f.screen-(std::max)(streamAt,(std::max)(f.phaseSince,f.offTargetSince))>=3*s.frequency &&
                f.Recent(ctx.now,s.frequency/2) && f.leadMs>=3.2*period && f.leadMs<=3.95*period &&
                std::abs(f.callbackToDequeueMs/period-reserve)<0.125 && i.displayRateHz>59) {
                const auto target=RefillPhase::Target(f.totalMs,f.callbackToScreenMs,
                    f.callbackToDequeueMs,reserve,i.displayRateHz,ctx.expectedMs);
                if (target.retry && std::abs(target.error-period)<=target.tolerance &&
                    !RefillPhase::Outside(f.callbackToScreenMs-period,f.callbackToDequeueMs,reserve,i.displayRateHz)) {
                    base=f.totalMs-period;
                    learn=streak=0;
                    return d;
                }
            }
            // A new output has no inherited latency target. A directly
            // proven short reserve can establish the adjacent normal edge
            // only after startup has finished. Spend no cut on this sample.
            if (!ctx.allowLearning && !ctx.startupActive && !ctx.settledLate &&
                !ctx.lateRefillSince && !natural && fresh && !locked && ctx.now>=quietUntil &&
                monitor && format && f.mode==3 && f.earlyReserve==reserve && i.queueDepth==reserve &&
                f.phaseSince>0 && f.earlySince>=f.phaseSince && f.earlySince>c.cutoff &&
                f.screen-(std::max)(streamAt,f.earlySince)>=3*s.frequency &&
                f.Recent(ctx.now,s.frequency/2) && f.leadMs>=MinimumDropLead(period) &&
                f.leadMs<=1.95*period && f.totalMs>=(reserve+1.5)*period &&
                f.totalMs<=(reserve+2.25)*period) {
                base=f.totalMs+period;
                learn=streak=0;
                return d;
            }
            if (!ctx.allowLearning) {
                // Submission jitter can move the Present-to-screen lead just
                // below the startup band even at constant capture-to-screen
                // age. Skip that reading without erasing recent good samples.
                // No ineligible reading votes, seeds or completes the target.
                const bool sameDelay = learn && !learningExtra && f.mode==3 &&
                    i.queueDepth==reserve && f.screen-learningStart<s.frequency &&
                    f.leadMs>=2*period && f.leadMs<2.25*period &&
                    std::abs(f.totalMs-mean)<=0.05*period;
                if (!sameDelay) learn=0;
                return d;
            }
            // A late startup can settle with a genuine extra source.
            // Require both the age of the next queued picture and stable
            // excess for two seconds before discounting exactly one period.
            // Never count the intentionally protected reserve as surplus.
            if (fresh && ctx.now >= quietUntil && f.screen - c.cutoff >= 2 * s.frequency) {
                const bool normal = i.queueDepth == reserve;
                const bool excess = i.queueDepth == reserve + 1 &&
                    i.oldestQueuedAgeMs >= (reserve - 0.25) * period &&
                    f.totalMs > (reserve + 2.0) * period && f.leadMs > MinimumDropLead(period);
                if (!normal && !excess) {
                    learn = 0;
                    return d;
                }
                LearnRestingAge(f,period,s.frequency,excess,0);
            }
            return d;
        }
        d.timingStatus = locked ? AlphaCadenceTimingStatus::Incompatible :
            pending != AlphaCadenceAction::None ? AlphaCadenceTimingStatus::Verifying :
            AlphaCadenceTimingStatus::Matched;
        const double phase = (f.totalMs - base) / period;
        d.phaseFrames = diag.phaseFrames = phase;
        diag.rawMismatchPpm = (i.captureRateHz / i.displayRateHz - 1) * 1e6;
        if (reacquiring && !locked) {
            // A new decision needs independent proof from the directly
            // displayed stream. UI estimates and queued packets cannot vote.
            d.timingStatus = AlphaCadenceTimingStatus::Measuring;
            if (natural || f.mode != 3 || s.frequency != actedFrequency ||
                f.source <= actedSource || f.screen <= actedAt || f.phaseSince <= 0 ||
                f.phaseSince > f.screen || !f.Recent(ctx.now, s.frequency / 2)) {
                stableStart = 0;
                return d;
            }
            if (!fresh) return d;
            if (!stableStart || f.phaseSince > stableStart ||
                std::abs(phase - stablePhase) > 0.20) {
                stableStart = f.screen;
                stablePhase = phase;
                return d;
            }
            if (ctx.now < quietUntil || f.screen - stableStart < 3 * s.frequency) return d;
            // One new attempt at outstanding debt. If its verification was
            // also lost, require a return to the resting band before any
            // more actions. A lost observation never proves a step.
            const bool atRest = std::abs(phase) <= 0.30;
            if (rearmSpent && !atRest) return d;
            rearmSpent = !atRest;
            reacquiring = false;
            stableStart = 0;
            candidate = AlphaCadenceAction::None;
            streak = 0;
            return d; // even a cut on the settling frame is already spent
        }
        if (pending != AlphaCadenceAction::None) {
            // Ignore old reports still in flight. An unverified correction
            // cannot authorize another attempt.
            if (!fresh || f.source <= actedSource || f.screen <= actedAt) return d;
            // Prove *our* source transition, not just a compatible change
            // in delay. A different skip, a combined hold or a second step
            // cannot be credited to this cut. Reacquire from the residual.
            if (actedTracked && (!f.progress.tracked || !f.progress.paired ||
                f.progress.serial!=actedSerial+1 || f.progress.screen<=actedAt ||
                !f.progress.Matches(static_cast<int>(pending),actedSource))) {
                d.verificationCompleted=true;
                d.verificationAction=pending;
                d.lastVerificationValid=false;
                adjustment={static_cast<int>(pending),SceneAdjustment::Unconfirmed,actedSource};
                pending=AlphaCadenceAction::None;
                reacquiring=true;
                stableStart=0;
                streak=0;
                return d;
            }
            const double step = phase - actedPhase;
            if (std::abs(step - static_cast<int>(pending)) > 0.30) {
                if (ctx.now - actedAt < 3 * s.frequency) return d;
                d.verificationCompleted = true;
                d.verificationAction = pending;
                d.lastVerificationValid = true;
                locked = true;
            } else {
                d.verificationCompleted = true;
                d.verificationAction = pending;
                d.lastVerificationValid = d.lastVerificationSucceeded = true;
                rearmSpent = false;
            }
            adjustment={static_cast<int>(pending),d.lastVerificationSucceeded ?
                SceneAdjustment::Verified : SceneAdjustment::Unconfirmed,actedSource};
            pending = AlphaCadenceAction::None;
            streak = 0;
            return d;
        }
        // A long shot can carry the measured delay past one refresh before
        // a cut arrives in either direction. Keep the same plausibility bound
        // for both. Each step still needs its own fresh cut and verification.
        if (gapStart) {
            if (natural || ctx.now >= quietUntil || mode != 3 || ctx.startupActive)
                gapStart = 0;
            else if (fresh && f.phaseSince > 0 &&
                f.screen-(std::max)(gapStart,f.phaseSince) >= s.frequency &&
                f.Recent(ctx.now,s.frequency/2)) {
                // Only direct consecutive source/scanout pairs can earn
                // this shortcut. The normal three fresh votes still follow.
                quietUntil = gapStart = 0;
            }
        }
        const double drift = std::abs(phase);
        if (locked || ctx.now < quietUntil || natural || (f.progress.tracked && !f.progress.paired)) {
            streak = 0;
            return d;
        }

        // The forecast may widen the set of usable cuts only on this
        // continuous, directly measured output. The normal path remains
        // available independently for real steps and missing predictions.
        const bool forecast = !ctx.startupActive && drift<PresentationConfig::SceneCorrectionFrames &&
            InWindow(s,ctx.now,period);
        const bool early = forecast && f.screen>=s.window.entry;
        // Use the existing bounded successor upload path up to a second
        // before entry. Repeats already use the current source's planes.
        preparingEarlyDrop = forecast && phase>0 && s.window.entry-f.screen<=s.frequency;
        if (!WithinCorrectionRange(drift, f, s.frequency, early)) {
            streak = 0;
            return d;
        }
        const auto direction = phase > 0 ? AlphaCadenceAction::Drop : AlphaCadenceAction::Repeat;
        // All early votes must refer to one prediction. At the ordinary
        // threshold, retain votes only if their evidence still agrees.
        if (streak && ((early && votingWindow!=s.window.id) ||
            (votingWindow && (s.window.id!=votingWindow || !InWindow(s,ctx.now,period)))))
            streak=0;
        if (fresh) {
            if (direction != candidate || ((drift>3.5 || lastDrift>3.5) && std::abs(drift-lastDrift)>0.25))
                streak = 0;
            votingWindow=early ? s.window.id : 0;
            lastDrift = drift;
            candidate = direction;
            if (streak < 3) ++streak;
        }
        // Remember only the explanation for this continuous run of votes.
        // A missed boundary never authorizes a later correction.
        if (streak < 3 || cut) missedUpload = false;
        if (streak < 3 || candidate != direction || !ctx.readyNext || c.displayed < 10 ||
            !f.Recent(ctx.now, s.frequency / 2)) return d;
        d.due = d.planned = true;
        d.predictedAction = direction;
        d.blockReason = missedUpload ? AlphaCadenceBlockReason::SceneUploadMissed :
            AlphaCadenceBlockReason::WaitingForFreshScene;
        if (!cut) return d;
        // With ordinary motion stock the next capture can cost a refresh.
        // The remaining scanout lead must still cover the normal drop guard,
        // both here and on the final observer recheck.
        const bool waitForCapture=motionFrames && i.queueDepth==reserve-1;
        const double requiredLead=DropLead(period,waitForCapture);
        if (direction == AlphaCadenceAction::Drop &&
            ((!waitForCapture && i.queueDepth < reserve) || f.leadMs < requiredLead)) {
            d.blockReason = AlphaCadenceBlockReason::DropPresentationDebtMissing;
            return d;
        }
        if (direction == AlphaCadenceAction::Repeat &&
            (!ctx.spaceForRepeat || i.queueDepth > reserve || (motionFrames && i.queueDepth==reserve))) {
            d.blockReason = AlphaCadenceBlockReason::RepeatQueueNotBelowDesired;
            return d;
        }
        // A drop immediately consumes the following source on this slot.
        // A repeat needs the current planes to stay resident. A cold cut is
        // spent, but ordinary current-source rendering must still proceed.
        if (direction==AlphaCadenceAction::Drop ? !ctx.dropPrepared : !ctx.repeatPrepared) {
            missedUpload = true;
            d.blockReason = AlphaCadenceBlockReason::SceneUploadMissed;
            return d;
        }
        d.action = pending = direction;
        diag.sceneAuthorized = true;
        d.verificationPending = true;
        d.timingStatus = AlphaCadenceTimingStatus::Verifying;
        d.blockReason = AlphaCadenceBlockReason::None;
        actedWindow=early ? s.window.id : 0;
        preparingEarlyDrop=false;
        actedAt = ctx.now;
        actedPhase = phase;
        actedGeneration = f.generation;
        actedEpoch = f.epoch;
        actedFrequency = s.frequency;
        actedPeriod = period;
        actedDropLead = requiredLead;
        actedSource = selected;
        actedTracked=f.progress.tracked;
        actedSerial=f.progress.serial;
        quietUntil = ctx.now + 5 * s.frequency;
        streak = 0;
        return d;
    }
private:
    // A full direct FIFO can retain one or two additional display periods
    // after a shell/flip interruption. Find the first admissible earlier
    // scanout of this same source. A preference alone cannot imply a skip.
    static double InterruptedFilmReference(const PassiveDisplayStatistics::DisplayDelay& f,
        double hz, size_t reserve, int preference) {
        if (!RefillPhase::Supported(hz)) return 0;
        const double period=1000.0/hz;
        const double queued=f.callbackToDequeueMs;
        const double inFlight=f.callbackToScreenMs-queued-f.leadMs;
        if (!(std::abs(queued/period-reserve)<0.125 && inFlight>=0 && inFlight<=period &&
              std::abs(f.totalMs-f.stableTotalMs)<=0.10*period)) return 0;
        for (int steps=1; steps<=2; ++steps) {
            const double current=f.totalMs-(steps-1)*period;
            const double callback=f.callbackToScreenMs-(steps-1)*period;
            const auto t=RefillPhase::Target(current,callback,queued,reserve,hz,preference);
            if (!t || (steps==1 && !t.retry) || t.preferCurrent ||
                !RefillPhase::Outside(callback,queued,reserve,hz)) return 0;
            const double age=current-period, lead=f.leadMs-steps*period;
            if (RefillPhase::Outside(callback-period,queued,reserve,hz)) continue;
            const auto candidate=RefillPhase::Target(age,callback-period,queued,reserve,hz,preference);
            if (candidate && !candidate.retry && std::abs(candidate.error)<=candidate.tolerance &&
                lead>=2*period && lead<=3.25*period)
                return age;
            return 0;
        }
        return 0;
    }
    void LearnRestingAge(const PassiveDisplayStatistics::DisplayDelay& f, double period,
        int64_t frequency, bool excess, int expectedMs) {
        if (learn && (excess != learningExtra || std::abs(f.totalMs - mean) > 0.20 * period))
            learn = 0;
        if (!learn) {
            learningExtra = excess;
            learningStart = f.screen;
        }
        mean += (f.totalMs - mean) / ++learn;
        if (learn >= 10 && (!excess || f.screen - learningStart >= 2 * frequency)) {
            // A manual preference is an end-to-end total. It can retain an
            // already matching plateau, never demand more queued video.
            const bool preferred=expectedMs>0 && std::abs(mean-expectedMs)<=0.5*period;
            base=mean-(excess && !preferred ? period : 0);
        }
    }
    void PauseForEvidence() {
        boundarySource=boundaryEvent=0;
        preparingEarlyDrop=false;
        gapStart = 0;
        stableStart = 0;
        if (pending != AlphaCadenceAction::None) Reject();
        candidate = pending = AlphaCadenceAction::None;
        streak = learn = 0;
    }
    static bool ValidDelay(const PassiveDisplayStatistics::DisplayDelay& f) {
        return f.totalMs > 0 && f.totalMs < 500 && f.leadMs >= 0;
    }
    bool InWindow(const Sample& s, int64_t now, double period) const {
        const auto& w=s.window;
        const auto& f=s.frame;
        // A prediction can never authorize a step from nominal rates or
        // wall time alone. Compare at the matched screen time, not ETW arrival.
        return w.id>0 && w.entry>w.id && w.screen==f.screen && f.screen>=w.id &&
            f.mode==3 && f.progress.tracked && f.progress.paired &&
            s.frequency>0 && f.Recent(now,s.frequency/2) && period>0 &&
            std::abs(w.targetMs-base)<=0.01 &&
            std::abs(w.projectedFrames-(f.totalMs-base)/period)<=0.02;
    }
    // Recheck passes a signed residual, so a reversal must fail here.
    // Larger shifts need a whole-refresh step on a directly timed output.
    // Never plan a batch. Each next step is measured again after verification.
    bool WithinCorrectionRange(double frames, const PassiveDisplayStatistics::DisplayDelay& f,
        int64_t frequency, bool early) const {
        const double threshold=early ? PassiveDisplayStatistics::PhaseWindow::EntryFrames :
            PresentationConfig::SceneCorrectionFrames;
        if (!(frames>=threshold)) return false;
        if (frames<=3.5) return true;
        if (!monitor || !format || f.mode!=3 || frequency<=0 || f.swapEnd<=0 ||
            f.screen<=f.swapEnd || f.totalMs<=f.leadMs || std::abs(frames-std::round(frames))>0.25)
            return false;
        return std::abs((f.screen-f.swapEnd)*1000.0/frequency - f.leadMs)<0.1;
    }
    static double MinimumDropLead(double period) { return 1.25 * period; }
    static double DropLead(double period, bool waitForCapture) {
        return MinimumDropLead(period)+(waitForCapture ? period : 0.);
    }

    double referenceHz = 0;
    uint64_t generation = 0, revision = 0, viewport = 0, lastInput = 0, lastCut = 0;
    unsigned motionFrames=0;
    uint64_t boundarySource=0, boundaryEvent=0;
    uint64_t viewportSource = 0;
    uint64_t queueGeneration = 0, epoch = 0, format = 0, recoveryFloor = 0;
    uintptr_t monitor = 0;
    uint64_t actedGeneration = 0, actedEpoch = 0;
    bool preparingEarlyDrop=false;
    int64_t votingWindow=0, actedWindow=0;
    int64_t actedFrequency = 0;
    double actedPeriod = 0, actedDropLead = 0;
    uint64_t lastObserved = 0, actedSource = 0;
    uint64_t lastSerial=0, actedSerial=0;
    bool actedTracked=false;
    SceneAdjustment adjustment{};
    uintptr_t chain = 0;
    size_t reserve = 0;
    uint32_t mode = 0, streak = 0, learn = 0;
    DisplayCountersV1 counts{};
    int64_t lastScreen = 0, gapStart = 0, quietUntil = 0, actedAt = 0, detour = 0, liveStart = 0;
    double mean = 0, base = 0, preGapAge = 0, actedPhase = 0, lastDrift = 0;
    // One independent rearm per unresolved episode.
    bool reacquiring = false, rearmSpent = false;
    int64_t stableStart = 0;
    double stablePhase = 0;
    bool locked = false, learningExtra = false, missedUpload = false;
    int64_t learningStart = 0, streamAt = 0;
    AlphaCadenceAction candidate = AlphaCadenceAction::None, pending = AlphaCadenceAction::None;
};
