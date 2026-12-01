#pragma once

#include <SubtitleMeasurementWorker.h>
#include <algorithm>
#include <cstdint>
#include <memory>
#include <vector>

// Deterministic, non-movie UHD P210 subtitle fixture. It models a two-line
// caption over neutral near-black current pixels. The lower selected line
// crosses the accepted picture bottom; its terminal hook is picture-side.
// This is general phase coverage; the private native replay exposes the
// separate coarse-mask ownership omission.
struct TerminalCrossingFixture {
    static constexpr int Width=3840, Height=2160;
    static constexpr int PictureTop=276, PictureBottom=1884;
    std::vector<uint16_t> words;
    int phaseX=0, phaseY=0;

    TerminalCrossingFixture(int px=0,int py=0):
        words(size_t(Width)*Height*2,uint16_t(512<<6)),phaseX(px),phaseY(py) {
        std::fill(words.begin(),words.begin()+size_t(Width)*Height,uint16_t(12<<6));
        // P210 interleaved 4:2:2 chroma, neutral for all pixels.
        auto* uv=words.data()+size_t(Width)*Height;
        for(size_t i=0;i<size_t(Width)*Height;i+=2) {
            uv[i]=uint16_t(512<<6);uv[i+1]=uint16_t(512<<6);
        }
        DrawLine(1256,1680,25,54,36,96,phaseX,phaseY,false);
        DrawLine(979,1824,35,54,36,100,phaseX,phaseY,true);
        DrawPictureSideTerminal(2828+phaseX,1825+phaseY);
    }

    void SetY(int x,int y,uint16_t code) {
        if(x<0||x>=Width||y<0||y>=Height)return;
        words[size_t(y)*Width+x]=uint16_t(code<<6);
    }
    void SetUV(int x,int y,uint16_t u,uint16_t v) {
        if(x<0||x>=Width||y<0||y>=Height)return;
        const size_t base=size_t(Width)*Height+size_t(y)*Width+(x&~1);
        words[base]=uint16_t(u<<6);words[base+1]=uint16_t(v<<6);
    }
    void Fill(int left,int top,int right,int bottom,uint16_t code) {
        for(int y=top;y<bottom;++y)for(int x=left;x<right;++x)SetY(x,y,code);
    }
    AnalysisLumaSource Source(uint64_t generation=2) const {
        AnalysisLumaSource s;s.data=reinterpret_cast<const uint8_t*>(words.data());
        s.dataBytes=words.size()*sizeof(uint16_t);s.width=Width;s.height=Height;
        s.rowBytes=s.chromaRowBytes=size_t(Width)*2;s.format=AnalysisLumaFormat::P210;
        s.encoding=VideoFrameEncoding::UNKNOWN;s.colorspace=ColorSpace::BT_2020;
        s.range=AnalysisLumaRange::Limited;s.generation=generation;return s;
    }
    SubtitleBoxObservation Key(uint64_t sequence=100) const {
        SubtitleBoxObservation o;
        o.identity={1,sequence,sequence,sequence*417083,2,3,4};
        o.identity.analysisDomainKey=5;o.width=Width;o.height=Height;
        o.policyGeneration=11;o.continuityGeneration=21;o.nearBarDistance=20;
        o.scriptHint=SubtitleScriptHint::Latin;
        o.sharedPicture.required=true;o.sharedPicture.identity=o.identity;
        o.sharedPicture.bounds={0,PictureTop,Width,PictureBottom,Width,Height,
            double(Width)/(PictureBottom-PictureTop),ActivePictureBounds::BarAxes::TOP_BOTTOM};
        return o;
    }

private:
    void DrawHollowGlyph(int left,int top,int width,int height,int aa=0) {
        const int t=8;
        Fill(left,top,left+width,top+height,568);
        Fill(left+t,top+t,left+width-t,top+height-t,12);
        if(aa) {
            for(int y=top-1;y<top+height+1;++y)for(int x=left-1;x<left+width+1;++x) {
                if(x>=left&&x<left+width&&y>=top&&y<top+height)continue;
                if(x<0||y<0||x>=Width||y>=Height)continue;
                const bool borderPixel=(x==left-1||x==left+width||y==top-1||y==top+height);
                if(borderPixel)SetY(x,y,160);
            }
        }
    }
    void DrawLine(int left,int top,int count,int pitch,int glyphWidth,int glyphHeight,
        int px,int py,bool crossing) {
        for(int n=0;n<count;++n) {
            const int x=left+n*pitch+px,y=top+py;
            if(crossing && n==count-1) {
                // Terminal seed letter owns the full line extent but leaves
                // the picture-side question hook disconnected in native ink.
                Fill(x,y,x+8,y+8,568);
                Fill(x,y,x+8,y+glyphHeight,568);
                Fill(x,y+glyphHeight-8,x+glyphWidth,y+glyphHeight,568);
                Fill(x+glyphWidth-8,y+64,x+glyphWidth,y+glyphHeight-8,568);
            } else {
                DrawHollowGlyph(x,y,glyphWidth,glyphHeight,(n%5)==0?1:0);
            }
        }
    }
    void DrawPictureSideTerminal(int left,int top) {
        // Deterministic curved question-mark hook: a sampled cubic-like
        // centerline with an 8px white stroke and one native pixel of AA skirt.
        // At the captured lower-line coordinates it occupies 33x54 source
        // pixels, stays picture-side, and is disconnected from the last seed
        // glyph despite overlapping the seed rectangle.
        struct Pt { double x,y; };
        const Pt path[]={{4,10},{4,6},{7,4},{14,4},{21,4},{27,7},{28,12},
            {28,18},{27,22},{24,26},{21,29},{18,33},{17,38},{17,50}};
        const auto distance=[](double x,double y,const Pt& a,const Pt& b) {
            const double dx=b.x-a.x,dy=b.y-a.y,den=dx*dx+dy*dy;
            const double t=den?(std::max)(0.0,(std::min)(1.0,((x-a.x)*dx+(y-a.y)*dy)/den)):0.0;
            const double ex=x-(a.x+t*dx),ey=y-(a.y+t*dy);return ex*ex+ey*ey;
        };
        const int x0=left-1,x1=left+34,y0=top,y1=top+55;
        for(int y=y0;y<y1;++y)for(int x=x0;x<x1;++x) {
            if(x<0||y<0||x>=Width||y>=Height)continue;
            double d2=1e9;
            for(size_t i=1;i<std::size(path);++i)
                d2=(std::min)(d2,distance(x+0.5-left,y+0.5-top,path[i-1],path[i]));
            if(d2<=16.0)SetY(x,y,568);
            else if(d2<=25.0)SetY(x,y,160);
        }
    }
};

inline SubtitleBoxObservation MeasureTerminalCrossing(TerminalCrossingFixture& f) {
    auto source=f.Source();auto key=f.Key();
    SubtitleMeasurementSampler sampler;
    return sampler.Measure(source,key,{},24.0);
}
