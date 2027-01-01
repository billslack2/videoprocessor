#pragma once
#include <SubtitleBoxDetector.h>
#include <SubtitleNativeMix.h>
#include <SubtitleCueContinuationProof.h>
#include <ActivePictureDecisionTimeline.h>
#include <ActivePictureEvidence.h>
#include <SubtitleBarEvidence.h>
#include <SubtitleLocalGlyphProof.h>
#include <SubtitleBarStripClearance.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <limits>
#include <cmath>

// A strongly acquired bar plane may be carried forward only when every new
// frame freshly revalidates that exact plane from its own pixels. The identity
// advances on a successful weak-edge frame while the geometry stays fixed.
struct SubtitleBarTrackingReference
{
    ActivePictureFrameIdentity identity;
    int width = 0, height = 0, pictureTop = 0, pictureBottom = 0;
    uint64_t policyGeneration = 0, continuityGeneration = 0;
    SubtitleScriptHint scriptHint = SubtitleScriptHint::Latin;
    bool valid = false;

    bool IsImmediatePredecessor(const ActivePictureFrameIdentity& next,
        int nextWidth, int nextHeight, uint64_t nextPolicyGeneration = 0,
        uint64_t nextContinuityGeneration = 0,
        SubtitleScriptHint nextScriptHint = SubtitleScriptHint::Latin) const
    {
        return valid && width == nextWidth && height == nextHeight &&
            policyGeneration == nextPolicyGeneration &&
            continuityGeneration == nextContinuityGeneration &&
            scriptHint == nextScriptHint &&
            identity.transportGeneration == next.transportGeneration &&
            identity.sourceFormatGeneration == next.sourceFormatGeneration &&
            identity.analysisDomainKey == next.analysisDomainKey &&
            identity.viewportGeneration == next.viewportGeneration &&
            identity.rendererGeneration == next.rendererGeneration &&
            identity.acceptedSequence + 1 == next.acceptedSequence;
    }
};

// Coordinates nominated from an existing native geometry for a NEW source
// scan. This record carries context and provenance, never bar/crop/ink proof.
struct SubtitleInspectionCandidate {
    bool valid=false;
    bool discardedBottomOnly=false;
    ActivePictureBounds bounds;
    ActivePictureFrameIdentity originIdentity;
    uint64_t policyGeneration=0,continuityGeneration=0,nativeGeometryRevision=0;
    bool Matches(const SubtitleInspectionCandidate& other) const {
        const auto& a=originIdentity;const auto& b=other.originIdentity;
        return valid==other.valid && (!valid ||
            (discardedBottomOnly==other.discardedBottomOnly &&
             bounds.left==other.bounds.left && bounds.top==other.bounds.top &&
             bounds.right==other.bounds.right && bounds.bottom==other.bounds.bottom &&
             bounds.rasterWidth==other.bounds.rasterWidth && bounds.rasterHeight==other.bounds.rasterHeight &&
             bounds.trustedBarAxes==other.bounds.trustedBarAxes &&
             a.transportGeneration==b.transportGeneration && a.sourceFormatGeneration==b.sourceFormatGeneration &&
             a.analysisDomainKey==b.analysisDomainKey && a.viewportGeneration==b.viewportGeneration &&
             a.rendererGeneration==b.rendererGeneration && policyGeneration==other.policyGeneration &&
             continuityGeneration==other.continuityGeneration && nativeGeometryRevision==other.nativeGeometryRevision));
    }
    bool AvailableFor(const ActivePictureFrameIdentity& frame,int width,int height,
        uint64_t policy,uint64_t continuity) const {
        const auto& a=originIdentity;
        return valid && nativeGeometryRevision && a.transportGeneration && a.sourceFormatGeneration && a.analysisDomainKey &&
            a.acceptedSequence && a.acceptedSequence<=frame.acceptedSequence &&
            a.transportGeneration==frame.transportGeneration && a.sourceFormatGeneration==frame.sourceFormatGeneration &&
            a.analysisDomainKey==frame.analysisDomainKey && a.viewportGeneration==frame.viewportGeneration &&
            a.rendererGeneration==frame.rendererGeneration && policyGeneration==policy && continuityGeneration==continuity &&
            bounds.rasterWidth==width && bounds.rasterHeight==height && bounds.left==0 && bounds.right==width &&
            bounds.top>0 && bounds.bottom<height && bounds.top<bounds.bottom &&
            bounds.trustedBarAxes==ActivePictureBounds::BarAxes::NONE;
    }
};
// Snapshot of the SAME bar authority consumed by Classic. Queued scans may
// speculate with a snapshot, but presentation must match the current decision.
struct SubtitlePictureAuthority {
    bool required=false;
    ActivePictureBounds bounds;
    ActivePictureFrameIdentity identity;
    SubtitleInspectionCandidate inspectionCandidate;
    bool Matches(const SubtitlePictureAuthority& other) const {
        return inspectionCandidate.Matches(other.inspectionCandidate) && required==other.required && (!required ||
            (bounds.left==other.bounds.left && bounds.top==other.bounds.top &&
             bounds.right==other.bounds.right && bounds.bottom==other.bounds.bottom &&
             bounds.rasterWidth==other.bounds.rasterWidth && bounds.rasterHeight==other.bounds.rasterHeight &&
             identity.transportGeneration==other.identity.transportGeneration &&
             identity.sourceFormatGeneration==other.identity.sourceFormatGeneration &&
             identity.analysisDomainKey==other.identity.analysisDomainKey &&
             identity.viewportGeneration==other.identity.viewportGeneration &&
             identity.rendererGeneration==other.identity.rendererGeneration));
    }
    bool AvailableFor(const ActivePictureFrameIdentity& frame,int width,int height) const {
        auto next=*this;next.identity=frame;
        return required && Matches(next) && bounds.rasterWidth==width && bounds.rasterHeight==height &&
            bounds.left>=0 && bounds.right<=width && bounds.left<bounds.right &&
            bounds.top>=0 && bounds.bottom<=height && bounds.top<bounds.bottom &&
            (bounds.top>0 || bounds.bottom<height);
    }
};

// Coordinates from a worker-certified guard can nominate a fresh grouping on the
// immediately following source. The hint contains no cue, image, or crop authority.
struct SubtitleGuardScanHint {
    SubtitleBarTrackingReference physical;
    ActivePictureBounds guard;
    int nearBarDistance=0,optimizationMode=0;
    unsigned analysisStride=1;
};

// A measurement belongs to source pixels, never retained presentation geometry.
struct SubtitleContinuityEvidence {
    ActivePictureFrameIdentity identity;
    uint64_t policyGeneration=0,continuityGeneration=0;
    std::shared_ptr<const SubtitleInkSnapshot> detector,comparison;
};

struct WorkerSubtitleBacking;
struct PreparedSubtitleTracking;
struct SubtitleBoxObservation
{
    std::shared_ptr<const WorkerSubtitleBacking> workerBacking;
    // Exact-source nomination only. Presentation must still match its accepted
    // cue, preceding source, current movie bounds and the live hold setting.
    std::shared_ptr<const SubtitleCueContinuation> workerContinuation;
    bool measureNativeMix=false;
    SubtitleNativeMix nativeMix;
    bool workerHasReference=false;
    const char* workerSeedReason="not-attempted";
    SubtitlePictureAuthority sharedPicture;
    int nearBarDistance=0;
    int optimizationMode=0;
    unsigned analysisStride=1;
    bool cadenceSkipped=false;
    bool interveningGlyphs=false; // Current placement only, never an independent lookahead vote.
    SubtitleScriptHint scriptHint=SubtitleScriptHint::Latin;
    ActivePictureFrameIdentity identity;
    SubtitleBoxResult text;
    int width = 0, height = 0, pictureTop = 0, pictureBottom = 0;
    uint64_t policyGeneration = 0, continuityGeneration = 0;
    bool analysisRefresh = false; // Cheap worker fingerprint continuation, not a full scan.
    bool pendingRefresh = false; // Current native pixels revalidated while worker is pending.
    uint64_t displayedSeedReplacementFor=0; // Retired nomination, never drawing or reset authority.
    // The scan used only this exact frame's physical-bar extraction because
    // no usable shared presentation authority was available at measurement
    // time. This is distinct from independentBarAnalysis: even a negative or
    // one-edge result can be independent of the unavailable snapshot.
    bool pictureAuthorityUnavailableForMeasurement = false;
    // Fresh pixels were scanned using a nominated reference, not shared crop authority.
    bool inspectionCandidateUsed = false;
    // Current physical bars, independently measured without retained presentation.
    // This permits analysis; only subtitleArProof can supply crop evidence.
    bool independentBarAnalysis = false;
    // A second, complete grouping on independently measured planes from this
    // source. Only a later exact native publication can select it for display.
    std::shared_ptr<const SubtitleBoxObservation> publishedPictureCaption;
    // A panel or picture-crossing cue must be grouped again on the guard's own planes.
    std::shared_ptr<const SubtitleBoxObservation> publishedGuardCaption;
    std::shared_ptr<const SubtitleGuardScanHint> guardScanHint;
    SubtitleAssistedVerticalBarProof subtitleArProof;
    ActivePictureArDarknessEvidence subtitleArDarkness;
    // Geometry from the native AR owner, including its retained bounds. Never physical bar/crop proof.
    bool sharedNativeGeometry = false;
    bool sharedNativePhysicalSupport = false;
    // Current fingerprint revalidation of an existing bar-only cue, never a fresh scan.
    bool pendingBarGlyphsVerified = false, pendingBarGlyphsLocal = false;
    ActivePictureFrameIdentity glyphSupportIdentity;
    uint64_t glyphSupportPolicy=0,glyphSupportContinuity=0;
    int glyphSupportTop=0,glyphSupportBottom=0;
    int glyphLocalBlackFloor=0;
    int glyphLocalMismatchX=-1,glyphLocalMismatchY=-1,glyphLocalMismatchLuma=-1;
    bool analyzed = false, barAuthority = false, barTrackingAuthority = false;
    bool currentAnchorUsesTrackedEdge = false, discontinuity = false;
    bool sharedProbeAttempted = false, sharedProbeDetected = false, sharedProbeWorkLimit = false;
    const char* sharedProbeReason = "not-attempted";
    SubtitleBoxRect sharedProbeAnchor;
    // Subtitle-only current glyph/backing proof at a missing shared plane.
    // barEvidence retains the physically measured plane on that side.
    bool glyphLocalTop = false, glyphLocalBottom = false;
    SubtitleBoxRect glyphLocalVerifiedBounds;
    const char* glyphLocalProofReason = "not-attempted";
    bool trackedBottomHypothesisAttempted = false, trackedBottomHypothesisDetected = false;
    bool trackedBottomHypothesisCrosses = false, trackedBottomHypothesisProved = false;
    SubtitleBoxRect trackedBottomHypothesisAnchor;
    int trackedBottomHypothesisSupport = 0, trackedBottomHypothesisMaxIntrusion = 0;
    double trackedBottomHypothesisBlackFraction = 0.0;
    bool hasBarTrackingReference = false;
    ActivePictureFrameIdentity barTrackingReferenceIdentity;
    int barTrackingReferenceTop = 0, barTrackingReferenceBottom = 0;
    // Preserve the supplied reference for diagnostics and scans that consume
    // tracking history. Shared-picture scans return before consulting it;
    // their exact-frame results do not depend on this incoming reference.
    SubtitleBarTrackingReference incomingBarTrackingReference;
    double analysisMs = 0.0;
    SubtitleBarEvidence barEvidence;
    SubtitleBarStripClearance barStripClearance;
    std::shared_ptr<const SubtitleInkSnapshot> ink;
    // Worker-certified current pixels on the stable y*step comparison grid.
    // The original ink remains the detector/capture/cleanup authority.
    std::shared_ptr<const SubtitleContinuityEvidence> continuityEvidence;
    std::shared_ptr<const PreparedSubtitleTracking> preparedTracking;
};

// Enhanced diagnostics for the two-line acquisition rule. Values come from the
// actual comparisons; an unvisited gate has no evidence.
struct SubtitleCuePairTrace
{
    uint64_t base = 0, candidate = 0, baseFrame = 0, candidateFrame = 0;
    const char* reason = "not-compared";
    const char* fixedRowReason = "not-attempted";
    unsigned contextMask = 0;
    int row = -1, other = -1, tolerance = 0, matched = 0;
    int baseLines = 0, candidateLines = 0, signatureDelta = -1, signatureTotal = -1;
    SubtitleBoxRect baseRect, candidateRect;
};

struct SubtitleConfirmationTrace
{
    const char* site = nullptr;
    int64_t previewStartUs = 0;
    size_t ownedCount = 0;
    uint64_t stopSource = 0, independentPrevious = 0;
    unsigned analysisStride = 0;
    const char* stopReason = "window-end";
    int unsupportedLine = -1;
    unsigned support = 0, required = 0;
    SubtitleCuePairTrace pair;
};

struct SubtitleBoxPreview
{
    static const SubtitleBoxPreview& Empty() {
        static const SubtitleBoxPreview empty;
        return empty;
    }

    SubtitleConfirmationTrace confirmationTrace;
    SubtitleBoxObservation current;
    SubtitleBoxResult text;
    uint64_t policyGeneration = 0, continuityGeneration = 0;
    unsigned matchingFrames = 0;
    bool available = false, futureAvailable = false, currentLinesConfirmed = false;
    double newScanMs = 0.0;
    unsigned newScanFrames = 0;
    // Preserve the full queued lookahead for fixed-pixel row confirmation.
    // Dropout bridging below remains explicitly capped at two frames.
    std::array<SubtitleBoxObservation,7> following;
    unsigned followingCount = 0;
};

// One successful tracker call may certify its already acquired complete cue.
// This only lets the pending guard ignore future-row pruning; raw current
// coverage and native pixel/bar revalidation remain mandatory there.
class SubtitleAcceptedCueSeedCertificate
{
public:
    bool Matches(const SubtitleBoxPreview& preview,const SubtitleBoxResult& accepted) const {
        const auto& current=preview.current;
        return m_valid && preview.available && current.analyzed &&
            !current.discontinuity && !current.analysisRefresh && !current.pendingRefresh &&
            current.independentBarAnalysis && current.barAuthority && current.barEvidence.available &&
            !current.barTrackingAuthority && !current.currentAnchorUsesTrackedEdge &&
            !current.glyphLocalTop && !current.glyphLocalBottom &&
            current.ink && current.ink==m_current.ink && current.ink->rawEvidenceComplete &&
            SameAnalysisFrameIdentity(current.identity,m_current.identity) &&
            preview.policyGeneration==m_current.policyGeneration &&
            preview.continuityGeneration==m_current.continuityGeneration &&
            current.policyGeneration==m_current.policyGeneration &&
            current.continuityGeneration==m_current.continuityGeneration &&
            current.width==m_current.width && current.height==m_current.height &&
            current.pictureTop==m_current.pictureTop && current.pictureBottom==m_current.pictureBottom &&
            current.barEvidence.top==current.pictureTop && current.barEvidence.bottom==current.pictureBottom &&
            current.scriptHint==m_current.scriptHint && current.optimizationMode==m_current.optimizationMode &&
            current.nearBarDistance==m_current.nearBarDistance && current.sharedPicture.Matches(m_current.sharedPicture) &&
            SameCueResult(current.text,m_current.text) && SameCueResult(accepted,m_accepted) &&
            accepted.detected && !accepted.held && !accepted.confirmationPending && !accepted.revised && !accepted.workLimit && accepted.cue!=0;
    }
private:
    friend class SubtitleBoxPresentation;
    friend struct PreparedSubtitleTracking;
    static bool SameRect(const SubtitleBoxRect& a,const SubtitleBoxRect& b) {
        return a.left==b.left && a.top==b.top && a.right==b.right && a.bottom==b.bottom;
    }
    static bool SameCueResult(const SubtitleBoxResult& a,const SubtitleBoxResult& b) {
        if(a.cue!=b.cue || a.observations!=b.observations || a.lineCount!=b.lineCount ||
            a.detected!=b.detected || a.held!=b.held || a.confirmationPending!=b.confirmationPending || a.revised!=b.revised || a.workLimit!=b.workLimit ||
            a.capturePanelMeasured!=b.capturePanelMeasured ||
            a.nearBarEligibilityMeasured!=b.nearBarEligibilityMeasured || a.nearBarEligible!=b.nearBarEligible ||
            a.topSearchComplete!=b.topSearchComplete || a.bottomSearchComplete!=b.bottomSearchComplete ||
            !SameRect(a.bounds,b.bounds) || !SameRect(a.anchor,b.anchor) ||
            !SameRect(a.sourcePanel,b.sourcePanel) || !SameRect(a.provenSourcePanel,b.provenSourcePanel) ||
            !SameRect(a.capturePanel,b.capturePanel) || a.signature!=b.signature || a.anchorSignature!=b.anchorSignature)
            return false;
        for(size_t i=0;i<a.lineBounds.size();++i)
            if(!SameRect(a.lineBounds[i],b.lineBounds[i]) || a.lineSignatures[i]!=b.lineSignatures[i] ||
                !SameRect(a.linePanels[i],b.linePanels[i]) || !SameRect(a.lineCapturePanels[i],b.lineCapturePanels[i]) ||
                a.panelTopEdges[i].y!=b.panelTopEdges[i].y || a.panelTopEdges[i].left!=b.panelTopEdges[i].left ||
                a.panelTopEdges[i].right!=b.panelTopEdges[i].right ||
                a.panelTopEdges[i].supportBasisPoints!=b.panelTopEdges[i].supportBasisPoints)return false;
        return true;
    }
    bool m_valid=false;
    SubtitleBoxObservation m_current;
    SubtitleBoxResult m_accepted;
};

namespace SubtitleBoxLookahead
{
    constexpr size_t MaxFrames = 8;
    inline bool HasCanonicalContinuity(const SubtitleBoxObservation& a) {
        const auto& e=a.continuityEvidence;
        return e && a.analyzed && a.ink && e->detector && e->comparison && !a.pendingRefresh && !a.analysisRefresh &&
            !a.discontinuity && SameAnalysisFrameIdentity(e->identity,a.identity) &&
            e->policyGeneration==a.policyGeneration && e->continuityGeneration==a.continuityGeneration &&
            (a.ink==e->detector || a.ink==e->comparison);
    }
    inline const SubtitleInkSnapshot& ComparisonInk(const SubtitleBoxObservation& a,
        const SubtitleBoxObservation& b) {
        return *(HasCanonicalContinuity(a) && HasCanonicalContinuity(b) ?
            a.continuityEvidence->comparison : a.ink);
    }
    inline bool StableNativeSubtitleGeometry(const SubtitleBoxObservation& a,
        const SubtitleBoxObservation& b) {
        if(!SameAnalysisFrameIdentity(a.sharedPicture.identity,a.identity) ||
            !SameAnalysisFrameIdentity(b.sharedPicture.identity,b.identity) ||
            !a.sharedPicture.AvailableFor(a.identity,a.width,a.height) ||
            !b.sharedPicture.AvailableFor(b.identity,b.width,b.height))return false;
        const auto& x=a.sharedPicture.bounds;const auto& y=b.sharedPicture.bounds;
        const auto& anchor=a.identity.acceptedSequence<=b.identity.acceptedSequence?x:y;
        const int tolerance=(std::max)(4,a.height/180);
        return a.width==b.width && a.height==b.height &&
            x.left==y.left && x.right==y.right &&
            std::abs(x.top-y.top)<tolerance && std::abs(x.bottom-y.bottom)<tolerance &&
            a.pictureTop>0 && b.pictureTop>0 && a.pictureBottom<a.height && b.pictureBottom<b.height &&
            std::abs(a.pictureTop-anchor.top)<tolerance && std::abs(b.pictureTop-anchor.top)<tolerance &&
            std::abs(a.pictureBottom-anchor.bottom)<tolerance && std::abs(b.pictureBottom-anchor.bottom)<tolerance;
    }
    inline bool NeedsCurrentSubtitleBarStripClearance(
        const SubtitleBoxObservation& observation)
    {
        return observation.analyzed && observation.independentBarAnalysis &&
            observation.barAuthority && observation.barEvidence.available &&
            !observation.barTrackingAuthority &&
            !observation.currentAnchorUsesTrackedEdge &&
            !observation.barEvidence.topRevalidatedAtReference &&
            !observation.barEvidence.topRevalidatedNearby &&
            !observation.barEvidence.bottomRevalidatedAtReference &&
            !observation.barEvidence.bottomRevalidatedNearby &&
            !observation.barEvidence.captionBackedTop &&
            !observation.barEvidence.captionBackedBottom &&
            !observation.discontinuity && !observation.analysisRefresh &&
            !observation.pendingRefresh && !observation.text.detected &&
            !observation.text.held && !observation.text.workLimit &&
            observation.text.diagnosticReason &&
            std::strcmp(observation.text.diagnosticReason,"no-bright-ink")!=0;
    }


    inline bool SamePanelTopEdge(const SubtitlePanelTopEdge& a,
        const SubtitlePanelTopEdge& b, int tolerance)
    {
        if (!a.Valid() || !b.Valid() || std::abs(a.y-b.y)>tolerance) return false;
        const int overlap=(std::min)(a.right,b.right)-(std::max)(a.left,b.left);
        return overlap>0 && overlap*2>=(std::min)(a.right-a.left,b.right-b.left);
    }

    inline bool HasBarEvidence(const SubtitleBoxObservation& observation)
    {
        return observation.barAuthority || observation.barTrackingAuthority;
    }

    // Bind geometry to an unmeasured request too. Pending/missing analysis
    // must retain positions, without inheriting any glyph or cleanup proof.
    inline bool BindNativeGeometryHint(SubtitleBoxObservation& observation)
    {
        if(observation.analyzed || !observation.sharedPicture.required)return false;
        const auto& shared=observation.sharedPicture;
        const bool current=shared.AvailableFor(observation.identity,observation.width,observation.height);
        const bool retained=!current && shared.inspectionCandidate.AvailableFor(observation.identity,
            observation.width,observation.height,observation.policyGeneration,observation.continuityGeneration);
        if(!current && !retained)return false;
        const auto& bounds=current?shared.bounds:shared.inspectionCandidate.bounds;
        observation.sharedNativeGeometry=true;observation.inspectionCandidateUsed=retained;
        observation.pictureTop=bounds.top;observation.pictureBottom=bounds.bottom;
        return true;
    }
    inline bool HasSharedNativeGeometry(const SubtitleBoxObservation& observation)
    {
        if(!observation.sharedNativeGeometry)return false;
        const auto& shared=observation.sharedPicture;
        const bool current=shared.AvailableFor(observation.identity,observation.width,observation.height);
        const bool retained=observation.inspectionCandidateUsed &&
            shared.inspectionCandidate.AvailableFor(observation.identity,observation.width,observation.height,
                observation.policyGeneration,observation.continuityGeneration);
        const auto& bounds=current?shared.bounds:shared.inspectionCandidate.bounds;
        return (current || retained) && observation.pictureTop==bounds.top && observation.pictureBottom==bounds.bottom;
    }
    // A complete negative search at shared planes can request a bounded
    // motion-only raster check when dark pixels obscure the physical edges.
    // It is not an absence verdict, a placement decision or a crop proof.
    inline bool NeedsRetainedPlaneMixScan(const SubtitleBoxObservation& o)
    {
        if (!o.sharedProbeAttempted || !HasSharedNativeGeometry(o) ||
            (o.inspectionCandidateUsed && o.sharedPicture.inspectionCandidate.discardedBottomOnly) ||
            !o.text.topSearchComplete || !o.text.bottomSearchComplete ||
            !o.text.diagnosticReason || std::strcmp(o.text.diagnosticReason,"no-bright-ink")!=0)
            return false;
        const int tolerance=(std::min)((std::max)(1,o.height/180),o.nearBarDistance);
        return o.inspectionCandidateUsed || !o.barAuthority ||
            std::abs(o.barEvidence.top-o.pictureTop)>tolerance ||
            std::abs(o.barEvidence.bottom-o.pictureBottom)>tolerance;
    }
    inline bool HasCurrentSharedGlyphSupport(const SubtitleBoxObservation& observation)
    {
        return HasSharedNativeGeometry(observation) && observation.analyzed &&
            !observation.analysisRefresh && !observation.pendingRefresh &&
            observation.text.detected && !observation.text.held && !observation.text.workLimit &&
            observation.ink && observation.ink->rawEvidenceComplete && observation.ink->paletteValid &&
            observation.glyphLocalVerifiedBounds.Valid() &&
            SameAnalysisFrameIdentity(observation.identity,observation.glyphSupportIdentity) &&
            observation.policyGeneration==observation.glyphSupportPolicy &&
            observation.continuityGeneration==observation.glyphSupportContinuity &&
            observation.pictureTop==observation.glyphSupportTop && observation.pictureBottom==observation.glyphSupportBottom &&
            ((observation.glyphLocalTop != observation.glyphLocalBottom) ||
                (observation.sharedNativePhysicalSupport && observation.barAuthority && observation.barEvidence.available &&
                 observation.barEvidence.top>0 && observation.barEvidence.bottom<observation.height));
    }
    inline bool HasMatchingPositiveCaptionForInspection(const SubtitleBoxObservation& measured,
        const SubtitleBoxObservation& request)
    {
        const auto& id=request.identity;
        const auto& text=measured.text;
        return SameAnalysisFrameIdentity(measured.identity,id) && measured.width==request.width && measured.height==request.height &&
            measured.policyGeneration==request.policyGeneration && measured.continuityGeneration==request.continuityGeneration &&
            measured.analysisStride==request.analysisStride && measured.scriptHint==request.scriptHint &&
            measured.nearBarDistance==request.nearBarDistance && measured.optimizationMode==request.optimizationMode &&
            !measured.discontinuity && !request.discontinuity && !measured.cadenceSkipped && !request.cadenceSkipped &&
            !measured.barTrackingAuthority && !measured.hasBarTrackingReference && !measured.currentAnchorUsesTrackedEdge &&
            measured.sharedProbeDetected && !measured.sharedProbeWorkLimit && !text.confirmationPending &&
            text.nearBarEligibilityMeasured && text.nearBarEligible && text.topSearchComplete && text.bottomSearchComplete &&
            text.lineCount>=1 && text.lineCount<=3 && text.bounds.Valid() && HasCurrentSharedGlyphSupport(measured);
    }
    // A full nominated scan can already own this exact frame's glyphs. When
    // the same native geometry becomes available, reconstruction may consume
    // the original observation, with its inspection-only provenance intact.
    inline bool CanDrawInspectedCaption(const SubtitleBoxObservation& measured,
        const SubtitleBoxObservation& request, uint64_t nativeRevision)
    {
        const auto& hint=measured.sharedPicture.inspectionCandidate;
        const auto& shared=request.sharedPicture;
        const auto& id=request.identity;
        if(!nativeRevision || !measured.inspectionCandidateUsed || !measured.pictureAuthorityUnavailableForMeasurement ||
            hint.nativeGeometryRevision!=nativeRevision || hint.discardedBottomOnly ||
            !hint.AvailableFor(id,request.width,request.height,request.policyGeneration,request.continuityGeneration) ||
            shared.inspectionCandidate.valid || !shared.AvailableFor(id,request.width,request.height) ||
            shared.identity.acceptedSequence<hint.originIdentity.acceptedSequence || shared.identity.acceptedSequence>id.acceptedSequence)
            return false;
        const auto& bounds=shared.bounds;
        return hint.bounds.left==bounds.left && hint.bounds.right==bounds.right &&
            hint.bounds.top==bounds.top && hint.bounds.bottom==bounds.bottom &&
            HasMatchingPositiveCaptionForInspection(measured,request);
    }
    // The worker may finish before presentation temporarily loses the shared
    // snapshot. The nomination can consume only exact-source local glyph proof
    // on the same planes. Downgrade the returned view to inspection authority.
    inline bool CanInspectPreviouslyMeasuredCaption(const SubtitleBoxObservation& measured,
        const SubtitleBoxObservation& request, uint64_t nativeRevision)
    {
        const auto& id=request.identity;
        const auto& hint=request.sharedPicture.inspectionCandidate;
        const auto& shared=measured.sharedPicture;
        const auto& bounds=shared.bounds;
        return nativeRevision && nativeRevision==hint.nativeGeometryRevision && !hint.discardedBottomOnly &&
            hint.AvailableFor(id,request.width,request.height,request.policyGeneration,request.continuityGeneration) &&
            request.sharedPicture.required && !request.sharedPicture.AvailableFor(id,request.width,request.height) &&
            !shared.inspectionCandidate.valid && !measured.pictureAuthorityUnavailableForMeasurement &&
            !measured.inspectionCandidateUsed && shared.AvailableFor(id,request.width,request.height) &&
            shared.identity.acceptedSequence && shared.identity.acceptedSequence<=hint.originIdentity.acceptedSequence &&
            bounds.trustedBarAxes==ActivePictureBounds::BarAxes::TOP_BOTTOM &&
            bounds.left==hint.bounds.left && bounds.right==hint.bounds.right &&
            bounds.top==hint.bounds.top && bounds.bottom==hint.bounds.bottom &&
            !measured.sharedNativePhysicalSupport && (measured.glyphLocalTop!=measured.glyphLocalBottom) &&
            measured.sharedProbeAttempted && HasMatchingPositiveCaptionForInspection(measured,request);
    }
    inline bool GuardHintMatchesCurrentPhysical(const SubtitleGuardScanHint& hint,
        const SubtitleBoxObservation& current,int top,int bottom)
    {
        const auto& prior=hint.physical;
        const auto& now=current.identity;
        return !current.discontinuity && prior.IsImmediatePredecessor(now,current.width,current.height,
            current.policyGeneration,current.continuityGeneration,current.scriptHint) &&
            (!now.sourceFrameNumber || !prior.identity.sourceFrameNumber ||
                now.sourceFrameNumber-prior.identity.sourceFrameNumber==1) &&
            (!now.captureTimestamp || !prior.identity.captureTimestamp || now.captureTimestamp>prior.identity.captureTimestamp) &&
            hint.nearBarDistance==current.nearBarDistance && hint.optimizationMode==current.optimizationMode &&
            hint.analysisStride==current.analysisStride && prior.pictureTop==top && prior.pictureBottom==bottom;
    }

    inline bool CaptionNeedsPublishedPlaneGrouping(const SubtitleBoxObservation& caption,
        int publishedTop, int publishedBottom)
    {
        if (caption.pictureTop == publishedTop && caption.pictureBottom == publishedBottom) return false;
        const auto& text = caption.text;
        if ((text.bounds.bottom > (std::min)(caption.pictureTop, publishedTop) &&
             text.bounds.top < (std::max)(caption.pictureBottom, publishedBottom)) ||
            text.sourcePanel.Valid() || text.provenSourcePanel.Valid() || text.capturePanel.Valid())
            return true;
        for (int i = 0; i < text.lineCount && i < static_cast<int>(text.linePanels.size()); ++i)
            if (text.linePanels[i].Valid() || text.lineCapturePanels[i].Valid()) return true;
        return false;
    }

