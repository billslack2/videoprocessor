#pragma once
#include <SubtitleBoxLookahead.h>

// A previous verified worker result nominates coordinates only. Re-read this
// source when grouping shrinks or a reported cue loses its local backing proof.
class SubtitleWorkerCueRecovery {
public:
    void Apply(const AnalysisLumaSource& source,SubtitleBoxObservation& c,double fps) {
        m_interveningOnly.reset();
        m_checked={};m_search.clear();
        const bool eligible=c.analyzed && !c.discontinuity && !c.analysisRefresh && !c.pendingRefresh &&
            !c.cadenceSkipped && !c.text.workLimit && !c.text.held && !c.text.confirmationPending &&
            c.ink && c.ink->paletteValid && c.ink->rawEvidenceComplete &&
            c.sharedPicture.AvailableFor(c.identity,c.width,c.height) &&
            SubtitleBoxLookahead::HasSharedNativeGeometry(c);
        if(!eligible){m_valid=false;return;}
        const bool strong=SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(c);
        const bool rejected=c.sharedProbeDetected && !c.text.detected &&
            std::strcmp(c.glyphLocalProofReason,"unowned-local-pixel-not-dark")==0;
        const auto& id=c.identity;
        const auto seq=id.acceptedSequence;
        // Separate the last independently checked source from the immutable
        // acquisition. An intervening verification cannot add a vote or time.
        if(m_valid && (strong || rejected) &&
            SubtitleBoxLookahead::NextIndependentAnalysis(m_reference.analysisStride,m_last.acceptedSequence,c) &&
            seq>m_reference.identity.acceptedSequence &&
            (!m_last.sourceFrameNumber || (id.sourceFrameNumber>m_last.sourceFrameNumber &&
                id.sourceFrameNumber-m_last.sourceFrameNumber==c.analysisStride)) &&
            (!m_last.captureTimestamp || id.captureTimestamp>m_last.captureTimestamp) &&
            seq-m_reference.identity.acceptedSequence<=5 && std::isfinite(fps) && fps>0 &&
            (seq-m_reference.identity.acceptedSequence)*1000.0<=250.0*fps+0.001 &&
            (c.text.lineCount<m_reference.text.lineCount || rejected || NarrowerSameRows(c)) &&
            c.policyGeneration==m_reference.policyGeneration && c.continuityGeneration==m_reference.continuityGeneration &&
            c.optimizationMode==m_reference.optimizationMode && c.pictureTop==m_reference.pictureTop &&
            c.pictureBottom==m_reference.pictureBottom && c.sharedPicture.bounds.left==m_reference.sharedPicture.bounds.left &&
            c.sharedPicture.bounds.right==m_reference.sharedPicture.bounds.right &&
            SubtitleBoxLookahead::SameContext(m_reference,c) && SameSlots(c) && Verify(source,c,m_reference)) {
            m_last=id;return;
        }
        // Require two consecutive independent detections before taking the
        // cheaper path. Avoid starving acquisition of its confirmation scan.
        const bool start=strong && m_valid && c.text.sourcePanel.Valid() && std::isfinite(fps) && fps>30 && c.analysisStride==1 &&
            m_reference.analysisStride==1 && !c.inspectionCandidateUsed && !c.sharedPicture.inspectionCandidate.valid &&
            c.text.lineCount>=1 && c.text.lineCount<=3 && c.text.lineCount==m_reference.text.lineCount &&
            c.text.signature==m_reference.text.signature && c.text.anchorSignature==m_reference.text.anchorSignature &&
            c.policyGeneration==m_reference.policyGeneration && c.continuityGeneration==m_reference.continuityGeneration &&
            c.optimizationMode==m_reference.optimizationMode && id.acceptedSequence==m_last.acceptedSequence+1 &&
            id.sourceFrameNumber==m_last.sourceFrameNumber+1 && id.captureTimestamp>m_last.captureTimestamp &&
            c.sharedPicture.Matches(m_reference.sharedPicture) && SubtitleBoxLookahead::SameContext(m_reference,c);
        m_valid=strong;
        if(strong){m_reference=c;m_last=id;}
        if(start && SearchGuard(source,c,m_search))m_checked=id;
    }
    // A separate recovery can repair the final worker observation after Apply.
    // Use that geometry for ONE intervening verification, never to reseed Apply.
    void SetInterveningReference(const SubtitleBoxObservation& c) {
        m_valid=false;m_interveningOnly.reset();
        if(c.analysisStride==2 && SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(c))
            m_interveningOnly=std::make_shared<const SubtitleBoxObservation>(c);
    }
    // A verified observation never becomes a new template. Refresh from
    // independent grouping after six checks, or immediately on any uncertainty.
    bool VerifyUnchanged(const AnalysisLumaSource& source,SubtitleBoxObservation& c,double fps) {
        const auto& ref=m_reference;
        const auto& a=m_checked;
        const auto& b=c.identity;
        if(!m_valid || !a.acceptedSequence || c.discontinuity || c.cadenceSkipped || c.analysisStride!=1 ||
            !std::isfinite(fps) || fps<=30 || b.acceptedSequence!=a.acceptedSequence+1 ||
            b.sourceFrameNumber!=a.sourceFrameNumber+1 || b.captureTimestamp<=a.captureTimestamp ||
            b.acceptedSequence-ref.identity.acceptedSequence>6 ||
            c.policyGeneration!=ref.policyGeneration || c.continuityGeneration!=ref.continuityGeneration ||
            c.optimizationMode!=ref.optimizationMode || !c.sharedPicture.Matches(ref.sharedPicture) ||
            !c.sharedPicture.AvailableFor(b,c.width,c.height) || !SubtitleBoxLookahead::BindNativeGeometryHint(c) ||
            !SubtitleBoxLookahead::SameContext(ref,c) || source.width!=c.width || source.height!=c.height ||
            (source.generation!=b.sourceFormatGeneration && source.generation!=b.transportGeneration) ||
            !SearchGuard(source,ref,m_scratch) || m_scratch.size()!=m_search.size())return false;
        for(size_t i=0;i<m_scratch.size();++i)
            if(m_scratch[i]&~m_search[i])return false;
        if(!CheckTemplate(source,c,ref,"current-unchanged-glyphs"))return false;
        // Changed physical planes need the independent scan and AR proof.
        // On a dark scene both edges may remain unavailable. CheckTemplate
        // then requires a fresh positive local glyph and backing proof.
        if(c.barEvidence.available!=ref.barEvidence.available || c.barEvidence.top!=ref.barEvidence.top ||
            c.barEvidence.bottom!=ref.barEvidence.bottom)return false;
        m_checked=b;
        return true;
    }
    static SubtitleBoxRect InterveningBounds(SubtitleBoxRect roi,const SubtitleBoxResult& prior,
        int width,int height,int step) {
        if(!roi.Valid() || step<1 || step>8 || prior.lineCount<1 || prior.lineCount>3)return {};
        // A capture can extend beyond both the padded glyph box and the
        // movie-clipped cleanup panel. Include those actual endpoints BEFORE
        // the guard. At step 4 the observed 1974 + 8 missed row 1982.
        const auto include=[&](const SubtitleBoxRect& r) {
            if(!r.Valid())return;
            roi.left=(std::min)(roi.left,r.left);roi.right=(std::max)(roi.right,r.right);
            roi.top=(std::min)(roi.top,r.top);roi.bottom=(std::max)(roi.bottom,r.bottom);
        };
        include(SubtitleMeasuredGlyphBounds(prior,width,height));
        include(prior.capturePanel);
        for(int i=0;i<prior.lineCount;++i) {
            include(prior.lineBounds[i]);include(prior.lineCapturePanels[i]);include(prior.linePanels[i]);
        }
        if(roi.left<0 || roi.top<0 || roi.right>width || roi.bottom>height)return {};
        const int guard=2*step;
        roi.left=(std::max)(0,roi.left-guard);roi.right=(std::min)(width,roi.right+guard);
        roi.top=(std::max)(0,roi.top-guard);roi.bottom=(std::min)(height,roi.bottom+guard);
        return roi;
    }
    // A skipped input may only confirm the immediately preceding full scan.
    // Never advance the reference, carry cleanup proof, or infer absence here.
    bool VerifyIntervening(const AnalysisLumaSource& source,SubtitleBoxObservation& c,
        SubtitleBoxDetector* repairScanner=nullptr) const {
        const auto& ref=m_interveningOnly?*m_interveningOnly:m_reference;
        const auto& a=m_interveningOnly?ref.identity:m_last;
        const auto& b=c.identity;
        if((!m_valid && !m_interveningOnly) || !c.cadenceSkipped || c.discontinuity || c.analysisStride!=2 ||
            ref.analysisStride!=2 || b.acceptedSequence!=a.acceptedSequence+1 ||
            b.sourceFrameNumber!=a.sourceFrameNumber+1 || b.captureTimestamp<=a.captureTimestamp ||
            c.policyGeneration!=ref.policyGeneration || c.continuityGeneration!=ref.continuityGeneration ||
            c.optimizationMode!=ref.optimizationMode || !c.sharedPicture.Matches(ref.sharedPicture) ||
            !c.sharedPicture.AvailableFor(b,c.width,c.height) || !SubtitleBoxLookahead::BindNativeGeometryHint(c) ||
            !SubtitleBoxLookahead::SameContext(ref,c) || source.width!=c.width || source.height!=c.height ||
            ref.text.lineCount<1 || ref.text.lineCount>3 || !source.IsValid())return false;
        if(source.generation!=b.sourceFormatGeneration && source.generation!=b.transportGeneration)return false;
        // Cues wholly in a bar without a measured panel have a separate
        // pending-bar proof and hold lifetime. Leave that slot untouched.
        if(!ref.text.sourcePanel.Valid())return false;
        if(CheckTemplate(source,c,ref,"current-intervening-glyphs"))return true;
        // A measured card can have a short asymmetric backing or a
        // quantized fringe. If the cheap proof is inconclusive,
        // regroup this source on the worker. A new or missing line cannot
        // borrow the previous text, and this slot still has no acquisition vote.
        if(!repairScanner)return false;
        auto& scanner=*repairScanner;
        scanner.ResetForFreshFrame();
        scanner.SetOptimizationMode(c.optimizationMode);
        scanner.SetNearBarDistance(c.nearBarDistance);
        scanner.SetScriptHint(c.scriptHint);
        auto fresh=SubtitleBoxLookahead::Measure(scanner,source,{},b,false,{},
            c.policyGeneration,c.continuityGeneration,c.sharedPicture);
        fresh.analysisStride=c.analysisStride;
        if(!SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(fresh) ||
            fresh.text.lineCount!=ref.text.lineCount)return false;
        for(int i=0;i<ref.text.lineCount;++i)
            if(!SubtitleBoxLookahead::SameLinePixels(ref,i,fresh,i) ||
                !SubtitleBoxLookahead::SameLinePixels(fresh,i,ref,i))return false;
        fresh.interveningGlyphs=true;
        fresh.text.diagnosticReason="current-intervening-regroup";
        c=std::move(fresh);
        return true;
    }
private:
    // Look beyond the captured rows for a new word, a companion or an
    // opposite-bar cue. Keep only locations of potential marks, never pixels.
    // Background outside the backing is not required to be stationary.
    static bool SearchGuard(const AnalysisLumaSource& source,const SubtitleBoxObservation& ref,
        std::vector<uint64_t>& marks) {
        const auto& ink=*ref.ink;
        const int w=ink.width,h=ink.height,step=ink.step;
        if(!source.IsValid() || w<8 || w>960 || h<1 || h>540 || step<1 || step>8 ||
            ink.sourceRows.size()!=size_t(h) || source.width!=ref.width || source.height!=ref.height)return false;
        marks.assign((size_t(w)*h+63)/64,0);
        std::array<AnalysisLumaSample,960> row;
        const int reach=source.height/5;
        for(int y=0;y<h;++y) {
            const int sy=ink.sourceRows[y];
            if(sy>=ref.pictureTop+reach && sy<ref.pictureBottom-reach)continue;
            if(!source.SampleRow(sy,0,step,row.data(),w))return false;
            const bool bar=sy<ref.pictureTop || sy>=ref.pictureBottom;
            for(int x=0;x<w;++x) {
                const auto& v=row[x];
                if(v.luma<ink.inkFloor)continue;
                // On the picture side require a dark neighbour, as for
                // outlined text or a new opaque backing. Include colored ink.
                if(!bar && (x<3 || x>=w-3 ||
                    (row[x-3].luma>ink.blackLimit && row[x+3].luma>ink.blackLimit)))continue;
                const size_t cell=size_t(y)*w+x;
                marks[cell/64]|=uint64_t{1}<<(cell%64);
            }
        }
        return true;
    }
    bool CheckTemplate(const AnalysisLumaSource& source,SubtitleBoxObservation& c,
        const SubtitleBoxObservation& ref,const char* reason) const {
        auto candidate=c;
        candidate.ink=ref.ink; // Palette and grid only. Verify rebuilds every sampled mask.
        candidate.cadenceSkipped=false;candidate.interveningGlyphs=true;
        candidate.text.nearBarEligibilityMeasured=ref.text.nearBarEligibilityMeasured;
        candidate.text.nearBarEligible=ref.text.nearBarEligible;
        if(!Verify(source,candidate,ref,true))return false;
        candidate.barEvidence=ExtractSubtitleBarEvidence(source);
        candidate.barAuthority=candidate.barEvidence.available;
        SubtitleBoxLookahead::CheckCurrentGlyphSupport(source,candidate,true,false);
        if(!candidate.text.detected)return false;
        candidate.analyzed=true;
        candidate.text.diagnosticReason=reason;
        c=std::move(candidate);
        return true;
    }
    bool NarrowerSameRows(const SubtitleBoxObservation& c) const {
        const auto& current=c.text.bounds;
        const auto& prior=m_reference.text.bounds;
        return c.text.lineCount==m_reference.text.lineCount && current.Valid() &&
            current.left>=prior.left && current.right<=prior.right &&
            (current.left>prior.left || current.right<prior.right);
    }
    bool SameSlots(const SubtitleBoxObservation& c) const {
        const auto& old=m_reference.text;
        if(c.text.lineCount<1 || c.text.lineCount>old.lineCount)return false;
        int next=0;
        for(int i=0;i<c.text.lineCount;++i) {
            while(next<old.lineCount && !SubtitleBoxLookahead::SameLine(c.text.lineBounds[i],
                old.lineBounds[next],(std::max)(2,c.ink->step)))++next;
            if(next==old.lineCount)return false;
            ++next;
        }
        return true;
    }
    bool Verify(const AnalysisLumaSource& source,SubtitleBoxObservation& c,const SubtitleBoxObservation& reference,bool intervening=false) const {
        const auto& prior=reference.text;
        const auto& old=*reference.ink;
        const auto& cur=*c.ink;
        if(old.step<1 || old.step>8 || cur.width<1 || cur.width>960 || cur.height<1 || cur.height>540 ||
            old.width!=cur.width || old.height!=cur.height || old.step!=cur.step ||
            old.sourceRows!=cur.sourceRows || cur.sourceRows.size()!=size_t(cur.height) ||
            std::abs(old.inkU-cur.inkU)>32 || std::abs(old.inkV-cur.inkV)>32 ||
            std::abs(old.inkFloor-cur.inkFloor)>48)return false;
        const size_t words=(size_t(cur.width)*cur.height+63)/64;
        if(old.rawInk.size()!=words || old.ownedInk.size()!=words || old.blackBacking.size()!=words ||
            cur.rawInk.size()!=words || cur.ownedInk.size()!=words || cur.blackBacking.size()!=words)return false;
        auto roi=reference.glyphLocalVerifiedBounds;const auto& panel=prior.sourcePanel;
        if(panel.Valid())roi={(std::min)(roi.left,panel.left),(std::min)(roi.top,panel.top),
            (std::max)(roi.right,panel.right),(std::max)(roi.bottom,panel.bottom)};
        if(intervening) {
            roi=InterveningBounds(roi,prior,c.width,c.height,cur.step);
        }
        if(!source.IsValid() || source.width!=c.width || source.height!=c.height ||
            !roi.Valid() || roi.left<0 || roi.top<0 || roi.right>c.width || roi.bottom>c.height ||
            !SubtitleCueContinuation::Contains(roi,prior.capturePanel))return false;
        for(int i=0;i<prior.lineCount;++i) {
            const auto& line=prior.lineBounds[i];
            const SubtitleBoxRect capture{(std::max)(0,line.left-(cur.step-1)-2),
                (std::max)(0,line.top-(cur.step-1)),(std::min)(c.width,line.right+2),line.bottom};
            if(!SubtitleCueContinuation::Contains(roi,capture) ||
                !SubtitleCueContinuation::Contains(roi,prior.lineCapturePanels[i]) ||
                !SubtitleCueContinuation::Contains(roi,prior.linePanels[i]))return false;
        }
        const int left=(roi.left+cur.step-1)/cur.step,right=(roi.right+cur.step-1)/cur.step;
        const auto first=std::lower_bound(cur.sourceRows.begin(),cur.sourceRows.end(),roi.top);
        const auto last=std::lower_bound(first,cur.sourceRows.end(),roi.bottom);
        if(right<=left || right>cur.width || first==last || uint64_t(right-left)*(last-first)>65536)return false;
        auto ink=std::make_shared<SubtitleInkSnapshot>(cur);
        if(intervening) {
            ink->rawTopEnd=0;ink->rawBottomStart=cur.height;
            std::fill(ink->rawInk.begin(),ink->rawInk.end(),0);
            std::fill(ink->ownedInk.begin(),ink->ownedInk.end(),0);
            std::fill(ink->blackBacking.begin(),ink->blackBacking.end(),0);
        }
        std::array<AnalysisLumaSample,960> row;
        unsigned expected[4]{},darkNow[4]{},addedOutside=0;
        int blackFloor=1024;
        for(auto it=first;it!=last;++it) {
            const int y=int(it-cur.sourceRows.begin()),sy=*it;
            if(!source.SampleRow(sy,left*cur.step,cur.step,row.data(),right-left))return false;
            for(int x=left;x<right;++x) {
                const int sx=x*cur.step;const auto& pixel=row[x-left];
                const size_t cell=size_t(y)*cur.width+x,w=cell/64;const uint64_t bit=uint64_t(1)<<(cell%64);
                const bool bright=pixel.luma>=cur.inkFloor && std::abs(int(pixel.chromaU)-cur.inkU)<=80 &&
                    std::abs(int(pixel.chromaV)-cur.inkV)<=80;
                const bool dark=pixel.luma<=cur.blackLimit;
                bool glyph=false;
                for(int i=0;i<prior.lineCount;++i) {
                    const auto& line=prior.lineBounds[i];
                    glyph|=sx>=line.left && sx<line.right && sy>=line.top && sy<line.bottom;
                }
                if(dark && std::abs(int(pixel.chromaU)-512)<=48 && std::abs(int(pixel.chromaV)-512)<=48)
                    blackFloor=(std::min)(blackFloor,int(pixel.luma));
                const bool inPanel=sx>=panel.left && sx<panel.right && sy>=panel.top && sy<panel.bottom;
                if(inPanel) {
                    if(old.Black(x,y)) {
                        const int bin=(std::min)(3,4*(sx-panel.left)/(panel.right-panel.left));
                        ++expected[bin];darkNow[bin]+=dark;
                    }
                }
                // A few unowned specks can flicker in the backing. They remain
                // unowned. A larger new mark in the card or bar ends recovery.
                if(!glyph && (inPanel || sy<c.pictureTop || sy>=c.pictureBottom) &&
                    bright && !old.Get(x,y) && ++addedOutside>3)return false;
                ink->rawInk[w]=(ink->rawInk[w]&~bit)|(bright?bit:0);
                ink->blackBacking[w]=(ink->blackBacking[w]&~bit)|(dark?bit:0);
                ink->ownedInk[w]=(ink->ownedInk[w]&~bit)|((glyph && bright && old.Get(x,y,true))?bit:0);
            }
        }
        if(panel.Valid())for(int i=0;i<4;++i)if(expected[i]<4 || darkNow[i]*100<expected[i]*90)return false;
        auto observed=c;observed.ink=ink;observed.continuityEvidence.reset();
        SubtitleBoxLookahead::InkMatchDiagnostics match;
        if(blackFloor>96 || !SubtitleBoxLookahead::ConfidentSameInk(reference,observed,&match) ||
            !match.backingConfirmed)return false;
        auto verified=reference.glyphLocalVerifiedBounds;
        if(!intervening && !c.sharedNativePhysicalSupport &&
            !SubtitleCueContinuation::Contains(verified,SubtitleMeasuredGlyphBounds(prior,c.width,c.height))) {
            // A physical acquisition may end at the last stroke. Never pass its
            // padded box off as local proof. Verify the actual native fringe
            // on this source, within the remaining worker sampling budget.
            const auto used=size_t(right-left)*size_t(last-first);
            if(!VerifyRecoveredSubtitleFringe(source,prior,*ink,verified,65536-used))return false;
        }
        const bool partial=c.text.lineCount<prior.lineCount;
        auto& text=c.text;
        text.detected=true;text.lineCount=prior.lineCount;text.lineBounds=prior.lineBounds;
        text.lineSignatures=prior.lineSignatures;text.anchor=prior.anchor;text.anchorSignature=prior.anchorSignature;
        text.signature=prior.signature;text.bounds=prior.bounds;
        // Reuse layout coordinates after current verification. The finite-card
        // proof, estimates, raw measurement and AR inputs stay source-local.
        text.capturePanel=prior.capturePanel;text.capturePanelMeasured=prior.capturePanelMeasured;
        text.sourcePanel=prior.sourcePanel;text.lineCapturePanels=prior.lineCapturePanels;text.linePanels=prior.linePanels;
        text.diagnosticReason=partial?"current-worker-recovered-rows":"current-worker-recovered-cue";
        c.glyphLocalProofReason=text.diagnosticReason;c.glyphLocalBlackFloor=blackFloor;
        c.ink=std::move(ink);c.continuityEvidence.reset();
        c.glyphLocalVerifiedBounds=verified;
        c.glyphSupportIdentity=c.identity;c.glyphSupportPolicy=c.policyGeneration;
        c.glyphSupportContinuity=c.continuityGeneration;c.glyphSupportTop=c.pictureTop;c.glyphSupportBottom=c.pictureBottom;
        const bool fromTop=text.anchor.top+text.anchor.bottom<c.pictureTop+c.pictureBottom;
        c.glyphLocalTop=!c.sharedNativePhysicalSupport && fromTop;
        c.glyphLocalBottom=!c.sharedNativePhysicalSupport && !fromTop;
        return true;
    }
    std::shared_ptr<const SubtitleBoxObservation> m_interveningOnly;
    SubtitleBoxObservation m_reference{};
    ActivePictureFrameIdentity m_last{},m_checked{};
    std::vector<uint64_t> m_search,m_scratch;
    bool m_valid=false;
};
