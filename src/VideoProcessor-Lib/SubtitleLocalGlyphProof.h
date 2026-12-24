#pragma once
#include <SubtitleBoxDetector.h>
#include <algorithm>
#include <bitset>
#include <cstdlib>

// The accepted per-line measurements own extraction. The overall cue bounds
// may be frozen by tracking, so they must not clip current verified glyphs or
// their antialias fringe. Picture capture still requires measured card ownership;
// this guard cannot grant subtitle/bar eligibility or change display padding.
inline std::array<SubtitleBoxRect,3> SubtitleGlyphCaptureLines(
    const SubtitleBoxResult& text,int width,int height)
{
    std::array<SubtitleBoxRect,3> lines{};
    const int leading=SubtitleBoxDetector::SamplingStep(width,height)-1;
    constexpr int fringe=2; // Native antialias pixels; never configured display padding.
    for(int i=0;i<text.lineCount && i<3;++i) {
        const auto& line=text.lineBounds[i];
        if(!line.Valid())continue;
        lines[i]={(std::max)(0,line.left-leading-fringe),
            (std::max)(0,line.top-leading),
            (std::min)(width,line.right+fringe),
            (std::min)(height,line.bottom)};
    }
    return lines;
}
inline SubtitleBoxRect SubtitleMeasuredGlyphBounds(const SubtitleBoxResult& text,int width,int height)
{
    SubtitleBoxRect glyphs{};
    for(const auto& line:SubtitleGlyphCaptureLines(text,width,height)) {
        if(!line.Valid())continue;
        if(!glyphs.Valid())glyphs=line;
        else glyphs={(std::min)(glyphs.left,line.left),(std::min)(glyphs.top,line.top),
            (std::max)(glyphs.right,line.right),(std::max)(glyphs.bottom,line.bottom)};
    }
    return glyphs;
}

// Current-pixel caption support for a subtitle placement plane only. This
// certificate never proves a physical bar edge or an active-picture crop.
struct SubtitleLocalGlyphProof
{
    bool accepted = false;
    int mismatchX=-1,mismatchY=-1,mismatchLuma=-1;
    int blackFloor = 0; // Minimum freshly sampled neutral-dark support code.
    SubtitleBoxRect verifiedBounds;
    const char* reason = "invalid-candidate";
};

