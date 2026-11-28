#pragma once

#include "OutputCorrelationTrace.h"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdint>
#include <cstring>

// Render-thread-owned, opt-in diagnostics. Holds a bounded pre/post output
// history. No readback, wait, new GPU query, file I/O per draw or mutation of
// rendering decisions. Every row is evidence observed by the host, not an
// assertion about libplacebo's internal cache or physical scanout.
class OutputIncidentTrace {
public:
    static constexpr size_t Capacity = 64;
    // At 24 to 60 Hz, nine outputs normally cover three source intervals.
    static constexpr uint64_t Before = 9, After = 9;
    static constexpr unsigned MaxIncidentsPerWindow = 3;
    static constexpr uint64_t WindowMs = 5000;

    struct Rect { float x0=0, y0=0, x1=0, y1=0; };
    struct Record {
        OutputCorrelationTrace::Record base{};
        uint32_t processId = 0;
        // A process-unique renderer identifier owned by the enclosing Impl.
        // Its lifetime must extend until Flush/destruction.
        const char* rendererInstance = "";
        uint64_t attemptId = 0;
        uint64_t contextFingerprint = 0; // 0 means unavailable.
        uint64_t sourceRendererCreations = 0, sourceRendererHistoryFlushes = 0;
        bool cachedDisplayRepeat = false;
        bool contextInherited = false;
        bool peakEnabledKnown = false, peakEnabled = false;
        // 0 unknown, 1 submitted, 2 render failed, 3 submit failed, 4 unsubmitted.
        int attemptOutcome = 0;
        int unsubmittedReason = 0;
        // -1 unknown, 0 no accepted frame, 1 accepted normal,
        // 2 accepted black clear. Present ID is independently qualified.
        int frameSubmitState = -1;
        bool presentIdKnown = false;
        uint64_t floorSignature = 0;
        double floorPts = 0;
        int floorField = -1; // -1 unknown, -2 progressive, 0/1 field.
        bool floorPacketComplete = false, floorPacketHasSubtitle = false;
        uint64_t selectedSignature = 0;
        int selectedField = -1;
        bool selectedPacketComplete = false, selectedPacketHasSubtitle = false;
        const char* fallbackReason = nullptr; // Process-lifetime literal or null.
        // Floor cue is never inferred from incoming-source state. 0 unknown,
        // 1 present, 2 confirmed absent. The reason is caller-defined.
        int floorCueStatus = 0;
        // 0 not applicable, 1 no floor, 2 no fact, 3 identity mismatch,
        // 4 context mismatch, 5 no mapping, 6 exact absent, 7 qualified
        // present, 8 unknown. These are source-fact classifications only.
        int floorProofReason = 0;
        bool floorSourceFactFound = false;
        bool floorSnapshotMatching = false;
        bool floorFactConfirmedAbsent = false, floorProofIdentityMatch = false, floorProofContextMatch = false;
        uint64_t floorProofSource = 0, floorProofGeneration = 0;
        uint64_t floorProofPolicy = 0, floorProofContinuity = 0;
        uint64_t floorProofFormat = 0, floorProofViewport = 0, floorProofContract = 0;
        uint64_t floorProofSourceFrame = 0, floorProofCaptureTimestamp = 0, floorProofAnalysisDomain = 0;
        Rect sourceCrop{}, targetCrop{}, peakCrop{};
    };