    inline bool CompletePublishedCaption(const SubtitleBoxObservation& caption)
    {
        const auto& text=caption.text;
        return caption.analyzed && !caption.discontinuity && !caption.pendingRefresh && !caption.analysisRefresh &&
            caption.barAuthority && caption.barEvidence.available &&
            text.detected && !text.held && !text.workLimit && !text.confirmationPending && text.bounds.Valid() &&
            text.topSearchComplete && text.bottomSearchComplete &&
            text.lineCount>=1 && text.lineCount<=static_cast<int>(text.lineBounds.size()) &&
            caption.ink && caption.ink->rawEvidenceComplete && caption.ink->paletteValid;
    }

    inline bool UsePublishedPictureCaption(SubtitleBoxObservation& observation,
        const SubtitlePictureAuthority& published, const AnalysisLumaSource& source,
        const ActivePictureFrameIdentity& identity, uint64_t policy,
        uint64_t continuity, SubtitleScriptHint script, const char** outcome=nullptr)
    {
        const auto reject=[&](const char* reason) { if(outcome)*outcome=reason; return false; };
        const auto& physicalCaption = observation.publishedPictureCaption;
        if (!physicalCaption) return reject("no-physical-alternate");
        if (!observation.analyzed || observation.discontinuity ||
            observation.pendingRefresh || observation.analysisRefresh || observation.inspectionCandidateUsed)
            return reject("original-scan-ineligible");
        if (!SameAnalysisFrameIdentity(observation.identity, identity) ||
            observation.policyGeneration != policy || observation.continuityGeneration != continuity ||
            observation.scriptHint != script)
            return reject("worker-context-mismatch");
        if (observation.sharedPicture.Matches(published) || published.inspectionCandidate.valid ||
            !SameAnalysisFrameIdentity(published.identity, identity) ||
            !published.AvailableFor(identity, source.width, source.height))
            return reject("published-picture-unavailable-or-unchanged");

        const auto& proof = observation.subtitleArProof;
        const auto& bounds = published.bounds;
        if (!proof.IsCurrentFor(source, identity, policy, continuity, script))
            return reject("current-source-proof-mismatch");
        if (bounds.left != 0 || bounds.right != source.width ||
            bounds.trustedBarAxes != ActivePictureBounds::BarAxes::TOP_BOTTOM)
            return reject("published-axes-mismatch");
        const auto sameContext=[&](const SubtitleBoxObservation& caption) {
            return SameAnalysisFrameIdentity(caption.identity,identity) &&
                caption.policyGeneration==policy && caption.continuityGeneration==continuity &&
                caption.scriptHint==script && caption.width==source.width && caption.height==source.height &&
                caption.optimizationMode==observation.optimizationMode && caption.nearBarDistance==observation.nearBarDistance &&
                caption.analysisStride==observation.analysisStride;
        };
        if (!sameContext(*physicalCaption) || !physicalCaption->analyzed || physicalCaption->discontinuity ||
            physicalCaption->pendingRefresh || physicalCaption->analysisRefresh || !physicalCaption->barAuthority ||
            !physicalCaption->barEvidence.available)
            return reject("physical-scan-context-mismatch");
        if (physicalCaption->barEvidence.top != physicalCaption->pictureTop ||
            physicalCaption->barEvidence.bottom != physicalCaption->pictureBottom)
            return reject("physical-planes-mismatch");
        auto physical = bounds;
        physical.top = physicalCaption->pictureTop & ~1;
        physical.bottom = (std::min)(source.height, (physicalCaption->pictureBottom + 1) & ~1);
        const auto matchesPlanes = [](const ActivePictureBounds& a, const ActivePictureBounds& b) {
            return a.left == b.left && a.right == b.right && a.top == b.top && a.bottom == b.bottom &&
                a.rasterWidth == b.rasterWidth && a.rasterHeight == b.rasterHeight &&
                a.trustedBarAxes == b.trustedBarAxes;
        };
        const bool nominalProof=matchesPlanes(physical,proof.candidate);
        if (!nominalProof && !SubtitleCaptionScanGuardMatchesPhysicalBounds(proof,physical))
            return reject("physical-planes-outside-proof");
        const auto& guarded=observation.publishedGuardCaption;
        const bool precedingGuard=nominalProof && guarded && guarded->guardScanHint &&
            matchesPlanes(bounds,guarded->guardScanHint->guard) &&
            GuardHintMatchesCurrentPhysical(*guarded->guardScanHint,observation,physical.top,physical.bottom);
        if (!matchesPlanes(bounds,physical) && !matchesPlanes(bounds,proof.candidate) && !precedingGuard)
            return reject("published-planes-outside-proof");

        const bool needGuardScan=precedingGuard ||
            CaptionNeedsPublishedPlaneGrouping(*physicalCaption,bounds.top,bounds.bottom) ||
            (!matchesPlanes(bounds,physical) && !CompletePublishedCaption(*physicalCaption));
        const auto& caption=needGuardScan ? guarded : physicalCaption;
        if(!caption) return reject("exact-guard-scan-unavailable");
        if (needGuardScan && ((!matchesPlanes(bounds,proof.candidate) && !precedingGuard) ||
            caption->pictureTop!=bounds.top || caption->pictureBottom!=bounds.bottom ||
            caption->barEvidence.top!=physicalCaption->pictureTop ||
            caption->barEvidence.bottom!=physicalCaption->pictureBottom))
            return reject("guard-scan-planes-mismatch");
        if (!sameContext(*caption)) return reject("caption-scan-context-mismatch");
        if (!CompletePublishedCaption(*caption)) return reject("caption-scan-incomplete");
        const auto& text = caption->text;

        // The alternate observation was built from the new grouping alone.
        // Attach its own source proof and the published placement. Following
        // observations from the superseded shared picture are resolved separately.
        auto current = *caption;
        current.guardScanHint.reset();
        current.sharedPicture = published;
        current.pictureTop = bounds.top;
        current.pictureBottom = bounds.bottom;
        current.sharedNativeGeometry = true;
        current.sharedNativePhysicalSupport = true;
        current.glyphSupportIdentity = identity;
        current.glyphSupportPolicy = policy;
        current.glyphSupportContinuity = continuity;
        current.glyphSupportTop = bounds.top;
        current.glyphSupportBottom = bounds.bottom;
        current.glyphLocalVerifiedBounds = text.bounds;
        current.glyphLocalProofReason = needGuardScan ? "current-caption-grouped-on-published-guard" :
            "current-independent-caption-on-published-picture";
        current.subtitleArProof = proof;
        current.subtitleArDarkness = observation.subtitleArDarkness;
        observation = std::move(current);
        if(outcome)*outcome=precedingGuard?"next-source-exact-guard-caption-adopted":
            (needGuardScan?"exact-guard-caption-adopted":"physical-caption-adopted");
        return true;
    }

    inline bool HasPendingSharedBarGlyphSupport(const SubtitleBoxObservation& o)
    {
        if(!o.pendingBarGlyphsVerified || !o.pendingRefresh || !o.analyzed || o.analysisRefresh ||
            o.discontinuity || o.barTrackingAuthority || o.currentAnchorUsesTrackedEdge ||
            !HasSharedNativeGeometry(o) || (!o.pendingBarGlyphsLocal && (!o.barAuthority || !o.barEvidence.available)) || !o.ink || !o.ink->paletteValid ||
            !SameAnalysisFrameIdentity(o.identity,o.glyphSupportIdentity) ||
            o.policyGeneration!=o.glyphSupportPolicy || o.continuityGeneration!=o.glyphSupportContinuity ||
            o.pictureTop!=o.glyphSupportTop || o.pictureBottom!=o.glyphSupportBottom ||
            !o.text.detected || o.text.held || o.text.workLimit || o.text.confirmationPending || o.text.revised ||
            !o.text.capturePanelMeasured || !o.text.nearBarEligibilityMeasured || !o.text.nearBarEligible ||
            o.text.lineCount<1 || o.text.lineCount>3 || o.text.sourcePanel.Valid() ||
            o.text.provenSourcePanel.Valid() || o.text.capturePanel.Valid())return false;
        for(size_t i=0;i<o.text.linePanels.size();++i)
            if(o.text.linePanels[i].Valid() || o.text.lineCapturePanels[i].Valid())return false;
        const int step=SubtitleBoxDetector::SamplingStep(o.width,o.height);
        bool top=(o.pendingBarGlyphsLocal || o.barEvidence.top>0) && o.pictureTop>0;
        bool bottom=(o.pendingBarGlyphsLocal || o.barEvidence.bottom<o.height) && o.pictureBottom<o.height;
        for(int i=0;i<o.text.lineCount;++i) {
            const auto& r=o.text.lineBounds[i];
            if(!r.Valid() || r.left<0 || r.top<0 || r.right>o.width || r.bottom>o.height)return false;
            const SubtitleBoxRect capture{(std::max)(0,r.left-(step-1)-2),
                (std::max)(0,r.top-(step-1)),(std::min)(o.width,r.right+2),r.bottom};
            top &= capture.bottom<=(o.pendingBarGlyphsLocal?o.pictureTop:(std::min)(o.barEvidence.top,o.pictureTop));
            bottom &= capture.top>=(o.pendingBarGlyphsLocal?o.pictureBottom:(std::max)(o.barEvidence.bottom,o.pictureBottom));
            if(o.pendingBarGlyphsLocal) {
                const auto& roi=o.glyphLocalVerifiedBounds;
                if(!roi.Valid() || roi.left<0 || roi.top<0 || roi.right>o.width || roi.bottom>o.height ||
                    capture.left<roi.left || capture.top<roi.top || capture.right>roi.right || capture.bottom>roi.bottom)
                    return false;
            }
        }
        if(top==bottom)return false;
        if(o.pendingBarGlyphsLocal)return !o.barAuthority && !o.independentBarAnalysis &&
            !o.sharedNativePhysicalSupport && o.glyphLocalBlackFloor>=0 && o.glyphLocalBlackFloor<=96;
        const auto& b=o.barEvidence;
        const int edgeStep=(std::max)(1,o.height/540);
        return top ? !b.captionBackedTop && !b.topRevalidatedAtReference && !b.topRevalidatedNearby &&
            b.topDepth>=2*edgeStep+1 && b.topSupport>=26 && b.topBoundarySupport>=8 &&
            b.topBlackFraction>=0.85 && b.topBlackFraction<=1.0 && b.topMaxIntrusion>=0 && b.topMaxIntrusion<25 :
            !b.captionBackedBottom && !b.bottomRevalidatedAtReference && !b.bottomRevalidatedNearby &&
            b.bottomDepth>=2*edgeStep+1 && b.bottomSupport>=26 && b.bottomBoundarySupport>=8 &&
            b.bottomBlackFraction>=0.85 && b.bottomBlackFraction<=1.0 && b.bottomMaxIntrusion>=0 && b.bottomMaxIntrusion<25;
    }
    inline bool CanSeedSharedLocalBarGlyphs(const SubtitleBoxObservation& o)
    {
        if(!HasCurrentSharedGlyphSupport(o) || o.sharedNativePhysicalSupport ||
            o.glyphLocalTop==o.glyphLocalBottom)return false;
        auto candidate=o;
        candidate.pendingRefresh=true;candidate.pendingBarGlyphsVerified=true;candidate.pendingBarGlyphsLocal=true;
        candidate.barAuthority=false;candidate.independentBarAnalysis=false;
        return HasPendingSharedBarGlyphSupport(candidate);
    }
    inline bool HasSubtitleGeometry(const SubtitleBoxObservation& observation)
    {
        return HasBarEvidence(observation) || HasSharedNativeGeometry(observation);
    }


    inline SubtitleBarTrackingReference AdvanceBarTrackingReference(
        const SubtitleBoxObservation& observation)
    {
        SubtitleBarTrackingReference result;
        if (!observation.analyzed || observation.discontinuity || observation.sharedNativeGeometry ||
            observation.glyphLocalTop || observation.glyphLocalBottom ||
            !HasBarEvidence(observation) || observation.text.confirmationPending) return result;
        result.identity = observation.identity;
        result.width = observation.width; result.height = observation.height;
        result.pictureTop = observation.barEvidence.captionBackedTop?0:observation.pictureTop;
        result.pictureBottom = observation.barEvidence.captionBackedBottom?observation.height:observation.pictureBottom;
        result.policyGeneration = observation.policyGeneration;
        result.continuityGeneration = observation.continuityGeneration;
        result.scriptHint = observation.scriptHint;
        result.valid = result.pictureTop > 0 || result.pictureBottom < result.height;
        return result;
    }

    // Both a full scan and a verified intervening cue must use this source's
    // physical edges or its local glyph proof. Neither can borrow prior bars.
    inline void CheckCurrentGlyphSupport(const AnalysisLumaSource& source,
        SubtitleBoxObservation& result,bool sharedPictureAvailable,bool discardedBottomOnly)
    {
        const int nativeTolerance=(std::max)(1,source.height/180);
        const bool currentPhysicalBars=!discardedBottomOnly && result.barAuthority && result.barEvidence.top>0 &&
            result.barEvidence.bottom<source.height &&
            std::abs(result.barEvidence.top-result.pictureTop)<=nativeTolerance &&
            std::abs(result.barEvidence.bottom-result.pictureBottom)<=nativeTolerance;
        const auto picture=sharedPictureAvailable ?
            SubtitleBoxRect{0,result.pictureTop,source.width,result.pictureBottom} : SubtitleBoxRect{};
        const auto proof=currentPhysicalBars ? SubtitleLocalGlyphProof{} :
            ProveCurrentSubtitleGlyphBacking(source,result.text,result.ink.get(),64000,
                discardedBottomOnly,picture);
        result.glyphLocalProofReason=currentPhysicalBars ? "current-physical-source-support" : proof.reason;
        result.glyphLocalMismatchX=proof.mismatchX;result.glyphLocalMismatchY=proof.mismatchY;
        result.glyphLocalMismatchLuma=proof.mismatchLuma;
        if(currentPhysicalBars || (proof.accepted &&
            (!discardedBottomOnly || proof.verifiedBounds.top>=result.pictureBottom))) {
            result.glyphLocalVerifiedBounds=currentPhysicalBars ? result.text.bounds : proof.verifiedBounds;
            result.sharedNativePhysicalSupport=currentPhysicalBars;
            result.glyphLocalBlackFloor=proof.blackFloor;
            result.glyphSupportIdentity=result.identity;
            result.glyphSupportPolicy=result.policyGeneration;result.glyphSupportContinuity=result.continuityGeneration;
            result.glyphSupportTop=result.pictureTop;result.glyphSupportBottom=result.pictureBottom;
            const bool fromTop=result.text.anchor.top+result.text.anchor.bottom<
                result.pictureTop+result.pictureBottom;
            result.glyphLocalTop=!currentPhysicalBars && fromTop;
            result.glyphLocalBottom=!currentPhysicalBars && !fromTop;
        } else {
            // Preserve geometry and probe diagnostics, never present
            // an unverified local capture as subtitle/cleanup pixels.
            result.text.detected=false;
            result.text.diagnosticReason=proof.accepted ?
                "cue-not-in-discarded-bottom-strip" : proof.reason;
        }
    }

    inline SubtitleBoxObservation Measure(SubtitleBoxDetector& scanner,
        const AnalysisLumaSource& source, const ActivePictureEvidence& raw,
        const ActivePictureFrameIdentity& identity, bool discontinuity,
        const SubtitleBarTrackingReference& priorBar = {},
        uint64_t policyGeneration = 0, uint64_t continuityGeneration = 0,
        const SubtitlePictureAuthority& sharedPicture = {})
    {
        SubtitleBoxObservation result;
        const auto start = std::chrono::steady_clock::now();
        result.identity = identity; result.analyzed = true;
        result.nearBarDistance=scanner.NearBarDistance();
        result.optimizationMode=scanner.OptimizationMode();
        result.scriptHint=scanner.ScriptHint();
        result.width = source.width; result.height = source.height;
        result.policyGeneration = policyGeneration;
        result.continuityGeneration = continuityGeneration;
        result.discontinuity = discontinuity;
        result.incomingBarTrackingReference = priorBar;
        result.sharedPicture=sharedPicture;
        auto measureClearance=[&]() {
            // A rejected grouping can contain bright picture components while
            // the exterior native bar remains clear. Measure only that
            // ambiguous completed scan, off the render thread.
            if(NeedsCurrentSubtitleBarStripClearance(result))
                result.barStripClearance=MeasureSubtitleBarStripClearance(
                    source,identity,policyGeneration,continuityGeneration,
                    result.pictureTop,result.pictureBottom);
        };
        if(sharedPicture.required) {
            const bool sharedPictureAvailable=
                sharedPicture.AvailableFor(identity,source.width,source.height);
            result.pictureAuthorityUnavailableForMeasurement=
                source.IsValid() && !sharedPictureAvailable;
            result.inspectionCandidateUsed=!sharedPictureAvailable &&
                sharedPicture.inspectionCandidate.AvailableFor(identity,source.width,source.height,
                    policyGeneration,continuityGeneration);
            const auto& scanBounds=sharedPictureAvailable?sharedPicture.bounds:sharedPicture.inspectionCandidate.bounds;
            result.barEvidence.reason="shared-classic-authority-unavailable";
            if (!sharedPictureAvailable && !result.inspectionCandidateUsed && source.IsValid()) {
                // Cold acquisition must not wait for presentation authority.
                // Scan only currently measured physical bars, without mirrored,
                // tracked, or caption-derived planes. Keep the shared snapshot
                // unchanged: these measurements do not authorize presentation.
                result.barEvidence=ExtractSubtitleBarEvidence(source);
                result.pictureTop=result.barEvidence.top;
                result.pictureBottom=result.barEvidence.bottom;
                result.barAuthority=result.barEvidence.available;
                result.independentBarAnalysis=result.barAuthority &&
                    result.pictureTop>0 && result.pictureBottom<source.height;
                if (result.barAuthority) {
                    scanner.ResetForFreshFrame();
                    result.text=scanner.Analyze(source,result.pictureTop,result.pictureBottom,
                        identity.acceptedSequence,identity.viewportGeneration);
                    result.ink=scanner.InkSnapshot();
                }
            }
            if((sharedPictureAvailable || result.inspectionCandidateUsed) && source.IsValid()) {
                // AR owns geometry. Do not independently rediscover or reject its
                // retained planes when a dark scene or caption obscures an edge.
                result.sharedNativeGeometry=true;
                result.pictureTop=scanBounds.top;result.pictureBottom=scanBounds.bottom;
                // Independent source checks remain available for the existing
                // capture/backing rules and AR proof. They never replace these
                // shared planes or veto subtitle geometry when an edge is lost.
                result.barEvidence=ExtractSubtitleBarEvidence(source);
                result.barAuthority=result.barEvidence.available;
                const bool discardedBottomOnly = result.inspectionCandidateUsed &&
                    sharedPicture.inspectionCandidate.discardedBottomOnly;
                if(!discardedBottomOnly)scanner.ResetForFreshFrame();
                result.text=scanner.Analyze(source,discardedBottomOnly?0:result.pictureTop,result.pictureBottom,
                    identity.acceptedSequence,identity.viewportGeneration,discardedBottomOnly,sharedPictureAvailable);
                result.ink=scanner.InkSnapshot();
                result.sharedProbeAttempted=true;
                result.sharedProbeDetected=result.text.detected;
                result.sharedProbeWorkLimit=result.text.workLimit;
                result.sharedProbeAnchor=result.text.anchor;
                result.sharedProbeReason=result.text.diagnosticReason;
                if(result.text.detected && !result.text.held && !result.text.workLimit) {
                    CheckCurrentGlyphSupport(source,result,sharedPictureAvailable,discardedBottomOnly);
                }
            }
            measureClearance();
            result.analysisMs=std::chrono::duration<double,std::milli>(
                std::chrono::steady_clock::now()-start).count();
            return result;
        }

        // Raw crop evidence is retained by the caller for its own purpose. Its
        // connected-picture veto cannot decide whether edge-crossing text exists.
        (void)raw;
        result.barEvidence = ExtractSubtitleBarEvidence(source);
        const auto& bounds = result.barEvidence;
        result.barAuthority = bounds.available;
        result.pictureTop = bounds.top; result.pictureBottom = bounds.bottom;
        if (!discontinuity && priorBar.IsImmediatePredecessor(identity,source.width,source.height,
            policyGeneration,continuityGeneration,scanner.ScriptHint()))
        {
            result.hasBarTrackingReference = true;
            result.barTrackingReferenceIdentity = priorBar.identity;
            result.barTrackingReferenceTop = priorBar.pictureTop;
            result.barTrackingReferenceBottom = priorBar.pictureBottom;
            result.barEvidence = RevalidateSubtitleBarEvidence(source,bounds,
                priorBar.pictureTop,priorBar.pictureBottom);
            result.barTrackingAuthority = result.barEvidence.topRevalidatedAtReference ||
                result.barEvidence.bottomRevalidatedAtReference;
            if (result.barEvidence.topRevalidatedAtReference)
                result.pictureTop = priorBar.pictureTop;
            if (result.barEvidence.bottomRevalidatedAtReference)
                result.pictureBottom = priorBar.pictureBottom;
        }
        // If a current caption itself crosses a previously proved lower bar
        // plane, its bright strokes can trip the generic long-intrusion veto.
        // Scan provisionally at that old plane, then let only detector-owned
        // glyph pixels explain the intrusion. The independent masked check
        // still requires fresh distributed edge evidence and a mostly black
        // unmasked bar. This path never changes native active-picture bounds.
        bool provisionalMeasurement = false;
        if (!discontinuity && priorBar.IsImmediatePredecessor(identity,source.width,source.height,
                policyGeneration,continuityGeneration,scanner.ScriptHint()) && priorBar.pictureBottom<source.height &&
            !result.barEvidence.bottomRevalidatedAtReference &&
            !result.barEvidence.bottomRevalidatedNearby &&
            bounds.bottom==source.height &&
            !(bounds.bottom<source.height &&
                std::abs(bounds.bottom-priorBar.pictureBottom)>(std::max)(2,source.height/540)))
        {
            result.trackedBottomHypothesisAttempted=true;
            scanner.ResetForFreshFrame();
            const auto provisional=scanner.Analyze(source,result.pictureTop,priorBar.pictureBottom,
                identity.acceptedSequence,identity.viewportGeneration);
            const auto provisionalInk=scanner.InkSnapshot();
            result.trackedBottomHypothesisDetected=provisional.detected;
            result.trackedBottomHypothesisAnchor=provisional.anchor;
            result.trackedBottomHypothesisCrosses=provisional.anchor.Valid() &&
                provisional.anchor.top<priorBar.pictureBottom &&
                provisional.anchor.bottom>=priorBar.pictureBottom;
            if (result.trackedBottomHypothesisDetected && result.trackedBottomHypothesisCrosses && provisionalInk)
            {
                auto masked=RevalidateSubtitleBarEvidence(source,bounds,priorBar.pictureTop,
                    priorBar.pictureBottom,provisionalInk.get(),&provisional.anchor);
                result.trackedBottomHypothesisSupport=masked.bottomReferenceBoundarySupport;
                result.trackedBottomHypothesisBlackFraction=masked.bottomReferenceBlackFraction;
                result.trackedBottomHypothesisMaxIntrusion=masked.bottomReferenceMaxIntrusion;
                result.trackedBottomHypothesisProved=masked.bottomRevalidatedAtReference;
                if (masked.bottomRevalidatedAtReference)
                {
                    result.barEvidence=masked;
                    result.barTrackingAuthority=true;
                    result.pictureBottom=priorBar.pictureBottom;
                    result.text=provisional;
                    result.ink=provisionalInk;
                    provisionalMeasurement=true;
                }
            }
        }
        // A hidden boundary must not prevent recognition of a plainly black-
        // backed caption. Require the opposite encoded bar, then provisionally
        // scan only the outer third. Accept only a current black strip whose
        // nonblack samples are explained by this detector's owned glyphs.
        const bool missingBottom=bounds.top>0 && result.pictureBottom==source.height;
        const bool missingTop=bounds.bottom<source.height && result.pictureTop==0;
        if(!provisionalMeasurement && (missingBottom || missingTop)) {
            scanner.ResetForFreshFrame();
            const int probeTop=missingTop?source.height/3:result.pictureTop;
            const int probeBottom=missingBottom?source.height*2/3:result.pictureBottom;
            const auto candidate=scanner.Analyze(source,probeTop,probeBottom,
                identity.acceptedSequence,identity.viewportGeneration);
            const auto candidateInk=scanner.InkSnapshot();
            int plane=0;
            if(ProveSubtitleCaptionStrip(source,candidate,candidateInk.get(),missingBottom,
                missingBottom?bounds.bottomFloor:bounds.topFloor,plane)) {
                if(missingBottom) {
                    result.pictureBottom=plane;result.barEvidence.bottom=plane;
                    result.barEvidence.captionBackedBottom=true;
                    result.barEvidence.reason="caption-backed-bottom-strip";
                } else {
                    result.pictureTop=plane;result.barEvidence.top=plane;
                    result.barEvidence.captionBackedTop=true;
                    result.barEvidence.reason="caption-backed-top-strip";
                }
                // The proved strip contains every accepted row; reuse the
                // same measurement rather than pay for another full scan.
                result.text=candidate;result.ink=candidateInk;
                provisionalMeasurement=true;
            }
        }
        if (result.barAuthority || result.barTrackingAuthority)
        {
            if (!provisionalMeasurement) {
                scanner.ResetForFreshFrame();
                result.text = scanner.Analyze(source, result.pictureTop, result.pictureBottom,
                    identity.acceptedSequence, identity.viewportGeneration);
                result.ink = scanner.InkSnapshot();
            }
            const auto& anchor=result.text.anchor;
            // Any glyph ink in a tracked bar depends on that boundary, even if
            // the whole line sits well inside the bar instead of crossing it.
            const bool anchorInTrackedTopBar=anchor.Valid() && anchor.top<result.pictureTop;
            const bool anchorInTrackedBottomBar=anchor.Valid() && anchor.bottom>result.pictureBottom;
            const bool topStrongAtAnchor=bounds.top>0 && bounds.top==result.pictureTop;
            const bool bottomStrongAtAnchor=bounds.bottom<source.height &&
                bounds.bottom==result.pictureBottom;
            result.currentAnchorUsesTrackedEdge=
                (result.barEvidence.topRevalidatedAtReference && !topStrongAtAnchor &&
                    anchorInTrackedTopBar) ||
                (result.barEvidence.bottomRevalidatedAtReference && !bottomStrongAtAnchor &&
                    anchorInTrackedBottomBar);
        }
        result.independentBarAnalysis=result.barAuthority && !result.barTrackingAuthority &&
            !result.currentAnchorUsesTrackedEdge && result.pictureTop>0 &&
            result.pictureBottom<source.height && !result.barEvidence.topRevalidatedAtReference &&
            !result.barEvidence.bottomRevalidatedAtReference && !result.barEvidence.captionBackedTop &&
            !result.barEvidence.captionBackedBottom;
        measureClearance();
        result.analysisMs = std::chrono::duration<double,std::milli>(
            std::chrono::steady_clock::now()-start).count();
        return result;
    }

    // A completed independent scan belongs to these exact pixels, not to the
    // presentation snapshot used when the job was submitted. This rebinds only
    // that snapshot; frame/settings/continuity checks remain mandatory.
    inline bool RebindIndependentPicture(SubtitleBoxObservation& observation,
        const SubtitlePictureAuthority& picture)
    {
        if((observation.sharedPicture.inspectionCandidate.valid &&
                !observation.sharedPicture.inspectionCandidate.AvailableFor(observation.identity,observation.width,observation.height,
                    observation.policyGeneration,observation.continuityGeneration)) ||
            (picture.inspectionCandidate.valid &&
                !picture.inspectionCandidate.AvailableFor(observation.identity,observation.width,observation.height,
                    observation.policyGeneration,observation.continuityGeneration)))return false;
        if (observation.sharedPicture.Matches(picture)) return true;
        // Empty-hint results must never be relabeled as nominated scans, nor
        // can a completed dependent scan change its nomination or authority.
        if(observation.sharedPicture.inspectionCandidate.valid || picture.inspectionCandidate.valid)
            return false;
        const bool bothSnapshotsUnavailable=
            observation.pictureAuthorityUnavailableForMeasurement &&
            observation.sharedPicture.required && picture.required &&
            !observation.sharedPicture.AvailableFor(
                observation.identity,observation.width,observation.height) &&
            !picture.AvailableFor(
                observation.identity,observation.width,observation.height);
        if (bothSnapshotsUnavailable && observation.analyzed &&
            !observation.analysisRefresh && !observation.pendingRefresh &&
            !observation.discontinuity && !observation.barTrackingAuthority &&
            !observation.currentAnchorUsesTrackedEdge &&
            !observation.hasBarTrackingReference)
        {
            observation.sharedPicture=picture;
            return true;
        }
        if (!observation.independentBarAnalysis || !observation.analyzed ||
            observation.analysisRefresh || observation.pendingRefresh ||
            observation.barTrackingAuthority || observation.currentAnchorUsesTrackedEdge)
            return false;
        observation.sharedPicture=picture;
        return true;
    }

    // Queue retirement invalidates temporal proof, but not a complete scan of
    // this exact frame under the same explicit picture authority. Callers must
    // still check frame identity, policy, script and authority before reuse.
    inline bool CanRebindIndependentMeasurement(const SubtitleBoxObservation& observation,
        uint64_t continuityGeneration)
    {
        if(observation.continuityGeneration==continuityGeneration)return true;
        if(observation.sharedNativeGeometry)return false;
        // Independent AR certificates bind to the original continuity. Rescan
        // after retirement instead of retaining a scan with an unusable proof.
        if(observation.independentBarAnalysis)return false;
        if(!observation.analyzed || observation.analysisRefresh || observation.pendingRefresh ||
            ((!HasSharedNativeGeometry(observation)) && (observation.glyphLocalTop || observation.glyphLocalBottom)) ||
            !observation.sharedPicture.required || (!observation.barAuthority && !HasSharedNativeGeometry(observation)) ||
            observation.barTrackingAuthority ||
            observation.currentAnchorUsesTrackedEdge ||
            !observation.sharedPicture.AvailableFor(observation.identity,observation.width,observation.height) ||
            observation.pictureTop!=observation.sharedPicture.bounds.top ||
            observation.pictureBottom!=observation.sharedPicture.bounds.bottom)return false;
        return true;
    }

