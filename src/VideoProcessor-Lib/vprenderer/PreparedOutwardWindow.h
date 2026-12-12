#pragma once
#include "AsyncOutwardWindow.h"
#include "PreparedPictureEvidence.h"
#include "ExperimentalAspectActive.h"
#include <array>
#include <limits>

// One complete bounded worker request. Request metadata/slots are prepared by
// the presentation owner. Only the frame measurement worker publishes raw
// evidence. An optional window may finish missing work privately, without
// waiting for the frame worker or changing a live frame's interpretation.
template<class RawMeasurement>
struct PreparedOutwardWindowRequest
{
    static constexpr size_t FrameCount = AlphaSourceCrop::OUTWARD_PICTURE_CONFIRMATIONS_REQUIRED;
    using RawWorker = OptionalAnalysisWorker<RawMeasurement>;
    std::array<PreparedAnalysisFrame, FrameCount> frames;
    std::array<ActivePictureFrameIdentity, FrameCount> identities;
    std::array<std::shared_ptr<typename RawWorker::Slot>, FrameCount> rawSlots;
    std::array<PreparedPictureEvidenceKey, FrameCount> retentionKeys;
    std::array<std::shared_ptr<PreparedPictureEvidenceWorker::Slot>, FrameCount> retentionSlots;
    std::array<double, FrameCount> sourceRates{};
    AlphaSourceCrop::AsyncOutwardWindowContext context;
};

struct PreparedOutwardWindowResult
{
    AlphaSourceCrop::AsyncOutwardWindowContext context;
    AlphaSourceCrop::BufferedPictureExpansionProof proof;
    // True only when all completed native observations exactly retain the base.
    // Other complete rejections are invalid proof; neither case means "late".
    bool noChange = false;
    uint64_t rawComputed = 0, rawReused = 0;
    uint64_t retentionComputed = 0, retentionReused = 0;
};

template<class RawMeasurement>
inline bool PreparedOutwardRawMeasurementCurrent(const PreparedAnalysisFrame& frame,
    const ActivePictureFrameIdentity& identity, const std::shared_ptr<const RawMeasurement>& raw)
{
    if (!raw || raw->domainKey != frame.domainKey || !SameAnalysisFrameIdentity(raw->identity, identity))
        return false;
    auto imported = frame;
    imported.source = raw->source;
    return SamePreparedPictureFrame(imported, frame);
}

template<class RawMeasurement>
PreparedOutwardWindowResult EvaluatePreparedOutwardWindow(
    const PreparedOutwardWindowRequest<RawMeasurement>& request)
{
    using Request = PreparedOutwardWindowRequest<RawMeasurement>;
    using RawWorker = typename Request::RawWorker;
    constexpr size_t count = Request::FrameCount;
    static_assert(count == 3, "Outward proof requires three consecutive real sources");
    // Validate the entire request before publishing any component. In particular,
    // a changed interpretation or policy cannot poison a currently owned slot.
    for (size_t i = 0; i < count; ++i)
    {
        const auto& key = request.retentionKeys[i];
        const auto& identity = request.identities[i];
        if (!request.rawSlots[i] || !request.retentionSlots[i] ||
            !ValidPreparedPictureEvidenceKey(key) || key.kind != PreparedPictureEvidenceKind::Retention ||
            !SameAnalysisFrameIdentity(identity, request.context.contributors[i]) ||
            !SameAnalysisFrameIdentity(identity, key.identity) ||
            !SamePreparedPictureFrame(request.frames[i], key.frame) ||
            !SamePreparedPictureBounds(key.base, request.context.base) ||
            key.policyGeneration != request.context.policyGeneration ||
            key.continuityGeneration != request.context.continuityGeneration ||
            !SamePreparedPictureOwner(key.rawOwner, request.rawSlots[i]) ||
            !std::isfinite(request.sourceRates[i]) || request.sourceRates[i] <= 0 ||
            (i && (request.identities[i-1].acceptedSequence == (std::numeric_limits<uint64_t>::max)() ||
                identity.acceptedSequence != request.identities[i-1].acceptedSequence + 1 ||
                identity.transportGeneration != request.identities[0].transportGeneration ||
                identity.sourceFormatGeneration != request.identities[0].sourceFormatGeneration ||
                identity.viewportGeneration != request.identities[0].viewportGeneration ||
                identity.rendererGeneration != request.identities[0].rendererGeneration ||
                identity.analysisDomainKey != request.identities[0].analysisDomainKey)))
            throw std::invalid_argument("inconsistent prepared outward window");
    }

    PreparedOutwardWindowResult result;
    result.context = request.context;
    result.noChange = true;
    std::array<AlphaSourceCrop::BufferedPictureExpansionSample, count> samples;
    for (size_t i = 0; i < count; ++i)
    {
        const auto& frame = request.frames[i];
        const auto& identity = request.identities[i];
        auto raw = RawWorker::Ready(request.rawSlots[i]);
        const bool sharedRaw = PreparedOutwardRawMeasurementCurrent(frame, identity, raw);
        if (sharedRaw)
            ++result.rawReused;
        else
        {
            auto measured = std::make_shared<RawMeasurement>();
            measured->source = frame.source;
            measured->identity = identity;
            measured->domainKey = frame.domainKey;
            // The same native detector as the frame worker. Its history is
            // thread-local and its result belongs only to this proof. Never
            // replace a frame measurement that finishes during this scan.
            measured->evidence = ExperimentalAspect::MeasureActiveTrial(frame.source, identity);
            measured->darkness = EvaluateActivePictureArDarkness(frame.source, measured->evidence);
            raw = std::move(measured);
            ++result.rawComputed;
        }
        const auto& key = request.retentionKeys[i];
        // The shared retention key names the frame's raw slot. A private
        // measurement is not that slot's result, even at identical coordinates.
        auto retention = sharedRaw ? PreparedPictureEvidenceWorker::Ready(request.retentionSlots[i]) : nullptr;
        if (retention && SamePreparedPictureEvidenceKey(retention->key, key))
            ++result.retentionReused;
        else
        {
            retention = std::make_shared<const PreparedPictureEvidence>(
                EvaluatePreparedPictureEvidence(key, raw->evidence, raw->darkness));
            if (sharedRaw && !request.retentionSlots[i]->pending.load(std::memory_order_acquire)) {
                std::shared_ptr<const PreparedPictureEvidence> empty;
                std::atomic_compare_exchange_strong(&request.retentionSlots[i]->ready, &empty, retention);
            }
            ++result.retentionComputed;
        }
        result.noChange = result.noChange && raw->evidence.available &&
            raw->evidence.classification == ActivePictureClassification::BAR_CROP_TRUSTED &&
            SamePreparedPictureBounds(raw->evidence.trustedBounds, request.context.base);
        samples[i] = AlphaSourceCrop::MakeBufferedPictureSample(identity, raw->evidence,
            request.sourceRates[i], raw->darkness.global.evaluated, raw->darkness.EffectiveNearBlack());
        samples[i].retention = retention->retention;
    }
    result.proof = AlphaSourceCrop::BuildBufferedPictureExpansion(samples.data(), samples.size(),
        request.context.base, static_cast<uint8_t>(count-1), static_cast<uint8_t>(count-1),
        request.context.continuityGeneration, request.context.policyGeneration);
    return result;
}