    // Attempt correlation and candidate evidence are captured as supplied.
    // tick is monotonic milliseconds and need not share the QPC clock domain.
    void Observe(const Record& record, uint64_t tick) {
        if (!announced) {
            DebugLog::Log("VP incident enabled: schema=1 process=%u renderer=%s marker_scope=first_bound_observation scope=bounded_host_observation transport_loss=unknown",
                record.processId,record.rendererInstance?record.rendererInstance:"");
            announced=true;
        }
        if (hasContext && !SameContext(record, context)) {
            if (pending) PrepareEmit("context-change", true);
            ClearHistory();
        }
        if (!hasContext || !SameContext(record, context)) {
            context = record;
            hasContext = true;
        }
        RollQuota(tick);
        lastObservedTick=tick;
        ++windowObserved;
        bool duplicate = false;
        uint64_t duplicateSource = 0, duplicateSignature = 0, duplicateInput = 0;
        int duplicateField = -1;
        const auto& dispatch = record.base.dispatch;
        const size_t peakCount = (std::min)(static_cast<size_t>(dispatch.peakCount),
                                            dispatch.peakSources.size());
        if (record.base.dispatchObserved && record.contextFingerprint) {
            for (size_t i=0; i<peakCount && !duplicate; ++i) {
                const auto source = dispatch.peakSources[i];
                const auto signature = dispatch.peakSignatures[i];
                const auto input = dispatch.peakInputSignatures[i];
                const auto field = dispatch.peakFields[i];
                if (!source || !signature || !input || field == -1) { ++unattributablePeaks; continue; }
                if (SeenPeak(record, source, signature, input, field)) {
                    duplicate = true; duplicateSource = source;
                    duplicateSignature = signature; duplicateInput = input; duplicateField = field;
                }
            }
        }
        ++nextSequence;
        auto& slot = slots[static_cast<size_t>(nextSequence % Capacity)];
        if (slot.occupied && pending && slot.sequence >= incidentStart && slot.sequence <= incidentEnd)
            ++overwrittenPending;
        slot = {};
        slot.occupied = true;
        slot.sequence = nextSequence;
        slot.record = record;
        const bool fallback = record.base.subtitleFallback;
        if (fallback) ++windowFallbackTriggers;
        if (duplicate) ++windowDuplicateTriggers;
        if (fallback || duplicate) {
            if (pending) {
                ++mergedTriggers;
                ++windowMerged;
                if (fallback) {incidentFallback=true; ++mergedFallbackTriggers;}
                if (duplicate) {
                    ++mergedDuplicateTriggers;
                    if (!incidentDuplicate) {
                        incidentDuplicateSource=duplicateSource;
                        incidentDuplicateSignature=duplicateSignature;
                        incidentDuplicateInput=duplicateInput;
                        incidentDuplicateField=duplicateField;
                    }
                    incidentDuplicate=true;
                }
            } else if (draining) {
                ++busyDropped;
            } else if (windowAccepted >= MaxIncidentsPerWindow) {
                ++quotaDropped;
            } else {
                ++windowAccepted;
                pending = true;
                incidentId = ++lastIncidentId;
                incidentTrigger = nextSequence;
                incidentStart = nextSequence > Before ? nextSequence-Before : 1;
                initialMissingBefore = nextSequence > Before ? 0 : Before-(nextSequence-1);
                incidentEnd = nextSequence+After;
                incidentFallback = fallback;
                incidentDuplicate = duplicate;
                incidentDuplicateSource = duplicateSource;
                incidentDuplicateSignature = duplicateSignature;
                incidentDuplicateInput = duplicateInput;
                incidentDuplicateField = duplicateField;
                mergedTriggers = mergedFallbackTriggers = mergedDuplicateTriggers = overwrittenPending = 0;
            }
        }
        if (pending && nextSequence >= incidentEnd) PrepareEmit("complete", false);
        DrainOne();
    }

    // Cached display copies are actual outputs but provide no new dispatch,
    // cue proof, floor selection or GPU query. Preserve only previously known
    // context if the generation and viewport still match.
    void ObserveCachedRepeat(const AlphaPresentationRecord& present, uint64_t output,
        uint64_t attemptId, uint64_t tick) {
        Record record{};
        record.base.present=present;
        record.base.output=output;
        record.base.repeated=true;
        record.base.present.callbackQpc=record.base.present.enqueueQpc=record.base.present.dequeueQpc=0;
        record.base.present.queueDepthAfterDequeue=0;
        record.base.present.oldestQueuedAgeMs=0;
        record.base.present.preRender={};
        record.base.present.subtitleSourceSequence=0;
        record.attemptId=attemptId;
        record.attemptOutcome=1;
        record.frameSubmitState=1;
        record.cachedDisplayRepeat=true;
        if (hasContext && context.base.present.generation==present.generation &&
            context.base.present.presentationEpoch==present.presentationEpoch) {
            record.processId=context.processId;
            record.rendererInstance=context.rendererInstance;
            record.contextFingerprint=context.contextFingerprint;
            record.sourceRendererCreations=context.sourceRendererCreations;
            record.sourceRendererHistoryFlushes=context.sourceRendererHistoryFlushes;
            record.base.processingEpoch=context.base.processingEpoch;
            record.base.displayGeneration=context.base.displayGeneration;
            record.base.outputContract=context.base.outputContract;
            record.base.subtitleMode=context.base.subtitleMode;
            record.base.vpOwnedSwapchain=context.base.vpOwnedSwapchain;
            record.base.qpcHz=context.base.qpcHz;
            record.base.path=context.base.path;
            record.base.budgetMs=context.base.budgetMs;
            record.contextInherited=true;
        } else {
            record.base.subtitleMode=-1;
            record.base.path="cached-repeat-context-unknown";
        }
        record.presentIdKnown=record.contextInherited && present.presentId!=0 && !record.base.vpOwnedSwapchain;
        Observe(record,tick);
    }

