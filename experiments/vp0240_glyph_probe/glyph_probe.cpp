// Offline experiment only. No presentation, crop, cleanup or reuse authority.
#include <SubtitleBoxDetector.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

using Clock=std::chrono::steady_clock;
static double Millis(Clock::time_point t){return std::chrono::duration<double,std::milli>(Clock::now()-t).count();}
static bool SameRect(const SubtitleBoxRect& a,const SubtitleBoxRect& b){return a.left==b.left&&a.top==b.top&&a.right==b.right&&a.bottom==b.bottom;}
static uint64_t InkHash(const SubtitleInkSnapshot* ink){uint64_t h=14695981039346656037ull;if(!ink)return 0;for(auto w:ink->ownedInk){h^=w;h*=1099511628211ull;}return h;}

struct Frame {
    std::vector<uint8_t> data;
    AnalysisLumaSource source{};
    uint64_t sequence=0,sourceFrame=0,timestamp=0,sourceFormat=0,viewport=0,renderer=0,domain=0,policy=0,continuity=0;
    int top=0,bottom=0,script=1,nearBar=20,optimization=0;
    bool discontinuity=false;
    void Bind(){source.data=data.data();source.dataBytes=data.size();}
};

struct Context {
    uint64_t generation=0,sourceFormat=0,viewport=0,renderer=0,domain=0,policy=0,continuity=0;
    int width=0,height=0,top=0,bottom=0,script=0,nearBar=0,optimization=0,format=0,encoding=0,color=0,range=0,alignment=0;
    size_t rowBytes=0,chromaRowBytes=0;
    explicit Context(const Frame& f):generation(f.source.generation),sourceFormat(f.sourceFormat),viewport(f.viewport),renderer(f.renderer),domain(f.domain),policy(f.policy),continuity(f.continuity),width(f.source.width),height(f.source.height),top(f.top),bottom(f.bottom),script(f.script),nearBar(f.nearBar),optimization(f.optimization),format(int(f.source.format)),encoding(int(f.source.encoding)),color(int(f.source.colorspace)),range(int(f.source.range)),alignment(f.source.rgbBitAlignment),rowBytes(f.source.rowBytes),chromaRowBytes(f.source.chromaRowBytes){}
    bool Same(const Context& b) const{return generation==b.generation&&sourceFormat==b.sourceFormat&&viewport==b.viewport&&renderer==b.renderer&&domain==b.domain&&policy==b.policy&&continuity==b.continuity&&width==b.width&&height==b.height&&top==b.top&&bottom==b.bottom&&script==b.script&&nearBar==b.nearBar&&optimization==b.optimization&&format==b.format&&encoding==b.encoding&&color==b.color&&range==b.range&&alignment==b.alignment&&rowBytes==b.rowBytes&&chromaRowBytes==b.chromaRowBytes;}
};

struct Oracle {
    SubtitleBoxResult result{};
    std::shared_ptr<const SubtitleInkSnapshot> ink;
    bool qualified=false;
};
static bool ShapeEqual(const Oracle& a,const Oracle& b){
    if(!a.qualified||!b.qualified||a.result.lineCount!=b.result.lineCount||!a.ink||!b.ink)return false;
    if(a.ink->width!=b.ink->width||a.ink->height!=b.ink->height||a.ink->step!=b.ink->step||a.ink->sourceRows!=b.ink->sourceRows||a.ink->ownedInk!=b.ink->ownedInk)return false;
    for(int i=0;i<a.result.lineCount;++i)if(!SameRect(a.result.lineBounds[i],b.result.lineBounds[i])||a.result.lineSignatures[i]!=b.result.lineSignatures[i])return false;
    return true;
}
// This compares detector geometry fields only. It is not current cleanup proof.
static bool GeometryEqual(const Oracle& a,const Oracle& b){
    if(!ShapeEqual(a,b)||!SameRect(a.result.bounds,b.result.bounds)||!SameRect(a.result.sourcePanel,b.result.sourcePanel)||!SameRect(a.result.provenSourcePanel,b.result.provenSourcePanel)||!SameRect(a.result.capturePanel,b.result.capturePanel)||a.result.capturePanelMeasured!=b.result.capturePanelMeasured)return false;
    for(int i=0;i<3;++i)if(!SameRect(a.result.linePanels[i],b.result.linePanels[i])||!SameRect(a.result.lineCapturePanels[i],b.result.lineCapturePanels[i]))return false;
    return true;
}
static Oracle Analyze(SubtitleBoxDetector& detector,const Frame& f,double& ms){
    // Production shared-native path retains this scanner and its capacities,
    // while resetting detector state for each distinct source.
    detector.SetScriptHint(static_cast<SubtitleScriptHint>(f.script));
    detector.SetNearBarDistance(f.nearBar);detector.SetOptimizationMode(f.optimization);
    auto start=Clock::now();detector.Reset();auto r=detector.Analyze(f.source,f.top,f.bottom,f.sequence,f.viewport);ms=Millis(start);
    auto ink=detector.InkSnapshot();
    const bool complete=(f.top==0||r.topSearchComplete)&&(f.bottom==f.source.height||r.bottomSearchComplete);
    const bool ok=r.detected&&!r.held&&!r.confirmationPending&&!r.workLimit&&r.lineCount>=1&&r.lineCount<=3&&complete&&ink&&ink->paletteValid&&ink->rawEvidenceComplete&&std::any_of(ink->ownedInk.begin(),ink->ownedInk.end(),[](uint64_t b){return b!=0;});
    return {r,ink,ok};
}

// Exact sampled coordinates which the glyph-ROI check actually reads.
static bool CheckedGlyphPosition(const Oracle& seed,int x,int sy,int sourceHeight){
    const auto& ink=*seed.ink;const int step=ink.step,w=ink.width;
    for(int line=0;line<seed.result.lineCount;++line){const auto& b=seed.result.lineBounds[line];
        const int left=(std::max)(0,b.left-step*2)/step,right=(std::min)(w,(b.right+step*3-1)/step);
        if(x>=left&&x<right&&sy>=(std::max)(0,b.top-step*2)&&sy<(std::min)(sourceHeight,b.bottom+step*2))return true;
    }return false;
}
static void CheckRegressionHelpers(){
    Oracle o;auto ink=std::make_shared<SubtitleInkSnapshot>();ink->width=160;ink->height=100;ink->step=1;ink->ownedInk.resize((160*100+63)/64);const size_t recovered=80*160+80;ink->ownedInk[recovered/64]|=uint64_t{1}<<(recovered%64);o.ink=ink;
    o.result.lineCount=1;o.result.lineBounds[0]={20,20,30,30};
    // A recovered owned sample outside every checked span must never be exempt.
    if(!ink->Get(80,80,true)||!CheckedGlyphPosition(o,20,20,100)||CheckedGlyphPosition(o,80,80,100))throw std::runtime_error("checked-span coverage regression");
}

