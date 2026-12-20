#pragma once
#include <SubtitleCueContinuation.h>
#include <SubtitleBackingLip.h>

// A late asynchronous result is not negative subtitle evidence. Bridge only a
// bounded delay, with fresh bar proof and unchanged native pixels in every
// accepted glyph rectangle. No OCR, spatial search, wait or GPU readback here.
class SubtitlePendingMeasurementGuard {
public:
    enum ContextMismatch : uint32_t {
        ContextDiscontinuity=1u<<0, ContextSource=1u<<1,
        ContextDimensions=1u<<2, ContextTransport=1u<<3,
        ContextFormat=1u<<4, ContextDomain=1u<<5,
        ContextViewport=1u<<6, ContextRenderer=1u<<7,
        ContextNearBar=1u<<8, ContextScript=1u<<9,
        ContextPolicy=1u<<10, ContextContinuity=1u<<11, ContextOptimization=1u<<12
    };
    struct Diagnostics {
        uint32_t contextMismatch=0;
        size_t glyphSamplesChecked=0;
        int glyphMismatchX=-1, glyphMismatchY=-1;
        bool sharedPictureMatches=false, sharedPictureCurrent=false;
        bool barsAvailable=false, topRevalidated=false, bottomRevalidated=false;
        bool backlogReassociated=false;
        int expectedTop=0, expectedBottom=0, measuredTop=0, measuredBottom=0;
    };
    void Reset() { ClearReference();m_diagnostics={};
        m_certifiedSeed={};m_certifiedPolicy=m_certifiedContinuity=0;m_consumedCertificate={}; }
    bool HasSamples() const {return !m_samples.empty();}
    const char* DecisionReason() const { return m_reason; }
    const Diagnostics& DecisionDiagnostics() const { return m_diagnostics; }
    // Only accepted extraction may seed the late-worker fallback. A held cue
    // can be more complete than either current grouping or lookahead pruning;
    // never turn those partial measurements into a smaller replacement cue.
    bool RememberAccepted(const SubtitleBoxPreview& preview,const SubtitleBoxResult& accepted,
        const AnalysisLumaSource& source,double frameMs,int holdMs,
        const SubtitleAcceptedCueSeedCertificate* existingCueCertificate=nullptr) {
        const auto contains=[](const SubtitleBoxRect& outer,const SubtitleBoxRect& inner) {
            return outer.Valid() && inner.Valid() && outer.left<=inner.left &&
                outer.top<=inner.top && outer.right>=inner.right && outer.bottom>=inner.bottom;
        };
        const auto covers=[&](const SubtitleBoxResult& measured) {
            if(!measured.detected || measured.workLimit || measured.lineCount<accepted.lineCount ||
                measured.lineCount>3)return false;
            for(int line=0;line<accepted.lineCount;++line) {
                const auto& glyph=accepted.lineBounds[line];bool found=false;
                for(int other=0;other<measured.lineCount;++other)
                    found|=contains(measured.lineBounds[other],glyph);
                if(!found)return false;
            }
            const auto& oldCard=accepted.capturePanelMeasured?accepted.capturePanel:accepted.sourcePanel;
            const auto& newCard=measured.capturePanelMeasured?measured.capturePanel:measured.sourcePanel;
            return !oldCard.Valid() || contains(newCard,oldCard);
        };
        // A completed independent scan may restore an ALREADY acquired cue
        // after backlog retirement even though Resolve has no future rows yet.
        // Only the tracker's exact current-cue certificate can replace that
        // future grouping vote; raw current extraction must still cover all rows.
        const auto& current=preview.current;
        const bool independentCurrentCue=current.independentBarAnalysis && !current.analysisRefresh &&
            !current.barTrackingAuthority && !current.currentAnchorUsesTrackedEdge &&
            current.barEvidence.available && !current.barEvidence.topRevalidatedAtReference &&
            !current.barEvidence.topRevalidatedNearby && !current.barEvidence.bottomRevalidatedAtReference &&
            !current.barEvidence.bottomRevalidatedNearby && !current.barEvidence.captionBackedTop &&
            !current.barEvidence.captionBackedBottom &&
            current.pictureTop==current.barEvidence.top && current.pictureBottom==current.barEvidence.bottom &&
            current.ink && current.ink->rawEvidenceComplete &&
            !current.text.held && !accepted.held && !accepted.revised;
        const bool certifiedExistingCue=independentCurrentCue && existingCueCertificate &&
            existingCueCertificate->Matches(preview,accepted);
        const bool consumedCertificate=independentCurrentCue && m_consumedCertificate.Matches(preview,accepted);
        const bool resolvedCovers=covers(preview.text);
        const bool localBarSeed=SubtitleBoxLookahead::CanSeedSharedLocalBarGlyphs(current);
        if(!preview.available || !preview.current.analyzed || preview.current.pendingRefresh ||
            preview.current.discontinuity ||
            (!localBarSeed && (preview.current.glyphLocalTop || preview.current.glyphLocalBottom || !preview.current.barAuthority)) ||
            !source.IsValid() || source.width!=preview.current.width || source.height!=preview.current.height ||
            !accepted.detected || accepted.confirmationPending || accepted.workLimit || accepted.lineCount<1 || accepted.lineCount>3 ||
            !covers(preview.current.text) || (!resolvedCovers && !certifiedExistingCue && !consumedCertificate)) {
            return Reject("accepted-seed-incomplete");
        }
        if(!resolvedCovers && consumedCertificate) {
            // The tracker intentionally exports no new certificate on a repeated
            // presentation. Preserve the exact prior seed without renewing time.
            m_reason="accepted-certificate-already-consumed";return false;
        }
        const auto& old=m_certifiedSeed;const auto& now=current.identity;
        if(!resolvedCovers && certifiedExistingCue && old.acceptedSequence &&
            old.transportGeneration==now.transportGeneration && old.sourceFormatGeneration==now.sourceFormatGeneration &&
            old.analysisDomainKey==now.analysisDomainKey && old.viewportGeneration==now.viewportGeneration &&
            old.rendererGeneration==now.rendererGeneration && m_certifiedPolicy==preview.policyGeneration &&
            m_certifiedContinuity==preview.continuityGeneration && now.acceptedSequence<=old.acceptedSequence) {
            // Replaying the same exported certificate cannot renew the lease.
            m_reason="accepted-certificate-already-consumed";return false;
        }
        m_diagnostics={};
        Seed(preview,accepted,source,accepted);
        if(!m_samples.empty() && !resolvedCovers && certifiedExistingCue) {
            m_certifiedSeed=now;m_certifiedPolicy=preview.policyGeneration;
            m_certifiedContinuity=preview.continuityGeneration;
            m_consumedCertificate=*existingCueCertificate;
            m_reason="accepted-existing-cue-certified";
        }
        return !m_samples.empty();
    }
    bool Resolve(SubtitleBoxPreview& preview,const AnalysisLumaSource& source,
        double frameMs,int holdMs,
        const ActivePictureFrameIdentity* backlogTemplateIdentity=nullptr,
        bool backlogRetirementOnly=false) {
        m_diagnostics={};
        if(preview.available) {
            Seed(preview,preview.current.text,source,preview.text);
            return false;
        }
        auto key=preview.current;
        if(!key.analyzed)SubtitleBoxLookahead::BindNativeGeometryHint(key);
        const auto& old=m_reference.current;
        const auto& a=m_last;const auto& b=key.identity;
        frameMs=std::isfinite(frameMs)&&frameMs>0?frameMs:1000.0/60;
        if(m_samples.empty())return Reject("no-accepted-seed");
        // Presentation may skip captured frames under load. Current native
        // pixels still prove the fixed accepted cue, but spend the full source
        // time gap and never permit repeats, backwards frames or epoch changes.
        if(b.acceptedSequence<=a.acceptedSequence)return Reject("non-forward-source");
        const double elapsedMs=frameMs*double(b.acceptedSequence-a.acceptedSequence);
        if(m_elapsed+elapsedMs>(std::max)(0,(std::min)(1000,holdMs)))return Reject("pending-budget-expired");
        uint32_t context=0;
        if(key.discontinuity)context|=ContextDiscontinuity;
        if(!source.IsValid())context|=ContextSource;
        if(source.width!=key.width || source.height!=key.height ||
            key.width!=old.width || key.height!=old.height)context|=ContextDimensions;
        if(a.transportGeneration!=b.transportGeneration)context|=ContextTransport;
        if(a.sourceFormatGeneration!=b.sourceFormatGeneration)context|=ContextFormat;
        if(a.analysisDomainKey!=b.analysisDomainKey)context|=ContextDomain;
        if(a.viewportGeneration!=b.viewportGeneration)context|=ContextViewport;
        if(a.rendererGeneration!=b.rendererGeneration)context|=ContextRenderer;
        if(key.nearBarDistance!=old.nearBarDistance)context|=ContextNearBar;
        if(key.scriptHint!=old.scriptHint)context|=ContextScript;
        if(key.optimizationMode!=old.optimizationMode)context|=ContextOptimization;
        if(key.policyGeneration!=old.policyGeneration ||
            preview.policyGeneration!=key.policyGeneration)context|=ContextPolicy;
        if(key.continuityGeneration!=old.continuityGeneration ||
            preview.continuityGeneration!=key.continuityGeneration)context|=ContextContinuity;
        m_diagnostics.contextMismatch=context;
        // The timeline witness authorizes only this queue-only continuity
        // change. It is tied to the last pixel-validated source, which advances
        // on pending frames; the original seed and its lease age do not renew.
        const uint64_t sourceGap=b.acceptedSequence-a.acceptedSequence;
        const bool backlogReassociation=context==ContextContinuity &&
            backlogRetirementOnly && backlogTemplateIdentity &&
            SameAnalysisFrameIdentity(a,*backlogTemplateIdentity) &&
            old.continuityGeneration && key.continuityGeneration &&
            preview.continuityGeneration==key.continuityGeneration &&
            key.continuityGeneration>old.continuityGeneration &&
            b.captureTimestamp>a.captureTimestamp &&
            (!(a.sourceFrameNumber || b.sourceFrameNumber) ||
                (a.sourceFrameNumber && b.sourceFrameNumber>a.sourceFrameNumber &&
                 b.sourceFrameNumber-a.sourceFrameNumber==sourceGap));
        if(context && !backlogReassociation)return Reject("pending-context-changed");
        const bool localReference=SubtitleBoxLookahead::CanSeedSharedLocalBarGlyphs(old);
        int currentLocalBlackFloor=1023;
        for(const auto& sample:m_samples) {
            AnalysisLumaSample now;
            ++m_diagnostics.glyphSamplesChecked;
            if(!source.Sample(sample.x,sample.y,now) ||
                std::abs(int(now.luma)-sample.value.luma)>8 ||
                std::abs(int(now.chromaU)-sample.value.chromaU)>8 ||
                std::abs(int(now.chromaV)-sample.value.chromaV)>8) {
                m_diagnostics.glyphMismatchX=sample.x;
                m_diagnostics.glyphMismatchY=sample.y;
                return Reject("current-pixels-changed");
            }
            if(localReference && now.luma<=96 && std::abs(int(now.chromaU)-512)<=48 &&
                std::abs(int(now.chromaV)-512)<=48)
                currentLocalBlackFloor=(std::min)(currentLocalBlackFloor,int(now.luma));
        }
        if(localReference && currentLocalBlackFloor>96)return Reject("current-local-backing-unavailable");
        SubtitleBarEvidence bars;
        bool pendingSharedBar=false;
        m_diagnostics.expectedTop=old.pictureTop;
        m_diagnostics.expectedBottom=old.pictureBottom;
        if(key.sharedPicture.required) {
            m_diagnostics.sharedPictureMatches=key.sharedPicture.Matches(old.sharedPicture);
            if ((key.sharedPicture.inspectionCandidate.discardedBottomOnly ||
                    old.sharedPicture.inspectionCandidate.discardedBottomOnly) &&
                !m_diagnostics.sharedPictureMatches)
                return Reject("held-crop-caption-context-changed");
            m_diagnostics.sharedPictureCurrent=SubtitleBoxLookahead::HasSharedNativeGeometry(key);
            const int tolerance=(std::max)(1,source.height/180);
            const auto& oldBounds=old.inspectionCandidateUsed?old.sharedPicture.inspectionCandidate.bounds:old.sharedPicture.bounds;
            const auto& nextBounds=key.inspectionCandidateUsed?key.sharedPicture.inspectionCandidate.bounds:key.sharedPicture.bounds;
            const bool stableHint=oldBounds.left==nextBounds.left && oldBounds.right==nextBounds.right &&
                oldBounds.rasterWidth==nextBounds.rasterWidth && oldBounds.rasterHeight==nextBounds.rasterHeight &&
                SubtitleBoxLookahead::HasSharedNativeGeometry(old) &&
                m_diagnostics.sharedPictureCurrent &&
                std::abs(old.pictureTop-key.pictureTop)<tolerance &&
                std::abs(old.pictureBottom-key.pictureBottom)<tolerance;
            if(!stableHint && (!m_diagnostics.sharedPictureMatches ||
                !key.sharedPicture.AvailableFor(key.identity,source.width,source.height)))
                return Reject("shared-picture-changed");
            const auto physical=localReference?SubtitleBarEvidence{}:ExtractSubtitleBarEvidence(source);
            if(stableHint) {
                auto pending=old;
                pending.identity=b;pending.sharedPicture=key.sharedPicture;
                pending.sharedNativeGeometry=true;pending.inspectionCandidateUsed=key.inspectionCandidateUsed;
                pending.pictureTop=key.pictureTop;pending.pictureBottom=key.pictureBottom;
                pending.policyGeneration=key.policyGeneration;pending.continuityGeneration=key.continuityGeneration;
                pending.pendingRefresh=true;pending.pendingBarGlyphsVerified=true;
                pending.pendingBarGlyphsLocal=localReference;
                if(localReference) {pending.independentBarAnalysis=false;pending.sharedNativePhysicalSupport=false;
                    pending.glyphLocalBlackFloor=currentLocalBlackFloor;}
                pending.discontinuity=false;pending.analysisRefresh=false;
                pending.barEvidence=physical;pending.barAuthority=physical.available;
                pending.barTrackingAuthority=false;pending.currentAnchorUsesTrackedEdge=false;
                pending.glyphSupportIdentity=b;pending.glyphSupportPolicy=key.policyGeneration;
                pending.glyphSupportContinuity=key.continuityGeneration;
                pending.glyphSupportTop=key.pictureTop;pending.glyphSupportBottom=key.pictureBottom;
                pendingSharedBar=SubtitleBoxLookahead::HasPendingSharedBarGlyphSupport(pending);
            }
            if(localReference && !pendingSharedBar)return Reject("pending-local-geometry-changed");
            if(pendingSharedBar)bars=physical;
            else {
                if(!m_diagnostics.sharedPictureMatches ||
                    !key.sharedPicture.AvailableFor(key.identity,source.width,source.height))
                    return Reject("shared-picture-changed");
                bars=ResolveCurrentSubtitleAnalysisBars(source,physical,
                    key.sharedPicture.bounds.top,key.sharedPicture.bounds.bottom,nullptr,nullptr,false);
                if(!bars.available || bars.topRevalidatedAtReference || bars.topRevalidatedNearby ||
                    bars.bottomRevalidatedAtReference || bars.bottomRevalidatedNearby ||
                    bars.top!=old.pictureTop || bars.bottom!=old.pictureBottom)
                    return Reject("current-bars-changed");
            }
            m_diagnostics.barsAvailable=bars.available;
            m_diagnostics.topRevalidated=bars.topRevalidatedAtReference;
            m_diagnostics.bottomRevalidated=bars.bottomRevalidatedAtReference;
            m_diagnostics.measuredTop=bars.top;m_diagnostics.measuredBottom=bars.bottom;
        } else {
            bars=ExtractSubtitleBarEvidence(source);
            m_diagnostics.barsAvailable=bars.available;
            m_diagnostics.topRevalidated=bars.topRevalidatedAtReference;
            m_diagnostics.bottomRevalidated=bars.bottomRevalidatedAtReference;
            m_diagnostics.measuredTop=bars.top;
            m_diagnostics.measuredBottom=bars.bottom;
            if(!bars.available || bars.top!=old.pictureTop || bars.bottom!=old.pictureBottom) return Reject("current-bars-changed");
        }
        m_elapsed+=elapsedMs;m_last=b;
        // Rebase only a validated backlog continuity change after unchanged
        // CURRENT glyphs and physical bars pass. Ordinary pending refreshes
        // preserve the accepted wrapper metadata, samples and elapsed time.
        if(backlogReassociation) {
            m_reference.current.continuityGeneration=key.continuityGeneration;
            m_reference.continuityGeneration=key.continuityGeneration;
        }
        preview=m_reference;preview.current.identity=b;preview.current.discontinuity=false;
        preview.current.sharedPicture=key.sharedPicture;
        preview.current.barEvidence=bars;preview.current.barTrackingAuthority=false;
        preview.current.currentAnchorUsesTrackedEdge=false;preview.current.hasBarTrackingReference=false;
        preview.current.analysisMs=0;preview.current.analysisRefresh=false;
        preview.current.pendingRefresh=true;
        preview.current.pendingBarGlyphsVerified=pendingSharedBar;
        preview.current.pendingBarGlyphsLocal=pendingSharedBar && localReference;
        if(pendingSharedBar) {
            preview.current.sharedNativeGeometry=true;
            preview.current.sharedNativePhysicalSupport=false;
            preview.current.inspectionCandidateUsed=key.inspectionCandidateUsed;
            preview.current.pictureTop=key.pictureTop;preview.current.pictureBottom=key.pictureBottom;
            preview.current.barAuthority=bars.available;preview.current.independentBarAnalysis=false;
            preview.current.glyphLocalTop=preview.current.glyphLocalBottom=false;
            if(!localReference)preview.current.glyphLocalVerifiedBounds={};
            else preview.current.glyphLocalBlackFloor=currentLocalBlackFloor;
            preview.current.glyphSupportIdentity=b;
            preview.current.glyphSupportPolicy=key.policyGeneration;
            preview.current.glyphSupportContinuity=key.continuityGeneration;
            preview.current.glyphSupportTop=key.pictureTop;preview.current.glyphSupportBottom=key.pictureBottom;
            preview.current.text.topSearchComplete=preview.current.text.bottomSearchComplete=false;
        }
        preview.current.incomingBarTrackingReference={};
        preview.current.subtitleArProof={};preview.current.subtitleArDarkness={};
        preview.current.barStripClearance={};
        preview.futureAvailable=false;preview.following=SubtitleBoxPreview::Empty().following;preview.followingCount=0;preview.matchingFrames=1;
        preview.currentLinesConfirmed=false;preview.newScanMs=0;preview.newScanFrames=0;
        m_diagnostics.backlogReassociated=backlogReassociation;
        m_reason=backlogReassociation ? "backlog-verified-current-pixels" : "verified-current-pixels";
        return true;
    }
private:
    bool Seed(const SubtitleBoxPreview& preview,const SubtitleBoxResult& accepted,
        const AnalysisLumaSource& source,const SubtitleBoxResult& resolved) {
        if(preview.current.pendingRefresh)return false; // A repeated presentation cannot renew the budget.
        m_reference=preview;
        m_reference.current.text=accepted;
        m_reference.text=resolved;
        const auto& key=m_reference.current;
        const bool localSeed=SubtitleBoxLookahead::CanSeedSharedLocalBarGlyphs(key);
        if(key.analyzed && (localSeed || (!key.glyphLocalTop && !key.glyphLocalBottom && key.barAuthority)) &&
            accepted.detected && !accepted.workLimit) {
            m_samples.clear();m_elapsed=0;m_last=key.identity;
            const int step=SubtitleBoxDetector::SamplingStep(source.width,source.height);
            if(localSeed) {
                const auto& roi=key.glyphLocalVerifiedBounds;
                if(!key.ink || key.ink->step!=step || key.ink->sourceRows.size()!=size_t(key.ink->height))
                    return Reject("seed-local-grid-unavailable");
                int priorY=-1;
                for(int y:key.ink->sourceRows) {
                    if(y<=priorY || y<0 || y>=source.height)return Reject("seed-local-grid-unavailable");
                    priorY=y;
                    if(y<roi.top || y>=roi.bottom)continue;
                    for(int x=((roi.left+step-1)/step)*step;x<roi.right;x+=step) {
                        AnalysisLumaSample value;
                        if(m_samples.size()>=32768 || !source.Sample(x,y,value))return Reject("seed-sample-unavailable");
                        m_samples.push_back({x,y,value});
                    }
                }
                if(m_samples.empty())return Reject("seed-local-grid-unavailable");
            } else for(int line=0;line<accepted.lineCount && line<3;++line) {
                const auto r=accepted.lineBounds[line];
                for(int y=(std::max)(0,r.top-step);y<(std::min)(source.height,r.bottom+step);y+=step)
                    for(int x=(std::max)(0,r.left-step);x<(std::min)(source.width,r.right+step);x+=step) {
                        AnalysisLumaSample value;
                        if(m_samples.size()>=32768 || !source.Sample(x,y,value)) return Reject("seed-sample-unavailable");
                        m_samples.push_back({x,y,value});
                    }
            }
            m_reason="accepted-seed";
        } else Reject("seed-not-detected");
        return !m_samples.empty();
    }
    void ClearReference() {
        m_reference=SubtitleBoxPreview::Empty();
        m_samples.clear();m_elapsed=0;m_last={};
    }
    bool Reject(const char* reason) {
        ClearReference();
        m_reason=reason;
        return false;
    }
    const char* m_reason="reset";
    Diagnostics m_diagnostics;
    struct Sample { int x,y;AnalysisLumaSample value; };
    SubtitleBoxPreview m_reference;
    SubtitleAcceptedCueSeedCertificate m_consumedCertificate;
    ActivePictureFrameIdentity m_last,m_certifiedSeed;
    uint64_t m_certifiedPolicy=0,m_certifiedContinuity=0;
    std::vector<Sample> m_samples;
    double m_elapsed=0;
};