inline SubtitleLocalGlyphProof ProveLocalSubtitleGlyphBacking(
    const AnalysisLumaSource& source, const SubtitleBoxResult& text,
    const SubtitleInkSnapshot* ink, int plane, bool bottom)
{
    SubtitleLocalGlyphProof result;
    if (!source.IsValid() || !text.detected || text.held || text.workLimit ||
        !text.anchor.Valid() || !text.bounds.Valid() || !ink ||
        !ink->rawEvidenceComplete || !ink->paletteValid ||
        ink->step!=SubtitleBoxDetector::SamplingStep(source.width,source.height) ||
        ink->width<=0 || ink->height<=0 ||
        ink->sourceRows.size()!=size_t(ink->height) ||
        ink->ownedInk.empty() || ink->ownedInk.size()!=ink->rawInk.size() ||
        !text.nearBarEligibilityMeasured || !text.nearBarEligible ||
        text.lineCount<1 || text.lineCount>3 ||
        plane<=0 || plane>=source.height) return result;
    const auto& a=text.anchor;
    const auto& box=text.bounds;
    if(box.left<0 || box.top<0 || box.right>source.width ||
        box.bottom>source.height ||
        box.right-box.left>source.width*4/5 ||
        box.bottom-box.top>source.height/3) {
        result.reason="unbounded-cue-bounds";return result;
    }
    const int minimumGlyphWidth=(std::max)(8*ink->step,
        (std::min)(source.width/12,2*(a.bottom-a.top)));
    if (!(a.top<plane && a.bottom>plane) || a.left<box.left ||
        a.right>box.right || a.top<box.top || a.bottom>box.bottom ||
        a.right-a.left<minimumGlyphWidth || a.right-a.left>source.width*4/5 ||
        std::abs(a.left+a.right-source.width)>source.width/3) {
        result.reason="no-centered-crossing-glyph";return result;
    }
    const int step=ink->step;
    if(bottom?plane<source.height*2/3:plane>source.height/3) {
        result.reason="interior-aperture";return result;
    }
    // Match only the native extraction fringe (sample leading pixels and two
    // antialias pixels), then prove every sampled part of that full rectangle.
    const SubtitleBoxRect verified{
        (std::max)(0,box.left-step-1),
        (std::max)(0,box.top-step+1),
        (std::min)(source.width,box.right+2),box.bottom};
    const int firstX=(verified.left+step-1)/step,lastX=(verified.right-1)/step;
    const int columns=lastX-firstX+1;
    if(columns<9 || uint64_t(columns)*uint64_t((verified.bottom-verified.top+step-1)/step+2)>64000) {
        result.reason="local-work-limit";return result;
    }
    // Every source row and column claimed by verifiedBounds is sampled here.
    // The detector's 3x3 owned mask covers only antialiasing next to its
    // accepted strokes; all other pixels must be neutral dark backing.
    unsigned tested[2]{},dark[2]{},owned[2]{},rows[2]{};
    unsigned exactAnchorInk[2]{},currentAnchorInk[2]{};
    unsigned tileTested[2][3]{},tileDark[2][3]{};
    int maxBadRun[2]{};
    int firstRow=source.height,lastRow=-1,priorRow=-1;
    bool ownedOnPictureSide=false,ownedOnBarSide=false;
    const int blackLimit=(std::min)(96,(std::max)(32,ink->blackLimit+12));
    for(int iy=0;iy<ink->height;++iy) {
        const int y=ink->sourceRows[size_t(iy)];
        if(y<verified.top || y>=verified.bottom)continue;
        if(priorRow>=0 && y-priorRow>2*step) {
            result.reason="unread-local-row";return result;
        }
        priorRow=y;firstRow=(std::min)(firstRow,y);lastRow=(std::max)(lastRow,y);
        const int side=bottom?(y>=plane):(y<plane);
        ++rows[side];
        unsigned rowTested=0,rowDark=0;
        int badRun=0;
        for(int ix=firstX;ix<=lastX;++ix) {
            const int x=ix*step;
            AnalysisLumaSample pixel;
            if(!source.Sample(x,y,pixel)) {result.reason="sample-failed";return result;}
            bool stroke=false;
            for(int dy=-1;dy<=1 && !stroke;++dy)
                for(int dx=-1;dx<=1;++dx)
                    if(ink->Get(ix+dx,iy+dy,true)) {stroke=true;break;}
            if(stroke) {
                ++owned[side];badRun=0;
                if(x>=a.left && x<a.right && y>=a.top && y<a.bottom &&
                    ink->Get(ix,iy,true)) {
                    ++exactAnchorInk[side];
                    const bool currentBright=pixel.luma>=ink->inkFloor &&
                        std::abs(int(pixel.chromaU)-ink->inkU)<=80 &&
                        std::abs(int(pixel.chromaV)-ink->inkV)<=80;
                    currentAnchorInk[side]+=currentBright;
                    if(currentBright) {
                        if(side)ownedOnBarSide=true;else ownedOnPictureSide=true;
                    }
                }
                continue;
            }
            const bool neutral=std::abs(int(pixel.chromaU)-512)<=48 &&
                std::abs(int(pixel.chromaV)-512)<=48;
            const bool black=neutral && pixel.luma<=blackLimit;
            ++tested[side];++rowTested;dark[side]+=black;rowDark+=black;
            const int tile=(std::min)(2,(ix-firstX)*3/columns);
            ++tileTested[side][tile];tileDark[side][tile]+=black;
            if(black)badRun=0;
            else {++badRun;maxBadRun[side]=(std::max)(maxBadRun[side],badRun);}
        }
        if(rowTested>=8 && rowDark*100<rowTested*80) {
            result.reason="row-backing-not-dark";return result;
        }
    }
    if(firstRow>verified.top+step || lastRow<verified.bottom-step-1 ||
        !ownedOnPictureSide || !ownedOnBarSide) {
        result.reason="unread-or-unowned-crossing";return result;
    }
    for(int side=0;side<2;++side) {
        int supportedTiles=0;
        for(int tile=0;tile<3;++tile)
            supportedTiles+=tileTested[side][tile]>=8 &&
                tileDark[side][tile]*100>=tileTested[side][tile]*80;
        if(exactAnchorInk[side]<2 || currentAnchorInk[side]<2 ||
            currentAnchorInk[side]*100<exactAnchorInk[side]*80) {
            result.reason="current-owned-glyph-unproved";return result;
        }
        if(owned[side]*100>(owned[side]+tested[side])*50) {
            result.reason="insufficient-unowned-backing";return result;
        }
        if(rows[side]<2 || tested[side]<24 || owned[side]<2 ||
            supportedTiles<2 || dark[side]*100<tested[side]*85 ||
            maxBadRun[side]>4) {
            result.reason="local-backing-unproved";return result;
        }
    }
    result.accepted=true;
    result.reason="current-glyph-local-backing";
    result.verifiedBounds=verified; // The full returned rectangle was just sampled.
    return result;
}