    inline bool RebindIndependentMeasurement(SubtitleBoxObservation& observation,
        uint64_t continuityGeneration)
    {
        if(observation.continuityGeneration==continuityGeneration)return true;
        if(!CanRebindIndependentMeasurement(observation,continuityGeneration))return false;
        observation.continuityGeneration=continuityGeneration;
        observation.incomingBarTrackingReference={};
        return true;
    }

    // A completed exact-source scan can survive a queue-only continuity break.
    // This changes only the copied subtitle measurement, never AR proof history.
    // The caller must supply an explicit, verified backlog-retirement token.
    inline bool RebindCompletedIndependentScanAfterBacklog(
        SubtitleBoxObservation& observation, uint64_t continuityGeneration,
        bool backlogRetirementOnly)
    {
        if (!backlogRetirementOnly || !continuityGeneration ||
            observation.continuityGeneration == continuityGeneration ||
            !observation.analyzed || !observation.independentBarAnalysis ||
            !observation.barAuthority || !observation.barEvidence.available ||
            observation.barTrackingAuthority ||
            observation.currentAnchorUsesTrackedEdge || observation.discontinuity ||
            observation.analysisRefresh || observation.pendingRefresh ||
            observation.barEvidence.topRevalidatedAtReference ||
            observation.barEvidence.topRevalidatedNearby ||
            observation.barEvidence.bottomRevalidatedAtReference ||
            observation.barEvidence.bottomRevalidatedNearby ||
            observation.barEvidence.captionBackedTop ||
            observation.barEvidence.captionBackedBottom ||
            observation.glyphLocalTop || observation.glyphLocalBottom ||
            !observation.text.detected || observation.text.held ||
            observation.text.workLimit || !observation.ink ||
            observation.pictureTop != observation.barEvidence.top ||
            observation.pictureBottom != observation.barEvidence.bottom)
            return false;
        observation.continuityGeneration = continuityGeneration;
        observation.incomingBarTrackingReference = {};
        // The worker's subtitle-assisted crop proof belongs to the old AR
        // continuity. Presentation may use current glyph pixels, never this proof.
        observation.subtitleArProof = {};
        observation.subtitleArDarkness = {};
        return true;
    }

    inline bool CanReuseMeasurement(const SubtitleBoxObservation& observation,
        const ActivePictureFrameIdentity& identity, int width, int height,
        uint64_t policyGeneration, uint64_t continuityGeneration,
        bool discontinuity, const SubtitleBarTrackingReference& currentReference,
        SubtitleScriptHint scriptHint = SubtitleScriptHint::Latin)
    {
        if (observation.scriptHint!=scriptHint || !observation.analyzed ||
            !SameAnalysisFrameIdentity(observation.identity,identity) ||
            observation.width != width || observation.height != height ||
            observation.policyGeneration != policyGeneration ||
            observation.continuityGeneration != continuityGeneration ||
            observation.discontinuity != discontinuity) return false;
        if(observation.inspectionCandidateUsed &&
            !observation.sharedPicture.inspectionCandidate.AvailableFor(identity,width,height,
                policyGeneration,continuityGeneration))return false;
        // The available shared-picture branch measures current pixels and
        // returns before consulting priorBar. This includes partial/negative
        // scans: accepting their result does not turn unsearched bars into
        // clean absence or authorize a crop. The worker's exact-key lookup
        // separately requires the same shared-picture snapshot and settings.
        if (observation.sharedPicture.required &&
            !observation.pictureAuthorityUnavailableForMeasurement &&
            observation.sharedPicture.AvailableFor(identity,width,height) &&
            !observation.barTrackingAuthority && !observation.hasBarTrackingReference &&
            !observation.currentAnchorUsesTrackedEdge &&
            !observation.analysisRefresh && !observation.pendingRefresh)
            return true;
        if (observation.pictureAuthorityUnavailableForMeasurement &&
            observation.sharedPicture.required &&
            !observation.sharedPicture.AvailableFor(identity,width,height) &&
            !observation.barTrackingAuthority && !observation.hasBarTrackingReference &&
            !observation.currentAnchorUsesTrackedEdge &&
            !observation.analysisRefresh && !observation.pendingRefresh)
            return true; // This exact-frame cold scan never consumed the supplied predecessor.
        if (observation.text.detected && observation.barAuthority &&
            !observation.glyphLocalTop && !observation.glyphLocalBottom &&
            !observation.currentAnchorUsesTrackedEdge &&
            observation.pictureTop==observation.barEvidence.top &&
            observation.pictureBottom==observation.barEvidence.bottom)
            return true; // This frame supplied its own bar and glyph evidence.
        if (!currentReference.valid && observation.incomingBarTrackingReference.valid &&
            !discontinuity && !observation.text.detected && !observation.text.held &&
            !observation.text.workLimit &&
            observation.text.diagnosticReason &&
            std::strcmp(observation.text.diagnosticReason,"no-bright-ink")==0 &&
            observation.independentBarAnalysis && observation.barAuthority &&
            !observation.barTrackingAuthority && !observation.hasBarTrackingReference &&
            !observation.currentAnchorUsesTrackedEdge &&
            !observation.analysisRefresh && !observation.pendingRefresh &&
            !observation.barEvidence.topRevalidatedAtReference &&
            !observation.barEvidence.topRevalidatedNearby &&
            !observation.barEvidence.bottomRevalidatedAtReference &&
            !observation.barEvidence.bottomRevalidatedNearby &&
            !observation.barEvidence.captionBackedTop &&
            !observation.barEvidence.captionBackedBottom &&
            observation.pictureTop==observation.barEvidence.top &&
            observation.pictureBottom==observation.barEvidence.bottom)
            return true; // The current frame proved empty bars; no new predecessor can alter its result.
        const auto& measuredReference = observation.incomingBarTrackingReference;
        if (measuredReference.valid != currentReference.valid) return false;
        if (measuredReference.valid &&
            (measuredReference.width != currentReference.width ||
            measuredReference.height != currentReference.height ||
            measuredReference.pictureTop != currentReference.pictureTop ||
            measuredReference.pictureBottom != currentReference.pictureBottom ||
            measuredReference.policyGeneration != currentReference.policyGeneration ||
            measuredReference.continuityGeneration != currentReference.continuityGeneration ||
            measuredReference.scriptHint != currentReference.scriptHint ||
            !SameAnalysisFrameIdentity(measuredReference.identity,currentReference.identity))) return false;
        if (!observation.barTrackingAuthority) return true;
        return observation.hasBarTrackingReference &&
            currentReference.IsImmediatePredecessor(identity,width,height,
                policyGeneration,continuityGeneration,observation.scriptHint) &&
            SameAnalysisFrameIdentity(observation.barTrackingReferenceIdentity,
                currentReference.identity) &&
            observation.barTrackingReferenceTop == currentReference.pictureTop &&
            observation.barTrackingReferenceBottom == currentReference.pictureBottom;
    }

    // Diagnostic bits preserve the existing context contract. They distinguish
    // an unavailable edge/epoch from a native pixel comparison that disagreed.
    inline unsigned ContextMismatchMask(const SubtitleBoxObservation& a,const SubtitleBoxObservation& b)
    {
        const auto& x=a.identity;const auto& y=b.identity;
        unsigned mask=0;
        if(x.transportGeneration!=y.transportGeneration)mask|=1u;
        if(x.sourceFormatGeneration!=y.sourceFormatGeneration)mask|=2u;
        if(x.analysisDomainKey!=y.analysisDomainKey)mask|=4u;
        if(x.viewportGeneration!=y.viewportGeneration)mask|=8u;
        if(x.rendererGeneration!=y.rendererGeneration)mask|=16u;
        if(a.width!=b.width || a.height!=b.height)mask|=32u;
        if(a.nearBarDistance!=b.nearBarDistance)mask|=64u;
        if(a.scriptHint!=b.scriptHint)mask|=128u;
        if((a.pictureTop>0)!=(b.pictureTop>0))mask|=256u;
        if((a.pictureBottom<a.height)!=(b.pictureBottom<b.height))mask|=512u;
        if(std::abs(a.pictureTop-b.pictureTop)>=(std::max)(1,a.height/180))mask|=1024u;
        if(std::abs(a.pictureBottom-b.pictureBottom)>=(std::max)(1,a.height/180))mask|=2048u;
        if(!HasSubtitleGeometry(a) || !HasSubtitleGeometry(b))mask|=4096u;
        // Stable native geometry bounds the whole cue's sampling excursion.
        // Two noisy estimates inside that fixed band are not a context reset.
        // All format/source/policy/bar-presence constraints remain independent.
        if(StableNativeSubtitleGeometry(a,b))mask&=~(1024u|2048u);
        return mask;
    }
    inline bool SameContext(const SubtitleBoxObservation& a, const SubtitleBoxObservation& b)
    {
        return ContextMismatchMask(a,b)==0;
    }

    template<size_t N>
    inline bool SimilarSignature(const std::array<uint64_t, N>& a,
        const std::array<uint64_t, N>& b)
    {
        int difference = 0, total = 0;
        auto bits = [](uint64_t value) { int n = 0; for (; value; value &= value - 1) ++n; return n; };
        for (size_t i = 0; i < a.size(); ++i)
        { difference += bits(a[i] ^ b[i]); total += bits(a[i] | b[i]); }
        return total > 0 && difference * 100 <= total * 25;
    }

    constexpr unsigned MaxLineSignatureDifferencePercent = 25;
    inline bool SimilarSignature(const std::array<uint8_t, 1024>& a,
        const std::array<uint8_t, 1024>& b, SubtitleCuePairTrace* trace = nullptr)
    {
        unsigned difference = 0, total = 0;
        for (size_t i = 0; i < a.size(); ++i)
        {
            difference += static_cast<unsigned>(std::abs(int(a[i])-int(b[i])));
            total += (std::max)(a[i],b[i]);
        }
        if (trace) {
            trace->signatureDelta = static_cast<int>(difference);
            trace->signatureTotal = static_cast<int>(total);
        }
        return total > 0 && difference * 100 <= total * MaxLineSignatureDifferencePercent;
    }

    inline bool SameLine(const SubtitleBoxRect& a, const SubtitleBoxRect& b, int tolerance)
    {
        return a.Valid() && b.Valid() && std::abs(a.left-b.left) <= tolerance &&
            std::abs(a.right-b.right) <= tolerance && std::abs(a.top-b.top) <= tolerance &&
            std::abs(a.bottom-b.bottom) <= tolerance;
    }

    inline bool ContainsCurrentInk(const SubtitleBoxRect& box, const SubtitleBoxResult& text)
    {
        if (!box.Valid()) return false;
        for (int i = 0; i < text.lineCount; ++i)
        {
            const auto& line = text.lineBounds[i];
            if (line.left < box.left || line.top < box.top ||
                line.right > box.right || line.bottom > box.bottom) return false;
        }
        return true;
    }

    inline bool ContainsMatchedInk(const SubtitleBoxRect& box, const SubtitleBoxResult& current,
        const SubtitleBoxResult& accepted, int tolerance)
    {
        for (int i = 0; i < current.lineCount; ++i)
            for (int j = 0; j < accepted.lineCount; ++j)
                if (SameLine(current.lineBounds[i],accepted.lineBounds[j],tolerance) &&
                    SimilarSignature(current.lineSignatures[i],accepted.lineSignatures[j]))
                {
                    const auto& line = current.lineBounds[i];
                    if (line.left < box.left || line.top < box.top ||
                        line.right > box.right || line.bottom > box.bottom) return false;
                }
        return true;
    }

    inline bool SameCue(const SubtitleBoxObservation& a, const SubtitleBoxObservation& b,
        SubtitleCuePairTrace* trace = nullptr)
    {
        const unsigned mismatch = ContextMismatchMask(a,b);
        const int tolerance = (std::max)(4, a.height / 180);
        if (trace) {
            *trace = {};
            trace->base = a.identity.acceptedSequence;
            trace->candidate = b.identity.acceptedSequence;
            trace->baseFrame = a.identity.sourceFrameNumber;
            trace->candidateFrame = b.identity.sourceFrameNumber;
            trace->baseLines = a.text.lineCount;
            trace->candidateLines = b.text.lineCount;
            trace->contextMask = mismatch;
            trace->tolerance = tolerance;
            trace->reason = mismatch ? "context" : "no-detection";
        }
        if (mismatch || !a.text.detected || !b.text.detected) return false;
        // Every common-height line must agree. An unchanged bottom line cannot
        // lend confirmation to a changed upper line. Missing lines may be added.
        int matches = 0;
        unsigned matchedBaseRows = 0, matchedFutureRows = 0;
        for (int i = 0; i < a.text.lineCount; ++i)
            for (int j = 0; j < b.text.lineCount; ++j)
            {
                const auto& x = a.text.lineBounds[i]; const auto& y = b.text.lineBounds[j];
                if (std::abs(x.top-y.top) > tolerance || std::abs(x.bottom-y.bottom) > tolerance) continue;
                if (trace) {
                    trace->row = i; trace->other = j;
                    trace->baseRect = x; trace->candidateRect = y;
                    trace->signatureDelta = trace->signatureTotal = -1;
                }
                if (!SameLine(x,y,tolerance)) {
                    if (trace) trace->reason = "line-geometry";
                    return false;
                }
                if (!SimilarSignature(a.text.lineSignatures[i],b.text.lineSignatures[j],trace)) {
                    if (trace) trace->reason = "line-signature";
                    return false;
                }
                ++matches;
                if (trace) {
                    trace->matched = matches;
                    matchedBaseRows |= 1u << i;
                    matchedFutureRows |= 1u << j;
                }
            }
        const int required = (std::min)(a.text.lineCount,b.text.lineCount);
        const bool same = matches > 0 && matches == required;
        if (trace) {
            trace->reason = same ? "all-lines-match" : "common-height-line-count";
            if (matches < required) {
                // No common-height counterpart was compared for these rows.
                // Show the unmatched rectangles without comparing new row pairs.
                int base = 0, future = 0;
                while (base < a.text.lineCount && (matchedBaseRows & (1u << base))) ++base;
                while (future < b.text.lineCount && (matchedFutureRows & (1u << future))) ++future;
                if (base < a.text.lineCount && future < b.text.lineCount) {
                    trace->row = base; trace->other = future;
                    trace->baseRect = a.text.lineBounds[base];
                    trace->candidateRect = b.text.lineBounds[future];
                    trace->signatureDelta = trace->signatureTotal = -1;
                }
            }
        }
        return same;
    }

    inline int BarAnchorLine(const SubtitleBoxObservation& observation)
    {
        int best=-1,bestIntrusion=0;
        for(int i=0;i<observation.text.lineCount;++i) {
            const auto& line=observation.text.lineBounds[i];
            const int intrusion=(std::max)(0,observation.pictureTop-line.top)+
                (std::max)(0,line.bottom-observation.pictureBottom);
            if(intrusion>bestIntrusion) {best=i;bestIntrusion=intrusion;}
        }
        if(best>=0)return best;
        // A verified opaque card close to the bar is an equally valid anchor.
        // Proximity belongs to the detector's unpadded backing measurement;
        // cleanup fringes and display padding cannot create this authority.
        if(observation.nearBarDistance<=0 || !observation.text.nearBarEligibilityMeasured ||
            !observation.text.nearBarEligible)return -1;
        int nearest=(std::numeric_limits<int>::max)();
        for(int i=0;i<observation.text.lineCount;++i) {
            const auto& line=observation.text.lineBounds[i];if(!line.Valid())continue;
            int gap=(std::numeric_limits<int>::max)();
            if(observation.pictureTop>0)gap=(std::min)(gap,line.top-observation.pictureTop);
            if(observation.pictureBottom<observation.height)
                gap=(std::min)(gap,observation.pictureBottom-line.bottom);
            if(gap<nearest) {best=i;nearest=gap;}
        }
        return best;
    }

    // Confirm one subtitle row independently at fixed source coordinates.
    // This lets a stable bar-anchored caption survive a separately grouped
    // scene row, while rejecting rows whose bright pixels drift between frames.
    inline bool SameLinePixels(const SubtitleBoxObservation& a, int aLine,
        const SubtitleBoxObservation& b, int bLine)
    {
        if (!SameContext(a,b) || !a.ink || !b.ink || aLine<0 || bLine<0 ||
            aLine>=a.text.lineCount || bLine>=b.text.lineCount) return false;
        const auto& old=ComparisonInk(a,b); const auto& now=ComparisonInk(b,a);
        if (old.width!=now.width || old.height!=now.height || old.step<=0 ||
            old.step!=now.step || old.sourceRows!=now.sourceRows) return false;
        const auto& ar=a.text.lineBounds[aLine]; const auto& br=b.text.lineBounds[bLine];
        const int tolerance=(std::max)(4,a.height/180);
        if (!ar.Valid() || !br.Valid() || std::abs(ar.top-br.top)>tolerance ||
            std::abs(ar.bottom-br.bottom)>tolerance) return false;
        const int left=(std::max)(0,(std::min)(ar.left,br.left)/old.step);
        const int right=(std::min)(old.width,((std::max)(ar.right,br.right)+old.step-1)/old.step);
        const int top=(std::max)(0,(std::min)(ar.top,br.top)/old.step);
        const int bottom=(std::min)(old.height,((std::max)(ar.bottom,br.bottom)+old.step-1)/old.step);
        unsigned ownedInk=0,covered=0;
        for(int y=top;y<bottom;++y) for(int x=left;x<right;++x) {
            if(!old.Get(x,y,true)) continue;
            ++ownedInk;
            covered+=now.Get(x,y);
        }
        return ownedInk>=4 && covered*100>=ownedInk*90;
    }

    inline bool SameCrowdedLine(const SubtitleBoxRect& a,const SubtitleBoxRect& b,int yTolerance)
    {
        return a.Valid() && b.Valid() && std::abs(a.left-b.left)<=2 &&
            std::abs(a.right-b.right)<=2 && std::abs(a.top-b.top)<=yTolerance &&
            std::abs(a.bottom-b.bottom)<=yTolerance;
    }

    inline double OwnedLinePixelCoverage(const SubtitleBoxObservation& reference,int line,
        const SubtitleBoxObservation& current)
    {
        if(!SameContext(reference,current) || !reference.ink || !current.ink || line<0 ||
            line>=reference.text.lineCount) return 0.0;
        const auto& old=ComparisonInk(reference,current);const auto& now=ComparisonInk(current,reference);
        if(old.width!=now.width || old.height!=now.height || old.step<=0 || old.step!=now.step ||
            old.sourceRows!=now.sourceRows) return 0.0;
        const auto& bounds=reference.text.lineBounds[line];
        const int left=(std::max)(0,bounds.left/old.step);
        const int right=(std::min)(old.width,(bounds.right+old.step-1)/old.step);
        const int top=(std::max)(0,bounds.top/old.step);
        const int bottom=(std::min)(old.height,(bounds.bottom+old.step-1)/old.step);
        unsigned owned=0,covered=0;
        for(int y=top;y<bottom;++y)for(int x=left;x<right;++x)
            if(old.Get(x,y,true)) {++owned;covered+=now.Get(x,y);}
        return owned>=4?double(covered)/owned:0.0;
    }

    inline bool OwnedLinePixelsVisible(const SubtitleBoxObservation& reference,int line,
        const SubtitleBoxObservation& current)
    {
        return OwnedLinePixelCoverage(reference,line,current)>=0.90;
    }

    // Find new glyph-like components just outside a cached line. Coordinates
    // are converted from source pixels through the snapshot's sampled rows;
    // previously present scene details are ignored.
    inline bool FindNewInkExtension(const SubtitleInkSnapshot& reference,
        const SubtitleInkSnapshot& current, const SubtitleBoxRect& bounds,
        int sourceWidth, int sourceHeight, SubtitleBoxRect& extension)
    {
        extension={};
        if (!bounds.Valid()) return true;
        if (reference.width!=current.width || reference.height!=current.height ||
            reference.step<=0 || reference.step!=current.step ||
            reference.sourceRows.size()!=size_t(reference.height) ||
            current.sourceRows.size()!=size_t(current.height)) return true;
        const int leftLine=(std::max)(0,bounds.left/current.step);
        const int rightLine=(std::min)(current.width,(bounds.right+current.step-1)/current.step);
        const auto first=std::lower_bound(current.sourceRows.begin(),current.sourceRows.end(),bounds.top);
        const auto last=std::lower_bound(current.sourceRows.begin(),current.sourceRows.end(),bounds.bottom);
        const int topLine=int(first-current.sourceRows.begin());
        const int bottomLine=int(last-current.sourceRows.begin());
        const int lineHeight=bottomLine-topLine;
        if (leftLine>=rightLine || topLine<0 || bottomLine>current.height || lineHeight<=0) return true;
        // Side growth is searched only outside the learned line; a newly
        // appearing row may be wider or RTL edge-aligned, so scan the complete
        // bounded frame width in its vertical band.
        const int left=0;
        const int right=current.width;
        const int top=(std::max)(0,topLine-2*lineHeight-1);
        const int bottom=(std::min)(current.height,bottomLine+2*lineHeight+1);
        if (left>=right || top>=bottom) return true;
        const int roiWidth=right-left,roiHeight=bottom-top;
        // Connected words in Arabic can span several nominal glyph heights.
        // Keep the candidate bounded by both the cue line scale and frame width;
        // baseline, density, novelty, and cue checks below still decide whether
        // it belongs to the established subtitle.
        const int maximumComponentWidth=(std::min)(current.width*98/100,
            (std::max)(lineHeight*14,8));
        std::vector<uint8_t> visited(size_t(roiWidth)*roiHeight,0);
        std::vector<int> pending;
        std::vector<SubtitleBoxRect> candidates;
        auto scanSide=[&](int xStart,int xEnd,int yStart,int yEnd) {
        for (int y=yStart;y<yEnd;++y)
            for (int x=xStart;x<xEnd;++x)
            {
                if (!current.Get(x,y)) continue;
                const size_t start=size_t(y-top)*roiWidth+(x-left);
                if (visited[start]) continue;
                visited[start]=1;pending.clear();pending.push_back(int(start));
                int minX=x,maxX=x,minY=y,maxY=y,pixels=0,newPixels=0;
                for (size_t at=0;at<pending.size();++at)
                {
                    const int index=pending[at],cx=left+index%roiWidth,cy=top+index/roiWidth;
                    ++pixels;minX=(std::min)(minX,cx);maxX=(std::max)(maxX,cx);
                    minY=(std::min)(minY,cy);maxY=(std::max)(maxY,cy);
                    const int sourceY=current.sourceRows[size_t(cy)];
                    const auto oldRow=std::lower_bound(reference.sourceRows.begin(),
                        reference.sourceRows.end(),sourceY);
                    const bool existed=oldRow!=reference.sourceRows.end() && *oldRow==sourceY &&
                        reference.Get(cx,int(oldRow-reference.sourceRows.begin()));
                    newPixels+=!existed;
                    for (int dy=-1;dy<=1;++dy)for (int dx=-1;dx<=1;++dx)
                    {
                        const int nx=cx+dx,ny=cy+dy;
                        if (nx<xStart || nx>=xEnd || ny<top || ny>=bottom || !current.Get(nx,ny)) continue;
                        const size_t next=size_t(ny-top)*roiWidth+(nx-left);
                        if (!visited[next]) {visited[next]=1;pending.push_back(int(next));}
                    }
                }
                const int componentWidth=maxX-minX+1,componentHeight=maxY-minY+1;
                const int boxArea=componentWidth*componentHeight;
                if (pixels>=4 && componentHeight>=(std::max)(3,lineHeight/2) &&
                    componentWidth>=1 && componentWidth<=maximumComponentWidth &&
                    pixels*100>=boxArea*10 && pixels*100<=boxArea*100 &&
                    newPixels*100>=pixels*70)
                {
                    candidates.push_back({minX,minY,maxX+1,maxY+1});
                }
            }
        };
        scanSide(left,leftLine,top,bottom);
        scanSide(rightLine,right,top,bottom);
        scanSide(left,right,top,topLine);
        scanSide(left,right,bottomLine,bottom);
        // A stable bright scene fragment is not automatically a new word.
        // Side extensions share the acquired baseline and plausible word gap.
        // A new row needs at least two aligned components; the full detector
        // remains responsible for independently acquiring singleton lines.
        for(const auto& seed:candidates) {
            const int seedHeight=seed.bottom-seed.top;
            if(seedHeight*3<lineHeight*2 || seedHeight>lineHeight*2)continue;
            SubtitleBoxRect group=seed;
            int count=0,nearestGap=sourceWidth;
            std::vector<uint8_t> joined(candidates.size(),0);
            bool grew=true;
            while(grew) {
                grew=false;
                for(size_t i=0;i<candidates.size();++i) {
                    const auto& candidate=candidates[i];
                    const int candidateHeight=candidate.bottom-candidate.top;
                    const int groupGap=(std::max)(group.left-candidate.right,candidate.left-group.right);
                    if(joined[i] || groupGap>lineHeight*3 || candidateHeight*3<lineHeight*2 ||
                        candidateHeight>lineHeight*2 ||
                        std::abs(candidate.top+candidate.bottom-seed.top-seed.bottom)>lineHeight*2/3)continue;
                    joined[i]=1;grew=true;++count;
                    group={(std::min)(group.left,candidate.left),(std::min)(group.top,candidate.top),
                        (std::max)(group.right,candidate.right),(std::max)(group.bottom,candidate.bottom)};
                    const int gap=(std::max)(leftLine-candidate.right,candidate.left-rightLine);
                    nearestGap=(std::min)(nearestGap,gap);
                }
            }
            const bool sameBaseline=std::abs(group.top+group.bottom-topLine-bottomLine)<=lineHeight*2/3;
            // Match the detector's 98% raster guard. A large-font line may
            // legitimately occupy more than 90% of the frame; rejecting it
            // here would make an established cue miss that confirmed growth.
            if(group.right-group.left>=current.width*98/100)continue;
            if(sameBaseline) {
                if(nearestGap>lineHeight*3)continue;
            } else {
                const int rowGap=(std::max)(topLine-group.bottom,group.top-bottomLine);
                if(count<2 || group.right-group.left<lineHeight || rowGap>lineHeight*2 ||
                    std::abs(group.left+group.right-leftLine-rightLine)>
                        (std::max)(lineHeight*8,(rightLine-leftLine)*2/3))continue;
            }
            const SubtitleBoxRect sourceBounds{
                (std::max)(0,group.left*current.step),current.sourceRows[size_t(group.top)],
                (std::min)(sourceWidth,group.right*current.step),
                (std::min)(sourceHeight,current.sourceRows[size_t(group.bottom-1)]+current.step)};
            if(!extension.Valid())extension=sourceBounds;
            else extension={(std::min)(extension.left,sourceBounds.left),(std::min)(extension.top,sourceBounds.top),
                (std::max)(extension.right,sourceBounds.right),(std::max)(extension.bottom,sourceBounds.bottom)};
        }
        return extension.Valid();
    }

    // Revalidate the actual acquisition pixels at fixed source coordinates.
    // Normalized signatures alone can hide one changed word in a long line.
    // Owned ink supplies positive glyph evidence. Compare glyph interiors,
    // including holes, without treating changing inter-glyph picture pixels as
    // subtitle identity. Newly appearing glyph-sized components still reject.
    // Small overlapping horizontal windows
    // prevent unrelated unchanged words from diluting a local text change.
    inline bool StableBlackBacking(const SubtitleBoxObservation&,const SubtitleBoxObservation&);
    // A retained cue footprint may nominate coordinates, never current pixels.
    // Require its complete footprint in the union of current per-line capture
    // masks and, when local, in this source's verified native rectangle.
    inline bool CurrentGlyphCaptureContains(const SubtitleBoxObservation& current,
        const SubtitleBoxRect& required)
    {
        if(!required.Valid())return false;
        if(current.glyphLocalTop || current.glyphLocalBottom) {
            const auto& v=current.glyphLocalVerifiedBounds;
            if(!v.Valid() || required.left<v.left || required.top<v.top ||
                required.right>v.right || required.bottom>v.bottom)return false;
        }
        const int leading=SubtitleBoxDetector::SamplingStep(current.width,current.height)-1;
        std::array<SubtitleBoxRect,3> masks{};
        std::array<int,8> edges{};edges[0]=required.left;edges[1]=required.right;
        int count=0,edgeCount=2;
        for(int row=0;row<current.text.lineCount && row<3;++row) {
            const auto& r=current.text.lineBounds[row];if(!r.Valid())continue;
            const SubtitleBoxRect capture{(std::max)(0,r.left-leading-2),(std::max)(0,r.top-leading),
                (std::min)(current.width,r.right+2),r.bottom};
            if(required.left>=capture.left && required.top>=capture.top &&
                required.right<=capture.right && required.bottom<=capture.bottom)return true;
            const SubtitleBoxRect clipped{(std::max)(required.left,capture.left),(std::max)(required.top,capture.top),
                (std::min)(required.right,capture.right),(std::min)(required.bottom,capture.bottom)};
            if(clipped.Valid()) {masks[count++]=clipped;edges[edgeCount++]=clipped.left;edges[edgeCount++]=clipped.right;}
        }
        // Rare connected/tall components can span adjacent current line masks.
        // Exact rectangle-union coverage, bounded to3 masks/8 x edges; no scan,
        // allocation or tolerance. Ordinary one-line components returned above.
        std::sort(edges.begin(),edges.begin()+edgeCount);
        for(int x=1;x<edgeCount;++x) {
            if(edges[x]==edges[x-1])continue;
            int covered=required.top;
            for(int pass=0;pass<count && covered<required.bottom;++pass) {
                int next=covered;
                for(int mask=0;mask<count;++mask) {
                    const auto& c=masks[mask];
                    if(c.left<=edges[x-1] && c.right>=edges[x] && c.top<=covered)next=(std::max)(next,c.bottom);
                }
                if(next==covered)return false;covered=next;
            }
            if(covered<required.bottom)return false;
        }
        return count>0;
    }

