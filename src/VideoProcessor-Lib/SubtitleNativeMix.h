#pragma once
#include <ActivePictureDecisionTimeline.h>
#include <AnalysisLumaSource.h>
#include <algorithm>
#include <array>
#include <cstring>

// Mixing unmodified pixels does not require physical bar authority.
// This worker-only sample describes high-contrast strokes, not glyph ownership,
// caption absence, or a right to clean, crop or reuse any source pixels.
struct SubtitleNativeMix {
    ActivePictureFrameIdentity identity{};
    uint64_t policy=0,continuity=0,strokes=0;
    // A diagnostic only. A partial scan has no identity and can never
    // authorize mixing, caption absence or cleanup.
    enum class Scan { NotRequested, Ineligible, InvalidInput, WorkLimit, Complete };
    Scan scan=Scan::NotRequested;
    static SubtitleNativeMix Unverified(Scan reason) {
        SubtitleNativeMix result;
        result.scan=reason;
        return result;
    }

    template<class Observation>
    static bool Eligible(const Observation& o, bool verifiedPlanes=false) {
        // A retained plane can nominate a search, never certify an empty
        // picture. Check the same bounded raster as a full-height picture.
        const bool fullHeight=!o.inspectionCandidateUsed && !o.barAuthority &&
            !o.barEvidence.available && o.pictureTop==0 && o.pictureBottom==o.height &&
            o.barEvidence.top==0 && o.barEvidence.bottom==o.height;
        return (fullHeight || verifiedPlanes) && o.analyzed && !o.discontinuity && !o.cadenceSkipped &&
            !o.pendingRefresh && !o.analysisRefresh && !o.interveningGlyphs &&
            !o.barTrackingAuthority &&
            !o.currentAnchorUsesTrackedEdge && !o.sharedProbeDetected && !o.sharedProbeWorkLimit &&
            !o.pendingBarGlyphsVerified && !o.glyphLocalTop && !o.glyphLocalBottom &&
            !o.text.detected && !o.text.held && !o.text.confirmationPending && !o.text.workLimit &&
            !o.text.lineCount && !o.workerContinuation && o.barEvidence.samples &&
            o.width>=320 && o.height>=180 && o.width<=4096 && o.height<=2160;
    }