// On a black-backed line a dense internal hyphen may be excluded by the
// terminal-dash grouping rule. Name only the complete raw component from this
// source. A failed enclosure, missing neighbor or a second mark stays unknown.
inline std::shared_ptr<const SubtitleInkSnapshot> CurrentInfixDashInk(
    const AnalysisLumaSource& source,const SubtitleBoxResult& text,const SubtitleInkSnapshot& ink,int px,int py,size_t& samplesUsed,size_t sampleBudget,
    const SubtitleBoxRect& picture={})
{
    const int step=ink.step;
    if(step<1 || step>8 || ink.sourceRows.size()!=size_t(ink.height) ||
        !text.topSearchComplete || !text.bottomSearchComplete || !text.nearBarEligible ||
        !text.capturePanelMeasured || text.lineCount<1 || text.lineCount>3 || px<0 || py<0)return {};
    const auto row=std::lower_bound(ink.sourceRows.begin(),ink.sourceRows.end(),py);
    if(row==ink.sourceRows.end() || *row!=py)return {};
    const int ix=px/step,iy=int(row-ink.sourceRows.begin());
    int x=-1,y=-1;
    for(int dy=-1;dy<=1 && x<0;++dy)for(int dx=-1;dx<=1;++dx)
        if(ink.Get(ix+dx,iy+dy) && !ink.Get(ix+dx,iy+dy,true)){x=ix+dx;y=iy+dy;break;}
    if(x<0)return {};
    int l=x,r=x,t=y,b=y;
    while(x-l<12 && ink.Get(l-1,y))--l;
    while(r-x<12 && ink.Get(r+1,y))++r;
    while(y-t<5 && ink.Get(x,t-1))--t;
    while(b-y<5 && ink.Get(x,b+1))++b;
    const int w=r-l+1,h=b-t+1;
    if(h<2 || h>4 || w<2*h || w>12 || l<2 || r+2>=ink.width || t<2 || b+2>=ink.height)return {};
    for(int yy=t-1;yy<=b+1;++yy)for(int xx=l-1;xx<=r+1;++xx) {
        const bool inside=xx>=l && xx<=r && yy>=t && yy<=b;
        if(ink.Get(xx,yy)!=inside || ink.Get(xx,yy,true))return {};
    }
    const SubtitleBoxRect ring{(l-2)*step,ink.sourceRows[t-2],(r+2)*step+1,ink.sourceRows[b+2]+1};
    int line=-1;
    const auto contains=[](const SubtitleBoxRect& a,const SubtitleBoxRect& z) {
        return a.Valid() && z.left>=a.left && z.right<=a.right && z.top>=a.top && z.bottom<=a.bottom;
    };
    for(int i=0;i<text.lineCount;++i)if(contains(text.lineBounds[i],ring)) {
        if(line>=0)return {};
        line=i;
    }
    if(line<0)return {};
    if(!contains(text.capturePanel,ring)) {
        // A crossing line's measured panel stops at the picture edge. A
        // hyphen extending into the adjoining letterbox must stay inside
        // the current anchor and between that same panel's side edges.
        // Its entire picture-side collar must remain in the measured
        // interior. Neither the panel nor cleanup authority grows.
        const auto& panel=text.lineCapturePanels[line];
        const auto& a=text.anchor;
        if(!picture.Valid() || picture.top<0 || picture.bottom>source.height ||
            !panel.Valid() || !contains(a,ring) || ring.left<panel.left || ring.right>panel.right)return {};
        const bool bottom=ring.bottom>picture.bottom && a.top<picture.bottom && ring.top>=panel.top &&
            panel.top<picture.bottom && panel.bottom>=picture.bottom;
        const bool top=ring.top<picture.top && a.bottom>picture.top && ring.bottom<=panel.bottom &&
            panel.bottom>picture.top && panel.top<=picture.top;
        if(!bottom && !top)return {};
    }
    const auto& box=text.lineBounds[line];
    const int height=box.bottom-box.top;
    if(w*step>height/2 || h*step>height/5 ||
        std::abs(ink.sourceRows[b]+ink.sourceRows[t]-box.top-box.bottom)>height/2)return {};
    // Substantial neighboring strokes must flank the mark on both sides in
    // this same line, above and below its center. A leading/trailing dash or
    // isolated scene dash cannot acquire the old row.
    for(int dir:{-1,1}) {
        int above=0,below=0;
        for(int yy=(std::max)(0,t-4);yy<=(std::min)(ink.height-1,b+4);++yy) {
            const int sy=ink.sourceRows[yy];if(sy<box.top || sy>=box.bottom)continue;
            for(int d=1;d<=height/(2*step);++d) {
                const int xx=(dir<0?l:r)+dir*d;
                if(xx*step>=box.left && xx*step<box.right && ink.Get(xx,yy,true)) {
                    above+=yy<t;below+=yy>b;break;
                }
            }
        }
        if(above<2 || below<2)return {};
    }
    // Verify a closed dark collar in native pixels, including positions
    // skipped by the detector grid. This applies on both sides of
    // the picture edge.
    const int dark=(std::min)(96,(std::max)(32,ink.blackLimit+12));
    const int rw=ring.right-ring.left,rh=ring.bottom-ring.top;
    if(rw<=0 || rh<=0 || rw>128 || rh>64 || rw*rh>2048 ||
        samplesUsed>sampleBudget || size_t(rw*rh)>sampleBudget-samplesUsed)return {};
    samplesUsed+=size_t(rw*rh);
    int firstCore=ring.bottom,lastCore=ring.top,leftCore=ring.right,rightCore=ring.left,corePixels=0;
    std::array<AnalysisLumaSample,128> samples;
    for(int yy=ring.top;yy<ring.bottom;++yy) {
        if(!source.SampleRow(yy,ring.left,1,samples.data(),rw))return {};
        int rowFirst=ring.right,rowLast=ring.left,rowCore=0;
        for(int xx=ring.left;xx<ring.right;++xx) {
            const auto& v=samples[xx-ring.left];
            const bool collar=xx<ring.left+2 || xx>=ring.right-2 || yy<ring.top+2 || yy>=ring.bottom-2;
            if(collar && (v.luma>dark || std::abs(int(v.chromaU)-512)>48 || std::abs(int(v.chromaV)-512)>48))return {};
            if(v.luma>dark && (std::abs(int(v.chromaU)-ink.inkU)>32 || std::abs(int(v.chromaV)-ink.inkV)>32))return {};
            if(v.luma>=ink.inkFloor) {
                rowFirst=(std::min)(rowFirst,xx);rowLast=xx;++rowCore;
            }
        }
        if(rowCore) {
            // A dash has a single continuous bright run on each occupied row.
            if(rowCore!=rowLast-rowFirst+1 || (corePixels && yy!=lastCore+1))return {};
            firstCore=(std::min)(firstCore,yy);lastCore=yy;
            leftCore=(std::min)(leftCore,rowFirst);rightCore=(std::max)(rightCore,rowLast);
            corePixels+=rowCore;
        }
    }
    const int coreWidth=rightCore-leftCore+1,coreHeight=lastCore-firstCore+1;
    if(coreHeight<2 || coreWidth<2*coreHeight || coreWidth>height/2 ||
        corePixels*4<3*coreWidth*coreHeight)return {};
    auto corrected=std::make_shared<SubtitleInkSnapshot>(ink);
    for(int yy=t;yy<=b;++yy)for(int xx=l;xx<=r;++xx) {
        const size_t bit=size_t(yy)*ink.width+xx;
        corrected->ownedInk[bit/64]|=uint64_t{1}<<(bit%64);
    }
    return corrected;
}