    struct InkMatchDiagnostics {
        unsigned minimumCoverage=100, maximumDifference=0;
        unsigned componentOwned=0,componentCovered=0,tinyFringeAllowances=0;
        int line=-1;
        const char* reason="not-compared";
        bool backingConfirmed=false;
        bool currentCaptureContainsReferenceInk=true;
        SubtitleBoxRect firstUncoveredFootprint{};
        bool uncoveredExtension=false;
        unsigned contextMismatch=0;
        // Missing reference/current ink, reference detection/work, current work,
        // reference line count, grid shape, invalid line bounds respectively.
        unsigned preconditionFailure=0;
        bool pixelComparisonPerformed=false;
    };
    inline bool SameInkAtReference(const SubtitleBoxObservation& reference,
        const SubtitleBoxObservation& current,unsigned minimumLineCoveragePercent=95, bool backedTracking=false,
        InkMatchDiagnostics* diagnostic=nullptr, bool allowTinyFringeLoss=false)
    {
        if(diagnostic)*diagnostic={};
        auto reject=[&](const char* reason){if(diagnostic)diagnostic->reason=reason;return false;};
        const unsigned contextMismatch=ContextMismatchMask(reference,current);
        unsigned prerequisites=0;
        if(!reference.ink)prerequisites|=1u;
        if(!current.ink)prerequisites|=2u;
        if(!reference.text.detected)prerequisites|=4u;
        if(reference.text.workLimit)prerequisites|=8u;
        if(current.text.workLimit)prerequisites|=16u;
        if(reference.text.lineCount<1 || reference.text.lineCount>3)prerequisites|=32u;
        if(diagnostic) {diagnostic->contextMismatch=contextMismatch;diagnostic->preconditionFailure=prerequisites;}
        if(contextMismatch || prerequisites)return reject("context-or-pixel-proof");
        if(HasCanonicalContinuity(reference)!=HasCanonicalContinuity(current) &&
            reference.ink->sourceRows!=current.ink->sourceRows)
            return reject("continuity-grid-certification-unavailable");
        const auto& old=ComparisonInk(reference,current); const auto& now=ComparisonInk(current,reference);
        const size_t words=(size_t(old.width)*old.height+63)/64;
        if (old.width<=0 || old.height<=0 || old.width>960 || old.height>540 || old.step<=0 ||
            old.width!=now.width || old.height!=now.height || old.step!=now.step ||
            old.width!=(reference.width+old.step-1)/old.step ||
            old.height!=(reference.height+old.step-1)/old.step ||
            old.sourceRows.size()!=size_t(old.height) || now.sourceRows.size()!=size_t(now.height) ||
            old.rawInk.size()!=words || old.ownedInk.size()!=words || now.rawInk.size()!=words) {
            if(diagnostic)diagnostic->preconditionFailure|=64u;
            return reject("context-or-pixel-proof");
        }
        struct Counts { unsigned owned=0,covered=0,different=0,total=0,added=0; };
        unsigned currentBarInk=0;
        bool tinyFringeUsed=false;
        for (int line=0;line<reference.text.lineCount;++line)
        {
            if(diagnostic)diagnostic->line=line;
            bool tinyFringeOnLine=false;
            const auto& bounds=reference.text.lineBounds[line];
            if (!bounds.Valid()) {
                if(diagnostic)diagnostic->preconditionFailure|=128u;
                return reject("context-or-pixel-proof");
            }
            const int left=(std::max)(0,bounds.left/old.step);
            const int right=(std::min)(old.width,(bounds.right+old.step-1)/old.step);
            const int top=(std::max)(0,bounds.top/old.step);
            const int bottom=(std::min)(old.height,(bounds.bottom+old.step-1)/old.step);
            if (left>=right || top>=bottom) {
                if(diagnostic)diagnostic->preconditionFailure|=128u;
                return reject("context-or-pixel-proof");
            }
            if(diagnostic)diagnostic->pixelComparisonPerformed=true;
            const int roiWidth=right-left,roiHeight=bottom-top;
            std::vector<uint8_t> glyphEnvelope(size_t(roiWidth)*roiHeight,0);
            std::vector<uint8_t> visited(glyphEnvelope.size(),0);
            std::vector<int> pending;
            // Ownership is fixed at acquisition. Flood each owned component
            // to preserve its interior holes while excluding surrounding scene.
            for(int y=top;y<bottom;++y)for(int x=left;x<right;++x) {
                const size_t start=size_t(y-top)*roiWidth+x-left;
                if(visited[start] || !old.Get(x,y,true))continue;
                visited[start]=1;pending.clear();pending.push_back(int(start));
                int minX=x,maxX=x,minY=y,maxY=y;
                unsigned owned=0,covered=0;
                bool missingInterior=false;
                for(size_t at=0;at<pending.size();++at) {
                    const int index=pending[at],cx=left+index%roiWidth,cy=top+index/roiWidth;
                    minX=(std::min)(minX,cx);maxX=(std::max)(maxX,cx);
                    minY=(std::min)(minY,cy);maxY=(std::max)(maxY,cy);++owned;
                    const auto row=std::lower_bound(now.sourceRows.begin(),now.sourceRows.end(),old.sourceRows[cy]);
                    const bool present=row!=now.sourceRows.end() && *row==old.sourceRows[cy] &&
                        now.Get(cx,int(row-now.sourceRows.begin()));
                    covered+=present;
                    if(!present) {
                        bool fringe=false;
                        for(int dy=-1;dy<=1;++dy)for(int dx=-1;dx<=1;++dx)
                            fringe |= !old.Get(cx+dx,cy+dy,true);
                        missingInterior |= !fringe;
                    }
                    for(int dy=-1;dy<=1;++dy)for(int dx=-1;dx<=1;++dx) {
                        const int nx=cx+dx,ny=cy+dy;
                        if(nx<left || nx>=right || ny<top || ny>=bottom || !old.Get(nx,ny,true))continue;
                        const size_t next=size_t(ny-top)*roiWidth+nx-left;
                        if(!visited[next]) {visited[next]=1;pending.push_back(int(next));}
                    }
                }
                // The component traversal already computed its native extent.
                // A current line may lose blank detector margins, but never a
                // known glyph or its native horizontal AA fringe (vertical capture
                // uses sampled rows, without an added AA margin). This is coordinate
                // evidence only; current worker pixel ownership is still required.
                if(diagnostic) {
                    const SubtitleBoxRect component{(std::max)(0,minX*old.step-2),
                        old.sourceRows[size_t(minY)],
                        (std::min)(current.width,maxX*old.step+3),
                        (std::min)(current.height,old.sourceRows[size_t(maxY)]+1)};
                    if(diagnostic->currentCaptureContainsReferenceInk && !CurrentGlyphCaptureContains(current,component)) {
                        diagnostic->currentCaptureContainsReferenceInk=false;
                        diagnostic->firstUncoveredFootprint=component;
                    }
                }
                if(!backedTracking && owned>=4 && covered*100<owned*85) {
                    // At this sampling scale one fringe pixel is 17--20% of a
                    // tiny dot. Retention may tolerate that quantization only
                    // once per cue, with fresh backing and near-exact line proof.
                    if(!allowTinyFringeLoss || tinyFringeUsed || missingInterior ||
                        owned<5 || owned>6 || covered+1!=owned) {
                        if(diagnostic) {diagnostic->componentOwned=owned;diagnostic->componentCovered=covered;}
                        return reject("component-coverage");
                    }
                    if(diagnostic)++diagnostic->tinyFringeAllowances;
                    tinyFringeUsed=tinyFringeOnLine=true;
                }
                for(int yy=minY;yy<=maxY;++yy)for(int xx=minX;xx<=maxX;++xx)
                    glyphEnvelope[size_t(yy-top)*roiWidth+xx-left]=1;
            }
            // A new glyph in previously empty line space cannot be silently
            // ignored as background. Small transient scene fragments are not
            // sufficient; require a component with the scale of this line.
            std::fill(visited.begin(),visited.end(),0);
            for(int y=top;y<bottom;++y)for(int x=left;x<right;++x) {
                const size_t start=size_t(y-top)*roiWidth+x-left;
                const auto row=std::lower_bound(now.sourceRows.begin(),now.sourceRows.end(),old.sourceRows[y]);
                const int nowY=row!=now.sourceRows.end() && *row==old.sourceRows[y] ? int(row-now.sourceRows.begin()) : -1;
                if(visited[start] || glyphEnvelope[start] || old.Get(x,y) || nowY<0 || !now.Get(x,nowY))continue;
                visited[start]=1;pending.clear();pending.push_back(int(start));
                int minX=x,maxX=x,minY=y,maxY=y;
                unsigned detachedPixels=0;
                int detachedTop=bottom,detachedBottom=top;
                for(size_t at=0;at<pending.size();++at) {
                    const int index=pending[at],cx=left+index%roiWidth,cy=top+index/roiWidth;
                    bool touchesOldGlyph=false;
                    for(int dy=-1;dy<=1;++dy)for(int dx=-1;dx<=1;++dx)
                        touchesOldGlyph=touchesOldGlyph || old.Get(cx+dx,cy+dy,true);
                    if(!touchesOldGlyph) {
                        ++detachedPixels;
                        detachedTop=(std::min)(detachedTop,cy);
                        detachedBottom=(std::max)(detachedBottom,cy+1);
                    }
                    minX=(std::min)(minX,cx);maxX=(std::max)(maxX,cx);
                    minY=(std::min)(minY,cy);maxY=(std::max)(maxY,cy);
                    for(int dy=-1;dy<=1;++dy)for(int dx=-1;dx<=1;++dx) {
                        const int nx=cx+dx,ny=cy+dy;
                        if(nx<left || nx>=right || ny<top || ny>=bottom)continue;
                        const size_t next=size_t(ny-top)*roiWidth+nx-left;
                        if(visited[next] || glyphEnvelope[next] || old.Get(nx,ny))continue;
                        const auto rr=std::lower_bound(now.sourceRows.begin(),now.sourceRows.end(),old.sourceRows[ny]);
                        if(rr==now.sourceRows.end() || *rr!=old.sourceRows[ny] || !now.Get(nx,int(rr-now.sourceRows.begin())))continue;
                        visited[next]=1;pending.push_back(int(next));
                    }
                }
                // Ignore only the one-sample fringe attached to acquired
                // strokes. A tall newly filled interior remains contradictory
                // even when its attached fringe outnumbers detached pixels.
                if(detachedPixels>=4 &&
                    detachedBottom-detachedTop>=(std::max)(3,roiHeight/2))return reject("new-detached-component");
            }
            std::vector<Counts> columns(size_t(right-left));
            Counts all;
            for (int y=top;y<bottom;++y)
            {
                const int sourceY=old.sourceRows[y];
                const auto found=std::lower_bound(now.sourceRows.begin(),now.sourceRows.end(),sourceY);
                const int row=found!=now.sourceRows.end() && *found==sourceY ?
                    int(found-now.sourceRows.begin()) : -1;
                for (int x=left;x<right;++x)
                {
                    const bool owned=old.Get(x,y,true), before=old.Get(x,y);
                    // A shifted explicitly sampled boundary row is not evidence
                    // for the same source pixels. Do not interpolate a glyph.
                    if (row<0) { if (owned || before) return reject("source-row-unavailable"); continue; }
                    const bool after=now.Get(x,row);
                    auto& c=columns[size_t(x-left)];
                    c.owned+=owned; c.covered+=owned&&after;
                    if(glyphEnvelope[size_t(y-top)*roiWidth+x-left]) {
                        c.different+=before!=after; c.total+=before||after; c.added+=!before&&after;
                    }
                    if (owned && after)
                    {
                        bool barMatch=false;
                        for (int dy=-1;dy<=1;++dy)
                            for (int dx=-1;dx<=1;++dx)
                                if (now.Get(x+dx,row+dy))
                                {
                                    const int matchedRow=row+dy;
                                    if (matchedRow>=0 && matchedRow<now.height &&
                                        ((current.pictureTop>0 && now.sourceRows[size_t(matchedRow)]<current.pictureTop+current.nearBarDistance) ||
                                         (current.pictureBottom<current.height && now.sourceRows[size_t(matchedRow)]>=current.pictureBottom-current.nearBarDistance)))
                                        barMatch=true;
                                }
                        currentBarInk+=barMatch;
                    }
                }
            }
            for (const auto& c:columns) {
                all.owned+=c.owned; all.covered+=c.covered;
                all.different+=c.different; all.total+=c.total; all.added+=c.added;
            }
            if(diagnostic) {
                diagnostic->minimumCoverage=(std::min)(diagnostic->minimumCoverage,
                    all.owned?all.covered*100/all.owned:0u);
                diagnostic->maximumDifference=(std::max)(diagnostic->maximumDifference,
                    all.total?all.different*100/all.total:0u);
            }
            if(tinyFringeOnLine && (all.covered*100<all.owned*98 ||
                all.different*100>all.total*2))return reject("tiny-component-line-change");
            if (all.owned<6 || all.covered*100<all.owned*minimumLineCoveragePercent ||
                all.different*100>all.total*(backedTracking ? 45u : 8u) ||
                (backedTracking && all.added*100>all.total*3)) {
                return reject("line-coverage-or-difference");
            }
            const int window=(std::max)(4,bottom-top);
            for (int start=0;start<right-left;start+=(std::max)(1,window/2))
            {
                Counts local;
                for (int x=start;x<(std::min)(right-left,start+window);++x) {
                    const auto& c=columns[size_t(x)];
                    local.owned+=c.owned;local.covered+=c.covered;
                    local.different+=c.different;local.total+=c.total;local.added+=c.added;
                }
                if (local.owned>=6 && (local.covered*100<local.owned*(backedTracking ? 25u : 85u) ||
                    local.different*100>local.total*(backedTracking ? 75u : 15u) ||
                    (backedTracking && local.added*100>local.total*8))) {
                    return reject("local-glyph-change");
                }
            }
        }
        if(diagnostic)diagnostic->reason="glyphs-match";
        // A picture-side pattern alone cannot preserve subtitle eligibility.
        if(reference.text.nearBarEligibilityMeasured) {
            if(!reference.text.nearBarEligible)return reject("context-or-pixel-proof");
            return currentBarInk>0 || (current.nearBarDistance>0 && StableBlackBacking(reference,current));
        }
        if(currentBarInk>0)return true;
        const auto& panel=reference.text.sourcePanel;
        return current.nearBarDistance>0 && panel.Valid() &&
            ((current.pictureTop>0 && panel.top<=current.pictureTop+current.nearBarDistance) ||
             (current.pictureBottom<current.height && panel.bottom>=current.pictureBottom-current.nearBarDistance)) &&
            StableBlackBacking(reference,current);
    }

    // Revalidate black pixels around each learned line. Split into horizontal
    // quarters so a surviving black corner cannot hide an exposed bright panel.
    // This is independent of glyph grouping and never grows the accepted box.
    inline bool StableBlackBacking(const SubtitleBoxObservation& reference,
        const SubtitleBoxObservation& current)
    {
        if(!SameContext(reference,current) || !reference.ink || !current.ink ||
            reference.text.lineCount<1 || reference.text.lineCount>3)return false;
        const auto& old=ComparisonInk(reference,current);const auto& now=ComparisonInk(current,reference);
        const size_t words=(size_t(old.width)*old.height+63)/64;
        if(old.width<=0 || old.height<=0 || old.step<=0 || old.width!=now.width ||
            old.height!=now.height || old.step!=now.step || old.sourceRows!=now.sourceRows ||
            old.blackBacking.size()!=words || now.blackBacking.size()!=words)return false;
        for(int line=0;line<reference.text.lineCount;++line) {
            const auto& box=reference.text.lineBounds[line];
            if(!box.Valid())return false;
            const int left=(std::max)(0,box.left/old.step-1);
            const int right=(std::min)(old.width,(box.right+old.step-1)/old.step+1);
            const int top=(std::max)(0,box.top/old.step-1);
            const int bottom=(std::min)(old.height,(box.bottom+old.step-1)/old.step+1);
            unsigned expected[4]{},covered[4]{};
            for(int y=top;y<bottom;++y)for(int x=left;x<right;++x) {
                if(!old.Black(x,y) || old.Get(x,y))continue;
                const int bin=(std::min)(3,4*(x-left)/(std::max)(1,right-left));
                ++expected[bin];covered[bin]+=now.Black(x,y);
            }
            for(int bin=0;bin<4;++bin)
                if(expected[bin]<4 || covered[bin]*100<expected[bin]*90)return false;
        }
        return true;
    }

    // Retention can tolerate a small whole-line coverage fluctuation once
    // black backing is freshly proved. Component, local-window and added-ink
    // vetoes remain, with one tightly bounded tiny-fringe quantization allowance;
    // this does not authorize new glyph ownership.
    inline bool ConfidentSameInk(const SubtitleBoxObservation& reference,
        const SubtitleBoxObservation& current, InkMatchDiagnostics* diagnostic=nullptr)
    {
        const bool backed=StableBlackBacking(reference,current);
        const bool match=SameInkAtReference(reference,current,backed?90:95,false,diagnostic,backed);
        if(diagnostic)diagnostic->backingConfirmed=backed;
        return match;
    }

    // Consecutive independent analyses may be two input frames apart. They
    // still count as two observations; a skipped frame never adds a vote.
    inline bool NextIndependentAnalysis(unsigned stride,uint64_t previousSequence,
        const SubtitleBoxObservation& next) {
        return !next.interveningGlyphs && (stride==1 || stride==2) &&
            stride==next.analysisStride && next.identity.acceptedSequence>previousSequence &&
            next.identity.acceptedSequence-previousSequence==stride;
    }
    inline bool NextIndependentAnalysis(const SubtitleBoxObservation& previous,
        const SubtitleBoxObservation& next) {
        return !previous.interveningGlyphs &&
            NextIndependentAnalysis(previous.analysisStride,previous.identity.acceptedSequence,next);
    }

    struct PictureGlyphAcquisitionConfirmation
    {
        bool required=false,confirmed=false;
        const char* reason="not-required";
        InkMatchDiagnostics ink;
    };

    inline bool IsCompletePictureGlyphAcquisitionSource(const SubtitleBoxObservation& source)
    {
        return source.analyzed && !source.analysisRefresh && !source.pendingRefresh &&
            !source.discontinuity && source.text.detected && !source.text.held && !source.text.confirmationPending &&
            !source.text.workLimit && HasSubtitleGeometry(source) &&
            (!source.sharedNativeGeometry || HasCurrentSharedGlyphSupport(source)) && source.ink &&
            source.ink->rawEvidenceComplete && source.identity.acceptedSequence!=0;
    }

    // Dark picture-side backing without a finite card is spatially ambiguous.
    // Certify the CURRENT candidate against one consecutive independently analyzed
    // source. A previous unaccepted candidate is evidence only, never a cue or
    // presentation template. No renderer refresh, alias or skipped source votes.
    inline PictureGlyphAcquisitionConfirmation ConfirmPictureGlyphAcquisitionPair(
        const SubtitleBoxObservation& current,const SubtitleBoxObservation& adjacent,
        bool followingSource)
    {
        PictureGlyphAcquisitionConfirmation result;
        result.required=current.text.diagnosticPictureGlyphProofRequired;
        if(!result.required){result.confirmed=true;return result;}
        auto reject=[&](const char* reason) {
            result.reason=reason;return result;
        };
        if(!IsCompletePictureGlyphAcquisitionSource(current))
            return reject("picture-glyph-acquisition-current-incomplete");
        if(!IsCompletePictureGlyphAcquisitionSource(adjacent))
            return reject("picture-glyph-acquisition-neighbor-incomplete");
        if(!(followingSource ? NextIndependentAnalysis(current,adjacent) :
            NextIndependentAnalysis(adjacent,current)))
            return reject("picture-glyph-acquisition-not-adjacent");
        const auto& earlier=followingSource ? current.identity : adjacent.identity;
        const auto& later=followingSource ? adjacent.identity : current.identity;
        if(later.sourceFrameNumber<=earlier.sourceFrameNumber ||
            later.captureTimestamp<=earlier.captureTimestamp)
            return reject("picture-glyph-acquisition-source-not-fresh");
        if(!SameContext(current,adjacent) ||
            current.optimizationMode!=adjacent.optimizationMode ||
            current.policyGeneration!=adjacent.policyGeneration ||
            current.continuityGeneration!=adjacent.continuityGeneration)
            return reject("picture-glyph-acquisition-context-change");
        if(current.ink==adjacent.ink)
            return reject("picture-glyph-acquisition-native-ink-aliased");
        // Normalized grouping signatures cannot certify a static subtitle.
        // Verify every current glyph component at its fixed source coordinates,
        // including when the neighbor is an older, never-published candidate.
        // This rejects the recorded 14-owned/11-covered transient star patch.
        if(!ConfidentSameInk(current,adjacent,&result.ink))
            return reject("picture-glyph-acquisition-glyphs-changed");
        result.confirmed=true;
        result.reason=followingSource ? "picture-glyph-acquisition-confirmed-next" :
            "picture-glyph-acquisition-confirmed-previous";
        return result;
    }

    inline PictureGlyphAcquisitionConfirmation ConfirmPictureGlyphAcquisition(
        const SubtitleBoxPreview& preview)
    {
        PictureGlyphAcquisitionConfirmation result;
        result.required=preview.current.text.diagnosticPictureGlyphProofRequired;
        if(!result.required){result.confirmed=true;return result;}
        if(!preview.available || preview.policyGeneration!=preview.current.policyGeneration ||
            preview.continuityGeneration!=preview.current.continuityGeneration) {
            result.reason="picture-glyph-acquisition-current-incomplete";return result;
        }
        if(!preview.futureAvailable || !preview.followingCount) {
            result.reason="picture-glyph-acquisition-await-next-source";return result;
        }
        return ConfirmPictureGlyphAcquisitionPair(preview.current,preview.following[0],true);
    }

    inline PictureGlyphAcquisitionConfirmation ConfirmPreviousPictureGlyphAcquisition(
        const SubtitleBoxPreview& preview,const SubtitleBoxObservation& pending)
    {
        if(!preview.current.text.diagnosticPictureGlyphProofRequired) {
            PictureGlyphAcquisitionConfirmation result;result.confirmed=true;return result;
        }
        if(!preview.available || preview.policyGeneration!=preview.current.policyGeneration ||
            preview.continuityGeneration!=preview.current.continuityGeneration) {
            PictureGlyphAcquisitionConfirmation result;
            result.required=true;
            result.reason="picture-glyph-acquisition-current-incomplete";return result;
        }
        return ConfirmPictureGlyphAcquisitionPair(preview.current,pending,false);
    }

    struct CurrentOwnedContractionProof
    {
        bool valid=false;
        const char* reason="not-eligible";
        size_t ownedSamples=0,inspectedSamples=0;
        SubtitleBoxRect referenceBounds,currentBounds;
    };
    // Retain only a suffix contraction of acquired glyphs. Current extraction
    // stays current; neither raw scene ink nor the old removed suffix is owned.
    inline CurrentOwnedContractionProof ProveCurrentOwnedContraction(
        const SubtitleBoxObservation& reference,const SubtitleBoxObservation& current,
        size_t maxSamples=65536)
    {
        CurrentOwnedContractionProof result;
        result.referenceBounds=reference.text.bounds;result.currentBounds=current.text.bounds;
        const auto reject=[&](const char* why){result.reason=why;return result;};
        const auto complete=[](const SubtitleBoxObservation& o){
            return o.analyzed && !o.discontinuity && !o.pendingRefresh && !o.analysisRefresh &&
                !o.glyphLocalTop && !o.glyphLocalBottom && o.barAuthority &&
                !o.barTrackingAuthority && !o.currentAnchorUsesTrackedEdge &&
                o.barEvidence.available && !o.barEvidence.captionBackedTop &&
                !o.barEvidence.captionBackedBottom && !o.barEvidence.topRevalidatedAtReference &&
                !o.barEvidence.topRevalidatedNearby && !o.barEvidence.bottomRevalidatedAtReference &&
                !o.barEvidence.bottomRevalidatedNearby && o.independentBarAnalysis &&
                !o.text.diagnosticPictureGlyphProofRequired && o.text.bounds.Valid() &&
                o.text.bounds.left>=0 && o.text.bounds.top>=0 &&
                o.text.bounds.right<=o.width && o.text.bounds.bottom<=o.height &&
                !o.text.held && !o.text.confirmationPending && !o.text.workLimit && o.text.detected &&
                o.text.nearBarEligibilityMeasured && o.text.nearBarEligible &&
                o.pictureTop==o.barEvidence.top && o.pictureBottom==o.barEvidence.bottom &&
                o.pictureTop>0 && o.pictureBottom<o.height && o.pictureTop<o.pictureBottom &&
                o.ink && o.ink->rawEvidenceComplete && o.ink->paletteValid;
        };
        if(!complete(reference) || !complete(current) || reference.ink==current.ink)
            return reject("contraction-current-proof-incomplete");
        if(!SameContext(reference,current) || reference.optimizationMode!=current.optimizationMode ||
            reference.policyGeneration!=current.policyGeneration ||
            reference.continuityGeneration!=current.continuityGeneration ||
            ((reference.pictureTop!=current.pictureTop || reference.pictureBottom!=current.pictureBottom) &&
                !StableNativeSubtitleGeometry(reference,current)) ||
            !reference.identity.acceptedSequence ||
            current.identity.acceptedSequence<=reference.identity.acceptedSequence ||
            current.identity.sourceFrameNumber<=reference.identity.sourceFrameNumber ||
            current.identity.captureTimestamp<=reference.identity.captureTimestamp)
            return reject("contraction-context-or-source-change");
        // Current glyph ownership cannot authorize larger cleanup or card
        // capture. Empty original footprints remain empty for this handoff.
        const auto contained=[&](const SubtitleBoxRect& before,const SubtitleBoxRect& after){
            return !after.Valid() || (before.Valid() && after.left>=0 && after.top>=0 &&
                after.right<=current.width && after.bottom<=current.height &&
                after.left>=before.left && after.top>=before.top &&
                after.right<=before.right && after.bottom<=before.bottom);
        };
        if(reference.text.capturePanelMeasured!=current.text.capturePanelMeasured ||
            !contained(reference.text.sourcePanel,current.text.sourcePanel) ||
            !contained(reference.text.provenSourcePanel,current.text.provenSourcePanel) ||
            !contained(reference.text.capturePanel,current.text.capturePanel))
            return reject("contraction-source-footprint-grew");
        for(int line=0;line<3;++line)
            if(!contained(reference.text.linePanels[line],current.text.linePanels[line]) ||
                !contained(reference.text.lineCapturePanels[line],current.text.lineCapturePanels[line]))
                return reject("contraction-line-footprint-grew");
        const auto& old=ComparisonInk(reference,current);const auto& now=ComparisonInk(current,reference);
        const size_t words=(size_t(old.width)*old.height+63)/64;
        if(old.width<1 || old.height<1 || old.width>960 || old.height>540 || old.step<1 || old.step>8 ||
            old.width!=now.width || old.height!=now.height || old.step!=now.step ||
            old.width!=(reference.width+old.step-1)/old.step ||
            old.height!=(reference.height+old.step-1)/old.step ||
            old.sourceRows.size()!=size_t(old.height) || old.sourceRows!=now.sourceRows ||
            old.rawInk.size()!=words || now.rawInk.size()!=words ||
            old.ownedInk.size()!=words || now.ownedInk.size()!=words ||
            old.sourceRows.empty() || old.sourceRows.front()<0 || old.sourceRows.back()>=reference.height || !std::is_sorted(old.sourceRows.begin(),old.sourceRows.end()) ||
            std::adjacent_find(old.sourceRows.begin(),old.sourceRows.end())!=old.sourceRows.end())
            return reject("contraction-grid-unavailable");
        if(reference.text.lineCount<1 || reference.text.lineCount>3 ||
            current.text.lineCount!=reference.text.lineCount)
            return reject("contraction-row-count-changed");
        size_t area=0;bool contracted=false;
        for(int line=0;line<reference.text.lineCount;++line){
            const auto& a=reference.text.lineBounds[line];const auto& b=current.text.lineBounds[line];
            if(!a.Valid() || !b.Valid() || a.left<0 || a.top<0 || a.right>reference.width ||
                a.bottom>reference.height || b.left!=a.left || b.top!=a.top || b.bottom!=a.bottom || b.right>a.right)
                return reject("contraction-slot-changed");
            contracted|=b.right<a.right;
            // Match the compositor's CURRENT per-line antialias capture fringe.
            const int firstX=(std::max)(0,a.left-(old.step-1)-2)/old.step;
            const int lastX=((std::min)(reference.width,a.right+2)+old.step-1)/old.step;
            const int firstY=int(std::lower_bound(old.sourceRows.begin(),old.sourceRows.end(),
                (std::max)(0,a.top-(old.step-1)))-old.sourceRows.begin());
            const int lastY=int(std::lower_bound(old.sourceRows.begin(),old.sourceRows.end(),a.bottom)-old.sourceRows.begin());
            area+=size_t(lastX-firstX)*size_t(lastY-firstY);
        }
        if(!contracted)return reject("contraction-not-a-suffix");
        // All ROI probes count, including empty cells and flood neighbours.
        // Reject obviously oversized work before allocating a component grid.
        if(!maxSamples || area>maxSamples/2)return reject("contraction-work-budget");
        const auto spend=[&](){if(result.inspectedSamples>=maxSamples)return false;++result.inspectedSamples;return true;};
        for(int line=0;line<reference.text.lineCount;++line){
            const auto& a=reference.text.lineBounds[line];const auto& b=current.text.lineBounds[line];
            const int left=(std::max)(0,a.left-(old.step-1)-2)/old.step;
            const int right=((std::min)(reference.width,a.right+2)+old.step-1)/old.step;
            const int top=int(std::lower_bound(old.sourceRows.begin(),old.sourceRows.end(),
                (std::max)(0,a.top-(old.step-1)))-old.sourceRows.begin());
            const int bottom=int(std::lower_bound(old.sourceRows.begin(),old.sourceRows.end(),a.bottom)-old.sourceRows.begin());
            const int retainedRight=((std::min)(current.width,b.right+2)+old.step-1)/old.step;
            const int w=right-left,h=bottom-top;
            std::vector<uint8_t> visited(size_t(w)*h,0);std::vector<int> component;
            unsigned currentOwned=0;
            for(int y=top;y<bottom;++y)for(int x=left;x<retainedRight;++x){
                if(!spend())return reject("contraction-work-budget");
                const bool before=old.Get(x,y,true),after=now.Get(x,y,true);
                if(before!=after)return reject(after?"contraction-new-owned-ink":"contraction-retained-glyph-missing");
                if(old.Get(x,y)!=now.Get(x,y))return reject("contraction-retained-raw-ink-changed");
                if(after){if(!now.Get(x,y))return reject("contraction-owned-pixel-absent");++currentOwned;++result.ownedSamples;}
            }
            if(!currentOwned)return reject("contraction-current-owned-empty");
            // The current cleanup can still span the acquired card. Its
            // removed glyph suffix must therefore be genuinely ink-free.
            for(int y=top;y<bottom;++y)for(int x=retainedRight;x<right;++x){
                if(!spend())return reject("contraction-work-budget");
                if(now.Get(x,y))return reject("contraction-removed-suffix-has-current-ink");
            }
            for(int y=top;y<bottom;++y)for(int x=left;x<right;++x){
                if(!spend())return reject("contraction-work-budget");
                const size_t start=size_t(y-top)*w+x-left;
                if(visited[start] || !old.Get(x,y,true))continue;
                visited[start]=1;component.clear();component.push_back(int(start));
                int minX=x,maxX=x,minY=y,maxY=y;
                for(size_t at=0;at<component.size();++at){
                    const int cx=left+component[at]%w,cy=top+component[at]/w;
                    minX=(std::min)(minX,cx);maxX=(std::max)(maxX,cx);
                    minY=(std::min)(minY,cy);maxY=(std::max)(maxY,cy);
                    for(int dy=-1;dy<=1;++dy)for(int dx=-1;dx<=1;++dx){
                        if(!spend())return reject("contraction-work-budget");
                        const int nx=cx+dx,ny=cy+dy;
                        if(nx<left || nx>=right || ny<top || ny>=bottom || !old.Get(nx,ny,true))continue;
                        const size_t next=size_t(ny-top)*w+nx-left;
                        if(!visited[next]){visited[next]=1;component.push_back(int(next));}
                    }
                }
                if(minX<retainedRight && maxX>=retainedRight)
                    return reject("contraction-bisects-acquired-component");
                if(minX>=retainedRight)continue;
                // Rectangular capture also sees holes and unowned raw pixels.
                // Exact old/current agreement inside each retained component's
                // envelope prevents a novel raw stroke from borrowing ownership.
                for(int yy=minY;yy<=maxY;++yy)for(int xx=minX;xx<=maxX;++xx){
                    if(!spend())return reject("contraction-work-budget");
                    if(old.Get(xx,yy)!=now.Get(xx,yy))return reject("contraction-glyph-interior-changed");
                }
            }
        }
        result.valid=true;result.reason="current-owned-suffix-contraction";return result;
    }
    inline bool BackedPartialInkAtReference(const SubtitleBoxObservation& reference,
        const SubtitleBoxObservation& current)
    {
        if(!StableBlackBacking(reference,current))return false;
        const bool samePanel=SameLine(reference.text.sourcePanel,current.text.sourcePanel,
            (std::max)(2,reference.ink->step));
        // A freshly measured identical card supplies additional evidence, but
        // blackness alone never proves text is still present on every line.
        return SameInkAtReference(reference,current,samePanel ? 60 : 70,true);
    }

