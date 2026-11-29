#pragma once
#include <SubtitleCutPaste.h>
#include <SubtitleBoxLookahead.h>

// A worker-verified padding estimate may inform acquired backing coverage.
// The anchored backing later clips its repair candidates. It never supplies
// source capture, glyph ownership, physical picture or movie-framing authority.
inline bool ApplyCurrentSubtitleEstimatedCleanup(SubtitleCutPasteGeometry& g,
    const SubtitleBoxObservation& current, const ActivePictureFrameIdentity& identity)
{
    const auto& text=current.text;
    const auto& estimate=text.cleanupEstimate;
    if(!g.valid || g.pendingGlyphsOnly || !current.analyzed || !text.detected || text.held ||
        !estimate.Valid() || !text.cleanupEstimateSamples ||
        text.cleanupEstimateSource!=identity.acceptedSequence ||
        text.cleanupEstimateGeneration!=identity.transportGeneration ||
        !SameAnalysisFrameIdentity(current.identity,identity) ||
        text.cleanupEstimateContext!=std::array<uint64_t,10>{{identity.transportGeneration,
            identity.acceptedSequence,identity.sourceFrameNumber,identity.captureTimestamp,
            identity.sourceFormatGeneration,identity.viewportGeneration,identity.rendererGeneration,
            identity.analysisDomainKey,current.policyGeneration,current.continuityGeneration}} ||
        current.pendingRefresh || current.analysisRefresh ||
        estimate.left<0 || estimate.right>current.width ||
        estimate.top<current.pictureTop || estimate.bottom>current.pictureBottom ||
        g.pictureTop!=current.pictureTop || g.pictureBottom!=current.pictureBottom)
        return false;
    auto unite=[](const SubtitleBoxRect& a,const SubtitleBoxRect& b) {
        return !a.Valid()?b:SubtitleBoxRect{(std::min)(a.left,b.left),(std::min)(a.top,b.top),
            (std::max)(a.right,b.right),(std::max)(a.bottom,b.bottom)};
    };
    const auto combined=unite(g.generatedCleanup,estimate);
    auto common=combined;
    if(g.generatedCleanupRowCount>g.generatedCleanupRows.size())return false;
    if(g.generatedCleanupRowCount) {
        const int first=(std::min)(g.generatedCleanupRows[0].top,estimate.top);
        const int last=(std::max)(g.generatedCleanupRows[g.generatedCleanupRowCount-1].bottom,estimate.bottom);
        if(last-first>int(g.generatedCleanupRows.size())) {
            const auto contains=[&](const SubtitleBoxRect& r) {
                return r.Valid() && estimate.left<=r.left && estimate.top<=r.top &&
                    estimate.right>=r.right && estimate.bottom>=r.bottom;
            };
            if(!contains(g.generatedCleanup))return false;
            for(unsigned i=0;i<g.generatedCleanupRowCount;++i) {
                const auto& row=g.generatedCleanupRows[i];
                if(row.bottom!=row.top+1 || !contains(row))return false;
            }
            // The worker already authorized this entire rectangle. No row
            // expansion is needed when it contains every old cleanup pixel.
            g.generatedCleanup=estimate;g.generatedCleanupRows={};g.generatedCleanupRowCount=0;
            g.generatedCleanupExclusion=unite(g.generatedCleanupExclusion,combined);
            g.pictureIntrusion=true;return true;
        }
        std::array<SubtitleBoxRect,128> rows{};
        for(int y=first;y<last;++y) {
            auto& span=rows[size_t(y-first)];
            if(y>=estimate.top && y<estimate.bottom)span={estimate.left,y,estimate.right,y+1};
            for(unsigned i=0;i<g.generatedCleanupRowCount;++i) {
                const auto& old=g.generatedCleanupRows[i];
                if(old.Valid() && y>=old.top && y<old.bottom)span=unite(span,{old.left,y,old.right,y+1});
            }
            if(!span.Valid())return false;
        }
        common={rows[0].left,first,rows[0].right,last};
        for(int i=1;i<last-first;++i) {
            common.left=(std::max)(common.left,rows[size_t(i)].left);
            common.right=(std::min)(common.right,rows[size_t(i)].right);
        }
        if(!common.Valid())return false;
        g.generatedCleanupRows=rows;g.generatedCleanupRowCount=unsigned(last-first);
    }
    g.generatedCleanup=common;
    g.generatedCleanupExclusion=unite(g.generatedCleanupExclusion,combined);
    g.pictureIntrusion=true;
    return true;
}