    template<class Observation>
    static SubtitleNativeMix Measure(const AnalysisLumaSource& s,const Observation& o,bool verifiedPlanes=false) {
        if(!Eligible(o,verifiedPlanes))return Unverified(Scan::Ineligible);
        if(!s.IsValid() || s.width!=o.width || s.height!=o.height ||
            !o.identity.acceptedSequence || !o.identity.transportGeneration || !o.identity.sourceFormatGeneration ||
            !o.policyGeneration || !o.continuityGeneration ||
            (s.generation!=o.identity.sourceFormatGeneration && s.generation!=o.identity.transportGeneration))
            return Unverified(Scan::InvalidInput);

        // At most 1024 x 270 samples, including centered HDMI text. Bound
        // processing of dense patterns and fail closed on incomplete reads.
        const int dx=(s.width+1023)/1024,dy=(s.height+269)/270;
        const int columns=(s.width+dx-1)/dx;
        const int span=(std::max)(8,columns/28);
        const bool planar=s.format==AnalysisLumaFormat::P010 || s.format==AnalysisLumaFormat::P210 ||
            s.format==AnalysisLumaFormat::DecodedDolbyVision422;
        std::array<AnalysisLumaSample,1024> row;
        // Source text commonly has a repeatable foreground code, even
        // over moving detail. Isolated edges of the picture lack that
        // local repetition. Retain locations, never source pixels.
        struct Cluster { unsigned last=0,run=0;uint64_t start=0; };
        std::array<Cluster,1024> ink{};
        uint64_t signature=14695981039346656037ull;
        // Budget the extra work, not the number of brightness crossings.
        // A fine texture can cross 280 thousands of times without a single
        // high-contrast stroke. The base pass reads at most 1024 x 270
        // samples. Allow two more passes' worth of probes in aggregate.
        constexpr unsigned maxProbes=2*1024*270;
        unsigned probes=0,strokesFound=0;
        auto add=[&](uint64_t value) {
            signature=(signature^value)*1099511628211ull;
            ++strokesFound;
        };
        for(int y=0;y<s.height;y+=dy) {
            const auto* data=s.data+size_t(y)*s.rowBytes;
            if(!planar && !s.SampleRow(y,0,dx,row.data(),columns))return Unverified(Scan::InvalidInput);
            auto sample=[&](int x) -> int {
                if(!planar)return row[x].luma;
                uint16_t word;
                std::memcpy(&word,data+size_t(x*dx)*2,sizeof(word));
                return word>>6;
            };
            // Permit an antialiased ramp up to three samples wide.
            // Skip flat runs; do extra work only at a possible leading edge.
            int previous=sample(0);
            for(int x=1;x<columns;++x) {
                const int value=sample(x),before=previous;
                previous=value;
                if(value<280 || (before>=280 && value-before<144))continue;
                // The two fixed look-behind reads are bounded per grid
                // sample. Count them together with variable-width probes.
                probes+=2;
                if(probes>maxProbes)return Unverified(Scan::WorkLimit);
                int low=before;
                for(int d=2;d<=3 && d<=x;++d)low=(std::min)(low,sample(x-d));
                if(low>208 && value-low<180)continue;
                int end=x+1,peak=value;
                while(end<columns && end-x<=span) {
                    if(++probes>maxProbes)return Unverified(Scan::WorkLimit);
                    const int level=sample(end);
                    if(level<=208 || peak-level>=180)break;
                    peak=(std::max)(peak,level);
                    ++end;
                }
                if(end==columns || end-x>span || peak-low<112 || peak-sample(end)<112)continue;
                // Across a lighter background a continuous ramp can repeat
                // its endpoint. Require a flat ink core in that case.
                if(low>208 && (end-x<2 || peak!=value || sample(x+1)!=peak))continue;
                // Reject broad highlights continuing at the same level
                // well beyond normal glyph height on both sides.
                if(end-x>columns/128) {
                    bool column=true;
                    for(int yy:{y-s.height/10,y+s.height/10}) {
                        if(yy<0 || yy>=s.height)continue;
                        // One coincidentally equal movie pixel must not
                        // remove a stroke from an otherwise stable cue.
                        for(int xx:{x,(x+end-1)/2,end-1}) {
                            AnalysisLumaSample probe;
                            if(++probes>maxProbes)return Unverified(Scan::WorkLimit);
                            if(!s.Sample(xx*dx,yy,probe))return Unverified(Scan::InvalidInput);
                            if(int(probe.luma)!=peak){column=false;break;}
                        }
                        if(!column)break;
                    }
                    if(column)continue;
                }
                // A flat, bright mark with matching dark flanks can be
                // shorter than a letter (e.g. an isolated dash).
                if(end-x>=2 && peak==value && sample(end-1)==peak &&
                    before<=208 && sample(end)==before) {
                    add((uint64_t(peak)<<40)|(uint64_t(y)<<24)|(uint64_t(x)<<12)|unsigned(end));
                    continue;
                }
                // Require six nearby observations of a foreground level
                // before including less certain (antialiased) strokes.
                auto& c=ink[peak];
                const unsigned pos=(unsigned(y)<<16)|(unsigned(x)<<6)|unsigned(end-x);
                if(unsigned(y)-(c.last>>16)>unsigned(dy*3) ||
                    std::abs(x-int((c.last>>6)&1023))>columns/4)c.run=0;
                c.last=pos;
                if(!c.run)c.start=14695981039346656037ull;
                if(c.run<5)c.start=(c.start^pos)*1099511628211ull;
                else {
                    if(c.run==5)add(c.start);
                    add((uint64_t(peak)<<32)|pos);
                }
                ++c.run;
            }
        }
        return {o.identity,o.policyGeneration,o.continuityGeneration,
            strokesFound?(signature?signature:1):0,Scan::Complete};
    }
};
