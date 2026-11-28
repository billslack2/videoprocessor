#pragma once

#include <libplacebo/renderer.h>
#include <libplacebo/dispatch.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>

// Per-render callback observations. Source identities are valid only while
// a locally owned packet is being acquired or an explicit source is rendered.
// A missing callback is not evidence that a source was cached.
struct DeadlineDispatchTrace {
    using Callback = void (*)(void*, const pl_render_info*);
    // 0 signature and -1 field mean unknown, not a cache hit. Progressive
    // packets use -2; interlaced field indices use 0 and 1.
    static constexpr int UnknownField = -1;
    static constexpr int ProgressiveField = -2;
    enum class CandidateStatus : uint8_t {
        Admitted, IncompletePacket, IncompatibleGeometry, ProcessingFailed
    };
    struct CandidateDetail {
        uint64_t source = 0, packetSignature = 0, inputSignature = 0, mixSignature = 0;
        int field = UnknownField;
        double offset = 0.0; // mixer units, not absolute PTS
        CandidateStatus status = CandidateStatus::Admitted;
    };
    enum RendererFlushReason : uint32_t {
        FlushNone = 0, FlushExitCompleteMode = 1u << 0,
        FlushEnterCompleteMode = 1u << 1, FlushProcessingEpoch = 1u << 2
    };
    Callback downstream = nullptr;
    void* downstreamData = nullptr;
    uint64_t currentSource = 0;
    uint64_t currentSignature = 0, currentInputSignature = 0;
    int currentField = UnknownField;
    std::array<uint64_t, 8> peakSources{};
    std::array<uint64_t, 8> peakSignatures{}, frameSignatures{};
    std::array<uint64_t, 8> peakInputSignatures{}, frameInputSignatures{};
    std::array<int, 8> peakFields{UnknownField,UnknownField,UnknownField,UnknownField,
        UnknownField,UnknownField,UnknownField,UnknownField};
    std::array<int, 8> frameFields{UnknownField,UnknownField,UnknownField,UnknownField,
        UnknownField,UnknownField,UnknownField,UnknownField};
    // Entries are after NativeEntriesForOutput's support filtering. During
    // held fallback the list is already a singleton: no rejected-support
    // candidates are inferred or invented by this observation.
    std::array<CandidateDetail,8> candidateDetails{};
    size_t candidateDetailCount = 0;
    unsigned candidateDetailOverflow = 0;
    bool candidatesSuppressedByFallback = false;
    uint32_t rendererFlushReasons = FlushNone;
    std::array<uint64_t, 8> frameSources{};
    std::array<uint64_t, 8> mixCandidates{};
    size_t candidateCount = 0;
    unsigned candidateOverflow = 0, candidateTagged = 0, candidateUntagged = 0;
    unsigned peakCount = 0, peakUnknown = 0, peakOverflow = 0;
    unsigned frameCount = 0, frameUnknown = 0, frameOverflow = 0;
    unsigned blendCount = 0, callbackCount = 0, missingInfo = 0;
    unsigned tagOverflow = 0, tagMismatch = 0;
    uint64_t peakLatestAvailableNs = 0;

    struct SourceTag {
        DeadlineDispatchTrace* trace = nullptr;
        uint64_t source = 0;
        uint64_t signature = 0, inputSignature = 0;
        int field = UnknownField;
        static bool Acquire(pl_gpu, pl_frame* frame) {
            const auto& tag = *static_cast<const SourceTag*>(frame->user_data);
            tag.trace->EnterSource(tag.source,tag.signature,tag.inputSignature,tag.field);
            return true;
        }
        static void Release(pl_gpu, pl_frame* frame) {
            const auto& tag = *static_cast<const SourceTag*>(frame->user_data);
            tag.trace->LeaveSource(tag.source,tag.signature,tag.inputSignature,tag.field);
        }
    };

    void AddCandidate(uint64_t source) {
        if (candidateCount < mixCandidates.size())
            mixCandidates[candidateCount++] = source;
        else
            ++candidateOverflow;
    }

    void AddCandidateDetail(uint64_t source,uint64_t packetSignature,uint64_t inputSignature,
        uint64_t mixSignature,int field,double offset,CandidateStatus status) {
        if(candidateDetailCount<candidateDetails.size())
            candidateDetails[candidateDetailCount++]={source,packetSignature,inputSignature,mixSignature,field,offset,status};
        else ++candidateDetailOverflow;
    }