// Prove a dim grid sample at the tip of a slanted glyph using actual native
// pixels. A short fringe must meet a bright core, which in turn must connect
// to a current owned core sample in the same measured line.
inline bool ConnectedCurrentGlyphFringe(const AnalysisLumaSource& source,const SubtitleBoxResult& text,
    const SubtitleInkSnapshot& ink,int px,int py,size_t& samples,size_t budget)
{
    if(ink.step<2 || ink.step>8 || px<0 || py<0 || ink.sourceRows.size()!=size_t(ink.height))return false;
    SubtitleBoxRect line;
    for(int i=0;i<text.lineCount && i<3;++i) {
        const auto& r=text.lineBounds[i];
        if(px>=r.left && px<r.right && py>=r.top && py<r.bottom) {
            if(line.Valid())return false;
            line=r;
        }
    }
    if(!line.Valid())return false;
    const int radius=2*ink.step;
    const int l=(std::max)(line.left,px-radius),r=(std::min)(line.right,px+radius+1);
    const int t=(std::max)(line.top,py-radius),b=(std::min)(line.bottom,py+radius+1);
    const int w=r-l,h=b-t;
    if(w<=0 || h<=0 || samples>budget || size_t(w*h)>budget-samples)return false;
    samples+=w*h;
    // 0 blocked, 1 fringe, 2 core, 3 owned current core. Clear a cell as
    // soon as it enters either queue. The two walks share this fixed buffer.
    std::array<uint8_t,33*33> cells{};
    std::array<uint16_t,33*33> queue;
    std::array<AnalysisLumaSample,33> row;
    const int dark=(std::min)(96,(std::max)(32,ink.blackLimit+12));
    auto gy=std::lower_bound(ink.sourceRows.begin(),ink.sourceRows.end(),t);
    for(int y=t;y<b;++y) {
        if(!source.SampleRow(y,l,1,row.data(),w))return false;
        const bool gridY=gy!=ink.sourceRows.end() && *gy==y;
        for(int x=l;x<r;++x) {
            const auto& p=row[x-l];
            if(p.luma<=dark || std::abs(int(p.chromaU)-ink.inkU)>32 ||
                std::abs(int(p.chromaV)-ink.inkV)>32)continue;
            const bool owns=gridY && x%ink.step==0 &&
                ink.Get(x/ink.step,int(gy-ink.sourceRows.begin()),true);
            cells[(y-t)*w+x-l]=p.luma<ink.inkFloor?1:owns?3:2;
        }
        if(gridY)++gy;
    }
    const int origin=(py-t)*w+px-l;
    if(cells[origin]!=1)return false;
    int begin=0,end=1,cores=w*h;
    queue[0]=static_cast<uint16_t>(origin);cells[origin]=0;
    // Grow through at most one sampling step of connected antialias fringe.
    // Save reached bright cells at the opposite end for a core-only walk.
    for(int depth=0;depth<ink.step && begin<end;++depth) {
        const int stop=end;
        while(begin<stop) {
            const int cell=queue[begin++],x=cell%w,y=cell/w;
            for(int yy=(std::max)(0,y-1);yy<=(std::min)(h-1,y+1);++yy)
                for(int xx=(std::max)(0,x-1);xx<=(std::min)(w-1,x+1);++xx) {
                    const int n=yy*w+xx;
                    if(cells[n]==3)return true;
                    if(cells[n]==2)queue[--cores]=static_cast<uint16_t>(n);
                    else if(cells[n]==1)queue[end++]=static_cast<uint16_t>(n);
                    cells[n]=0;
                }
        }
    }
    for(int i=w*h-1;i>=cores;--i) {
        const int cell=queue[i],x=cell%w,y=cell/w;
        for(int yy=(std::max)(0,y-1);yy<=(std::min)(h-1,y+1);++yy)
            for(int xx=(std::max)(0,x-1);xx<=(std::min)(w-1,x+1);++xx) {
                const int n=yy*w+xx;
                if(cells[n]==3)return true;
                if(cells[n]==2){queue[--cores]=static_cast<uint16_t>(n);cells[n]=0;}
            }
    }
    return false;
}
// One very low-energy neutral impulse inside a measured opaque caption card
// can be slightly above the sampled dark cutoff. Inspect the native collar;
// never publish ownership, or use the impulse to satisfy dark backing counts.
inline bool IsolatedCurrentBackingNoise(const AnalysisLumaSource& source,const SubtitleBoxResult& text,
    const SubtitleInkSnapshot& ink,int px,int py,size_t& samples,size_t budget)
{
    constexpr int radius=2;
    const auto inside=[&](const SubtitleBoxRect& r) {
        return px-radius>=r.left && px+radius<r.right && py-radius>=r.top && py+radius<r.bottom;
    };
    if(!text.capturePanelMeasured || !inside(text.capturePanel) || samples>budget || 25>budget-samples)return false;
    bool withinLine=false;
    for(int i=0;i<text.lineCount && i<3;++i)withinLine|=inside(text.lineBounds[i]);
    if(!withinLine)return false;
    const int dark=(std::min)(96,(std::max)(32,ink.blackLimit+12));
    const int peak=(std::min)({64,dark+16,ink.inkFloor/4});
    int count=0,excess=0;samples+=25;
    for(int y=-radius;y<=radius;++y) {
        std::array<AnalysisLumaSample,5> row;
        if(!source.SampleRow(py+y,px-radius,1,row.data(),5))return false;
        for(int x=-radius;x<=radius;++x) {
            const auto& v=row[x+radius];
            if(std::abs(int(v.chromaU)-512)>8 || std::abs(int(v.chromaV)-512)>8 || v.luma>peak)return false;
            if(x==0 && y==0 && v.luma<=dark)return false;
            if(v.luma<=dark)continue;
            if(std::abs(x)==radius || std::abs(y)==radius || ++count>2)return false;
            excess+=v.luma-dark;
        }
    }
    return count>0 && excess<=24;
}

