#pragma once
#include <SubtitleBackedCueShadow.h>

// A displayed cue may nominate a bounded native-pixel verification after a
// weaker grouping. No old picture pixels, source identity or bar measurements
// are published. A recovered observation never renews its own lease.
class SubtitleDisplayedRecovery {
    using Seed=SubtitleBackedCueShadow::Seed;
    Seed seed{};
    ActivePictureFrameIdentity last{};
    static bool Inside(const SubtitleBoxRect& b,int x,int y) {
        return x>=b.left && x<b.right && y>=b.top && y<b.bottom;
    }
    static bool OneStepContraction(const SubtitleBoxResult& prior,const SubtitleBoxResult& current,int step) {
        if(step<1 || step>8 || prior.lineCount!=current.lineCount || prior.lineCount<1 || prior.lineCount>3)return false;
        bool changed=false;
        for(int i=0;i<prior.lineCount;++i) {
            const auto& a=prior.lineBounds[i];const auto& b=current.lineBounds[i];
            if(!a.Valid() || !b.Valid() || b.left<a.left || b.left>a.left+step ||
                b.right>a.right || b.right<a.right-step || b.top<a.top || b.top>a.top+step ||
                b.bottom>a.bottom || b.bottom<a.bottom-step)return false;
            changed|=a.left!=b.left || a.right!=b.right || a.top!=b.top || a.bottom!=b.bottom;
        }
        return changed;
    }
    static bool ComparableGrid(const SubtitleInkSnapshot& old,const SubtitleInkSnapshot& cur) {
        if(old.width<1 || old.width>960 || old.height<1 || old.height>540 ||
            old.width!=cur.width || old.height!=cur.height || old.step<1 || old.step>8 ||
            old.step!=cur.step || old.sourceRows!=cur.sourceRows ||
            old.sourceRows.size()!=size_t(old.height) || !old.rawEvidenceComplete ||
            !old.paletteValid || !cur.paletteValid || !cur.rawEvidenceComplete ||
            std::abs(old.inkU-cur.inkU)>32 || std::abs(old.inkV-cur.inkV)>32 ||
            std::abs(old.inkFloor-cur.inkFloor)>48 || std::abs(old.blackLimit-cur.blackLimit)>12)return false;
        const size_t words=(size_t(old.width)*old.height+63)/64;
        return old.rawInk.size()==words && cur.rawInk.size()==words && old.ownedInk.size()==words &&
            cur.ownedInk.size()==words && old.blackBacking.size()==words && cur.blackBacking.size()==words;
    }
    // The detector requires opaque backing for an isolated picture-side
    // component. Exclude it only when the entire current component, including
    // its two-cell exterior, is brighter than even the maximum cardDarkLimit.
    // Leave bar marks, incomplete components and exhausted budgets unresolved.
    bool SearchHasNovelCaption(const AnalysisLumaSource& src,const SubtitleInkSnapshot& cur) const {
        const auto& old=*seed.ink;
        std::vector<uint64_t> remaining;
        std::vector<int> component;
        size_t samples=0,visited=0;
        for(size_t w=0;w<cur.rawInk.size();++w) {
            const auto added=cur.rawInk[w]&~old.rawInk[w];
            if(!added)continue;
            if(remaining.empty())remaining=cur.rawInk;
            for(int bit=0;bit<64;++bit){
                if(!(added&remaining[w]&(uint64_t{1}<<bit)))continue;
                const int first=int(w*64)+bit;
                if(first>=cur.width*cur.height)return true;
                int left=first%cur.width,right=left,top=first/cur.width,bottom=top;
                component.clear();component.push_back(first);remaining[w]&=~(uint64_t{1}<<bit);
                for(size_t q=0;q<component.size();++q) {
                    const int x=component[q]%cur.width,y=component[q]/cur.width,sy=cur.sourceRows[y];
                    if(++visited>8192 || sy<=seed.top || sy>=seed.bottom ||
                       Inside(seed.cue.bounds,x*cur.step,sy) || Inside(seed.cue.sourcePanel,x*cur.step,sy))return true;
                    left=(std::min)(left,x);right=(std::max)(right,x);
                    top=(std::min)(top,y);bottom=(std::max)(bottom,y);
                    for(int yy=(std::max)(0,y-1);yy<=(std::min)(cur.height-1,y+1);++yy)
                        for(int xx=(std::max)(0,x-1);xx<=(std::min)(cur.width-1,x+1);++xx){
                            const size_t n=size_t(yy)*cur.width+xx;const auto mask=uint64_t{1}<<(n%64);
                            if(remaining[n/64]&mask){remaining[n/64]&=~mask;component.push_back(int(n));}
                        }
                }
                left-=2;right+=2;top-=2;bottom+=2;
                if(left<0 || right>=cur.width || top<0 || bottom>=cur.height ||
                    cur.sourceRows[top]<=seed.top || cur.sourceRows[bottom]>=seed.bottom)return true;
                samples+=size_t(right-left+1)*(bottom-top+1);
                if(samples>32768)return true;
                std::array<AnalysisLumaSample,960> row;
                for(int y=top;y<=bottom;++y){
                    if(!src.SampleRow(cur.sourceRows[y],left*cur.step,cur.step,row.data(),right-left+1))return true;
                    for(int x=0;x<=right-left;++x)if(row[x].luma<=cur.blackLimit+85)return true;
                }
            }
        }
        return false;
    }
public:
    void Learn(const Seed& s) {seed=s;last={};}
    bool Apply(const AnalysisLumaSource& src,SubtitleBoxObservation& c,double fps) {
        if(!seed.ink)return false;
        const auto& a=seed.identity;const auto& b=c.identity;
        const auto& old=*seed.ink;
        auto reject=[&](const char* reason,int row=-1,int x=-1,int y=-1,int value=-1,int reference=-1){
            DebugLog::Log("VP subtitle recovery reject: generation=%llu source=%llu source_frame=%llu seed=%llu cue=%llu prior_rows=%d full_rows=%d reason=%s row_index=%d xy=%d,%d measured=%d reference=%d",
                b.transportGeneration,b.acceptedSequence,b.sourceFrameNumber,a.acceptedSequence,seed.cue.cue,seed.cue.lineCount,c.text.lineCount,reason,row,x,y,value,reference);
            return false;
        };
        if(c.discontinuity || b.transportGeneration!=a.transportGeneration || b.sourceFormatGeneration!=a.sourceFormatGeneration ||
            b.analysisDomainKey!=a.analysisDomainKey || b.viewportGeneration!=a.viewportGeneration || b.rendererGeneration!=a.rendererGeneration ||
            c.policyGeneration!=seed.policy || c.continuityGeneration!=seed.continuity || c.width!=seed.width || c.height!=seed.height ||
            c.scriptHint!=seed.script || c.nearBarDistance!=seed.nearBar || c.optimizationMode!=seed.optimization ||
            c.pictureTop!=seed.top || c.pictureBottom!=seed.bottom || !c.sharedPicture.AvailableFor(b,c.width,c.height) ||
            c.sharedPicture.bounds.left!=seed.movieLeft || c.sharedPicture.bounds.right!=seed.movieRight ||
            b.acceptedSequence<=a.acceptedSequence || b.sourceFrameNumber<=a.sourceFrameNumber ||
            b.sourceFrameNumber-a.sourceFrameNumber!=b.acceptedSequence-a.acceptedSequence || b.captureTimestamp<=a.captureTimestamp ||
            !(fps>0 && fps<=240) || b.acceptedSequence-a.acceptedSequence>(std::min)(96.0,3*fps) ||
            (last.acceptedSequence && (b.acceptedSequence!=last.acceptedSequence+seed.stride || b.captureTimestamp<=last.captureTimestamp))){
            reject("context-order-or-lease");seed={};return false;
        }
        last=b;
        if(!c.analyzed || c.analysisRefresh || c.pendingRefresh || c.cadenceSkipped || c.text.workLimit ||
            !SubtitleBoxLookahead::HasSharedNativeGeometry(c) || !c.ink || !c.ink->rawEvidenceComplete || !c.ink->paletteValid)return reject("incomplete-current-evidence");
        const auto& t=seed.cue;
        if(t.lineCount<1 || t.lineCount>3 || c.text.lineCount<0 || c.text.lineCount>3)return reject("invalid-row-count");
        const bool strong=SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(c);
        // A widened one-row measurement can be rejected as extra scene content
        // by presentation. Keep only the original, nonrenewing nomination when
        // the complete current search corroborates it. Always return the strong
        // current decision, and retire a changed or erased cue immediately.
        const bool contracted=strong && OneStepContraction(t,c.text,old.step);
        if(strong && c.text.lineCount>=t.lineCount && !contracted){
            bool changedOwnership=false;
            if(c.text.signature!=t.signature) {
                changedOwnership=!c.text.topSearchComplete || !c.text.bottomSearchComplete ||
                    !ComparableGrid(old,*c.ink);
                // A newly owned character retires the nomination even when
                // every old letter survived. A later undercount must never
                // resurrect a displayed prefix of a genuinely changed cue.
                for(size_t i=0;!changedOwnership && i<old.ownedInk.size();++i)
                    changedOwnership=(old.ownedInk[i]&~c.ink->rawInk[i])!=0 ||
                        (c.ink->ownedInk[i]&~old.ownedInk[i])!=0;
            }
            if(c.text.lineCount!=t.lineCount || changedOwnership)seed={};
            return false;
        }
        const bool extraRow=c.text.lineCount==t.lineCount+1 && !c.text.detected &&
            c.text.diagnosticReason && std::strcmp(c.text.diagnosticReason,"unbounded-current-cue")==0;
        const bool missingCard=!c.text.detected && !c.text.lineCount && c.text.diagnosticReason &&
            std::strcmp(c.text.diagnosticReason,"card-background-not-dark")==0;
        const bool strict=extraRow || missingCard || contracted;
        if(c.text.lineCount>t.lineCount && !extraRow)return reject("additional-row");
        if(strict) {
            if(!c.text.topSearchComplete || !c.text.bottomSearchComplete ||
                !t.topSearchComplete || !t.bottomSearchComplete)return reject("search-not-complete");
            if(!t.capturePanelMeasured || !t.nearBarEligibilityMeasured || !t.nearBarEligible ||
                !t.sourcePanel.Valid() || !t.anchor.Valid() || !seed.verified.Valid())
                return reject("acquired-card-unavailable");
            if(!(t.anchor.top<seed.top && t.anchor.bottom>seed.top) &&
               !(t.anchor.top<seed.bottom && t.anchor.bottom>seed.bottom))return reject("acquired-anchor-not-crossing");
            if(!ComparableGrid(old,*c.ink))return reject("grid-or-palette-changed");
            // A complete strong current grouping already tested both bars and
            // returned exactly the established slots. Verify additions in the
            // measured footprint below, without rescanning unrelated scenery.
            if(contracted)for(size_t i=0;i<old.ownedInk.size();++i)
                if(c.ink->ownedInk[i]&~old.ownedInk[i])return reject("new-current-owned-ink");
            if(!contracted && SearchHasNovelCaption(src,*c.ink))return reject("potential-novel-caption");
        }
        unsigned matchedSlots=0;
        int extraRows=0;
        // Every newly nominated row must fit an established slot.
        for(int i=0;i<c.text.lineCount;++i){
            bool fits=false;
            const auto& r=c.text.lineBounds[i];
            for(int j=0;j<t.lineCount;++j) {
                const auto& p=t.lineBounds[j];const int e=old.step;
                if(r.Valid() && r.left>=p.left-e && r.right<=p.right+e && r.top>=p.top-e && r.bottom<=p.bottom+e) {
                    fits=true;matchedSlots|=1u<<j;
                }
            }
            if(!fits){
                if(!extraRow || ++extraRows!=1 || !r.Valid() || r.left<0 || r.right>c.width ||
                   r.top<seed.top || r.bottom>seed.bottom ||
                   !(r.bottom<t.bounds.top || r.top>t.bounds.bottom))
                    return reject("row-outside-slot",i,r.left,r.top,r.right,r.bottom);
                // The extra picture-side grouping must have the same raw strokes
                // AND their backing as the original unowned scene at these
                // positions. Geometry or distance alone never dismisses a row.
                const auto& cur=*c.ink;
                const int left=(std::max)(0,r.left/old.step-2);
                const int right=(std::min)(old.width,(r.right+old.step-1)/old.step+2);
                const auto first=std::lower_bound(old.sourceRows.begin(),old.sourceRows.end(),r.top-2*old.step);
                const auto end=std::lower_bound(first,old.sourceRows.end(),r.bottom+2*old.step);
                if(right<=left || end==first || size_t(end-first)*(right-left)>65536)return reject("extra-row-budget");
                bool witnessed=false;
                for(auto it=first;it!=end;++it)for(int x=left;x<right;++x) {
                    const int y=int(it-old.sourceRows.begin());
                    witnessed|=Inside(r,x*old.step,*it) && cur.Get(x,y);
                    if(old.Get(x,y,true) || old.Get(x,y)!=cur.Get(x,y) ||
                        old.Black(x,y)!=cur.Black(x,y))return reject("extra-row-changed",i,x*old.step,*it);
                }
                if(!witnessed)return reject("extra-row-unread",i);
            }
        }
        if(extraRow && (matchedSlots!=(1u<<t.lineCount)-1 || extraRows!=1))return reject("unmatched-cue-row");
        const auto& cur=*c.ink;
        if(old.step<=0 || old.width!=cur.width || old.height!=cur.height || old.sourceRows!=cur.sourceRows ||
            old.step!=cur.step || old.sourceRows.size()!=size_t(old.height) || old.rawInk.size()!=cur.rawInk.size() ||
            cur.ownedInk.size()!=cur.rawInk.size() || cur.blackBacking.size()!=cur.rawInk.size())return reject("grid-mismatch");
        auto roi=t.bounds;
        auto include=[&](SubtitleBoxRect r){if(r.Valid())roi={(std::min)(roi.left,r.left),(std::min)(roi.top,r.top),
            (std::max)(roi.right,r.right),(std::max)(roi.bottom,r.bottom)};};
        include(t.sourcePanel);include(t.capturePanel);include(seed.verified);
        for(int i=0;i<t.lineCount;++i){include(t.lineCapturePanels[i]);include(t.linePanels[i]);}
        if(!roi.Valid() || roi.left<0 || roi.top<0 || roi.bottom>src.height || roi.right>src.width)return reject("invalid-region");
        const int l=(roi.left+old.step-1)/old.step,r=(roi.right+old.step-1)/old.step;
        auto first=std::lower_bound(old.sourceRows.begin(),old.sourceRows.end(),roi.top);
        auto end=std::lower_bound(first,old.sourceRows.end(),roi.bottom);
        if(r<=l || r>old.width || r-l>960 || (end-first)*(r-l)>65536)return reject("region-budget");
        auto ink=std::make_shared<SubtitleInkSnapshot>(cur);
        std::array<AnalysisLumaSample,960> row;
        int expected[3]{},present[3]{},back[3]{},dark[3]{},added=0,blackFloor=1024;
        int panelBack[4]{},panelDark[4]{};
        for(auto it=first;it!=end;++it){
            const int y=int(it-old.sourceRows.begin()),sy=*it;
            if(!src.SampleRow(sy,l*old.step,old.step,row.data(),r-l))return reject("sample-unavailable",-1,l*old.step,sy);
            for(int x=l;x<r;++x){
                const auto& v=row[x-l];const int sx=x*old.step;
                const bool bright=v.luma>=old.inkFloor && std::abs(int(v.chromaU)-old.inkU)<=80 && std::abs(int(v.chromaV)-old.inkV)<=80;
                const bool black=v.luma<=old.blackLimit && std::abs(int(v.chromaU)-512)<=48 && std::abs(int(v.chromaV)-512)<=48;
                const bool panel=Inside(t.sourcePanel,sx,sy);
                bool owned=false;
                for(int i=0;i<t.lineCount;++i)if(Inside(t.lineBounds[i],sx,sy)){
                    if(old.Get(x,y,true)){
                        const bool currentEdge=strict && !bright && v.luma>old.blackLimit &&
                            std::abs(int(v.chromaU)-old.inkU)<=80 && std::abs(int(v.chromaV)-old.inkV)<=80;
                        if(strict && !bright && !currentEdge)return reject("acquired-stroke-missing",i,sx,sy);
                        ++expected[i];owned=bright || currentEdge;present[i]+=owned;
                    }
                    if(old.Black(x,y)){++back[i];dark[i]+=black;}
                }
                if(strict && Inside(t.bounds,sx,sy) && bright && !old.Get(x,y))
                    return reject("new-footprint-ink",-1,sx,sy);
                if(strict && panel && old.Black(x,y) && !black)return reject("current-card-changed",-1,sx,sy);
                if(panel && old.Black(x,y)){
                    const auto& p=t.sourcePanel;const int bin=4*(sx-p.left)/(p.right-p.left);
                    ++panelBack[bin];panelDark[bin]+=black;
                }
                if((panel || sy<seed.top || sy>=seed.bottom || owned) && bright && !old.Get(x,y) && ++added>3)return reject("added-ink",-1,sx,sy,v.luma,old.inkFloor);
                if(black)blackFloor=(std::min)(blackFloor,int(v.luma));
                const size_t idx=size_t(y)*old.width+x,w=idx/64;const uint64_t bit=uint64_t{1}<<(idx%64);
                ink->ownedInk[w]=(ink->ownedInk[w]&~bit)|(owned?bit:0);
                ink->rawInk[w]=(ink->rawInk[w]&~bit)|((bright || owned)?bit:0);
                ink->blackBacking[w]=(ink->blackBacking[w]&~bit)|(black?bit:0);
            }
        }
        for(int i=0;i<t.lineCount;++i){
            if(expected[i]<8 || present[i]*100<expected[i]*98)return reject("row-ink-coverage",i,-1,-1,present[i],expected[i]);
            if(back[i]<8 || dark[i]*100<back[i]*95)return reject("row-backing-coverage",i,-1,-1,dark[i],back[i]);
        }
        if(t.sourcePanel.Valid())for(int i=0;i<4;++i)if(panelBack[i]<4 || panelDark[i]*100<panelBack[i]*90)return reject("panel-backing-coverage",-1,-1,-1,panelDark[i],panelBack[i]);
        if(blackFloor>96)return reject("black-floor",-1,-1,-1,blackFloor,96);
        SubtitleBoxRect verified=seed.verified;
        if(strict) {
            // Owned bits from an outlying grouping cannot survive as caption
            // pixels. Retain only the acquired strokes verified on this source.
            for(size_t i=0;i<ink->ownedInk.size();++i)ink->ownedInk[i]&=old.ownedInk[i];
            const auto proof=ProveCurrentSubtitleGlyphBacking(src,t,ink.get());
            if(!proof.accepted)return reject(proof.reason);
            verified=proof.verifiedBounds;
        }
        auto& out=c.text;
        out.detected=true;out.lineCount=t.lineCount;out.bounds=t.bounds;out.anchor=t.anchor;out.signature=t.signature;
        out.anchorSignature=t.anchorSignature;out.lineBounds=t.lineBounds;out.lineSignatures=t.lineSignatures;out.linePanels=t.linePanels;
        out.capturePanel=t.capturePanel;out.capturePanelMeasured=t.capturePanelMeasured;out.sourcePanel=t.sourcePanel;out.lineCapturePanels=t.lineCapturePanels;
        if(strict) {
            // We directly verified the old bar-crossing anchor on the same
            // accepted planes. Published finite-card/cleanup proof stays empty.
            // Only coordinates inside the freshly sampled current backing can
            // authorize capture. The original panel outside it is a layout
            // nomination only and does not become current cleanup evidence.
            const auto clip=[&](SubtitleBoxRect p) {
                const SubtitleBoxRect cut{(std::max)(p.left,verified.left),
                    (std::max)({p.top,verified.top,c.pictureTop}),(std::min)(p.right,verified.right),
                    (std::min)({p.bottom,verified.bottom,c.pictureBottom})};
                return cut.Valid()?cut:SubtitleBoxRect{};
            };
            out.sourcePanel=clip(t.sourcePanel);out.capturePanel=clip(t.capturePanel);
            for(int i=0;i<t.lineCount;++i){
                out.linePanels[i]=clip(t.linePanels[i]);out.lineCapturePanels[i]=clip(t.lineCapturePanels[i]);
            }
            out.nearBarEligibilityMeasured=out.nearBarEligible=true;
            out.diagnosticNearBarGap=0;
            out.provenSourcePanel={};out.cleanupEstimate={};out.cleanupEstimateSamples=0;
            out.cleanupEstimateReason="none";out.cleanupEstimateGeneration=out.cleanupEstimateSource=0;
            out.cleanupEstimateContext={};out.panelTopEdges={};
        }
        out.diagnosticReason="displayed-cue-current-pixels";c.glyphLocalProofReason=out.diagnosticReason;
        c.glyphLocalBlackFloor=blackFloor;c.ink=std::move(ink);c.continuityEvidence.reset();
        c.glyphLocalVerifiedBounds=verified;c.glyphSupportIdentity=b;c.glyphSupportPolicy=c.policyGeneration;
        c.glyphSupportContinuity=c.continuityGeneration;c.glyphSupportTop=c.pictureTop;c.glyphSupportBottom=c.pictureBottom;
        const bool top=t.anchor.top+t.anchor.bottom<c.pictureTop+c.pictureBottom;
        c.glyphLocalTop=!c.sharedNativePhysicalSupport && top;c.glyphLocalBottom=!c.sharedNativePhysicalSupport && !top;
        return true;
    }
};