struct Result {const char* value="unknown";const char* reason="unseeded";uint64_t samples=0;int64_t bytes=0;double ms=0,seedMs=0;uint64_t seedSamples=0;int64_t seedBytes=0;int vetoX=-1,vetoY=-1,vetoLuma=-1,vetoContrast=-1;};
struct Span {int y=0,x=0,stride=0;bool glyph=false;std::vector<uint8_t> expected;};
// Every acquired owner, including recovered owner pixels outside line bounds,
// must be checked; otherwise the lane cannot claim even full sampled shape.
static bool AllOwnedCovered(const SubtitleInkSnapshot& ink,const std::vector<Span>& spans){
    if(ink.width<=0||ink.height<=0||ink.step<=0||ink.sourceRows.size()!=size_t(ink.height))return false;
    const size_t count=size_t(ink.width)*size_t(ink.height),words=(count+63)/64;
    if(ink.ownedInk.size()!=words)return false;
    std::vector<uint64_t> checked(words,0);
    for(const auto& span:spans){
        const auto row=std::lower_bound(ink.sourceRows.begin(),ink.sourceRows.end(),span.y);
        if(row==ink.sourceRows.end()||*row!=span.y||span.stride!=ink.step||span.x%ink.step)return false;
        const size_t y=size_t(row-ink.sourceRows.begin());
        for(size_t i=0;i<span.expected.size();++i)if(span.expected[i]!=255){
            const size_t x=size_t(span.x/ink.step)+i;if(x>=size_t(ink.width))return false;
            const size_t bit=y*size_t(ink.width)+x;checked[bit/64]|=uint64_t{1}<<(bit%64);
        }
    }
    for(size_t i=0;i<words;++i)if(ink.ownedInk[i]&~checked[i])return false;
    return true;
}
static void CheckBackedCoverage(){
    SubtitleInkSnapshot ink;ink.width=160;ink.height=100;ink.step=1;ink.sourceRows.resize(100);
    for(int y=0;y<100;++y)ink.sourceRows[y]=y;
    ink.ownedInk.resize((160*100+63)/64);const size_t bit=80*160+80;ink.ownedInk[bit/64]|=uint64_t{1}<<(bit%64);
    Span other;other.y=20;other.x=20;other.stride=1;other.expected={0};std::vector<Span> spans{other};
    if(AllOwnedCovered(ink,spans))throw std::runtime_error("uncovered recovered owner incorrectly accepted");
    spans[0].y=80;spans[0].x=80;
    if(!AllOwnedCovered(ink,spans))throw std::runtime_error("checked owner incorrectly rejected");
    spans[0].expected[0]=255;
    if(AllOwnedCovered(ink,spans))throw std::runtime_error("masked owner incorrectly accepted");
}
class Probe {
    bool dense=false,ready=false; int mode=0;
    uint64_t seedSeq=0,lastSeq=0,lastFrame=0,lastTimestamp=0;
    Context context{Frame{}};
    std::vector<Span> spans;
    Oracle seedOracle{};
    int threshold=0,black=0,inkU=0,inkV=0;
    static constexpr uint64_t MaxAge=48;
    std::array<AnalysisLumaSample,960> scratch{};
    uint8_t Classify(const AnalysisLumaSample& s,bool glyph) const {
        const bool bright=s.luma>=threshold && std::abs(int(s.chromaU)-inkU)<=80&&std::abs(int(s.chromaV)-inkV)<=80;
        return uint8_t((bright?1:0)|((glyph && s.luma<=black)?2:0));
    }
    bool ReadSpan(const Frame& f,Span& span,bool build,Result& r){
        const size_t n=span.expected.size();if(!n||n>scratch.size())return false;
        if(!f.source.SampleRow(span.y,span.x,span.stride,scratch.data(),n))return false;
        r.samples+=n;
        for(size_t i=0;i<n;++i){const auto value=Classify(scratch[i],span.glyph);if(build){if(span.expected[i]!=255)span.expected[i]=value;}else if(span.expected[i]!=255 && span.expected[i]!=value){r.vetoX=span.x+int(i)*span.stride;r.vetoY=span.y;return false;}}
        return true;
    }
    static int64_t LogicalBytes(const Frame& f,uint64_t samples){
        return f.source.format==AnalysisLumaFormat::P010||f.source.format==AnalysisLumaFormat::P210||f.source.format==AnalysisLumaFormat::DecodedDolbyVision422?int64_t(samples)*6:-1;
    }
public:
    explicit Probe(bool d,int m=0):dense(d),mode(m){}
    uint64_t SeedSequence() const{return ready?seedSeq:0;}
    const Oracle& SeedOracle() const{return seedOracle;}
    Result Check(const Frame& f){
        auto start=Clock::now();Result r;
        if(!ready)r.reason="unseeded";
        else if(f.discontinuity||!context.Same(Context(f))){r.reason="context_or_cut";}
        else if(f.sequence!=lastSeq+1 || f.sourceFrame!=lastFrame+1 || !f.timestamp || f.timestamp<=lastTimestamp){r.reason="source_gap_or_order";}
        else if(f.sequence-seedSeq>MaxAge){r.reason="seed_expired";}
        else {
            r.value="hit";r.reason="candidate_only_incomplete_coverage";
            for(auto& span:spans)if(!ReadSpan(f,span,false,r)){r.value="miss";r.reason=span.glyph?"glyph_or_backing_changed":"band_signal_changed";break;}
            if((mode==3||mode==5||mode==6||mode==7) && std::strcmp(r.value,"hit")==0){
                // Current frame only: inspect every sampled encoded-bar row,
                // excluding only oracle-owned seed coordinates. Picture-side
                // bright/weak points need adjacent current dark backing.
                const auto& ink=*seedOracle.ink; const int step=ink.step,w=ink.width,h=ink.height;
                const int depth=(std::max)(24,h/7)+(f.nearBar+step-1)/step;
                const int topEnd=(std::min)(h,(f.top+step-1)/step+depth);
                const int bottomStart=(std::max)(0,(f.bottom+step-1)/step-depth);
                for(int phase=0;phase<2 && std::strcmp(r.value,"hit")==0;++phase) for(int y=0;y<h;++y){const int sy=ink.sourceRows[y];
                    const bool bar=(f.top>0&&sy<f.top) || (f.bottom<f.source.height&&sy>=f.bottom);
                    const bool bottomAnchor=(seedOracle.result.anchor.Valid()?(seedOracle.result.anchor.top+seedOracle.result.anchor.bottom):(seedOracle.result.bounds.top+seedOracle.result.bounds.bottom))>=f.source.height;
                    const bool pic=(sy>=f.top && sy<f.bottom && ((f.top>0&&y<topEnd) || (f.bottom<f.source.height&&y>=bottomStart))) && (mode!=7||(bottomAnchor?y>=bottomStart:y<topEnd));
                    if((phase==0&&!bar)||(phase==1&&!pic))continue;
                    if(!f.source.SampleRow(sy,0,step,scratch.data(),size_t(w))){r.value="unknown";r.reason="sample_failed";break;}
                    r.samples+=w;int rowPotential=0;
                    for(int x=0;x<w;++x){
                        const bool covered=CheckedGlyphPosition(seedOracle,x,sy,f.source.height);
                        if(covered&&(mode!=3||ink.Get(x,y,true)))continue;
                        const int l=scratch[x].luma;
                        const bool nonblack=l>black+20;
                        const bool backing=(x>0&&scratch[x-1].luma<=black+20)||(x+1<w&&scratch[x+1].luma<=black+20);
                        if(pic&&l>black+30&&backing)++rowPotential;
                        if((bar&&nonblack)||(pic&&l>black+30&&backing&&(mode!=6||rowPotential>=8))){
                            r.value="miss";r.reason=bar?"bar_potential_ink":"picture_backed_potential";
                            r.vetoX=x*step;r.vetoY=sy;r.vetoLuma=l;
                            const int a=x>0?scratch[x-1].luma:l,b=x+1<w?scratch[x+1].luma:l;
                            r.vetoContrast=l-(std::min)(a,b);break;
                        }
                    }
                    if(std::strcmp(r.value,"hit")!=0)break;
                }
            }
        }
        r.bytes=LogicalBytes(f,r.samples);r.ms=Millis(start);return r;
    }
    bool Seed(const Frame& f,const Oracle& o,Result& r){
        auto start=Clock::now();ready=false;spans.clear();seedOracle={};
        if(!o.qualified||!o.ink||f.discontinuity||!f.sequence||!f.sourceFrame||!f.timestamp||!f.sourceFormat||!f.domain||!f.policy||!f.continuity||f.optimization!=0){r.seedMs=Millis(start);return false;}
        const auto& ink=*o.ink;const int step=ink.step,w=ink.width,h=ink.height;
        if(step<1||w<1||w>960||h<1||h>540||ink.sourceRows.size()!=size_t(h)){r.seedMs=Millis(start);return false;}
        threshold=ink.inkFloor;black=ink.blackLimit;inkU=ink.inkU;inkV=ink.inkV;
        const auto addSpan=[&](int sy,int x,int stride,int count,bool glyph){if(count<=0||count>960)return false;Span s;s.y=sy;s.x=x;s.stride=stride;s.glyph=glyph;s.expected.resize(size_t(count));spans.push_back(std::move(s));return true;};
        size_t maskedOwned=0;
        for(int line=0;line<o.result.lineCount;++line){const auto& b=o.result.lineBounds[line];if(!b.Valid()){r.seedMs=Millis(start);return false;}
            const int left=(std::max)(0,b.left-step*2)/step,right=(std::min)(w,(b.right+step*3-1)/step);
            for(int y=0;y<h;++y)if(ink.sourceRows[y]>=(std::max)(0,b.top-step*2)&&ink.sourceRows[y]<(std::min)(f.source.height,b.bottom+step*2))
                if(!addSpan(ink.sourceRows[y],left*step,step,right-left,true)){r.seedMs=Millis(start);return false;}
                else if(mode==2||mode==3){auto& span=spans.back();for(int x=left;x<right;++x)if(!ink.Get(x,y,true))span.expected[size_t(x-left)]=255;}
                else if(mode==8){
                    // Compare only detector-owned glyph samples and acquired dark
                    // samples inside the measured card interior or physical bar.
                    // Nothing here grants current-pixel/cleanup/crop authority.
                    auto& span=spans.back();const int sy=ink.sourceRows[y];
                    const auto& card=o.result.lineCapturePanels[line];
                    for(int x=left;x<right;++x){const int sx=x*step;
                        const bool bar=(f.top>0&&sy<f.top)||(f.bottom<f.source.height&&sy>=f.bottom);
                        const bool inCard=o.result.capturePanelMeasured&&card.Valid()&&sx>=card.left&&sx<card.right&&sy>=card.top&&sy<card.bottom;
                        const bool inLine=sx>=b.left&&sx<b.right&&sy>=b.top&&sy<b.bottom;
                        if(ink.Get(x,y,true) && !(bar||inCard))++maskedOwned;
                        if(!(bar||inCard) || (!ink.Get(x,y,true) && !(inLine&&ink.Black(x,y))))span.expected[size_t(x-left)]=255;
                    }
                }
        }
        // Nominal configured detector bands only. The native off-grid, panel-
        // expansion and full alternate-palette domains are NOT covered.
        const int top=(f.top+step-1)/step;
        const int bottom=f.bottom<f.source.height?(std::min)(h-1,(f.bottom+step-1)/step):h;
        const int depth=(std::max)(24,h/7)+(f.nearBar+step-1)/step;
        const int topEnd=f.top>0?(std::min)(h,top+depth):0;
        const int bottomStart=f.bottom<f.source.height?(std::max)(0,bottom-depth):h;
        const int rowEvery=dense?1:16,colEvery=dense?1:8;
        for(int y=0;y<h;++y)if(mode<2&&(y<topEnd||y>=bottomStart)&&(y%rowEvery)==0)
            if(!addSpan(ink.sourceRows[y],0,step*colEvery,(w+colEvery-1)/colEvery,false)){r.seedMs=Millis(start);return false;}
        if(mode==8){
            size_t selected=0;for(const auto& span:spans)for(const auto value:span.expected)selected+=value!=255;
            if(!selected||maskedOwned||!AllOwnedCovered(ink,spans)){spans.clear();r.seedMs=Millis(start);return false;}
        }
        Result sampled;for(auto& span:spans)if(!ReadSpan(f,span,true,sampled)){spans.clear();r.seedMs=Millis(start);return false;}
        if(mode==8){size_t bright=0,dark=0;for(const auto& span:spans)for(const auto v:span.expected)if(v!=255){bright+=(v&1)!=0;dark+=(v&2)!=0;}
            if(!bright||!dark){spans.clear();r.seedMs=Millis(start);return false;}}
        context=Context(f);seedSeq=lastSeq=f.sequence;lastFrame=f.sourceFrame;lastTimestamp=f.timestamp;seedOracle=o;ready=true;
        r.seedSamples=sampled.samples;r.seedBytes=LogicalBytes(f,sampled.samples);r.seedMs=Millis(start);return true;
    }
    void AdvanceOrReseed(const Frame& f,const Oracle& current,Result& r){
        if(std::strcmp(r.value,"hit")==0){lastSeq=f.sequence;lastFrame=f.sourceFrame;lastTimestamp=f.timestamp;return;}
        Seed(f,current,r);
    }
    void AdvanceUnchecked(const Frame& f){if(ready){lastSeq=f.sequence;lastFrame=f.sourceFrame;lastTimestamp=f.timestamp;}}
};

