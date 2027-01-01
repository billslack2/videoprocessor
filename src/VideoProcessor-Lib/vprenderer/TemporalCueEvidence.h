#pragma once

#include <SubtitleCutPaste.h>
#include <SubtitlePreviewMode.h>
#include <vprenderer/SourcePreparationReceipt.h>
#include <vprenderer/SubtitleAspectRetention.h>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace TemporalCueEvidence {
namespace Detail {

class Fingerprint {
    uint64_t value=14695981039346656037ull;

    void AddByte(uint8_t byte) {
        value^=byte;
        value*=1099511628211ull;
    }

public:
    void Add(uint64_t number) {
        for(unsigned shift=0;shift<64;shift+=8)
            AddByte(static_cast<uint8_t>(number>>shift));
    }

    void Add(const SubtitleBoxRect& rect) {
        Add(rect.left);
        Add(rect.top);
        Add(rect.right);
        Add(rect.bottom);
    }

    void AddFloat(float number) {
        uint32_t bits=0;
        static_assert(sizeof(bits)==sizeof(number),"Expected a 32-bit float");
        // The shader gives positive and negative zero the same placement.
        if(number!=0.0f)std::memcpy(&bits,&number,sizeof(bits));
        Add(bits);
    }

    bool AddGlyphs(const SubtitleLineSignature& signature) {
        uint8_t nonempty=0;
        for(uint8_t sample:signature) {
            AddByte(sample);
            nonempty|=sample;
        }
        return nonempty!=0;
    }

    uint64_t Value() const { return value ? value : 1; }
};

inline uint64_t ContextFingerprint(const SourcePreparationContext& context) {
    const auto& id=context.identity;
    Fingerprint hash;
    // Encode the reusable context. Exact frame identity is validated separately.
    hash.Add(id.transportGeneration);
    hash.Add(id.sourceFormatGeneration);
    hash.Add(id.analysisDomainKey);
    hash.Add(id.viewportGeneration);
    hash.Add(id.rendererGeneration);
    hash.Add(context.policyGeneration);
    hash.Add(context.continuityGeneration);
    hash.Add(context.processingEpoch);
    hash.Add(context.resetEpoch);
    hash.Add(context.sceneGeneration);
    hash.Add(context.outputContract);
    hash.Add(context.subtitleMode);
    hash.Add(context.configuredScreen);
    return hash.Value();
}

} // namespace Detail

