#pragma once

#include "AlphaD3D11FrameGpuTimer.h"
#include "AlphaPresentationTelemetry.h"
#include "OutputDeadlineTrace.h"
#include <DebugLog.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>

// Optional, render-thread-owned observation only. The caller uses existing
// presentation and asynchronous GPU-query results. No waits, GPU queries,
// source pixel reads, or synchronization are introduced here.
class OutputCorrelationTrace {
public:
    static constexpr size_t Capacity = 512;
    static constexpr size_t MaxDetailRows = 4;

    struct Record {
        AlphaPresentationRecord present{};
        DeadlineDispatchTrace dispatch{};
        uint64_t output = 0;
        uint64_t processingEpoch = 0;
        uint64_t displayGeneration = 0;
        uint64_t outputContract = 0;
        // The caller must supply zero if the pre-fallback source is unknown.
        uint64_t preFallbackSource = 0;
        // cueStatus is caller-defined: 0 unknown, 1 present, 2 confirmed absent.
        uint64_t cueId = 0;
        int cueStatus = 0;
        int subtitleMode = 0;
        unsigned drawCalls = 0;
        bool renderRetried = false;
        int peakSweepPhase = -1; // -1 means unknown.
        int64_t swapEndQpc = 0;
        int64_t qpcHz = 0;
        bool repeated = false;
        bool composed = false;
        bool subtitlePacketReused = false;
        bool subtitleFallback = false;
        bool gpuRequested = false;
        // False means callback instrumentation was unavailable, not a cache hit.
        bool dispatchObserved = false;
        // ObservePresent currently unwraps the libplacebo swapchain even when
        // VP owns the active presenter. Its observations may not match it.
        bool vpOwnedSwapchain = false;
        double budgetMs = 0.0;
        double preparationMs = 0.0;
        double cueMs = 0.0;
        double compositionMs = 0.0;
        const char* path = ""; // Must have process lifetime (normally a literal).
    };

    enum class DeferReason {
        SourcePacketNotReady,
        TemporalOutputDeferred,
        SelectedSnapshotMissing,
        RenderFailed,
        SubmitFailed,
        Other
    };

    // These counters describe deferred attempts, not proven display drops.
    // A source can be attempted more than once. No I/O occurs on this path.
    void Deferred(uint64_t generation, uint64_t source, DeferReason reason) {
        if (deferredTotal && deferredGeneration != generation) FlushWindow();
        if (hasContext && context.present.generation != generation) {
            FlushWindow();
            hasContext = false;
            hasPrevious = false;
            previousStats = {};
        }
        if (!deferredTotal) {
            deferredGeneration = generation;
            deferredFirstSource = source;
        }
        deferredLastSource = source;
        ++deferredTotal;
        switch (reason) {
        case DeferReason::SourcePacketNotReady: ++deferredSourcePacket; break;
        case DeferReason::TemporalOutputDeferred: ++deferredTemporal; break;
        case DeferReason::SelectedSnapshotMissing: ++deferredSnapshot; break;
        case DeferReason::RenderFailed: ++deferredRenderFailed; break;
        case DeferReason::SubmitFailed: ++deferredSubmitFailed; break;
        default: ++deferredOther; break;
        }
    }