    inline bool SameCrowdedBacking(const SubtitleBoxObservation& a,int aLine,
        const SubtitleBoxObservation& b,int bLine,int tolerance)
    {
        if(aLine<0 || aLine>=a.text.lineCount || bLine<0 || bLine>=b.text.lineCount)return false;
        if(a.text.capturePanelMeasured || b.text.capturePanelMeasured) {
            if(!a.text.capturePanelMeasured || !b.text.capturePanelMeasured)return false;
            const auto& ap=a.text.lineCapturePanels[aLine].Valid()?
                a.text.lineCapturePanels[aLine]:a.text.capturePanel;
            const auto& bp=b.text.lineCapturePanels[bLine].Valid()?
                b.text.lineCapturePanels[bLine]:b.text.capturePanel;
            // Live opaque ownership replaces the old broad contrast-edge hint.
            // An empty measured card must never fall back to cleanup/edge data.
            return ap.Valid() && bp.Valid() && SameLine(ap,bp,tolerance);
        }
        // Deprecated compatibility for callers without measured opaque cards.
        return SamePanelTopEdge(a.text.panelTopEdges[aLine],b.text.panelTopEdges[bLine],tolerance);
    }

    // A finite card proved from each frame can confirm a distant third row
    // even when the low-latency queue cannot supply four frames. Cleanup bounds
    // alone are insufficient: require measured capture ownership and unchanged
    // glyph pixels in both directions throughout the available anchor horizon.
    inline bool ShortWindowCardLine(const SubtitleBoxObservation* frames,
        size_t count, int line, int tolerance)
    {
        if(count<2 || count>=4)return false;
        auto covered=[](const SubtitleBoxObservation& frame,int row) {
            if(!frame.analyzed || frame.analysisRefresh || frame.pendingRefresh ||
                frame.text.workLimit || !frame.text.capturePanelMeasured || !frame.ink ||
                row<0 || row>=frame.text.lineCount)return false;
            const auto& glyph=frame.text.lineBounds[row];
            const auto& proof=frame.text.provenSourcePanel;
            const auto& interior=frame.text.lineCapturePanels[row];
            // This exception is for a row within the picture, where finite
            // backing supplies evidence unavailable on an unbounded black bar.
            if(!glyph.Valid() || glyph.top<frame.pictureTop || glyph.bottom>frame.pictureBottom ||
                !proof.Valid() || !interior.Valid())return false;
            return proof.left<=glyph.left && proof.right>=glyph.right &&
                proof.top<=glyph.top && proof.bottom>=glyph.bottom &&
                interior.left<=glyph.left && interior.right>=glyph.right &&
                interior.top<=glyph.top && interior.bottom>=glyph.bottom;
        };
        if(!covered(frames[0],line))return false;
        for(size_t frame=1;frame<count;++frame) {
            bool matched=false;
            if(!SameContext(frames[0],frames[frame]))return false;
            for(int other=0;other<frames[frame].text.lineCount;++other)
                if(covered(frames[frame],other) &&
                    SameLine(frames[0].text.provenSourcePanel,frames[frame].text.provenSourcePanel,tolerance) &&
                    SameCrowdedBacking(frames[0],line,frames[frame],other,tolerance) &&
                    SameCrowdedLine(frames[0].text.lineBounds[line],frames[frame].text.lineBounds[other],tolerance) &&
                    SimilarSignature(frames[0].text.lineSignatures[line],frames[frame].text.lineSignatures[other]) &&
                    OwnedLinePixelCoverage(frames[0],line,frames[frame])>=0.975 &&
                    OwnedLinePixelCoverage(frames[frame],other,frames[0])>=0.975) {
                    matched=true;break;
                }
            if(!matched)return false;
        }
        return true;
    }

    // A component/grouping budget failure is unknown, not a blank subtitle.
    // Only complete independent CURRENT samples may rescue an established cue;
    // the failed grouping itself supplies no acquisition or extension authority.
    inline bool WorkLimitHasCurrentCuePixels(const SubtitleBoxObservation& reference,
        const SubtitleBoxObservation& current)
    {
        if(!current.analyzed || !current.text.workLimit || current.analysisRefresh ||
            current.pendingRefresh || !current.ink || !current.ink->rawEvidenceComplete ||
            current.ink==reference.ink)return false;
        auto sampled=current;sampled.text.workLimit=false;
        return StableBlackBacking(reference,sampled) && SameInkAtReference(reference,sampled);
    }



    // A one-row change in height rescales every cell of a normalized line signature.
    // Compare the two independently sampled cues at identical source coordinates.
    // This only confirms the current grouping. The future's pixels and card never
    // supply extraction or cleanup, and an existing cue cannot be renewed by this test.
    inline bool ConfirmTwoLineCardHeightJitter(const SubtitleBoxObservation& a,
        const SubtitleBoxObservation& b,SubtitleCuePairTrace* trace)
    {
        const auto reject=[&](const char* reason) {
            if(trace)trace->fixedRowReason=reason;
            return false;
        };
        if(a.text.lineCount!=2 || b.text.lineCount!=2 || !NextIndependentAnalysis(a,b) ||
            !IsCompletePictureGlyphAcquisitionSource(a) || !IsCompletePictureGlyphAcquisitionSource(b) ||
            !SameContext(a,b) || a.policyGeneration!=b.policyGeneration ||
            a.continuityGeneration!=b.continuityGeneration || a.optimizationMode!=b.optimizationMode ||
            a.barTrackingAuthority || b.barTrackingAuthority || a.text.diagnosticPictureGlyphProofRequired ||
            b.text.diagnosticPictureGlyphProofRequired || !a.text.topSearchComplete || !a.text.bottomSearchComplete ||
            !b.text.topSearchComplete || !b.text.bottomSearchComplete ||
            a.pictureTop!=b.pictureTop || a.pictureBottom!=b.pictureBottom || !a.sharedPicture.Matches(b.sharedPicture) ||
            a.identity.sourceFrameNumber>=b.identity.sourceFrameNumber ||
            b.identity.sourceFrameNumber-a.identity.sourceFrameNumber!=a.analysisStride ||
            a.identity.captureTimestamp>=b.identity.captureTimestamp || a.ink==b.ink)
            return reject("incomplete-or-nonconsecutive");

        const int anchor=BarAnchorLine(a);
        if(anchor<0 || anchor!=BarAnchorLine(b))return reject("bar-anchor");
        const int row=1-anchor;
        const auto& lower=a.text.lineBounds[anchor];
        const auto& ar=a.text.lineBounds[row];const auto& br=b.text.lineBounds[row];
        const auto& box=a.text.bounds;
        const auto& old=*a.ink;const auto& now=*b.ink;
        const int step=old.step;
        if(step<=0 || step!=now.step || ar.left!=br.left || ar.right!=br.right || ar.top!=br.top ||
            std::abs(ar.bottom-br.bottom)!=step || !ar.Valid() || !br.Valid() ||
            (std::max)(ar.bottom,br.bottom)>a.pictureBottom || ar.top<a.pictureTop ||
            lower.bottom<=a.pictureBottom || lower.top<(std::max)(ar.bottom,br.bottom) ||
            !SameLine(lower,b.text.lineBounds[anchor],0) || !SameLine(box,b.text.bounds,0) ||
            !SimilarSignature(a.text.lineSignatures[anchor],b.text.lineSignatures[anchor]))
            return reject("row-geometry-or-anchor");
        const auto contains=[](const SubtitleBoxRect& outer,const SubtitleBoxRect& inner) {
            return outer.Valid() && inner.Valid() && outer.left<=inner.left && outer.top<=inner.top &&
                outer.right>=inner.right && outer.bottom>=inner.bottom;
        };
        const SubtitleBoxRect upper{ar.left,ar.top,ar.right,(std::max)(ar.bottom,br.bottom)};
        if(!contains(box,upper) || !contains(box,lower) || !a.text.capturePanelMeasured || !b.text.capturePanelMeasured ||
            !contains(a.text.provenSourcePanel,upper) || !contains(b.text.provenSourcePanel,upper) ||
            !contains(a.text.lineCapturePanels[row],ar) || !contains(b.text.lineCapturePanels[row],br))
            return reject("finite-card");
        if(!old.paletteValid || !now.paletteValid || old.inkFloor!=now.inkFloor ||
            old.inkU!=now.inkU || old.inkV!=now.inkV || old.blackLimit!=now.blackLimit)
            return reject("palette");
        if(old.width<=0 || old.height<=0 || old.width>960 || old.height>540 ||
            old.width!=(a.width+step-1)/step || old.height!=(a.height+step-1)/step ||
            old.width!=now.width || old.height!=now.height || old.sourceRows.size()!=size_t(old.height) ||
            old.sourceRows!=now.sourceRows || box.left<0 || box.top<0 || box.right>a.width || box.bottom>a.height)
            return reject("sampling-grid");
        const size_t words=(size_t(old.width)*old.height+63)/64;
        if(old.rawInk.size()!=words || now.rawInk.size()!=words || old.ownedInk.size()!=words ||
            now.ownedInk.size()!=words || old.blackBacking.size()!=words || now.blackBacking.size()!=words)
            return reject("missing-planes");

        const int smallBottom=(std::min)(ar.bottom,br.bottom);
        const auto& taller=ar.bottom>br.bottom ? old : now;
        const auto& shorter=ar.bottom>br.bottom ? now : old;
        const int left=(box.left+step-1)/step, right=(box.right+step-1)/step;
        const auto first=std::lower_bound(old.sourceRows.begin(),old.sourceRows.end(),box.top);
        int fringeRow=-1,firstX=-1,lastX=-1;
        unsigned changed=0,wordsCompared=0;
        bool upperInk=false,lowerInk=false;
        for(auto it=first;it!=old.sourceRows.end() && *it<box.bottom;++it) {
            const int y=static_cast<int>(it-old.sourceRows.begin());
            const int sourceY=*it;
            const size_t rowBit=size_t(y)*old.width, end=rowBit+right;
            for(size_t bit=rowBit+left;bit<end;) {
                if(++wordsCompared>512)return reject("comparison-budget");
                const size_t word=bit/64;
                const size_t stop=(std::min)(end,(word+1)*64);
                const uint64_t mask=(~uint64_t{0}<<(bit%64)) &
                    (stop%64 ? (uint64_t{1}<<(stop%64))-1 : ~uint64_t{0});
                const uint64_t stable=old.ownedInk[word]&now.ownedInk[word]&mask;
                if(stable && sourceY>=upper.top && sourceY<upper.bottom)upperInk=true;
                if(stable && sourceY>=lower.top && sourceY<lower.bottom)lowerInk=true;
                const uint64_t different=(old.ownedInk[word]^now.ownedInk[word])&mask;
                if(((old.rawInk[word]^now.rawInk[word])&mask)!=different ||
                    (different & ~(taller.rawInk[word]&taller.ownedInk[word])) ||
                    (different & (shorter.rawInk[word]|shorter.ownedInk[word])))
                    return reject("raw-or-ownership-change");
                if(different) {
                    if(y==0 || y+1>=old.height || sourceY<smallBottom-step || sourceY>=upper.bottom ||
                        (fringeRow>=0 && fringeRow!=y) || sourceY-old.sourceRows[y-1]!=step ||
                        old.sourceRows[y+1]-sourceY!=step)
                        return reject("interior-or-extra-row");
                    for(size_t sample=bit;sample<stop;++sample) {
                        if(!(different & (uint64_t{1}<<(sample%64))))continue;
                        const int x=static_cast<int>(sample-rowBit);
                        if(++changed>2 || x*step<upper.left || x*step>=upper.right ||
                            (lastX>=0 && x!=lastX+1) ||
                            !old.Get(x,y-1,true) || !now.Get(x,y-1,true) ||
                            !old.Black(x,y+1) || !now.Black(x,y+1))
                            return reject("detached-or-extended-stroke");
                        if(firstX<0)firstX=x;
                        lastX=x;fringeRow=y;
                    }
                }
                bit=stop;
            }
        }
        if(!upperInk || !lowerInk)return reject("missing-row-ink");
        if(changed) {
            // A terminal quantization cell may extend an existing broad stroke.
            // A new isolated mark or narrow tail is an unresolved glyph change.
            int stableWidth=lastX-firstX+1;
            for(int x=firstX-1;x>=left && stableWidth<4 && old.Get(x,fringeRow-1,true) &&
                now.Get(x,fringeRow-1,true);--x)++stableWidth;
            for(int x=lastX+1;x<right && stableWidth<4 && old.Get(x,fringeRow-1,true) &&
                now.Get(x,fringeRow-1,true);++x)++stableWidth;
            if(stableWidth<4)return reject("narrow-stroke");
        }
        if(trace)trace->fixedRowReason=changed?"attached-bottom-fringe":"identical-fixed-ink";
        return true;
    }

    inline void ResolveFresh(SubtitleBoxPreview& result, const SubtitleBoxObservation* frames, size_t count,
        uint64_t policy, uint64_t continuity, const char* traceSite = nullptr)
    {
        if (!frames || !count) return;
        auto* trace = traceSite && frames[0].text.lineCount == 2 ? &result.confirmationTrace : nullptr;
        if (trace) {
            trace->site = traceSite;
            trace->previewStartUs = std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
            trace->ownedCount = count;
        }
        result.current=frames[0];result.policyGeneration=policy;result.continuityGeneration=continuity;
        if (!frames[0].analyzed) return;
        result.available = true; result.current = frames[0]; result.text = frames[0].text;
        result.policyGeneration = policy; result.continuityGeneration = continuity;
        // Queued but unfinished analysis is unknown. It cannot veto a clear
        // current onset, nor lend independent proof through a later ready frame.
        size_t readyCount=1;
        for(;readyCount<(std::min)(count,MaxFrames);++readyCount) {
            const auto& previous=frames[readyCount-1];const auto& next=frames[readyCount];
            const auto& a=previous.identity;const auto& b=next.identity;
            const char* stop = nullptr;
            if (!next.analyzed) stop = "not-analyzed";
            else if (next.pendingRefresh || next.analysisRefresh) stop = "refresh";
            else if (next.text.workLimit) stop = "work-limit";
            else if (next.discontinuity) stop = "discontinuity";
            else if (!NextIndependentAnalysis(previous,next)) stop = "not-independent";
            else if (a.transportGeneration!=b.transportGeneration || a.sourceFormatGeneration!=b.sourceFormatGeneration ||
                a.analysisDomainKey!=b.analysisDomainKey ||
                a.viewportGeneration!=b.viewportGeneration || a.rendererGeneration!=b.rendererGeneration ||
                previous.width!=next.width || previous.height!=next.height ||
                previous.nearBarDistance!=next.nearBarDistance || previous.scriptHint!=next.scriptHint ||
                previous.policyGeneration!=next.policyGeneration ||
                previous.continuityGeneration!=next.continuityGeneration) stop = "source-context";
            if (stop) {
                if (trace) { trace->stopReason = stop; trace->stopSource = b.acceptedSequence; }
                break;
            }
        }
        count=readyCount;
        result.futureAvailable = count > 1;
        result.followingCount=static_cast<unsigned>((std::min)(count-1,result.following.size()));
        for (unsigned i=0;i<result.followingCount;++i) result.following[i]=frames[i+1];
        if (!HasSubtitleGeometry(frames[0]) || !frames[0].text.detected || frames[0].text.workLimit) { result.text = {}; return; }
        result.matchingFrames = 1;
        for (size_t i = 1; i < (std::min)(count,MaxFrames); ++i)
        {
            const auto& next = frames[i];
            // The final comparison describes the first rejected candidate or
            // the final accepted one when the whole ready window agrees.
            auto* pair = trace ? &trace->pair : nullptr;
            if (trace) {
                trace->independentPrevious = frames[i-1].identity.acceptedSequence;
                trace->analysisStride = frames[i-1].analysisStride;
            }
            bool cueMatches=SameCue(frames[0],next,pair) && SameCue(frames[i-1],next,pair);
            if(!cueMatches && i==1 && frames[0].text.lineCount==2 && next.text.lineCount==2 &&
                ConfirmTwoLineCardHeightJitter(frames[0],next,pair)) {
                result.matchingFrames=2;
                result.currentLinesConfirmed=true;
                if(trace) {
                    pair->reason="fixed-two-line-card";
                    pair->matched=2;
                    trace->support=trace->required=2;
                }
                return;
            }
            // Crowded grouping (three or more
            // candidate rows) requires two independently matching rows and the bar anchor.
            if(!cueMatches && frames[0].text.lineCount>=3 && next.text.lineCount>=2 &&
                next.analyzed && !next.discontinuity &&
                NextIndependentAnalysis(frames[i-1],next) &&
                SameContext(frames[0],next) && next.text.detected && HasSubtitleGeometry(next)) {
                const int currentAnchor=BarAnchorLine(frames[0]);
                const int nextAnchor=BarAnchorLine(next);
                int confirmedRows=0;
                const int tol=(std::max)(4,frames[0].height/180);
                bool anchorMatch=currentAnchor>=0 && nextAnchor>=0 &&
                    SameLine(frames[0].text.lineBounds[currentAnchor],next.text.lineBounds[nextAnchor],tol) &&
                    SimilarSignature(frames[0].text.lineSignatures[currentAnchor],next.text.lineSignatures[nextAnchor]) &&
                    SameLinePixels(frames[0],currentAnchor,next,nextAnchor);
                if(anchorMatch) {
                    for(int a=0;a<frames[0].text.lineCount;++a) for(int b=0;b<next.text.lineCount;++b)
                        if(a!=currentAnchor && b!=nextAnchor &&
                            SameCrowdedLine(frames[0].text.lineBounds[a],next.text.lineBounds[b],tol) &&
                            SimilarSignature(frames[0].text.lineSignatures[a],next.text.lineSignatures[b]) &&
                            SameLinePixels(frames[0],a,next,b)) { ++confirmedRows; break; }
                    cueMatches=confirmedRows>=1;
                }
            }
            if (!next.analyzed || next.discontinuity ||
                !NextIndependentAnalysis(frames[i-1],next) ||
                !cueMatches) break;
            ++result.matchingFrames;
        }
        const int tolerance = (std::max)(4,frames[0].height/180);
        size_t crowdedFarthest=0;int crowdedAnchorLine=-1;
        if(frames[0].text.lineCount>=3) {
            crowdedAnchorLine=BarAnchorLine(frames[0]);
            if(crowdedAnchorLine>=0) for(size_t i=1;i<(std::min)(count,MaxFrames);++i) {
                const auto& prev=frames[i-1];const auto& next=frames[i];
                if(!next.analyzed || next.discontinuity || !next.text.detected || !HasSubtitleGeometry(next) ||
                    !SameContext(frames[0],next) ||
                    !NextIndependentAnalysis(prev,next)) break;
                bool anchorVisible=false;
                for(int line=0;line<next.text.lineCount;++line)
                    if((next.text.lineBounds[line].top<next.pictureTop ||
                        next.text.lineBounds[line].bottom>next.pictureBottom || line==BarAnchorLine(next)) &&
                        SameLine(frames[0].text.lineBounds[crowdedAnchorLine],next.text.lineBounds[line],tolerance) &&
                        SimilarSignature(frames[0].text.lineSignatures[crowdedAnchorLine],next.text.lineSignatures[line]) &&
                        SameLinePixels(frames[0],crowdedAnchorLine,next,line)) {anchorVisible=true;break;}
                if(!anchorVisible) break;
                crowdedFarthest=i;
            }
        }
        result.currentLinesConfirmed = true;
        std::array<int,3> acceptedLines{}; int acceptedCount=0;
        int nearestLine=-1;unsigned nearestGap=(std::numeric_limits<unsigned>::max)();
        if(frames[0].text.lineCount>=3 && crowdedAnchorLine>=0) {
            const auto& anchor=frames[0].text.lineBounds[crowdedAnchorLine];
            for(int line=0;line<frames[0].text.lineCount;++line) if(line!=crowdedAnchorLine) {
                const auto& candidate=frames[0].text.lineBounds[line];
                const unsigned gap=candidate.bottom<=anchor.top?unsigned(anchor.top-candidate.bottom):
                    (anchor.bottom<=candidate.top?unsigned(candidate.top-anchor.bottom):0u);
                if(gap<nearestGap) {nearestGap=gap;nearestLine=line;}
            }
        }
        for (int line = 0; line < frames[0].text.lineCount; ++line)
        {
            unsigned support = 0;
            const size_t supportEnd=(frames[0].text.lineCount>=3)?crowdedFarthest+1:result.matchingFrames;
            for (size_t frame = 0; frame < supportEnd; ++frame)
                for (int other = 0; other < frames[frame].text.lineCount; ++other)
                    if ((frames[0].text.lineCount>=3?
                        SameCrowdedLine(frames[0].text.lineBounds[line],frames[frame].text.lineBounds[other],tolerance):
                        SameLine(frames[0].text.lineBounds[line],frames[frame].text.lineBounds[other],tolerance)) &&
                        SimilarSignature(frames[0].text.lineSignatures[line],frames[frame].text.lineSignatures[other]) &&
                        (frames[0].text.lineCount<3 || SameLinePixels(frames[0],line,frames[frame],other)))
                    { ++support; break; }
            const unsigned required=(frames[0].text.lineCount>=3 && supportEnd>=4)?3u:2u;
            const double farthestCoverage=frames[0].text.lineCount<3?1.0:
                OwnedLinePixelCoverage(frames[0],line,frames[crowdedFarthest]);
            const bool fullHorizon=supportEnd>=4;
            // A consistent verified opaque card may resolve a borderline
            // picture-side row, but only with matching current/future glyph
            // signatures and at least 90% of its fixed glyph pixels present.
            // It cannot relax the mandatory bar/card anchor or four-frame window.
            unsigned panelMatches=0;bool farthestPanelMatch=false;
            if(fullHorizon && line!=crowdedAnchorLine)
                for(size_t frame=0;frame<supportEnd;++frame)
                    for(int other=0;other<frames[frame].text.lineCount;++other)
                        if(SameCrowdedLine(frames[0].text.lineBounds[line],
                                frames[frame].text.lineBounds[other],tolerance) &&
                            SimilarSignature(frames[0].text.lineSignatures[line],
                                frames[frame].text.lineSignatures[other]) &&
                            SameCrowdedBacking(frames[0],line,frames[frame],other,tolerance) &&
                            SameLinePixels(frames[0],line,frames[frame],other)) {
                            ++panelMatches;
                            if(frame==crowdedFarthest) farthestPanelMatch=true;
                            break;
                        }
            const bool stablePanel=panelMatches>=3 && farthestPanelMatch;
            const double minimumCoverage=(line==crowdedAnchorLine || stablePanel)?0.90:0.975;
            const int anchorHeight=crowdedAnchorLine>=0?
                frames[0].text.lineBounds[crowdedAnchorLine].bottom-
                    frames[0].text.lineBounds[crowdedAnchorLine].top:0;
            const int candidateHeight=frames[0].text.lineBounds[line].bottom-
                frames[0].text.lineBounds[line].top;
            const bool nearestInShortWindow=line==nearestLine &&
                nearestGap<=unsigned((std::max)(anchorHeight,candidateHeight)*3/2) &&
                farthestCoverage>=0.90;
            const bool farthestPixels=frames[0].text.lineCount<3 ||
                (line==crowdedAnchorLine?farthestCoverage>=minimumCoverage:
                    (fullHorizon?farthestCoverage>=minimumCoverage:
                        (nearestInShortWindow || ShortWindowCardLine(frames,supportEnd,line,tolerance))));
            if(support>=required && farthestPixels) acceptedLines[acceptedCount++]=line;
            else {
                result.currentLinesConfirmed=false;
                if (trace && trace->unsupportedLine < 0) {
                    trace->unsupportedLine = line;
                    trace->support = support;
                    trace->required = required;
                }
            }
        }
        if(frames[0].text.lineCount>=3 && acceptedCount==0) {
            result.text={};
        } else if(frames[0].text.lineCount>=3 && acceptedCount<frames[0].text.lineCount) {
            result.text.bounds=frames[0].text.lineBounds[acceptedLines[0]];
            result.text.lineCount=0;
            result.text.sourcePanel={};
            result.text.linePanels={};
            result.text.capturePanel={};
            result.text.lineCapturePanels={};
            for(int k=0;k<acceptedCount;++k) {
                const int line=acceptedLines[k];
                result.text.lineBounds[k]=frames[0].text.lineBounds[line];
                result.text.lineSignatures[k]=frames[0].text.lineSignatures[line];
                result.text.panelTopEdges[k]=frames[0].text.panelTopEdges[line];
                const auto panel=frames[0].text.linePanels[line];
                result.text.linePanels[k]=panel;
                const auto interior=frames[0].text.lineCapturePanels[line];
                result.text.lineCapturePanels[k]=interior;
                if(interior.Valid()) {
                    auto& coverage=result.text.capturePanel;
                    coverage=coverage.Valid()?SubtitleBoxRect{(std::min)(coverage.left,interior.left),
                        (std::min)(coverage.top,interior.top),(std::max)(coverage.right,interior.right),
                        (std::max)(coverage.bottom,interior.bottom)}:interior;
                }
                if(panel.Valid()) {
                    auto& coverage=result.text.sourcePanel;
                    coverage=coverage.Valid()?SubtitleBoxRect{(std::min)(coverage.left,panel.left),
                        (std::min)(coverage.top,panel.top),(std::max)(coverage.right,panel.right),
                        (std::max)(coverage.bottom,panel.bottom)}:panel;
                }
                const auto& r=frames[0].text.lineBounds[line]; auto& box=result.text.bounds;
                box={(std::min)(box.left,r.left),(std::min)(box.top,r.top),
                    (std::max)(box.right,r.right),(std::max)(box.bottom,r.bottom)};
                ++result.text.lineCount;
            }
            result.text.anchor=frames[0].text.anchor;
        }
        if(frames[0].text.lineCount>=3) result.currentLinesConfirmed=acceptedCount>0;
        // In the crowded-grouping path the current frame is authoritative
        // after per-row pruning. The legacy whole-box future union would
        // reintroduce the very transient row this gate removed.
        if(frames[0].text.lineCount>=3) return;
        for (size_t i = 1; i < result.matchingFrames; ++i)
        {
            const auto& next = frames[i];
            bool companionsConfirmed = true;
            // A transient picture-side stroke group must not enlarge the box
            // just because the actual bar subtitle persists beneath it.
            for (int line = 0; line < next.text.lineCount; ++line)
            {
                bool presentNow = false;
                for (int current = 0; current < frames[0].text.lineCount; ++current)
                    presentNow = presentNow || (SameLine(next.text.lineBounds[line],
                        frames[0].text.lineBounds[current],tolerance) &&
                        SimilarSignature(next.text.lineSignatures[line],frames[0].text.lineSignatures[current]));
                if (presentNow) continue;
                // Future ink cannot authorize expansion onto unbacked current
                // picture pixels. Only current measured opaque-card coverage
                // can admit a picture-side companion missed by grouping.
                const auto& candidate=next.text.lineBounds[line];
                const auto& panel=frames[0].text.capturePanelMeasured?frames[0].text.capturePanel:frames[0].text.sourcePanel;
                const int pictureFirst=(std::max)(candidate.top,frames[0].pictureTop);
                const int pictureLast=(std::min)(candidate.bottom,frames[0].pictureBottom);
                if(pictureFirst<pictureLast && (!panel.Valid() || candidate.left<panel.left ||
                    candidate.right>panel.right || pictureFirst<panel.top || pictureLast>panel.bottom)) {
                    companionsConfirmed=false;break;
                }
                unsigned support = 0;
                for (size_t frame = 0; frame < result.matchingFrames; ++frame)
                    for (int other = 0; other < frames[frame].text.lineCount; ++other)
                        if (SameLine(next.text.lineBounds[line],frames[frame].text.lineBounds[other],tolerance) &&
                            SimilarSignature(next.text.lineSignatures[line],frames[frame].text.lineSignatures[other]))
                        { ++support; break; }
                companionsConfirmed = companionsConfirmed && support >= 2;
                if(frames[0].text.lineCount>=2 && frames[0].text.lineCount<3 &&
                    next.text.lineCount>frames[0].text.lineCount) {
                    // A future-only picture row may enlarge a two-line current
                    // cue only after a complete four-observation window proves
                    // both the current pixels and a stable near-exact row track.
                    unsigned trackSupport=0;
                    if(result.matchingFrames>=4 &&
                        OwnedLinePixelCoverage(next,line,frames[0])>=0.975 &&
                        OwnedLinePixelCoverage(next,line,frames[result.matchingFrames-1])>=0.975) {
                        for(size_t frame=1;frame<result.matchingFrames;++frame)
                            for(int other=0;other<frames[frame].text.lineCount;++other)
                                if(SameCrowdedLine(next.text.lineBounds[line],
                                    frames[frame].text.lineBounds[other],tolerance) &&
                                    SimilarSignature(next.text.lineSignatures[line],
                                        frames[frame].text.lineSignatures[other])) {
                                    ++trackSupport;break;
                                }
                    }
                    companionsConfirmed=companionsConfirmed && trackSupport>=3;
                }
            }
            if (!companionsConfirmed) continue;
            // Future grouping may reveal an already present line, but future
            // pixels must never create a missing line on the current frame.
            if (next.text.lineCount>frames[0].text.lineCount &&
                !SameInkAtReference(next,frames[0])) continue;
            const auto& r = next.text.bounds;
            auto& box = result.text.bounds;
            box = {(std::min)(box.left,r.left),(std::min)(box.top,r.top),
                (std::max)(box.right,r.right),(std::max)(box.bottom,r.bottom)};
            if (next.text.lineCount > result.text.lineCount)
            {
                result.text.lineCount = next.text.lineCount;
                result.text.lineBounds = next.text.lineBounds;
                result.text.lineSignatures = next.text.lineSignatures;
                result.text.panelTopEdges = next.text.panelTopEdges;
                result.text.linePanels = next.text.linePanels;
                if(result.text.capturePanelMeasured) {
                    for(int line=0;line<result.text.lineCount;++line) {
                        const auto& r=next.text.lineCapturePanels[line];const auto& card=result.text.capturePanel;
                        auto& interior=result.text.lineCapturePanels[line];
                        interior={(std::max)(r.left,card.left),(std::max)(r.top,card.top),
                            (std::min)(r.right,card.right),(std::min)(r.bottom,card.bottom)};
                        if(!interior.Valid())interior={};
                    }
                }
                result.text.signature = next.text.signature;
            }
        }
    }