static void WriteRow(std::ostream& out,const std::string& cohort,const std::string& scenario,int sampleIndex,const std::string& truth,const Frame& f,const Oracle& o,double oracleMs,
    uint64_t sseed,int sshape,int sauth,const Result& s,uint64_t dseed,int dshape,int dauth,const Result& d,int expectedChanged,int knownNative,
    uint64_t hseed,int hshape,int hauth,const char* hresult,const Result& hs,const Result& hd,double hseedMs,const char* timingOrder,
    uint64_t gs,int gshape,int gauth,const Result& g,uint64_t ns,int nshape,int nauth,const Result& n,uint64_t ts,int tshape,int tauth,const Result& t,uint64_t rs,int rshape,int rauth,const Result& q,uint64_t cs,int cshape,int cauth,const Result& c,uint64_t as,int ashape,int aauth,const Result& a,
    uint64_t bs,int bshape,int bauth,const Result& backed){
    const auto& b=o.result.bounds;
    out<<cohort<<','<<scenario<<','<<sampleIndex<<','<<truth<<','<<f.sequence<<','<<f.sourceFrame<<','<<f.source.generation<<','<<int(o.result.detected)<<','<<int(o.result.held)<<','<<int(o.result.workLimit)<<','<<o.result.lineCount<<','<<b.left<<','<<b.top<<','<<b.right<<','<<b.bottom<<','<<InkHash(o.ink.get())<<','
       <<sseed<<','<<sshape<<','<<sauth<<','<<s.value<<','<<s.reason<<','<<s.samples<<','<<s.bytes<<','<<s.ms<<','<<s.seedSamples<<','<<s.seedBytes<<','<<s.seedMs<<','
       <<dseed<<','<<dshape<<','<<dauth<<','<<d.value<<','<<d.reason<<','<<d.samples<<','<<d.bytes<<','<<d.ms<<','<<d.seedSamples<<','<<d.seedBytes<<','<<d.seedMs<<','<<oracleMs<<','<<expectedChanged<<','<<knownNative<<','
       <<hseed<<','<<hshape<<','<<hauth<<','<<hresult<<','<<hs.value<<','<<hd.value<<','<<hs.samples<<','<<hd.samples<<','<<hs.ms<<','<<hd.ms<<','<<hseedMs<<','<<hs.bytes<<','<<hd.bytes<<','<<timingOrder<<','<<gs<<','<<gshape<<','<<gauth<<','<<g.value<<','<<g.reason<<','<<g.samples<<','<<g.bytes<<','<<g.ms<<','<<g.seedMs<<','<<ns<<','<<nshape<<','<<nauth<<','<<n.value<<','<<n.reason<<','<<n.samples<<','<<n.bytes<<','<<n.ms<<','<<n.seedMs<<','<<f.timestamp<<','<<ts<<','<<tshape<<','<<tauth<<','<<t.value<<','<<t.reason<<','<<t.samples<<','<<t.bytes<<','<<t.ms<<','<<t.seedMs<<','<<rs<<','<<rshape<<','<<rauth<<','<<q.value<<','<<q.reason<<','<<q.samples<<','<<q.bytes<<','<<q.ms<<','<<q.seedMs<<','<<cs<<','<<cshape<<','<<cauth<<','<<c.value<<','<<c.reason<<','<<c.samples<<','<<c.bytes<<','<<c.ms<<','<<c.seedMs<<','<<c.vetoX<<','<<c.vetoY<<','<<c.vetoLuma<<','<<c.vetoContrast<<','<<as<<','<<ashape<<','<<aauth<<','<<a.value<<','<<a.reason<<','<<a.samples<<','<<a.bytes<<','<<a.ms<<','<<a.seedMs<<','<<a.vetoX<<','<<a.vetoY<<','<<a.vetoLuma<<','<<a.vetoContrast<<','
       <<bs<<','<<bshape<<','<<bauth<<','<<backed.value<<','<<backed.reason<<','<<backed.samples<<','<<backed.bytes<<','<<backed.ms<<','<<backed.seedMs<<'\n';
}
struct Runner {
    Probe sparse{false},dense{true},hybridScout{false},hybridDense{true},glyph{false,2},novelty{false,3},strictGlyph{false,4},roiNovelty{false,5},clusterNovelty{false,6},anchorNovelty{false,7},backedGlyph{false,8};SubtitleBoxDetector detector;bool warmed=false;int index=0;
    bool backedOnly=false;
    explicit Runner(bool only=false):backedOnly(only){}
    Result Run(std::ostream& out,const std::string& cohort,const std::string& scenario,const std::string& truth,Frame& f,int changed,int nativeChange){
        f.Bind();if(!f.source.IsValid())throw std::runtime_error("invalid source");
        if(!warmed){double warm;Analyze(detector,f,warm);Analyze(detector,f,warm);warmed=true;}
        if(backedOnly){
            const auto bs=backedGlyph.SeedSequence();const bool oracleFirst=(index%2)==0;
            double oracleMs=0;Oracle oracle;if(oracleFirst)oracle=Analyze(detector,f,oracleMs);
            auto backed=backedGlyph.Check(f);
            if(!oracleFirst)oracle=Analyze(detector,f,oracleMs);
            const int bshape=bs?int(ShapeEqual(backedGlyph.SeedOracle(),oracle)):-1;
            const int bauth=bs?int(GeometryEqual(backedGlyph.SeedOracle(),oracle)):-1;
            backedGlyph.AdvanceOrReseed(f,oracle,backed);
            Result skip;skip.value="not_run";skip.reason="isolated_backed_only";
            WriteRow(out,cohort,scenario,index++,truth,f,oracle,oracleMs,
                0,-1,-1,skip,0,-1,-1,skip,changed,nativeChange,
                0,-1,-1,"not_run",skip,skip,0,oracleFirst?"oracle_first":"candidate_first",
                0,-1,-1,skip,0,-1,-1,skip,0,-1,-1,skip,0,-1,-1,skip,
                0,-1,-1,skip,0,-1,-1,skip,bs,bshape,bauth,backed);
            return backed;
        }
        const uint64_t ss=sparse.SeedSequence(),ds=dense.SeedSequence(),hseed=hybridScout.SeedSequence();
        const uint64_t gs=glyph.SeedSequence(),ns=novelty.SeedSequence(),ts=strictGlyph.SeedSequence(),rs=roiNovelty.SeedSequence(),cs=clusterNovelty.SeedSequence(),as=anchorNovelty.SeedSequence(),bs=backedGlyph.SeedSequence();
        const bool oracleFirst=(index%2)==0;double oracleMs=0;Oracle oracle;
        if(oracleFirst)oracle=Analyze(detector,f,oracleMs);
        auto s=sparse.Check(f);auto d=dense.Check(f);auto g=glyph.Check(f);auto n=novelty.Check(f);auto t=strictGlyph.Check(f);auto q=roiNovelty.Check(f);auto c=clusterNovelty.Check(f);auto a=anchorNovelty.Check(f);auto backed=backedGlyph.Check(f);
        auto hs=hybridScout.Check(f);Result hd;hd.value="not_run";hd.reason="alternate_source";
        const bool due=hseed && f.sequence>hseed && ((f.sequence-hseed)%2)==1;
        if(due)hd=hybridDense.Check(f);
        const char* hresult=std::strcmp(hs.value,"hit")!=0?hs.value:
            (due&&std::strcmp(hd.value,"hit")!=0?hd.value:"hit");
        if(!oracleFirst)oracle=Analyze(detector,f,oracleMs);
        const int sshape=ss?int(ShapeEqual(sparse.SeedOracle(),oracle)):-1;
        const int dshape=ds?int(ShapeEqual(dense.SeedOracle(),oracle)):-1;
        const int sauth=ss?int(GeometryEqual(sparse.SeedOracle(),oracle)):-1;
        const int dauth=ds?int(GeometryEqual(dense.SeedOracle(),oracle)):-1;
        const int hshape=hseed?int(ShapeEqual(hybridScout.SeedOracle(),oracle)):-1;
        const int hauth=hseed?int(GeometryEqual(hybridScout.SeedOracle(),oracle)):-1;
        const int gshape=gs?int(ShapeEqual(glyph.SeedOracle(),oracle)):-1,gauth=gs?int(GeometryEqual(glyph.SeedOracle(),oracle)):-1;
        const int nshape=ns?int(ShapeEqual(novelty.SeedOracle(),oracle)):-1,nauth=ns?int(GeometryEqual(novelty.SeedOracle(),oracle)):-1;
        const int ashape=as?int(ShapeEqual(anchorNovelty.SeedOracle(),oracle)):-1,aauth=as?int(GeometryEqual(anchorNovelty.SeedOracle(),oracle)):-1;
        const int cshape=cs?int(ShapeEqual(clusterNovelty.SeedOracle(),oracle)):-1,cauth=cs?int(GeometryEqual(clusterNovelty.SeedOracle(),oracle)):-1;
        const int rshape=rs?int(ShapeEqual(roiNovelty.SeedOracle(),oracle)):-1,rauth=rs?int(GeometryEqual(roiNovelty.SeedOracle(),oracle)):-1;
        const int tshape=ts?int(ShapeEqual(strictGlyph.SeedOracle(),oracle)):-1,tauth=ts?int(GeometryEqual(strictGlyph.SeedOracle(),oracle)):-1;
        const int bshape=bs?int(ShapeEqual(backedGlyph.SeedOracle(),oracle)):-1,bauth=bs?int(GeometryEqual(backedGlyph.SeedOracle(),oracle)):-1;
        sparse.AdvanceOrReseed(f,oracle,s);dense.AdvanceOrReseed(f,oracle,d);glyph.AdvanceOrReseed(f,oracle,g);novelty.AdvanceOrReseed(f,oracle,n);strictGlyph.AdvanceOrReseed(f,oracle,t);roiNovelty.AdvanceOrReseed(f,oracle,q);clusterNovelty.AdvanceOrReseed(f,oracle,c);anchorNovelty.AdvanceOrReseed(f,oracle,a);backedGlyph.AdvanceOrReseed(f,oracle,backed);
        double hseedMs=0;
        if(std::strcmp(hresult,"hit")==0){hybridScout.AdvanceUnchecked(f);hybridDense.AdvanceUnchecked(f);}
        else {Result a,b;hybridScout.Seed(f,oracle,a);hybridDense.Seed(f,oracle,b);hseedMs=a.seedMs+b.seedMs;}
        WriteRow(out,cohort,scenario,index++,truth,f,oracle,oracleMs,ss,sshape,sauth,s,ds,dshape,dauth,d,changed,nativeChange,hseed,hshape,hauth,hresult,hs,hd,hseedMs,oracleFirst?"oracle_first":"candidate_first",gs,gshape,gauth,g,ns,nshape,nauth,n,ts,tshape,tauth,t,rs,rshape,rauth,q,cs,cshape,cauth,c,as,ashape,aauth,a,bs,bshape,bauth,backed);
        return backed;
    }
};

