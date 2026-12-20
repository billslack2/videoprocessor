#pragma once
#include <SubtitleCueSeed.h>

// Measurements only. A seed is an accepted caption from the renderer mailbox.
class SubtitleStrokeDiagnostics {
    using Seed=SubtitleCueSeed::Seed;
    struct Tap { int x,y; bool dark; };
    struct Guard { int x,y; bool narrow; };
    Seed seed{};
    std::vector<Tap> strokes;
    std::vector<Guard> guards;
    static bool Inside(const SubtitleBoxRect& b,int x,int y) {
        return x>=b.left && x<b.right && y>=b.top && y<b.bottom;
    }
public:
    void Reset() {seed={};strokes.clear();guards.clear();}
    void Learn(const Seed& s) {
        Reset();
        if(!s.ink || s.cue.lineCount<1 || s.cue.lineCount>3)return;
        const auto& ink=*s.ink;
        if(ink.step<=0 || ink.width>960 || ink.height>540 || ink.sourceRows.size()!=size_t(ink.height))return;
        int tallest=0;
        for(int i=0;i<s.cue.lineCount;++i) {
            const auto& b=s.cue.lineBounds[i];
            const int h=b.bottom-b.top,w=b.right-b.left;
            tallest=(std::max)(tallest,h);
            for(int horizontal=0;horizontal<3;++horizontal)for(int vertical=0;vertical<2;++vertical) {
                int best=INT_MAX;
                Tap winner[3]{};
                for(int y=b.top/ink.step;y<ink.height && ink.sourceRows[y]<b.bottom;++y) {
                    const int sy=ink.sourceRows[y];
                    if(sy<b.top || (sy-b.top)*2/h!=vertical)continue;
                    for(int x=(b.left+w*horizontal/3)/ink.step;x<ink.width && x*ink.step<b.left+w*(horizontal+1)/3;++x) {
                        if(x*ink.step<b.left || !ink.Get(x,y,true))continue;
                        int left=x,right=x;
                        const int reach=(std::max)(2,h/(4*ink.step));
                        while(left>x-reach && !ink.Black(left,y))--left;
                        while(right<x+reach && !ink.Black(right,y))++right;
                        if(!ink.Black(left,y)||!ink.Black(right,y))continue;
                        if(sy>=s.top && sy<s.bottom &&
                            (!Inside(s.cue.sourcePanel,left*ink.step,sy)||!Inside(s.cue.sourcePanel,right*ink.step,sy)))continue;
                        int score=std::abs(x*ink.step-(b.left+w*(2*horizontal+1)/6))+
                            std::abs(sy-(b.top+h*(2*vertical+1)/4));
                        if(score<best) {
                            best=score;winner[0]={x*ink.step,sy,false};
                            winner[1]={left*ink.step,sy,true};winner[2]={right*ink.step,sy,true};
                        }
                    }
                }
                if(best==INT_MAX){Reset();return;}
                strokes.insert(strokes.end(),winner,winner+3);
            }
        }
        const auto panel=s.cue.sourcePanel;
        auto expanded=panel;
        if(panel.Valid()){expanded.top-=2*tallest;expanded.bottom+=2*tallest;}
        // Fixed grid samples previously black locations. Thin additions can be missed.
        for(int y=0;y<ink.height;y+=6)for(int x=0;x<ink.width;x+=6) {
            const int sx=x*ink.step,sy=ink.sourceRows[y];
            const bool bar=sy<s.top || sy>=s.bottom;
            if((!bar && !Inside(expanded,sx,sy)) || !ink.Black(x,y))continue;
            bool inLine=false;
            for(int i=0;i<s.cue.lineCount;++i)inLine|=Inside(s.cue.lineBounds[i],sx,sy);
            if(!inLine)guards.push_back({sx,sy,bar || Inside(panel,sx,sy)});
        }
        seed=s;
    }
    void Compare(const AnalysisLumaSource& src,const SubtitleBoxObservation& o) const {
        if(!seed.ink)return;
        const auto& a=seed.identity;const auto& b=o.identity;
        if(o.discontinuity || a.transportGeneration!=b.transportGeneration || a.analysisDomainKey!=b.analysisDomainKey ||
            a.rendererGeneration!=b.rendererGeneration || a.viewportGeneration!=b.viewportGeneration ||
            a.sourceFormatGeneration!=b.sourceFormatGeneration || o.policyGeneration!=seed.policy ||
            o.continuityGeneration!=seed.continuity || b.acceptedSequence<=a.acceptedSequence ||
            b.acceptedSequence-a.acceptedSequence>48u*seed.stride || b.captureTimestamp<=a.captureTimestamp ||
            b.sourceFrameNumber<=a.sourceFrameNumber || b.sourceFrameNumber-a.sourceFrameNumber!=b.acceptedSequence-a.acceptedSequence ||
            o.width!=seed.width || o.height!=seed.height || o.pictureTop!=seed.top || o.pictureBottom!=seed.bottom)return;
        auto start=std::chrono::steady_clock::now();
        const auto& ink=*seed.ink;
        bool match=true,narrow=true,wide=true;
        int index=0,first=-1,failedRows=0; Tap failure{};AnalysisLumaSample measured{};
        for(auto p:strokes){
            AnalysisLumaSample v;if(!src.Sample(p.x,p.y,v))return;
            const bool pass=p.dark?v.luma<=ink.blackLimit:(v.luma>=ink.inkFloor && std::abs(int(v.chromaU)-ink.inkU)<=80 && std::abs(int(v.chromaV)-ink.inkV)<=80);
            if(!pass){match=false;failedRows|=1<<(index/18);if(first<0){first=index;failure=p;measured=v;}}
            ++index;
        }
        if(first>=0)DEBUGLOG_ENHANCED("VP stroke mismatch: generation=%llu source=%llu seed=%llu cue=%llu failed_row_mask=%d row_index=%d stroke_index=%d tap=%s xy=%d,%d yuv=%d,%d,%d ink_floor=%d black_limit=%d palette_uv=%d,%d chroma_tolerance=80",
            b.transportGeneration,b.acceptedSequence,a.acceptedSequence,seed.cue.cue,failedRows,first/18,(first%18)/3,
            first%3==0?"ink":first%3==1?"left-backing":"right-backing",failure.x,failure.y,int(measured.luma),int(measured.chromaU),int(measured.chromaV),ink.inkFloor,ink.blackLimit,ink.inkU,ink.inkV);
        if(match)for(auto p:guards){
            AnalysisLumaSample v;if(!src.Sample(p.x,p.y,v))return;
            if(v.luma>=ink.inkFloor){wide=false;if(p.narrow){narrow=false;break;}}
        }
        bool fits=o.text.detected && !o.text.workLimit && o.text.lineCount==seed.cue.lineCount;
        for(int i=0;fits && i<o.text.lineCount;++i){
            const auto& line=o.text.lineBounds[i];bool covered=false;
            for(int j=0;j<seed.cue.lineCount;++j){
                const auto& old=seed.cue.lineBounds[j];
                covered|=old.left<=line.left && old.right>=line.right && old.top<=line.top && old.bottom>=line.bottom;
            }
            fits&=covered;
        }
        const double ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
        DEBUGLOG_ENHANCED("VP subtitle stroke diagnostics: generation=%llu source=%llu source_frame=%llu capture_timestamp=%llu seed=%llu cue=%llu old_rows=%d full_rows=%d full_detected=%d full_complete=%d full_fits=%d anchors=%d narrow_reuse=%d wide_reuse=%d taps=%zu guard_points=%zu check_ms=%.3f authority=none",
            b.transportGeneration,b.acceptedSequence,b.sourceFrameNumber,b.captureTimestamp,a.acceptedSequence,seed.cue.cue,seed.cue.lineCount,o.text.lineCount,
            int(o.text.detected),int(o.analyzed && !o.text.workLimit && !o.analysisRefresh && !o.pendingRefresh),int(fits),int(match),int(match&&narrow),int(match&&wide),strokes.size(),guards.size(),ms);
    }
};