    // The host owns the opt-in switch and invokes Observe/ResolveGpu only when
    // enabled. output is a monotonic submission serial within the renderer.
    void Observe(Record record, uint64_t tick) {
        if (deferredTotal && deferredGeneration != record.present.generation) FlushWindow();
        const bool changed = hasContext && !SameContext(record, context);
        if (changed) {
            FlushWindow();
            hasPrevious = false;
            previousStats = {};
            transitionTick = tick;
        }
        if (!hasContext || changed) {
            context = record;
            hasContext = true;
            transitionTick = tick;
        }
        if (!windowOutputs) windowStart = tick;
        record.path = record.path ? record.path : "";
        const size_t index = static_cast<size_t>(record.output % Capacity);
        Slot& slot = slots[index];
        if (slot.occupied) ++overwritten;
        slot = {};
        slot.occupied = true;
        slot.record = record;
        slot.transitionAgeMs = tick >= transitionTick ? tick - transitionTick : 0;
        if (hasPrevious && record.qpcHz > 0 && record.present.submitQpc > previousSubmitQpc) {
            slot.gapKnown = true;
            slot.submitGapMs = double(record.present.submitQpc - previousSubmitQpc) * 1000.0 / double(record.qpcHz);
        }
        previousSubmitQpc = record.present.submitQpc;
        hasPrevious = record.present.submitQpc > 0;
        const auto& present = record.present;
        if (present.frameStatsAvailable && !present.frameStatsDisjoint) {
            slot.statsAvailable = true;
            if (previousStats.valid && present.observedPresentCount >= previousStats.present &&
                present.observedPresentRefreshCount >= previousStats.refresh &&
                present.observedSyncRefreshCount >= previousStats.syncRefresh &&
                present.observedSyncQpc >= previousStats.syncQpc) {
                slot.statsDeltaKnown = true;
                slot.presentDelta = present.observedPresentCount - previousStats.present;
                slot.refreshDelta = present.observedPresentRefreshCount - previousStats.refresh;
                slot.syncRefreshDelta = present.observedSyncRefreshCount - previousStats.syncRefresh;
                slot.syncQpcDelta = present.observedSyncQpc - previousStats.syncQpc;
                slot.statsDuplicate = !slot.presentDelta && !slot.refreshDelta &&
                    !slot.syncRefreshDelta && !slot.syncQpcDelta;
            } else if (previousStats.valid) {
                slot.statsRegressed = true;
            }
            previousStats = {true, present.observedPresentCount,
                present.observedPresentRefreshCount, present.observedSyncRefreshCount,
                present.observedSyncQpc};
        } else {
            previousStats = {};
        }
        ++windowOutputs;
        if (tick >= windowStart && tick - windowStart >= 5000) FlushWindow();
    }

    // Cached display copies have no new render dispatch, GPU query, queue
    // timing or current subtitle proof. Preserve a matching presentation
    // context without treating the source's earlier work as a new event.
    void ObserveCachedRepeat(Record record, uint64_t tick) {
        if (hasContext && context.present.generation == record.present.generation &&
            context.present.presentationEpoch == record.present.presentationEpoch) {
            record.processingEpoch = context.processingEpoch;
            record.displayGeneration = context.displayGeneration;
            record.outputContract = context.outputContract;
            record.subtitleMode = context.subtitleMode;
            record.path = context.path;
            record.budgetMs = context.budgetMs;
            record.vpOwnedSwapchain = context.vpOwnedSwapchain;
        } else {
            record.processingEpoch = 0;
            record.displayGeneration = 0;
            record.outputContract = 0;
            record.subtitleMode = -1;
            record.path = "cached-repeat-context-unknown";
            record.budgetMs = 0;
        }
        record.repeated = true;
        record.preFallbackSource = 0;
        record.cueId = 0;
        record.cueStatus = 0;
        record.composed = false;
        record.subtitlePacketReused = false;
        record.subtitleFallback = false;
        record.dispatchObserved = false;
        record.drawCalls = 0;
        record.renderRetried = false;
        record.peakSweepPhase = -1;
        record.dispatch = {};
        record.gpuRequested = false;
        record.preparationMs = record.cueMs = record.compositionMs = 0;
        record.present.callbackQpc = record.present.enqueueQpc = record.present.dequeueQpc = 0;
        record.present.queueDepthAfterDequeue = 0;
        record.present.oldestQueuedAgeMs = 0;
        record.present.preRender = {};
        Observe(record, tick);
    }

    void ObserveCachedRepeat(const AlphaPresentationRecord& present,
        uint64_t output, uint64_t tick) {
        Record record{};
        record.present = present;
        record.output = output;
        record.qpcHz = hasContext ? context.qpcHz : 0;
        ObserveCachedRepeat(record, tick);
    }

