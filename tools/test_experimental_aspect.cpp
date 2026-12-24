// Standalone VP-0230 spatial detector tests; no renderer or subtitle dependencies.
#include "../src/VideoProcessor-Lib/ExperimentalAspectDetector.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
using namespace ExperimentalAspect;
int failures=0;
void dump(const Result&r){std::printf("kind=%d bounds=%d,%d,%d,%d score=%.3f reason=%s",int(r.kind),r.left,r.top,r.right,r.bottom,r.score,r.reason);for(auto&e:r.edges)std::printf(" edge=%d/%.2f/%.2f",e.depth,e.support,e.score);std::puts("");}
void check(bool b,const char* name){std::printf("%s %s\n",b?"PASS":"FAIL",name);if(!b)++failures;}
Result scene(int w,int h,int l,int t,int r,int b,bool dirty=false,bool captions=false){
 return Measure(w,h,64,[=](int x,int y,int& v){
   bool bar=x<l||x>=w-r||y<t||y>=h-b;
   v=bar?(dirty?80+(x*13+y*17)%11:64):300+(x*7+y*3)%90;
   if(captions && y>h-b+10 && y<h-10 && x>w/3 && x<2*w/3)v=800;
   return true;
 },[]{return true;});
}
// A measurable lateral gradient begins at the matte edge, before the much
// brighter interior structure. The lower caption is present on either side
// of the cut. A uniform intermediate layer is the distinct matte control.
static void CheckDarkPictureEntry() {
    constexpr int width=3840,height=2160;
    const Prior interior{width,height,0,400,width,height-400,true};
    for (bool fullRange : {false,true}) {
        const int black=fullRange?0:64;
        for (int outer : {68,92}) {
            const Prior actual{width,height,0,outer,width,height-outer,true};
            for (const Prior& initial : {Prior{},actual,interior}) {
                Prior history=initial;
                bool keepsPicture=true;
                for (int frame=0;frame<12;++frame) {
                    const int spans[]={32,28,24,16};
                    const int span=spans[frame%4];
                    const int inner=400+(frame%3)*8;
                    const auto measured=Measure(width,height,black,[&](int x,int y,Pixel& p) {
                        const int depth=(std::min)(y,height-1-y);
                        int luma=black;
                        if(depth>=outer) luma+=20-span/2+span*x/(width-1);
                        if(depth>=inner) luma=black+236;
                        if(frame%3==1 && depth>=inner && depth<inner+3) luma=black+720;
                        if(frame%4!=2 && x>=1600 && x<2240 && y>=2110 && y<2142) luma=black+636;
                        p={luma,512,512};return true;
                    },[]{return true;},24000,&history);
                    if(!measured.complete || measured.kind!=Kind::Bars || measured.left!=0 ||
                        measured.right!=width || measured.top!=outer || measured.bottom!=height-outer) {
                        if(keepsPicture) dump(measured);
                        keepsPicture=false;
                    }
                    // A scene/format reset drops history; a wrong old picture can
                    // also be current at startup before the new cut is seen.
                    history=frame==4 ? Prior{} : Prior{width,height,measured.left,measured.top,
                        measured.right,measured.bottom,measured.kind==Kind::Bars};
                }
                check(keepsPicture,"dim structured picture survives cold, reacquired and competing interior edges");
            }
        }
        for(int hits:{0,1,2}) for(bool noisy:{false,true}) {
            const auto layered=Measure(width,height,black,[&](int x,int y,Pixel& p) {
                const int depth=(std::min)(y,height-1-y);
                int luma=depth<68?black:depth<400?black+20:black+236;
                if(noisy && depth>=68 && depth<400) luma+=(x/256+7*(y/5))%11-5;
                // Local static marks in a neutral layer cannot establish distributed picture.
                if(depth>=68 && depth<400 && x>=1120 && x<1120+hits*80) luma+=40;
                p={luma,512,512};return true;
            },[]{return true;});
            check(layered.kind==Kind::Bars && layered.top==400 && layered.bottom==height-400,
                  "flat layered matte and sparse marks retain the measured inner picture boundary");
        }
    }
}