    // An early exit has no fresh presentation, dispatch, floor or cue proof.
    // Only inherit a previously observed context for the same generation and
    // viewport. If that cannot be established, count the missing observation.
    void ObserveUnsubmitted(uint64_t generation,uint64_t viewport,uint64_t source,
        uint64_t sourceFrame,uint64_t attemptId,int outcome,int reason,int submissionState,uint64_t tick) {
        if (!hasContext || context.base.present.generation!=generation ||
            context.base.present.presentationEpoch!=viewport || outcome<2 || outcome>4) {
            ++unboundUnsubmitted;
            if (submissionState==2) ++unboundAcceptedBlackClear;
            return;
        }
        Record record{};
        record.processId=context.processId;record.rendererInstance=context.rendererInstance;
        record.contextFingerprint=context.contextFingerprint;
        record.sourceRendererCreations=context.sourceRendererCreations;
        record.sourceRendererHistoryFlushes=context.sourceRendererHistoryFlushes;
        record.attemptId=attemptId;record.attemptOutcome=outcome;record.unsubmittedReason=reason;
        record.frameSubmitState=submissionState;record.presentIdKnown=false;
        record.contextInherited=true;
        record.base.present.generation=generation;record.base.present.presentationEpoch=viewport;
        record.base.present.sourceSequence=source;record.base.present.sourceFrameNumber=sourceFrame;
        record.base.processingEpoch=context.base.processingEpoch;
        record.base.displayGeneration=context.base.displayGeneration;
        record.base.outputContract=context.base.outputContract;
        record.base.subtitleMode=context.base.subtitleMode;
        record.base.vpOwnedSwapchain=context.base.vpOwnedSwapchain;
        record.base.qpcHz=context.base.qpcHz;record.base.path=context.base.path;
        record.base.budgetMs=context.base.budgetMs;
        Observe(record,tick);
    }

    // Same matching key as the pre-existing asynchronous GPU timer. A result
    // that arrives after a window was emitted stays explicitly unresolved.
    void ResolveGpu(const AlphaD3D11FrameGpuTimer::Sample& sample) {
        bool matched=false;
        for (auto& slot : slots) {
            if (!slot.occupied) continue;
            const auto& b = slot.record.base;
            if (b.output == sample.submissionSerial && b.present.generation == sample.generation &&
                b.present.sourceSequence == sample.sourceSequence && b.gpuRequested) {
                slot.gpu = sample;
                slot.gpuResolved = true;
                matched=true;
                break;
            }
        }
        for (size_t i=0;i<frozenCount;++i) {
            auto& slot=frozen[i];
            const auto& b=slot.record.base;
            if (slot.occupied && b.output==sample.submissionSerial && b.present.generation==sample.generation &&
                b.present.sourceSequence==sample.sourceSequence && b.gpuRequested) {
                if (i<frozenNext || (i==frozenNext && frozenDetailsPending)) ++gpuLate;
                else {slot.gpu=sample;slot.gpuResolved=true;}
                matched=true;
                break;
            }
        }
        if (!matched) ++gpuUnmatched;
    }