    // Input observations must be distinct from the destination. Render callers
    // reuse their frame workspace instead of reserving a full preview per call.
    inline void ResolveInto(SubtitleBoxPreview& result, const SubtitleBoxObservation* frames, size_t count,
        uint64_t policy, uint64_t continuity, const char* traceSite = nullptr)
    {
        result=SubtitleBoxPreview::Empty();
        ResolveFresh(result,frames,count,policy,continuity,traceSite);
    }

    inline SubtitleBoxPreview Resolve(const SubtitleBoxObservation* frames, size_t count,
        uint64_t policy, uint64_t continuity, const char* traceSite = nullptr)
    {
        SubtitleBoxPreview result;
        ResolveFresh(result,frames,count,policy,continuity,traceSite);
        return result;
    }

    // Subtitle readiness is independent of native AR readiness. The caller
    // supplies identities rechecked against the owned current queue, including
    // each prepared source domain. Missing/stale future work ends this prefix.
    inline SubtitleBoxPreview ResolveOwnedWindow(const SubtitleBoxObservation* frames,
        const ActivePictureFrameIdentity* ownedIdentities,size_t count,
        uint64_t policy,uint64_t continuity,const char* traceSite = nullptr)
    {
        if(!frames || !ownedIdentities || !count)return {};
        std::array<SubtitleBoxObservation,MaxFrames> independent;
        size_t ready=0, i=0;
        const char* stopReason = nullptr;
        for(;i<(std::min)(count,MaxFrames);++i) {
            const auto& current=frames[i];
            if(!SameAnalysisFrameIdentity(current.identity,ownedIdentities[i]) ||
                current.policyGeneration!=policy || current.continuityGeneration!=continuity) {
                stopReason = "not-owned-or-wrong-epoch";
                break;
            }
            if(((current.cadenceSkipped && !current.analyzed) || current.interveningGlyphs) && current.analysisStride==2 && ready &&
                !current.discontinuity &&
                independent[ready-1].analysisStride==2 &&
                current.identity.transportGeneration==independent[ready-1].identity.transportGeneration &&
                current.identity.sourceFormatGeneration==independent[ready-1].identity.sourceFormatGeneration &&
                current.identity.analysisDomainKey==independent[ready-1].identity.analysisDomainKey &&
                current.identity.viewportGeneration==independent[ready-1].identity.viewportGeneration &&
                current.identity.rendererGeneration==independent[ready-1].identity.rendererGeneration &&
                current.width==independent[ready-1].width && current.height==independent[ready-1].height &&
                current.nearBarDistance==independent[ready-1].nearBarDistance &&
                current.scriptHint==independent[ready-1].scriptHint &&
                current.identity.acceptedSequence==independent[ready-1].identity.acceptedSequence+1)continue;
            if(!current.analyzed || current.pendingRefresh || current.analysisRefresh) {
                stopReason = current.analyzed ? "refresh" : "not-analyzed";
                break;
            }
            independent[ready++]=current;
        }
        auto result = Resolve(independent.data(),ready,policy,continuity,traceSite);
        if (result.confirmationTrace.site) {
            result.confirmationTrace.ownedCount = count;
            if (stopReason && !result.confirmationTrace.stopSource) {
                result.confirmationTrace.stopReason = stopReason;
                result.confirmationTrace.stopSource = ownedIdentities[i].acceptedSequence;
            }
        }
        return result;
    }

    // Before conversion completes, the render queue has only immutable
    // transport identity. The prepared analysis domain is checked again by
    // IsCurrent after RenderLocked selects the actual source pixels.
    inline bool IsCurrentTransport(const SubtitleBoxPreview& result,
        const ActivePictureFrameIdentity& identity, uint64_t policy, uint64_t continuity)
    {
        return result.available && SameActivePictureFrameIdentity(result.current.identity,identity) &&
            result.policyGeneration == policy && result.continuityGeneration == continuity;
    }

    inline bool IsCurrent(const SubtitleBoxPreview& result,
        const ActivePictureFrameIdentity& identity, uint64_t policy, uint64_t continuity)
    {
        return result.available && SameAnalysisFrameIdentity(result.current.identity,identity) &&
            result.policyGeneration == policy && result.continuityGeneration == continuity;
    }
}

// A pure comparison of an acquired mask with one exact source. No temporal
// decisions, video surfaces, cleanup pixels or chains of older answers.
struct PreparedSubtitleTracking {
    using Observation=SubtitleBoxObservation;
    std::shared_ptr<const Observation> reference;
    Observation current;
    SubtitleBoxLookahead::InkMatchDiagnostics diagnostic;
    SubtitleBoxRect extension;
    bool sameInk=false;

    static void CopyMaskInputs(Observation& dst,const Observation& src) {
        dst=src;
        dst.preparedTracking.reset();
        dst.workerBacking.reset();dst.workerContinuation.reset();
        dst.publishedPictureCaption.reset();dst.publishedGuardCaption.reset();
        dst.guardScanHint.reset();
    }
    static bool SameInputs(const Observation& a,const Observation& b) {
        using Certificate=SubtitleAcceptedCueSeedCertificate;
        return a.ink && a.ink==b.ink && a.continuityEvidence==b.continuityEvidence &&
            SameAnalysisFrameIdentity(a.identity,b.identity) &&
            a.analyzed && !a.discontinuity && !a.analysisRefresh && !a.pendingRefresh &&
            a.policyGeneration==b.policyGeneration && a.continuityGeneration==b.continuityGeneration &&
            a.analysisStride==b.analysisStride && a.optimizationMode==b.optimizationMode &&
            a.scriptHint==b.scriptHint && a.nearBarDistance==b.nearBarDistance &&
            a.width==b.width && a.height==b.height && a.pictureTop==b.pictureTop &&
            a.pictureBottom==b.pictureBottom && a.glyphLocalTop==b.glyphLocalTop &&
            a.glyphLocalBottom==b.glyphLocalBottom &&
            Certificate::SameRect(a.glyphLocalVerifiedBounds,b.glyphLocalVerifiedBounds) &&
            Certificate::SameCueResult(a.text,b.text);
    }
    bool Matches(const Observation& acquired,const Observation& now) const {
        // Rebinding or normalizing geometry must still pass the live context gate.
        return reference && SameInputs(acquired,*reference) && SameInputs(now,current) &&
            SubtitleBoxLookahead::SameContext(acquired,now);
    }
    static bool FindExtension(const Observation& seed,const SubtitleInkSnapshot& reference,
        const SubtitleInkSnapshot& current,SubtitleBoxRect& extension) {
        extension={};
        for(int line=0;line<seed.text.lineCount && line<3;++line) {
            SubtitleBoxRect found;
            if(!SubtitleBoxLookahead::FindNewInkExtension(reference,current,
                seed.text.lineBounds[line],seed.width,seed.height,found) ||
                !found.Valid())continue;
            if(!extension.Valid())extension=found;
            else extension={(std::min)(extension.left,found.left),(std::min)(extension.top,found.top),
                (std::max)(extension.right,found.right),(std::max)(extension.bottom,found.bottom)};
        }
        return extension.Valid();
    }
    static void Prepare(const std::shared_ptr<const Observation>& seed,Observation& source) {
        using namespace SubtitleBoxLookahead;
        if(!seed || !source.analyzed || !source.ink || source.discontinuity ||
            source.pendingRefresh || source.analysisRefresh || source.text.workLimit ||
            seed->policyGeneration!=source.policyGeneration ||
            seed->continuityGeneration!=source.continuityGeneration ||
            seed->analysisStride!=source.analysisStride || seed->optimizationMode!=source.optimizationMode ||
            source.identity.acceptedSequence<=seed->identity.acceptedSequence ||
            !SameContext(*seed,source))return;
        auto proof=std::make_shared<PreparedSubtitleTracking>();
        proof->reference=seed;
        CopyMaskInputs(proof->current,source);
        if(HasCanonicalContinuity(*seed) && HasCanonicalContinuity(source))
            proof->current.ink=source.continuityEvidence->comparison;
        proof->sameInk=ConfidentSameInk(*seed,proof->current,&proof->diagnostic);
        if(proof->sameInk)
            FindExtension(*seed,*seed->ink,*proof->current.ink,proof->extension);
        source.preparedTracking=std::move(proof);
    }
};