// Stored with the exact completed observation. A detector cue number is
// local to the worker. Actual acceptance, geometry and epoch are checked
// again by the renderer before any freshly measured spans can be used.
struct WorkerSubtitleBacking {
    CurrentSubtitleBackingLipProof lip;
    SubtitleBoxResult glyphs;
    static const CurrentSubtitleBackingLipProof& Select(const SubtitleBoxPreview& preview,
        const SubtitleBoxResult& accepted,const ActivePictureFrameIdentity& identity,
        uint64_t policy,uint64_t continuity,const SubtitleCueContinuation* continuation) {
        static const auto unavailable=[] {
            CurrentSubtitleBackingLipProof r;r.reason="lip-worker-proof-unavailable";return r;
        }();
        const auto& c=preview.current;
        const auto& proof=c.workerBacking;
        if(!proof || !preview.available || !c.analyzed || c.discontinuity ||
            !SameAnalysisFrameIdentity(identity,c.identity) ||
            !SameAnalysisFrameIdentity(identity,proof->lip.identity) ||
            policy!=preview.policyGeneration || policy!=c.policyGeneration || policy!=proof->lip.policyGeneration ||
            continuity!=preview.continuityGeneration || continuity!=c.continuityGeneration ||
            continuity!=proof->lip.continuityGeneration || !accepted.cue || !accepted.observations ||
            accepted.revised || accepted.workLimit || accepted.confirmationPending ||
            !accepted.nearBarEligibilityMeasured || !accepted.nearBarEligible ||
            (accepted.held && !HasExactCurrentLocalGlyphContinuationForLip(
                continuation,preview,accepted,identity,policy,continuity)))return unavailable;
        auto current=accepted;current.held=false;
        if(!SameFreshSubtitleGlyphs(current,c.text,0) ||
            !SameFreshSubtitleGlyphs(current,proof->glyphs,0))return unavailable;
        // Application checks containment against BOTH native and final
        // composition bounds. Never enlarge or clip this into a new proof.
        return proof->lip;
    }
};