static void CheckInsetGraphicMargins() {
    constexpr int width = 3840, height = 2160;
    constexpr int left = 264, top = 330, right = width - left, bottom = 1808;
    enum class Margin { None, OneBright, BothBright, BrightAndTexture, BrightAndMismatched };
    for (Margin margin : {Margin::None, Margin::OneBright, Margin::BothBright,
                          Margin::BrightAndTexture, Margin::BrightAndMismatched}) {
        for (int matte : {64, 84, 92}) {
            const auto measured = Measure(width, height, 64, [&](int x, int y, Pixel& pixel) {
                const bool insetWidth = x >= left && x < right;
                const bool insetHeight = y >= top && y < bottom;
                const int sideDepth = (std::min)(x, width - 1 - x);
                const bool textured = margin == Margin::BrightAndTexture || margin == Margin::BrightAndMismatched;
                const bool continues = margin == Margin::BothBright ||
                    (margin == Margin::OneBright && x < left) || (textured && x >= right);
                int luma = matte;
                if (insetWidth && insetHeight)
                    luma = 320 + (x / 32) % 4 * 24;
                if ((continues || insetHeight) && std::abs(y - bottom) < 24 &&
                    sideDepth >= 24 && sideDepth < 76)
                    luma = matte + 56;
                if (textured && x < left && std::abs(y - bottom) < 24 &&
                    sideDepth >= 24 && sideDepth < 76) {
                    const int phase = margin == Margin::BrightAndMismatched && !insetHeight ? 1 : 0;
                    luma = matte + 16 + 16 * ((sideDepth / 8 + phase) % 2);
                }
                // The first exterior check rejects the graphic's side edges.
                // Its dark upper and lower fields can still look like bars.
                pixel = {luma, !insetWidth && insetHeight ? 540 : 512, 512};
                return true;
            }, [] { return true; });
            const bool rejectVertical = margin == Margin::BothBright || margin == Margin::BrightAndTexture;
            check(measured.complete && measured.exteriorPictureConflict[0] &&
                    measured.exteriorPictureConflict[1] == rejectVertical &&
                    (rejectVertical
                        ? measured.kind == Kind::Unknown && !measured.fullExtentQualified
                        : measured.kind == Kind::Bars && measured.left == 0 && measured.right == width &&
                            measured.top == top && measured.bottom == bottom),
                rejectVertical ? "picture crossing at both margins vetoes the inset graphic crop"
                               : "genuine Scope bars survive rejected side edges and isolated margin detail");
        }
    }
}

static void CheckNearBlackPerimeter() {
    constexpr int width = 1920, height = 1080;
    for (int black : {0,64}) {
        for (int padding : {0,11,120}) {
            for (bool textured : {false,true}) {
                auto read = [&](int x, int y) -> Pixel {
                    int value = black;
                    if (y >= padding && x >= 2)
                        value += 26 + (textured ? 9*((x/67)%5 + (y/47)%5) : 0);
                    return {value,512,512};
                };
                std::array<Edge,4> edges{};
                const bool valid = MeasurePicturePerimeter(width,height,black,read,false,edges);
                const bool expected = textured && padding < 32;
                check(valid == expected && (!valid || (edges[0].depth==2 &&
                    edges[1].depth==padding && edges[2].depth==0 && edges[3].depth==0)),
                    "perimeter requires distributed picture and measures asymmetric neutral padding");
            }
        }
    }
}