    // Results may arrive out of order. An overwritten or already flushed
    // output stays unresolved; never attach its sample to another submission.
    void ResolveGpu(const AlphaD3D11FrameGpuTimer::Sample& sample) {
        Slot& slot = slots[static_cast<size_t>(sample.submissionSerial % Capacity)];
        if (!slot.occupied || slot.record.output != sample.submissionSerial ||
            slot.record.present.generation != sample.generation ||
            slot.record.present.sourceSequence != sample.sourceSequence) {
            ++gpuUnmatched;
            return;
        }
        slot.gpu = sample;
        slot.gpuResolved = true;
    }

    // Flush on output retirement. Unresolved samples remain explicitly unknown.
    void Flush() { FlushWindow(); hasContext = false; hasPrevious = false; previousStats = {}; }

private:
    struct StatsIdentity {
        bool valid = false;
        uint32_t present = 0, refresh = 0, syncRefresh = 0;
        int64_t syncQpc = 0;
    };
    struct Slot {
        bool occupied = false;
        bool gpuResolved = false;
        bool gapKnown = false;
        bool statsAvailable = false;
        bool statsDeltaKnown = false;
        bool statsDuplicate = false;
        bool statsRegressed = false;
        uint64_t transitionAgeMs = 0;
        uint32_t presentDelta = 0, refreshDelta = 0, syncRefreshDelta = 0;
        int64_t syncQpcDelta = 0;
        double submitGapMs = 0.0;
        Record record{};
        AlphaD3D11FrameGpuTimer::Sample gpu{};
    };

    static bool SameContext(const Record& a, const Record& b) {
        const char* ap = a.path ? a.path : "";
        const char* bp = b.path ? b.path : "";
        return a.present.generation == b.present.generation &&
            a.present.presentationEpoch == b.present.presentationEpoch &&
            a.processingEpoch == b.processingEpoch &&
            a.displayGeneration == b.displayGeneration &&
            a.outputContract == b.outputContract && a.subtitleMode == b.subtitleMode &&
            a.vpOwnedSwapchain == b.vpOwnedSwapchain &&
            a.present.temporalActive == b.present.temporalActive && std::strcmp(ap,bp) == 0;
    }