// Owned by the single measurement worker. These objects nominate geometry,
// never grant acceptance. No native frame storage escapes the submitted job.
class SubtitleWorkerPresentation {
public:
    struct Early {
        ActivePictureFrameIdentity previous;
        SubtitleBoxObservation current;
        double elapsedMs=0;
    };
    std::shared_ptr<const Early> Before(const AnalysisLumaSource& source,
        const SubtitleBoxObservation& key,double frameMs) {
        if(!m_pending.HasSamples() || key.discontinuity ||
            (key.analysisStride!=1 && !(key.analysisStride==2 && key.cadenceSkipped)) ||
            key.analysisStride!=m_stride ||
            key.sharedPicture.inspectionCandidate.valid ||
            !std::isfinite(frameMs) || frameMs<=0 || frameMs>1000 ||
            !Adjacent(m_seed,key) || !key.sharedPicture.AvailableFor(key.identity,key.width,key.height))
            return {};
        auto& p=Preview(key);
        p.available=false;
        // Only one independently measured predecessor may nominate the next
        // bar. No panel, cleanup, lookahead vote or AR evidence is transferable.
        if(!m_pending.Resolve(p,source,frameMs,1000) ||
            !SubtitleBoxLookahead::HasPendingSharedBarGlyphSupport(p.current))return {};
        auto proof=std::make_shared<Early>();
        proof->previous=m_seed;proof->elapsedMs=frameMs;
        auto& c=proof->current;
        const auto& checked=p.current;
        c=key;
        c.analyzed=c.pendingRefresh=c.pendingBarGlyphsVerified=true;
        c.cadenceSkipped=false; // A bounded check ran. This is never a fresh vote.
        c.pendingBarGlyphsLocal=checked.pendingBarGlyphsLocal;
        c.pictureTop=checked.pictureTop;c.pictureBottom=checked.pictureBottom;c.sharedNativeGeometry=true;
        c.barEvidence=checked.barEvidence;c.barAuthority=checked.barAuthority;
        c.glyphSupportIdentity=key.identity;c.glyphSupportPolicy=key.policyGeneration;
        c.glyphSupportContinuity=key.continuityGeneration;
        c.glyphSupportTop=c.pictureTop;c.glyphSupportBottom=c.pictureBottom;
        c.glyphLocalVerifiedBounds=checked.glyphLocalVerifiedBounds;
        c.glyphLocalBlackFloor=checked.glyphLocalBlackFloor;
        c.text=checked.text;
        // The guard's classifier is a nomination only. The original lip
        // verifier checks positive AND negative cells against this source.
        SubtitleBackingLipContinuity currentLip;
        auto backing=std::make_shared<WorkerSubtitleBacking>();
        backing->glyphs=c.text;
        backing->lip=currentLip.Consume(source,p,c.text,c.identity,c.policyGeneration,c.continuityGeneration);
        c.workerBacking=std::move(backing);
        c.text.topSearchComplete=c.text.bottomSearchComplete=false;
        // This permits coordinate-only bar placement. Old raw/owned/black
        // planes are deliberately unavailable to any other consumer.
        auto palette=std::make_shared<SubtitleInkSnapshot>();
        palette->paletteValid=true;palette->inkFloor=checked.ink->inkFloor;
        palette->inkU=checked.ink->inkU;palette->inkV=checked.ink->inkV;
        palette->blackLimit=checked.ink->blackLimit;
        c.ink=std::move(palette);
        return SubtitleBoxLookahead::HasPendingSharedBarGlyphSupport(c)?proof:nullptr;
    }
    void After(const AnalysisLumaSource& source,SubtitleBoxObservation& c,double frameMs) {
        if(m_pending.HasSamples())m_pending.Reset();
        if(!c.analyzed || c.discontinuity || c.pendingRefresh || c.analysisRefresh || c.text.workLimit ||
            !source.IsValid() || !std::isfinite(frameMs) || frameMs<=0 ||
            !c.sharedPicture.required) {
            m_continuation.Reset();m_lip.Reset();return;
        }
        if(!c.text.detected && !m_continuation.HasReference()){m_lip.Reset();return;}
        auto& p=Preview(c);
        PrepareBacking(source,p,c);
        if(c.inspectionCandidateUsed){m_continuation.Reset();return;}
        const bool shared=c.sharedPicture.AvailableFor(c.identity,c.width,c.height);
        if(!shared && !m_continuation.HasReference())return;
        const auto base=shared?c.sharedPicture.bounds:m_base;
        if(m_continuation.NeedsCurrentProof(p)) {
            auto proof=m_continuation.Prepare(p,source,base,250,frameMs);
            c.workerContinuation=std::make_shared<const SubtitleCueContinuation>(std::move(proof));
        }
        if(!c.workerContinuation || !c.workerContinuation->valid) {
            if(!c.text.detected)m_continuation.Reset();
            else if(shared && !c.interveningGlyphs && m_continuation.Remember(p,c.text,base,source)) {
                m_base=base;
                m_acquisition=c.text;
            } else if(!m_continuation.AdvanceVerified(p,m_acquisition,source,base,250,frameMs))
                m_continuation.Reset();
        }
        c.workerHasReference=m_continuation.HasReference();
        c.workerSeedReason=m_continuation.LastSeedReason();
        if(!shared || (c.analysisStride!=1 && c.analysisStride!=2) || c.cadenceSkipped ||
            c.interveningGlyphs || c.text.held ||
            !SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(c))return;
        // Crossing panels need a complete current scan, including cleanup.
        auto candidate=c;
        candidate.pendingRefresh=candidate.pendingBarGlyphsVerified=true;
        candidate.pendingBarGlyphsLocal=SubtitleBoxLookahead::CanSeedSharedLocalBarGlyphs(c);
        if(candidate.pendingBarGlyphsLocal)candidate.independentBarAnalysis=candidate.barAuthority=false;
        if(!SubtitleBoxLookahead::HasPendingSharedBarGlyphSupport(candidate))return;
        if(m_pending.RememberAccepted(p,c.text,source,frameMs,1000)) {
            m_seed=c.identity;m_stride=c.analysisStride;
        }
    }
private:
    void PrepareBacking(const AnalysisLumaSource& source,const SubtitleBoxPreview& p,
        SubtitleBoxObservation& c) {
        const auto& text=c.text;
        bool top=c.pictureTop>0,bottom=c.pictureBottom<c.height;
        if(!text.detected || text.held || text.workLimit || text.confirmationPending ||
            text.lineCount<1 || text.lineCount>3 || !c.ink || !c.ink->rawEvidenceComplete ||
            text.capturePanel.Valid() || text.sourcePanel.Valid()) {m_lip.Reset();return;}
        for(int i=0;i<text.lineCount;++i) {
            top&=text.lineBounds[i].bottom<=c.pictureTop;
            bottom&=text.lineBounds[i].top>=c.pictureBottom;
        }
        if(top==bottom) {m_lip.Reset();return;}
        auto backing=std::make_shared<WorkerSubtitleBacking>();
        backing->glyphs=text;
        // The outline only nominates probes. It has no crop authority.
        // Worker-side acquisition still requires current owned glyphs.
        SubtitleCutPasteGeometry bounds;
        bounds.valid=true;bounds.fromTopBar=top;
        bounds.pictureTop=c.pictureTop;bounds.pictureBottom=c.pictureBottom;
        if(c.sharedPicture.AvailableFor(c.identity,c.width,c.height)) {
            bounds.pictureTop=c.sharedPicture.bounds.top;
            bounds.pictureBottom=c.sharedPicture.bounds.bottom;
        }
        backing->lip=m_lip.Consume(source,p,text,c.identity,c.policyGeneration,c.continuityGeneration,
            65536,&bounds);
        c.workerBacking=std::move(backing);
    }
    SubtitleBackingLipContinuity m_lip;
    static bool Adjacent(const ActivePictureFrameIdentity& a,const SubtitleBoxObservation& key) {
        const auto& b=key.identity;
        return a.acceptedSequence && b.acceptedSequence>a.acceptedSequence &&
            b.acceptedSequence-a.acceptedSequence==1 && a.sourceFrameNumber &&
            b.sourceFrameNumber==a.sourceFrameNumber+1 && b.captureTimestamp>a.captureTimestamp;
    }
    SubtitleBoxPreview& Preview(const SubtitleBoxObservation& c) {
        if(!m_preview)m_preview=std::make_unique<SubtitleBoxPreview>();
        auto& p=*m_preview;
        p.current=c;p.text=c.text;p.available=c.analyzed;
        p.policyGeneration=c.policyGeneration;p.continuityGeneration=c.continuityGeneration;
        return p;
    }
    std::unique_ptr<SubtitleBoxPreview> m_preview;
    SubtitlePendingMeasurementGuard m_pending;
    SubtitleCueContinuationGuard m_continuation;
    unsigned m_stride=0;
    ActivePictureFrameIdentity m_seed;
    ActivePictureBounds m_base;
    SubtitleBoxResult m_acquisition;
};
