#pragma once
#include "PreparedPictureEvidence.h"
#include <chrono>

// A speculative measurement for an inward change from full raster. Never a
// timeline input. It can only replace the independent scan made AFTER the
// existing detector has already chosen the exact same rectangle.
struct PreparedCropHandoff
{
    using Worker = OptionalAnalysisWorker<PreparedCropHandoff,1>;
    PreparedPictureEvidenceKey key;
    ActivePicturePresentationRetentionEvidence retention;
    double elapsedMs=0;

    static bool Candidate(const ActivePictureEvidence& raw)
    {
        const auto& b=raw.trustedBounds;
        return raw.available && raw.classification==ActivePictureClassification::BAR_CROP_TRUSTED &&
            raw.authorityOrigin==ActivePictureAuthorityOrigin::NATIVE &&
            (b.top>0 || b.left>0 || b.right<b.rasterWidth || b.bottom<b.rasterHeight);
    }

    static PreparedCropHandoff Measure(const PreparedPictureEvidenceKey& key,
        const AnalysisEvaluationBudget* budget=nullptr)
    {
        if (!ValidPreparedPictureEvidenceKey(key) || key.kind!=PreparedPictureEvidenceKind::Retention)
            throw std::invalid_argument("invalid prospective crop");
        auto source=key.frame.source;
        source.generation=key.identity.transportGeneration;
        PreparedCropHandoff result;
        result.key=key;
        // The active lookahead detector nominates coordinates only. Its
        // raw/darkness evidence is NOT equivalent to this independent scan.
        const auto start=std::chrono::steady_clock::now();
        result.retention=EvaluateActivePicturePresentationRetention(source,key.base,budget);
        CheckAnalysisEvaluationBudget(budget);
        result.elapsedMs=std::chrono::duration<double,std::milli>(
            std::chrono::steady_clock::now()-start).count();
        return result;
    }

    bool Matches(const PreparedAnalysisFrame& live, const ActivePictureFrameIdentity& id,
        const ActivePictureBounds& accepted, uint64_t policy, uint64_t continuity,
        const std::shared_ptr<const void>& rawOwner) const
    {
        if (!retention.analysisValid || !retention.presentationValid ||
            !ValidPreparedPictureEvidenceKey(key) || key.kind!=PreparedPictureEvidenceKind::Retention ||
            !SameAnalysisFrameIdentity(key.identity,id) || policy!=key.policyGeneration ||
            continuity!=key.continuityGeneration || !SamePreparedPictureOwner(key.rawOwner,rawOwner) ||
            !SamePreparedPictureBounds(key.base,accepted) ||
            key.base.measuredPerimeter!=accepted.measuredPerimeter ||
            live.profile!=AnalysisSourceProfile::LiveRenderer || !live.IsValid()) return false;
        auto rebound=key.frame;
        rebound.profile=AnalysisSourceProfile::LiveRenderer;
        rebound.source.generation=id.transportGeneration;
        return SamePreparedPictureFrame(rebound,live);
    }

    // Preserve the original same-rectangle fast path and its caller-refined
    // evidence. Never use a previously prepared crop as the requested base.
    static ActivePictureRetentionHandoff Resolve(const PreparedAnalysisFrame& live,
        const ActivePictureFrameIdentity& id, const ActivePictureBounds& previous,
        const ActivePicturePresentationRetentionEvidence& measured,
        const ActivePictureBounds& accepted, uint64_t policy, uint64_t continuity,
        const std::shared_ptr<const void>& rawOwner,
        const std::shared_ptr<Worker::Slot>& slot, double& workerMs)
    {
        workerMs=-1;
        if (slot && (!measured.analysisValid || !measured.presentationValid ||
            previous.left!=accepted.left || previous.right!=accepted.right ||
            previous.top!=accepted.top || previous.bottom!=accepted.bottom ||
            previous.rasterWidth!=accepted.rasterWidth || previous.rasterHeight!=accepted.rasterHeight)) {
            const auto ready=Worker::Ready(slot);
            if (ready && ready->Matches(live,id,accepted,policy,continuity,rawOwner)) {
                workerMs=ready->elapsedMs;
                return {ready->retention,accepted,true};
            }
        }
        return ResolveActivePictureRetentionHandoff(live.source,previous,measured,accepted);
    }
};