    static void Observe(void* data, const pl_render_info* info) {
        auto& trace = *static_cast<DeadlineDispatchTrace*>(data);
        if (trace.downstream) trace.downstream(trace.downstreamData, info);
        ++trace.callbackCount;
        if (!info || !info->pass) { ++trace.missingInfo; return; }
        if (info->stage == PL_RENDER_STAGE_BLEND) ++trace.blendCount;
        const bool sourceValid = !trace.tagOverflow && !trace.tagMismatch && trace.currentSource;
        const uint64_t observedSource = sourceValid ? trace.currentSource : 0;
        const uint64_t observedSignature = sourceValid ? trace.currentSignature : 0;
        const uint64_t observedInputSignature = sourceValid ? trace.currentInputSignature : 0;
        const int observedField = sourceValid ? trace.currentField : UnknownField;
        if (info->stage == PL_RENDER_STAGE_FRAME && info->index == 0) {
            if (trace.frameCount < trace.frameSources.size()) {
                trace.frameSources[trace.frameCount] = observedSource;
                trace.frameSignatures[trace.frameCount] = observedSignature;
                trace.frameInputSignatures[trace.frameCount] = observedInputSignature;
                trace.frameFields[trace.frameCount] = observedField;
            } else
                ++trace.frameOverflow;
            ++trace.frameCount;
            if (!observedSource) ++trace.frameUnknown;
        }
        const auto* shader = info->pass->shader;
        if (!shader || !shader->steps) return;
        for (int i = 0; i < shader->num_steps; ++i) {
            if (!shader->steps[i] || std::strcmp(shader->steps[i], "peak detection") != 0)
                continue;
            if (trace.peakCount < trace.peakSources.size()) {
                trace.peakSources[trace.peakCount] = observedSource;
                trace.peakSignatures[trace.peakCount] = observedSignature;
                trace.peakInputSignatures[trace.peakCount] = observedInputSignature;
                trace.peakFields[trace.peakCount] = observedField;
            } else
                ++trace.peakOverflow;
            ++trace.peakCount;
            if (!observedSource) ++trace.peakUnknown;
            // Shader timing is libplacebo's most recent asynchronous sample,
            // not necessarily the duration of the currently submitted output.
            trace.peakLatestAvailableNs =
                (std::max)(trace.peakLatestAvailableNs, info->pass->last);
            break;
        }
    }

private:
    std::array<uint64_t, 8> priorSources{}, priorSignatures{}, priorInputSignatures{};
    std::array<uint64_t, 8> activeSources{}, activeSignatures{}, activeInputSignatures{};
    std::array<int,8> priorFields{}, activeFields{};
    size_t sourceDepth = 0;

    void ClearCurrent() { currentSource=0;currentSignature=0;currentInputSignature=0;currentField=UnknownField; }
    void EnterSource(uint64_t source,uint64_t signature,uint64_t inputSignature,int field) {
        if (sourceDepth < priorSources.size()) {
            priorSources[sourceDepth] = currentSource;
            priorSignatures[sourceDepth] = currentSignature;
            priorInputSignatures[sourceDepth] = currentInputSignature;
            priorFields[sourceDepth] = currentField;
            activeSources[sourceDepth] = source;
            activeSignatures[sourceDepth] = signature;
            activeInputSignatures[sourceDepth] = inputSignature;
            activeFields[sourceDepth] = field;
            ++sourceDepth;
            currentSource = source;currentSignature=signature;currentInputSignature=inputSignature;currentField=field;
        } else {
            ++sourceDepth;
            ++tagOverflow;
            ClearCurrent();
        }
    }
    void LeaveSource(uint64_t source,uint64_t signature,uint64_t inputSignature,int field) {
        if (!sourceDepth) { ++tagMismatch; ClearCurrent(); return; }
        --sourceDepth;
        if (sourceDepth >= priorSources.size()) { ClearCurrent(); return; }
        if (activeSources[sourceDepth] != source || activeSignatures[sourceDepth]!=signature ||
            activeInputSignatures[sourceDepth]!=inputSignature || activeFields[sourceDepth]!=field) {
            ++tagMismatch;
            ClearCurrent();
            return;
        }
        currentSource = priorSources[sourceDepth];
        currentSignature=priorSignatures[sourceDepth];currentInputSignature=priorInputSignatures[sourceDepth];
        currentField=priorFields[sourceDepth];
    }
};