// Only presentation advances this state. Looking into future pixels never moves
// the current cue forward, and repeated output cannot manufacture confirmation.
class SubtitleBoxPresentation
{
public:
    void Reset() {
        m_acceptedCueSeedCertificate = {};
        m_usedWorkerTracking=false;
        m_previous = {}; m_rawCurrentInk.reset();m_rawFollowingInk={}; m_reference = {}; m_inkReference = {}; m_result = {};
        m_barTrackingReference = {};
        m_pendingPictureGlyphAcquisition = {};
        m_hasPendingPictureGlyphAcquisition = false;
        m_expansionEvidence.clear();
        m_hasPrevious = false; m_bridgedFrames = 0;
        m_diagnosticWeakMs=0;m_templateDecisionFlags=0;m_currentExtractionRefreshed=false;m_currentExtractionUnavailable=false;m_decisionReason="reset";m_referenceSamples=0;m_referenceRefresh="reset";m_refreshedReference={};
        m_weakTemplateMilliseconds = 0; m_weakTemplateExhausted = false;
        m_handoffResult={};m_handoffSources=0;m_handoffActive=false;
        m_handoffMilliseconds=0;m_handoffReason="reset";m_handoffProof={};
    }
    // A worker never assigns presentation cue IDs. Bind only after an exact
    // match to this tracker's established layout and immediate prior source.
    bool OwnsWorkerTemplate(const ActivePictureFrameIdentity& previous,const SubtitleBoxResult& text) const {
        if(!HasAcceptedSourceTemplate() || !SameAnalysisFrameIdentity(previous,m_previous.current.identity) ||
            !text.detected || text.confirmationPending || text.workLimit || text.lineCount<1 || text.lineCount>3 ||
            text.signature!=m_result.signature || text.anchorSignature!=m_result.anchorSignature ||
            !SubtitleCueContinuation::SameRect(text.anchor,m_result.anchor))return false;
        SubtitleCueContinuation candidate;
        candidate.valid=true;candidate.accepted=text;candidate.accepted.cue=m_result.cue;
        if(!candidate.MatchesCue(m_result))return false;
        for(int i=0;i<text.lineCount;++i)
            if(text.lineSignatures[i]!=m_result.lineSignatures[i])return false;
        return true;
    }
    bool AdoptWorkerContinuation(const SubtitleBoxPreview& preview,const ActivePictureBounds& movie,
        int holdMs,SubtitleCueContinuation& out) const {
        const auto& c=preview.current;
        const auto& proof=c.workerContinuation;
        if(!preview.available || !proof || !c.analyzed || c.pendingRefresh || c.discontinuity ||
            c.policyGeneration!=preview.policyGeneration || c.continuityGeneration!=preview.continuityGeneration ||
            !proof->Matches(c.identity,preview.policyGeneration,preview.continuityGeneration,movie) ||
            proof->previousIdentity.acceptedSequence+1!=c.identity.acceptedSequence ||
            !OwnsWorkerTemplate(proof->previousIdentity,proof->accepted) ||
            (proof->leaseLimited && proof->elapsedMs>(std::max)(0,(std::min)(250,holdMs))))return false;
        out=*proof;
        out.accepted=m_result;
        out.accepted.held=true;
        return true;
    }
    bool BindPendingBar(const ActivePictureFrameIdentity& previous,SubtitleBoxObservation& c) const {
        if(!SubtitleBoxLookahead::HasPendingSharedBarGlyphSupport(c) ||
            !OwnsWorkerTemplate(previous,c.text) || m_result.held || m_result.revised ||
            previous.acceptedSequence+1!=c.identity.acceptedSequence ||
            m_previous.policyGeneration!=c.policyGeneration ||
            m_previous.continuityGeneration!=c.continuityGeneration ||
            !SubtitleBoxLookahead::SameContext(m_inkReference,c))return false;
        c.text.cue=m_result.cue;
        return true;
    }
    bool HasAcceptedSourceTemplate() const {
        return m_hasPrevious && !m_handoffActive && m_result.detected && !m_result.confirmationPending && m_inkReference.ink &&
            m_previous.available && m_previous.current.analyzed &&
            m_previous.current.text.detected &&
            SubtitleBoxLookahead::SameContext(m_previous.current,m_inkReference);
    }
    ActivePictureFrameIdentity AcceptedTemplateIdentity() const {
        return HasAcceptedSourceTemplate()?m_previous.current.identity:ActivePictureFrameIdentity{};
    }
    uint64_t AcceptedTemplateContinuity() const {
        return HasAcceptedSourceTemplate()?m_previous.continuityGeneration:0;
    }
    const SubtitleAcceptedCueSeedCertificate& AcceptedCueSeedCertificate() const { return m_acceptedCueSeedCertificate; }
    struct ConsumedCueHistory {
        uint64_t generation = 0, source = 0, policy = 0, continuity = 0, cue = 0;
    };
    ConsumedCueHistory HistoryForTrace() const {
        if (!m_hasPrevious) return {};
        const auto& id = m_previous.current.identity;
        const auto& visible = m_handoffActive ? m_handoffResult : m_result;
        return {id.transportGeneration,id.acceptedSequence,m_previous.policyGeneration,
            m_previous.continuityGeneration,visible.detected ? visible.cue : 0};
    }
    const char* DecisionReason() const { return m_decisionReason; }
    bool UsedWorkerTracking() const { return m_usedWorkerTracking; }
    const SubtitleBoxObservation* TrackingReference() const {
        return m_hasPrevious && m_result.detected && !m_handoffActive && m_expansionEvidence.empty() &&
            m_inkReference.analyzed && m_inkReference.ink && m_inkReference.text.detected &&
            !m_inkReference.discontinuity && !m_inkReference.pendingRefresh && !m_inkReference.analysisRefresh
            ? &m_inkReference : nullptr;
    }
    // Diagnostic only: valid high bit, then current-template, grouping,
    // capture-containment, visible-template, weak-template, held, fewer current
    // rows and fewer resolved rows in bits0..7; bit8 marks containment checked,
    // bit9 the reference capture and bit10 backing proof. Never changes decisions.
    uint32_t TemplateDecisionFlags() const { return m_templateDecisionFlags; }
    bool CurrentExtractionRefreshed() const { return m_currentExtractionRefreshed; }
    const SubtitleBoxLookahead::InkMatchDiagnostics& InkDiagnostics() const { return m_inkDiagnostic; }
    double WeakHoldMilliseconds() const { return m_diagnosticWeakMs; }
    unsigned HandoffSources() const { return m_handoffSources; }
    const char* HandoffReason() const { return m_handoffReason; }
    const SubtitleBoxLookahead::CurrentOwnedContractionProof& HandoffProof() const { return m_handoffProof; }
    SubtitleBarTrackingReference BarTrackingReferenceFor(
        const ActivePictureFrameIdentity& next, int width, int height,
        uint64_t policyGeneration = 0, uint64_t continuityGeneration = 0,
        SubtitleScriptHint scriptHint = SubtitleScriptHint::Latin) const
    {
        return m_barTrackingReference.IsImmediatePredecessor(next,width,height,
            policyGeneration,continuityGeneration,scriptHint)
            ? m_barTrackingReference : SubtitleBarTrackingReference{};
    }
    // Detection regions are proposals, not negative evidence outside them.
    // Re-read established glyphs and their immediate backing from this frame
    // before continuity decides whether a partial grouping is a new caption.
    // No remembered image pixels or ownership bits are copied into the result.
    bool RefreshReferencePixels(const SubtitleBoxPreview& preview,const AnalysisLumaSource& source,bool workerOnly=false) {
        m_referenceSamples=0; m_referenceRefresh="not-eligible"; m_refreshedReference={};
        if(!preview.available || !m_hasPrevious || !m_result.detected ||
            preview.current.discontinuity || preview.current.pendingRefresh ||
            preview.current.identity.acceptedSequence!=m_previous.current.identity.acceptedSequence+1 ||
            preview.policyGeneration!=m_previous.policyGeneration ||
            preview.continuityGeneration!=m_previous.continuityGeneration ||
            !SubtitleBoxLookahead::SameContext(m_inkReference,preview.current) ||
            !source.IsValid() || source.width!=preview.current.width || source.height!=preview.current.height ||
            !m_inkReference.ink || !m_inkReference.ink->paletteValid)return false;
        if(SubtitleBoxLookahead::HasCanonicalContinuity(m_inkReference) &&
            SubtitleBoxLookahead::HasCanonicalContinuity(preview.current)) {
            // Current pixels have already been sampled by the bounded worker.
            // Do not repeat glyph verification sampling on the render thread.
            m_referenceRefresh="worker-canonical-current-pixels";
            return true;
        }
        if(workerOnly) {m_referenceRefresh="worker-comparison-unavailable";return false;}
        const auto& palette=*m_inkReference.ink;
        if(!preview.current.ink || preview.current.ink->width!=palette.width ||
            preview.current.ink->height!=palette.height || preview.current.ink->step!=palette.step ||
            preview.current.ink->sourceRows!=palette.sourceRows || palette.step<=0)return false;
        auto fresh=std::make_shared<SubtitleInkSnapshot>(*preview.current.ink);
        const size_t words=(size_t(fresh->width)*fresh->height+63)/64;
        if(fresh->rawInk.size()!=words || fresh->blackBacking.size()!=words)return false;
        std::array<AnalysisLumaSample,128> row;
        for(int line=0;line<m_result.lineCount && line<3;++line) {
            const auto& box=m_result.lineBounds[line];
            if(!box.Valid())return false;
            const int left=(std::max)(0,box.left/fresh->step-1);
            const int right=(std::min)(fresh->width,(box.right+fresh->step-1)/fresh->step+1);
            const int top=(std::max)(0,box.top/fresh->step-1);
            const int bottom=(std::min)(fresh->height,(box.bottom+fresh->step-1)/fresh->step+1);
            for (int y=top; y<bottom; ++y) {
                for (int x=left; x<right; ) {
                    if (m_referenceSamples>=65536) {m_referenceRefresh="budget";return false;}
                    const auto count=(std::min)({row.size(),size_t(right-x),size_t(65536-m_referenceSamples)});
                    if (!source.SampleRow(fresh->sourceRows[y],x*fresh->step,fresh->step,row.data(),count)) {
                        m_referenceRefresh="sample-failed";return false;
                    }
                    for (size_t j=0; j<count; ++j) {
                        const auto& pixel=row[j];
                        const size_t i=size_t(y)*fresh->width+x+j;
                        const uint64_t bit=uint64_t(1)<<(i%64);
                        const bool bright=pixel.luma>=palette.inkFloor &&
                            std::abs(int(pixel.chromaU)-palette.inkU)<=80 &&
                            std::abs(int(pixel.chromaV)-palette.inkV)<=80;
                        fresh->rawInk[i/64]=(fresh->rawInk[i/64]&~bit)|(bright?bit:0);
                        fresh->blackBacking[i/64]=(fresh->blackBacking[i/64]&~bit)|
                            (pixel.luma<=palette.blackLimit?bit:0);
                    }
                    m_referenceSamples+=static_cast<unsigned>(count);
                    x+=static_cast<int>(count);
                }
            }
        }
        // This uses the acquisition palette only to revalidate that caption.
        // Never replace the detector snapshot used to acquire a new caption.
        m_refreshedReference=preview.current;
        m_refreshedReference.ink=std::move(fresh);
        m_referenceRefresh="current-reference-pixels";
        return true;
    }
    unsigned ReferenceSampleCount() const {return m_referenceSamples;}
    const char* ReferenceRefreshReason() const {return m_referenceRefresh;}
    bool ReusePreviewForRepeatedSourceFrame(const ActivePictureFrameIdentity& identity,
        int width, int height, bool discontinuity,
        uint64_t policyGeneration, uint64_t continuityGeneration,
        SubtitleBoxPreview& preview,
        SubtitleScriptHint scriptHint = SubtitleScriptHint::Latin) const
    {
        if (!m_hasPrevious || !m_previous.available ||
            !SameAnalysisFrameIdentity(m_previous.current.identity,identity) ||
            m_previous.current.width != width || m_previous.current.height != height ||
            m_previous.current.discontinuity != discontinuity ||
            m_previous.policyGeneration != policyGeneration ||
            m_previous.continuityGeneration != continuityGeneration ||
            m_previous.current.scriptHint != scriptHint) return false;
        preview = m_previous;
        // Internal comparison masks never escape as detector/extraction proof.
        preview.current.ink=m_rawCurrentInk;
        for(unsigned i=0;i<preview.followingCount;++i)preview.following[i].ink=m_rawFollowingInk[i];
        preview.newScanMs = 0.0;
        preview.newScanFrames = 0;
        return true;
    }
    SubtitleBoxResult Consume(const SubtitleBoxPreview& inputPreview, int holdMilliseconds = 250,
        double sourceFrameMilliseconds = 1000.0/60.0,
        const ActivePictureFrameIdentity* backlogTemplateIdentity = nullptr,
        bool backlogRetirementOnly = false,
        bool backlogPendingPixelsVerified = false,
        const SubtitleCueContinuation* cueContinuation = nullptr)
    {
        m_usedWorkerTracking=false;
        m_templateDecisionFlags=0;m_currentExtractionRefreshed=false;
        // Pin a certified comparison grid at acquisition. Never reinterpret a
        // legacy acquired mask on a different grid midway through its cue.
        const bool canonical=SubtitleBoxLookahead::HasCanonicalContinuity(inputPreview.current) &&
            (!m_result.detected || SubtitleBoxLookahead::HasCanonicalContinuity(m_inkReference));
        std::unique_ptr<SubtitleBoxPreview> comparisonPreview;
        if(canonical) {
            comparisonPreview=std::make_unique<SubtitleBoxPreview>(inputPreview);
            comparisonPreview->current.ink=comparisonPreview->current.continuityEvidence->comparison;
            for(unsigned i=0;i<comparisonPreview->followingCount;++i)
                if(SubtitleBoxLookahead::HasCanonicalContinuity(comparisonPreview->following[i]))
                    comparisonPreview->following[i].ink=comparisonPreview->following[i].continuityEvidence->comparison;
                else comparisonPreview->following[i].ink.reset();
        }
        const auto& preview=comparisonPreview?*comparisonPreview:inputPreview;
        // Certificates belong to one completed current-source Consume call.
        // Repeats, pending reuse and all early returns cannot renew a seed.
        m_acceptedCueSeedCertificate = {};
        m_inkDiagnostic={};
        if (!preview.available) {
            // A queue-only gap can retain the template internally. Unknown
            // source pixels never emit a cue or renew the lease.
            if (backlogRetirementOnly && backlogTemplateIdentity && m_hasPrevious &&
                m_result.detected &&
                SameAnalysisFrameIdentity(m_previous.current.identity,*backlogTemplateIdentity)) {
                m_decisionReason="backlog-await-current-scan";
                return {};
            }
            Reset(); m_decisionReason="preview-unavailable"; return {};
        }
        if (m_hasPrevious && m_previous.current.scriptHint!=preview.current.scriptHint) {
            Reset();
            m_decisionReason="script-hint-change";
        }
        if(SubtitleBoxLookahead::HasPendingSharedBarGlyphSupport(preview.current)) {
            const auto& t=preview.current.text;
            bool same=m_hasPrevious && m_result.detected && !m_result.held &&
                !m_result.confirmationPending && !m_result.workLimit && !m_handoffActive &&
                preview.current.identity.acceptedSequence>=m_previous.current.identity.acceptedSequence &&
                m_previous.policyGeneration==preview.policyGeneration &&
                m_previous.continuityGeneration==preview.continuityGeneration &&
                SubtitleBoxLookahead::SameContext(m_inkReference,preview.current) &&
                m_inkReference.optimizationMode==preview.current.optimizationMode &&
                m_result.cue==t.cue && m_result.lineCount==t.lineCount &&
                m_result.signature==t.signature && m_result.anchorSignature==t.anchorSignature &&
                SubtitleBoxLookahead::SameLine(m_result.bounds,t.bounds,0) &&
                SubtitleBoxLookahead::SameLine(m_result.anchor,t.anchor,0);
            for(int i=0;i<t.lineCount && same;++i)
                same=SubtitleBoxLookahead::SameLine(m_result.lineBounds[i],t.lineBounds[i],0) &&
                    m_result.lineSignatures[i]==t.lineSignatures[i];
            if(same) {
                // Advance presentation identity only; the acquisition reference,
                // seed, future votes and lease remain untouched.
                m_previous=preview;RememberRawInk(inputPreview);m_previous.current.text=m_result;
                m_refreshedReference={};
                m_decisionReason="pending-current-bar-glyphs-verified";
                return m_result;
            }
            m_decisionReason="pending-bar-glyph-cue-mismatch";
            return {};
        }
        const bool currentSharedPicture=preview.current.sharedPicture.AvailableFor(
            preview.current.identity,preview.current.width,preview.current.height);
        const bool sharedContinuation=cueContinuation && currentSharedPicture &&
            cueContinuation->Matches(preview.current.identity,preview.policyGeneration,
                preview.continuityGeneration,preview.current.sharedPicture.bounds) &&
            cueContinuation->MatchesCue(m_result);
        const bool localContinuation=cueContinuation && !currentSharedPicture &&
            preview.current.sharedPicture.required &&
            preview.current.pictureAuthorityUnavailableForMeasurement &&
            cueContinuation->MatchesLocal(preview.current.identity,preview.policyGeneration,
                preview.continuityGeneration,preview.current.width,preview.current.height,
                m_result,m_previous.current.identity);
        if(sharedContinuation && m_hasPrevious && m_result.held &&
            SameAnalysisFrameIdentity(m_previous.current.identity,preview.current.identity))
            return m_result;
        if(cueContinuation && m_hasPrevious && m_result.detected &&
            (sharedContinuation || localContinuation) &&
            SameAnalysisFrameIdentity(cueContinuation->previousIdentity,m_previous.current.identity) &&
            preview.current.identity.acceptedSequence==m_previous.current.identity.acceptedSequence+1) {
            // Explicit current proof retains geometry only; do not renew the
            // acquisition template, bar tracking, or ordinary weak-ink lease.
            m_result=cueContinuation->accepted;
            m_previous=preview;RememberRawInk(inputPreview);m_previous.current.text=m_result;
            m_decisionReason=cueContinuation->localGlyphsOnly?"current-local-cue-missing-edge":"current-cue-missing-edge";
            m_inkDiagnostic.contextMismatch=SubtitleBoxLookahead::ContextMismatchMask(m_inkReference,preview.current);
            m_inkDiagnostic.pixelComparisonPerformed=true;
            m_inkDiagnostic.reason=cueContinuation->reason;
            m_diagnosticWeakMs=cueContinuation->elapsedMs;
            m_refreshedReference={};
            return m_result;
        }
        if(preview.current.sharedNativeGeometry &&
            !SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(preview.current)) {
            m_decisionReason="shared-geometry-await-current-glyph-support";
            return {};
        }
        if (m_hasPrevious && SameAnalysisFrameIdentity(m_previous.current.identity,preview.current.identity) &&
            m_previous.policyGeneration == preview.policyGeneration &&
            m_previous.continuityGeneration == preview.continuityGeneration &&
            m_previous.current.scriptHint==preview.current.scriptHint)
            return m_currentExtractionUnavailable ? SubtitleBoxResult{} : (m_handoffActive?m_handoffResult:m_result);
        m_currentExtractionUnavailable=false;
        auto continuityPreview=preview;
        if(m_refreshedReference.ink &&
            SameAnalysisFrameIdentity(m_refreshedReference.identity,preview.current.identity) &&
            SubtitleBoxLookahead::SameContext(m_refreshedReference,preview.current))
            continuityPreview.current.ink=m_refreshedReference.ink;
        m_refreshedReference={};
        const auto& continuity=continuityPreview.current;
        // The pending guard rechecks current native pixels. An explicit
        // backlog-only token can also reconnect a completed independent scan;
        // missing pixels alone never renew or display a cue.
        const bool completedBacklogReassociation = backlogRetirementOnly &&
            backlogTemplateIdentity && m_hasPrevious && m_result.detected &&
            SameAnalysisFrameIdentity(m_previous.current.identity,*backlogTemplateIdentity) &&
            preview.current.analyzed && preview.current.independentBarAnalysis &&
            preview.current.barAuthority && preview.current.barEvidence.available &&
            !preview.current.barTrackingAuthority &&
            !preview.current.currentAnchorUsesTrackedEdge &&
            !preview.current.barEvidence.topRevalidatedAtReference &&
            !preview.current.barEvidence.topRevalidatedNearby &&
            !preview.current.barEvidence.bottomRevalidatedAtReference &&
            !preview.current.barEvidence.bottomRevalidatedNearby &&
            !preview.current.barEvidence.captionBackedTop &&
            !preview.current.barEvidence.captionBackedBottom &&
            !preview.current.discontinuity && !preview.current.analysisRefresh &&
            !preview.current.pendingRefresh && preview.current.text.detected &&
            !preview.current.text.held && !preview.current.text.workLimit &&
            preview.current.ink && m_inkReference.ink &&
            preview.current.pictureTop==preview.current.barEvidence.top &&
            preview.current.pictureBottom==preview.current.barEvidence.bottom &&
            m_previous.policyGeneration==preview.policyGeneration &&
            m_previous.current.scriptHint==preview.current.scriptHint &&
            m_previous.current.optimizationMode==preview.current.optimizationMode &&
            SubtitleBoxLookahead::SameCue(m_inkReference,preview.current) &&
            SubtitleBoxLookahead::ConfidentSameInk(m_inkReference,preview.current) &&
            NoNewInkOutsideReference(preview.current) &&
            NoNewOwnedInkOutsideReference(preview.current) &&
            ExpansionStillVisible(preview);
        // This per-call flag comes only from successful pending-guard current
        // pixel/bar revalidation, with the same exact timeline token. A copied
        // pending preview or a queue token alone cannot reconnect the cue.
        const bool pendingBacklogReassociation=backlogPendingPixelsVerified &&
            backlogRetirementOnly && backlogTemplateIdentity && m_hasPrevious && m_result.detected &&
            SameAnalysisFrameIdentity(m_previous.current.identity,*backlogTemplateIdentity) &&
            preview.current.pendingRefresh && preview.current.analyzed &&
            !preview.current.discontinuity && !preview.current.analysisRefresh &&
            preview.current.identity.acceptedSequence>m_previous.current.identity.acceptedSequence &&
            preview.policyGeneration==preview.current.policyGeneration &&
            preview.continuityGeneration==preview.current.continuityGeneration &&
            m_previous.policyGeneration==preview.policyGeneration &&
            m_previous.current.optimizationMode==preview.current.optimizationMode &&
            preview.current.barAuthority && preview.current.barEvidence.available &&
            !preview.current.barTrackingAuthority && !preview.current.currentAnchorUsesTrackedEdge &&
            !preview.current.barEvidence.topRevalidatedAtReference &&
            !preview.current.barEvidence.topRevalidatedNearby &&
            !preview.current.barEvidence.bottomRevalidatedAtReference &&
            !preview.current.barEvidence.bottomRevalidatedNearby &&
            preview.current.pictureTop==preview.current.barEvidence.top &&
            preview.current.pictureBottom==preview.current.barEvidence.bottom &&
            preview.current.text.detected && !preview.current.text.workLimit &&
            SubtitleBoxLookahead::SameContext(m_inkReference,preview.current) &&
            SubtitleBoxLookahead::SameCue(m_inkReference,preview.current) &&
            SubtitleBoxLookahead::ConfidentSameInk(m_inkReference,preview.current) &&
            NoNewInkOutsideReference(preview.current) &&
            NoNewOwnedInkOutsideReference(preview.current) && ExpansionStillVisible(preview);
        const bool backlogReassociation=completedBacklogReassociation || pendingBacklogReassociation;
        // A cue acquired while its opposite edge was unavailable can still
        // be compared when that edge returns. This normalizes local comparison
        // copies only: the current measurement and crop authority stay intact.
        auto previousForCue=m_previous.current;
        auto referenceForCue=m_reference;
        auto inkReferenceForCue=m_inkReference;
        const auto& currentCue=preview.current;
        const auto sharedMatches=[&](const SubtitleBoxObservation& old) {
            const auto& a=old.sharedPicture; const auto& b=currentCue.sharedPicture;
            return a.AvailableFor(old.identity,old.width,old.height) &&
                b.AvailableFor(currentCue.identity,currentCue.width,currentCue.height) &&
                a.bounds.left==b.bounds.left && a.bounds.top==b.bounds.top &&
                a.bounds.right==b.bounds.right && a.bounds.bottom==b.bounds.bottom &&
                a.bounds.rasterWidth==b.bounds.rasterWidth && a.bounds.rasterHeight==b.bounds.rasterHeight;
        };
        const auto normalizeOpposite=[&](SubtitleBoxObservation& old) {
            if(!sharedMatches(old) || !old.text.detected || !currentCue.text.detected ||
                old.text.sourcePanel.Valid() || old.text.capturePanel.Valid() ||
                old.text.lineCount<1 || old.text.lineCount>3) return;
            bool top=true,bottom=true,currentHasPanel=false;
            for(int i=0;i<old.text.lineCount;++i) {
                const auto& line=old.text.lineBounds[i];
                if(!line.Valid() || old.text.linePanels[i].Valid() || old.text.lineCapturePanels[i].Valid()) return;
                currentHasPanel |= currentCue.text.linePanels[i].Valid() ||
                    currentCue.text.lineCapturePanels[i].Valid();
                top &= line.bottom<=currentCue.sharedPicture.bounds.top &&
                    line.bottom<=old.pictureTop && line.bottom<=currentCue.pictureTop;
                bottom &= line.top>=currentCue.sharedPicture.bounds.bottom &&
                    line.top>=old.pictureBottom && line.top>=currentCue.pictureBottom;
            }
            if(bottom && !top && old.pictureTop==0 && currentCue.pictureTop>0)
                old.pictureTop=currentCue.pictureTop;
            else if(bottom && !top && !currentHasPanel && old.pictureTop>0 && currentCue.pictureTop==0 &&
                currentCue.text.lineCount==old.text.lineCount &&
                !old.text.provenSourcePanel.Valid() &&
                !currentCue.text.sourcePanel.Valid() && !currentCue.text.capturePanel.Valid() &&
                !currentCue.text.provenSourcePanel.Valid() &&
                currentCue.barAuthority && currentCue.barEvidence.available &&
                currentCue.pictureBottom>0 && currentCue.pictureBottom<currentCue.height &&
                currentCue.pictureBottom==currentCue.barEvidence.bottom &&
                !currentCue.barTrackingAuthority && !currentCue.currentAnchorUsesTrackedEdge &&
                !currentCue.glyphLocalBottom && !currentCue.barEvidence.captionBackedBottom)
                // The missing top is unknown, not a new picture coordinate.
                // Normalize comparison only; current glyph checks and the
                // current-pixel-verified bottom edge still decide continuity.
                old.pictureTop=currentCue.pictureTop;
            else if(top && !bottom && old.pictureBottom==old.height && currentCue.pictureBottom<currentCue.height)
                old.pictureBottom=currentCue.pictureBottom;
        };
        if(m_hasPrevious && m_result.detected && !currentCue.discontinuity &&
            !currentCue.pendingRefresh && !currentCue.analysisRefresh &&
            currentCue.identity.acceptedSequence==m_previous.current.identity.acceptedSequence+1 &&
            m_previous.current.identity.sourceFrameNumber>0 &&
            m_previous.current.identity.sourceFrameNumber!=UINT64_MAX &&
            currentCue.identity.sourceFrameNumber==m_previous.current.identity.sourceFrameNumber+1 &&
            m_previous.current.identity.captureTimestamp>0 &&
            currentCue.identity.captureTimestamp>m_previous.current.identity.captureTimestamp &&
            preview.policyGeneration==m_previous.policyGeneration &&
            preview.continuityGeneration==m_previous.continuityGeneration) {
            normalizeOpposite(previousForCue);
            normalizeOpposite(referenceForCue);
            normalizeOpposite(inkReferenceForCue);
        }
        const bool followsPrevious=m_hasPrevious &&
            (preview.current.identity.acceptedSequence==m_previous.current.identity.acceptedSequence+1 ||
             (preview.current.pendingRefresh &&
              preview.current.identity.acceptedSequence>m_previous.current.identity.acceptedSequence) ||
              backlogReassociation);
        bool same = m_hasPrevious && !preview.current.discontinuity &&
            m_previous.policyGeneration == preview.policyGeneration &&
            (m_previous.continuityGeneration == preview.continuityGeneration ||
                backlogReassociation) &&
            followsPrevious &&
            SubtitleBoxLookahead::SameCue(previousForCue,preview.current) &&
            SubtitleBoxLookahead::SameCue(referenceForCue,preview.current) &&
            preview.text.lineCount >= m_result.lineCount && m_result.detected &&
            ((preview.text.lineCount > m_result.lineCount &&
                (!preview.futureAvailable || preview.currentLinesConfirmed ||
                    SubtitleBoxLookahead::ContainsMatchedInk(m_result.bounds,preview.current.text,m_result,
                (std::max)(4,preview.current.height/180)))) ||
                SubtitleBoxLookahead::ContainsCurrentInk(m_result.bounds,preview.current.text));
        const auto& prepared=preview.current.preparedTracking;
        m_usedWorkerTracking=prepared && m_expansionEvidence.empty() &&
            continuity.ink==preview.current.ink && prepared->Matches(inkReferenceForCue,continuity);
        if(m_usedWorkerTracking)m_inkDiagnostic=prepared->diagnostic;
        const bool currentTemplatePixelsMatch=m_usedWorkerTracking ? prepared->sameInk :
            SubtitleBoxLookahead::ConfidentSameInk(inkReferenceForCue,continuity,&m_inkDiagnostic);
        // Coarse grouping signatures preserve geometry, but cannot overrule a
        // changed local glyph at the fixed acquisition coordinates.
        if(m_hasPrevious && m_result.detected && m_inkReference.ink && !currentTemplatePixelsMatch)same=false;
        const bool groupingMatches=SubtitleBoxLookahead::SameCue(referenceForCue,preview.current);
        const bool expansionStillVisible=ExpansionStillVisible(continuityPreview);
        bool workLimitCurrentPixelsMatch=SubtitleBoxLookahead::WorkLimitHasCurrentCuePixels(m_inkReference,continuity);
        // Learned extensions also need current pixels: the resource-limit path
        // must not borrow missing extension ink from a queued future frame.
        if(workLimitCurrentPixelsMatch)for(const auto& evidence:m_expansionEvidence)
            if(!SameExtensionInk(evidence.ink,continuity.ink,evidence.bounds)) {
                workLimitCurrentPixelsMatch=false;break;
            }
        const bool continuationContextEligible=m_hasPrevious && m_result.detected &&
            !preview.current.discontinuity &&
            followsPrevious &&
            m_previous.policyGeneration==preview.policyGeneration &&
            (m_previous.continuityGeneration==preview.continuityGeneration ||
                backlogReassociation) &&
            SubtitleBoxLookahead::SameContext(inkReferenceForCue,preview.current) &&
            (!preview.current.text.workLimit || workLimitCurrentPixelsMatch) && expansionStillVisible;
        const bool currentTemplateEligible=continuationContextEligible && currentTemplatePixelsMatch;
        // Segmentation can lose a few sampled glyph pixels for several frames.
        // Retain only an already acquired, unchanged box when
        // every learned component, local window, glyph interior and bar pixel
        // still passes the normal checks; relax only whole-line coverage.
        const bool detectedSubset=preview.current.text.detected &&
            preview.current.text.lineCount>0 &&
            preview.current.text.lineCount<=m_inkReference.text.lineCount &&
            SubtitleBoxLookahead::SameCue(inkReferenceForCue,preview.current) &&
            SubtitleBoxLookahead::ContainsCurrentInk(m_result.bounds,preview.current.text);
        // Count source time, not renderer refreshes. Repeated presentations return
        // above without spending or renewing the grace period. Only strict current
        // glyph proof renews it; a blank/changed cue still fails the pixel tests.
        const double frameMs=std::isfinite(sourceFrameMilliseconds) && sourceFrameMilliseconds>0.0
            ? sourceFrameMilliseconds : 1000.0/60.0;
        const double holdMs=(std::max)(0,(std::min)(1000,holdMilliseconds));
        // Crowded Resolve marks currentLinesConfirmed when ANY row survives.
        // A confirmed subset is not proof that the entire caption changed.
        const bool confirmedReplacement=preview.current.text.detected && preview.text.detected &&
            preview.text.lineCount==preview.current.text.lineCount &&
            preview.currentLinesConfirmed && preview.matchingFrames>=2 &&
            preview.current.text.lineCount==m_inkReference.text.lineCount &&
            SubtitleBoxLookahead::SameLine(preview.current.text.bounds,m_inkReference.text.bounds,
                (std::max)(4,preview.current.height/180)) &&
            !SubtitleBoxLookahead::SameCue(inkReferenceForCue,preview.current);
        const bool backedPartialEligible=continuationContextEligible && !currentTemplatePixelsMatch &&
            !confirmedReplacement &&
            (!preview.current.text.detected || SubtitleBoxLookahead::ContainsCurrentInk(m_result.bounds,preview.current.text)) &&
            SubtitleBoxLookahead::BackedPartialInkAtReference(m_inkReference,continuity);
        const bool weakTemplateEligible=!m_weakTemplateExhausted &&
            m_weakTemplateMilliseconds+frameMs<=holdMs+0.000001 && continuationContextEligible &&
            !currentTemplatePixelsMatch &&
            (((!preview.current.text.detected || detectedSubset) &&
                SubtitleBoxLookahead::SameInkAtReference(inkReferenceForCue,continuity,90)) ||
                backedPartialEligible || workLimitCurrentPixelsMatch) &&
            NoNewInkOutsideReference(continuity);
        SubtitleBoxRect novelExtension,confirmedExtension;
        if(m_usedWorkerTracking)novelExtension=prepared->extension;
        const bool hasNovelExtension=currentTemplateEligible && preview.current.ink &&
            (m_usedWorkerTracking ? novelExtension.Valid() :
                GatherNewInkExtension(*preview.current.ink,novelExtension));
        const bool extensionConfirmed=hasNovelExtension &&
            FindConfirmedInkExtension(preview,novelExtension,confirmedExtension) &&
            ExtensionHasCurrentBacking(preview.current,confirmedExtension) &&
            CanAttachConfirmedExtension(m_result,confirmedExtension);
        // An established glyph template belongs to CURRENT pixels. Detector
        // grouping may jump or fail while those exact strokes remain visible;
        // do not let a future grouping vote move the box away from current ink.
        // Changed/missing glyphs, a bar/context break, and discontinuities still
        // invalidate this fixed-coordinate proof. Newly added lines are handled
        // separately below and need their own current-plus-future evidence.
        bool templateStillVisible=(currentTemplateEligible &&
            // A total detector miss can be ambiguous when new glyph-like ink
            // has appeared outside the learned lines (such as a newly split
            // second line). Keep it only when the new ink is either absent or
            // already confirmed in the current and queued source frames.
            (preview.current.text.detected || !hasNovelExtension || extensionConfirmed)) ||
            weakTemplateEligible;
        if(currentTemplateEligible) {
            m_weakTemplateMilliseconds=0;
            m_weakTemplateExhausted=false;
        } else if(weakTemplateEligible) {
            m_weakTemplateMilliseconds+=frameMs;
            if(m_weakTemplateMilliseconds+frameMs>holdMs+0.000001)
                m_weakTemplateExhausted=true;
        }
        if(!expansionStillVisible) { templateStillVisible=false; same=false; }
        bool captureContainsReference=true;
        if(currentTemplateEligible && m_inkDiagnostic.backingConfirmed && m_result.capturePanelMeasured) {
            const auto contains=[](const SubtitleBoxRect& outer,const SubtitleBoxRect& inner) {
                return outer.Valid() && outer.left<=inner.left && outer.right>=inner.right &&
                    outer.top<=inner.top && outer.bottom>=inner.bottom;
            };
            for(const auto* candidate : {&preview.current.text,&preview.text}) {
              const auto& now=*candidate;
              for(int i=0;i<m_result.lineCount;++i) {
                const auto& line=m_result.lineBounds[i];
                bool hasLine=false;
                for(int j=0;j<now.lineCount;++j)hasLine|=contains(now.lineBounds[j],line);
                auto inside=line;
                inside.top=(std::max)(inside.top,preview.current.pictureTop);
                inside.bottom=(std::min)(inside.bottom,preview.current.pictureBottom);
                captureContainsReference &= hasLine && (!inside.Valid() ||
                    (now.capturePanelMeasured && contains(now.capturePanel,inside)));
              }
            }
        }
        const bool templateHeld=!backlogReassociation && templateStillVisible &&
            (weakTemplateEligible || !groupingMatches || !captureContainsReference ||
                preview.current.text.lineCount<m_result.lineCount || preview.text.lineCount<m_result.lineCount);
        m_templateDecisionFlags=0x80000000u | (currentTemplateEligible?1u:0u) |
            (groupingMatches?2u:0u) | (captureContainsReference?4u:0u) |
            (templateStillVisible?8u:0u) | (weakTemplateEligible?16u:0u) |
            (templateHeld?32u:0u) | (preview.current.text.lineCount<m_result.lineCount?64u:0u) |
            (preview.text.lineCount<m_result.lineCount?128u:0u) |
            (currentTemplateEligible && m_inkDiagnostic.backingConfirmed && m_result.capturePanelMeasured?256u:0u) |
            (m_result.capturePanelMeasured?512u:0u) | (m_inkDiagnostic.backingConfirmed?1024u:0u);
        if (templateStillVisible) same=true;
        // Backlog re-association uses only this source scan, never queued future
        // grouping or a previous presentation's detection result.
        auto result = backlogReassociation ? preview.current.text : preview.text;
        const bool trackedCueConfirmed = preview.current.barTrackingAuthority &&
            preview.current.text.detected && preview.matchingFrames >= 2 &&
            preview.currentLinesConfirmed;
        const bool currentCueAwaitingConfirmation=!same && !templateStillVisible &&
            preview.current.analyzed && !preview.current.discontinuity && preview.current.text.detected &&
            !preview.current.text.workLimit && SubtitleBoxLookahead::HasSubtitleGeometry(preview.current) &&
            preview.futureAvailable && (preview.matchingFrames<2 || !preview.currentLinesConfirmed);
        if (!SubtitleBoxLookahead::HasSubtitleGeometry(preview.current) ||
            (!preview.current.text.detected && !templateStillVisible) ||
            (!preview.current.barAuthority && !SubtitleBoxLookahead::HasSharedNativeGeometry(preview.current) && !same && !trackedCueConfirmed) ||
            (preview.current.currentAnchorUsesTrackedEdge && !same && !trackedCueConfirmed) ||
            (!same && preview.futureAvailable &&
                (preview.matchingFrames < 2 || !preview.currentLinesConfirmed))) result = {};
        if (templateHeld) { result=m_result;result.held=true;result.revised=false; }
        SubtitleBoxLookahead::PictureGlyphAcquisitionConfirmation acquisitionConfirmation;
        const bool newPictureGlyphCandidate=!same && !templateHeld &&
            preview.current.text.detected && preview.current.text.diagnosticPictureGlyphProofRequired;
        if(newPictureGlyphCandidate) {
            acquisitionConfirmation=SubtitleBoxLookahead::ConfirmPictureGlyphAcquisition(preview);
            if(!acquisitionConfirmation.confirmed && m_hasPendingPictureGlyphAcquisition)
                acquisitionConfirmation=SubtitleBoxLookahead::ConfirmPreviousPictureGlyphAcquisition(
                    preview,m_pendingPictureGlyphAcquisition);
            m_inkDiagnostic=acquisitionConfirmation.ink;
            if(!acquisitionConfirmation.confirmed)result={};
        }
        // Keep one RAW unaccepted candidate for the no-lookahead path. It
        // cannot enter m_reference/m_inkReference, lend bar authority, retain
        // output or acquire from a repeated refresh of the same source.
        const bool keepPendingPictureGlyphCandidate=newPictureGlyphCandidate &&
            !acquisitionConfirmation.confirmed &&
            preview.policyGeneration==preview.current.policyGeneration &&
            preview.continuityGeneration==preview.current.continuityGeneration &&
            SubtitleBoxLookahead::IsCompletePictureGlyphAcquisitionSource(preview.current);
        m_pendingPictureGlyphAcquisition=keepPendingPictureGlyphCandidate ?
            preview.current : SubtitleBoxObservation{};
        m_hasPendingPictureGlyphAcquisition=keepPendingPictureGlyphCandidate;
        // A complete current suffix may outlive the old cue's final glyphs by
        // one queued confirmation. Display only those CURRENT acquired-owned
        // strokes, without rewriting the original reference or lending a seed.
        m_handoffReason="not-required";m_handoffProof={};
        m_handoffProof.referenceBounds=m_inkReference.text.bounds;
        m_handoffProof.currentBounds=preview.current.text.bounds;
        if(!result.detected && !same && m_hasPrevious && m_result.detected &&
            !m_result.held && !m_result.revised && !m_result.confirmationPending &&
            (m_handoffActive || m_result.observations>=2 || (m_previous.matchingFrames>=2 && m_previous.currentLinesConfirmed)) &&
            m_inkReference.ink && m_expansionEvidence.empty()) {
            m_handoffReason="contraction-context-or-budget";
            m_handoffProof.reason=m_handoffReason;
            const bool fresh=preview.current.identity.acceptedSequence==
                    m_previous.current.identity.acceptedSequence+1 &&
                m_previous.current.identity.sourceFrameNumber!=UINT64_MAX &&
                preview.current.identity.sourceFrameNumber==m_previous.current.identity.sourceFrameNumber+1 &&
                preview.current.identity.captureTimestamp>m_previous.current.identity.captureTimestamp &&
                preview.policyGeneration==preview.current.policyGeneration &&
                preview.continuityGeneration==preview.current.continuityGeneration;
            if(fresh && holdMs>0 && m_handoffSources<2 &&
                m_handoffMilliseconds+frameMs<=holdMs+0.000001) {
                const auto proof=SubtitleBoxLookahead::ProveCurrentOwnedContraction(m_inkReference,preview.current);
                m_handoffReason=proof.reason;m_handoffProof=proof;
                if(proof.valid) {
                    auto provisional=preview.current.text;
                    provisional.bounds=m_result.bounds;provisional.cue=m_result.cue;
                    provisional.observations=0;provisional.held=false;provisional.revised=false;
                    provisional.confirmationPending=true;
                    ++m_handoffSources;m_handoffMilliseconds+=frameMs;
                    m_handoffResult=provisional;m_handoffActive=true;
                    m_previous=preview;RememberRawInk(inputPreview);m_hasPrevious=true;
                    m_decisionReason="current-owned-suffix-contraction";
                    m_diagnosticWeakMs=m_handoffMilliseconds;
                    return provisional;
                }
            }
        }
        m_handoffActive=false;m_handoffResult={};
        const bool bridged=!result.detected && CanBridge(preview);
        if (bridged) {
            result=m_result; result.held=true; result.revised=false;
            ++m_bridgedFrames;
        }
        if (result.detected && !bridged && !templateHeld)
        {
            result.held=false; m_bridgedFrames=0;
            if (same)
            {
                // Fresh matching strokes still support the established cue,
                // but one unmatched companion cannot enlarge its stable box.
                if (preview.futureAvailable && !preview.currentLinesConfirmed &&
                    result.lineCount > m_result.lineCount) result = m_result;
                const auto& old = m_result.bounds;
                if (result.lineCount > m_result.lineCount)
                {
                    result.bounds = {(std::min)(old.left,result.bounds.left),(std::min)(old.top,result.bounds.top),
                        (std::max)(old.right,result.bounds.right),(std::max)(old.bottom,result.bounds.bottom)};
                    m_reference.text = result;
                    m_inkReference = {};
                }
                else result.bounds = old;
                result.lineCount = (std::max)(result.lineCount,m_result.lineCount);
                result.cue = m_result.cue; result.observations = m_result.observations + 1;
                result.revised = !SubtitleBoxLookahead::SameLine(old,result.bounds,0);
            }
            else
            {
                result.cue = ++m_nextCue; result.observations = 1; result.revised = false;
                m_reference = preview.current; m_reference.text = result;
                m_inkReference = AcquisitionReference(preview.current,result);
                m_expansionEvidence.clear();
            }
        }
        // Discovery remains active even when segmentation reports exactly the
        // old lines. A new word or second line outside the acquired glyph mask
        // must either be proved in current and next pixels or bypass this frame.
        if(result.detected && same && extensionConfirmed) {
            // The same verified extent must reach both the stable display box
            // and extraction. Expanding only bounds silently dropped the new
            // glyphs at the shader's per-line capture mask.
            AttachConfirmedExtension(result,confirmedExtension);
            if(preview.current.text.capturePanelMeasured) {
                // Only the proved extension itself may enlarge held capture
                // authority. A newer broad cleanup fringe cannot authorize ink.
                SubtitleBoxRect inside{confirmedExtension.left,
                    (std::max)(confirmedExtension.top,preview.current.pictureTop),confirmedExtension.right,
                    (std::min)(confirmedExtension.bottom,preview.current.pictureBottom)};
                if(inside.Valid()) {
                    const auto& currentCard=preview.current.text.capturePanel;
                    const auto& priorCard=result.capturePanelMeasured?result.capturePanel:result.sourcePanel;
                    const auto& cleanup=preview.current.text.sourcePanel;
                    const bool provedSameCard=currentCard.Valid() && priorCard.Valid() && cleanup.Valid() &&
                        inside.left>=currentCard.left && inside.top>=currentCard.top &&
                        inside.right<=currentCard.right && inside.bottom<=currentCard.bottom &&
                        (std::min)(priorCard.right,currentCard.right)>(std::max)(priorCard.left,currentCard.left) &&
                        (std::min)(priorCard.bottom,currentCard.bottom)>(std::max)(priorCard.top,currentCard.top);
                    if(provedSameCard) {
                        // The full current card may have become measurable only
                        // after grouping recovered. Keep its removal footprint,
                        // including its edge guard, without promoting that guard
                        // to glyph authority. Unrelated/distant cards cannot grow it.
                        auto& old=result.sourcePanel;
                        old=old.Valid()?SubtitleBoxRect{(std::min)(old.left,cleanup.left),
                            (std::min)(old.top,cleanup.top),(std::max)(old.right,cleanup.right),
                            (std::max)(old.bottom,cleanup.bottom)}:cleanup;
                    }
                    auto& card=result.capturePanel;
                    card=card.Valid()?SubtitleBoxRect{(std::min)(card.left,inside.left),
                        (std::min)(card.top,inside.top),(std::max)(card.right,inside.right),
                        (std::max)(card.bottom,inside.bottom)}:inside;
                }
                result.capturePanelMeasured=true;
            }
            const auto old=result.bounds;
            result.bounds={(std::min)(old.left,confirmedExtension.left),(std::min)(old.top,confirmedExtension.top),
                (std::max)(old.right,confirmedExtension.right),(std::max)(old.bottom,confirmedExtension.bottom)};
            result.revised=!SubtitleBoxLookahead::SameLine(old,result.bounds,0);
            if(result.revised)result.held=false;
            CaptureExtensionInk(preview.current,confirmedExtension);
        }
        if (result.detected && !bridged && !templateHeld) result.held=false;
        bool currentCaptureContainsExtensions=true;
        if(currentTemplateEligible && m_inkDiagnostic.currentCaptureContainsReferenceInk)
            for(const auto& extension:m_expansionEvidence) {
                const auto& r=extension.bounds;
                const SubtitleBoxRect footprint{(std::max)(0,r.left-2),r.top,
                    (std::min)(preview.current.width,r.right+2),r.bottom};
                if(!SubtitleBoxLookahead::CurrentGlyphCaptureContains(preview.current,footprint)) {
                    currentCaptureContainsExtensions=false;
                    m_inkDiagnostic.firstUncoveredFootprint=footprint;
                    m_inkDiagnostic.uncoveredExtension=true;
                    break;
                }
            }
        if(m_result.detected && currentTemplateEligible &&
            SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(preview.current) &&
            (!m_inkDiagnostic.currentCaptureContainsReferenceInk || !currentCaptureContainsExtensions)) {
            // Matching raw strokes do not authorize clipping an acquired or
            // subsequently confirmed glyph out of current extraction. Keep cue
            // metadata for recovery, but expose no composition on this source.
            result=m_result;result.held=true;result.revised=false;
            m_currentExtractionUnavailable=true;
        }
        if(result.detected && result.cue==m_result.cue && currentTemplateEligible && groupingMatches &&
            !bridged && !hasNovelExtension && !result.confirmationPending &&
            result.lineCount==preview.current.text.lineCount &&
            m_inkDiagnostic.currentCaptureContainsReferenceInk && currentCaptureContainsExtensions &&
            SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(preview.current)) {
            // The acquired box is a drawing plan, not current extraction or
            // cleanup authority. Keep its identity/layout while adopting this
            // exact worker result's complete, verified glyph and backing fields.
            // Both retained and ordinary resolved results can carry older or
            // queued per-line envelopes. Never turn those envelopes into pixels.
            const auto tracked=result;
            result=preview.current.text;
            result.bounds=tracked.bounds;result.anchor=tracked.anchor;
            result.signature=tracked.signature;result.anchorSignature=tracked.anchorSignature;
            result.cue=tracked.cue;result.observations=tracked.observations;
            result.held=tracked.held;result.revised=tracked.revised;
            m_currentExtractionRefreshed=true;
        }
        m_diagnosticWeakMs=m_weakTemplateMilliseconds;
        m_decisionReason = result.detected
            ? (pendingBacklogReassociation ? "backlog-pending-current-pixels" :
                completedBacklogReassociation ? "backlog-current-cue-reassociated" :
                newPictureGlyphCandidate && acquisitionConfirmation.confirmed ? acquisitionConfirmation.reason :
                preview.current.pendingRefresh ? "worker-pending-current-pixels" : weakTemplateEligible ? (workLimitCurrentPixelsMatch ? "grace-resource-limit-current-ink" : backedPartialEligible ? "grace-black-panel-partial-ink" : "grace-current-ink") : bridged ? "lookahead-bridge" : templateHeld ? "strict-current-ink" : "detected")
            : newPictureGlyphCandidate && !acquisitionConfirmation.confirmed ? acquisitionConfirmation.reason
            : currentCueAwaitingConfirmation ? "current-cue-await-lookahead-confirmation"
            : preview.current.discontinuity ? "discontinuity"
            : !SubtitleBoxLookahead::HasSubtitleGeometry(preview.current) ? "bar-evidence-lost"
            : preview.current.text.workLimit ? "analysis-work-limit"
            : m_weakTemplateMilliseconds+frameMs>holdMs+0.000001 && m_weakTemplateMilliseconds>0 ? "grace-expired"
            : !expansionStillVisible ? "companion-ink-changed"
            : !currentTemplatePixelsMatch ? "glyph-proof-lost-or-changed" : "unconfirmed-detection";
        if(m_currentExtractionUnavailable)m_decisionReason="current-glyph-footprint-unavailable";
        if (!result.detected) {
            m_inkReference={};m_expansionEvidence.clear();
            m_bridgedFrames=0;
            m_weakTemplateMilliseconds=0; m_weakTemplateExhausted=false;
        }
        else if (!bridged && (!m_inkReference.ink ||
            m_inkReference.text.lineCount!=result.lineCount) &&
            preview.current.text.lineCount==result.lineCount && preview.current.ink &&
            SubtitleBoxLookahead::SameCue(m_reference,preview.current))
            m_inkReference=preview.current;
        if(completedBacklogReassociation && currentTemplatePixelsMatch &&
            !weakTemplateEligible && !bridged && !templateHeld &&
            m_result.detected && result.detected && result.cue==m_result.cue &&
            !result.held && !result.revised && !result.workLimit &&
            preview.current.ink && preview.current.ink->rawEvidenceComplete) {
            m_acceptedCueSeedCertificate.m_valid=true;
            m_acceptedCueSeedCertificate.m_current=inputPreview.current;
            m_acceptedCueSeedCertificate.m_accepted=result;
        }
        // Only ordinary strong acceptance starts a fresh handoff allowance.
        // Weak/held/unknown results cannot restart the original two-source cap.
        if(result.detected && !result.held && !result.confirmationPending && !weakTemplateEligible &&
            !bridged && !templateHeld && (currentTemplatePixelsMatch || !same)) {
            m_handoffSources=0;m_handoffMilliseconds=0;
        }
        m_previous = preview;RememberRawInk(inputPreview);
        // Keep only accepted cue evidence as the temporal reference. Rejected
        // transient companions must not poison the next frame's comparison.
        m_previous.current.text = result;
        m_result = result; m_hasPrevious = true;
        m_barTrackingReference = SubtitleBoxLookahead::AdvanceBarTrackingReference(preview.current);
        return m_currentExtractionUnavailable ? SubtitleBoxResult{} : result;
    }
private:
    SubtitleAcceptedCueSeedCertificate m_acceptedCueSeedCertificate;
    SubtitleBoxObservation m_pendingPictureGlyphAcquisition;
    bool m_hasPendingPictureGlyphAcquisition=false;
    static SubtitleBoxObservation AcquisitionReference(const SubtitleBoxObservation& current,
        const SubtitleBoxResult& accepted) {
        auto reference=current;
        // Pruning confirms a subset, not ownership of every detector proposal.
        // Future-enriched rows must not borrow ownership from a smaller current mask.
        if(!current.ink || accepted.lineCount<1 || accepted.lineCount>current.text.lineCount ||
            current.text.lineCount>3)return reference;
        for(int i=0;i<accepted.lineCount;++i) {
            const auto& row=accepted.lineBounds[i];bool owned=false;
            for(int j=0;j<current.text.lineCount;++j) {
                const auto& source=current.text.lineBounds[j];
                owned |= row.Valid() && source.Valid() && row.left>=source.left &&
                    row.right<=source.right && row.top>=source.top && row.bottom<=source.bottom;
            }
            if(!owned)return reference;
        }
        reference.text=accepted;
        return reference;
    }
    SubtitleBoxObservation m_refreshedReference;
    unsigned m_referenceSamples=0;
    const char* m_referenceRefresh="not-eligible";
    // A confirmed extension has current fixed-pixel proof and current black-card
    // ownership. Attach it to its existing baseline, or retain a separate row;
    // never turn a multi-row union into a picture-sized extraction rectangle.
    static bool AttachConfirmedExtension(SubtitleBoxResult& result,const SubtitleBoxRect& extension)
    {
        if(!extension.Valid() || result.lineCount<=0 || result.lineCount>3)return false;
        const int height=extension.bottom-extension.top;
        int selected=-1,bestOverlap=0,largestHeight=0;
        bool overlapsOtherRow=false;
        for(int i=0;i<result.lineCount;++i) {
            const auto& line=result.lineBounds[i];if(!line.Valid())continue;
            const int lineHeight=line.bottom-line.top;
            largestHeight=(std::max)(largestHeight,lineHeight);
            const int overlap=(std::min)(line.bottom,extension.bottom)-(std::max)(line.top,extension.top);
            overlapsOtherRow|=overlap>0;
            if(overlap>bestOverlap && overlap*2>=(std::min)(height,lineHeight) &&
                height*2<=lineHeight*3) {selected=i;bestOverlap=overlap;}
        }
        if(selected>=0) {
            auto& line=result.lineBounds[selected];
            line={(std::min)(line.left,extension.left),(std::min)(line.top,extension.top),
                (std::max)(line.right,extension.right),(std::max)(line.bottom,extension.bottom)};
            return true;
        }
        if(overlapsOtherRow || result.lineCount>=3 || largestHeight<=0 ||
            height*2<largestHeight || height*2>largestHeight*3)return false;
        result.lineBounds[result.lineCount++]=extension;
        return true;
    }
    static bool CanAttachConfirmedExtension(SubtitleBoxResult result,const SubtitleBoxRect& extension)
    {
        return AttachConfirmedExtension(result,extension);
    }
    static bool ExtensionHasCurrentBacking(const SubtitleBoxObservation& current,
        const SubtitleBoxRect& extension)
    {
        const int first=(std::max)(extension.top,current.pictureTop);
        const int last=(std::min)(extension.bottom,current.pictureBottom);
        if(first>=last) return true;
        const auto& panel=current.text.capturePanelMeasured?current.text.capturePanel:current.text.sourcePanel;
        return panel.Valid() && extension.left>=panel.left && extension.right<=panel.right &&
            first>=panel.top && last<=panel.bottom;
    }
    bool GatherNewInkExtension(const SubtitleInkSnapshot& current,SubtitleBoxRect& extension) const
    {
        extension={};
        if(!m_inkReference.ink || !m_inkReference.text.detected)return false;
        if(m_expansionEvidence.empty())
            return PreparedSubtitleTracking::FindExtension(m_inkReference,*m_inkReference.ink,current,extension);
        auto reference=*m_inkReference.ink;
        // Already accepted extensions are part of discovery's reference, while
        // their own fixed masks are independently revalidated every frame.
        for(const auto& learned:m_expansionEvidence) {
            if(!learned.ink || learned.ink->rawInk.size()!=reference.rawInk.size() ||
                learned.ink->sourceRows!=reference.sourceRows)continue;
            for(size_t i=0;i<reference.rawInk.size();++i)reference.rawInk[i]|=learned.ink->rawInk[i];
        }
        return PreparedSubtitleTracking::FindExtension(m_inkReference,reference,current,extension);
    }
    bool NoNewOwnedInkOutsideReference(const SubtitleBoxObservation& current) const
    {
        if(!m_inkReference.ink || !current.ink || !m_result.detected)return false;
        const auto& old=*m_inkReference.ink;
        const auto& now=*current.ink;
        if(old.width!=now.width || old.height!=now.height ||
            old.step<=0 || old.step!=now.step ||
            old.sourceRows!=now.sourceRows ||
            old.ownedInk.size()!=now.ownedInk.size())return false;
        // A new owned component outside the submitted cue cannot silently
        // inherit its identity. Inspect current owned pixels over the complete
        // sampled subtitle search region, including potential new lines.
        for(int y=0;y<now.height;++y)for(int x=0;x<now.width;++x) {
            if(!now.Get(x,y,true) || old.Get(x,y,true))continue;
            const int px=x*now.step,py=now.sourceRows[size_t(y)];
            bool insideOld=false;
            for(int line=0;line<m_result.lineCount && line<3;++line) {
                const auto& box=m_result.lineBounds[line];
                insideOld|=box.Valid() && px>=box.left && px<box.right &&
                    py>=box.top && py<box.bottom;
            }
            if(!insideOld)return false;
        }
        return true;
    }
    bool NoNewInkOutsideReference(const SubtitleBoxObservation& current) const
    {
        if(!m_inkReference.ink || !current.ink || !m_inkReference.text.detected)return false;
        SubtitleBoxRect extension;
        return !GatherNewInkExtension(*current.ink,extension);
    }
    struct ExpansionEvidence {
        std::shared_ptr<const SubtitleInkSnapshot> ink;
        SubtitleBoxRect bounds;
    };
    bool ExtensionInkComponentsMatch(const SubtitleInkSnapshot& expected,
        const SubtitleInkSnapshot& current,const SubtitleBoxRect& bounds) const
    {
        if(expected.width!=current.width || expected.height!=current.height ||
            expected.step<=0 || expected.step!=current.step ||
            expected.sourceRows.size()!=size_t(expected.height) ||
            current.sourceRows.size()!=size_t(current.height))return false;
        const int left=(std::max)(0,bounds.left/expected.step);
        const int right=(std::min)(expected.width,(bounds.right+expected.step-1)/expected.step);
        const auto first=std::lower_bound(expected.sourceRows.begin(),expected.sourceRows.end(),bounds.top);
        const auto last=std::lower_bound(expected.sourceRows.begin(),expected.sourceRows.end(),bounds.bottom);
        const int top=int(first-expected.sourceRows.begin());
        const int bottom=int(last-expected.sourceRows.begin());
        if(left>=right || top>=bottom || bottom>expected.height)return false;
        const int roiWidth=right-left,roiHeight=bottom-top;
        std::vector<uint8_t> visited(size_t(roiWidth)*roiHeight,0);
        std::vector<int> currentRows(size_t(roiHeight),-1),pending;
        for(int y=top;y<bottom;++y) {
            const int sourceY=expected.sourceRows[size_t(y)];
            const auto row=std::lower_bound(current.sourceRows.begin(),current.sourceRows.end(),sourceY);
            if(row!=current.sourceRows.end() && *row==sourceY)
                currentRows[size_t(y-top)]=int(row-current.sourceRows.begin());
        }
        for(int y=top;y<bottom;++y)for(int x=left;x<right;++x) {
            if(!expected.Get(x,y))continue;
            const size_t start=size_t(y-top)*roiWidth+(x-left);
            if(visited[start])continue;
            visited[start]=1;pending.clear();pending.push_back(int(start));
            unsigned pixels=0,available=0,covered=0;
            for(size_t at=0;at<pending.size();++at) {
                const int index=pending[at],cx=left+index%roiWidth,cy=top+index/roiWidth;
                ++pixels;
                const int currentY=currentRows[size_t(cy-top)];
                if(currentY>=0) {
                    ++available;
                    covered+=current.Get(cx,currentY);
                }
                for(int dy=-1;dy<=1;++dy)for(int dx=-1;dx<=1;++dx) {
                    if(dx==0 && dy==0)continue;
                    const int nx=cx+dx,ny=cy+dy;
                    if(nx<left || nx>=right || ny<top || ny>=bottom ||
                        !expected.Get(nx,ny))continue;
                    const size_t next=size_t(ny-top)*roiWidth+(nx-left);
                    if(!visited[next]) {visited[next]=1;pending.push_back(int(next));}
                }
            }
            // A removed glyph must not hide inside the global line coverage.
            // Tiny isolated fragments are ignored; accepted extension
            // components already contain at least four raw-ink pixels.
            if(pixels>=4 && available>=4 && covered*100<available*85)return false;
        }
        return true;
    }
    bool SameExtensionInk(const std::shared_ptr<const SubtitleInkSnapshot>& reference,
        const std::shared_ptr<const SubtitleInkSnapshot>& current,const SubtitleBoxRect& bounds,
        unsigned minimumCoverageBasisPoints=8500) const
    {
        if(!reference || !current || !bounds.Valid() || reference->width!=current->width ||
            reference->height!=current->height || reference->step!=current->step ||
            reference->step<=0 || reference->sourceRows.size()!=size_t(reference->height) ||
            current->sourceRows.size()!=size_t(current->height)) return false;
        const auto novel=BuildNovelExtensionInk(*current,bounds);
        if(!novel) return false;
        const int left=(std::max)(0,bounds.left/reference->step);
        const int right=(std::min)(reference->width,(bounds.right+reference->step-1)/reference->step);
        unsigned owned=0,covered=0,different=0,total=0;
        for(int y=0;y<reference->height;++y) {
            const int sourceY=reference->sourceRows[size_t(y)];
            if(sourceY<bounds.top || sourceY>=bounds.bottom) continue;
            const auto rowIt=std::lower_bound(current->sourceRows.begin(),current->sourceRows.end(),sourceY);
            if(rowIt==current->sourceRows.end() || *rowIt!=sourceY) continue;
            const int row=int(rowIt-current->sourceRows.begin());
            for(int x=left;x<right;++x) {
                const bool before=reference->Get(x,y),after=novel->Get(x,row);
                owned+=before;covered+=before&&after;different+=before!=after;total+=before||after;
            }
        }
        return owned>=6 && covered*10000>=owned*minimumCoverageBasisPoints && total>0 && different*100<=total*20 &&
            ExtensionInkComponentsMatch(*reference,*novel,bounds);
    }
    bool ExtensionInkIsCompatibleSubset(const std::shared_ptr<const SubtitleInkSnapshot>& expected,
        const std::shared_ptr<const SubtitleInkSnapshot>& current,const SubtitleBoxRect& bounds) const
    {
        if(!expected || !current || !m_inkReference.ink || !bounds.Valid() ||
            expected->width!=current->width || expected->height!=current->height ||
            expected->step!=current->step || expected->step<=0 ||
            expected->sourceRows.size()!=size_t(expected->height) ||
            current->sourceRows.size()!=size_t(current->height) ||
            m_inkReference.ink->sourceRows.size()!=size_t(expected->height))return false;
        const int left=(std::max)(0,bounds.left/current->step);
        const int right=(std::min)(current->width,(bounds.right+current->step-1)/current->step);
        for(int y=0;y<current->height;++y) {
            const int sourceY=current->sourceRows[size_t(y)];
            if(sourceY<bounds.top || sourceY>=bounds.bottom)continue;
            const auto baseRow=std::lower_bound(m_inkReference.ink->sourceRows.begin(),
                m_inkReference.ink->sourceRows.end(),sourceY);
            const auto expectedRow=std::lower_bound(expected->sourceRows.begin(),
                expected->sourceRows.end(),sourceY);
            if(baseRow==m_inkReference.ink->sourceRows.end() || *baseRow!=sourceY ||
                expectedRow==expected->sourceRows.end() || *expectedRow!=sourceY)continue;
            const int oldY=int(baseRow-m_inkReference.ink->sourceRows.begin());
            const int knownY=int(expectedRow-expected->sourceRows.begin());
            for(int x=left;x<right;++x) {
                const int sourceX=x*current->step;
                bool inAcquiredLine=false;
                for(int line=0;line<m_inkReference.text.lineCount && line<3;++line) {
                    const auto& lineBounds=m_inkReference.text.lineBounds[line];
                    if(lineBounds.Valid() && sourceX>=lineBounds.left && sourceX<lineBounds.right &&
                        sourceY>=lineBounds.top && sourceY<lineBounds.bottom) {
                        inAcquiredLine=true;break;
                    }
                }
                if(inAcquiredLine || m_inkReference.ink->Get(x,oldY) || !current->Get(x,y))continue;
                // A one-frame dropout may remove learned pixels, but it may
                // not introduce any glyph strokes outside the accepted mask.
                if(!expected->Get(x,knownY))return false;
            }
        }
        return true;
    }
    bool ExpansionStillVisible(const SubtitleBoxPreview& preview) const
    {
        for(const auto& evidence:m_expansionEvidence) {
            if(SameExtensionInk(evidence.ink,preview.current.ink,evidence.bounds))continue;
            // Permit a one-frame mask dropout when no conflicting replacement
            // strokes are present and the immediately following source frame
            // restores the acquired glyphs. Changed glyphs must take precedence.
            if(preview.current.ink &&
                !ExtensionInkIsCompatibleSubset(evidence.ink,preview.current.ink,evidence.bounds))return false;
            if(!SameExtensionInkInFollowing(preview,evidence))return false;
        }
        return true;
    }
    std::shared_ptr<SubtitleInkSnapshot> BuildNovelExtensionInk(
        const SubtitleInkSnapshot& source,const SubtitleBoxRect& bounds) const
    {
        if(source.width<=0 || source.height<=0 || source.step<=0) return {};
        const size_t words=(size_t(source.width)*source.height+63)/64;
        if(source.rawInk.size()!=words) return {};
        if(!m_inkReference.ink || !bounds.Valid() || source.width!=m_inkReference.ink->width ||
            source.height!=m_inkReference.ink->height || source.step!=m_inkReference.ink->step ||
            source.sourceRows.size()!=size_t(source.height) ||
            m_inkReference.ink->sourceRows.size()!=size_t(source.height)) return {};
        auto novel=std::make_shared<SubtitleInkSnapshot>(source);
        std::fill(novel->rawInk.begin(),novel->rawInk.end(),0);
        novel->ownedInk.assign(words,0);
        const int left=(std::max)(0,bounds.left/source.step);
        const int right=(std::min)(source.width,(bounds.right+source.step-1)/source.step);
        auto insideAcquiredLine=[&](int x,int sourceY) {
            const int sourceX=x*source.step;
            for(int line=0;line<m_inkReference.text.lineCount && line<3;++line) {
                const auto& lineBounds=m_inkReference.text.lineBounds[line];
                if(lineBounds.Valid() && sourceX>=lineBounds.left && sourceX<lineBounds.right &&
                    sourceY>=lineBounds.top && sourceY<lineBounds.bottom)return true;
            }
            return false;
        };
        unsigned count=0;
        for(int y=0;y<source.height;++y) {
            const int sourceY=source.sourceRows[size_t(y)];
            if(sourceY<bounds.top || sourceY>=bounds.bottom) continue;
            const auto oldRow=std::lower_bound(m_inkReference.ink->sourceRows.begin(),
                m_inkReference.ink->sourceRows.end(),sourceY);
            if(oldRow==m_inkReference.ink->sourceRows.end() || *oldRow!=sourceY) continue;
            const int oldY=int(oldRow-m_inkReference.ink->sourceRows.begin());
            for(int x=left;x<right;++x) if(source.Get(x,y) &&
                !m_inkReference.ink->Get(x,oldY) && !insideAcquiredLine(x,sourceY)) {
                const size_t bit=size_t(y)*source.width+x;
                novel->rawInk[bit/64]|=uint64_t{1}<<(bit%64);
                novel->ownedInk[bit/64]|=uint64_t{1}<<(bit%64);++count;
            }
        }
        return count>=6 ? novel : std::shared_ptr<SubtitleInkSnapshot>{};
    }
    bool SameExtensionInkInFollowing(const SubtitleBoxPreview& preview,
        const ExpansionEvidence& evidence) const
    {
        if(!preview.futureAvailable || !preview.followingCount) return false;
        const auto& next=preview.following[0];
        return next.analyzed && !next.discontinuity && !next.text.workLimit && next.ink &&
            SubtitleBoxLookahead::NextIndependentAnalysis(preview.current,next) &&
            SubtitleBoxLookahead::SameContext(m_reference,next) &&
            SameExtensionInk(evidence.ink,next.ink,evidence.bounds);
    }
    void CaptureExtensionInk(const SubtitleBoxObservation& source,const SubtitleBoxRect& bounds)
    {
        if(!source.ink)return;
        auto captured=BuildNovelExtensionInk(*source.ink,bounds);
        if(!captured)return;
        for(auto& evidence:m_expansionEvidence) {
            if(!evidence.ink || evidence.ink->width!=captured->width ||
                evidence.ink->height!=captured->height || evidence.ink->step!=captured->step ||
                evidence.ink->sourceRows!=captured->sourceRows ||
                evidence.ink->rawInk.size()!=captured->rawInk.size() ||
                evidence.ink->ownedInk.size()!=captured->ownedInk.size())continue;
            for(size_t i=0;i<captured->rawInk.size();++i) {
                captured->rawInk[i]|=evidence.ink->rawInk[i];
                captured->ownedInk[i]|=evidence.ink->ownedInk[i];
            }
            const SubtitleBoxRect accumulatedBounds{
                (std::min)(evidence.bounds.left,bounds.left),
                (std::min)(evidence.bounds.top,bounds.top),
                (std::max)(evidence.bounds.right,bounds.right),
                (std::max)(evidence.bounds.bottom,bounds.bottom)};
            evidence={std::move(captured),accumulatedBounds};
            return;
        }
        m_expansionEvidence.push_back({std::move(captured),bounds});
    }
    bool FindConfirmedInkExtension(const SubtitleBoxPreview& preview,
        const SubtitleBoxRect& now,SubtitleBoxRect& extension) const
    {
        extension={};
        if(!m_inkReference.ink || !preview.futureAvailable || preview.followingCount==0 ||
            !preview.current.ink || !now.Valid()) return false;
        const auto& next=preview.following[0];
        if(!next.analyzed || next.discontinuity || next.text.workLimit || !next.ink ||
            !SubtitleBoxLookahead::NextIndependentAnalysis(preview.current,next) ||
            !SubtitleBoxLookahead::SameContext(m_reference,next) ||
            !SubtitleBoxLookahead::SameInkAtReference(m_inkReference,next)) return false;
        SubtitleBoxRect later;
        if(!GatherNewInkExtension(*next.ink,later)) return false;
        const int tolerance=(std::max)(4,preview.current.height/180);
        if(std::abs(now.left-later.left)>tolerance || std::abs(now.top-later.top)>tolerance ||
            std::abs(now.right-later.right)>tolerance || std::abs(now.bottom-later.bottom)>tolerance)
            return false;
        auto candidate=BuildNovelExtensionInk(*preview.current.ink,now);
        if(!candidate || !SameExtensionInk(candidate,next.ink,now)) return false;
        // A new vertical row can be a bright scene edge above or below a
        // correctly measured subtitle. Require the entire configured
        // lookahead horizon and fixed-pixel agreement before letting it grow
        // the presentation envelope. Horizontal word extensions retain the
        // two-frame fast path because they stay on an acquired baseline.
        const bool addsRow=now.top<m_inkReference.text.bounds.top ||
            now.bottom>m_inkReference.text.bounds.bottom;
        if(addsRow) {
            if(preview.followingCount<3)return false;
            SubtitleBoxRect expected=now;
            for(unsigned i=0;i<3;++i) {
                const auto& observed=preview.following[i];
                if(!observed.analyzed || observed.discontinuity || observed.text.workLimit || !observed.ink ||
                    observed.analysisStride!=preview.current.analysisStride ||
                    observed.identity.acceptedSequence!=preview.current.identity.acceptedSequence+(i+1)*preview.current.analysisStride ||
                    !SubtitleBoxLookahead::SameContext(m_reference,observed))return false;
                for(int line=0;line<m_inkReference.text.lineCount && line<3;++line)
                    if(!SubtitleBoxLookahead::OwnedLinePixelsVisible(m_inkReference,line,observed))return false;
                SubtitleBoxRect laterRow;
                if(!GatherNewInkExtension(*observed.ink,laterRow) ||
                    std::abs(expected.left-laterRow.left)>2 || std::abs(expected.top-laterRow.top)>2 ||
                    std::abs(expected.right-laterRow.right)>2 || std::abs(expected.bottom-laterRow.bottom)>2 ||
                    !SameExtensionInk(candidate,observed.ink,now,9750))return false;
            }
        }
        extension=now;
        return true;
    }
    bool CanBridge(const SubtitleBoxPreview& preview) const
    {
        if (!m_hasPrevious || !m_result.detected || m_bridgedFrames>=2 ||
            !preview.futureAvailable || preview.current.discontinuity ||
            !ExpansionStillVisible(preview) ||
            (m_expansionEvidence.empty() && !NoNewInkOutsideReference(preview.current)) ||
            m_previous.policyGeneration!=preview.policyGeneration ||
            m_previous.continuityGeneration!=preview.continuityGeneration ||
            preview.current.identity.acceptedSequence!=m_previous.current.identity.acceptedSequence+1 ||
            m_inkReference.text.lineCount!=m_result.lineCount ||
            !SubtitleBoxLookahead::SameContext(m_reference,preview.current) ||
            !SubtitleBoxLookahead::SameInkAtReference(m_inkReference,preview.current)) return false;
        const auto* prior=&preview.current;
        const unsigned available=(std::min)(preview.followingCount,2-m_bridgedFrames);
        for (unsigned i=0;i<available;++i)
        {
            const auto& next=preview.following[i];
            if (!next.analyzed || next.discontinuity || next.text.workLimit ||
                next.identity.acceptedSequence!=prior->identity.acceptedSequence+1 ||
                !SubtitleBoxLookahead::SameContext(m_reference,next) ||
                !SubtitleBoxLookahead::SameInkAtReference(m_inkReference,next) ||
                !ExpansionInkMatches(next.ink)) return false;
            if (next.text.lineCount==m_result.lineCount &&
                SubtitleBoxLookahead::SameCue(m_reference,next) &&
                SubtitleBoxLookahead::ContainsCurrentInk(m_result.bounds,next.text)) return true;
            prior=&next;
        }
        return false;
    }
    bool ExpansionInkMatches(const std::shared_ptr<const SubtitleInkSnapshot>& current) const
    {
        for(const auto& evidence:m_expansionEvidence)
            if(!SameExtensionInk(evidence.ink,current,evidence.bounds))return false;
        return true;
    }
    SubtitleBoxPreview m_previous;
    std::shared_ptr<const SubtitleInkSnapshot> m_rawCurrentInk;
    std::array<std::shared_ptr<const SubtitleInkSnapshot>,
        std::tuple_size<decltype(SubtitleBoxPreview::following)>::value> m_rawFollowingInk;
    void RememberRawInk(const SubtitleBoxPreview& raw) {
        m_rawCurrentInk=raw.current.ink;
        for(size_t i=0;i<m_rawFollowingInk.size();++i)
            m_rawFollowingInk[i]=i<raw.followingCount?raw.following[i].ink:nullptr;
    }
    SubtitleBoxObservation m_reference, m_inkReference;
    std::vector<ExpansionEvidence> m_expansionEvidence;
    unsigned m_bridgedFrames = 0;
    double m_diagnosticWeakMs=0;
    bool m_usedWorkerTracking=false;
    SubtitleBoxLookahead::InkMatchDiagnostics m_inkDiagnostic;
    const char* m_decisionReason = "reset";
    uint32_t m_templateDecisionFlags=0;
    bool m_currentExtractionRefreshed=false,m_currentExtractionUnavailable=false;
    double m_weakTemplateMilliseconds = 0.0;
    bool m_weakTemplateExhausted = false;
    SubtitleBoxResult m_result;
    SubtitleBoxResult m_handoffResult;
    unsigned m_handoffSources=0;
    bool m_handoffActive=false;
    double m_handoffMilliseconds=0;
    const char* m_handoffReason="reset";
    SubtitleBoxLookahead::CurrentOwnedContractionProof m_handoffProof;
    SubtitleBarTrackingReference m_barTrackingReference;
    uint64_t m_nextCue = 0;
    bool m_hasPrevious = false;
};