    void LogRow(const Slot& slot, const char* reason) const {
        const auto& r = slot.record;
        const auto& p = r.present;
        const auto& d = r.dispatch;
        const auto& g = slot.gpu;
        DebugLog::Log(
            "VP output trace row: schema=1 reason=%s generation=%llu viewport=%llu processing_epoch=%llu display_generation=%llu output_contract=%llu transition_age_ms=%llu source=%llu source_frame=%llu selected=%llu pre_fallback_source=%llu cue_source=%llu current_cue_id=%llu current_cue_status=%d current_cue_scope=incoming_source output=%llu selected_pts=%.6f output_pts=%.6f path=%s temporal=%d repeat=%d fallback=%d mode=%d composed=%d subtitle_reused=%d "
            "queue_depth=%zu oldest_ms=%.3f preview_wait_ms=%.3f dequeue_wait_ms=%.3f render_lock_ms=%.3f lookahead_ms=%.3f conversion_ms=%.3f prep_ms=%.3f cue_ms=%.3f subtitle_prep_ms=%.3f render_ms=%.3f swap_ms=%.3f output_budget_ms=%.3f submit_gap_known=%d submit_gap_ms=%.3f "
            "capture_timestamp=%lld callback_qpc=%lld enqueue_qpc=%lld dequeue_qpc=%lld submit_qpc=%lld swap_end_qpc=%lld qpc_hz=%lld present_id=%u observed_present=%u observed_refresh=%u observed_sync_refresh=%u sync_qpc=%lld stats_status=%s stats_scope=libplacebo_unwrapped active_presenter=%s stats_hr=0x%08X stats_delta_known=%d stats_duplicate=%d stats_regressed=%d present_delta=%u refresh_delta=%u sync_refresh_delta=%u sync_qpc_delta=%lld "
            "gpu_status=%s gpu_total_ms=%.3f gpu_core_ms=%.3f gpu_upload_ms=%.3f gpu_overlay_ms=%.3f gpu_subtitle_ms=%.3f gpu_lag_frames=%llu "
            "draw_calls=%u render_retried=%d peak_sweep_phase=%d dispatch_hook_enabled=%d callbacks=%u missing_info=%u frame_redraws=%u frame_unknown=%u frame_overflow=%u frame_sources=%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu peak_dispatches=%u peak_unknown=%u peak_overflow=%u peak_sources=%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu blend_dispatches=%u candidate_count=%zu candidate_overflow=%u candidate_tagged=%u candidate_untagged=%u candidates=%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu tag_overflow=%u tag_mismatch=%u peak_shader_last_available_ms=%.3f",
            reason, static_cast<unsigned long long>(p.generation), static_cast<unsigned long long>(p.presentationEpoch),
            static_cast<unsigned long long>(r.processingEpoch), static_cast<unsigned long long>(r.displayGeneration),
            static_cast<unsigned long long>(r.outputContract), static_cast<unsigned long long>(slot.transitionAgeMs),
            static_cast<unsigned long long>(p.sourceSequence), static_cast<unsigned long long>(p.sourceFrameNumber),
            static_cast<unsigned long long>(p.selectedSourceSequence), static_cast<unsigned long long>(r.preFallbackSource),
            static_cast<unsigned long long>(p.subtitleSourceSequence), static_cast<unsigned long long>(r.cueId), r.cueStatus,
            static_cast<unsigned long long>(r.output), p.selectedSourcePts, p.outputPts, r.path,
            p.temporalActive ? 1 : 0, r.repeated ? 1 : 0, r.subtitleFallback ? 1 : 0, r.subtitleMode,
            r.composed ? 1 : 0, r.subtitlePacketReused ? 1 : 0, p.queueDepthAfterDequeue, p.oldestQueuedAgeMs,
            p.preRender.previewWaitMs, p.preRender.dequeueWaitMs, p.preRender.renderLockWaitMs,
            p.preRender.lookaheadMs, p.conversionCpuMs, r.preparationMs, r.cueMs, r.compositionMs,
            p.renderMs, p.swapBlockMs, r.budgetMs, slot.gapKnown ? 1 : 0, slot.submitGapMs,
            static_cast<long long>(p.captureTimestamp), static_cast<long long>(p.callbackQpc),
            static_cast<long long>(p.enqueueQpc), static_cast<long long>(p.dequeueQpc),
            static_cast<long long>(p.submitQpc), static_cast<long long>(r.swapEndQpc), static_cast<long long>(r.qpcHz),
            p.presentId, p.observedPresentCount, p.observedPresentRefreshCount, p.observedSyncRefreshCount,
            static_cast<long long>(p.observedSyncQpc), p.frameStatsDisjoint ? "disjoint" : slot.statsAvailable ? "available" : "unavailable",
            r.vpOwnedSwapchain ? "vp_owned" : "libplacebo",
            static_cast<unsigned>(p.frameStatsResult), slot.statsDeltaKnown ? 1 : 0, slot.statsDuplicate ? 1 : 0,
            slot.statsRegressed ? 1 : 0, slot.presentDelta, slot.refreshDelta, slot.syncRefreshDelta,
            static_cast<long long>(slot.syncQpcDelta), slot.gpuResolved ? "resolved" : r.gpuRequested ? "unresolved" : "not_sampled",
            slot.gpuResolved ? g.milliseconds : 0.0, slot.gpuResolved ? g.coreRenderMilliseconds : 0.0,
            slot.gpuResolved ? g.sourceUploadMilliseconds : 0.0, slot.gpuResolved ? g.overlayUploadMilliseconds : 0.0,
            slot.gpuResolved ? g.subtitleBlackMilliseconds + g.subtitleGeneratedMilliseconds : 0.0,
            static_cast<unsigned long long>(slot.gpuResolved ? g.lagFrames : 0), r.drawCalls, r.renderRetried ? 1 : 0,
            r.peakSweepPhase, r.dispatchObserved ? 1 : 0,
            d.callbackCount, d.missingInfo, d.frameCount, d.frameUnknown, d.frameOverflow,
            static_cast<unsigned long long>(d.frameSources[0]), static_cast<unsigned long long>(d.frameSources[1]),
            static_cast<unsigned long long>(d.frameSources[2]), static_cast<unsigned long long>(d.frameSources[3]),
            static_cast<unsigned long long>(d.frameSources[4]), static_cast<unsigned long long>(d.frameSources[5]),
            static_cast<unsigned long long>(d.frameSources[6]), static_cast<unsigned long long>(d.frameSources[7]),
            d.peakCount, d.peakUnknown, d.peakOverflow,
            static_cast<unsigned long long>(d.peakSources[0]), static_cast<unsigned long long>(d.peakSources[1]),
            static_cast<unsigned long long>(d.peakSources[2]), static_cast<unsigned long long>(d.peakSources[3]),
            static_cast<unsigned long long>(d.peakSources[4]), static_cast<unsigned long long>(d.peakSources[5]),
            static_cast<unsigned long long>(d.peakSources[6]), static_cast<unsigned long long>(d.peakSources[7]),
            d.blendCount, d.candidateCount, d.candidateOverflow, d.candidateTagged, d.candidateUntagged,
            static_cast<unsigned long long>(d.mixCandidates[0]), static_cast<unsigned long long>(d.mixCandidates[1]),
            static_cast<unsigned long long>(d.mixCandidates[2]), static_cast<unsigned long long>(d.mixCandidates[3]),
            static_cast<unsigned long long>(d.mixCandidates[4]), static_cast<unsigned long long>(d.mixCandidates[5]),
            static_cast<unsigned long long>(d.mixCandidates[6]), static_cast<unsigned long long>(d.mixCandidates[7]),
            d.tagOverflow, d.tagMismatch, d.peakLatestAvailableNs / 1.0e6);
    }