static void CheckDimPictureOutsideShelf() {
    constexpr int width=3840, height=2160;
    for (int black : {0,64}) for (bool bottom : {false,true}) {
        for (int layout=0; layout<4; ++layout) {
            const auto result=Measure(width,height,black,[&](int x,int y,Pixel& p) {
                const int d=bottom ? height-1-y : y;
                int luma=black;
                if (d>=158 && d<height-146) luma+=300;
                if (d<158) {
                    // Equally dark strips: lifted matte, static lateral pattern,
                    // localized overlay, or distributed two-dimensional picture.
                    const bool moves=layout>=2;
                    const int band=d/32;
                    int detail=(x+(moves ? band*7 : 0))/(moves ? 23+band : 23);
                    if (layout && (layout!=2 || (x>width/3 && x<2*width/3)))
                        luma+=8+20*(detail%2);
                    else luma+=8;
                }
                p={luma,512,512};return true;
            },[]{return true;});
            if (layout==3) {
                check(result.complete && result.kind!=Kind::Bars && result.pictureRowDepth[bottom?1:0]>0,
                    "dim spatial detail outside an interior shelf vetoes its horizontal crop");
            } else {
                check(result.complete && result.kind==Kind::Bars && result.top==(bottom?146:158) &&
                    result.bottom==height-(bottom?158:146),
                    "uniform lift, stationary lateral texture and a localized overlay preserve real matte");
            }
        }
    }
}

// A bright inset panel over dark arena footage. The player controls can
// black out one strip while detail survives in the other. An old crop
// must also be challenged when the overlay obscures the original seam.
static void CheckDimStripBehindPanel() {
    constexpr int width=3840, height=2160, depth=176;
    for (int black : {0,64}) for (bool bottom : {false,true}) {
        for (int style=0; style<8; ++style) {
            const auto read = [=](int x,int y) {
                const int d=bottom ? height-1-y : y;
                if (d>=depth && d<height-184) return black+280;
                if (d>=depth) return black;
                const int band=d/44;
                // Dim edges in disjoint areas. No single sampled row
                // needs to have identifiable detail across its full width.
                const bool visible=(band%2) ? x>width/3 : x<2*width/3;
                const int ink=20*((x+band*19)/(27+band)%2);
                switch (style) {
                case 0:
                    // Scattered highlights accompany the low-contrast texture.
                    if (visible && (x<width/6 || x>=5*width/6) && band>0)
                        return black+8+ink*3;
                    return black+8+(visible ? ink : 0);
                case 1: return black+40+(x*17+d*23)%11;
                case 2: return black+10+20*((x/31)%2)+band;
                case 3: return black+8+(x>width/3 && x<2*width/3 ? ink : 0);
                case 4: return black+8+(band==1 || band==2 ? ink : 0);
                case 5: return black+8+(x<width/8 && d>32 && d<125 ? ink : 0);
                case 6: return black+8+(visible ? ink : 0);
                default: return black+8+(visible ? (x<width/6 ? ink*3 : ink) : 0);
                }
            };
            auto result=Measure(width,height,black,[&](int x,int y,Pixel& p) {
                p={read(x,y),512,512};return true;
            },[]{return true;});
            bool failed=false;
            Edge held;held.depth=depth;held.contrast=240;
            const int conflict=RetainedRowCrossing(width,height,bottom,held,184,black,read,failed);
            if (style==0) {
                check(result.complete && result.kind!=Kind::Bars && result.pictureRowDepth[bottom]>0,
                    "one dim strip with distributed edges disproves an inset panel");
                check(!failed && conflict>0 && conflict<=depth,
                    "an old crop cannot discard distributed picture on one side");
            } else {
                check(result.complete && result.kind==Kind::Bars &&
                    result.top==(bottom?184:depth) && result.bottom==height-(bottom?depth:184),
                    "noise, lateral shading, captions and localized marks keep genuine bars");
                check(!failed && !conflict,"localized or static detail cannot release a retained crop");
            }
        }
    }
    // White glyphs spread across both flanks and center are insufficient on
    // their own. A partial scan must not return evidence for a held crop.
    bool failed=false;
    const auto lettering=[](int x,int y) {
        return 64+700*(((x+17*(y/44))/(23+y/44))%2);
    };
    check(!DistributedRowDetail(width,height,false,depth,64,lettering,failed),
        "bright overlay strokes alone do not establish dim picture");
    int reads=0;
    const auto interrupted=[&](int x,int y) {
        if (++reads>=30) failed=true;
        return 64+((x+y)%5)*32;
    };
    check(!DistributedRowDetail(width,height,false,depth,64,interrupted,failed) && failed,
        "an incomplete row-detail check has no crop authority");
}
static void CheckIndependentBoundarySpan() {
    constexpr int w=3840,h=2160;
    for (int side=0;side<4;++side) for (int black : {0,64}) {
        const bool row=(side&1)!=0;
        const int across=row?w:h,extent=row?h:w;
        Edge edge;edge.depth=150;edge.uncertainty=28;edge.contrast=36;
        for (int shape=0;shape<4;++shape) {
            auto read=[&](int x,int y) {
                const int a=row?x:y, coord=row?y:x;
                const int d=side<2?coord:extent-1-coord;
                int ycode=black+18;
                if (d<edge.depth) return ycode;
                // Aligned thin ticks, one long tile side, a nearby different
                // line, and a real partly obscured boundary of the same level.
                if (shape==0 && std::abs((a+across/20)%(across/10)-across/20)<3) ycode+=80;
                if (shape==1 && a>=across/3 && a<across/3+across/5) ycode+=80;
                if (shape==2 && d>=edge.depth+edge.uncertainty) ycode+=80;
                if (shape==3 && (a<across/4 || a>3*across/4)) ycode+=36;
                return ycode;
            };
            bool failed=false;
            check(BoundaryHasSpan(w,h,side,edge,0,across,read,failed)==(shape==3),
                "both axes require support at the measured native coordinate beyond the candidate lanes");
        }
    }
}

