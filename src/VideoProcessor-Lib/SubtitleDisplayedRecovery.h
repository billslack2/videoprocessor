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
        const bool strong=SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(c);
        if(strong && c.text.lineCount>=t.lineCount){
            if(c.text.lineCount!=t.lineCount || c.text.signature!=t.signature)seed={};
            return false;
        }
        if(c.text.lineCount>t.lineCount)return reject("additional-row");
        // Every newly nominated row must fit an established slot.
        for(int i=0;i<c.text.lineCount;++i){
            bool fits=false;
            const auto& r=c.text.lineBounds[i];
            for(int j=0;j<t.lineCount;++j) {
                const auto& p=t.lineBounds[j];const int e=old.step;
                fits|=r.Valid() && r.left>=p.left-e && r.right<=p.right+e && r.top>=p.top-e && r.bottom<=p.bottom+e;
            }
            if(!fits)return reject("row-outside-slot",i,r.left,r.top,r.right,r.bottom);
        }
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
                    if(old.Get(x,y,true)){++expected[i];present[i]+=bright;owned=bright;}
                    if(old.Black(x,y)){++back[i];dark[i]+=black;}
                }
                if(panel && old.Black(x,y)){
                    const auto& p=t.sourcePanel;const int bin=4*(sx-p.left)/(p.right-p.left);
                    ++panelBack[bin];panelDark[bin]+=black;
                }
                if((panel || sy<seed.top || sy>=seed.bottom || owned) && bright && !old.Get(x,y) && ++added>3)return reject("added-ink",-1,sx,sy,v.luma,old.inkFloor);
                if(black)blackFloor=(std::min)(blackFloor,int(v.luma));
                const size_t idx=size_t(y)*old.width+x,w=idx/64;const uint64_t bit=uint64_t{1}<<(idx%64);
                ink->ownedInk[w]=(ink->ownedInk[w]&~bit)|(owned?bit:0);
                ink->rawInk[w]=(ink->rawInk[w]&~bit)|(bright?bit:0);
                ink->blackBacking[w]=(ink->blackBacking[w]&~bit)|(black?bit:0);
            }
        }
        for(int i=0;i<t.lineCount;++i){
            if(expected[i]<8 || present[i]*100<expected[i]*98)return reject("row-ink-coverage",i,-1,-1,present[i],expected[i]);
            if(back[i]<8 || dark[i]*100<back[i]*95)return reject("row-backing-coverage",i,-1,-1,dark[i],back[i]);
        }
        if(t.sourcePanel.Valid())for(int i=0;i<4;++i)if(panelBack[i]<4 || panelDark[i]*100<panelBack[i]*90)return reject("panel-backing-coverage",-1,-1,-1,panelDark[i],panelBack[i]);
        if(blackFloor>96)return reject("black-floor",-1,-1,-1,blackFloor,96);
        auto& out=c.text;
        out.detected=true;out.lineCount=t.lineCount;out.bounds=t.bounds;out.anchor=t.anchor;out.signature=t.signature;
        out.anchorSignature=t.anchorSignature;out.lineBounds=t.lineBounds;out.lineSignatures=t.lineSignatures;out.linePanels=t.linePanels;
        out.capturePanel=t.capturePanel;out.capturePanelMeasured=t.capturePanelMeasured;out.sourcePanel=t.sourcePanel;out.lineCapturePanels=t.lineCapturePanels;
        out.diagnosticReason="displayed-cue-current-pixels";c.glyphLocalProofReason=out.diagnosticReason;
        c.glyphLocalBlackFloor=blackFloor;c.ink=std::move(ink);c.continuityEvidence.reset();
        c.glyphLocalVerifiedBounds=seed.verified;c.glyphSupportIdentity=b;c.glyphSupportPolicy=c.policyGeneration;
        c.glyphSupportContinuity=c.continuityGeneration;c.glyphSupportTop=c.pictureTop;c.glyphSupportBottom=c.pictureBottom;
        const bool top=t.anchor.top+t.anchor.bottom<c.pictureTop+c.pictureBottom;
        c.glyphLocalTop=!c.sharedNativePhysicalSupport && top;c.glyphLocalBottom=!c.sharedNativePhysicalSupport && !top;
        return true;
    }
};