    void FlushWindow() {
        if (!windowOutputs && !deferredTotal) return;
        if (deferredTotal) {
            DebugLog::Log("VP output trace deferred: schema=1 generation=%llu first_source=%llu last_source=%llu attempts=%llu source_packet_not_ready=%llu temporal_output_deferred=%llu selected_snapshot_missing=%llu render_failed=%llu submit_failed=%llu other=%llu scope=attempts_not_display_drops",
                static_cast<unsigned long long>(deferredGeneration),
                static_cast<unsigned long long>(deferredFirstSource),
                static_cast<unsigned long long>(deferredLastSource),
                static_cast<unsigned long long>(deferredTotal),
                static_cast<unsigned long long>(deferredSourcePacket),
                static_cast<unsigned long long>(deferredTemporal),
                static_cast<unsigned long long>(deferredSnapshot),
                static_cast<unsigned long long>(deferredRenderFailed),
                static_cast<unsigned long long>(deferredSubmitFailed),
                static_cast<unsigned long long>(deferredOther));
            deferredTotal = deferredSourcePacket = deferredTemporal = deferredSnapshot = 0;
            deferredRenderFailed = deferredSubmitFailed = deferredOther = 0;
            deferredGeneration = deferredFirstSource = deferredLastSource = 0;
        }
        if (!windowOutputs) return;
        uint64_t retained = 0, gpuRequested = 0, gpuResolved = 0, statsAvailable = 0;
        uint64_t statsDisjoint = 0, statsDuplicate = 0, statsRegressed = 0;
        uint64_t repeats = 0, fallbacks = 0, callbackUnavailable = 0, outputsNoCallback = 0;
        uint64_t callbacks = 0, frameRedraws = 0, frameUnknown = 0, frameOverflow = 0;
        uint64_t peaks = 0, peakUnknown = 0, peakOverflow = 0, blends = 0, candidateOverflow = 0;
        uint64_t candidateTagged = 0, candidateUntagged = 0;
        uint64_t peakRepeatAcrossOutputs = 0, peakRepeatSameOutput = 0, peakSourceUntracked = 0;
        std::array<uint64_t, Capacity> seenPeakSources{};
        std::array<uint64_t, Capacity> seenPeakOutputs{};
        size_t seenPeakCount = 0;
        const Slot* worstGap = nullptr;
        const Slot* worstRender = nullptr;
        const Slot* worstGpu = nullptr;
        const Slot* lastFallback = nullptr;
        for (const auto& slot : slots) {
            if (!slot.occupied) continue;
            ++retained;
            const auto& r = slot.record;
            const auto& p = r.present;
            repeats += r.repeated ? 1 : 0;
            fallbacks += r.subtitleFallback ? 1 : 0;
            if (r.subtitleFallback && (!lastFallback || r.output > lastFallback->record.output)) lastFallback = &slot;
            gpuRequested += r.gpuRequested ? 1 : 0;
            gpuResolved += slot.gpuResolved ? 1 : 0;
            statsAvailable += slot.statsAvailable ? 1 : 0;
            statsDisjoint += p.frameStatsDisjoint ? 1 : 0;
            statsDuplicate += slot.statsDuplicate ? 1 : 0;
            statsRegressed += slot.statsRegressed ? 1 : 0;
            if (slot.gapKnown && (!worstGap || slot.submitGapMs > worstGap->submitGapMs)) worstGap = &slot;
            if (!worstRender || p.renderMs > worstRender->record.present.renderMs) worstRender = &slot;
            if (slot.gpuResolved && (!worstGpu || slot.gpu.milliseconds > worstGpu->gpu.milliseconds)) worstGpu = &slot;
            if (!r.dispatchObserved) { ++callbackUnavailable; continue; }
            const auto& d = r.dispatch;
            callbacks += d.callbackCount;
            if (!d.callbackCount) ++outputsNoCallback;
            frameRedraws += d.frameCount; frameUnknown += d.frameUnknown; frameOverflow += d.frameOverflow;
            peaks += d.peakCount; peakUnknown += d.peakUnknown; peakOverflow += d.peakOverflow;
            blends += d.blendCount; candidateOverflow += d.candidateOverflow;
            candidateTagged += d.candidateTagged; candidateUntagged += d.candidateUntagged;
            const size_t listed = (std::min)(static_cast<size_t>(d.peakCount), d.peakSources.size());
            for (size_t i=0; i<listed; ++i) {
                const uint64_t source = d.peakSources[i];
                if (!source) continue; // Already included in peakUnknown.
                // Fixed probes bound summary overhead on the presentation thread.
                // A saturated/colliding table is reported as untracked, not a hit.
                const size_t first = static_cast<size_t>((source * 11400714819323198485ull) % Capacity);
                bool tracked = false;
                for (size_t probe = 0; probe < 16; ++probe) {
                    const size_t index = (first + probe) % Capacity;
                    if (seenPeakSources[index] == source) {
                        if (seenPeakOutputs[index] == r.output) ++peakRepeatSameOutput;
                        else ++peakRepeatAcrossOutputs;
                        seenPeakOutputs[index] = r.output;
                        tracked = true;
                        break;
                    }
                    if (!seenPeakSources[index]) {
                        seenPeakSources[index] = source;
                        seenPeakOutputs[index] = r.output;
                        ++seenPeakCount;
                        tracked = true;
                        break;
                    }
                }
                if (!tracked) ++peakSourceUntracked;
            }
        }
        DebugLog::Log("VP output trace summary: schema=1 generation=%llu viewport=%llu processing_epoch=%llu display_generation=%llu output_contract=%llu mode=%d path=%s temporal=%d outputs=%llu retained=%llu overwritten=%llu repeats_retained=%llu fallbacks_retained=%llu gpu_requested_retained=%llu gpu_resolved_retained=%llu gpu_unmatched_or_late=%llu stats_available_retained=%llu stats_disjoint_retained=%llu stats_duplicate_retained=%llu stats_regressed_retained=%llu callback_unavailable_retained=%llu outputs_no_callback_retained=%llu callbacks_retained=%llu frame_redraws_retained=%llu frame_unknown_retained=%llu frame_overflow_retained=%llu peak_dispatches_observed_retained=%llu peak_unknown_retained=%llu peak_overflow_retained=%llu peak_unique_sources_retained=%zu peak_same_source_cross_output_retained=%llu peak_same_source_same_output_retained=%llu peak_source_untracked_retained=%llu blend_dispatches_retained=%llu candidate_overflow_retained=%llu candidate_tagged_retained=%llu candidate_untagged_retained=%llu scope=bounded_window_retained_rows peak_source_id_field_unknown=1 peak_source_probe_limit=16 missing_is_unknown=1 submit_is_not_scanout=1",
            static_cast<unsigned long long>(context.present.generation), static_cast<unsigned long long>(context.present.presentationEpoch),
            static_cast<unsigned long long>(context.processingEpoch), static_cast<unsigned long long>(context.displayGeneration),
            static_cast<unsigned long long>(context.outputContract), context.subtitleMode, context.path ? context.path : "",
            context.present.temporalActive ? 1 : 0, static_cast<unsigned long long>(windowOutputs), static_cast<unsigned long long>(retained),
            static_cast<unsigned long long>(overwritten), static_cast<unsigned long long>(repeats), static_cast<unsigned long long>(fallbacks),
            static_cast<unsigned long long>(gpuRequested), static_cast<unsigned long long>(gpuResolved), static_cast<unsigned long long>(gpuUnmatched),
            static_cast<unsigned long long>(statsAvailable), static_cast<unsigned long long>(statsDisjoint),
            static_cast<unsigned long long>(statsDuplicate), static_cast<unsigned long long>(statsRegressed),
            static_cast<unsigned long long>(callbackUnavailable), static_cast<unsigned long long>(outputsNoCallback),
            static_cast<unsigned long long>(callbacks),
            static_cast<unsigned long long>(frameRedraws), static_cast<unsigned long long>(frameUnknown), static_cast<unsigned long long>(frameOverflow),
            static_cast<unsigned long long>(peaks), static_cast<unsigned long long>(peakUnknown), static_cast<unsigned long long>(peakOverflow),
            seenPeakCount, static_cast<unsigned long long>(peakRepeatAcrossOutputs), static_cast<unsigned long long>(peakRepeatSameOutput),
            static_cast<unsigned long long>(peakSourceUntracked),
            static_cast<unsigned long long>(blends), static_cast<unsigned long long>(candidateOverflow),
            static_cast<unsigned long long>(candidateTagged), static_cast<unsigned long long>(candidateUntagged));
        std::array<const Slot*, MaxDetailRows> selected{worstGap,worstRender,worstGpu,lastFallback};
        const char* reasons[MaxDetailRows] = {"max_submit_gap","max_render","max_resolved_gpu","last_subtitle_fallback"};
        for (size_t i=0;i<selected.size();++i) {
            if (!selected[i]) continue;
            bool duplicate = false;
            for (size_t j=0;j<i;++j) if (selected[i] == selected[j]) duplicate = true;
            if (!duplicate) LogRow(*selected[i], reasons[i]);
        }
        // Each slot is fully reset before reuse. Avoid a large temporary array
        // and needless writes on the presentation thread during a flush.
        for (auto& slot : slots) slot.occupied = false;
        windowOutputs = 0;
        overwritten = 0;
        gpuUnmatched = 0;
    }

    std::array<Slot, Capacity> slots{};
    Record context{};
    StatsIdentity previousStats{};
    uint64_t windowOutputs = 0, overwritten = 0, gpuUnmatched = 0;
    uint64_t windowStart = 0, transitionTick = 0;
    uint64_t deferredGeneration = 0, deferredFirstSource = 0, deferredLastSource = 0;
    uint64_t deferredTotal = 0, deferredSourcePacket = 0, deferredTemporal = 0;
    uint64_t deferredSnapshot = 0, deferredRenderFailed = 0, deferredSubmitFailed = 0, deferredOther = 0;
    int64_t previousSubmitQpc = 0;
    bool hasContext = false, hasPrevious = false;
};
