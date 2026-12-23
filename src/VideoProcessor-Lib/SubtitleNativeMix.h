#pragma once
#include <ActivePictureDecisionTimeline.h>
#include <AnalysisLumaSource.h>
#include <algorithm>
#include <array>
#include <cstring>

// Mixing unmodified full-height pictures does not require clean bar evidence.
// This worker-only sample describes high-contrast strokes, not glyph ownership,
// caption absence, or a right to clean, crop or reuse any source pixels.
struct SubtitleNativeMix {
    ActivePictureFrameIdentity identity{};
    uint64_t policy=0,continuity=0,strokes=0;

    template<class Observation>
    static bool Eligible(const Observation& o) {
        return o.analyzed && !o.discontinuity && !o.cadenceSkipped &&
            !o.pendingRefresh && !o.analysisRefresh && !o.interveningGlyphs &&
            !o.inspectionCandidateUsed && !o.barAuthority && !o.barTrackingAuthority &&
            !o.currentAnchorUsesTrackedEdge && !o.sharedProbeDetected && !o.sharedProbeWorkLimit &&
            !o.pendingBarGlyphsVerified && !o.glyphLocalTop && !o.glyphLocalBottom &&
            !o.text.detected && !o.text.held && !o.text.confirmationPending && !o.text.workLimit &&
            !o.text.lineCount && !o.workerContinuation && !o.barEvidence.available &&
            o.width>=320 && o.height>=180 && o.width<=4096 && o.height<=2160 &&
            o.pictureTop==0 && o.pictureBottom==o.height &&
            o.barEvidence.samples && o.barEvidence.top==0 && o.barEvidence.bottom==o.height;
    }

    template<class Observation>
    static SubtitleNativeMix Measure(const AnalysisLumaSource& s,const Observation& o) {
        if(!Eligible(o) || !s.IsValid() || s.width!=o.width || s.height!=o.height ||
            !o.identity.acceptedSequence || !o.identity.transportGeneration || !o.identity.sourceFormatGeneration ||
            !o.policyGeneration || !o.continuityGeneration ||
            (s.generation!=o.identity.sourceFormatGeneration && s.generation!=o.identity.transportGeneration))
            return {};

        // At most 1024 x 270 samples, including centered HDMI text. Bound
        // processing of dense patterns and fail closed on incomplete reads.
        const int dx=(s.width+1023)/1024,dy=(s.height+269)/270;
        const int columns=(s.width+dx-1)/dx;
        const int span=(std::max)(8,columns/28);
        const bool planar=s.format==AnalysisLumaFormat::P010 || s.format==AnalysisLumaFormat::P210 ||
            s.format==AnalysisLumaFormat::DecodedDolbyVision422;
        std::array<AnalysisLumaSample,1024> row;
        uint64_t signature=14695981039346656037ull;
        unsigned pairs=0,strokesFound=0;
        for(int y=0;y<s.height;y+=dy) {
            const auto* data=s.data+size_t(y)*s.rowBytes;
            if(!planar && !s.SampleRow(y,0,dx,row.data(),columns))return {};
            auto sample=[&](int x) -> int {
                if(!planar)return row[x].luma;
                uint16_t word;
                std::memcpy(&word,data+size_t(x*dx)*2,sizeof(word));
                return word>>6;
            };
            // Pair opposite edges across a local stroke. Permit a short
            // antialiased ramp between dark backing and a bright core.
            int rise=-span-1,previous=sample(0),lastDark=-4,lastLight=-4;
            int peak=0;
            for(int x=0;x<columns;++x) {
                const int value=sample(x);
                const bool dark=value<=160,light=value>=300;
                if((light && x-lastDark<=3) || (value>=440 && value-previous>=252)) {
                    rise=x;peak=value;lastDark=-4;
                }
                if(rise>=0 && x-rise<=span) {
                    peak=(std::max)(value,peak);
                    if((dark && x-lastLight<=3) || (previous>=440 && previous-value>=252)) {
                        if(++pairs>4096)return {};
                        // A broad highlight continuing unchanged far above
                        // and below a line is picture detail, not a glyph.
                        bool column=false;
                        if(x-rise>columns/128) {
                            column=true;
                            for(int yy:{y-s.height/10,y+s.height/10}) {
                                if(yy<0 || yy>=s.height)continue;
                                AnalysisLumaSample probe;
                                if(!s.Sample(((rise+x-1)/2)*dx,yy,probe))return {};
                                if(int(probe.luma)!=peak){column=false;break;}
                            }
                        }
                        if(!column) {
                            ++strokesFound;
                            signature^=(uint64_t(y)<<24)|(uint64_t(rise)<<12)|unsigned(x);
                            signature*=1099511628211ull;
                        }
                        rise=-span-1;
                    }
                }
                if(dark)lastDark=x;
                if(light)lastLight=x;
                previous=value;
            }
        }
        return {o.identity,o.policyGeneration,o.continuityGeneration,strokesFound?(signature?signature:1):0};
    }
};