static void Fill16(Frame& f,int left,int top,int right,int bottom,int value){auto* p=reinterpret_cast<uint16_t*>(f.data.data());for(int y=top;y<bottom;++y)for(int x=left;x<right;++x)p[size_t(y)*f.source.width+x]=uint16_t(value<<6);}
static void FillChroma420(Frame& f,int left,int top,int right,int bottom,int u,int v){
    auto* p=reinterpret_cast<uint16_t*>(f.data.data()+f.source.rowBytes*f.source.height);
    for(int y=top/2;y<(bottom+1)/2;++y)for(int x=left/2;x<(right+1)/2;++x){p[size_t(y)*f.source.width+size_t(x)*2]=uint16_t(u<<6);p[size_t(y)*f.source.width+size_t(x)*2+1]=uint16_t(v<<6);}
}
static void Text(Frame& f,int left,int top,int count,int white=510){for(int n=0;n<count;++n){int x=left+n*13;Fill16(f,x-1,top-1,x+9,top+15,64);Fill16(f,x,top,x+8,top+14,white);Fill16(f,x+2,top+2,x+6,top+12,64);}}
static Frame Synthetic(int scale=1){
    Frame f;const int w=640*scale,h=360*scale;f.source.width=w;f.source.height=h;f.source.rowBytes=f.source.chromaRowBytes=size_t(w)*2;
    f.source.format=AnalysisLumaFormat::P010;f.source.generation=1;f.sourceFormat=2;f.viewport=3;f.renderer=4;f.domain=5;f.policy=6;f.continuity=7;
    f.top=45*scale;f.bottom=315*scale;f.data.resize(size_t(w)*h*3);
    auto* p=reinterpret_cast<uint16_t*>(f.data.data());std::fill(p,p+f.data.size()/2,uint16_t(512<<6));
    Fill16(f,0,0,w,h,64);Fill16(f,0,f.top,w,f.bottom,200);Fill16(f,190*scale,275*scale,450*scale,f.bottom,64);
    // Upscale native glyph shapes rather than adjusting the algorithm.
    for(int n=0;n<14;++n){const int x=(220+n*13)*scale,y=320*scale;Fill16(f,x-scale,y-scale,x+9*scale,y+15*scale,64);Fill16(f,x,y,x+8*scale,y+14*scale,510);Fill16(f,x+2*scale,y+2*scale,x+6*scale,y+12*scale,64);}
    return f;
}
static void Stamp(Frame& f,uint64_t seq){f.sequence=seq;f.sourceFrame=1000+seq;f.timestamp=100000+seq*41708;f.Bind();}
// Geometric only; no crop, absence or current-pixel authority.
static bool DetachedOnRequestedSide(bool top,const SubtitleBoxRect& line,const SubtitleBoxRect& panel,int pictureTop,int pictureBottom){
    if(!line.Valid()||!panel.Valid()||pictureTop<0||pictureBottom<=pictureTop ||
        line.top<pictureTop||line.bottom>pictureBottom||panel.top<pictureTop||panel.bottom>pictureBottom)return false;
    const int middle=(pictureTop+pictureBottom)/2;
    return top ? panel.top>pictureTop && panel.bottom<=middle && line.bottom<=middle
               : panel.bottom<pictureBottom && panel.top>=middle && line.top>=middle;
}
static void CheckDetachedGeometry(){
    const SubtitleBoxRect topLine{220,56,397,70},topPanel{219,53,405,80};
    const SubtitleBoxRect bottomLine{220,285,397,299},bottomPanel{219,275,405,307};
    if(!DetachedOnRequestedSide(true,topLine,topPanel,45,315)||!DetachedOnRequestedSide(false,bottomLine,bottomPanel,45,315))
        throw std::runtime_error("valid detached geometry rejected");
    if(DetachedOnRequestedSide(false,topLine,topPanel,45,315)||DetachedOnRequestedSide(true,bottomLine,bottomPanel,45,315))
        throw std::runtime_error("wrong-side detached geometry accepted");
    auto overlap=bottomPanel;overlap.bottom=315;
    if(DetachedOnRequestedSide(false,bottomLine,overlap,45,315))throw std::runtime_error("bar-overlapping panel accepted as detached");
    overlap=topPanel;overlap.top=45;
    if(DetachedOnRequestedSide(true,topLine,overlap,45,315))throw std::runtime_error("bar-overlapping panel accepted as detached");
}
static void SyntheticCases(std::ostream& out){
    CheckDetachedGeometry();
    const std::array<std::string,23> names={"stable","moving_dark_background","moving_bright_background","glyph_replaced","new_line_between_scout_rows","alternate_color_line","overlay","context_reset","source_gap","cut","one_frame_dense_parity","one_frame_scout_parity","weak_line","opaque_bright_line","timestamp_rollback","new_bar_glyph","same_line_extra_stroke","glyph_hole_fill","picture_single_glyph","opposite_unanchored_caption","opposite_bar_anchor","chroma_only_new_marks","absent_top_side"};
    for(const auto& name:names){Runner runner;Frame base=Synthetic();for(int i=1;i<=4;++i){Frame f=base;std::string truth="A";int changed=0;
        if(i>=3){if(name=="moving_dark_background")Fill16(f,12,210,145,260,170);
            if(name=="glyph_replaced"){Fill16(f,220,320,228,334,64);truth="B";changed=1;}
            if(name=="new_line_between_scout_rows"){Text(f,220,289,14);truth="B";changed=1;}
            if(name=="alternate_color_line"){Text(f,220,289,14);FillChroma420(f,219,288,220+14*13,304,900,100);truth="B";changed=1;}
            if(name=="chroma_only_new_marks"){FillChroma420(f,220,290,280,304,900,100);truth="B";changed=1;}
            if(name=="opposite_unanchored_caption"){Fill16(f,190,45,450,80,64);Text(f,220,52,14);truth="B";changed=1;}
            if(name=="opposite_bar_anchor"){Text(f,220,20,14);truth="B";changed=1;}
            if(name=="picture_single_glyph"){Text(f,220,289,1);truth="B";changed=1;}
            if(name=="weak_line"){Text(f,220,289,14,110);truth="B";changed=1;}
            if(name=="opaque_bright_line"){Fill16(f,190,275,450,315,100);Text(f,220,289,14,500);truth="B";changed=1;}
            if(name=="same_line_extra_stroke"){Fill16(f,229,320,232,334,510);truth="B";changed=1;}
            if(name=="glyph_hole_fill"){Fill16(f,222,322,226,332,510);truth="B";changed=1;}
            if(name=="new_bar_glyph"){Text(f,410,320,1);truth="B";changed=1;}
            if(name=="moving_bright_background")Fill16(f,80,280,110,310,510);
            if(name=="overlay")Fill16(f,10,328,90,346,510);
            if(name=="context_reset")++f.policy;
            if(name=="cut" && i==3)f.discontinuity=true;
        }
        if((name=="one_frame_dense_parity" && i==2)||(name=="one_frame_scout_parity" && i==3)){Text(f,220,289,14);truth="B";changed=1;}
        if(name=="absent_top_side")f.top=0;
        uint64_t seq=uint64_t(i);if(name=="source_gap"&&i>=3)++seq;Stamp(f,seq);if(name=="timestamp_rollback"&&i==3)f.timestamp=1;runner.Run(out,"synthetic",name,truth,f,changed,0);
    }}
    // Centered caption wholly on a detached black card near a bar, or
    // crossing the bar boundary. Mirror the same current-source picture/card
    // layout for the top edge. No old movie pixels are supplied to a hit.
    for(int scale:{1,6})for(bool top:{false,true})for(bool crossing:{false,true})
    for(const std::string action:{"stable","moving_outside","moving_side_only","moving_gap_only","glyph_changed","backing_changed","context_reset"}) {
        if(scale==1 && (action=="moving_side_only"||action=="moving_gap_only"))continue;
        if(scale==6 && action!="moving_outside" && action!="moving_side_only" && action!="moving_gap_only" && action!="glyph_changed" && action!="backing_changed")continue;
        Runner runner;Frame base=Synthetic(scale);
        const int w=640*scale,h=360*scale,edge=315*scale,cardBottom=crossing?edge:edge-8;
        Fill16(base,0,45*scale,w,edge,200);Fill16(base,0,edge,w,h,64);
        Fill16(base,219*scale,275*scale,405*scale,cardBottom,64);
        // Initially dark movie immediately outside the left card edge can
        // brighten later: it is not acquired measured backing.
        Fill16(base,218*scale,275*scale,219*scale,cardBottom,64);
        const int ty=(crossing?308:285)*scale;
        for(int n=0;n<14;++n){const int x=(220+n*13)*scale;
            Fill16(base,x-scale,ty-scale,x+9*scale,ty+15*scale,64);
            Fill16(base,x,ty,x+8*scale,ty+14*scale,510);
            Fill16(base,x+2*scale,ty+2*scale,x+6*scale,ty+12*scale,64);
        }
        const auto flip=[&](Frame& f){if(top){auto* p=reinterpret_cast<uint16_t*>(f.data.data());
            for(int y=0;y<h/2;++y)for(int x=0;x<w;++x)std::swap(p[size_t(y)*w+x],p[size_t(h-1-y)*w+x]);}};
        flip(base);
        const std::string name=std::string(top?"top_":"bottom_")+(crossing?"crossing_":"detached_")+action+(scale==6?"_uhd":"");
        for(int i=1;i<=4;++i){Frame f=base;bool changed=i>=3&&(action=="glyph_changed"||action=="backing_changed");
            if(i>=3){
                if(action=="moving_outside" || action=="moving_side_only" || action=="moving_gap_only"){
                    const int y0=crossing?270*scale:cardBottom,y1=crossing?275*scale:edge;
                    if(action!="moving_side_only")Fill16(f,100*scale,top?h-y1:y0,540*scale,top?h-y0:y1,420);
                    if(action!="moving_gap_only")Fill16(f,180*scale,top?h-cardBottom:275*scale,219*scale,top?h-275*scale:cardBottom,390);
                }
                if(action=="glyph_changed")Fill16(f,220*scale,top?h-(ty+14*scale):ty,228*scale,top?h-ty:ty+14*scale,64);
                if(action=="backing_changed")Fill16(f,230*scale,top?h-(ty+7*scale):ty+4*scale,232*scale,top?h-(ty+4*scale):ty+7*scale,400);
                if(action=="context_reset")++f.policy;
            }
            Stamp(f,uint64_t(i));
            if(i==1){SubtitleBoxDetector verifier;double elapsed=0;const auto ref=Analyze(verifier,f,elapsed);
                if(!ref.qualified || !ref.result.nearBarEligibilityMeasured || !ref.result.nearBarEligible)
                    throw std::runtime_error("fixture failed near-bar detector acquisition: "+name);
                bool geometry=false;for(int line=0;line<ref.result.lineCount;++line){const auto& b=ref.result.lineBounds[line];
                    if(top)geometry|=crossing?(b.top<f.top&&b.bottom>f.top):
                        DetachedOnRequestedSide(true,b,ref.result.lineCapturePanels[line],f.top,f.bottom);
                    else geometry|=crossing?(b.top<f.bottom&&b.bottom>f.bottom):
                        DetachedOnRequestedSide(false,b,ref.result.lineCapturePanels[line],f.top,f.bottom);
                }
                if(!geometry)throw std::runtime_error("fixture source cue geometry incorrect: "+name);
                // Inspect every native source pixel in the actual 8-pixel-wide
                // picture strip across the full width of the drawn card.
                if(!crossing){const int begin=top?f.top:f.bottom-8,end=top?f.top+8:f.bottom;
                    for(int y=begin;y<end;++y)for(int x=219*scale;x<405*scale;++x){AnalysisLumaSample p;
                        if(!f.source.Sample(x,y,p)||p.luma!=200)
                            throw std::runtime_error("fixture detached picture strip missing: "+name);
                    }
                }
            }
            const auto result=runner.Run(out,"synthetic",name,changed?"B":"A",f,int(changed),0);
            const char* expected=i==1?"unknown":i==3&&action=="context_reset"?"unknown":
                i==3&&changed?"miss":"hit";
            if(std::strcmp(result.value,expected)!=0)
                throw std::runtime_error("fixture decision incorrect: "+name+" source "+std::to_string(i)+" got "+result.value+" expected "+expected+" at "+std::to_string(result.vetoX)+","+std::to_string(result.vetoY));
        }
    }
    {Runner runner;Frame base=Synthetic();for(int i=1;i<=52;++i){Frame f=base;Stamp(f,i);runner.Run(out,"synthetic","stable_age_expiry","A",f,0,0);}}
    // Added native-resolution ink deliberately lies between all 4x lattice
    // points. Known source change is ground truth even if oracle also aliases.
    {Runner runner;Frame base=Synthetic(6);const int step=SubtitleBoxDetector::SamplingStep(base.source.width,base.source.height);
        for(int i=1;i<=4;++i){Frame f=base;int changed=i>=3;Stamp(f,i);
            if(changed){const int x=((420*6)/step+1)*step+1,y=((320*6)/step)*step+1;
                Fill16(f,x,y,x+step-1,y+step-1,510);}
            runner.Run(out,"synthetic","off_lattice_ink",changed?"B":"A",f,changed,changed);
        }}
    // Incrementally add tiny native off-grid marks while holding a fixed seed;
    // tracks accumulated unobserved changes and the 48-frame seed expiry.
    {Runner runner;Frame base=Synthetic(6);const int step=SubtitleBoxDetector::SamplingStep(base.source.width,base.source.height);
        for(int i=1;i<=52;++i){Frame f=base;Stamp(f,i);if(i>=3){const int x=((405*6)/step+1)*step+1,y=((320*6)/step)*step+1;
                for(int k=0;k<(std::min)(i-2,14);++k)Fill16(f,x+k*step,y,x+k*step+step-1,y+step-1,510);}
            runner.Run(out,"synthetic","slow_off_lattice_drift",i<3?"A":"drift"+std::to_string(i),f,i>=3,i>=3);
        }}
}

