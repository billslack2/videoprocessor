#pragma once
#include <SubtitleBoxLookahead.h>
#include <algorithm>
#include <array>
#include <cmath>

// Worker-local bounded padding history. Only independently finite measured
// cards train it; inferred cleanup never feeds back into the history.
class SubtitleBackingPaddingEstimate {
public:
    void Reset() { m_count=0;m_next=0;m_haveContext=false;m_cueValid=false; }
    void Apply(const AnalysisLumaSource& source,SubtitleBoxObservation& o) {
        auto& t=o.text;
        t.cleanupEstimate={};t.cleanupEstimateSamples=0;
        t.cleanupEstimateSource=t.cleanupEstimateGeneration=0;t.cleanupEstimateContext={};
        t.cleanupEstimateReason="ineligible";
        if(!m_haveContext || !CompatibleContext(m_context,o) || o.discontinuity) {
            Reset();m_context=o;m_context.ink.reset();m_context.text={};
            m_context.publishedPictureCaption.reset();m_context.publishedGuardCaption.reset();
            m_haveContext=true;
        }
        // QueuedCapture sources carry the source-format key, whereas the live
        // renderer representation carries transport generation. This worker
        // consumes only the queued representation; full context binds both.
        if(!source.IsValid()) {t.cleanupEstimateReason="source-unavailable";return;}
        if(source.generation!=o.identity.sourceFormatGeneration) {
            t.cleanupEstimateReason="queued-format-generation-mismatch";return;
        }
        if(!source.IsValid() ||
            source.width!=o.width || source.height!=o.height ||
            !o.analyzed || !t.detected || t.held || t.confirmationPending ||
            o.pendingRefresh || o.analysisRefresh || !o.ink || !o.ink->paletteValid ||
            o.ink->blackLimit<=0 || t.lineCount<1 || t.lineCount>3)return;
        SubtitleBoxRect glyph=t.lineBounds[0];int glyphHeight=0;
        for(int i=0;i<t.lineCount;++i) {
            const auto& r=t.lineBounds[i];if(!r.Valid())return;
            glyph.left=(std::min)(glyph.left,r.left);glyph.right=(std::max)(glyph.right,r.right);
            glyph.top=(std::min)(glyph.top,r.top);glyph.bottom=(std::max)(glyph.bottom,r.bottom);
            glyphHeight=(std::max)(glyphHeight,r.bottom-r.top);
        }
        if(glyphHeight<4 || glyph.left<0 || glyph.right>o.width ||
            std::abs(glyph.left+glyph.right-o.width)>o.width/5 ||
            o.ink->inkFloor-o.ink->blackLimit<80)return;
        glyph.top=(std::max)(glyph.top,o.pictureTop);
        glyph.bottom=(std::min)(glyph.bottom,o.pictureBottom);
        if(!glyph.Valid())return;
        if((std::min)(glyph.top-o.pictureTop,o.pictureBottom-glyph.bottom)>
            2*glyphHeight+o.nearBarDistance)return;
        const bool upper=glyph.top+glyph.bottom<o.pictureTop+o.pictureBottom;
        const auto priorEntries=m_entries;const size_t priorCount=m_count;
        const auto& proof=t.provenSourcePanel;
        const int proofLeft=glyph.left-proof.left,proofRight=proof.right-glyph.right;
        const bool reliableCurrentProofSides=proof.Valid() && proofLeft>=0 && proofRight>=0 &&
            proofLeft<=glyphHeight && proofRight<=glyphHeight &&
            std::abs(proofLeft-proofRight)<=glyphHeight/2+4;
        if(proof.Valid()) {
            const int top=glyph.top-proof.top,bottom=proof.bottom-glyph.bottom;
            const int left=glyph.left-proof.left,right=proof.right-glyph.right;
            // Reject scenery merges, asymmetric cards and oversized margins.
            // The proof includes its fixed sampling fringe; retain that small
            // safety allowance, bounded to one glyph height.
            const bool validTop=top>=0 && top<=glyphHeight;
            const bool validSides=reliableCurrentProofSides;
            const bool validBottom=bottom>=0 && bottom<=glyphHeight;
            if(validTop || validSides || validBottom) {
                Entry e;e.top=validTop?double(top)/glyphHeight:0;
                e.side=validSides?double((std::max)(left,right))/glyphHeight:0;
                e.bottom=validBottom?double(bottom)/glyphHeight:0;
                e.height=glyphHeight;e.inkU=o.ink->inkU;e.inkV=o.ink->inkV;
                e.inkFloor=o.ink->inkFloor;e.signature=t.signature;e.fromTop=upper;
                Remember(e,o.identity.acceptedSequence);
            }
            t.cleanupEstimateReason="finite-card-present";
        }
        double top=0,side=0,bottom=0;bool measuredTop=false,measuredSide=false,measuredBottom=false;
        if(reliableCurrentProofSides) {
            side=double((std::max)(proofLeft,proofRight))/glyphHeight;measuredSide=true;
        }
        if(proof.Valid() && glyph.top>=proof.top && glyph.top-proof.top<=glyphHeight) {
            top=double(glyph.top-proof.top)/glyphHeight;measuredTop=true;
        }
        if(proof.Valid() && proof.bottom>=glyph.bottom && proof.bottom-glyph.bottom<=glyphHeight) {
            bottom=double(proof.bottom-glyph.bottom)/glyphHeight;measuredBottom=true;
        }
        bool sampleUnavailable=false;
        unsigned edgeSamples=0;
        // Independently finite black margins on two whitespace rows can expose
        // stepped lower shoulders that a rectangular full-card proof misses.
        // Never follow a black run without an observed nonblack outside edge.
        auto facing=t.lineBounds[0];
        for(int i=1;i<t.lineCount;++i)if(upper ? t.lineBounds[i].top<facing.top :
            t.lineBounds[i].bottom>facing.bottom)facing=t.lineBounds[i];
        const int ys[2]={upper?facing.bottom+2:facing.top-2,upper?facing.bottom+4:facing.top-4};
        const int reach=2*glyphHeight,step=(std::max)(1,(reach+20)/21);
        auto finiteMargin=[&](int y,bool left,int& margin) {
            if(y<o.pictureTop || y>=o.pictureBottom)return false;
            const int origin=left?glyph.left-1:glyph.right,dir=left?-1:1;
            auto black=[&](int distance,bool& valid) {
                const int x=origin+dir*distance;
                AnalysisLumaSample p;
                valid=edgeSamples<104 && x>=0 && x<o.width;
                if(!valid)return false;
                ++edgeSamples;valid=source.Sample(x,y,p);sampleUnavailable|=!valid;
                return valid && p.luma<=o.ink->blackLimit;
            };
            bool valid=false;if(!black(0,valid) || !valid)return false;
            int lo=0,hi=0;
            for(int n=1;n<=21;++n) {
                hi=(std::min)(reach,n*step);
                const bool dark=black(hi,valid);if(!valid)return false;
                if(!dark)break;
                lo=hi;if(hi==reach) {margin=lo;return false;}
            }
            if(hi<=lo)return false;
            for(int n=0;n<4 && hi-lo>1;++n) {
                const int mid=(lo+hi)/2;const bool dark=black(mid,valid);if(!valid)return false;
                if(dark)lo=mid;else hi=mid;
            }
            margin=lo+1;return margin>0 && margin<=reach;
        };
        int margins[2][2]{};bool finite[2][2]{};
        for(int row=0;row<2;++row)for(int edge=0;edge<2;++edge)
            finite[row][edge]=finiteMargin(ys[row],edge==0,margins[row][edge]);
        bool nativeLeft=finite[0][0] && finite[1][0] && margins[0][0]<=glyphHeight && margins[1][0]<=glyphHeight && std::abs(margins[0][0]-margins[1][0])<=step;
        bool nativeRight=finite[0][1] && finite[1][1] && margins[0][1]<=glyphHeight && margins[1][1]<=glyphHeight && std::abs(margins[0][1]-margins[1][1])<=step;
        // If one side joins a much larger dark object, keep the smaller finite
        // side rather than either learning the shadow or vetoing its neighbour.
        if(nativeLeft && nativeRight && std::abs(margins[0][0]-margins[0][1])>glyphHeight/2+4) {
            if(margins[0][0]>margins[0][1])nativeLeft=false;else nativeRight=false;
        }
        const bool nativeSides=nativeLeft || nativeRight;
        if(nativeSides) {
            const int nativePadding=(std::max)(nativeLeft?(std::max)(margins[0][0],margins[1][0]):0,
                nativeRight?(std::max)(margins[0][1],margins[1][1]):0);
            side=(std::max)(side,double(nativePadding)/glyphHeight);measuredSide=true;
            // Only native edge corroboration can improve stored margins.
            Entry e;e.side=side;e.top=0;e.height=glyphHeight;e.inkU=o.ink->inkU;
            e.inkV=o.ink->inkV;e.inkFloor=o.ink->inkFloor;
            e.signature=t.signature;e.fromTop=upper;
            Remember(e,o.identity.acceptedSequence);
        }
        // Top backing can be independently finite even when one horizontal
        // side merges into scenery and the whole-card proof is unavailable.
        // Mirror this picture-facing path for top cues; at most52 fresh reads.
        unsigned topSamples=0;
        {
            auto topLine=t.lineBounds[0];
            for(int i=1;i<t.lineCount;++i)if(upper?t.lineBounds[i].bottom>topLine.bottom:t.lineBounds[i].top<topLine.top)topLine=t.lineBounds[i];
            const int samplingStep=SubtitleBoxDetector::SamplingStep(o.width,o.height);
            // Tight row ownership can begin below antialiased native strokes.
            // Start above the current accepted coarse glyph envelope as well.
            const int origin=upper?(std::max)(glyph.bottom,t.bounds.Valid()?t.bounds.bottom:glyph.bottom)+2*samplingStep:
                (std::min)(glyph.top,t.bounds.Valid()?t.bounds.top:glyph.top)-2*samplingStep;
            const int startOffset=upper?origin-glyph.bottom:glyph.top-origin,depth=glyphHeight-startOffset;
            const int verticalStep=(std::max)(1,(depth+20)/21);
            auto finiteTop=[&](int x,int& margin) {
                if(depth<=0 || origin<o.pictureTop || origin>=o.pictureBottom)return false;
                auto black=[&](int distance,bool& valid) {
                    const int y=origin+(upper?distance:-distance);AnalysisLumaSample p;
                    valid=topSamples<52 && y>=o.pictureTop && y<o.pictureBottom;
                    if(!valid)return false;
                    ++topSamples;valid=source.Sample(x,y,p);sampleUnavailable|=!valid;
                    return valid && p.luma<=o.ink->blackLimit;
                };
                bool valid=false;if(!black(0,valid) || !valid)return false;
                int lo=0,hi=0;
                for(int n=1;n<=21;++n) {
                    hi=(std::min)(depth,n*verticalStep);
                    const bool dark=black(hi,valid);if(!valid)return false;
                    if(!dark)break;
                    lo=hi;if(hi==depth)return false;
                }
                if(hi<=lo)return false;
                for(int n=0;n<4 && hi-lo>1;++n) {
                    const int mid=(lo+hi)/2;const bool dark=black(mid,valid);if(!valid)return false;
                    if(dark)lo=mid;else hi=mid;
                }
                margin=startOffset+lo;return margin>0 && margin<=glyphHeight;
            };
            int a=0,b=0;
            const bool first=finiteTop(topLine.left+(topLine.right-topLine.left)/3,a);
            const bool second=finiteTop(topLine.left+2*(topLine.right-topLine.left)/3,b);
            if(first || second) {
                // A column may merge into dark scenery above the card. Keep
                // the smaller finite margin on disagreement; an unresolved
                // neighbour cannot veto the other current finite boundary.
                const int measured=first && second ? (std::abs(a-b)<=samplingStep?
                    (std::max)(a,b):(std::min)(a,b)) : (first?a:b);
                const double observed=double(measured)/glyphHeight;
                if(upper) {bottom=(std::max)(bottom,observed);measuredBottom=true;}
                else {top=(std::max)(top,observed);measuredTop=true;}
                Entry e;if(upper)e.bottom=observed;else e.top=observed;e.height=glyphHeight;e.inkU=o.ink->inkU;e.inkV=o.ink->inkV;
                e.inkFloor=o.ink->inkFloor;e.signature=t.signature;e.fromTop=upper;Remember(e,o.identity.acceptedSequence);
            }
        }
        // For near-centred subtitles a single finite card edge nominates its
        // opposite edge about the native raster centre. This is not measured
        // padding and is never stored; current strips must still support it.
        if(nativeLeft!=nativeRight && std::abs(glyph.left+glyph.right-o.width)<=glyphHeight/2) {
            const int observed=nativeLeft?(std::max)(margins[0][0],margins[1][0]):
                (std::max)(margins[0][1],margins[1][1]);
            const int mirrored=nativeLeft?o.width-(glyph.left-observed)-glyph.right:
                glyph.left-(o.width-(glyph.right+observed));
            if(mirrored>0 && mirrored<=glyphHeight)side=(std::max)(side,double(mirrored)/glyphHeight);
        }
        double historyTop=0,historySide=0,historyBottom=0;
        for(size_t i=0;i<priorCount;++i) {
            const auto& e=priorEntries[i];
            if(e.fromTop!=upper || glyphHeight*4<e.height*3 || glyphHeight*3>e.height*4 ||
                std::abs(o.ink->inkU-e.inkU)>24 || std::abs(o.ink->inkV-e.inkV)>24 ||
                std::abs(o.ink->inkFloor-e.inkFloor)>100)continue;
            const auto fresh=[&](uint64_t source) {return source && o.identity.acceptedSequence>source &&
                o.identity.acceptedSequence-source<=600;};
            if(e.top>0 && fresh(e.topSource)) {historyTop=(std::max)(historyTop,e.top);}
            if(e.side>0 && fresh(e.sideSource)) {historySide=(std::max)(historySide,e.side);}
            if(e.bottom>0 && fresh(e.bottomSource)) {historyBottom=(std::max)(historyBottom,e.bottom);}
        }
        if(sampleUnavailable) {t.cleanupEstimateSamples=edgeSamples+topSamples;t.cleanupEstimateReason="native-sample-unavailable";return;}
        bool usedDefault=false;
        if(!measuredTop) {top=historyTop>0?historyTop:(upper?0.25:0.40);usedDefault|=historyTop<=0;}
        if(!measuredSide) {side=historySide>0?historySide:0.75;usedDefault|=historySide<=0;}
        if(!measuredBottom) {bottom=historyBottom>0?historyBottom:(upper?0.40:0.25);usedDefault|=historyBottom<=0;}
        // Five percent of the selected padding, never picture/raster dimensions.
        const int padTop=(std::min)(glyphHeight,int(std::ceil(top*glyphHeight*1.05)));
        const int padBottom=(std::min)(glyphHeight,int(std::ceil(bottom*glyphHeight*1.05)));
        const int padSide=(std::min)(glyphHeight,int(std::ceil(side*glyphHeight*1.05)));
        SubtitleBoxRect candidate{(std::max)(0,glyph.left-padSide),
            (std::max)(o.pictureTop,glyph.top-padTop),(std::min)(o.width,glyph.right+padSide),
            (std::min)(o.pictureBottom,glyph.bottom+padBottom)};

        candidate.top=(std::max)(candidate.top,o.pictureTop);
        candidate.bottom=(std::min)(candidate.bottom,o.pictureBottom);
        if(!candidate.Valid())return;
        // A single cue envelope stores coordinates only. Current glyph support
        // and bounded fresh samples remain mandatory; no old pixels are reused.
        const int jitter=SubtitleBoxDetector::SamplingStep(o.width,o.height);
        const bool sameCue=m_cueValid && o.identity.acceptedSequence>m_cueSource &&
            o.identity.acceptedSequence-m_cueSource<=600 && m_cueSignature==t.signature &&
            m_cueLines==t.lineCount && std::abs(m_cueInkU-o.ink->inkU)<=24 &&
            std::abs(m_cueInkV-o.ink->inkV)<=24 && std::abs(m_cueInkFloor-o.ink->inkFloor)<=100 && std::abs(m_cueGlyph.left-glyph.left)<=jitter &&
            std::abs(m_cueGlyph.right-glyph.right)<=jitter && std::abs(m_cueGlyph.top-glyph.top)<=jitter &&
            std::abs(m_cueGlyph.bottom-glyph.bottom)<=jitter;
        if(sameCue) {
            if(!measuredSide) {candidate.left=(std::min)(candidate.left,m_cueEnvelope.left);candidate.right=(std::max)(candidate.right,m_cueEnvelope.right);}
            if(!measuredTop)candidate.top=(std::min)(candidate.top,m_cueEnvelope.top);
            if(!measuredBottom)candidate.bottom=(std::max)(candidate.bottom,m_cueEnvelope.bottom);
        }
        candidate={(std::max)((std::max)(0,glyph.left-glyphHeight),candidate.left),
            (std::max)((std::max)(o.pictureTop,glyph.top-glyphHeight),candidate.top),
            (std::min)((std::min)(o.width,glyph.right+glyphHeight),candidate.right),
            (std::min)((std::min)(o.pictureBottom,glyph.bottom+glyphHeight),candidate.bottom)};
        // Verify each proposed margin independently. Rounded corners and
        // scenery ambiguity are allowed; a majority bright contradiction drops
        // only that edge. Missing native samples reject the whole observation.
        auto edgeRow=t.lineBounds[0];
        for(int i=1;i<t.lineCount;++i)if(upper?t.lineBounds[i].top<edgeRow.top:t.lineBounds[i].bottom>edgeRow.bottom)edgeRow=t.lineBounds[i];
        const int rowTop=(std::max)(glyph.top,edgeRow.top),rowBottom=(std::min)(glyph.bottom,edgeRow.bottom);
        const std::array<SubtitleBoxRect,4> strips{{
            {candidate.left,rowTop,glyph.left,rowBottom},
            {glyph.right,rowTop,candidate.right,rowBottom},
            {glyph.left,candidate.top,glyph.right,glyph.top},
            {glyph.left,glyph.bottom,glyph.right,candidate.bottom}}};
        unsigned samples=edgeSamples+topSamples;bool contradicted=false;
        for(size_t edge=0;edge<strips.size();++edge) {
            const auto& r=strips[edge];if(!r.Valid())continue;
            unsigned bright=0;
            for(int y=0;y<4;++y)for(int x=0;x<8;++x) {
                const int sx=r.left+(r.right-r.left)*(2*x+1)/16;
                const int sy=r.top+(r.bottom-r.top)*(2*y+1)/8;
                AnalysisLumaSample p;++samples;
                if(!source.Sample(sx,sy,p)) {t.cleanupEstimateSamples=samples;t.cleanupEstimateReason="added-strip-unavailable";return;}
                bright+=p.luma>o.ink->blackLimit;
            }
            if(bright>=16) {
                contradicted=true;
                if(edge==0)candidate.left=glyph.left;
                if(edge==1)candidate.right=glyph.right;
                if(edge==2)candidate.top=glyph.top;
                if(edge==3)candidate.bottom=glyph.bottom;
            }
        }
        t.cleanupEstimateSamples=samples;
        if(candidate.left==glyph.left && candidate.right==glyph.right && candidate.top==glyph.top && candidate.bottom==glyph.bottom) {
            t.cleanupEstimateReason="padding-bright-contradiction";m_cueValid=false;return;
        }
        m_cueEnvelope=candidate;m_cueGlyph=glyph;m_cueSignature=t.signature;
        m_cueLines=t.lineCount;m_cueInkU=o.ink->inkU;m_cueInkV=o.ink->inkV;m_cueInkFloor=o.ink->inkFloor;m_cueSource=o.identity.acceptedSequence;m_cueValid=true;
        t.cleanupEstimate=candidate;
        t.cleanupEstimateSource=o.identity.acceptedSequence;
        t.cleanupEstimateGeneration=o.identity.transportGeneration;
        const auto& id=o.identity;
        t.cleanupEstimateContext={id.transportGeneration,id.acceptedSequence,id.sourceFrameNumber,
            id.captureTimestamp,id.sourceFormatGeneration,id.viewportGeneration,id.rendererGeneration,
            id.analysisDomainKey,o.policyGeneration,o.continuityGeneration};
        t.cleanupEstimateReason=contradicted?"padding-partial-bright-contradiction":usedDefault?"glyph-relative-default":"current-black-prior-padding-5pct";
    }
private:
    struct Entry {double top=0,side=0,bottom=0;int height=0,inkU=512,inkV=512,inkFloor=0;uint64_t topSource=0,sideSource=0,bottomSource=0;std::array<uint64_t,16> signature{};bool fromTop=false;};
    void Remember(Entry e,uint64_t source) {
        // A weaker observation cannot renew an older larger margin. Each
        // independently measured axis keeps the age of its own maximum.
        for(size_t i=0;i<m_count;++i)if(m_entries[i].signature==e.signature && m_entries[i].height==e.height && m_entries[i].fromTop==e.fromTop &&
            std::abs(m_entries[i].inkU-e.inkU)<=24 && std::abs(m_entries[i].inkV-e.inkV)<=24 &&
            std::abs(m_entries[i].inkFloor-e.inkFloor)<=100) {
            auto& old=m_entries[i];
            if(e.top>0 && e.top>=old.top) {old.top=e.top;old.topSource=source;}
            if(e.side>0 && e.side>=old.side) {old.side=e.side;old.sideSource=source;}
            if(e.bottom>0 && e.bottom>=old.bottom) {old.bottom=e.bottom;old.bottomSource=source;}
            return;
        }
        if(e.top>0)e.topSource=source;
        if(e.side>0)e.sideSource=source;
        if(e.bottom>0)e.bottomSource=source;
        m_entries[m_next]=e;m_next=(m_next+1)%m_entries.size();
        m_count=(std::min)(m_count+1,m_entries.size());
    }
    static bool CompatibleContext(const SubtitleBoxObservation& a,const SubtitleBoxObservation& b) {
        const auto& x=a.identity;const auto& y=b.identity;
        return a.width==b.width && a.height==b.height && a.pictureTop==b.pictureTop && a.pictureBottom==b.pictureBottom &&
            a.policyGeneration==b.policyGeneration && a.continuityGeneration==b.continuityGeneration &&
            a.scriptHint==b.scriptHint && a.nearBarDistance==b.nearBarDistance &&
            x.transportGeneration==y.transportGeneration && x.sourceFormatGeneration==y.sourceFormatGeneration &&
            x.analysisDomainKey==y.analysisDomainKey && x.viewportGeneration==y.viewportGeneration &&
            x.rendererGeneration==y.rendererGeneration;
    }
    std::array<Entry,8> m_entries{};size_t m_count=0,m_next=0;
    SubtitleBoxObservation m_context;bool m_haveContext=false;
    SubtitleBoxRect m_cueEnvelope,m_cueGlyph;std::array<uint64_t,16> m_cueSignature{};
    uint64_t m_cueSource=0;int m_cueLines=0,m_cueInkU=512,m_cueInkV=512,m_cueInkFloor=0;bool m_cueValid=false;
};