static void CheckObjectsCrossingHorizontalBoundary() {
    constexpr int w=3840,h=2160;
    for (int black : {0,64}) for (bool bottom : {false,true}) {
        for (int layout=0;layout<5;++layout) {
            const int floor=black+12;
            Edge edge;edge.depth=158;edge.matte=floor;
            auto read=[&](int x,int y) {
                const int d=bottom?h-1-y:y;
                const bool outer=x>w/20 && x<w/8;
                const bool center=x>w/3 && x<7*w/16;
                const bool right=x>9*w/16 && x<5*w/8;
                const bool object=(outer && layout!=1 && layout!=2) || center || (right && layout!=1);
                if (object && std::abs(d-edge.depth)<24 && (layout!=3 || d>=edge.depth))
                    return floor+72;
                return floor+(d>=edge.depth && layout==4?148:0);
            };
            bool failed=false;
            const auto witness=CrossingPictureRowDepth(w,h,bottom,edge,black,read,failed);
            check(layout==0 ? witness>0 && witness<=edge.depth : witness==0,
                "only dispersed objects crossing a weak seam dispute matte: center captions, sparse marks and real steps stay eligible");
        }
    }
}

// Bright, straight panel edges surrounded by a dim but detailed picture.
// The same boundaries without the distributed diagonal marks are genuine
// raised, uneven mattes. A small isolated mark must not defeat that control.
static void CheckDarkPanelExteriors() {
    constexpr int width = 3840, height = 2160;
    for (int axis : {0,1}) for (int black : {0,64}) {
        const int band = axis ? 174 : 322;
        const Prior prior{width,height,axis ? 0 : band,axis ? band : 0,
            axis ? width : width-band,axis ? height-band : height,true};
        for (bool picture : {false,true}) {
            const auto result = Measure(width,height,black,[&](int x,int y,Pixel& p) {
                const int a = axis ? x : y;
                const int d = axis ? (std::min)(y,height-1-y) : (std::min)(x,width-1-x);
                const bool mark = picture ? (3*d+2*a)%463 < 25 :
                    (a >= 300 && a < 370 && d >= 50 && d < 88);
                p.luma = d >= band ? black+300 : black+6+(d/11+a/23)%20+(mark?110:0);
                return true;
            },[]{return true;},24000,&prior);
            check(result.complete && !result.budgetExhausted && (picture ?
                (result.exteriorPictureConflict[axis] && !result.acceptedPairAttempt[axis] &&
                    result.kind != Kind::Bars) :
                (result.kind == Kind::Bars && result.left == prior.left && result.right == prior.right &&
                    result.top == prior.top && result.bottom == prior.bottom)),
                picture ? "distributed picture outside a panel defeats a remembered crop" :
                    "uneven raised bars with isolated marks keep their exact boundaries");
        }
    }
}


