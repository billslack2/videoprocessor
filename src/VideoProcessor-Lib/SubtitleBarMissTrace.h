#pragma once
#include <SubtitleBoxLookahead.h>
#include <DebugLog.h>
#include <chrono>

// Diagnostic only. Keep the previous palette and stroke map independently of
// this frame's grouping, which can fail before producing a usable palette.
class SubtitleBarMissTrace {
    ActivePictureFrameIdentity reference{};
    uint64_t policy=0,continuity=0;
    SubtitleBoxRect box{};
    std::shared_ptr<const SubtitleInkSnapshot> ink;
    int top=0,bottom=0;
public:
    void Observe(const AnalysisLumaSource& src,const SubtitleBoxObservation& c) {
        if(!DebugLog::IsEnhancedLoggingEnabled() || c.discontinuity || !c.analyzed ||
            !c.sharedPicture.AvailableFor(c.identity,src.width,src.height)) {
            ink.reset();return;
        }
        const auto& movie=c.sharedPicture.bounds;
        const auto& id=c.identity;
        if(c.text.detected) {
            ink.reset();
            const auto& r=c.text.bounds;
            if(!c.text.held && !c.text.confirmationPending && c.ink && c.ink->paletteValid &&
                r.Valid() && (r.bottom<=movie.top || r.top>=movie.bottom)) {
                ink=c.ink;box=r;reference=id;policy=c.policyGeneration;
                continuity=c.continuityGeneration;top=movie.top;bottom=movie.bottom;
            }
            return;
        }
        if(!ink)return;
        if(id.transportGeneration!=reference.transportGeneration ||
            id.sourceFormatGeneration!=reference.sourceFormatGeneration ||
            id.rendererGeneration!=reference.rendererGeneration || id.viewportGeneration!=reference.viewportGeneration ||
            id.analysisDomainKey!=reference.analysisDomainKey || policy!=c.policyGeneration ||
            continuity!=c.continuityGeneration || top!=movie.top || bottom!=movie.bottom ||
            id.acceptedSequence<=reference.acceptedSequence ||
            id.acceptedSequence-reference.acceptedSequence>3 || id.sourceFrameNumber<=reference.sourceFrameNumber ||
            id.sourceFrameNumber-reference.sourceFrameNumber!=id.acceptedSequence-reference.acceptedSequence) {
            ink.reset();return;
        }
        const auto start=std::chrono::steady_clock::now();
        const int l=(std::max)(0,box.left-8),r=(std::min)(src.width,box.right+8);
        const int t=(std::max)(box.top>=bottom?bottom:0,box.top-8);
        const int b=(std::min)(box.bottom<=top?top:src.height,box.bottom+8);
        const int w=r-l,h=b-t;
        int samples=0,low=1024,peak=-1,aboveBlack=0,bright=0,owned=0,matched=0;
        SubtitleBoxRect extent{r,b,l,t};
        const char* status="budget";
        if(w>0 && h>0 && w<=2048 && w*h<=131072 && ink->step>0) {
            status="complete";
            std::array<AnalysisLumaSample,2048> row;
            auto grid=std::lower_bound(ink->sourceRows.begin(),ink->sourceRows.end(),t);
            for(int y=t;y<b;++y) {
                if(!src.SampleRow(y,l,1,row.data(),w)){status="sample-failed";break;}
                const bool gridRow=grid!=ink->sourceRows.end() && *grid==y;
                for(int x=l;x<r;++x) {
                    const auto& p=row[x-l];
                    low=(std::min)(low,int(p.luma));peak=(std::max)(peak,int(p.luma));
                    aboveBlack+=p.luma>ink->blackLimit;
                    const bool hit=p.luma>=ink->inkFloor && std::abs(int(p.chromaU)-ink->inkU)<=80 &&
                        std::abs(int(p.chromaV)-ink->inkV)<=80;
                    if(hit){++bright;extent.left=(std::min)(extent.left,x);extent.right=(std::max)(extent.right,x+1);
                        extent.top=(std::min)(extent.top,y);extent.bottom=(std::max)(extent.bottom,y+1);}
                    if(gridRow && x%ink->step==0 && ink->Get(x/ink->step,int(grid-ink->sourceRows.begin()),true)){
                        ++owned;matched+=hit;
                    }
                }
                if(gridRow)++grid;
                samples+=w;
            }
        }
        if(!bright)extent={};
        const double ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
        DebugLog::Log("VP bar cue miss: generation=%llu source=%llu source_frame=%llu seed=%llu age=%llu reason=%s status=%s roi=%d,%d-%d,%d samples=%d min_y=%d peak_y=%d black_limit=%d above_black=%d ink_floor=%d bright=%d bright_box=%d,%d-%d,%d matched=%d owned=%d work_ms=%.3f",
            id.transportGeneration,id.acceptedSequence,id.sourceFrameNumber,reference.acceptedSequence,
            id.acceptedSequence-reference.acceptedSequence,c.text.diagnosticReason,status,l,t,r,b,samples,
            samples?low:-1,peak,ink->blackLimit,aboveBlack,ink->inkFloor,bright,
            extent.left,extent.top,extent.right,extent.bottom,matched,owned,ms);
    }
};