// Transition-only diagnostics. Suspected flashes are evidence, not an assertion
// that the source subtitle never disappeared. No retained pixels are rendered.
class SubtitleStabilityTelemetry {
public:
    struct Event {
        bool changed=false, detectorLost=false, detectorRegained=false;
        bool outputLost=false, outputRegained=false, suspectedFlash=false;
        bool holdStarted=false, holdEnded=false, cueChanged=false;
        double gapMs=0;
        uint64_t losses=0, flashes=0;
    };
    void Reset() { *this=SubtitleStabilityTelemetry{}; }
    Event Observe(const SubtitleBoxObservation& current,const SubtitleBoxResult& result,
        bool visible,double frameMs) {
        Event event;
        if(m_hasPrevious && SameAnalysisFrameIdentity(m_previous.identity,current.identity))return event;
        if(m_hasPrevious && (current.discontinuity ||
            current.identity.acceptedSequence!=m_previous.identity.acceptedSequence+1 ||
            m_previous.identity.transportGeneration!=current.identity.transportGeneration ||
            m_previous.identity.sourceFormatGeneration!=current.identity.sourceFormatGeneration ||
            m_previous.identity.analysisDomainKey!=current.identity.analysisDomainKey ||
            m_previous.identity.viewportGeneration!=current.identity.viewportGeneration ||
            m_previous.identity.rendererGeneration!=current.identity.rendererGeneration ||
            m_previous.policyGeneration!=current.policyGeneration ||
            m_previous.continuityGeneration!=current.continuityGeneration)) Reset();
        frameMs=std::isfinite(frameMs) && frameMs>0 ? frameMs : 1000.0/60.0;
        const bool observed=current.text.detected;
        if(m_hasPrevious) {
            event.detectorLost=m_observed && !observed;
            event.detectorRegained=!m_observed && observed;
            event.outputLost=m_visible && !visible;
            event.outputRegained=!m_visible && visible;
            event.holdStarted=!m_held && result.held;
            event.holdEnded=m_held && !result.held;
            event.cueChanged=m_visible && visible && m_cue!=result.cue;
        }
        if(!visible && m_lastVisible.text.detected)m_gapMs+=frameMs;
        if(event.outputLost)++m_losses;
        if(event.outputRegained) {
            auto accepted=current;accepted.text=result;
            event.gapMs=m_gapMs;
            event.suspectedFlash=m_gapMs>0 && m_gapMs<=500.0 &&
                SubtitleBoxLookahead::SameCue(m_lastVisible,accepted);
            if(event.suspectedFlash)++m_flashes;
        }
        if(visible) {
            m_lastVisible=current;m_lastVisible.text=result;m_lastVisible.ink.reset();m_gapMs=0;
        } else if(m_gapMs>500.0) m_lastVisible={};
        event.changed=(!m_hasPrevious && (observed || visible)) || event.detectorLost || event.detectorRegained ||
            event.outputLost || event.outputRegained || event.holdStarted || event.holdEnded || event.cueChanged ||
            m_previous.pendingRefresh!=current.pendingRefresh || m_confirmationPending!=result.confirmationPending;
        event.losses=m_losses;event.flashes=m_flashes;
        m_previous=current;m_previous.ink.reset();m_hasPrevious=true;
        m_observed=observed;m_visible=visible;m_held=result.held;m_cue=result.cue;
        m_confirmationPending=result.confirmationPending;
        return event;
    }
private:
    SubtitleBoxObservation m_previous,m_lastVisible;
    bool m_hasPrevious=false,m_observed=false,m_visible=false,m_held=false,m_confirmationPending=false;
    uint64_t m_cue=0,m_losses=0,m_flashes=0;
    double m_gapMs=0;
};