    void Flush() {
        if (pending) PrepareEmit("flush", true);
        while (draining) DrainOne();
        EmitWindowSummary(true,lastObservedTick);
        EmitLoss();
        ClearHistory();
        hasContext = false;
        quotaStarted = false;
        windowObserved = windowFallbackTriggers = windowDuplicateTriggers = windowMerged = 0;
        windowAccepted = 0;
    }

private:
    struct Slot {
        bool occupied = false, gpuResolved = false;
        uint64_t sequence = 0;
        Record record{};
        AlphaD3D11FrameGpuTimer::Sample gpu{};
    };

    static bool SameContext(const Record& a, const Record& b) {
        return a.processId == b.processId &&
            std::strcmp(a.rendererInstance ? a.rendererInstance : "", b.rendererInstance ? b.rendererInstance : "") == 0 &&
            a.base.present.generation == b.base.present.generation &&
            a.base.present.presentationEpoch == b.base.present.presentationEpoch &&
            a.base.processingEpoch == b.base.processingEpoch &&
            a.base.displayGeneration == b.base.displayGeneration &&
            a.base.outputContract == b.base.outputContract &&
            a.contextFingerprint == b.contextFingerprint;
    }

    static bool SameRect(const Rect& a,const Rect& b) {
        return a.x0==b.x0 && a.y0==b.y0 && a.x1==b.x1 && a.y1==b.y1;
    }

    bool SeenPeak(const Record& current, uint64_t source, uint64_t signature, uint64_t input, int field) const {
        for (const auto& slot : slots) {
            if (!slot.occupied || !SameContext(current, slot.record) ||
                current.sourceRendererCreations!=slot.record.sourceRendererCreations ||
                current.sourceRendererHistoryFlushes!=slot.record.sourceRendererHistoryFlushes ||
                !SameRect(current.sourceCrop,slot.record.sourceCrop) ||
                !SameRect(current.targetCrop,slot.record.targetCrop) ||
                !SameRect(current.peakCrop,slot.record.peakCrop) ||
                slot.record.attemptId == current.attemptId || !slot.record.base.dispatchObserved) continue;
            const auto& prior = slot.record.base.dispatch;
            const auto count = (std::min)(static_cast<size_t>(prior.peakCount), prior.peakSources.size());
            for (size_t j=0; j<count; ++j)
                if (prior.peakSources[j] == source && prior.peakSignatures[j] == signature && prior.peakInputSignatures[j] == input &&
                    prior.peakFields[j] == field) return true;
        }
        return false;
    }

    void RollQuota(uint64_t tick) {
        if (!quotaStarted) { quotaStarted = true; quotaStart = tick; return; }
        if (tick >= quotaStart && tick-quotaStart >= WindowMs) {
            EmitWindowSummary(false,tick);
            EmitLoss();
            quotaStart = tick;
            windowAccepted = 0;
            windowObserved = windowFallbackTriggers = windowDuplicateTriggers = windowMerged = 0;
        }
    }

    void EmitWindowSummary(bool final,uint64_t tick) {
        if (!quotaStarted || !windowObserved) return;
        DebugLog::Log("VP incident summary: schema=1 process_at_emit=%u renderer_at_emit=%s scope=may_span_context_changes trigger_categories_overlap=1 elapsed_ms=%llu final=%d observed_bound_attempts=%llu fallback_triggers=%llu duplicate_observed_key_triggers=%llu accepted=%u merged=%llu dropped_quota=%llu dropped_busy=%llu sequence_scope=observed_attempts_including_unsubmitted transport_loss=unknown",
            context.processId,context.rendererInstance?context.rendererInstance:"",
            static_cast<unsigned long long>(tick>=quotaStart?tick-quotaStart:0),final?1:0,static_cast<unsigned long long>(windowObserved),
            static_cast<unsigned long long>(windowFallbackTriggers),static_cast<unsigned long long>(windowDuplicateTriggers),
            windowAccepted,static_cast<unsigned long long>(windowMerged),static_cast<unsigned long long>(quotaDropped),
            static_cast<unsigned long long>(busyDropped));
    }