int main(){
 CheckDarkPanelExteriors();
 CheckIndependentBoundarySpan();
 CheckObjectsCrossingHorizontalBoundary();
 CheckDimPictureOutsideShelf();
 CheckDimStripBehindPanel();
 CheckNearBlackPerimeter();
 CheckDarkPictureEntry();
 CheckInsetGraphicMargins();
 auto a=scene(3840,2160,0,277,0,277,true,true);
 dump(a);check(a.kind==Kind::Bars&&a.top==277&&a.bottom==1883&&a.left==0&&a.right==3840,"dirty scope with bottom captions and unsnapped ratio");
 auto b=scene(1920,1080,240,0,240,0);
 check(b.kind==Kind::Bars&&b.left==240&&b.right==1680&&b.top==0,"pillarbox");
 auto texturedSides=[](int x,int y,int&v){
   const int depth=std::min(x,3839-x);
   v=depth>=1120?460:136;
   if(depth<1000 && y>=160 && y<1200)
     v+=int(110*std::pow(std::sin(depth/210.0),2));
   return true;
 };
 const Prior falsePanel{3840,2160,1120,0,2720,2160,true};
 auto panel=Measure(3840,2160,64,texturedSides,[]{return true;},24000,&falsePanel);
 check(panel.complete&&panel.kind!=Kind::Bars&&panel.acceptedPairAttempt[0]==0,
       "distributed picture detail inside both proposed side bars vetoes the crop");
 auto narrow=scene(3840,2160,1120,0,1120,0);
 check(narrow.kind==Kind::Bars&&narrow.left==1120&&narrow.right==2720,
       "genuine black pillarbox can have the same narrow geometry");
 auto c=scene(1920,1080,100,120,100,120);
 dump(c);check(c.kind==Kind::Bars&&c.left==100&&c.top==120&&c.right==1820&&c.bottom==960,"windowbox");
 auto full=scene(1920,1080,0,0,0,0);
 check(full.kind==Kind::FullRaster,"positive full raster");
 auto dark=Measure(1920,1080,64,[](int,int,int&v){v=70;return true;},[]{return true;});
 check(dark.complete&&dark.kind==Kind::Unknown,"dark ambiguity is not full raster");
 auto gradient=Measure(1920,1080,64,[](int,int y,int&v){v=64+std::min(y,1079-y)/3;return true;},[]{return true;});
 check(gradient.kind==Kind::Unknown,"smooth dark scene gradient is not a bar");
 auto read=Measure(1920,1080,64,[](int,int,int&){return false;},[]{return true;});
 check(!read.complete&&read.kind==Kind::Unknown,"failed source read");
 auto budget=Measure(1920,1080,64,[](int,int,int&v){v=300;return true;},[]{return false;});
 check(!budget.complete&&budget.kind==Kind::Unknown&&budget.samples==0,"expired deadline");
 auto cap=Measure(1920,1080,64,[](int,int,int&v){v=300;return true;},[]{return true;},70);
 check(!cap.complete&&cap.kind==Kind::Unknown&&cap.samples==70,"hard sample cap");
 auto fullRange=Measure(1920,1080,0,[](int,int y,int&v){v=y<140||y>=940?12:240;return true;},[]{return true;});
 check(fullRange.kind==Kind::Bars&&fullRange.top==140&&fullRange.bottom==940,"full-range lifted matte");
 for(int black : {0,64}){
   auto raised=Measure(1920,1080,black,[=](int x,int y,int&v){
     v=black+((y<137||y>=943)?108+(x+3*y)%7:270+(x+y)%32);
     return true;
   },[]{return true;});
   check(raised.kind==Kind::Bars&&raised.top==137&&raised.bottom==943,"raised textured matte with straight relative edge");
   auto panel=Measure(1920,1080,black,[=](int,int y,int&v){
     v=black+((y<137||y>=943)?340:370);return true;
   },[]{return true;});
   check(panel.kind!=Kind::Bars,"small inward step on bright exterior cannot authorize crop");
   for(const int leftMatte:{80,240}){
     auto middleGray=Measure(1920,1080,black,[=](int x,int,int& v){
       v=black+(x<240?leftMatte:x>=1680?240:580);return true;
     },[]{return true;});
     check(middleGray.complete && middleGray.kind!=Kind::Bars,
           "middle-gray side artwork is retained at a 4:3 boundary despite high contrast");
   }
   auto mismatch=Measure(1920,1080,black,[=](int x,int,int& v){
     v=black+(x<240?12:x>=1680?108:580);return true;
   },[]{return true;});
   check(mismatch.complete && mismatch.kind!=Kind::Bars && mismatch.exteriorPictureConflict[0],
         "incompatible opposing gray plateaus do not establish matching mattes");
 }
 auto tiny=scene(64,64,0,10,0,10);
 check(tiny.complete&&tiny.kind==Kind::Bars&&tiny.top==10&&tiny.bottom==54,"minimum supported raster");
 auto large=scene(8192,4320,0,600,0,600,true);
 dump(large);check(large.complete&&large.kind==Kind::Bars&&large.top==600&&large.bottom==3720&&large.samples<=24000,"large raster stays sample bounded");
 // Center graphics add an even stronger edge after an established pillarbox.
 // The shallow matte and first picture pixels determine the source boundary.
 for(int matte : {64,96}){
   Prior deepHint{3840,2160,320,0,3520,2160,true};
   auto nested=Measure(3840,2160,64,[=](int x,int y,int&v){
     const int depth=std::min(x,3839-x);
     v=depth<220?matte:(depth<320?matte+48+(y/18)%113:720);
     return true;
   },[]{return true;},24000,&deepHint);
   check(nested.kind==Kind::Bars&&nested.left==220&&nested.right==3620,
         "picture beyond clean exterior matte defeats stronger interior pair and history");
 }
 auto competing=[](int,int y,int&v){v=y<68||y>=2092?12:(y>=1838?40:600);return true;};
 auto paired=Measure(3840,2160,0,competing,[]{return true;});
 check(paired.kind==Kind::Bars&&paired.top==68&&paired.bottom==2092,"pair weaker real bottom edge against stronger interior edge");
 auto occluded=[](int x,int y,int&v){v=y<276||y>=1884?12:300;if(y>=1884&&x>1100&&x<2800)v=700;return true;};
 auto partial=Measure(3840,2160,0,occluded,[]{return true;});
 check(partial.kind==Kind::Bars&&partial.top==276&&partial.bottom==1884,"one strong edge with partial opposing evidence");
 Prior prior{3840,2160,0,276,3840,1884,true};
 auto withPrior=Measure(3840,2160,0,occluded,[]{return true;},24000,&prior);
 check(withPrior.kind==Kind::Bars&&withPrior.bottom==partial.bottom&&withPrior.score>partial.score,"measured history corroborates without moving boundaries");
 auto contradicted=Measure(3840,2160,0,competing,[]{return true;},24000,&prior);
 check(contradicted.kind==Kind::Bars&&contradicted.top==68&&contradicted.bottom==2092,"current expansion overrides incompatible history");
 auto missing=Measure(3840,2160,0,[](int,int y,int&v){v=y<276?12:300;return true;},[]{return true;},24000,&prior);
 check(missing.kind==Kind::Unknown,"one edge plus history cannot invent missing opposite bar");
 auto sidePicture=Measure(3840,2160,0,[](int x,int y,int&v){v=(y<276||y>=1884)&&x>=40?12:300;return true;},[]{return true;},24000,&prior);
 check(sidePicture.kind==Kind::Unknown,"visible picture at the side of a matte-like panel vetoes crop");
 auto uneven=Measure(1920,1080,64,[](int x,int y,int&v){int edge=x<400?120:124;v=y<edge||y>=1080-edge?64:300;return true;},[]{return true;});
 check(uneven.kind==Kind::Bars&&uneven.top==120&&uneven.bottom==960,"rough boundary retains earliest measured picture instead of median crop");
 // A stronger staggered interior edge wins coarse ranking, then loses native
 // support. The weaker straight picture boundary must remain available.
 auto refinementCompetition=[](int x,int y,int&v){
   const int lane=x/384;
   const int top=112+(lane%3)*12,bottom=112+((lane+1)%3)*12;
   v=(y<68||y>=2092)?12:((y<top||y>=2160-bottom)?22:600);
   return true;
 };
 auto recovered=Measure(3840,2160,0,refinementCompetition,[]{return true;});
 check(recovered.complete&&recovered.kind==Kind::Bars&&recovered.top==68&&recovered.bottom==2092&&
       recovered.pairAttempts[1]==2&&recovered.acceptedPairAttempt[1]==2,
       "failed native refinement retries retained true picture boundary");
 // Sweep interruption points through this small fixture, proving that retry
 // cannot publish an accepted prefix when either work bound expires.
 bool capSafe=true,deadlineSafe=true,capInterruptedRetry=false,deadlineInterruptedRetry=false;
 for(size_t limit=0;limit<recovered.samples;limit+=128){
   auto capped=Measure(3840,2160,0,refinementCompetition,[]{return true;},limit);
   capSafe=capSafe&&!capped.complete&&capped.kind==Kind::Unknown&&capped.samples<=limit&&
       capped.acceptedPairAttempt[0]==0&&capped.acceptedPairAttempt[1]==0;
   capInterruptedRetry=capInterruptedRetry||capped.pairAttempts[1]>=2;
   size_t reads=0;
   auto expired=Measure(3840,2160,0,[&](int x,int y,int&v){++reads;return refinementCompetition(x,y,v);},
       [&]{return reads<limit;});
   deadlineSafe=deadlineSafe&&!expired.complete&&expired.kind==Kind::Unknown&&
       expired.acceptedPairAttempt[0]==0&&expired.acceptedPairAttempt[1]==0;
   deadlineInterruptedRetry=deadlineInterruptedRetry||expired.pairAttempts[1]>=2;
 }
 check(capSafe&&capInterruptedRetry,"sample budget during retry publishes no incomplete crop");
 check(deadlineSafe&&deadlineInterruptedRetry,"deadline during retry publishes no incomplete crop");
 auto contradictedRetry=Measure(3840,2160,0,[&](int x,int y,int&v){
   refinementCompetition(x,y,v);if(x<40)v=600;return true;
 },[]{return true;});
 check(contradictedRetry.complete&&contradictedRetry.kind==Kind::Unknown&&
       contradictedRetry.pairAttempts[1]==2&&contradictedRetry.acceptedPairAttempt[1]==0,
       "retried pair still rejects exterior picture without further retry");
 // The full-extent hypothesis needs structured picture, not elevated black.
 auto structured=[](int x,int y){return int(250+90*std::sin(x/470.0)+60*std::cos(y/400.0));};
 auto noise=[](int x,int y){return (x*73+y*37+x*y*11)%17-8;};
 auto positiveFull=Measure(3840,2160,0,[&](int x,int y,int&v){v=structured(x,y);return true;},[]{return true;});
 check(positiveFull.kind==Kind::FullRaster&&positiveFull.fullExtentQualified&&positiveFull.fullExtentScore==1,
       "structured picture supports full extent on all four edges");
 auto raisedFull=Measure(3840,2160,0,[&](int x,int y,int&v){v=64+noise(x,y);return true;},[]{return true;});
 check(raisedFull.kind==Kind::FullRaster&&!raisedFull.fullExtentQualified,
       "raised noisy level alone does not qualify full extent");
 auto darkSidePicture=[&](int x,int y,int&v){
   const double blend=(std::min)(1.0,x/1200.0);
   v=int((1-blend)*(64+noise(x,y))+blend*structured(x,y));return true;
 };
 auto threeEdges=Measure(3840,2160,0,darkSidePicture,[]{return true;});
 check(threeEdges.kind==Kind::FullRaster&&threeEdges.fullExtentQualified&&
       !threeEdges.pictureEdgeSupported[0]&&threeEdges.unpairedBoundarySupport[0]==0,
       "three structured edges can outweigh dark side without coherent bar boundary");
 auto blackSide=Measure(3840,2160,0,[&](int x,int y,int&v){
   const double blend=(std::min)(1.0,x/1600.0);
   v=int(blend*structured(x,y));return true;
 },[]{return true;});
 check(blackSide.kind==Kind::FullRaster&&blackSide.fullExtentQualified&&blackSide.fullScore<.88&&
       !blackSide.pictureEdgeSupported[0],"three structured edges do not require brightness on dark fourth edge");
 for(int rise:{6,10,100}){
   auto oneSided=Measure(3840,2160,0,[&](int x,int y,int&v){
     if(x<490)v=64+noise(x,y);
     else {const double blend=(std::min)(1.0,(x-490)/1200.0);
       v=int((1-blend)*(64+rise+noise(x,y))+blend*structured(x,y));}
     return true;
   },[]{return true;});
   check(!oneSided.fullExtentQualified&&oneSided.unpairedBoundarySupport[0]>0,
         "coherent asymmetric raised bar competes with three-edge full hypothesis");
 }
 for(int rise:{6,100}){
   auto texturedBar=Measure(3840,2160,0,[&](int x,int y,int&v){
     const int matte=int(64+25*std::sin(y/400.0));
     if(x<490)v=matte;
     else {const double blend=(std::min)(1.0,(x-490)/1200.0);
       v=int((1-blend)*(matte+rise)+blend*structured(x,y));}
     return true;
   },[]{return true;});
   check(!texturedBar.fullExtentQualified&&texturedBar.unpairedBoundarySupport[0]>0,
       "structured texture on raised one-sided bar cannot erase its inward boundary");
 }
 auto raisedScope=Measure(3840,2160,0,[&](int x,int y,int&v){
   v=(y<276||y>=1884)?64+noise(x,y):structured(x,y);return true;
 },[]{return true;});
 check(!raisedScope.fullExtentQualified,"raised noisy scope bars do not qualify full extent");
 auto cornerOverlay=Measure(3840,2160,0,[&](int x,int y,int&v){
   v=64+noise(x,y);if((x<160||x>=3680)&&(y<90||y>=2070))v=structured(x,y);return true;
 },[]{return true;});
 check(!cornerOverlay.fullExtentQualified,"corner overlays do not establish full picture extent");
 auto incompleteFull=Measure(3840,2160,0,darkSidePicture,[]{return true;},threeEdges.samples-32);
 check(!incompleteFull.complete&&!incompleteFull.fullExtentQualified&&incompleteFull.kind==Kind::Unknown,
       "incomplete positive extent probe has no full-raster authority");
 size_t extentReads=0;
 auto expiredExtent=Measure(3840,2160,0,[&](int x,int y,int&v){++extentReads;return darkSidePicture(x,y,v);},
   [&]{return extentReads<threeEdges.samples-32;});
 check(!expiredExtent.complete&&!expiredExtent.fullExtentQualified&&expiredExtent.kind==Kind::Unknown,
       "deadline during structured extent probe publishes no accepted prefix");
 double total=0,worst=0;size_t samples=0;
 for(int i=0;i<100;++i){auto start=std::chrono::steady_clock::now();auto result=scene(3840,2160,0,277,0,277,true,true);
 auto ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();total+=ms;worst=std::max(worst,ms);samples=result.samples;}
 std::printf("Synthetic UHD: mean %.3f ms, max %.3f ms, samples %zu (not live pipeline timing)\n",total/100,worst,samples);
 return failures?1:0;
}