struct SubtitleLocalGlyphRepairs {
    std::shared_ptr<const SubtitleInkSnapshot> dashInk;
    bool connectedFringe=false,isolatedBacking=false;
};

// Geometry-neutral worker proof for a caption found using established native
// geometry. Only CURRENT detector-owned glyphs and the surrounding sampled
// backing are checked; no physical edge, absence outside this rectangle, or
// AR authority is inferred. The caller binds the result to its exact source
// identity and geometry revision. verifiedBounds is sampled support, not an
// exhaustive native-pixel ownership mask for arbitrary shader extraction.
inline SubtitleLocalGlyphProof ProveCurrentSubtitleGlyphBacking(
    const AnalysisLumaSource& source, const SubtitleBoxResult& text,
    const SubtitleInkSnapshot* ink, size_t maxSamples=64000, bool allowNativeFringe=false,
    const SubtitleBoxRect& acceptedPicture={},SubtitleLocalGlyphRepairs* repairs=nullptr)
{
    SubtitleLocalGlyphProof result;
    if(!source.IsValid() || !text.detected || text.held || text.confirmationPending ||
        text.workLimit || !text.bounds.Valid() || !text.anchor.Valid() || !ink ||
        !ink->rawEvidenceComplete || !ink->paletteValid ||
        !text.nearBarEligibilityMeasured || !text.nearBarEligible ||
        text.lineCount<1 || text.lineCount>3)return result;
    const int step=ink->step;
    const auto& box=text.bounds;
    const auto& anchor=text.anchor;
    if(step<1 || step>8 || step!=SubtitleBoxDetector::SamplingStep(source.width,source.height) ||
        ink->width<1 || ink->width>960 || ink->height<1 || ink->height>540 ||
        ink->width!=(source.width+step-1)/step || ink->height!=(source.height+step-1)/step ||
        ink->sourceRows.size()!=size_t(ink->height) ||
        ink->inkFloor<0 || ink->inkFloor>1023 || ink->blackLimit<0 || ink->blackLimit>=ink->inkFloor ||
        ink->inkU<0 || ink->inkU>1023 || ink->inkV<0 || ink->inkV>1023) {
        result.reason="invalid-grid-or-palette";return result;
    }
    const size_t words=(size_t(ink->width)*ink->height+63)/64;
    if(ink->rawInk.size()!=words || ink->ownedInk.size()!=words) {
        result.reason="invalid-ink-mask";return result;
    }
    for(size_t i=0;i<words;++i)if(ink->ownedInk[i]&~ink->rawInk[i]) {
        result.reason="invalid-ink-ownership";return result;
    }
    if(box.left<0 || box.top<0 || box.right>source.width || box.bottom>source.height ||
        box.right-box.left>source.width*4/5 || box.bottom-box.top>source.height/3 ||
        anchor.left<box.left || anchor.top<box.top || anchor.right>box.right || anchor.bottom>box.bottom) {
        result.reason="unbounded-current-cue";return result;
    }
    for(int line=0;line<text.lineCount;++line) {
        const auto& r=text.lineBounds[line];
        if(!r.Valid() || r.left<box.left || r.top<box.top || r.right>box.right || r.bottom>box.bottom) {
            result.reason="invalid-current-line";return result;
        }
    }
    // Use the compositor's per-line native fringe, never display padding.
    const auto verified=SubtitleMeasuredGlyphBounds(text,source.width,source.height);
    // The detector's capture/card envelopes can include an inferred bridge
    // to the AR plane. This proof certifies current glyph capture only; a
    // broader current finite-card proof owns cleanup independently.
    const int firstX=(verified.left+step-1)/step,lastX=(verified.right-1)/step;
    const int columns=lastX-firstX+1;
    int firstRow=source.height,lastRow=-1,rowCount=0;
    for(int iy=0;iy<ink->height;++iy) {
        const int y=ink->sourceRows[size_t(iy)];
        if(y<0 || y>=source.height || (iy &&
            (y<=ink->sourceRows[size_t(iy-1)] || y-ink->sourceRows[size_t(iy-1)]>2*step))) {
            result.reason="invalid-source-rows";return result;
        }
        if(y>=verified.top && y<verified.bottom) {
            firstRow=(std::min)(firstRow,y);lastRow=y;++rowCount;
        }
    }
    const size_t budget=(std::min)(maxSamples,size_t(64000));
    if(columns<3 || rowCount<2 || !budget || size_t(columns)*size_t(rowCount)>budget) {
        result.reason="local-work-limit";return result;
    }
    if(firstRow>verified.top+step || lastRow<verified.bottom-step-1) {
        result.reason="unread-local-row";return result;
    }
    const auto inLine=[&](int x,int y,int line) {
        const auto& r=text.lineBounds[line];
        return x>=r.left && x<r.right && y>=r.top && y<r.bottom;
    };
    const auto ownedAt=[&](int ix,int iy) {
        if(ix<0 || iy<0 || ix>=ink->width || iy>=ink->height || !ink->Get(ix,iy,true))return false;
        for(int line=0;line<text.lineCount;++line)
            if(inLine(ix*step,ink->sourceRows[size_t(iy)],line))return true;
        return false;
    };
    // In a known bar a few detached current ink samples can belong to a line
    // without forming separate recognized glyphs. Accumulate horizontal support
    // in the existing backing traversal; each bin is half a line height wide.
    struct LineInkSupport {
        std::bitset<960> letters, marks;
        unsigned markSamples=0;
        int binWidth=1;
    };
    std::array<LineInkSupport,3> support{};
    // Evaluate each measured row separately. The other row of a backed
    // caption can be in the movie even when this one is wholly in the bar.
    std::array<bool,3> barLine{};
    if(acceptedPicture.Valid() && acceptedPicture.top>=0 && acceptedPicture.bottom<=source.height)
        for(int i=0;i<text.lineCount;++i) {
            const auto& line=text.lineBounds[i];
            barLine[i]=line.bottom<=acceptedPicture.top || line.top>=acceptedPicture.bottom;
            support[i].binWidth=(std::max)(1,(line.bottom-line.top)/(2*step));
        }
    unsigned lineOwned[3]{},lineBacking[3]{},lineRows[3]{};
    unsigned tiles[3]{},tested=0,backing=0,nonblack=0;
    size_t samples=0;
    int currentBlackFloor=1023;
    const int blackLimit=(std::min)(96,(std::max)(32,ink->blackLimit+12));
    for(int iy=0;iy<ink->height;++iy) {
        const int y=ink->sourceRows[size_t(iy)];
        if(y<verified.top || y>=verified.bottom)continue;
        bool lineHasOwned[3]{};
        for(int ix=firstX;ix<=lastX;++ix) {
            AnalysisLumaSample pixel;
            if(samples>=budget) {result.reason="local-work-limit";return result;}
            ++samples;
            if(!source.Sample(ix*step,y,pixel)) {result.reason="sample-failed";return result;}
            ++tested;
            const bool palette=std::abs(int(pixel.chromaU)-ink->inkU)<=80 &&
                std::abs(int(pixel.chromaV)-ink->inkV)<=80;
            const bool owned=ownedAt(ix,iy);
            if(owned) {
                // Native component recovery can own an antialiased edge below
                // the grouping threshold. Require a current bright core within
                // one sampling step, in the SAME line; a black/erased sample or
                // a neighboring line/picture cannot supply that proof.
                bool currentCore=palette && pixel.luma>=ink->inkFloor;
                if(!currentCore && palette && pixel.luma>blackLimit) {
                    for(int radius=1;radius<=(std::max)(1,step-1) && !currentCore;++radius)
                        for(int dy=-1;dy<=1 && !currentCore;++dy)
                            for(int dx=-1;dx<=1 && !currentCore;++dx) {
                                if(!dx && !dy)continue;
                                const int x=ix*step+dx*radius,yy=y+dy*radius;
                                bool sameLine=false;
                                for(int line=0;line<text.lineCount;++line)
                                    sameLine|=inLine(ix*step,y,line) && inLine(x,yy,line);
                                if(!sameLine)continue;
                                if(samples>=budget) {result.reason="local-work-limit";return result;}
                                ++samples;AnalysisLumaSample core;
                                currentCore=source.Sample(x,yy,core) && core.luma>=ink->inkFloor &&
                                    std::abs(int(core.chromaU)-ink->inkU)<=32 &&
                                    std::abs(int(core.chromaV)-ink->inkV)<=32;
                            }
                }
                if(!currentCore) {
                    result.reason="current-owned-glyph-unproved";
                    result.mismatchX=ix*step;result.mismatchY=y;result.mismatchLuma=pixel.luma;
                    return result;
                }
                ++nonblack;
                for(int line=0;line<text.lineCount;++line)if(inLine(ix*step,y,line)) {
                    ++lineOwned[line];lineHasOwned[line]=true;
                    if(barLine[line])support[line].letters.set(ix/support[line].binWidth);
                }
                continue;
            }
            const bool dark=pixel.luma<=blackLimit &&
                std::abs(int(pixel.chromaU)-512)<=48 && std::abs(int(pixel.chromaV)-512)<=48;
            if(dark) {
                currentBlackFloor=(std::min)(currentBlackFloor,int(pixel.luma));
                ++backing;++tiles[(std::min)(2,(ix-firstX)*3/columns)];
                for(int line=0;line<text.lineCount;++line)
                    if(inLine(ix*step,y,line))++lineBacking[line];
                continue;
            }
            // Allow current palette-compatible antialias fringe immediately
            // beside an owned sample, never unrelated brightness/colored scene.
            bool adjacent=false;
            for(int dy=-1;dy<=1 && !adjacent;++dy)for(int dx=-1;dx<=1;++dx)
                adjacent |= ownedAt(ix+dx,iy+dy);
            if(allowNativeFringe && palette && !adjacent && pixel.luma<ink->inkFloor) {
                // A complete caption card can contain a narrow antialiased
                // stroke whose bright core falls between detector grid points.
                // Check the actual neighboring pixels before rejecting its fringe.
                for(int dx=1;dx<step && !adjacent;++dx)
                    for(int sign : {-1,1}) {
                        const int x=ix*step+sign*dx;
                        bool withinLine=false;
                        for(int line=0;line<text.lineCount;++line)withinLine|=inLine(x,y,line);
                        if(!withinLine)continue;
                        if(samples>=budget) {result.reason="local-work-limit";return result;}
                        ++samples;
                        AnalysisLumaSample core;
                        adjacent|=source.Sample(x,y,core) && core.luma>=ink->inkFloor &&
                            std::abs(int(core.chromaU)-ink->inkU)<=32 &&
                            std::abs(int(core.chromaV)-ink->inkV)<=32;
                    }
            }
            if(repairs && palette && !adjacent) {
                if(pixel.luma<ink->inkFloor) {
                    if(!repairs->isolatedBacking &&
                        IsolatedCurrentBackingNoise(source,text,*ink,ix*step,y,samples,budget))
                        repairs->isolatedBacking=adjacent=true;
                    else if(ConnectedCurrentGlyphFringe(source,text,*ink,ix*step,y,samples,budget))
                        repairs->connectedFringe=adjacent=true;
                }
                if(!adjacent && !repairs->dashInk) {
                    auto mark=CurrentInfixDashInk(source,text,*ink,ix*step,y,samples,budget,acceptedPicture);
                    if(mark) {
                        repairs->dashInk=std::move(mark);ink=repairs->dashInk.get();
                        // The nomination starts within one grid step of this
                        // sample. It validated each newly owned native core.
                        adjacent=true;
                    }
                }
            }
            if(palette && !adjacent) {
                for(int line=0;line<text.lineCount;++line)if(barLine[line] && inLine(ix*step,y,line)) {
                    auto& row=support[line];
                    row.marks.set(ix/row.binWidth);
                    ++row.markSamples;
                    adjacent=true;
                    break;
                }
            }
            if(!palette || !adjacent) {
                result.reason="unowned-local-pixel-not-dark";
                result.mismatchX=ix*step;result.mismatchY=y;result.mismatchLuma=pixel.luma;return result;
            }
            ++nonblack;
        }
        for(int line=0;line<text.lineCount;++line)lineRows[line]+=lineHasOwned[line];
    }
    for(int line=0;line<text.lineCount;++line)
        if(lineOwned[line]<6 || lineRows[line]<2 || lineBacking[line]<24) {
            result.reason="current-line-support-incomplete";return result;
        }
    for(int line=0;line<text.lineCount;++line)if(barLine[line]) {
        const auto& row=support[line];
        if(!row.markSamples)continue;
        const auto neighbors=row.letters | (row.letters<<1) | (row.letters>>1);
        const auto nearLetters=neighbors | (neighbors<<2) | (neighbors>>2);
        if((row.marks & ~nearLetters).any() || row.markSamples*8>lineOwned[line]) {
            result.reason="unsupported-detached-line-ink";
            return result;
        }
    }
    int supportedTiles=0;
    for(int tile=0;tile<3;++tile)supportedTiles+=tiles[tile]>=8;
    if(backing<48 || supportedTiles<2 || nonblack*2>tested) {
        result.reason="insufficient-unowned-backing";return result;
    }
    result.accepted=true;result.blackFloor=currentBlackFloor;
    result.reason="current-glyph-union-backing";
    result.verifiedBounds=verified;
    return result;
}