    void EmitLoss() {
        if (quotaDropped || busyDropped || gpuUnmatched || gpuLate || unattributablePeaks || unboundUnsubmitted || unboundAcceptedBlackClear)
            DebugLog::Log("VP incident loss: schema=1 quota_dropped=%llu busy_dropped=%llu gpu_unmatched=%llu gpu_late=%llu unattributable_peak=%llu unbound_unsubmitted=%llu unbound_accepted_black_clear=%llu unbound_identity_details=unavailable transport_loss=unknown meaning=unavailable_not_zero",
                static_cast<unsigned long long>(quotaDropped), static_cast<unsigned long long>(busyDropped),
                static_cast<unsigned long long>(gpuUnmatched), static_cast<unsigned long long>(gpuLate),
                static_cast<unsigned long long>(unattributablePeaks),static_cast<unsigned long long>(unboundUnsubmitted),
                static_cast<unsigned long long>(unboundAcceptedBlackClear));
        quotaDropped = busyDropped = gpuUnmatched = gpuLate = unattributablePeaks = unboundUnsubmitted = unboundAcceptedBlackClear = 0;
    }

    void ClearHistory() {
        for (auto& slot : slots) slot.occupied = false;
        nextSequence = 0;
    }

    void PrepareEmit(const char* endReason, bool partial) {
        if (!pending) return;
        if (draining) { ++busyDropped; pending=false; return; }
        const uint64_t last = (std::min)(incidentEnd, nextSequence);
        const uint64_t first = (std::max)(incidentStart,
            nextSequence >= Capacity ? nextSequence-Capacity+1 : uint64_t{1});
        frozenFirst=first; frozenLast=last;
        frozenMissingBefore=initialMissingBefore+(first > incidentStart ? first-incidentStart : 0);
        frozenMissingAfter=incidentEnd > last ? incidentEnd-last : 0;
        frozenEndReason=endReason; frozenPartial=partial;
        frozenCount=0; frozenNext=0; frozenHeader=false; frozenDetailsPending=false;
        for (uint64_t sequence=first; sequence<=last && frozenCount<frozen.size(); ++sequence) {
            const auto& slot=slots[static_cast<size_t>(sequence % Capacity)];
            auto& copy=frozen[frozenCount++];
            if (!slot.occupied || slot.sequence!=sequence) {copy={};copy.sequence=sequence;}
            else copy=slot;
        }
        draining=true;
        pending=false;
    }

    void DrainOne() {
        if (!draining) return;
        if (!frozenHeader) {
        DebugLog::Log("VP incident begin: schema=1 id=%llu trigger_sequence=%llu fallback=%d duplicate_peak_same_observed_key=%d duplicate_source=%llu duplicate_packet=%llu duplicate_input=%llu duplicate_field=%d first=%llu last=%llu end=%s partial=%d missing_before=%llu missing_after=%llu merged_triggers=%llu merged_fallback=%llu merged_duplicate=%llu merged_window_scope=first_trigger overwritten_pending=%llu sequence_scope=observed_attempts_including_unsubmitted context_coverage=partial transport_loss=unknown identity=host_observation cache_state=unknown scanout=unknown",
            static_cast<unsigned long long>(incidentId), static_cast<unsigned long long>(incidentTrigger),
            incidentFallback ? 1 : 0, incidentDuplicate ? 1 : 0,
            static_cast<unsigned long long>(incidentDuplicateSource), static_cast<unsigned long long>(incidentDuplicateSignature),
            static_cast<unsigned long long>(incidentDuplicateInput), incidentDuplicateField,
            static_cast<unsigned long long>(frozenFirst), static_cast<unsigned long long>(frozenLast),
            frozenEndReason, frozenPartial ? 1 : 0, static_cast<unsigned long long>(frozenMissingBefore),
            static_cast<unsigned long long>(frozenMissingAfter), static_cast<unsigned long long>(mergedTriggers),
            static_cast<unsigned long long>(mergedFallbackTriggers),static_cast<unsigned long long>(mergedDuplicateTriggers),
            static_cast<unsigned long long>(overwrittenPending));
            frozenHeader=true;
        }
        if (frozenNext<frozenCount) {
            const auto& slot=frozen[frozenNext];
            if (!slot.occupied) {
                DebugLog::Log("VP incident missing row: schema=1 id=%llu sequence=%llu reason=overwritten_or_unavailable",
                    static_cast<unsigned long long>(incidentId), static_cast<unsigned long long>(slot.sequence));
                ++frozenNext;
            } else if (!frozenDetailsPending) {
                LogRow(slot); frozenDetailsPending=true;
            } else {
                LogDetails(slot); frozenDetailsPending=false; ++frozenNext;
            }
        }
        if (frozenNext>=frozenCount) {
            DebugLog::Log("VP incident end: schema=1 id=%llu", static_cast<unsigned long long>(incidentId));
            draining=false;
        }
    }