// The host calls this only after an actual new or revised complete packet
// capture and annotates that packet once. A duplicate or a reused private
// preparation cannot contribute fresh evidence for its existing packet.
template<class Evidence>
Evidence Build(const SubtitleBoxPreview& preview,const SubtitleBoxResult& accepted,
    const SubtitleCutPasteGeometry& placement,const SourcePreparationContext& context,
    bool absenceConfirmed,bool composed,bool preparationComplete,bool filmFiReconstruction=false) {
    using Status=typename Evidence::Status;
    const auto& id=context.identity;
    const auto& current=preview.current;
    const auto& raw=current.text;
    if(!preview.available || !context.policyGeneration ||
        !context.continuityGeneration || !id.transportGeneration || !id.acceptedSequence ||
        !id.sourceFormatGeneration || !id.analysisDomainKey || !id.rendererGeneration ||
        id.viewportGeneration!=context.viewportEpoch || context.discontinuity ||
        preview.policyGeneration!=context.policyGeneration ||
        preview.continuityGeneration!=context.continuityGeneration ||
        current.policyGeneration!=context.policyGeneration ||
        current.continuityGeneration!=context.continuityGeneration ||
        !SameAnalysisFrameIdentity(current.identity,id) || !current.analyzed ||
        current.discontinuity || current.cadenceSkipped || current.pendingRefresh ||
        current.analysisRefresh || current.barTrackingAuthority || current.currentAnchorUsesTrackedEdge)
        return {};

    // FilmFi restores the current packet's caption rectangle after the blend.
    // Require a complete, source-bound glyph proof when physical bar evidence
    // is too weak to qualify for framing. Do not upgrade the preparation receipt.
    const bool local=filmFiReconstruction &&
        context.subtitleMode==static_cast<int>(SubtitlePreviewMode::GeneratedGrayBackground) &&
        !current.interveningGlyphs && !current.sharedProbeWorkLimit &&
        !(current.inspectionCandidateUsed && current.sharedPicture.inspectionCandidate.discardedBottomOnly);
    const bool glyphProof=local && composed && current.sharedProbeDetected &&
        SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(current);
    const bool scanPlanes=local && !composed && SubtitleBoxLookahead::NeedsRetainedPlaneMixScan(current);
    if(current.inspectionCandidateUsed && !glyphProof && !scanPlanes)return {};
    if(!composed) {
        // A full-height scan can finish independently of subtitle preparation.
        // Never promote this result into a successful preparation or absence.
        const auto& native=current.nativeMix;
        if(context.subtitleMode==static_cast<int>(SubtitlePreviewMode::GeneratedGrayBackground) &&
            !absenceConfirmed && !accepted.detected && !accepted.held && !accepted.confirmationPending &&
            !accepted.workLimit && !accepted.lineCount && !placement.valid &&
            native.scan==SubtitleNativeMix::Scan::Complete &&
            native.policy==context.policyGeneration && native.continuity==context.continuityGeneration &&
            SameAnalysisFrameIdentity(native.identity,id) && SubtitleNativeMix::Eligible(current,scanPlanes))
            return {native.strokes?Status::NativeText:Status::MixClear,0,native.strokes,0,
                Detail::ContextFingerprint(context)};
        if(preparationComplete && absenceConfirmed && ConfirmedSubtitleAbsentForPresentation(current,accepted,id))
            return {Status::ConfirmedAbsent,0,0,0,Detail::ContextFingerprint(context)};
        return {};
    }
    if((!preparationComplete && !glyphProof) || absenceConfirmed || !placement.valid || placement.pendingGlyphsOnly ||
        !placement.source.Valid() || !placement.destination.Valid() ||
        !std::isfinite(placement.glyphScale) || placement.glyphScale<=0.0f ||
        !std::isfinite(placement.glyphTranslateX) || !std::isfinite(placement.glyphTranslateY) ||
        !accepted.detected || !accepted.cue || accepted.held || accepted.confirmationPending ||
        accepted.workLimit || !raw.detected || raw.held || raw.confirmationPending || raw.workLimit ||
        !current.ink || !current.ink->paletteValid || !current.ink->rawEvidenceComplete ||
        accepted.lineCount!=raw.lineCount || raw.lineCount<1 ||
        raw.lineCount>static_cast<int>(raw.lineBounds.size()))
        return {};

    Detail::Fingerprint glyphs,layout;
    glyphs.Add(raw.lineCount);
    layout.Add(accepted.bounds);
    layout.Add(placement.source);
    layout.Add(placement.destination);
    layout.Add(placement.content);
    layout.Add(placement.pictureCapture);
    layout.Add(placement.centeredGlyphMapping);
    layout.Add(placement.roundedCorners);
    layout.Add(placement.extendToBar);
    layout.Add(placement.sourceSupportRequired);
    layout.Add(placement.pictureTop);
    layout.Add(placement.pictureBottom);
    layout.Add(placement.displayPictureTop);
    layout.Add(placement.displayPictureBottom);
    layout.AddFloat(placement.glyphScale);
    layout.AddFloat(placement.glyphTranslateX);
    layout.AddFloat(placement.glyphTranslateY);
    for(int i=0;i<raw.lineCount;++i) {
        const auto& line=raw.lineBounds[i];
        if(!line.Valid() || !SubtitleCueContinuation::SameRect(line,accepted.lineBounds[i]) ||
            !placement.glyphLines[i].Valid() || !glyphs.AddGlyphs(raw.lineSignatures[i]))
            return {};
        glyphs.Add(line);
        layout.Add(accepted.lineCapturePanels[i]);
        layout.Add(placement.glyphLines[i]);
    }
    // These sampled ink signatures can miss differences within a detector
    // cell. They gate blending only and authorize no pixel reuse or cleanup.
    return {Status::Present,accepted.cue,glyphs.Value(),layout.Value(),
        Detail::ContextFingerprint(context)};
}

} // namespace TemporalCueEvidence
