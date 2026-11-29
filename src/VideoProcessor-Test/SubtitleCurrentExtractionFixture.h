#pragma once
#include "SubtitleTerminalCrossingFixture.h"
#include <SubtitleCutPaste.h>
#include <stdexcept>

// Real synthetic P210 pixels, current detector ownership and strict worker proof.
// Only blank measured-envelope margins are perturbed; glyph pixels are static.
// Moving picture pixels are deliberately outside the centered caption region.
struct CurrentExtractionFixture {
    TerminalCrossingFixture frame;
    SubtitleMeasurementSampler sampler;
    bool top=false;
    int lines=2;
    CurrentExtractionFixture(bool upper=false,int count=2):top(upper),lines(count) {
        if(lines==1)frame.Fill(1100,1600,2750,1800,12);
        if(lines==3)for(int n=0;n<19;++n) {
            const int x=1424+n*54;
            frame.Fill(x,1536,x+36,1632,568);frame.Fill(x+8,1544,x+28,1624,12);
        }
        // Three-line variant is a monochrome bitmap font; the one/two-line
        // variants and private native replay retain the original AA skirts.
        if(lines==3)for(auto& word:frame.words)if(word==uint16_t(160<<6))word=uint16_t(12<<6);
        if(lines==3)for(int y=frame.PictureTop;y<frame.PictureBottom;++y)
            for(int x=0;x<frame.Width;++x)
                if(x<900 || x>=2940 || y<1490)frame.SetY(x,y,250);
        if(top)for(int plane=0;plane<2;++plane)for(int y=0;y<frame.Height/2;++y) {
            auto a=frame.words.begin()+size_t(plane*frame.Height+y)*frame.Width;
            auto b=frame.words.begin()+size_t(plane*frame.Height+frame.Height-1-y)*frame.Width;
            std::swap_ranges(a,a+frame.Width,b);
        }
    }
    SubtitleBoxObservation Measure(uint64_t sequence,int edge=1,int margin=0) {
        frame.Fill(64,900,160,980,uint16_t(200+sequence%200));
        auto source=frame.Source();auto key=frame.Key(sequence);
        auto o=sampler.Measure(source,key,{},24.0);
        if(!o.text.detected || o.text.lineCount!=lines)throw std::runtime_error("synthetic current cue not detected completely");
        // Keep one unchanged broad candidate layout while varying only native
        // per-line extraction envelopes around the same owned glyph pixels.
        o.text.bounds={o.text.bounds.left-12,o.text.bounds.top-12,o.text.bounds.right+12,o.text.bounds.bottom+12};
        for(int row=0;row<o.text.lineCount;++row) {
            auto& r=o.text.lineBounds[row];
            if(edge==0)r.left-=margin;
            if(edge==1)r.right+=margin;
            if(edge==2)r.top-=margin;
            if(edge==3)r.bottom+=margin;
        }
        const auto proof=ProveCurrentSubtitleGlyphBacking(source,o.text,o.ink.get());
        if(!proof.accepted)throw std::runtime_error(proof.reason);
        o.glyphLocalVerifiedBounds=proof.verifiedBounds;
        if(!SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(o))throw std::runtime_error("missing exact current synthetic ownership");
        return o;
    }
    static SubtitleBoxPreview Preview(const SubtitleBoxObservation& o) {
        return SubtitleBoxLookahead::Resolve(&o,1,o.policyGeneration,o.continuityGeneration);
    }
    static bool SameRect(const SubtitleBoxRect& a,const SubtitleBoxRect& b) {
        return a.left==b.left && a.top==b.top && a.right==b.right && a.bottom==b.bottom;
    }
    static bool Contains(const SubtitleBoxRect& a,const SubtitleBoxRect& b) {
        return a.Valid() && b.Valid() && b.left>=a.left && b.top>=a.top && b.right<=a.right && b.bottom<=a.bottom;
    }
    static SubtitleCutPasteGeometry Compose(SubtitleCutPastePresentation& cutter,SubtitleLayoutAnchor& anchor,
        const SubtitleBoxResult& text,const SubtitleBoxPreview& p) {
        const SubtitleBoxPadding padding{75,35,25};
        auto g=cutter.Consume(text,p,padding,10);
        g=ApplySubtitleTextReduction(FitSubtitleToVisiblePicture(g,
            {p.current.sharedPicture.bounds.left,p.current.sharedPicture.bounds.top,
             p.current.sharedPicture.bounds.right,p.current.sharedPicture.bounds.bottom},10),30,padding,true,false);
        return anchor.Consume(g,text,p,padding,10,false);
    }
};