    void LogRow(const Slot& slot) const {
        const auto& r=slot.record; const auto& b=r.base; const auto& p=b.present;
        const auto& d=b.dispatch; const auto& g=slot.gpu;
        DebugLog::Log("VP incident row: schema=1 id=%llu sequence=%llu process=%u renderer=%s attempt=%llu outcome=%d unsubmitted_reason=%d frame_submit_state=%d outcome_scope=attempt_not_display_drop generation=%llu viewport=%llu epoch=%llu display_generation=%llu contract=%llu context=%llu context_coverage=partial context_inherited=%d source_renderer_creations=%llu source_renderer_history_flushes=%llu source=%llu source_frame=%llu floor=%llu floor_packet=%llu floor_field=%d floor_pts=%.9f floor_packet_complete=%d floor_packet_has_subtitle=%d selected=%llu selected_packet=%llu selected_field=%d selected_packet_complete=%d selected_packet_has_subtitle=%d selected_pts=%.9f cue_source=%llu output=%llu output_pts=%.9f present_id_known=%d present_id=%u path=%s temporal=%d repeat_incoming=%d cached_display_repeat=%d fallback=%d fallback_reason=%s mode=%d composed=%d subtitle_reused=%d floor_status=%d floor_fact_found=%d floor_mapping_match=%d floor_fact_confirmed_absent=%d floor_proof_identity_match=%d floor_proof_context_match=%d floor_reason=%d floor_proof_source=%llu floor_proof_generation=%llu floor_proof_policy=%llu floor_proof_continuity=%llu floor_proof_format_generation=%llu floor_proof_viewport=%llu floor_proof_contract=%llu floor_proof_source_frame=%llu floor_proof_capture_timestamp=%llu floor_proof_analysis_domain=%llu "
            "source_crop=%.3f,%.3f,%.3f,%.3f target_crop=%.3f,%.3f,%.3f,%.3f peak_crop=%.3f,%.3f,%.3f,%.3f peak_enabled_known=%d peak_enabled=%d capture_timestamp=%lld callback_qpc=%lld enqueue_qpc=%lld dequeue_qpc=%lld submit_qpc=%lld swap_end_qpc=%lld qpc_hz=%lld render_ms=%.3f swap_ms=%.3f prep_ms=%.3f cue_ms=%.3f subtitle_prep_ms=%.3f queue_depth=%zu oldest_ms=%.3f draw_calls=%u retry=%d gpu_status=%s gpu_ms=%.3f gpu_core_ms=%.3f gpu_subtitle_ms=%.3f gpu_lag=%llu stats_status=%s stats_scope=libplacebo_unwrapped stats_hr=0x%08X observed_present=%u observed_refresh=%u observed_sync_refresh=%u sync_qpc=%lld active_presenter=%s dispatch_hook=%d callbacks=%u missing_info=%u tag_overflow=%u tag_mismatch=%u peak_count=%u peak_unknown=%u peak_overflow=%u frame_count=%u frame_unknown=%u frame_overflow=%u blend_count=%u candidates=%zu candidate_overflow=%u candidate_tagged=%u candidate_untagged=%u fallback_suppressed=%u flush_reasons=0x%x peak_last_available_ms=%.3f",
            static_cast<unsigned long long>(incidentId), static_cast<unsigned long long>(slot.sequence), r.processId,
            r.rendererInstance ? r.rendererInstance : "", static_cast<unsigned long long>(r.attemptId), r.attemptOutcome,r.unsubmittedReason,r.frameSubmitState,
            static_cast<unsigned long long>(p.generation), static_cast<unsigned long long>(p.presentationEpoch),
            static_cast<unsigned long long>(b.processingEpoch), static_cast<unsigned long long>(b.displayGeneration),
            static_cast<unsigned long long>(b.outputContract), static_cast<unsigned long long>(r.contextFingerprint),
            r.contextInherited?1:0,
            static_cast<unsigned long long>(r.sourceRendererCreations),static_cast<unsigned long long>(r.sourceRendererHistoryFlushes),
            static_cast<unsigned long long>(p.sourceSequence), static_cast<unsigned long long>(p.sourceFrameNumber),
            static_cast<unsigned long long>(b.preFallbackSource), static_cast<unsigned long long>(r.floorSignature), r.floorField, r.floorPts,
            r.floorPacketComplete?1:0,r.floorPacketHasSubtitle?1:0,
            static_cast<unsigned long long>(p.selectedSourceSequence),static_cast<unsigned long long>(r.selectedSignature),r.selectedField,
            r.selectedPacketComplete?1:0,r.selectedPacketHasSubtitle?1:0,p.selectedSourcePts,
            static_cast<unsigned long long>(p.subtitleSourceSequence), static_cast<unsigned long long>(b.output), p.outputPts,
            r.presentIdKnown?1:0,p.presentId,b.path?b.path:"unknown",p.temporalActive?1:0,b.repeated ? 1 : 0, r.cachedDisplayRepeat ? 1 : 0, b.subtitleFallback ? 1 : 0,
            r.fallbackReason?r.fallbackReason:"unknown",b.subtitleMode, b.composed ? 1 : 0,
            b.subtitlePacketReused ? 1 : 0, r.floorCueStatus, r.floorSourceFactFound ? 1 : 0,
            r.floorSnapshotMatching ? 1 : 0,r.floorFactConfirmedAbsent?1:0,r.floorProofIdentityMatch?1:0,r.floorProofContextMatch?1:0,
            r.floorProofReason, static_cast<unsigned long long>(r.floorProofSource),
            static_cast<unsigned long long>(r.floorProofGeneration), static_cast<unsigned long long>(r.floorProofPolicy),
            static_cast<unsigned long long>(r.floorProofContinuity), static_cast<unsigned long long>(r.floorProofFormat),
            static_cast<unsigned long long>(r.floorProofViewport), static_cast<unsigned long long>(r.floorProofContract),
            static_cast<unsigned long long>(r.floorProofSourceFrame),static_cast<unsigned long long>(r.floorProofCaptureTimestamp),
            static_cast<unsigned long long>(r.floorProofAnalysisDomain),
            r.sourceCrop.x0,r.sourceCrop.y0,r.sourceCrop.x1,r.sourceCrop.y1,
            r.targetCrop.x0,r.targetCrop.y0,r.targetCrop.x1,r.targetCrop.y1,
            r.peakCrop.x0,r.peakCrop.y0,r.peakCrop.x1,r.peakCrop.y1,
            r.peakEnabledKnown?1:0,r.peakEnabled?1:0,
            static_cast<long long>(p.captureTimestamp), static_cast<long long>(p.callbackQpc), static_cast<long long>(p.enqueueQpc),
            static_cast<long long>(p.dequeueQpc), static_cast<long long>(p.submitQpc), static_cast<long long>(b.swapEndQpc),
            static_cast<long long>(b.qpcHz), p.renderMs,p.swapBlockMs,b.preparationMs,b.cueMs,b.compositionMs,
            p.queueDepthAfterDequeue,p.oldestQueuedAgeMs,b.drawCalls,b.renderRetried ? 1 : 0,
            slot.gpuResolved ? "resolved" : b.gpuRequested ? "unresolved" : "not_sampled",
            slot.gpuResolved ? g.milliseconds : 0.0, slot.gpuResolved ? g.coreRenderMilliseconds : 0.0,
            slot.gpuResolved ? g.subtitleBlackMilliseconds + g.subtitleGeneratedMilliseconds : 0.0,
            static_cast<unsigned long long>(slot.gpuResolved ? g.lagFrames : 0),
            p.frameStatsDisjoint ? "disjoint" : p.frameStatsAvailable ? "available" : "unavailable",
            static_cast<unsigned>(p.frameStatsResult),p.observedPresentCount,p.observedPresentRefreshCount,p.observedSyncRefreshCount,
            static_cast<long long>(p.observedSyncQpc),b.vpOwnedSwapchain ? "vp_owned" : "libplacebo",
            b.dispatchObserved ? 1 : 0,d.callbackCount,d.missingInfo,d.tagOverflow,d.tagMismatch,d.peakCount,d.peakUnknown,d.peakOverflow,
            d.frameCount,d.frameUnknown,d.frameOverflow,d.blendCount,d.candidateDetailCount,d.candidateDetailOverflow,
            d.candidateTagged,d.candidateUntagged,d.candidatesSuppressedByFallback,d.rendererFlushReasons,
            d.peakLatestAvailableNs/1.0e6);
    }

