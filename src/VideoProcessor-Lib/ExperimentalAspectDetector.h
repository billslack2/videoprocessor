#pragma once
// VP-0230: measured geometry. History/ratios rank hypotheses, never create edges.
#include "MatteChroma.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <utility>
namespace ExperimentalAspect {
enum class Kind { Unknown, Bars, FullRaster };
struct Edge { int depth=0, uncertainty=0, matte=0, matteP90=0; double support=0,contrast=0,noise=0,darkness=0,score=0; };
struct Pixel { int luma=0, u=512, v=512; };
// Preserve the luminance-only reader used by shadow diagnostics and spatial
// fixtures. A native reader supplies all three channels in the same fetch.
template<class Read,class = void>
struct PixelReader {
    static constexpr bool hasChroma=false;
    static bool Sample(Read& read,int x,int y,Pixel& p){return read(x,y,p.luma);}
};
template<class Read>
struct PixelReader<Read,decltype(void(std::declval<Read&>()(0,0,std::declval<Pixel&>())))> {
    static constexpr bool hasChroma=true;
    static bool Sample(Read& read,int x,int y,Pixel& p){return read(x,y,p);}
};
// Ten-bit source-code bounds. Retain legitimate lifted bars through black+108
// and compression noise; a stable middle gray is insufficient proof of matte.
constexpr int MaxMatteElevation=144;
constexpr int MaxOpposingMatteDifference=64;
struct Prior { int width=0,height=0,left=0,top=0,right=0,bottom=0; bool valid=false; };
struct Result {
    Kind kind=Kind::Unknown;
    int left=0,top=0,right=0,bottom=0;
    Edge edges[4];
    double score=0,fullScore=0,symmetry=0,ratioSupport=0;
    size_t samples=0, chromaSamples=0; bool complete=false, budgetExhausted=false;
    // Diagnostics only. Acceptance is one-based and cleared on veto/incomplete work.
    unsigned pairAttempts[2]{}, acceptedPairAttempt[2]{};
    // Structured current-pixel support ranks a full-extent hypothesis; an
    // unsupported edge remains unknown, never a fabricated picture certificate.
    bool nativePerimeterMeasured=false;
    bool fullExtentQualified=false, pictureEdgeSupported[4]{};
    bool structuredRows[2]{};
    double unpairedBoundarySupport[4]{}, fullExtentScore=0;
    // Axis indices follow the directional scans (horizontal X, vertical Y).
    bool opposingMatteQualified[2]{}, exteriorPictureConflict[2]{};
    int pictureRowDepth[2]{}, crossedSeamDepth[2]{};
    bool onlyPictureRowConflict=false;
    bool tintedBand[4]{}, tintedRasterEdge[4]{};
    const char* reason="invalid-source";
};
inline double Unit(double x){return (std::max)(0.0,(std::min)(1.0,x));}
// An abrupt inward rise can corroborate a raised matte. Compare it with both
// the exterior texture and the elevation above the source black level.
inline double MatteEvidence(double darkness, double rise, double spread, int floor, int black) {
    const double elevation = (std::max)(0, floor - black);
    return (std::max)(darkness, Unit((rise - 2 * spread) / (32 + elevation)));
}
template<size_t N> inline int Median(std::array<int,N> a,size_t n){std::sort(a.begin(),a.begin()+n);return a[n/2];}
inline double RatioSupport(double ar){
    constexpr double ratios[]={1.33,1.43,1.66,1.78,1.85,1.90,2,2.20,2.35,2.39,2.40,2.55,2.76};
    double support=0;for(double r:ratios)support=(std::max)(support,Unit(1-std::abs(ar/r-1)/.015));return support;
}
// Used only after current picture crosses a rejected inset boundary. All
// four sides need independent pixel evidence before replacing that geometry.
template<class Read>
bool MeasurePicturePerimeter(int width, int height, int nominalBlack, Read& evidencePixel,
    const bool& failed, std::array<Edge,4>& perimeter) {
    bool verified = true;
    for (int side = 0; side < 4 && verified && !failed; ++side) {
        const bool row = side % 2 != 0;
        const int across = row ? width : height, extent = row ? height : width;
        const int limit = (std::min)(32, extent / 64);
        constexpr int lanes = 48;
        const auto readLine = [&](int depth, std::array<int,lanes>& values) {
            const int at = side < 2 ? depth : extent - 1 - depth;
            bool black = true;
            for (int i = 0; i < lanes && !failed; ++i) {
                const int a = (2*i+1)*across/(2*lanes);
                const Pixel p = evidencePixel(row ? a : at, row ? at : a);
                values[i] = p.luma;
                black = black && std::abs(p.luma-nominalBlack)<=8 &&
                    std::abs(p.u-512)<=12 && std::abs(p.v-512)<=12;
            }
            return black;
        };
        std::array<int,lanes> line{}, inner{};
        int depth = 0;
        while (depth < limit && !failed && readLine(depth,line)) ++depth;
        if (failed || depth >= limit) { verified = false; break; }
        // Include the soft transition at the first nonblack line.
        // Look just inside it for repeated, spatially distributed
        // texture at two depths. Flat lifted gray cannot qualify.
        readLine(depth+2,line);
        readLine(depth+8,inner);
        int populated = 0, rises = 0, falls = 0;
        unsigned regions = 0;
        for (int i=0; i<lanes; ++i) {
            if ((std::min)(line[i],inner[i]) <= nominalBlack+12) continue;
            ++populated;
            if (i==0) continue;
            int a=line[i]-line[i-1], b=inner[i]-inner[i-1];
            if (a>=8 && b>=8) ++rises;
            else if (a<=-8 && b<=-8) ++falls;
            else continue;
            regions |= 1u << (4*i/lanes);
        }
        verified = populated >= lanes*3/4 && rises >= 2 && falls >= 2 &&
            (regions & (regions-1)) != 0;
        perimeter[side].depth = depth;
        perimeter[side].matte = nominalBlack;
        perimeter[side].support = double(populated)/lanes;
    }
    return verified && !failed;
}
// Test a disputed horizontal strip for dim two-dimensional picture detail.
// Compare a local left/right gradient on two nearby rows. A lifted level,
// a straight line, and a caption confined to the middle cannot supply it.
template<class Read>
int DimPictureRowDepth(int width, int height, bool bottom, int depth,
    int nominalBlack, Read& pixel, const bool& failed) {
    if (depth < 32 || width < 192) return 0;
    constexpr int lanes = 48;
    const int offset = (std::max)(1, width / 480);
    const int rowGap = (std::max)(1, (std::min)(3, depth / 32));
    std::array<unsigned,lanes> seen{};
    int texturedRows = 0, firstDepth = 0;
    for (int band = 0; band < 4 && !failed; ++band) {
        const int d = (2 * band + 1) * depth / 8;
        const int y = bottom ? height - 1 - d : d;
        const int next = bottom ? y - rowGap : y + rowGap;
        unsigned quarters = 0;
        int matches = 0;
        for (int lane = 0; lane < lanes && !failed; ++lane) {
            const int x = (2 * lane + 1) * width / (2 * lanes);
            const int left = pixel(x-offset,y), right = pixel(x+offset,y);
            if (std::abs(right-left) < 12 || (std::max)(left,right) > nominalBlack+MaxMatteElevation) continue;
            const int nextLeft = pixel(x-offset,next), nextRight = pixel(x+offset,next);
            if ((std::max)(nextLeft,nextRight) > nominalBlack+MaxMatteElevation ||
                (right>left ? nextRight-nextLeft : nextLeft-nextRight) < 12) continue;
            ++seen[lane];
            ++matches;
            quarters |= 1u << (4 * lane / lanes);
        }
        if (matches >= 4 && (quarters & 9) == 9 && (quarters & 6)) {
            if (!texturedRows) firstDepth = d + rowGap + 1;
            ++texturedRows;
        }
    }
    // A stationary lateral pattern painted on a matte repeats at every depth.
    const auto varying = std::count_if(seen.begin(),seen.end(),[](unsigned n){return n > 0 && n < 4;});
    return !failed && texturedRows >= 3 && varying >= 4 ? firstDepth : 0;
}
// A darkened graphic can cover one entire bar and leave the opposite
// strip showing dim picture. Look for local edges repeated on nearby rows
// that change with depth. A logo, a lifted floor or a static gradient
// across the strip is insufficient. Only disprove the sampled rows.
template<class Read>
int DistributedRowDetail(int width, int height, bool bottom, int depth,
    int black, Read& pixel, const bool& failed) {
    if (depth < 32 || width < 384) return 0;
    constexpr int lanes = 96;
    const int dx = (std::max)(1, width / 480);
    const int dy = (std::max)(1, (std::min)(3, depth / 32));
    int left = 0, middle = 0, right = 0, dim = 0;
    unsigned bands = 0;
    bool strongLeft = false, strongRight = false;
    for (int lane = 0; lane < lanes && !failed; ++lane) {
        if (lane == lanes/4 && (!strongLeft || left < 2)) return 0;
        if (lane == 3*lanes/4 && middle < 3) return 0;
        const int x = (2*lane+1)*width/(2*lanes);
        int low = 1024, high = -1024;
        unsigned hits = 0;
        bool strong = false, shaded = false;
        for (int k = 0; k < 4 && !failed; ++k) {
            const int d = (2*k+1)*depth/8;
            const int y = bottom ? height-1-d : d;
            const int a = pixel(x-dx,y), b = pixel(x+dx,y);
            low = (std::min)(low,a-b);
            high = (std::max)(high,a-b);
            if (std::abs(a-b) < 12 || (std::max)(a,b) < black+12) continue;
            const int next = bottom ? y-dy : y+dy;
            const int c = pixel(x-dx,next), e = pixel(x+dx,next);
            const int contrast = a>b ? (std::min)(a,c)-(std::max)(b,e) :
                                       (std::min)(b,e)-(std::max)(a,c);
            if (contrast < 12) continue;
            hits |= 1u << k;
            strong |= contrast >= 48;
            shaded |= (std::max)({a,b,c,e}) <= black+MaxMatteElevation;
        }
        if (!hits || high-low < 12) continue;
        // Block noise can supply weak edges throughout an uneven matte.
        // Require a locally repeatable high contrast on each flank too.
        if (lane < lanes/4) { ++left; strongLeft |= strong; }
        else if (lane >= 3*lanes/4) { ++right; strongRight |= strong; }
        else ++middle;
        dim += shaded;
        bands |= hits;
    }
    // Bright lettering alone cannot prove the presence of dim picture.
    if (failed || !strongRight || right < 2 || dim < 4 || left+middle+right < 12)
        return 0;
    const unsigned rest = bands & (bands-1);
    if (!(rest & (rest-1))) return 0;
    return 7*depth/8 + dy + 1;
}
// Aligned text and thumbnail edges can win separate scan lanes even on a
// black background. Check the nominated seam across its full width. A weak
// seam crossed by several widely separated current objects is not a matte.
template<class Read>
int CrossingPictureRowDepth(int width,int height,bool bottom,const Edge& edge,
    int nominalBlack,Read& pixel,const bool& failed) {
    if (width < 384 || edge.depth < 32) return 0;
    constexpr int lanes=96;
    const int innerOffset=(std::max)(1,height/540), outerOffset=(std::max)(innerOffset+1,height/240);
    const int boundary=bottom ? height-edge.depth-1 : edge.depth;
    const int inward=bottom ? -1 : 1;
    // The winning coarse lanes can all be on the same graphic. Calibrate
    // against this entire exterior row instead of those selected lanes.
    std::array<int,lanes> exterior{};
    for (int lane=0;lane<lanes && !failed;++lane) {
        const int x=(2*lane+1)*width/(2*lanes);
        exterior[lane]=pixel(x,boundary-inward*innerOffset);
    }
    if (failed) return 0;
    auto sorted=exterior;
    std::nth_element(sorted.begin(),sorted.begin()+lanes/4,sorted.end());
    const int floor=(std::max)(nominalBlack,sorted[lanes/4]);
    const double step=(std::max)(6.0,(std::min)(18.0,edge.contrast/3));
    struct Support {
        int count=0, groups=0, first=lanes, last=-lanes;
        void Add(int lane) {
            if (lane-last>=lanes/20) ++groups;
            first=(std::min)(first,lane); last=lane; ++count;
        }
    };
    Support crossing, occupied;
    int rises=0;
    for (int lane=0;lane<lanes && !failed;++lane) {
        const int x=(2*lane+1)*width/(2*lanes);
        const int outside=exterior[lane];
        const int inside=pixel(x,boundary+inward*(innerOffset-1));
        const bool rising=inside-outside>=step;
        if (!rising && outside<=floor+20) continue;
        const int outer=pixel(x,boundary-inward*outerOffset);
        const int inner=pixel(x,boundary+inward*(outerOffset-1));
        if (rising && inner-outer>=step && ++rises>=lanes/4) return 0;
        if ((std::min)(outside,outer)<=floor+20) continue;
        occupied.Add(lane);
        if ((std::min)(inside,inner)>floor+20 && std::abs(outside-inside)<=32 &&
            std::abs(outer-inner)<=32) crossing.Add(lane);
    }
    // A partially obscured real seam may still be measurable across a
    // quarter of the width. Below that, require positive picture evidence.
    const bool distributedCrossing=crossing.count>=lanes/12 && crossing.groups>=3 &&
        crossing.last-crossing.first>=lanes/2 && (crossing.first<lanes/5 || crossing.last>=lanes-lanes/5);
    // When even one eighth of the width cannot confirm the nominated step,
    // compare the broad outer strip with the objects crossing it. Separated
    // objects at both flanks distinguish a sparse seam from a central caption.
    const bool sparseStepAcrossObjects=rises<lanes/8 && occupied.count>=lanes/8 &&
        occupied.groups>=3 && occupied.first<lanes/5 && occupied.last>=lanes-lanes/5 &&
        crossing.count>=lanes/16 && crossing.groups>=2 && crossing.last-crossing.first>=lanes/3;
    if (failed || (!distributedCrossing && !sparseStepAcrossObjects)) return 0;
    // The outer sample is inside any retained crop at least this deep.
    return edge.depth-outerOffset+1;
}
// Test the exact retained matte independently. If distributed picture is
// absent, the sparse-object route still needs a tall crossing and several
// distant objects in the opposite strip. Incomplete scans supply neither.
template<class Read>
int RetainedRowCrossing(int width,int height,bool bottom,const Edge& edge,int oppositeDepth,
    int black,Read& pixel,const bool& failed) {
    if (failed || oppositeDepth<32) return 0;
    // An overlay can obscure or cross the old seam while leaving visible
    // picture within the exact excluded strip. Test that independently.
    const int detail=DistributedRowDetail(width,height,bottom,edge.depth,black,pixel,failed);
    if (failed || detail) return detail;
    const int witness=CrossingPictureRowDepth(width,height,bottom,edge,black,pixel,failed);
    if (!witness) return 0;
    constexpr int lanes=96;
    const int reach=(std::max)(4,height/75);
    if (edge.depth<=reach || edge.depth+reach>=height) return 0;
    const int boundary=bottom?height-1-edge.depth:edge.depth;
    const int direction=bottom?-1:1;
    std::array<int,lanes> outside{};
    for (int lane=0;lane<lanes && !failed;++lane)
        outside[lane]=pixel((2*lane+1)*width/(2*lanes),boundary-direction*reach);
    if (failed) return 0;
    auto sorted=outside;
    std::nth_element(sorted.begin(),sorted.begin()+lanes/4,sorted.end());
    const int floor=(std::max)(black,sorted[lanes/4]);
    bool previousSolid=false, broadObject=false;
    for (int lane=0;lane<lanes && !failed && !broadObject;++lane) {
        int low=outside[lane], high=low;
        const int x=(2*lane+1)*width/(2*lanes);
        if (low>floor+20) for (int k : {-2,-1,0,1,2,3}) {
            const int v=pixel(x,boundary+direction*k*reach/3);
            low=(std::min)(low,v);high=(std::max)(high,v);
            if (low<=floor+20 || high-low>36) break;
        }
        const bool solid=low>floor+20 && high-low<=36;
        if (solid && previousSolid) {
            const int mid=lane*width/lanes;
            const int v=pixel(mid,boundary);
            broadObject=v>floor+20 && std::abs(v-low)<=36;
        }
        previousSolid=solid;
    }
    if (!broadObject || failed) return 0;
    for (int layer=1;layer<=12 && !failed;++layer) {
        const int depth=layer*oppositeDepth/13;
        const int y=bottom?depth:height-1-depth;
        std::array<int,lanes> line{};
        for (int lane=0;lane<lanes && !failed;++lane)
            line[lane]=pixel((2*lane+1)*width/(2*lanes),y);
        if (failed) return 0;
        auto levels=line;
        std::nth_element(levels.begin(),levels.begin()+lanes/4,levels.end());
        const int threshold=(std::max)(black,levels[lanes/4])+20;
        int groups=0,first=lanes,last=-lanes,count=0;
        for (int lane=0;lane<lanes;++lane) if (line[lane]>threshold) {
            if (lane-last>=lanes/12) ++groups;
            first=(std::min)(first,lane);last=lane;++count;
        }
        if (groups>=3 && count>=lanes/12 && first<lanes/5 && last>=3*lanes/4)
            return witness;
    }
    return 0;
}
// A few coincident lane transitions can be lettering or one straight edge
// of a tile. Independently corroborate the candidate's own contrast over a
// fraction of the active aperture and at separated lateral positions.
template<class Read>
bool BoundaryHasSpan(int width,int height,int side,const Edge& edge,
    int acrossStart,int acrossEnd,Read& pixel,const bool& failed) {
    constexpr int lanes=96;
    const bool row=(side&1)!=0;
    const int extent=row?height:width;
    const int boundary=side<2?edge.depth:extent-1-edge.depth;
    const int inward=side<2?1:-1;
    if (edge.depth<2 || acrossEnd<=acrossStart) return false;
    const int innerOffset=(std::min)(edge.depth,(std::max)(1,extent/540));
    const int outerOffset=(std::min)(edge.depth,(std::max)(innerOffset+1,extent/240));
    const double rise=(std::max)(4.0,(std::min)(32.0,edge.contrast/3));
    int supported=0, first=lanes;
    for (int lane=0;lane<lanes && !failed;++lane) {
        const int a=acrossStart+(2*lane+1)*(acrossEnd-acrossStart)/(2*lanes);
        const auto luma=[&](int offset) {
            const int pos=boundary+inward*offset;
            return pixel(row?a:pos,row?pos:a);
        };
        if (luma(innerOffset-1)-luma(-innerOffset)<rise ||
            luma(outerOffset-1)-luma(-outerOffset)<rise) continue;
        first=(std::min)(first,lane);
        if (++supported>=lanes/6 && lane-first>=lanes/3) return true;
    }
    // A genuinely uneven edge may start early on a contiguous minority of
    // lanes. Preserve those first picture pixels only when most of the width
    // corroborates the tightly bounded spread reported by native refinement.
    if (supported<lanes/6 || edge.support<7.0/9 || edge.uncertainty<=0 ||
        edge.uncertainty>(std::max)(4,extent/270)) return false;
    int broad=0;
    for (int lane=0;lane<lanes && !failed;++lane) {
        const int a=acrossStart+(2*lane+1)*(acrossEnd-acrossStart)/(2*lanes);
        const auto value=[&](int offset) {
            const int p=boundary+inward*offset;
            return pixel(row?a:p,row?p:a);
        };
        if (value(edge.uncertainty+innerOffset-1)-value(-innerOffset)>=rise &&
            value(edge.uncertainty+outerOffset-1)-value(-outerOffset)>=rise && ++broad>=2*lanes/3)
            return true;
    }
    return false;
}
// Coarse profiles retain alternatives until opposing edges are considered together.
// Filtering is parallel to the edge; final coordinates come from native pixels.
template<class Read,class Allow>
Result Measure(int width,int height,int nominalBlack,Read read,Allow allow,
    size_t maxSamples=24000,const Prior* prior=nullptr){
    Result out;out.right=width;out.bottom=height;
    if(width<64||height<64||width>8192||height>8192||nominalBlack<0)return out;
    bool failed=false;
    auto exhaustBudget=[&]{failed=true;out.budgetExhausted=true;out.reason="budget";};
    auto samplePixel=[&](int x,int y){
        Pixel v;
        if(failed)return v;
        if(out.samples>=maxSamples||((out.samples&63)==0&&!allow())){exhaustBudget();return v;}
        ++out.samples;
        if(!PixelReader<Read>::Sample(read,x,y,v)){failed=true;out.reason="read-failed";}
        return v;
    };
    auto pixel=[&](int x,int y){return samplePixel(x,y).luma;};
    auto evidencePixel=[&](int x,int y){
        const auto p=samplePixel(x,y);
        if(PixelReader<Read>::hasChroma && !failed)++out.chromaSamples;
        return p;
    };
    auto sample=[&](int side,int lane,int depth){
        const bool horizontal=side==1||side==3;
        const int extent=horizontal?height:width,across=horizontal?width:height;
        const int d=side>=2?extent-1-depth:depth;
        const int center=(lane+1)*across/10,parallel=(std::max)(1,across/1024);
        std::array<int,3> v{};
        for(int k=0;k<3;++k){const int a=(std::max)(0,(std::min)(across-1,center+(k-1)*parallel));v[k]=pixel(horizontal?a:d,horizontal?d:a);}
        return Median(v,3);
    };
    struct Candidate {Edge edge;int index=0;unsigned laneMask=0;bool matteStep=false;};
    std::array<std::array<Candidate,12>,4> candidates{};
    std::array<int,4> sizes{},steps{};
    std::array<double,4> fullSupport{};
    std::array<bool,4> competingMatteBoundary{};
    for(int side=0;side<4&&!failed;++side){
        const int extent=(side==1||side==3)?height:width;
        const int step=(std::max)(2,extent/192),count=(std::min)(96,extent/3/step);steps[side]=step;
        std::array<std::array<int,96>,9> lines{},noise{},matte{},high{},contrast{};
        int full=0;
        for(int lane=0;lane<9&&!failed;++lane){
            auto& line=lines[lane];
            for(int i=0;i<count&&!failed;++i)line[i]=sample(side,lane,i*step);
            if(line[0]>nominalBlack+48&&line[2]>nominalBlack+48)++full;
            // Incremental sorted prefix avoids sorting every candidate's exterior again.
            std::array<int,96> sorted{};
            for(int i=0;i<count;++i){
                if(i>=2&&i<count-2){
                    matte[lane][i]=sorted[i/2];high[lane][i]=sorted[i*9/10];noise[lane][i]=sorted[i*9/10]-sorted[i/10];
                    contrast[lane][i]=(line[i]+line[i+1]-line[i-1]-line[i-2])/2;
                }
                int j=i;while(j>0&&sorted[j-1]>line[i]){sorted[j]=sorted[j-1];--j;}sorted[j]=line[i];
            }
        }
        fullSupport[side]=full/9.0;
        std::array<Candidate,96> options{};int n=0;
        for(int i=2;i<count-2&&!failed;++i){
            if((i&7)==0&&!allow()){exhaustBudget();break;}
            std::array<int,9> strengths{},spreads{},floors{},highs{};int support=0;unsigned laneMask=0;
            int weakBoundarySupport=0;
            for(int lane=0;lane<9;++lane){
                const double dark=Unit((nominalBlack+96.0-matte[lane][i])/96.0);
                // A weak but highly coherent one-sided step competes with full
                // extent even when it cannot establish an opposing bar pair.
                if(contrast[lane][i]>=2 && contrast[lane][i]>=.2*noise[lane][i])
                    ++weakBoundarySupport;
                if(contrast[lane][i]>=4&&contrast[lane][i]/(8.0+noise[lane][i])*MatteEvidence(dark,contrast[lane][i],noise[lane][i],matte[lane][i],nominalBlack)>=1){
                    laneMask|=1u<<lane;strengths[support]=contrast[lane][i];spreads[support]=noise[lane][i];floors[support]=matte[lane][i];highs[support]=high[lane][i];++support;
                }
            }
            bool localizedWeakBoundary=false;
            if(weakBoundarySupport>=8 && i>=5 && i<count-5){
                std::array<int,9> center{},before{},after{},prefixNoise{};
                for(int lane=0;lane<9;++lane){
                    center[lane]=contrast[lane][i];
                    before[lane]=contrast[lane][i-3];
                    after[lane]=contrast[lane][i+3];
                    prefixNoise[lane]=noise[lane][i];
                }
                // A gradual spatial fade is picture ambiguity, not a coherent
                // matte boundary. The weak step must rise above nearby slopes.
                const int neighboring=(std::max)(0,(std::max)(Median(before,9),Median(after,9)));
                localizedWeakBoundary=Median(center,9)>=neighboring+(Median(prefixNoise,9)>4?2:1);
            }
            if(support>=3)competingMatteBoundary[side]=true;
            if(localizedWeakBoundary){
                std::array<int,9> prefixFloors{};
                for(int lane=0;lane<9;++lane)prefixFloors[lane]=matte[lane][i];
                // Texture across a raised bar does not erase its independently
                // measured inward boundary. Bright interior structure is not matte.
                if(Median(prefixFloors,9)<nominalBlack+96)competingMatteBoundary[side]=true;
            }
            if(support>=3 || localizedWeakBoundary)
                out.unpairedBoundarySupport[side]=(std::max)(out.unpairedBoundarySupport[side],
                    (std::max)(support,localizedWeakBoundary?weakBoundarySupport:0)/9.0);
            if(support<3)continue;
            auto& c=options[n++];c.index=i;c.laneMask=laneMask;auto& e=c.edge;e.depth=i*step;
            e.support=support/9.0;e.contrast=Median(strengths,support);e.noise=Median(spreads,support);
            e.matte=Median(floors,support);e.matteP90=Median(highs,support);
            e.darkness=Unit((nominalBlack+96.0-e.matte)/96.0);
            e.score=.35*e.support+.35*Unit(e.contrast/(12+2*e.noise))+.30*MatteEvidence(e.darkness,e.contrast,e.noise,e.matte,nominalBlack)-.10*Unit(e.uncertainty/double(step));
            // Stop this inward search once the clean outer strip has given
            // way to distributed picture. Leave isolated overlays and flat
            // stepped mattes to opposing-edge ranking and native refinement.
            if(support>=7 && i+3<count){
                int pictureColumns=0, matteColumns=0;
                for(int depth=i+1;depth<=i+3;++depth){
                    std::array<int,9> inside{};
                    for(int lane=0;lane<9;++lane)inside[lane]=lines[lane][depth];
                    std::sort(inside.begin(),inside.end());
                    if(inside[2]>=e.matteP90+32 && inside[6]-inside[2]>=24)
                        ++pictureColumns;
                    if(inside[7]<=nominalBlack+48 && inside[7]-inside[1]<=12)
                        ++matteColumns;
                }
                // A dim picture can start with a lateral gradient well below
                // the bright-picture threshold. On these same coarse samples
                // require a new, distributed signal relative to each lane's
                // matte, present from the candidate through three inner rows.
                // Bounds on each lane across all rows exclude unstable noise;
                // the quartiles discard a localized caption or volume panel.
                bool dimPicture=false;
                if(e.matteP90<=nominalBlack+48 && e.noise<=8 && pictureColumns<3) {
                    std::array<int,9> lower{},upper{},outside{};
                    for(int lane=0;lane<9;++lane) {
                        const int floor=matte[lane][i];
                        outside[lane]=floor;
                        lower[lane]=upper[lane]=lines[lane][i]-floor;
                        for(int j=i+1;j<=i+3;++j) {
                            const int rise=lines[lane][j]-floor;
                            lower[lane]=(std::min)(lower[lane],rise);
                            upper[lane]=(std::max)(upper[lane],rise);
                        }
                    }
                    std::sort(lower.begin(),lower.end());
                    std::sort(upper.begin(),upper.end());
                    std::sort(outside.begin(),outside.end());
                    const int exteriorSpread=outside[6]-outside[2];
                    dimPicture=lower[2]>=8+e.noise &&
                        lower[4]-upper[2]>=2 && lower[6]-upper[4]>=2 &&
                        lower[6]-upper[2]>=6+2*e.noise+exteriorSpread;
                }
                // A near-black plateau just inside *both* candidate edges
                // can be a layer of the same matte. Keep it as a fallback
                // if no deeper paired boundary survives native refinement.
                c.matteStep=matteColumns==3 && !dimPicture;
                if(e.matteP90<=nominalBlack+48 && e.noise<=40 && (pictureColumns==3 || dimPicture))break;
            }
        }
        std::sort(options.begin(),options.begin()+n,[](const Candidate&a,const Candidate&b){return a.edge.score>b.edge.score;});
        // Keep spatially distinct alternatives; adjacent coarse positions describe one edge.
        for(int i=0;i<n&&sizes[side]<12;++i){
            bool duplicate=false;for(int j=0;j<sizes[side];++j)if(std::abs(options[i].index-candidates[side][j].index)<=1)duplicate=true;
            if(!duplicate)candidates[side][sizes[side]++]=options[i];
        }
    }
    auto physicalPairScore=[&](const Edge& a,const Edge& b,int side){
        const int extent=side==0?width:height;
        if(a.support<3.0/9||b.support<3.0/9||(std::max)(a.support,b.support)<7.0/9)return 0.0;
        // Agreement is soft, but a wholly inconsistent pair cannot pass on contrast alone.
        const double symmetry=Unit(1-std::abs(a.depth-b.depth)/double((std::max)(8,extent/40)));
        return .78*(a.score+b.score)/2+.22*symmetry;
    };
    bool accepted[2]={false,false};double pairScores[2]{};
    auto rankPair=[&](const Edge& a,const Edge& b,int side,double physical){
        const int extent=side==0?width:height;
        double history=0;
        if(prior&&prior->valid&&prior->width==width&&prior->height==height){
            const int first=side==0?prior->left:prior->top,last=side==0?width-prior->right:height-prior->bottom;
            history=Unit(1-(std::abs(a.depth-first)+std::abs(b.depth-last))/double((std::max)(8,extent/40)));
        }
        // The first axis has no measured picture height while a vertical
        // pair is still in contention. Defer its ratio bonus. The second axis
        // can rank using the native width already measured for this raster.
        const bool knownHeight=side!=0 || sizes[1]==0 || sizes[3]==0;
        const int pictureWidth=accepted[0]?width-out.edges[0].depth-out.edges[2].depth:width;
        const double ar=side==0?double(width-a.depth-b.depth)/height:double(pictureWidth)/(height-a.depth-b.depth);
        const double boundaryAgreement=Unit((std::min(a.support,b.support)*9-6)/3);
        return .82*physical+.06*history+.12*boundaryAgreement*(knownHeight?RatioSupport(ar):0.0);
    };
    std::array<std::array<Edge,12>,4> refined{};
    std::array<std::array<bool,12>,4> refinedReady{};
    auto refine = [&](int side, int choice) -> const Edge& {
        auto& edge = refined[side][choice];
        if (refinedReady[side][choice]) return edge;
        refinedReady[side][choice] = true;
        const int step = steps[side];
        const auto& candidate = candidates[side][choice];
        edge = candidate.edge;
        std::array<int,9> positions{};
        int found = 0;
        for (int lane = 0; lane < 9 && !failed; ++lane) {
            if (!(candidate.laneMask & (1u << lane))) continue;
            const int begin = (candidate.index - 2) * step;
            const int end = (candidate.index + 1) * step;
            int previous = sample(side, lane, begin), strongest = 0, position = 0;
            for (int depth = begin + 1; depth <= end && !failed; ++depth) {
                const int current = sample(side, lane, depth);
                const int delta = current - previous;
                if (delta > strongest) { strongest = delta; position = depth; }
                previous = current;
            }
            if (position > 0 && strongest >= 4) positions[found++] = position;
        }
        if (!found) { edge.support = 0; return edge; }
        int members = 0, center = 0;
        for (int i = 0; i < found; ++i) {
            int count = 0;
            for (int j = 0; j < found; ++j)
                if (std::abs(positions[i] - positions[j]) <= step) ++count;
            if (count > members) { members = count; center = positions[i]; }
        }
        int count = 0, lo = (side == 1 || side == 3) ? height : width, hi = 0;
        for (int i = 0; i < found; ++i) {
            if (std::abs(positions[i] - center) > step) continue;
            ++count;
            lo = (std::min)(lo, positions[i]);
            hi = (std::max)(hi, positions[i]);
        }
        edge.depth = lo;
        edge.uncertainty = hi - lo;
        edge.support = (std::min)(edge.support, count / 9.0);
        edge.score = .35 * edge.support + .35 * Unit(edge.contrast / (12 + 2 * edge.noise)) +
            .30 * MatteEvidence(edge.darkness,edge.contrast,edge.noise,edge.matte,nominalBlack) - .10 * Unit(edge.uncertainty / double(step));
        return edge;
    };
    for (int axis = 0; axis < 2 && !failed; ++axis) {
        struct Pair { int first = 0, last = 0; double score = 0; };
        std::array<Pair,3> ranked{};
        int count = 0;
        for (int i = 0; i < sizes[axis]; ++i) {
            for (int j = 0; j < sizes[axis + 2]; ++j) {
                const auto& first=candidates[axis][i];
                const auto& last=candidates[axis+2][j];
                const double physical=physicalPairScore(first.edge,last.edge,axis);
                if(physical<.82)continue;
                const double score=rankPair(first.edge,last.edge,axis,physical)-
                    (first.matteStep&&last.matteStep?.20:0);
                // Strict comparison preserves the original nested-loop tie order.
                int position = 0;
                while (position < count && score <= ranked[position].score) ++position;
                if (position == int(ranked.size())) continue;
                count = (std::min)(count + 1, int(ranked.size()));
                for (int move = count - 1; move > position; --move)
                    ranked[move] = ranked[move - 1];
                ranked[position] = {i, j, score};
            }
        }
        // Retry only failed native refinement, bounded by three distinct retained
        // pairs and the unchanged pixel/deadline budget. Shared edges are read once.
        for (int attempt = 0; attempt < count && !failed; ++attempt) {
            if (!allow()) { exhaustBudget(); break; }
            ++out.pairAttempts[axis];
            const auto& pair = ranked[attempt];
            out.edges[axis] = refine(axis, pair.first);
            if (failed) break;
            out.edges[axis + 2] = refine(axis + 2, pair.last);
            if (failed) break;
            const double physical=physicalPairScore(out.edges[axis],out.edges[axis+2],axis);
            accepted[axis]=physical>=.82;
            pairScores[axis]=rankPair(out.edges[axis],out.edges[axis+2],axis,physical);
            if (accepted[axis]) {
                out.acceptedPairAttempt[axis] = unsigned(attempt + 1);
                break;
            }
        }
    }
    // Challenge matte-like panels with picture still visible at the raster sides.
    // Central captions may contaminate strips; distributed exterior picture at
    // the far sides contradicts crop regardless of history or ratio support.
    bool suspectExterior[2]{}, varyingRows[2]{};
    bool exteriorConflict=false;
    bool distributedPicture[4]{};
    for(int axis=0;axis<2&&!failed;++axis)if(accepted[axis]){
        const int across=axis==1?width:height,extent=axis==1?height:width;
        const int positions[]={across/200,across/40,across-1-across/40,across-1-across/200};
        bool conflict=false;
        bool matteSides[2]{};
        std::array<std::array<int,4>,2> matteLevels{};
        for(int k=0;k<2&&!failed;++k){
            const auto& edge=out.edges[axis+2*k];
            const double limit=edge.matte+(std::max)(24.0,3*edge.noise+8);
            for(int a:positions){
                int visible=0;
                for(int depth=1;depth<=4&&!failed;++depth){
                    const int d=edge.depth*depth/5,coordinate=k?extent-1-d:d;
                    if(pixel(axis==1?a:coordinate,axis==1?coordinate:a)>limit)++visible;
                }
                if(visible>=3)conflict=true;
            }
            // Compare depths on the same lane so brightness changes along
            // a raised matte do not count as picture. Require variation on
            // several lanes to tolerate isolated overlays in genuine bars.
            int texturedLanes=0, slopingLanes=0, varyingLanes=0;
            MatteChromaVotes bandColor;
            std::array<MatteChromaVotes,9> laneColors{};
            int consistentLanes = 0;
            std::array<std::array<int,9>,4> depthLevels{}, depthChroma{};
            for(int lane=0;lane<9&&!failed;++lane){
                const int a=(lane+1)*across/10;
                std::array<int,4> levels{};
                auto& laneChroma = laneColors[lane];
                for(int depth=0;depth<4;++depth){
                    const int d=edge.depth*(2*depth+1)/8, coordinate=k?extent-1-d:d;
                    const auto p=evidencePixel(axis==1?a:coordinate,axis==1?coordinate:a);
                    if constexpr (PixelReader<Read>::hasChroma) laneChroma.Add(p.u, p.v);
                    levels[depth]=depthLevels[depth][lane]=p.luma;
                    depthChroma[depth][lane]=(std::max)(std::abs(p.u-512),std::abs(p.v-512));
                }
                if constexpr (PixelReader<Read>::hasChroma) {
                    bandColor.AddSupport(laneChroma, 3);
                    consistentLanes += laneChroma.Supported(3);
                }
                if(std::abs(levels[3]-levels[0])>=6)++slopingLanes;
                std::sort(levels.begin(),levels.end());
                if(levels[3]-levels[0]>=16)++varyingLanes;
                if(levels[2]-levels[0]>=48||levels[3]-levels[1]>=48)++texturedLanes;
            }
            int raisedDetail=0, colored=0, bright=0, quiet=0;
            for(int depth=0;depth<4;++depth){
                auto& y=depthLevels[depth]; auto& uv=depthChroma[depth];
                std::sort(y.begin(),y.end()); std::sort(uv.begin(),uv.end());
                // A partly occluded boundary can have only three or four
                // surviving lanes. Compare the visible matte plateau across
                // those edges without interpreting a central caption as gray.
                const int level=edge.support>=7.0/9?y[4]:y[2];
                matteLevels[k][depth]=level;
                // Longitudinal change corroborates broad, coherent variation
                // across a raised side panel. A uniform lifted gray still
                // qualifies; isolated graphics need not spoil a whole band.
                if(y[4]>nominalBlack+48 && y[7]-y[1]>=40)++raisedDetail;
                if(uv[4]>40)++colored;
                if(level>nominalBlack+MaxMatteElevation)++bright;
                if(uv[6]<=32 && y[6]-y[2]<=24)++quiet;
            }
            if (varyingLanes >= 2) suspectExterior[axis] = true;
            const bool structuredRaised=raisedDetail>=3 && slopingLanes>=6;
            out.tintedBand[axis+2*k] = bandColor.Supported(7);
            if constexpr (PixelReader<Read>::hasChroma) {
                // Different colored patches can have opposite chroma. Confirm
                // their local width before treating them as artwork: regular
                // sampling alone can repeatedly hit the same phase of noise.
                if (!out.tintedBand[axis+2*k] && consistentLanes >= 7) {
                    int patches = 0;
                    for (int lane = 0; lane < 9 && !failed; ++lane) {
                        MatteChromaVotes polarity;
                        polarity.AddSupport(laneColors[lane], 3);
                        const int coordinate = k ? extent-1-edge.depth/2 : edge.depth/2;
                        for (int offset : {2, 6}) {
                            const int a = (std::min)(across-1, (lane+1)*across/10 + offset);
                            const auto p = evidencePixel(axis==1?a:coordinate, axis==1?coordinate:a);
                            polarity.Add(p.u,p.v);
                        }
                        patches += polarity.Supported(3);
                    }
                    out.tintedBand[axis+2*k] = patches >= 7;
                }
            }
            distributedPicture[axis+2*k]=out.tintedBand[axis+2*k] || structuredRaised || colored>=3 || texturedLanes>=3;
            conflict=conflict || bright>=3 || distributedPicture[axis+2*k];
            if (axis == 1) {
                int depth=varyingLanes >= 3 ?
                    DimPictureRowDepth(width,height,k!=0,edge.depth,nominalBlack,pixel,failed) : 0;
                varyingRows[k] = varyingLanes != 0;
                out.pictureRowDepth[k]=depth;
                if (!depth && CrossingPictureRowDepth(width,height,k!=0,edge,nominalBlack,pixel,failed))
                    out.crossedSeamDepth[k]=edge.depth;
            }
            matteSides[k]=quiet>=3 && edge.support>=7.0/9;
        }
        int agreeing=0, mismatched=0;
        for(int depth=0;depth<4;++depth){
            const int difference=std::abs(matteLevels[0][depth]-matteLevels[1][depth]);
            if(difference<=32)++agreeing;
            if(difference>MaxOpposingMatteDifference)++mismatched;
        }
        const bool dimRows = axis==1 && (out.pictureRowDepth[0] || out.pictureRowDepth[1] ||
            out.crossedSeamDepth[0] || out.crossedSeamDepth[1]);
        if (dimRows) out.onlyPictureRowConflict=!conflict && mismatched<3;
        if(conflict || dimRows || mismatched>=3){
            accepted[axis]=false;out.acceptedPairAttempt[axis]=0;
            out.exteriorPictureConflict[axis]=true;exteriorConflict=true;
        }else if(matteSides[0] && matteSides[1]){
            // Only native YUV reads can supply this independent matte proof.
            out.opposingMatteQualified[axis]=agreeing>=3 &&
                PixelReader<Read>::hasChroma;
        }
    }
    // Lack of spatial support rejects this nomination only. It cannot
    // withdraw prior geometry or assert full raster on a dark/obscured frame.
    const bool measuredPair[]={accepted[0],accepted[1]};
    for(int axis=0;axis<2 && !failed;++axis) if(measuredPair[axis]) {
        const int orthogonal=1-axis;
        const int across=axis==1?width:height;
        const int start=measuredPair[orthogonal]?out.edges[orthogonal].depth:0;
        const int end=measuredPair[orthogonal]?across-out.edges[orthogonal+2].depth:across;
        if (!BoundaryHasSpan(width,height,axis,out.edges[axis],start,end,pixel,failed) ||
            !BoundaryHasSpan(width,height,axis+2,out.edges[axis+2],start,end,pixel,failed)) {
            accepted[axis]=false;
            out.acceptedPairAttempt[axis]=0;
            out.opposingMatteQualified[axis]=false;
        }
    }
    bool insetBoundaryCrossed = false;
    // A rejected perpendicular pair can still locate the margins of an
    // inset graphic. Check for current picture crossing the remaining
    // candidate boundary on both of those margins before treating it as matte.
    // This can veto an axis, but it cannot grant full-raster authority.
    for (int axis = 0; axis < 2 && !failed; ++axis) {
        const int acrossAxis = 1 - axis;
        if (!accepted[axis] || !out.exteriorPictureConflict[acrossAxis])
            continue;
        const int across = axis == 1 ? width : height;
        const int extent = axis == 1 ? height : width;
        constexpr int lanes = 32;
        const int nearFlank = out.edges[acrossAxis].depth;
        const int farFlank = out.edges[acrossAxis + 2].depth;
        if (nearFlank < lanes || farFlank < lanes)
            continue;
        for (int side : {axis, axis + 2}) {
            const auto& edge = out.edges[side];
            const int boundary = side < 2 ? edge.depth : extent - edge.depth;
            constexpr int offsets[] = {2, 6, 12};
            if (boundary < offsets[2] || extent - boundary < offsets[2])
                continue;
            const double visible = edge.matte + (std::max)(20.0, 2 * edge.noise);
            enum class FlankEvidence { None, Texture, Bright };
            const auto crossesFlank = [&](int flank, bool fromFarSide) {
                std::array<int, 3> previousBefore{}, previousAfter{};
                std::array<bool, 3> previousContinuous{};
                bool precedingBright = false;
                int texturedPairs = 0;
                for (int lane = 0; lane < lanes && !failed; ++lane) {
                    const int position = (2 * lane + 1) * flank / (2 * lanes);
                    const int a = fromFarSide ? across - 1 - position : position;
                    int brightDepths = 0, texturedDepths = 0;
                    for (int i = 0; i < 3; ++i) {
                        const int beforeEdge = boundary - offsets[i];
                        const int afterEdge = boundary + offsets[i] - 1;
                        const int before = pixel(axis == 1 ? a : beforeEdge, axis == 1 ? beforeEdge : a);
                        const int after = pixel(axis == 1 ? a : afterEdge, axis == 1 ? afterEdge : a);
                        const bool continuous = std::abs(before - after) <= 24;
                        if (continuous && (std::min)(before, after) > visible) ++brightDepths;

                        // A dim margin can still show the same lateral detail on
                        // both sides of the proposed boundary. Require matching
                        // signed variation across several depths and lane pairs.
                        const bool aboveBlack = (std::min)(before, after) > nominalBlack + 12;
                        const int beforeStep = before - previousBefore[i];
                        const int afterStep = after - previousAfter[i];
                        if (continuous && aboveBlack && previousContinuous[i] &&
                            std::abs(beforeStep) >= 12 && std::abs(afterStep) >= 12 &&
                            (beforeStep > 0) == (afterStep > 0)) ++texturedDepths;
                        previousBefore[i] = before;
                        previousAfter[i] = after;
                        previousContinuous[i] = continuous && aboveBlack;
                    }
                    const bool currentBright = brightDepths >= 2;
                    if (currentBright && precedingBright) return FlankEvidence::Bright;
                    precedingBright = currentBright;
                    if (texturedDepths >= 2) ++texturedPairs;
                }
                return texturedPairs >= 3 ? FlankEvidence::Texture : FlankEvidence::None;
            };
            const auto nearEvidence = crossesFlank(nearFlank, false);
            if (nearEvidence == FlankEvidence::None) continue;
            const auto farEvidence = crossesFlank(farFlank, true);
            // Keep independent bright corroboration on at least one flank.
            if (farEvidence == FlankEvidence::None ||
                (nearEvidence != FlankEvidence::Bright && farEvidence != FlankEvidence::Bright)) continue;
            accepted[axis] = false;
            out.acceptedPairAttempt[axis] = 0;
            out.opposingMatteQualified[axis] = false;
            insetBoundaryCrossed = true;
            out.exteriorPictureConflict[axis] = exteriorConflict = true;
            break;
        }
    }
    // A bright panel over a dim scene can pass the sparse matte grid. Verify
    // that bright details persist in adjacent native samples at several
    // depths and across both excluded strips. A single logo, a raised black
    // level or a flat ramp across a strip is not sufficient.
    for (int axis = 0; axis < 2 && !failed; ++axis) {
        if (!accepted[axis] || !suspectExterior[axis]) continue;
        const int across = axis ? width : height, extent = axis ? height : width;
        const auto detailed = [&](int side) {
            const int depth = out.edges[side].depth;
            if (depth < 32 || across < 320) return false;
            unsigned regions = 0, depths = 0;
            int lanes = 0;
            for (int i = 0; i < 32 && !failed; ++i) {
                const int a = (2*i+1)*across/64;
                int low = 1024, high = 0, peak = 0;
                for (int j = 0; j < 8 && !failed; ++j) {
                    const int d = (2*j+1)*depth/16;
                    const int at = side >= 2 ? extent-1-d : d;
                    const int y = pixel(axis ? a : at, axis ? at : a);
                    low = (std::min)(low,y);
                    if (y < nominalBlack+64 || y <= high) continue;
                    const int next = pixel(axis ? a+4 : at, axis ? at : a+4);
                    const int level = (std::min)(y,next);
                    if (level > high) { high = level; peak = j; }
                }
                if (high < nominalBlack+64 || high-low < 48) continue;
                regions |= 1u << (i/4);
                depths |= 1u << (peak/2);
                if (++lanes >= 5 && (depths & (depths-1))) {
                    const unsigned rest = regions & (regions-1);
                    if (rest & (rest-1)) return true;
                }
            }
            return false;
        };
        if (!detailed(axis) || !detailed(axis+2)) continue;
        accepted[axis] = false;
        out.acceptedPairAttempt[axis] = 0;
        out.opposingMatteQualified[axis] = false;
        out.exteriorPictureConflict[axis] = exteriorConflict = true;
        insetBoundaryCrossed = true;
    }

    // Challenge only a surviving pair. Earlier inset checks may already
    // have requested a separate perimeter measurement, including thin
    // padding. Texture here is only negative evidence for this crop.
    if (accepted[1] && !failed) {
        for (int k = 0; k < 2 && !failed; ++k) {
            if (!varyingRows[k]) continue;
            const int depth=DistributedRowDetail(width,height,k!=0,out.edges[1+2*k].depth,
                nominalBlack,pixel,failed);
            if (!depth) continue;
            out.pictureRowDepth[k]=depth;
            out.onlyPictureRowConflict=true;
            out.exteriorPictureConflict[1]=exteriorConflict=true;
            accepted[1]=false;
            out.acceptedPairAttempt[1]=0;
            out.opposingMatteQualified[1]=false;
            break;
        }
    }
    out.fullScore=*std::min_element(fullSupport.begin(),fullSupport.end());
    if (!failed && !accepted[0] && !accepted[1]) {
        int supportedEdges = 0;
        bool competingBoundary = false;
        bool allEdgesColored = true;
        // A sparse positive level alone also describes raised matte. Require
        // broad variation that persists inward: independent noise, uniform
        // lifted bars and isolated edge overlays do not supply this evidence.
        for (int side = 0; side < 4 && !failed; ++side) {
            const bool alongRow = side == 1 || side == 3;
            const int across = alongRow ? width : height;
            const int extent = alongRow ? height : width;
            std::array<std::array<Pixel,48>,3> strips{};
            const int depths[] = {0, 4, 16};
            for (int depth = 0; depth < 3 && !failed; ++depth) {
                const int coordinate = side >= 2 ? extent - 1 - depths[depth] : depths[depth];
                for (int lane = 0; lane < 48 && !failed; ++lane) {
                    const int position = ((lane * 2 + 1) * across) / 96;
                    strips[depth][lane] = evidencePixel(alongRow ? position : coordinate,
                        alongRow ? coordinate : position);
                }
            }
            if (failed) break;
            // An isoluminant broadcast graphic can carry its entire edge
            // structure in chroma. Each channel independently needs broad
            // variation and positive correlation at two current inward depths.
            auto structuredChannel=[&](int Pixel::*channel){
                std::array<int,48> sorted{};
                for(int lane=0;lane<48;++lane)sorted[lane]=strips[0][lane].*channel;
                std::sort(sorted.begin(),sorted.end());
                if(sorted[43]-sorted[4]<32)return false;
                for(int depth=1;depth<3;++depth){
                    double sumA=0,sumB=0,sumAA=0,sumBB=0,sumAB=0;
                    for(int lane=0;lane<48;++lane){
                        const double a=strips[0][lane].*channel,b=strips[depth][lane].*channel;
                        sumA+=a;sumB+=b;sumAA+=a*a;sumBB+=b*b;sumAB+=a*b;
                    }
                    const double covariance=48*sumAB-sumA*sumB;
                    const double varianceA=48*sumAA-sumA*sumA,varianceB=48*sumBB-sumB*sumB;
                    if(covariance<=0 || varianceA<=0 || varianceB<=0 ||
                       covariance*covariance<.49*varianceA*varianceB)return false;
                }
                return true;
            };
            bool coherent=structuredChannel(&Pixel::luma);
            // Reuse the worker's three measured strips. A graphic confined to
            // one corner, a raised matte or a few subtitle strokes cannot
            // establish picture across the row. Never use the chroma-only
            // or solid-field shortcuts for a moving vertical endpoint.
            if (alongRow && coherent && !competingMatteBoundary[side]) {
                bool broad = true;
                for (int q=0; q<4 && broad; ++q) {
                    int supported=0;
                    for (int lane=q*12; lane<(q+1)*12; ++lane)
                        if (strips[0][lane].luma>nominalBlack+16 &&
                            strips[1][lane].luma>nominalBlack+16 &&
                            strips[2][lane].luma>nominalBlack+16) ++supported;
                    broad = supported>=9;
                }
                out.structuredRows[side/2]=broad;
            }
            if(PixelReader<Read>::hasChroma)
                coherent=coherent || structuredChannel(&Pixel::u) || structuredChannel(&Pixel::v);
            // A color conflict inside a proposed matte only vetoes that crop.
            // Prove the actual raster edge independently, including two inward
            // strips. A full field of color is verified separately on all four sides.
            const int axis=side%2;
            if constexpr (PixelReader<Read>::hasChroma) {
                MatteChromaVotes field;
                int persistentLanes = 0;
                for (int lane = 0; lane < 48; ++lane) {
                    MatteChromaVotes votes;
                    for (const auto& strip : strips) votes.Add(strip[lane].u, strip[lane].v);
                    field.AddSupport(votes, 3);
                    persistentLanes += votes.Supported(3);
                }
                const bool solidColor = field.Supported(36);
                allEdgesColored &= solidColor;
                if (out.tintedBand[side]) {
                    out.tintedRasterEdge[side] = solidColor || (persistentLanes >= 36 &&
                        (structuredChannel(&Pixel::u) || structuredChannel(&Pixel::v)));
                    coherent |= out.tintedRasterEdge[side];
                }
            }
            out.pictureEdgeSupported[side] = coherent;
            if (coherent) ++supportedEdges;
            // A rejected graphic panel can have an abrupt inner edge. Its
            // exterior must independently carry structured picture to both
            // raster sides before that step ceases to compete with full extent.
            const bool exteriorPicture=coherent && distributedPicture[axis] &&
                distributedPicture[axis+2];
            if (!exteriorPicture && (competingMatteBoundary[side] ||
                (!coherent && out.unpairedBoundarySupport[side] > 0))) competingBoundary = true;
        }
        if constexpr (PixelReader<Read>::hasChroma) {
            // A uniform colored frame can have no inner step to nominate.
            // Require the complete perimeter with no competing bar boundary.
            if (!failed && allEdgesColored && !competingBoundary) {
                for (int side = 0; side < 4; ++side)
                    out.pictureEdgeSupported[side] = out.tintedRasterEdge[side] = true;
                supportedEdges = 4;
            }
        }
        out.fullExtentScore = supportedEdges / 4.0;
        out.fullExtentQualified = !failed && supportedEdges >= 3 && !competingBoundary;
    }
    // A graphic can hide the middle of the original picture. Reacquire its
    // outer bounds independently, including thin, asymmetric input padding.
    // Inconclusive evidence on any edge leaves the result provisional.
    if constexpr (PixelReader<Read>::hasChroma) {
        if (insetBoundaryCrossed && !failed && !accepted[0] && !accepted[1]) {
            std::array<Edge,4> perimeter{};
            const bool verified = MeasurePicturePerimeter(width, height, nominalBlack,
                evidencePixel, failed, perimeter);
            if (verified && !failed && allow()) {
                std::copy(perimeter.begin(),perimeter.end(),out.edges);
                out.left = perimeter[0].depth; out.top = perimeter[1].depth;
                out.right = width-perimeter[2].depth; out.bottom = height-perimeter[3].depth;
                out.fullExtentQualified = out.left==0 && out.top==0 && out.right==width && out.bottom==height;
                out.nativePerimeterMeasured = true;
                out.score = 1.0;
                for (const Edge& edge : perimeter) out.score = (std::min)(out.score,edge.support);
                for (int side=0;side<4;++side) out.pictureEdgeSupported[side]=perimeter[side].depth==0;
                out.fullExtentScore = std::count(std::begin(out.pictureEdgeSupported),std::end(out.pictureEdgeSupported),true) / 4.0;
                out.kind = out.fullExtentQualified ? Kind::FullRaster : Kind::Bars;
                out.reason = "native-perimeter-after-inset-graphic";
                out.complete = true;
                return out;
            }
        }
    }
    if(failed||!allow()){
        if(!failed)exhaustBudget();
        out.acceptedPairAttempt[0]=out.acceptedPairAttempt[1]=0;
        out.opposingMatteQualified[0]=out.opposingMatteQualified[1]=false;
        out.fullExtentQualified=false;
        return out;
    }
    out.complete=true;out.reason=exteriorConflict?"exterior-picture-conflict":"insufficient-spatial-evidence";
    if(accepted[0]){out.left=out.edges[0].depth;out.right=width-out.edges[2].depth;}
    if(accepted[1]){out.top=out.edges[1].depth;out.bottom=height-out.edges[3].depth;}
    if(accepted[0]||accepted[1]){
        out.kind=Kind::Bars;out.reason="joint-measured-boundaries";out.score=(std::max)(pairScores[0],pairScores[1]);
        out.ratioSupport=RatioSupport(double(out.right-out.left)/(out.bottom-out.top));
        const int a=pairScores[1]>=pairScores[0]?1:0,extent=a?height:width;
        out.symmetry=Unit(1-std::abs(out.edges[a].depth-out.edges[a+2].depth)/double((std::max)(8,extent/40)));
    }else if(out.fullExtentQualified||out.fullScore>=.88){
        out.kind=Kind::FullRaster;
        out.score=out.fullExtentQualified?out.fullExtentScore:out.fullScore;
        out.reason=out.fullExtentQualified?"structured-current-picture-full-extent":"distributed-positive-outer-picture";
    }
    return out;
}
} // namespace ExperimentalAspect