// Recovery already sampled the card and matched this frame's glyphs. A
// physical acquisition box can nevertheless omit the last native antialias
// pixels. Check only the missing strips at native resolution. Never certify
// missing line interiors, new bright strokes, or a wider cleanup envelope.
inline bool VerifyRecoveredSubtitleFringe(const AnalysisLumaSource& source,
    const SubtitleBoxResult& text,const SubtitleInkSnapshot& ink,
    SubtitleBoxRect& verified,size_t remaining)
{
    const auto capture=SubtitleMeasuredGlyphBounds(text,source.width,source.height);
    if(!verified.Valid() || !capture.Valid() || text.lineCount<1 || text.lineCount>3 ||
        ink.step<1 || ink.step>8 || ink.step!=SubtitleBoxDetector::SamplingStep(source.width,source.height) ||
        !text.nearBarEligibilityMeasured || !text.nearBarEligible)return false;
    for(int i=0;i<text.lineCount;++i) {
        const auto& r=text.lineBounds[i];
        if(!r.Valid() || r.left<verified.left || r.right>verified.right ||
            r.top<verified.top || r.bottom>verified.bottom)return false;
    }
    const int dark=(std::min)(96,(std::max)(32,ink.blackLimit+12));
    auto fringe=text;
    fringe.lineBounds=SubtitleGlyphCaptureLines(text,source.width,source.height);
    const auto strip=[&](int x0,int y0,int x1,int y1) {
        if(x1<=x0 || y1<=y0)return true;
        const size_t n=size_t(x1-x0)*size_t(y1-y0);
        if(n>remaining)return false;
        remaining-=n;
        for(int y=y0;y<y1;++y)for(int x=x0;x<x1;++x) {
            AnalysisLumaSample p;
            if(!source.Sample(x,y,p))return false;
            if(p.luma<=dark && std::abs(int(p.chromaU)-512)<=48 &&
                std::abs(int(p.chromaV)-512)<=48)continue;
            size_t used=0;
            if(!ConnectedCurrentGlyphFringe(source,fringe,ink,x,y,used,remaining))return false;
            remaining-=used;
        }
        return true;
    };
    const int top=(std::max)(capture.top,verified.top);
    if(!strip(capture.left,capture.top,capture.right,top) ||
        !strip(capture.left,top,verified.left,capture.bottom) ||
        !strip(verified.right,top,capture.right,capture.bottom))return false;
    verified=capture;
    return true;
}