    void LogDetails(const Slot& slot) const {
        const auto& d=slot.record.base.dispatch;
        char details[2048]{}; size_t used=0; bool detailsTruncated=false;
        const auto append=[&](const char* format, auto... args) {
            if (used>=sizeof(details)) {detailsTruncated=true;return;}
            const int n=std::snprintf(details+used,sizeof(details)-used,format,args...);
            if (n<0 || static_cast<size_t>(n)>=sizeof(details)-used) {
                detailsTruncated=true;used=sizeof(details);details[sizeof(details)-1]='\0';return;
            }
            used+=static_cast<size_t>(n);
        };
        const size_t candidates=(std::min)(d.candidateDetailCount,d.candidateDetails.size());
        for (size_t i=0; i<candidates; ++i) {
            const auto& c=d.candidateDetails[i];
            append("%s%zu:%llu:%llu:%llu:%llu:%d:%.7f:%d",i?",":"",i,
                static_cast<unsigned long long>(c.source),static_cast<unsigned long long>(c.packetSignature),
                static_cast<unsigned long long>(c.inputSignature),static_cast<unsigned long long>(c.mixSignature),
                c.field,c.offset,static_cast<int>(c.status));
        }
        append(" peaks=");
        const size_t peaks=(std::min)(static_cast<size_t>(d.peakCount),d.peakSources.size());
        for (size_t i=0; i<peaks; ++i)
            append("%s%llu:%llu:%llu:%d",i?",":"",static_cast<unsigned long long>(d.peakSources[i]),
                static_cast<unsigned long long>(d.peakSignatures[i]),
                static_cast<unsigned long long>(d.peakInputSignatures[i]),d.peakFields[i]);
        DebugLog::Log("VP incident details: schema=1 id=%llu sequence=%llu candidate_scope=post_support_filter candidate_format=index:source:packet:input:mix:field:offset:status peak_format=source:packet:input:field truncated=%d candidate_list=%s",
            static_cast<unsigned long long>(incidentId),static_cast<unsigned long long>(slot.sequence),detailsTruncated?1:0,details);
    }

