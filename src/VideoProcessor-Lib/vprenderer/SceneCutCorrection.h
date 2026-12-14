#pragma once

#include "AlphaCadenceCorrectionPolicy.h"
#include "PassiveDisplayStatistics.h"
#include <PresentationConfig.h>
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
    };
    struct Context {
        uint64_t generation, revision, viewport;
        uintptr_t chain;
        int64_t now;
        bool readyNext, spaceForRepeat;
        bool dropPrepared=true, repeatPrepared=true;
    };
    void Reset() { *this = {}; }
    void Reject() { locked = true; pending = AlphaCadenceAction::None; }
    // A scheduling hint only. The next observation and a fresh scene must
    // still authorize a correction. No additional timer or display wait.
    bool PreparingDrop() const {
        return !locked && pending==AlphaCadenceAction::None &&
            candidate==AlphaCadenceAction::Drop && streak>=2;
    }
    bool RepeatQueued() const { return pending == AlphaCadenceAction::Repeat; }
    bool Recheck(const Sample& s, int64_t now, double captureHz, double displayHz) {
        // A repeat reserves the following slot. Both clocks may have switched
        // together since the cut, even before a new observer sample arrives.
        if (!MatchedRates(captureHz, displayHz) ||
            !PresentationConfig::MatchedSourceRate(referenceHz, displayHz)) {
            Reset();
            return false;
        }
        // No waiting for ETW. Cancel an unsubmitted action if the observer has
        // lost continuity, Windows has already acted, or the delay has recovered.
        const auto& c = s.counts;
        const auto& f = s.frame;
        const bool eligible = pending != AlphaCadenceAction::None && s.frequency > 0 &&
            c.fresh && !c.error && c.cutoff == counts.cutoff && c.gaps == counts.gaps &&
            c.held == counts.held && c.discarded == counts.discarded && c.repeated == counts.repeated &&
            f.screen >= lastScreen && f.screen <= now && now - f.screen <= s.frequency / 2 &&
            f.source >= lastObserved && f.generation == actedGeneration && f.epoch == actedEpoch &&
            f.viewport == viewport && f.revision == revision && f.chain == chain && f.mode == mode &&
            f.totalMs > 0 && f.totalMs < 500 && f.leadMs >= 0;
        const double residual = (base - f.totalMs) * static_cast<int>(pending);
        if (eligible && residual >= 0.65 * actedPeriod && residual <= 3.5 * actedPeriod &&
            (pending != AlphaCadenceAction::Drop || f.leadMs >= 1.25 * actedPeriod)) return true;
        // No submission took place. Do not lock out the session or let the
        // same cut retry. Only fresh post-event measurements can arm a new cut.
        pending = AlphaCadenceAction::None;
        streak = 0;
        quietUntil = now + 3 * actedFrequency;
        return false;
    }
    double Baseline() const { return base; }
    unsigned Learning() const { return learn; }
    unsigned Confirmed() const { return streak; }

    AlphaCadenceCorrectionDecision Evaluate(const AlphaCadenceCorrectionInput& i,
        const Sample& s, const Context& ctx)
    {
        AlphaCadenceCorrectionDecision d;
        d.timingStatus = AlphaCadenceTimingStatus::Incompatible;
        auto& diag = d.diagnostic;
        diag.policyGeneration = i.generation;
        diag.detectorGeneration = i.detectorGeneration;
        diag.presentationGeneration = i.presentationGeneration;
        diag.sourceSequence = i.sourceSequence;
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
            !i.generation || !ctx.generation || !ctx.chain || !i.sourceSequence ||
            !i.desiredQueueDepth || !MatchedRates(i.captureRateHz, i.displayRateHz)) {
            Reset();
            return d;
        }
        if (generation != i.generation || revision != ctx.revision || viewport != ctx.viewport ||
            chain != ctx.chain || reserve != i.desiredQueueDepth ||
            !PresentationConfig::MatchedSourceRate(referenceHz, i.displayRateHz) ||
            (lastInput && i.sourceSequence != lastInput + 1)) {
            Reset();
            generation = i.generation;
            revision = ctx.revision;
            viewport = ctx.viewport;
            chain = ctx.chain;
            reserve = i.desiredQueueDepth;
            // Baseline delay is in milliseconds. Never spend a previous
            // refresh rate's delay or armed cut in a new mode.
            referenceHz = i.displayRateHz;
        }
        lastInput = i.sourceSequence;
        d.ratesCompatible = true;
        d.timingStatus = AlphaCadenceTimingStatus::Measuring;
        // A cut is consumable on this source only. Missing evidence never
        // leaves a cut cached for use in some later shot.
        const bool cut = i.safeSceneBoundary && i.sceneEventId && i.sceneEventId > lastCut;
        if (cut) lastCut = i.sceneEventId;
        diag.sceneEventFresh = cut;
        const auto& f = s.frame;
        const auto& c = s.counts;
        if (lastScreen && s.frequency > 0 && c.cutoff == counts.cutoff &&
            (c.held != counts.held || c.discarded != counts.discarded)) {
            streak = 0;
            quietUntil = ctx.now + 3 * s.frequency;
        }
        if (!c.fresh || c.error || !c.intervals || c.cutoff <= 0 || s.frequency <= 0 || !f.screen ||
            f.generation != ctx.generation || f.epoch != i.presentationGeneration ||
            f.viewport != viewport || f.revision != revision || f.chain != chain ||
            !f.mode || !f.source || f.source >= i.sourceSequence ||
            f.screen <= c.cutoff || f.screen > ctx.now || ctx.now - f.screen > s.frequency ||
            !(f.totalMs > 0 && f.totalMs < 500) || !(f.leadMs >= 0)) {
            streak = 0;
            return d;
        }
        const double period = 1000.0 / i.displayRateHz;
        if (lastScreen && (c.cutoff != counts.cutoff || f.screen < lastScreen ||
            f.source < lastObserved)) {
            Reset();
            return d;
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
            if (pending != AlphaCadenceAction::None) locked = true;
            pending = AlphaCadenceAction::None;
            detour = 0;
            streak = 0;
            learn = 0;
            quietUntil = ctx.now + 3 * s.frequency;
        }
        const bool natural = lastScreen && (c.held != counts.held || c.discarded != counts.discarded ||
            c.repeated != counts.repeated);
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
        if (!base) {
            // A late startup can settle with a genuine extra source.
            // Require both the age of the next queued picture and stable
            // excess for two seconds before discounting exactly one period.
            // Never count the intentionally protected reserve as surplus.
            if (fresh && ctx.now >= quietUntil && f.screen - c.cutoff >= 2 * s.frequency) {
                const bool normal = i.queueDepth == reserve;
                const bool excess = i.queueDepth == reserve + 1 &&
                    i.oldestQueuedAgeMs >= (reserve - 0.25) * period &&
                    f.totalMs > (reserve + 2.0) * period && f.leadMs > 1.25 * period;
                if (!normal && !excess) {
                    learn = 0;
                    return d;
                }
                if (learn && (excess != learningExtra || std::abs(f.totalMs - mean) > 0.20 * period))
                    learn = 0;
                if (!learn) {
                    learningExtra = excess;
                    learningStart = f.screen;
                }
                mean += (f.totalMs - mean) / ++learn;
                if (learn >= 10 && (!excess || f.screen - learningStart >= 2 * s.frequency))
                    base = mean - (excess ? period : 0);
            }
            return d;
        }
        d.timingStatus = locked ? AlphaCadenceTimingStatus::Incompatible :
            pending != AlphaCadenceAction::None ? AlphaCadenceTimingStatus::Verifying :
            AlphaCadenceTimingStatus::Matched;
        const double phase = (f.totalMs - base) / period;
        d.phaseFrames = diag.phaseFrames = phase;
        diag.rawMismatchPpm = (i.captureRateHz / i.displayRateHz - 1) * 1e6;
        if (pending != AlphaCadenceAction::None) {
            // Ignore old reports still in flight. An unverified correction
            // cannot authorize another attempt.
            if (!fresh || f.source <= actedSource || f.screen <= actedAt) return d;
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
            }
            pending = AlphaCadenceAction::None;
            streak = 0;
            return d;
        }
        // A long shot can carry the measured delay past one refresh before
        // a cut arrives in either direction. Keep the same plausibility bound
        // for both. Each step still needs its own fresh cut and verification.
        const double drift = std::abs(phase);
        if (locked || ctx.now < quietUntil || drift < 0.65 || drift > 3.5 || natural) {
            streak = 0;
            return d;
        }
        const auto direction = phase > 0 ? AlphaCadenceAction::Drop : AlphaCadenceAction::Repeat;
        if (fresh) {
            if (direction != candidate) streak = 0;
            candidate = direction;
            if (streak < 3) ++streak;
        }
        if (streak < 3 || candidate != direction || !ctx.readyNext || c.displayed < 10 ||
            ctx.now - f.screen > s.frequency / 2) return d;
        d.due = d.planned = true;
        d.predictedAction = direction;
        d.blockReason = AlphaCadenceBlockReason::WaitingForFreshScene;
        if (!cut) return d;
        if (direction == AlphaCadenceAction::Drop &&
            (i.queueDepth < reserve || f.leadMs < 1.25 * period)) {
            d.blockReason = AlphaCadenceBlockReason::DropPresentationDebtMissing;
            return d;
        }
        if (direction == AlphaCadenceAction::Repeat && (!ctx.spaceForRepeat || i.queueDepth > reserve)) {
            d.blockReason = AlphaCadenceBlockReason::RepeatQueueNotBelowDesired;
            return d;
        }
        // A drop immediately consumes the following source on this slot.
        // A repeat needs the current planes to stay resident. A cold cut is
        // spent, but ordinary current-source rendering must still proceed.
        if (direction==AlphaCadenceAction::Drop ? !ctx.dropPrepared : !ctx.repeatPrepared)
            return d;
        d.action = pending = direction;
        diag.sceneAuthorized = true;
        d.verificationPending = true;
        d.timingStatus = AlphaCadenceTimingStatus::Verifying;
        d.blockReason = AlphaCadenceBlockReason::None;
        actedAt = ctx.now;
        actedPhase = phase;
        actedGeneration = f.generation;
        actedEpoch = f.epoch;
        actedFrequency = s.frequency;
        actedPeriod = period;
        actedSource = i.sourceSequence;
        quietUntil = ctx.now + 5 * s.frequency;
        streak = 0;
        return d;
    }
private:
    static bool MatchedRates(double captureHz, double displayHz) {
        // Use VP's supported cadence range and the same one-to-one test
        // used for source presentation. Fractional rates remain distinct.
        return captureHz >= 10.0 && captureHz <= 240.0 &&
            displayHz >= 10.0 && displayHz <= 500.0 &&
            PresentationConfig::MatchedSourceRate(captureHz, displayHz);
    }
    double referenceHz = 0;
    uint64_t generation = 0, revision = 0, viewport = 0, lastInput = 0, lastCut = 0;
    uint64_t actedGeneration = 0, actedEpoch = 0;
    int64_t actedFrequency = 0;
    double actedPeriod = 0;
    uint64_t lastObserved = 0, actedSource = 0;
    uintptr_t chain = 0;
    size_t reserve = 0;
    uint32_t mode = 0, streak = 0, learn = 0;
    DisplayCountersV1 counts{};
    int64_t lastScreen = 0, quietUntil = 0, actedAt = 0, detour = 0;
    double mean = 0, base = 0, actedPhase = 0;
    bool locked = false, learningExtra = false;
    int64_t learningStart = 0;
    AlphaCadenceAction candidate = AlphaCadenceAction::None, pending = AlphaCadenceAction::None;
};