static bool LoadNative(const std::filesystem::path& directory,int number,Frame& f){
    char name[40];std::snprintf(name,sizeof(name),"frame-%06d",number);auto path=directory/name;
    std::ifstream meta(path.string()+".txt");std::string header,identity;std::getline(meta,header);std::getline(meta,identity);
    int format=0,encoding=0,color=0,range=0;std::istringstream h(header);
    h>>f.source.width>>f.source.height>>f.source.rowBytes>>f.source.chromaRowBytes>>format>>encoding>>color>>f.top>>f.bottom>>f.script>>range;
    if(!h)return false;f.source.format=static_cast<AnalysisLumaFormat>(format);f.source.encoding=static_cast<VideoFrameEncoding>(encoding);f.source.colorspace=static_cast<ColorSpace>(color);f.source.range=static_cast<AnalysisLumaRange>(range);
    std::string version;uint64_t duration=0;int disc=0,repeat=0,alignment=0;
    std::istringstream ids(identity);ids>>version>>f.source.generation>>f.sequence>>f.sourceFrame>>f.timestamp>>f.sourceFormat>>f.viewport>>f.renderer>>f.domain>>f.policy>>f.continuity>>f.nearBar>>f.optimization>>duration>>disc>>repeat>>alignment;
    if(!ids||version!="identity_v1"||repeat)return false;f.discontinuity=disc!=0;f.source.rgbBitAlignment=uint8_t(alignment);
    std::ifstream bin(path.string()+".bin",std::ios::binary|std::ios::ate);auto n=bin.tellg();if(n<=0||n>128ll*1024*1024)return false;
    f.data.resize(size_t(n));bin.seekg(0);bin.read(reinterpret_cast<char*>(f.data.data()),n);f.Bind();return bool(bin)&&f.source.IsValid();
}
int main(int argc,char** argv){
    if((argc!=4&&argc!=5)||(argc==5&&std::string(argv[4])!="--backed-only")){
        std::cerr<<"usage: GlyphProbe.exe <capture-dir|-> <native-count> <output.csv> [--backed-only]\n";return 2;}
    const bool backedOnly=argc==5;
    try{
        std::ofstream out(argv[3],std::ios::binary);if(!out)return 3;
        out<<"cohort,scenario,sample_index,truth_cue,sequence,source_frame,source_generation,oracle_detected,oracle_held,oracle_worklimit,oracle_lines,oracle_left,oracle_top,oracle_right,oracle_bottom,oracle_owner_hash,sparse_seed_sequence,sparse_oracle_shape_equal,sparse_oracle_authority_equal,sparse_result,sparse_reason,sparse_samples,sparse_bytes,sparse_ms,sparse_seed_samples,sparse_seed_bytes,sparse_seed_ms,dense_seed_sequence,dense_oracle_shape_equal,dense_oracle_authority_equal,dense_result,dense_reason,dense_samples,dense_bytes,dense_ms,dense_seed_samples,dense_seed_bytes,dense_seed_ms,oracle_ms,expected_changed,known_native_change,hybrid_seed_sequence,hybrid_oracle_shape_equal,hybrid_oracle_authority_equal,hybrid_result,hybrid_scout_result,hybrid_dense_result,hybrid_scout_samples,hybrid_dense_samples,hybrid_scout_ms,hybrid_dense_ms,hybrid_seed_ms,hybrid_scout_bytes,hybrid_dense_bytes,timing_order,glyph_seed_sequence,glyph_oracle_shape_equal,glyph_oracle_authority_equal,glyph_result,glyph_reason,glyph_samples,glyph_bytes,glyph_ms,glyph_seed_ms,novelty_seed_sequence,novelty_oracle_shape_equal,novelty_oracle_authority_equal,novelty_result,novelty_reason,novelty_samples,novelty_bytes,novelty_ms,novelty_seed_ms,source_timestamp,strict_glyph_seed_sequence,strict_glyph_oracle_shape_equal,strict_glyph_oracle_authority_equal,strict_glyph_result,strict_glyph_reason,strict_glyph_samples,strict_glyph_bytes,strict_glyph_ms,strict_glyph_seed_ms,roi_novelty_seed_sequence,roi_novelty_oracle_shape_equal,roi_novelty_oracle_authority_equal,roi_novelty_result,roi_novelty_reason,roi_novelty_samples,roi_novelty_bytes,roi_novelty_ms,roi_novelty_seed_ms,cluster_novelty_seed_sequence,cluster_novelty_oracle_shape_equal,cluster_novelty_oracle_authority_equal,cluster_novelty_result,cluster_novelty_reason,cluster_novelty_samples,cluster_novelty_bytes,cluster_novelty_ms,cluster_novelty_seed_ms,cluster_veto_x,cluster_veto_y,cluster_veto_luma,cluster_veto_contrast,anchor_novelty_seed_sequence,anchor_novelty_oracle_shape_equal,anchor_novelty_oracle_authority_equal,anchor_novelty_result,anchor_novelty_reason,anchor_novelty_samples,anchor_novelty_bytes,anchor_novelty_ms,anchor_novelty_seed_ms,anchor_veto_x,anchor_veto_y,anchor_veto_luma,anchor_veto_contrast,backed_glyph_seed_sequence,backed_glyph_oracle_shape_equal,backed_glyph_oracle_authority_equal,backed_glyph_result,backed_glyph_reason,backed_glyph_samples,backed_glyph_bytes,backed_glyph_ms,backed_glyph_seed_ms\n";
        CheckRegressionHelpers();CheckBackedCoverage();SyntheticCases(out);
        if(std::string(argv[1])!="-"){Runner runner(backedOnly);const int count=std::atoi(argv[2]);for(int i=1;i<=count;++i){Frame f;if(!LoadNative(argv[1],i,f)){std::cerr<<"cannot load native frame "<<i<<'\n';return 4;}runner.Run(out,"native","capture","unknown",f,0,0);}}
        std::cerr<<"Completed. Probe hit means candidate only; never pixel, absence, crop, cleanup, or presentation authority. Scope excludes native off-grid and expanded/alternate domains. IO, input copying, warmup excluded; seed construction and detector time separately reported.\n";
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 5;}return 0;
}