    std::array<Slot, Capacity> slots{};
    std::array<Slot, Before+After+1> frozen{};
    Record context{};
    uint64_t nextSequence=0, lastIncidentId=0, incidentId=0, incidentTrigger=0, incidentStart=0, incidentEnd=0;
    uint64_t incidentDuplicateSource=0, incidentDuplicateSignature=0, incidentDuplicateInput=0, quotaStart=0, lastObservedTick=0;
    uint64_t mergedTriggers=0, mergedFallbackTriggers=0, mergedDuplicateTriggers=0, overwrittenPending=0;
    uint64_t initialMissingBefore=0, quotaDropped=0, busyDropped=0, gpuUnmatched=0, gpuLate=0, unattributablePeaks=0, unboundUnsubmitted=0, unboundAcceptedBlackClear=0;
    uint64_t frozenFirst=0, frozenLast=0, frozenMissingBefore=0, frozenMissingAfter=0;
    uint64_t windowObserved=0, windowFallbackTriggers=0, windowDuplicateTriggers=0, windowMerged=0;
    size_t frozenCount=0, frozenNext=0;
    const char* frozenEndReason="";
    unsigned windowAccepted=0;
    int incidentDuplicateField=-1;
    bool pending=false, draining=false, frozenHeader=false, frozenPartial=false, frozenDetailsPending=false, announced=false;
    bool incidentFallback=false, incidentDuplicate=false, hasContext=false, quotaStarted=false;
};
