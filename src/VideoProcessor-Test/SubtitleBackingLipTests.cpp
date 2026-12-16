#include "pch.h"
#include "CppUnitTest.h"
#include <SubtitleBackingLip.h>
#include <SubtitleBackingPresentation.h>
#include <SubtitleBoxLookahead.h>
#include <SubtitleCutPaste.h>
#include <SubtitleMeasurementWorker.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <sstream>
#include <string>
#include <vector>
using namespace Microsoft::VisualStudio::CppUnitTestFramework;

namespace Tests {
TEST_CLASS(SubtitleBackingLipTests) {
    enum class Format { P010, P210, DecodedDv, Rgb };
    static ActivePictureFrameIdentity Identity(uint64_t sequence) {
        auto id=ActivePictureFrameIdentity{2,sequence,sequence,sequence*41708,2,3,4};
        id.analysisDomainKey=9;return id;
    }
    static bool Same(const SubtitleBoxRect& a,const SubtitleBoxRect& b) {
        return a.left==b.left && a.top==b.top && a.right==b.right && a.bottom==b.bottom;
    }
    static bool Contains(const SubtitleBoxRect& outer,const SubtitleBoxRect& inner) {
        return outer.Valid() && inner.Valid() && outer.left<=inner.left && outer.top<=inner.top &&
            outer.right>=inner.right && outer.bottom>=inner.bottom;
    }
    static bool InCleanupRows(const CurrentSubtitleBackingLipProof& proof,int x,int y) {
        for(unsigned i=0;i<proof.cleanupRowCount;++i) {
            const auto& row=proof.cleanupRows[i];
            if(y==row.top && x>=row.left && x<row.right)return true;
        }
        return false;
    }
    static size_t CleanupArea(const CurrentSubtitleBackingLipProof& proof) {
        size_t area=0;
        for(unsigned i=0;i<proof.cleanupRowCount;++i)
            area+=size_t(proof.cleanupRows[i].right-proof.cleanupRows[i].left);
        return area;
    }
    struct Frame {
        int scale,width,height,pictureTop,pictureBottom,floor;
        Format format;bool top;
        std::vector<uint16_t> planes;
        std::vector<uint8_t> rgba;
        Frame(int s=1,Format f=Format::P010,bool upper=false,int black=64)
            :scale(s),width(640*s),height(360*s),pictureTop(64*s),pictureBottom(296*s),
             floor(black),format(f),top(upper) {
            if(f==Format::Rgb)rgba.resize(size_t(width)*height*4);
            else planes.assign(size_t(width)*height*(f==Format::P010?3:4)/2,uint16_t(512<<6));
            Fill({0,0,width,height},floor);
            Fill({0,pictureTop,width,pictureBottom},300);
            for(int row=0;row<2;++row)for(int n=0;n<12;++n) {
                const int x=(240+13*n)*scale,y=pictureBottom+2+row*28*scale;
                // Hollow native glyphs, not a solid bright text rectangle.
                Fill({x,y,x+8*scale,y+14*scale},700);
                Fill({x+2*scale,y+2*scale,x+6*scale,y+12*scale},floor);
            }
        }
        int Y(int lowerY) const {return top?height-1-lowerY:lowerY;}
        SubtitleBoxRect Rect(SubtitleBoxRect lower) const {
            return top?SubtitleBoxRect{lower.left,height-lower.bottom,lower.right,height-lower.top}:lower;
        }
        void Pixel(int x,int lowerY,int code) {
            if(x<0 || x>=width || lowerY<0 || lowerY>=height)return;
            const auto index=size_t(Y(lowerY))*width+x;
            if(format==Format::Rgb) {
                const auto value=uint8_t((code*255+511)/1023);
                rgba[index*4]=rgba[index*4+1]=rgba[index*4+2]=value;rgba[index*4+3]=255;
            } else {
                // DV keeps low 12-bit residuals that Sample intentionally discards.
                planes[index]=uint16_t((code<<6)|(format==Format::DecodedDv?0x30:0));
            }
        }
        void Fill(SubtitleBoxRect lower,int code) {
            for(int y=lower.top;y<lower.bottom;++y)for(int x=lower.left;x<lower.right;++x)Pixel(x,y,code);
        }
        SubtitleBoxRect Lip(int depth,bool rounded=false) {
            const SubtitleBoxRect lower{224*scale,pictureBottom-depth,416*scale,pictureBottom};
            for(int y=lower.top;y<lower.bottom;++y) {
                // Independently finite, monotonic rounded corner; no hidden holes.
                const int inset=rounded?(std::max)(0,2*scale-(y-lower.top)):0;
                Fill({lower.left+inset,y,lower.right-inset,y+1},floor);
            }
            return Rect(lower);
        }
        void SingleLineAtGap(int gap) {
            Assert::IsTrue(gap>=0);
            Fill({0,0,width,height},floor);
            Fill({0,pictureTop,width,pictureBottom},300);
            const int y=pictureBottom+gap;
            for(int n=0;n<12;++n) {
                const int x=(240+13*n)*scale;
                Fill({x,y,x+8*scale,y+14*scale},700);
                Fill({x+2*scale,y+2*scale,x+6*scale,y+12*scale},floor);
            }
        }
        void Chroma(SubtitleBoxRect lower,int u,int v) {
            Assert::IsTrue(format!=Format::Rgb);
            const int vertical=format==Format::P010?2:1;
            const auto r=Rect(lower);
            for(int y=r.top/vertical;y<(r.bottom+vertical-1)/vertical;++y)
                for(int x=(r.left/2)*2;x<r.right;x+=2) {
                    const size_t index=size_t(width)*height+size_t(y)*width+x;
                    planes[index]=uint16_t(u<<6);planes[index+1]=uint16_t(v<<6);
                }
        }
        AnalysisLumaSource Source() const {
            AnalysisLumaSource source;source.width=width;source.height=height;source.generation=2;
            if(format==Format::Rgb) {
                source.data=rgba.data();source.dataBytes=rgba.size();source.rowBytes=width*4;
                source.format=AnalysisLumaFormat::NativeRgb;source.encoding=VideoFrameEncoding::BGRA_8BIT;
                source.colorspace=ColorSpace::REC_709;
            } else {
                source.data=reinterpret_cast<const uint8_t*>(planes.data());source.dataBytes=planes.size()*2;
                source.rowBytes=source.chromaRowBytes=width*2;
                source.format=format==Format::P010?AnalysisLumaFormat::P010:
                    format==Format::P210?AnalysisLumaFormat::P210:AnalysisLumaFormat::DecodedDolbyVision422;
            }
            return source;
        }
        SubtitleBoxObservation Measure(uint64_t sequence,int nearBarDistance=0) const {
            const auto source=Source();SubtitleBoxDetector scanner;scanner.SetNearBarDistance(nearBarDistance);
            return SubtitleBoxLookahead::Measure(scanner,source,ExtractActivePictureEvidence(source),
                Identity(sequence),false,{},7,8);
        }
        SubtitleBoxObservation MeasureWithAuthority(uint64_t sequence,
            const SubtitlePictureAuthority& authority,int nearBarDistance=0) const {
            const auto source=Source();SubtitleBoxDetector scanner;scanner.SetNearBarDistance(nearBarDistance);
            return SubtitleBoxLookahead::Measure(scanner,source,ExtractActivePictureEvidence(source),
                Identity(sequence),false,{},7,8,authority);
        }
    };
    static void AssertCurrentCleanupRows(const CurrentSubtitleBackingLipProof& proof,const Frame& frame) {
        Assert::IsTrue(proof.valid);
        Assert::AreEqual(proof.bodyRowCount,proof.cleanupRowCount);
        Assert::AreEqual(unsigned(proof.measured.bottom-proof.measured.top),proof.cleanupRowCount);
        for(unsigned i=0;i<proof.cleanupRowCount;++i) {
            const auto& row=proof.cleanupRows[i];const auto& body=proof.bodyRows[i];
            Assert::IsTrue(Contains(body,row));
            Assert::AreEqual(proof.fromTopBar?proof.measured.top+int(i):proof.measured.bottom-1-int(i),row.top);
            Assert::AreEqual(row.top+1,row.bottom);
            Assert::IsTrue(row.left<=proof.blackInterior.left && row.right>=proof.blackInterior.right);
            for(int x=body.left;x<body.right;++x) {
                AnalysisLumaSample value;Assert::IsTrue(frame.Source().Sample(x,row.top,value));
                const bool safe=value.luma<=frame.floor+4 &&
                    std::abs(int(value.chromaU)-512)<=32 && std::abs(int(value.chromaV)-512)<=32;
                Assert::IsTrue(safe==InCleanupRows(proof,x,row.top),
                    L"Every currently dark, neutral body pixel is covered; no unsafe collar pixel is erased.");
            }
        }
    }
    static SubtitleBoxPreview Resolve(std::initializer_list<SubtitleBoxObservation> list) {
        return SubtitleBoxLookahead::Resolve(list.begin(),list.size(),7,8);
    }
    static std::unique_ptr<SubtitleBoxPreview> ResolveOnHeap(const SubtitleBoxObservation* observations,size_t count) {
        auto preview=std::make_unique<SubtitleBoxPreview>();
        *preview=SubtitleBoxLookahead::Resolve(observations,count,7,8);
        return preview;
    }
    struct Acquired {
        SubtitleBoxPreview preview;
        SubtitleBoxResult accepted;
        SubtitleBoxPresentation tracker;
    };
    static std::unique_ptr<Acquired> AcquireOnHeap(const Frame& frame,int nearBarDistance=0) {
        auto observations=std::make_unique<std::array<SubtitleBoxObservation,2>>();
        (*observations)[0]=frame.Measure(1,nearBarDistance);
        (*observations)[1]=frame.Measure(2,nearBarDistance);
        const auto& first=(*observations)[0];const auto& second=(*observations)[1];
        std::ostringstream diagnostic;diagnostic<<"scale="<<frame.scale<<" format="<<int(frame.format)
            <<" top="<<frame.top<<" first="<<first.text.diagnosticReason<<" current="<<second.text.diagnosticReason
            <<" physical="<<second.pictureTop<<":"<<second.pictureBottom<<" lines="<<second.text.lineCount;
        Logger::WriteMessage(diagnostic.str().c_str());
        Assert::IsTrue(second.text.detected && first.text.detected);
        Assert::IsTrue(second.independentBarAnalysis && second.barAuthority && second.barEvidence.available);
        Assert::AreEqual(frame.pictureTop,second.pictureTop);Assert::AreEqual(frame.pictureBottom,second.pictureBottom);
        Assert::IsTrue(second.ink && second.ink->rawEvidenceComplete);
        for(int i=0;i<second.text.lineCount;++i) {
            const auto& line=second.text.lineBounds[i];
            Assert::IsTrue(frame.top?line.bottom<=frame.pictureTop:line.top>=frame.pictureBottom,
                L"Real measured glyphs are wholly in the physical bar; detector display fringe is not ownership.");
        }
        Assert::IsFalse(second.text.sourcePanel.Valid() || second.text.provenSourcePanel.Valid());
        Assert::IsTrue(second.text.capturePanelMeasured && !second.text.capturePanel.Valid());
        auto result=std::make_unique<Acquired>();
        auto combined=ResolveOnHeap(observations->data(),observations->size());
        Assert::IsTrue(result->tracker.Consume(*combined).detected);
        result->preview=*ResolveOnHeap(&second,1);
        result->accepted=result->tracker.Consume(result->preview);
        Assert::IsTrue(result->accepted.detected && !result->accepted.held && result->accepted.observations>=2);
        return result;
    }    static Acquired Acquire(const Frame& frame,int nearBarDistance=0) {
        const auto first=frame.Measure(1,nearBarDistance),second=frame.Measure(2,nearBarDistance);
        std::ostringstream diagnostic;diagnostic<<"scale="<<frame.scale<<" format="<<int(frame.format)
            <<" top="<<frame.top<<" first="<<first.text.diagnosticReason<<" current="<<second.text.diagnosticReason
            <<" physical="<<second.pictureTop<<":"<<second.pictureBottom<<" lines="<<second.text.lineCount;
        Logger::WriteMessage(diagnostic.str().c_str());
        Assert::IsTrue(second.text.detected && first.text.detected);
        Assert::IsTrue(second.independentBarAnalysis && second.barAuthority && second.barEvidence.available);
        Assert::AreEqual(frame.pictureTop,second.pictureTop);Assert::AreEqual(frame.pictureBottom,second.pictureBottom);
        Assert::IsTrue(second.ink && second.ink->rawEvidenceComplete);
        for(int i=0;i<second.text.lineCount;++i) {
            const auto& line=second.text.lineBounds[i];
            Assert::IsTrue(frame.top?line.bottom<=frame.pictureTop:line.top>=frame.pictureBottom,
                L"Real measured glyphs are wholly in the physical bar; detector display fringe is not ownership.");
        }
        Assert::IsFalse(second.text.sourcePanel.Valid() || second.text.provenSourcePanel.Valid());
        Assert::IsTrue(second.text.capturePanelMeasured && !second.text.capturePanel.Valid());
        SubtitleBoxPresentation tracker;
        Assert::IsTrue(tracker.Consume(Resolve({first,second})).detected);
        Acquired result;result.preview=Resolve({second});result.accepted=tracker.Consume(result.preview);
        Assert::IsTrue(result.accepted.detected && !result.accepted.held && result.accepted.observations>=2);
        result.tracker=tracker;return result;
    }
    static void LogProof(const CurrentSubtitleBackingLipProof& proof,const Frame& frame,const char* group) {
        std::ostringstream out;out<<group<<" scale="<<frame.scale<<" format="<<int(frame.format)<<" top="<<frame.top
            <<" valid="<<proof.valid<<" reason="<<proof.reason<<" samples="<<proof.samples
            <<" measured="<<proof.measured.left<<","<<proof.measured.top<<"-"<<proof.measured.right<<","<<proof.measured.bottom
            <<" context_mask="<<proof.contextMismatchMask<<" edge_mask="<<proof.edgeEvidenceMask
            <<" pixel_inspected="<<proof.pixelInspectionPerformed<<" candidate_retained="<<proof.candidateRetained
            <<" candidate_present="<<proof.candidatePresent<<" candidate_matched="<<proof.candidateMatched
            <<" candidate_mismatch_mask="<<proof.candidateMismatchMask
            <<" candidate_age="<<proof.candidateAgeFrames<<" cleanup_rows="<<proof.cleanupRowCount
            <<" mismatch="<<proof.mismatchPhase<<"@"<<proof.mismatchX<<","<<proof.mismatchY
            <<" YUV="<<proof.mismatchLuma<<","<<proof.mismatchU<<","<<proof.mismatchV;
        Logger::WriteMessage(out.str().c_str());
    }
    static SubtitleCutPasteGeometry Geometry(const Acquired& cue,SubtitleBoxPadding padding={12,8,6}) {
        SubtitleCutPastePresentation presentation;
        auto g=presentation.Consume(cue.accepted,cue.preview,padding,4);
        Assert::IsTrue(g.valid && !g.generatedCleanup.Valid());return g;
    }
    static void AssertGeometryExceptCleanup(const SubtitleCutPasteGeometry& a,const SubtitleCutPasteGeometry& b) {
        Assert::IsTrue(Same(a.source,b.source) && Same(a.destination,b.destination) && Same(a.content,b.content));
        Assert::IsTrue(Same(a.pictureCapture,b.pictureCapture) && Same(a.cleanupLimit,b.cleanupLimit));
        Assert::IsTrue(Same(a.placementLimits,b.placementLimits) && Same(a.layoutContent,b.layoutContent) && Same(a.layoutCoverage,b.layoutCoverage));
        for(size_t i=0;i<a.glyphLines.size();++i)Assert::IsTrue(Same(a.glyphLines[i],b.glyphLines[i]));
        Assert::AreEqual(a.glyphScale,b.glyphScale);Assert::AreEqual(a.glyphTranslateX,b.glyphTranslateX);Assert::AreEqual(a.glyphTranslateY,b.glyphTranslateY);
        Assert::IsTrue(a.centeredGlyphMapping==b.centeredGlyphMapping && a.roundedCorners==b.roundedCorners &&
            a.extendToBar==b.extendToBar && a.pictureIntrusion==b.pictureIntrusion && a.valid==b.valid && a.fromTopBar==b.fromTopBar);
        Assert::AreEqual(a.pictureTop,b.pictureTop);Assert::AreEqual(a.pictureBottom,b.pictureBottom);
        Assert::AreEqual(a.displayPictureLeft,b.displayPictureLeft);Assert::AreEqual(a.displayPictureTop,b.displayPictureTop);
        Assert::AreEqual(a.displayPictureRight,b.displayPictureRight);Assert::AreEqual(a.displayPictureBottom,b.displayPictureBottom);
    }
    static void AssertOnlyHorizontalDestination(const SubtitleCutPasteGeometry& before,const SubtitleCutPasteGeometry& after) {
        auto normalized=after;normalized.destination.left=before.destination.left;normalized.destination.right=before.destination.right;
        AssertGeometryExceptCleanup(before,normalized);Assert::IsTrue(Same(before.generatedCleanup,normalized.generatedCleanup));
    }
    static SubtitleBoxPreview LayoutPreview(bool top,uint64_t sequence=1) {
        SubtitleBoxPreview p;p.available=true;p.policyGeneration=7;p.continuityGeneration=8;
        p.current.identity=Identity(sequence);p.current.analyzed=p.current.barAuthority=true;
        p.current.width=3840;p.current.height=2160;p.current.pictureTop=384;p.current.pictureBottom=1776;
        p.current.text.detected=true;p.current.text.cue=15;p.current.text.observations=20;p.current.text.lineCount=2;
        p.current.text.lineBounds[0]={1362,1778,2474,1874};p.current.text.lineBounds[1]={1540,1926,2300,2022};
        p.current.text.bounds={1362,1778,2474,2022};p.current.text.anchor=p.current.text.lineBounds[0];
        if(top) {
            auto mirror=[](SubtitleBoxRect r){return SubtitleBoxRect{r.left,2160-r.bottom,r.right,2160-r.top};};
            p.current.text.bounds=mirror(p.current.text.bounds);p.current.text.anchor=mirror(p.current.text.anchor);
            for(auto& line:p.current.text.lineBounds)if(line.Valid())line=mirror(line);
        }
        p.current.text.capturePanelMeasured=true;p.current.text.signature.fill(0x55);p.current.text.anchorSignature.fill(0x55);
        for(auto& signature:p.current.text.lineSignatures)signature.fill(0x55);
        p.text=p.current.text;return p;
    }
    static SubtitleCutPasteGeometry Layout(const SubtitleBoxPreview& p,int reduction,SubtitleBoxPadding padding,bool floating) {
        SubtitleCutPastePresentation presentation;
        auto g=presentation.Consume(p.text,p,padding,15);
        g=FitSubtitleToVisiblePicture(g,{0,384,3840,1776},15);
        return ApplySubtitleTextReduction(g,reduction,padding,true,floating);
    }
public:
    TEST_METHOD(WorkerBackingRequiresExactSourceAndAcceptedGlyphsBeforeCleanup) {
        for(auto format:{Format::P010,Format::P210,Format::DecodedDv,Format::Rgb})
            for(bool top:{false,true}) {
                Frame frame(6,format,top);frame.Lip(30,true);
                auto cue=AcquireOnHeap(frame);
                auto worker=std::make_unique<SubtitleWorkerPresentation>();
                auto& preview=cue->preview;
                auto& c=preview.current;
                c.sharedPicture.required=true;c.sharedPicture.identity=c.identity;
                c.sharedPicture.bounds={0,c.pictureTop,c.width,c.pictureBottom,c.width,c.height};
                const auto move=Geometry(*cue);
                worker->After(frame.Source(),c,40);
                const auto& proof=WorkerSubtitleBacking::Select(preview,cue->accepted,c.identity,7,8,nullptr);
                Assert::IsTrue(proof.valid);
                AssertCurrentCleanupRows(proof,frame);
                const auto result=ApplyCurrentSubtitleBackingLip(move,proof,c.identity,7,8);
                AssertGeometryExceptCleanup(move,result);
                Assert::IsTrue(result.generatedCleanup.Valid());
                auto altered=cue->accepted;altered.signature[0]^=1;
                Assert::IsFalse(WorkerSubtitleBacking::Select(preview,altered,c.identity,7,8,nullptr).valid);
                Assert::IsFalse(WorkerSubtitleBacking::Select(preview,cue->accepted,Identity(3),7,8,nullptr).valid);
                Assert::IsFalse(WorkerSubtitleBacking::Select(preview,cue->accepted,c.identity,7,9,nullptr).valid);
            }
    }
    TEST_METHOD(KnownBackingSurvivesCaptionPlaneJitterWithoutBorrowingCropAuthority) {
        for(auto format:{Format::P010,Format::P210,Format::DecodedDv,Format::Rgb})
            for(bool top:{false,true})for(int delta:{1,2}) {
                Frame frame(6,format,top);const auto lip=frame.Lip(30,true);auto cue=Acquire(frame);
                auto geometry=Geometry(cue);geometry.pictureTop-=2;geometry.pictureBottom+=2;
                SubtitleBackingLipContinuity state;
                const auto first=state.Consume(frame.Source(),cue.preview,cue.accepted,Identity(2),7,8,65536,&geometry);
                Assert::IsTrue(first.valid);
                auto observation=frame.Measure(3);auto current=Resolve({observation});
                const auto text=cue.tracker.Consume(current);Assert::IsTrue(text.detected && !text.held);
                current.current.independentBarAnalysis=false;
                if(top) {
                    current.current.pictureTop-=delta;
                    current.current.barEvidence.top=current.current.pictureTop;
                    current.current.barEvidence.captionBackedTop=true;
                } else {
                    current.current.pictureBottom+=delta;
                    current.current.barEvidence.bottom=current.current.pictureBottom;
                    current.current.barEvidence.captionBackedBottom=true;
                }
                const auto ink=current.current.ink;
                const auto noCandidate=ProveCurrentSubtitleBackingLip(frame.Source(),current,text,Identity(3),7,8,65536,nullptr,&geometry);
                Assert::IsFalse(noCandidate.valid,L"A caption-backed edge cannot acquire new cleanup");
                const auto proof=state.Consume(frame.Source(),current,text,Identity(3),7,8,65536,&geometry);
                LogProof(proof,frame,"caption-plane-jitter");
                Assert::IsTrue(proof.valid && proof.revalidatedOutline && proof.outlineBaseAnchored);
                Assert::IsTrue(Same(first.cleanup,proof.cleanup) && Contains(lip,proof.cleanup) && Same(proof.cleanup,proof.blackInterior));
                Assert::IsTrue(proof.samples<=65536 && current.current.ink==ink);
                Assert::IsFalse(current.current.independentBarAnalysis,L"Cleanup cannot promote raw evidence to native crop authority");
                const auto applied=ApplyCurrentSubtitleBackingLip(geometry,proof,Identity(3),7,8);
                AssertGeometryExceptCleanup(geometry,applied);Assert::IsTrue(Same(applied.generatedCleanup,proof.cleanup) && Contains(lip,applied.generatedCleanup));
                // A changed current body pixel revokes the same remembered mask.
                frame.Pixel(300*6,frame.pictureBottom-10,300);
                auto next=current;next.current.identity=Identity(4);
                const auto changed=state.Consume(frame.Source(),next,text,Identity(4),7,8,65536,&geometry);
                Assert::IsFalse(changed.valid);
            }
    }
    TEST_METHOD(RememberedBackingClosureToleratesSmallCurrentShadowWithoutGrowingCleanup) {
        for(bool top:{false,true}) {
            Frame frame(6,Format::DecodedDv,top);const auto lip=frame.Lip(30,true);auto cue=Acquire(frame);
            SubtitleBackingLipContinuity state;
            const auto first=state.Consume(frame.Source(),cue.preview,cue.accepted,Identity(2),7,8);
            Assert::IsTrue(first.valid);
            // A 51-pixel moving shadow at every collar row matches the live
            // rejection. Its pixels stay outside the remembered finite card.
            frame.Fill({1500,frame.pictureBottom-63,1551,frame.pictureBottom-30},frame.floor);
            auto current=Resolve({frame.Measure(3)});auto text=cue.tracker.Consume(current);
            const auto fresh=ProveCurrentSubtitleBackingLip(frame.Source(),current,text,Identity(3),7,8);
            Assert::IsFalse(fresh.valid,L"First acquisition retains the strict closure requirement");
            const auto retained=state.Consume(frame.Source(),current,text,Identity(3),7,8);
            LogProof(retained,frame,"small-moving-closure-shadow");
            Assert::IsTrue(retained.valid && retained.revalidatedOutline && Contains(lip,retained.cleanup) && Same(retained.cleanup,retained.blackInterior));
            Assert::IsTrue(retained.samples<=65536 && retained.closureDark*10<=retained.closureSamples);
            // A broad ambiguous shadow still cannot support the current outline.
            frame.Fill({1500,frame.pictureBottom-63,1740,frame.pictureBottom-30},frame.floor);
            auto broad=Resolve({frame.Measure(4)});text=cue.tracker.Consume(broad);
            const auto rejected=state.Consume(frame.Source(),broad,text,Identity(4),7,8);
            Assert::IsFalse(rejected.valid);
        }
    }
    TEST_METHOD(CurrentOutlineSurvivesSceneFlankAndClosureNoiseWithoutMoving) {
        for(bool top:{false,true})for(auto format:{Format::P010,Format::P210,Format::DecodedDv,Format::Rgb}) {
            Frame frame(1,format,top);frame.Lip(8,true);auto cue=Acquire(frame);
            SubtitleBackingLipContinuity continuity;
            auto first=continuity.Consume(frame.Source(),cue.preview,cue.accepted,Identity(2),7,8);
            LogProof(first,frame,"outline-acquire");Assert::IsTrue(first.valid && !first.revalidatedOutline);
            // One dark exterior point defeated strict closure; a small dark
            // object touching a side defeated monotone/flank acquisition.
            frame.Pixel(232,frame.pictureBottom-9,frame.floor);
            frame.Fill({416,frame.pictureBottom-5,421,frame.pictureBottom-3},frame.floor);
            for(uint64_t seq=3;seq<20;++seq) {
                auto current=frame.Measure(seq);auto preview=Resolve({current});
                const auto text=cue.tracker.Consume(preview);
                auto proof=continuity.Consume(frame.Source(),preview,text,Identity(seq),7,8);
                LogProof(proof,frame,"outline-current");
                Assert::IsTrue(proof.valid && proof.revalidatedOutline);
                Assert::IsTrue(Same(first.cleanup,proof.cleanup));
                Assert::IsTrue(SameAnalysisFrameIdentity(proof.identity,Identity(seq)));
                Assert::IsTrue(proof.samples<=65536);
                const auto geometry=Geometry(cue);
                AssertGeometryExceptCleanup(geometry,ApplyCurrentSubtitleBackingLip(geometry,proof,Identity(seq),7,8));
            }
        }
    }
    TEST_METHOD(OutlineCandidateSurvivesOnlyUninspectedContextAndRequiresFreshRevalidation) {
        Frame frame;frame.Lip(8,true);auto cue=Acquire(frame);SubtitleBackingLipContinuity continuity;
        const auto geometry=Geometry(cue);
        const auto first=continuity.Consume(frame.Source(),cue.preview,cue.accepted,Identity(2),7,8,65536,&geometry);
        Assert::IsTrue(first.valid && !first.revalidatedOutline);
        auto unavailable=cue.preview;unavailable.available=false;
        unavailable.current.identity=Identity(3);
        const auto missed=continuity.Consume(frame.Source(),unavailable,cue.accepted,Identity(3),7,8,65536,&geometry);
        Assert::IsFalse(missed.valid);Assert::IsFalse(missed.pixelInspectionPerformed);
        Assert::IsTrue(missed.candidateRetained && missed.candidateAgeFrames==1);
        Assert::AreEqual(uint32_t(LipContextPreviewUnavailable),missed.contextMismatchMask);
        const auto unapplied=ApplyCurrentSubtitleBackingLip(geometry,missed,Identity(3),7,8);
        Assert::IsFalse(unapplied.generatedCleanup.Valid(),L"Retained coordinates have no cleanup authority.");
        auto fresh=cue.preview;fresh.current.identity=Identity(4);
        const auto proof=continuity.Consume(frame.Source(),fresh,cue.accepted,Identity(4),7,8,65536,&geometry);
        Assert::IsTrue(proof.valid && proof.revalidatedOutline && proof.candidateAgeFrames==2);
        Assert::IsTrue(Same(first.cleanup,proof.cleanup));
        auto cut=cue.preview;cut.current.identity=Identity(5);cut.current.discontinuity=true;
        const auto discarded=continuity.Consume(frame.Source(),cut,cue.accepted,Identity(5),7,8,65536,&geometry);
        Assert::IsFalse(discarded.valid);Assert::IsFalse(discarded.candidateRetained);
        auto postCut=cue.preview;postCut.current.identity=Identity(6);
        const auto reacquired=continuity.Consume(frame.Source(),postCut,cue.accepted,Identity(6),7,8,65536,&geometry);
        Assert::IsTrue(reacquired.valid && !reacquired.revalidatedOutline,L"Discontinuity discards the outline even when text and coordinates match.");
    }
    TEST_METHOD(OnlyOppositeEdgeMayBeUnknownWhenCueSideHasFreshRawBarEvidence) {
        for(bool top:{false,true}) {
            Frame frame(1,Format::P010,top);const auto lip=frame.Lip(8,true);auto cue=Acquire(frame);
            const auto geometry=Geometry(cue);auto preview=cue.preview;
            preview.current.identity=Identity(3);preview.current.independentBarAnalysis=false;
            if(top) {
                preview.current.glyphLocalBottom=true;
                preview.current.pictureBottom=frame.height;
                preview.current.barEvidence.bottom=frame.height;
                preview.current.barEvidence.captionBackedBottom=true;
            } else {
                preview.current.glyphLocalTop=true;
                preview.current.pictureTop=0;
                preview.current.barEvidence.top=0;
                preview.current.barEvidence.captionBackedTop=true;
            }
            const auto proof=ProveCurrentSubtitleBackingLip(frame.Source(),preview,cue.accepted,Identity(3),7,8,65536,nullptr,&geometry);
            LogProof(proof,frame,"opposite-edge-unknown");
            Assert::IsTrue(proof.valid && Contains(lip,proof.cleanup));
            Assert::IsTrue(proof.edgeEvidenceMask&(top?LipEdgeTopCurrent:LipEdgeBottomCurrent));
            const auto applied=ApplyCurrentSubtitleBackingLip(geometry,proof,Identity(3),7,8);
            Assert::IsTrue(Same(applied.generatedCleanup,proof.cleanup));
        }
    }
    TEST_METHOD(NearbyCurrentBoundaryRevalidatesOnlyRememberedLipAfterLocalCueContinuation) {
        Frame frame;frame.Lip(8,true);auto cue=AcquireOnHeap(frame);
        const auto source=frame.Source();const auto geometry=Geometry(*cue);
        auto seedObservation=std::make_unique<SubtitleBoxObservation>(frame.Measure(2));
        Assert::AreEqual(64,seedObservation->pictureTop);Assert::AreEqual(296,seedObservation->pictureBottom);
        ActivePictureBounds base;
        base.left=0;base.top=seedObservation->pictureTop;base.right=frame.width;base.bottom=seedObservation->pictureBottom;
        base.rasterWidth=frame.width;base.rasterHeight=frame.height;
        const auto bindSharedPicture=[&](SubtitleBoxObservation& observation) {
            observation.sharedPicture.required=true;
            observation.sharedPicture.bounds=base;
            observation.sharedPicture.identity=observation.identity;
        };
        bindSharedPicture(*seedObservation);
        auto seedPreview=ResolveOnHeap(seedObservation.get(),1);
        Assert::IsTrue(seedPreview->current.sharedPicture.AvailableFor(
            seedPreview->current.identity,frame.width,frame.height));
        auto lipContinuity=std::make_unique<SubtitleBackingLipContinuity>();
        auto seed=std::make_unique<CurrentSubtitleBackingLipProof>(
            lipContinuity->Consume(source,*seedPreview,cue->accepted,Identity(2),7,8,65536,&geometry));
        Assert::IsTrue(seed->valid && !seed->revalidatedOutline);

        auto guard=std::make_unique<SubtitleCueContinuationGuard>();
        const bool remembered=guard->Remember(*seedPreview,cue->accepted,base,source);
        if(!remembered)Logger::WriteMessage(guard->LastSeedReason());
        Assert::IsTrue(remembered);
        Assert::AreEqual("seeded",guard->LastSeedReason());
        auto observation=std::make_unique<SubtitleBoxObservation>(frame.Measure(3));
        bindSharedPicture(*observation);
        observation->pictureTop=0;observation->barEvidence.top=0;observation->independentBarAnalysis=false;
        auto current=ResolveOnHeap(observation.get(),1);
        Assert::IsTrue(guard->NeedsCurrentProof(*current));
        auto continuation=std::make_unique<SubtitleCueContinuation>(guard->Prepare(*current,source,base,250,41.708));
        Assert::IsTrue(continuation->valid && continuation->localGlyphsOnly && continuation->accepted.held);
        auto tracker=std::make_unique<SubtitleBoxPresentation>(cue->tracker);
        tracker->RefreshReferencePixels(*current,source);
        const auto accepted=tracker->Consume(*current,250,41.708,nullptr,false,false,continuation.get());
        Assert::IsTrue(accepted.detected && accepted.held);

        const auto setNearbyBoundary=[&](SubtitleBoxPreview& preview,bool validMetrics) {
            auto& bars=preview.current.barEvidence;
            bars.bottomRevalidatedAtReference=false;bars.bottomRevalidatedNearby=true;
            bars.referenceBottom=preview.current.sharedPicture.bounds.bottom;
            preview.current.pictureBottom=bars.bottom=bars.referenceBottom+1;
            bars.bottomReferenceDelta=1;
            bars.bottomReferenceBoundarySupport=validMetrics?16:0;
            bars.bottomReferenceBlackFraction=validMetrics?0.95:0.0;
            bars.bottomReferenceMaxIntrusion=validMetrics?1:0;
            bars.nearbyProbes=validMetrics?1:0;
        };
        setNearbyBoundary(*current,true);
        auto noCandidate=std::make_unique<CurrentSubtitleBackingLipProof>(ProveCurrentSubtitleBackingLip(
            source,*current,accepted,Identity(3),7,8,65536,nullptr,&geometry,continuation.get()));
        Assert::IsFalse(noCandidate->valid,L"Current nearby edge pixels cannot acquire a new cleanup without a remembered finite outline.");
        Assert::IsFalse(noCandidate->pixelInspectionPerformed);

        auto unchangedNearby=std::make_unique<SubtitleBackingLipContinuity>();
        Assert::IsTrue(unchangedNearby->Consume(source,*seedPreview,cue->accepted,Identity(2),7,8,65536,&geometry).valid);
        auto unchanged=std::make_unique<CurrentSubtitleBackingLipProof>(unchangedNearby->Consume(
            source,*current,accepted,Identity(3),7,8,65536,&geometry,continuation.get()));
        Assert::IsTrue(unchanged->valid && unchanged->revalidatedOutline);
        LogProof(*unchanged,frame,"unchanged-nearby-positive");
        Assert::IsTrue(Same(seed->cleanup,unchanged->cleanup) && Same(seed->blackInterior,unchanged->blackInterior));

        auto noMetrics=std::make_unique<SubtitleBackingLipContinuity>();
        const auto noMetricsSeed=noMetrics->Consume(source,*seedPreview,cue->accepted,Identity(2),7,8,65536,&geometry);
        Assert::IsTrue(noMetricsSeed.valid);
        auto missingMetrics=std::make_unique<SubtitleBoxPreview>(*current);setNearbyBoundary(*missingMetrics,false);
        auto missing=std::make_unique<CurrentSubtitleBackingLipProof>(noMetrics->Consume(
            source,*missingMetrics,accepted,Identity(3),7,8,65536,&geometry,continuation.get()));
        Assert::IsFalse(missing->valid);Assert::IsFalse(missing->pixelInspectionPerformed);
        Assert::IsTrue(missing->contextMismatchMask&LipContextCueSideBottomUnavailable);

        for(double fraction:{std::numeric_limits<double>::quiet_NaN(),
            -0.01,std::numeric_limits<double>::infinity(),1.01}) {
            auto invalidFraction=std::make_unique<SubtitleBackingLipContinuity>();
            Assert::IsTrue(invalidFraction->Consume(source,*seedPreview,cue->accepted,Identity(2),7,8,65536,&geometry).valid);
            auto invalid=std::make_unique<SubtitleBoxPreview>(*current);setNearbyBoundary(*invalid,true);
            invalid->current.barEvidence.bottomReferenceBlackFraction=fraction;
            auto rejected=std::make_unique<CurrentSubtitleBackingLipProof>(invalidFraction->Consume(
                source,*invalid,accepted,Identity(3),7,8,65536,&geometry,continuation.get()));
            Assert::IsFalse(rejected->valid);Assert::IsFalse(rejected->pixelInspectionPerformed);
        }
        for(int intrusion:{-1,25}) {
            auto invalidIntrusion=std::make_unique<SubtitleBackingLipContinuity>();
            Assert::IsTrue(invalidIntrusion->Consume(source,*seedPreview,cue->accepted,Identity(2),7,8,65536,&geometry).valid);
            auto invalid=std::make_unique<SubtitleBoxPreview>(*current);setNearbyBoundary(*invalid,true);
            invalid->current.barEvidence.bottomReferenceMaxIntrusion=intrusion;
            auto rejected=std::make_unique<CurrentSubtitleBackingLipProof>(invalidIntrusion->Consume(
                source,*invalid,accepted,Identity(3),7,8,65536,&geometry,continuation.get()));
            Assert::IsFalse(rejected->valid);Assert::IsFalse(rejected->pixelInspectionPerformed);
        }
        auto staleReference=std::make_unique<SubtitleBackingLipContinuity>();
        Assert::IsTrue(staleReference->Consume(source,*seedPreview,cue->accepted,Identity(2),7,8,65536,&geometry).valid);
        auto stale=std::make_unique<SubtitleBoxPreview>(*current);setNearbyBoundary(*stale,true);
        stale->current.barEvidence.referenceBottom+=12;
        auto staleProof=std::make_unique<CurrentSubtitleBackingLipProof>(staleReference->Consume(
            source,*stale,accepted,Identity(3),7,8,65536,&geometry,continuation.get()));
        Assert::IsFalse(staleProof->valid);Assert::IsFalse(staleProof->pixelInspectionPerformed,
            L"A stale reference coordinate cannot substitute for current per-side boundary metrics.");

        // Current pixels, not the previous cleanup rectangle, decide whether a
        // remembered card still exists. Change one pixel inside its body while
        // keeping the exact current subtitle glyphs and edge revalidation.
        frame.Pixel(300,frame.pictureBottom-4,300);
        auto changedObservation=std::make_unique<SubtitleBoxObservation>(frame.Measure(4));
        bindSharedPicture(*changedObservation);
        changedObservation->pictureTop=0;changedObservation->barEvidence.top=0;
        changedObservation->independentBarAnalysis=false;
        auto changed=ResolveOnHeap(changedObservation.get(),1);
        auto changedContinuation=std::make_unique<SubtitleCueContinuation>(
            guard->Prepare(*changed,frame.Source(),base,250,41.708));
        Assert::IsTrue(changedContinuation->valid && changedContinuation->localGlyphsOnly);
        tracker->RefreshReferencePixels(*changed,frame.Source());
        const auto changedAccepted=tracker->Consume(*changed,250,41.708,nullptr,false,false,changedContinuation.get());
        Assert::IsTrue(changedAccepted.detected && changedAccepted.held);
        setNearbyBoundary(*changed,true);
        auto bodyChanged=std::make_unique<CurrentSubtitleBackingLipProof>(lipContinuity->Consume(
            frame.Source(),*changed,changedAccepted,Identity(4),7,8,65536,&geometry,changedContinuation.get()));
        Assert::IsFalse(bodyChanged->valid);Assert::AreEqual("lip-outline-body-changed",bodyChanged->reason);
    }
    TEST_METHOD(FreshBoundaryProofColdAcquiresRoundedLipForSharedAndInspectionCandidates) {
        for(int supportMode:{0,1,2}) {
            const bool inspectionOnly=supportMode==1,localUnknown=supportMode==2;
            Frame frame(6,Format::P010,false);const auto lip=frame.Lip(30,true);auto acquired=AcquireOnHeap(frame);
            const auto source=frame.Source();
            auto baseObservation=std::make_unique<SubtitleBoxObservation>(frame.Measure(2));
            Assert::AreEqual(384,baseObservation->pictureTop);Assert::AreEqual(1776,baseObservation->pictureBottom);
            ActivePictureBounds base;
            base.left=0;base.top=baseObservation->pictureTop;base.right=frame.width;base.bottom=baseObservation->pictureBottom;
            base.rasterWidth=frame.width;base.rasterHeight=frame.height;
            SubtitleInspectionCandidate candidate;
            candidate.valid=true;candidate.bounds=base;candidate.originIdentity=Identity(2);
            candidate.policyGeneration=7;candidate.continuityGeneration=8;candidate.nativeGeometryRevision=13;
            const auto authorityFor=[&](uint64_t sequence) {
                SubtitlePictureAuthority authority;authority.required=true;authority.identity=Identity(sequence);
                if(inspectionOnly)authority.inspectionCandidate=candidate;
                else authority.bounds=base;
                return authority;
            };
            // Remove the opposite physical edge while retaining this frame's
            // bottom glyphs and finite lip: exercise the actual local fallback.
            if(localUnknown)frame.Fill({0,0,frame.width,frame.pictureTop},300);
            auto firstObservation=std::make_unique<SubtitleBoxObservation>(frame.MeasureWithAuthority(3,authorityFor(3)));
            auto secondObservation=std::make_unique<SubtitleBoxObservation>(frame.MeasureWithAuthority(4,authorityFor(4)));
            Assert::IsTrue(firstObservation->text.detected && secondObservation->text.detected);
            Assert::AreEqual(inspectionOnly,secondObservation->inspectionCandidateUsed);
            Assert::AreEqual(!inspectionOnly,secondObservation->sharedPicture.AvailableFor(
                secondObservation->identity,frame.width,frame.height));
            if(inspectionOnly) {
                Assert::IsTrue(firstObservation->barAuthority && firstObservation->barEvidence.available &&
                    firstObservation->barEvidence.bottom==base.bottom,
                    L"Inspection-only analysis still needs fresh physical edge evidence.");
            } else {
                Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(*firstObservation));
                Assert::AreEqual(!localUnknown,firstObservation->sharedNativePhysicalSupport);
                if(localUnknown) {
                    Assert::IsTrue(firstObservation->glyphLocalBottom && !firstObservation->glyphLocalTop);
                    Assert::AreEqual(64,firstObservation->glyphLocalBlackFloor);
                } else {
                    Assert::IsTrue(firstObservation->barAuthority && firstObservation->barEvidence.available);
                    Assert::IsFalse(firstObservation->glyphLocalTop || firstObservation->glyphLocalBottom);
                }
            }
            if(inspectionOnly) {
                Assert::IsTrue(firstObservation->inspectionCandidateUsed);
                Assert::IsTrue(firstObservation->sharedPicture.inspectionCandidate.AvailableFor(
                    firstObservation->identity,frame.width,frame.height,7,8));
            } else {
                Assert::IsTrue(firstObservation->sharedPicture.AvailableFor(
                    firstObservation->identity,frame.width,frame.height));
            }
            auto pair=std::make_unique<std::array<SubtitleBoxObservation,2>>();
            (*pair)[0]=*firstObservation;(*pair)[1]=*secondObservation;
            auto current=ResolveOnHeap(pair->data(),pair->size());
            auto tracker=std::make_unique<SubtitleBoxPresentation>();
            const auto accepted=tracker->Consume(*current);
            Assert::IsTrue(accepted.detected && !accepted.held && !accepted.confirmationPending);
            Assert::IsFalse(current->current.pendingRefresh || current->current.analysisRefresh ||
                current->current.currentAnchorUsesTrackedEdge || current->current.discontinuity);
            const auto expectedIdentity=current->current.identity;
            Assert::IsTrue(SameAnalysisFrameIdentity(expectedIdentity,Identity(3)));
            Assert::AreEqual(base.bottom,current->current.pictureBottom);
            if(inspectionOnly)Assert::IsTrue(current->current.barAuthority && current->current.barEvidence.available &&
                current->current.barEvidence.bottom==current->current.pictureBottom);
            else Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(current->current));
            const auto geometry=Geometry(*acquired);
            auto continuity=std::make_unique<SubtitleBackingLipContinuity>();
            auto fresh=std::make_unique<CurrentSubtitleBackingLipProof>(continuity->Consume(
                source,*current,accepted,expectedIdentity,7,8,65536,&geometry));
            LogProof(*fresh,frame,inspectionOnly?"inspection-cold-lip":"shared-cold-lip");
            Assert::IsTrue(fresh->valid && !fresh->revalidatedOutline);
            Assert::IsTrue(Same(fresh->measured,lip));
            Assert::IsTrue(Same(fresh->cleanup,fresh->blackInterior) && Contains(lip,fresh->cleanup));
            Assert::AreEqual(30,fresh->blackInterior.bottom-fresh->blackInterior.top);
            AnalysisLumaSample roundedCorner,cleanupPixel;
            Assert::IsTrue(source.Sample(lip.left,lip.top,roundedCorner));
            Assert::IsTrue(roundedCorner.luma>68,L"Rounded live picture corner must stay outside cleanup.");
            Assert::IsTrue(source.Sample(fresh->cleanup.left,fresh->cleanup.top,cleanupPixel));
            Assert::IsTrue(cleanupPixel.luma<=68);
            const auto applied=ApplyCurrentSubtitleBackingLip(geometry,*fresh,expectedIdentity,7,8);
            Assert::IsTrue(Same(applied.generatedCleanup,fresh->cleanup));
            if(!inspectionOnly) {
                auto sharedPresentation=std::make_unique<SubtitleCutPastePresentation>();
                const auto sharedGeometry=sharedPresentation->Consume(accepted,*current,{12,8,6},4);
                std::ostringstream supportDiagnostic;
                const auto logRect=[&](const char* name,const SubtitleBoxRect& r) {
                    supportDiagnostic<<' '<<name<<'='<<r.left<<','<<r.top<<','<<r.right<<','<<r.bottom;
                };
                const auto& measured=current->current.text;
                logRect("bounds",measured.bounds);logRect("anchor",measured.anchor);
                logRect("sourcePanel",measured.sourcePanel);logRect("provenPanel",measured.provenSourcePanel);
                logRect("capturePanel",measured.capturePanel);
                for(int line=0;line<measured.lineCount;++line) {
                    supportDiagnostic<<" line="<<line;
                    logRect("glyph",measured.lineBounds[line]);logRect("panel",measured.linePanels[line]);
                    logRect("capture",measured.lineCapturePanels[line]);
                }
                logRect("verified",current->current.glyphLocalVerifiedBounds);
                logRect("cleanup",sharedGeometry.generatedCleanup);
                logRect("content",sharedGeometry.content);logRect("pictureCapture",sharedGeometry.pictureCapture);
                Logger::WriteMessage(supportDiagnostic.str().c_str());
                Assert::IsTrue(sharedGeometry.valid && sharedGeometry.sourceSupportRequired);
                Assert::IsTrue(sharedGeometry.pictureCapture.Valid());
                Assert::AreEqual(localUnknown,sharedGeometry.cleanupLimit.Valid());
                if(localUnknown) {
                    Assert::IsTrue(sharedGeometry.generatedCleanup.Valid());
                    Assert::IsTrue(Contains(fresh->cleanup,sharedGeometry.generatedCleanup),
                        L"Display fringe cleanup must lie wholly inside the current lip's common black interior.");
                    Assert::IsTrue(Contains(fresh->cleanup,sharedGeometry.generatedCleanupExclusion));
                } else {
                    Assert::IsFalse(sharedGeometry.generatedCleanup.Valid() || sharedGeometry.generatedCleanupExclusion.Valid());
                }
                Assert::AreEqual(0u,sharedGeometry.generatedCleanupRowCount);
                const char* reason=nullptr;
                const auto withLip=ApplyCurrentSubtitleBackingLip(sharedGeometry,*fresh,expectedIdentity,7,8,&reason);
                Assert::AreEqual("lip-current-cleanup-applied",reason);
                Assert::IsTrue(Same(withLip.generatedCleanup,fresh->cleanup));
                Assert::AreEqual(fresh->cleanupRowCount,withLip.generatedCleanupRowCount);
                Assert::IsTrue(Same(withLip.cleanupLimit,sharedGeometry.cleanupLimit));
                Assert::IsTrue(Same(withLip.pictureCapture,sharedGeometry.pictureCapture));
                Assert::IsTrue(Same(withLip.source,sharedGeometry.source) &&
                    Same(withLip.destination,sharedGeometry.destination) && Same(withLip.content,sharedGeometry.content));
                Assert::IsTrue(withLip.sourceSupportRequired);
                for(int mismatch=0;mismatch<3;++mismatch) {
                    auto staleProof=std::make_unique<CurrentSubtitleBackingLipProof>(*fresh);
                    if(mismatch==0)++staleProof->identity.acceptedSequence;
                    if(mismatch==1)++staleProof->policyGeneration;
                    if(mismatch==2)++staleProof->continuityGeneration;
                    const auto unchanged=ApplyCurrentSubtitleBackingLip(sharedGeometry,*staleProof,
                        expectedIdentity,7,8,&reason);
                    Assert::AreEqual("lip-application-context-mismatch",reason);
                    Assert::IsTrue(Same(unchanged.generatedCleanup,sharedGeometry.generatedCleanup));
                    Assert::AreEqual(0u,unchanged.generatedCleanupRowCount);
                }
                // Other erasure is independently owned and cannot be replaced.
                for(int occupied=0;occupied<3;++occupied) {
                    auto existing=sharedGeometry;
                    if(occupied==0) {existing.generatedCleanup=fresh->cleanup;--existing.generatedCleanup.left;}
                    if(occupied==1) {existing.generatedCleanupExclusion=fresh->cleanup;--existing.generatedCleanupExclusion.left;}
                    if(occupied==2) {
                        existing.generatedCleanupRowCount=1;
                        existing.generatedCleanupRows[0]=fresh->cleanupRows[0];
                    }
                    const auto unchanged=ApplyCurrentSubtitleBackingLip(existing,*fresh,expectedIdentity,7,8,&reason);
                    Assert::AreEqual("lip-application-existing-cleanup",reason);
                    Assert::IsTrue(Same(existing.generatedCleanup,unchanged.generatedCleanup));
                    Assert::AreEqual(existing.generatedCleanupRowCount,unchanged.generatedCleanupRowCount);
                }
            }

            if(supportMode==0) {
                const int tolerance=(std::max)(1,frame.height/180);
                for(int delta:{1,tolerance,tolerance+1}) {
                    auto nearby=std::make_unique<SubtitleBoxPreview>(*current);
                    nearby->current.pictureBottom-=delta;
                    nearby->current.sharedPicture.bounds.bottom-=delta;
                    nearby->current.glyphSupportBottom-=delta;
                    const auto proof=ProveCurrentSubtitleBackingLip(source,*nearby,accepted,
                        expectedIdentity,7,8,65536,nullptr,&geometry);
                    Assert::AreEqual(delta<=tolerance,proof.valid,
                        L"Only certified native jitter within the existing tolerance nominates a fresh finite contour.");
                    if(delta>tolerance)Assert::IsFalse(proof.pixelInspectionPerformed);
                }
                auto physicalFloor=std::make_unique<SubtitleBoxPreview>(*current);
                physicalFloor->current.glyphLocalBlackFloor=97;
                const auto physical=ProveCurrentSubtitleBackingLip(source,*physicalFloor,accepted,
                    expectedIdentity,7,8,65536,nullptr,&geometry);
                Assert::IsTrue(physical.valid,L"Physical support must use the actual cue-side bar floor.");
                for(int mismatch=0;mismatch<3;++mismatch) {
                    auto stale=std::make_unique<SubtitleBoxPreview>(*current);
                    if(mismatch==0)++stale->current.glyphSupportIdentity.acceptedSequence;
                    if(mismatch==1)++stale->current.glyphSupportPolicy;
                    if(mismatch==2)++stale->current.glyphSupportContinuity;
                    const auto rejected=ProveCurrentSubtitleBackingLip(source,*stale,accepted,
                        expectedIdentity,7,8,65536,nullptr,&geometry);
                    Assert::IsFalse(rejected.valid || rejected.pixelInspectionPerformed);
                }
            }
            auto missingMetrics=std::make_unique<SubtitleBoxPreview>(*current);
            missingMetrics->current.barEvidence.bottomDepth=0;
            missingMetrics->current.barEvidence.bottomSupport=0;
            missingMetrics->current.barEvidence.bottomBoundarySupport=0;
            missingMetrics->current.barEvidence.bottomBlackFraction=0.0;
            missingMetrics->current.barEvidence.bottomMaxIntrusion=0;
            missingMetrics->current.barEvidence.bottomRevalidatedAtReference=false;
            missingMetrics->current.barEvidence.bottomRevalidatedNearby=false;
            missingMetrics->current.barEvidence.bottomReferenceBoundarySupport=0;
            missingMetrics->current.barEvidence.bottomReferenceBlackFraction=0.0;
            missingMetrics->current.barEvidence.bottomReferenceMaxIntrusion=0;
            auto noMetrics=std::make_unique<CurrentSubtitleBackingLipProof>(ProveCurrentSubtitleBackingLip(
                source,*missingMetrics,accepted,expectedIdentity,7,8,65536,nullptr,&geometry));
            Assert::AreEqual(localUnknown,noMetrics->valid);
            Assert::AreEqual(localUnknown,noMetrics->pixelInspectionPerformed);
            if(localUnknown) {
                Assert::IsTrue(Same(fresh->cleanup,noMetrics->cleanup));
                for(int mismatch=0;mismatch<5;++mismatch) {
                    auto staleSupport=std::make_unique<SubtitleBoxPreview>(*missingMetrics);
                    if(mismatch==0)++staleSupport->current.glyphSupportIdentity.acceptedSequence;
                    if(mismatch==1)++staleSupport->current.glyphSupportPolicy;
                    if(mismatch==2)++staleSupport->current.glyphSupportContinuity;
                    if(mismatch==3)--staleSupport->current.glyphSupportBottom;
                    if(mismatch==4)staleSupport->current.glyphLocalBlackFloor=97;
                    const auto rejected=ProveCurrentSubtitleBackingLip(source,*staleSupport,accepted,
                        expectedIdentity,7,8,65536,nullptr,&geometry);
                    Assert::IsFalse(rejected.valid,L"Stale shared support cannot nominate finite cleanup.");
                }
                const auto exhausted=ProveCurrentSubtitleBackingLip(source,*missingMetrics,accepted,
                    expectedIdentity,7,8,1,nullptr,&geometry);
                Assert::IsFalse(exhausted.valid,L"Shared support does not bypass the native contour budget.");
            }
            auto held=accepted;held.held=true;
            auto noHeldCold=std::make_unique<CurrentSubtitleBackingLipProof>(ProveCurrentSubtitleBackingLip(
                source,*current,held,expectedIdentity,7,8,65536,nullptr,&geometry));
            Assert::IsFalse(noHeldCold->valid);
            if(inspectionOnly) {
                auto notUsed=std::make_unique<SubtitleBoxPreview>(*missingMetrics);
                notUsed->current.inspectionCandidateUsed=false;
                auto noUsedCandidate=std::make_unique<CurrentSubtitleBackingLipProof>(ProveCurrentSubtitleBackingLip(
                    source,*notUsed,accepted,expectedIdentity,7,8,65536,nullptr,&geometry));
                Assert::IsFalse(noUsedCandidate->valid);Assert::IsFalse(noUsedCandidate->pixelInspectionPerformed);
                auto stale=std::make_unique<SubtitleBoxPreview>(*missingMetrics);
                stale->current.sharedPicture.inspectionCandidate.nativeGeometryRevision=0;
                auto noStaleCandidate=std::make_unique<CurrentSubtitleBackingLipProof>(ProveCurrentSubtitleBackingLip(
                    source,*stale,accepted,expectedIdentity,7,8,65536,nullptr,&geometry));
                Assert::IsFalse(noStaleCandidate->valid);Assert::IsFalse(noStaleCandidate->pixelInspectionPerformed);
            }

            auto unchangedObservation=std::make_unique<SubtitleBoxObservation>(frame.MeasureWithAuthority(5,authorityFor(5)));
            auto unchanged=ResolveOnHeap(unchangedObservation.get(),1);
            auto heldLip=std::make_unique<CurrentSubtitleBackingLipProof>(continuity->Consume(
                source,*unchanged,unchanged->current.text,Identity(5),7,8,65536,&geometry));
            Assert::IsTrue(heldLip->valid && heldLip->revalidatedOutline);
            Assert::IsTrue(Same(fresh->cleanup,heldLip->cleanup) && Same(fresh->blackInterior,heldLip->blackInterior));

            frame.Pixel(frame.width/2,frame.pictureBottom-15,300);
            auto changedObservation=std::make_unique<SubtitleBoxObservation>(frame.MeasureWithAuthority(6,authorityFor(6)));
            auto changed=ResolveOnHeap(changedObservation.get(),1);
            auto changedProof=std::make_unique<CurrentSubtitleBackingLipProof>(continuity->Consume(
                source,*changed,changed->current.text,Identity(6),7,8,65536,&geometry));
            Assert::IsFalse(changedProof->valid);
            if(inspectionOnly)Assert::AreEqual("lip-outline-body-changed",changedProof->reason);
            else Assert::IsTrue(std::strcmp(changedProof->reason,"lip-outline-body-changed")==0 ||
                std::strcmp(changedProof->reason,"lip-current-context-unavailable")==0,
                L"Changed current backing must fail local support or the unchanged native contour proof.");
        }
    }
    TEST_METHOD(UnavailableOrReferenceOnlyCueSideCannotBorrowMatchingCoordinates) {
        for(bool top:{false,true}) {
            Frame frame(1,Format::P010,top);frame.Lip(8,true);auto cue=Acquire(frame);
            auto missing=cue.preview;missing.current.identity=Identity(3);
            missing.current.barAuthority=false;missing.current.barEvidence.available=false;
            const auto noAuthority=ProveCurrentSubtitleBackingLip(frame.Source(),missing,cue.accepted,Identity(3),7,8);
            Assert::IsFalse(noAuthority.valid);
            Assert::IsFalse(noAuthority.pixelInspectionPerformed);
            auto reference=cue.preview;reference.current.identity=Identity(3);
            if(top)reference.current.barEvidence.topRevalidatedAtReference=true;
            else reference.current.barEvidence.bottomRevalidatedAtReference=true;
            const auto tracked=ProveCurrentSubtitleBackingLip(frame.Source(),reference,cue.accepted,Identity(3),7,8);
            Assert::IsFalse(tracked.valid,L"Matching coordinate values do not make reference or tracked edges current.");
        }
    }
    TEST_METHOD(BackingLipOverlapFromOneToSixteenPixelsPreservesRoundedLiveCorners) {
        for(bool top:{false,true})for(int depth=1;depth<=16;++depth) {
            Frame frame(2,Format::P010,top);const auto lip=frame.Lip(depth,true);auto cue=Acquire(frame);
            const auto geometry=Geometry(cue);
            const auto proof=ProveCurrentSubtitleBackingLip(frame.Source(),cue.preview,cue.accepted,Identity(2),7,8,65536,nullptr,&geometry);
            LogProof(proof,frame,"rounded-lip-depth");
            if(depth==1) {
                Assert::IsFalse(proof.valid,L"A single native row is insufficient to establish a finite backing contour.");
                continue;
            }
            Assert::IsTrue(proof.valid && Contains(lip,proof.cleanup));
            Assert::IsTrue(Same(proof.cleanup,proof.blackInterior));
            bool preservedRoundedPixel=false;
            for(int y=lip.top;y<lip.bottom;++y)for(int x=lip.left;x<lip.right;++x) {
                if(x>=proof.cleanup.left && x<proof.cleanup.right &&
                    y>=proof.cleanup.top && y<proof.cleanup.bottom)continue;
                AnalysisLumaSample value;Assert::IsTrue(frame.Source().Sample(x,y,value));
                preservedRoundedPixel|=value.luma>frame.floor+4;
            }
            Assert::IsTrue(preservedRoundedPixel,L"Live rounded corner pixels remain outside cleanup.");
            const auto applied=ApplyCurrentSubtitleBackingLip(geometry,proof,Identity(2),7,8);
            Assert::IsTrue(Same(applied.generatedCleanup,proof.blackInterior));
        }
    }
    TEST_METHOD(FiniteBackingCanBeProvedForDistantSingleLineSubtitle) {
        for(bool top:{false,true}) {
            Frame frame(1,Format::P010,top);frame.SingleLineAtGap(24);frame.Lip(8,true);
            auto cue=Acquire(frame,32);
            Assert::AreEqual(1,cue.accepted.lineCount);
            const auto proof=ProveCurrentSubtitleBackingLip(frame.Source(),cue.preview,cue.accepted,Identity(2),7,8);
            LogProof(proof,frame,"distant-single-line");
            Assert::IsTrue(proof.valid && proof.revalidatedOutline==false);
            Assert::IsTrue(proof.cleanup.Valid());
        }
    }
    TEST_METHOD(CurrentChromaEdgeBleedIsTrimmedAndStableAcrossRevalidation) {
        Frame frame(2,Format::P210,false);frame.Lip(16,false);
        frame.Chroma({224*2,frame.pictureBottom-2,224*2+2,frame.pictureBottom-1},700,512);
        auto cue=AcquireOnHeap(frame);SubtitleBackingLipContinuity continuity;
        const auto first=continuity.Consume(frame.Source(),cue->preview,cue->accepted,Identity(2),7,8);
        LogProof(first,frame,"chroma-edge-acquisition");
        Assert::IsTrue(first.valid && first.cleanup.left==first.measured.left+2);
        auto observation=frame.Measure(3);auto current=ResolveOnHeap(&observation,1);
        auto text=cue->tracker.Consume(*current);
        const auto second=continuity.Consume(frame.Source(),*current,text,Identity(3),7,8);
        LogProof(second,frame,"chroma-edge-revalidation");
        Assert::IsTrue(second.valid && second.revalidatedOutline);
        Assert::IsTrue(Same(first.cleanup,second.cleanup));AssertCurrentCleanupRows(second,frame);
        frame.Chroma({first.cleanup.left,frame.pictureBottom-2,first.cleanup.left+2,frame.pictureBottom-1},700,512);
        observation=frame.Measure(4);current=ResolveOnHeap(&observation,1);text=cue->tracker.Consume(*current);
        const auto changed=continuity.Consume(frame.Source(),*current,text,Identity(4),7,8);
        Assert::IsTrue(changed.valid && changed.revalidatedOutline,
            L"Contiguous current chroma bleed trims only the affected row instead of blanking the whole lip.");
        Assert::AreEqual(first.measured.left+4,changed.cleanup.left);AssertCurrentCleanupRows(changed,frame);
        frame.Chroma({first.measured.left+10,frame.pictureBottom-2,first.measured.left+12,frame.pictureBottom-1},700,512);
        observation=frame.Measure(5);current=ResolveOnHeap(&observation,1);text=cue->tracker.Consume(*current);
        const auto interior=continuity.Consume(frame.Source(),*current,text,Identity(5),7,8);
        Assert::IsFalse(interior.valid);Assert::AreEqual("lip-outline-body-changed",interior.reason);
        Assert::AreEqual("outline-interior-chroma",interior.mismatchPhase);
        Assert::AreEqual(first.measured.left+10,interior.mismatchX);
        Assert::AreEqual(frame.pictureBottom-2,interior.mismatchY);
    }
    TEST_METHOD(CurrentOutlineAntialiasCollarIsBoundedInsideTheMeasuredMask) {
        for(bool top:{false,true})for(int depth:{1,2,3}) {
            Frame native(2,Format::P210,top);native.Lip(16,true);auto cue=Acquire(native);
            SubtitleBackingLipContinuity continuity;
            const auto first=continuity.Consume(native.Source(),cue.preview,cue.accepted,Identity(2),7,8);
            Assert::IsTrue(first.valid);
            native.Fill({448,584,448+depth,585},300);
            auto p=Resolve({native.Measure(3)});const auto accepted=cue.tracker.Consume(p);
            const auto next=continuity.Consume(native.Source(),p,accepted,Identity(3),7,8);
            if(depth<=2) {
                Assert::IsTrue(next.valid && next.revalidatedOutline);
                Assert::IsTrue(Same(first.cleanup,next.cleanup));
                for(int y=next.blackInterior.top;y<next.blackInterior.bottom;++y)
                    for(int x=next.blackInterior.left;x<next.blackInterior.right;++x) {
                        AnalysisLumaSample v;Assert::IsTrue(native.Source().Sample(x,y,v));
                        Assert::IsTrue(v.luma<=native.floor+4,L"AA collar is not certified black interior");
                    }
            } else Assert::IsFalse(next.valid,L"Three-pixel intrusion reaches the strict current body");
        }
    }
    TEST_METHOD(CurrentOutlineRejectsBrightOrColoredBodyEvenWithUnchangedGlyphs) {
        for(bool top:{false,true})for(bool colored:{false,true}) {
            Frame frame(1,Format::P210,top);frame.Lip(8,true);auto cue=Acquire(frame);
            SubtitleBackingLipContinuity continuity;
            Assert::IsTrue(continuity.Consume(frame.Source(),cue.preview,cue.accepted,Identity(2),7,8).valid);
            if(colored)frame.Chroma({300,290,302,291},700,512);
            else frame.Pixel(300,290,500);
            auto preview=Resolve({frame.Measure(3)});const auto text=cue.tracker.Consume(preview);
            const auto proof=continuity.Consume(frame.Source(),preview,text,Identity(3),7,8);
            Assert::IsFalse(proof.valid);Assert::AreEqual("lip-outline-body-changed",proof.reason);
        }
    }
    TEST_METHOD(CurrentRowEndpointChangesTrimAndRegrowOnlyFreshProvedPixels) {
        for(auto format:{Format::P010,Format::P210,Format::DecodedDv})for(bool top:{false,true}) {
            Frame frame(2,format,top);frame.Lip(16,true);auto cue=AcquireOnHeap(frame);
            SubtitleBackingLipContinuity continuity;
            const auto first=continuity.Consume(frame.Source(),cue->preview,cue->accepted,Identity(2),7,8);
            AssertCurrentCleanupRows(first,frame);
            const auto narrowest=first.bodyRows[first.bodyRowCount-1];
            Assert::AreEqual(first.blackInterior.left,narrowest.left);
            const int lowerY=top?frame.height-1-narrowest.top:narrowest.top;
            frame.Pixel(narrowest.left,lowerY,500);
            auto observation=frame.Measure(3);auto preview=ResolveOnHeap(&observation,1);
            auto text=cue->tracker.Consume(*preview);
            const auto trimmed=continuity.Consume(frame.Source(),*preview,text,Identity(3),7,8);
            LogProof(trimmed,frame,"current-row-edge-trim");AssertCurrentCleanupRows(trimmed,frame);
            Assert::IsTrue(trimmed.revalidatedOutline);
            Assert::AreEqual(first.blackInterior.left+1,trimmed.blackInterior.left);
            Assert::IsFalse(InCleanupRows(trimmed,narrowest.left,narrowest.top));
            Assert::AreEqual(CleanupArea(first)-size_t(1),CleanupArea(trimmed),
                L"A changed edge excludes exactly that pixel; other proved shoulders remain covered.");
            Assert::AreEqual(-1,trimmed.mismatchX);
            frame.Pixel(narrowest.left,lowerY,frame.floor);
            observation=frame.Measure(4);preview=ResolveOnHeap(&observation,1);text=cue->tracker.Consume(*preview);
            const auto restored=continuity.Consume(frame.Source(),*preview,text,Identity(4),7,8);
            AssertCurrentCleanupRows(restored,frame);
            Assert::IsTrue(restored.revalidatedOutline && Same(first.cleanup,restored.cleanup));
            Assert::AreEqual(CleanupArea(first),CleanupArea(restored));
            Assert::IsTrue(InCleanupRows(restored,narrowest.left,narrowest.top),
                L"An endpoint grows back only after its actual selected native pixel is proved again.");
            // A new dark corner is outside the remembered body, even though
            // it lies inside the measured bounding box and two flanks remain bright.
            frame.Pixel(narrowest.left-1,lowerY,frame.floor);
            observation=frame.Measure(5);preview=ResolveOnHeap(&observation,1);text=cue->tracker.Consume(*preview);
            const auto outside=continuity.Consume(frame.Source(),*preview,text,Identity(5),7,8);
            AssertCurrentCleanupRows(outside,frame);Assert::IsTrue(outside.revalidatedOutline);
            Assert::AreEqual(CleanupArea(first),CleanupArea(outside));
            Assert::IsFalse(InCleanupRows(outside,narrowest.left-1,narrowest.top),
                L"Weak flank evidence cannot enlarge cleanup into a previously live rounded corner.");
        }
    }
    TEST_METHOD(NearBlackRoundedEndpointChangesKeepCleanupOnForTheSameCue) {
        // Live Ben-Hur: a rounded endpoint contracted by three pixels, with
        // luma 6 against floor 0 / dark limit 4. Cleanup went on/off/on.
        for(auto format:{Format::P010,Format::P210,Format::DecodedDv,Format::Rgb})
        for(bool top:{false,true})for(bool right:{false,true})for(int floor:{0,64}) {
            Frame frame(2,format,top,floor);frame.Lip(16,true);auto cue=AcquireOnHeap(frame);
            SubtitleBackingLipContinuity state;
            const auto first=state.Consume(frame.Source(),cue->preview,cue->accepted,Identity(2),7,8);
            AssertCurrentCleanupRows(first,frame);
            const auto edge=first.bodyRows[first.bodyRowCount-1];
            const int y=top?frame.height-1-edge.top:edge.top;
            const auto geometry=Geometry(*cue);
            uint64_t sequence=2;
            for(int depth:{3,0,6,2,3,0}) {
                frame.Fill({edge.left,y,edge.right,y+1},floor);
                const int left=right?edge.right-depth:edge.left;
                const int end=right?edge.right:edge.left+depth;
                frame.Fill({left,y,end,y+1},floor+(format==Format::Rgb?8:6));
                auto observation=frame.Measure(++sequence);
                auto preview=ResolveOnHeap(&observation,1);auto text=cue->tracker.Consume(*preview);
                Assert::AreEqual(cue->accepted.cue,text.cue);
                const auto proof=state.Consume(frame.Source(),*preview,text,Identity(sequence),7,8);
                LogProof(proof,frame,"near-black-endpoint-no-dropout");
                AssertCurrentCleanupRows(proof,frame);
                Assert::IsTrue(proof.revalidatedOutline && proof.samples<=65536);
                Assert::AreEqual(size_t((std::max)(0,depth-2)),proof.lumaFringePixels);
                Assert::AreEqual(CleanupArea(first)-size_t(depth),CleanupArea(proof));
                for(int x=left;x<end;++x)Assert::IsFalse(InCleanupRows(proof,x,edge.top));
                const auto applied=ApplyCurrentSubtitleBackingLip(geometry,proof,Identity(sequence),7,8);
                Assert::IsTrue(applied.generatedCleanup.Valid(),L"The lip must not blink off on an endpoint-only change.");
                AssertGeometryExceptCleanup(geometry,applied);
            }
        }
    }
    TEST_METHOD(StableCompositionEdgeKeepsCurrentOutlineAcrossOneUhdAnalysisStep) {
        for(bool top:{false,true})for(bool nearby:{false,true})for(int fault=0;fault<5;++fault) {
            Frame frame(6,Format::P210,top,0);frame.SingleLineAtGap(10);frame.Lip(30,true);
            auto cue=AcquireOnHeap(frame,20);auto geometry=Geometry(*cue);
            SubtitleBackingLipContinuity state;
            const auto first=state.Consume(frame.Source(),cue->preview,cue->accepted,Identity(2),7,8,65536,&geometry);
            Assert::IsTrue(first.valid);
            const auto last=first.bodyRows[first.bodyRowCount-1];
            const int closureY=top?last.bottom:last.top-1;
            frame.Pixel(last.left+6,top?frame.height-1-closureY:closureY,0);
            auto observation=frame.Measure(3,20);auto preview=ResolveOnHeap(&observation,1);
            const auto text=cue->tracker.Consume(*preview);
            const int delta=fault==1?5:4;
            auto& current=preview->current;
            if(top) {current.pictureTop-=delta;current.barEvidence.top=current.pictureTop;}
            else {current.pictureBottom+=delta;current.barEvidence.bottom=current.pictureBottom;}
            if(nearby) {
                auto& authority=current.sharedPicture;authority.required=true;authority.identity=current.identity;
                authority.bounds.left=0;authority.bounds.right=frame.width;
                authority.bounds.top=frame.pictureTop;authority.bounds.bottom=frame.pictureBottom;
                authority.bounds.rasterWidth=frame.width;authority.bounds.rasterHeight=frame.height;
                auto& bars=current.barEvidence;bars.nearbyProbes=1;
                if(top) {
                    bars.topRevalidatedNearby=true;bars.referenceTop=frame.pictureTop;
                    bars.topReferenceDelta=-delta;bars.topReferenceBoundarySupport=fault==3?0:16;
                    bars.topReferenceBlackFraction=0.95;bars.topReferenceMaxIntrusion=1;
                } else {
                    bars.bottomRevalidatedNearby=true;bars.referenceBottom=frame.pictureBottom;
                    bars.bottomReferenceDelta=delta;bars.bottomReferenceBoundarySupport=fault==3?0:16;
                    bars.bottomReferenceBlackFraction=0.95;bars.bottomReferenceMaxIntrusion=1;
                }
            }
            if(fault==2) {if(top)--geometry.pictureTop;else ++geometry.pictureBottom;}
            if(fault==3) {
                if(top)current.barEvidence.captionBackedTop=true;
                else current.barEvidence.captionBackedBottom=true;
            }
            const auto proof=state.Consume(frame.Source(),*preview,text,Identity(3),7,8,65536,
                fault==4?nullptr:&geometry);
            LogProof(proof,frame,"stable-composed-edge-current-proof");
            if(fault)Assert::IsFalse(proof.valid,L"Only an independent edge within one step and exact composed edge qualifies.");
            else {
                AssertCurrentCleanupRows(proof,frame);
                Assert::IsTrue(proof.revalidatedOutline && proof.outlineBaseAnchored);
                Assert::IsTrue(Same(first.cleanup,proof.cleanup));
                const auto applied=ApplyCurrentSubtitleBackingLip(geometry,proof,Identity(3),7,8);
                Assert::IsTrue(applied.generatedCleanup.Valid());AssertGeometryExceptCleanup(geometry,applied);
                // The remembered edge still cannot authorize erasure of changed body pixels.
                frame.Pixel((last.left+last.right)/2,top?frame.height-1-last.top:last.top,300);
                current.identity=Identity(4);current.sharedPicture.identity=current.identity;
                const auto unsafe=state.Consume(frame.Source(),*preview,text,Identity(4),7,8,65536,&geometry);
                Assert::IsFalse(unsafe.valid);
            }
        }
    }
    TEST_METHOD(CurrentPhysicalEdgeClippingKeepsBackingAcrossTwoRowObservationJitter) {
        for(bool top:{false,true}) {
            Frame frame(6,Format::P210,top,0);frame.SingleLineAtGap(10);frame.Lip(30,true);
            auto cue=AcquireOnHeap(frame,20);
            const auto geometry=Geometry(*cue);
            SubtitleBackingLipContinuity state;
            const auto first=state.Consume(frame.Source(),cue->preview,cue->accepted,
                Identity(2),7,8,65536,&geometry);
            AssertCurrentCleanupRows(first,frame);

            auto expanded=cue->preview;
            auto& current=expanded.current;
            if(top)current.pictureTop-=2;
            else current.pictureBottom+=2;
            auto expandedGeometry=geometry;
            expandedGeometry.pictureTop=current.pictureTop;
            expandedGeometry.pictureBottom=current.pictureBottom;
            current.sharedNativeGeometry=true;
            current.sharedNativePhysicalSupport=true;
            current.glyphLocalVerifiedBounds=current.text.bounds;
            current.glyphSupportPolicy=current.policyGeneration;
            current.glyphSupportContinuity=current.continuityGeneration;
            current.glyphSupportTop=current.pictureTop;
            current.glyphSupportBottom=current.pictureBottom;
            auto& shared=current.sharedPicture;
            shared.required=true;
            shared.bounds.left=0;shared.bounds.right=frame.width;
            shared.bounds.top=current.pictureTop;shared.bounds.bottom=current.pictureBottom;
            shared.bounds.rasterWidth=frame.width;shared.bounds.rasterHeight=frame.height;
            const auto bindIdentity=[&](uint64_t sequence) {
                current.identity=Identity(sequence);
                shared.identity=current.glyphSupportIdentity=current.identity;
            };
            bindIdentity(3);
            Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(current));
            const auto sameCue=state.Consume(frame.Source(),expanded,cue->accepted,
                Identity(3),7,8,65536,&expandedGeometry);
            LogProof(sameCue,frame,"current-physical-edge-clips-expanded-observation");
            AssertCurrentCleanupRows(sameCue,frame);
            Assert::IsTrue(sameCue.revalidatedOutline && sameCue.outlineBaseAnchored);
            Assert::IsTrue(Same(first.cleanup,sameCue.cleanup));

            // The measured picture is unchanged. The two transition rows are
            // dimmer than picture but brighter than the black-body threshold.
            // Alternate exact-plane and wider shared observations, as in live playback.
            frame.Fill({0,frame.pictureBottom,frame.width,frame.pictureBottom+1},12);
            frame.Fill({0,frame.pictureBottom+1,frame.width,frame.pictureBottom+2},8);
            for(uint64_t sequence=4;sequence<10;++sequence) {
                bindIdentity(sequence);
                auto exact=cue->preview;
                exact.current.identity=Identity(sequence);
                const auto& observation=sequence%2?expanded:exact;
                const auto& composition=sequence%2?expandedGeometry:geometry;
                const auto proof=state.Consume(frame.Source(),observation,cue->accepted,
                    Identity(sequence),7,8,65536,&composition);
                LogProof(proof,frame,"dim-edge-jitter-current-outline");
                AssertCurrentCleanupRows(proof,frame);
                Assert::IsTrue(proof.revalidatedOutline && Same(first.cleanup,proof.cleanup));
            }

            // A real extension of active picture still contradicts the outline.
            frame.Fill({0,frame.pictureBottom,frame.width,frame.pictureBottom+2},300);
            bindIdentity(10);
            const auto changed=ProveCurrentSubtitleBackingLip(frame.Source(),expanded,cue->accepted,
                Identity(10),7,8,65536,&sameCue,&expandedGeometry);
            Assert::IsFalse(changed.valid);
            Assert::AreEqual("lip-outline-edge-expansion-not-bar",changed.reason);
        }
    }
    TEST_METHOD(RememberedLipUsesStableCompositionWhenEdgeJitterEntersEncodedBar) {
        // The source's active picture ends at row 1774. A later boundary
        // estimate at 1778 would make a cold bottom scan start on row 1777,
        // inside the encoded black bar where the card has no finite flanks.
        Frame frame(6,Format::P210,false,64);
        frame.pictureBottom=1774;
        frame.Fill({0,1774,frame.width,1776},frame.floor);
        const auto lip=frame.Lip(30,true);
        auto cue=AcquireOnHeap(frame,20);
        auto geometry=Geometry(*cue);
        Assert::AreEqual(1774,geometry.pictureBottom);

        SubtitleBackingLipContinuity continuity;
        const auto first=continuity.Consume(frame.Source(),cue->preview,cue->accepted,
            Identity(2),7,8,65536,&geometry);
        Assert::IsTrue(first.valid && !first.revalidatedOutline);
        Assert::IsFalse(first.candidatePresent);
        Assert::IsTrue(Contains(lip,first.cleanup));

        const auto bindNearbyBoundary=[&](SubtitleBoxPreview& preview,uint64_t sequence) {
            auto& current=preview.current;
            current.identity=Identity(sequence);
            auto& authority=current.sharedPicture;
            authority.required=true;authority.identity=Identity(sequence);
            authority.bounds.left=0;authority.bounds.right=frame.width;
            authority.bounds.top=frame.pictureTop;authority.bounds.bottom=frame.pictureBottom;
            authority.bounds.rasterWidth=frame.width;authority.bounds.rasterHeight=frame.height;
            auto& bars=current.barEvidence;
            bars.bottom=current.pictureBottom;
            bars.bottomRevalidatedAtReference=false;bars.bottomRevalidatedNearby=true;
            bars.referenceBottom=frame.pictureBottom;bars.bottomReferenceDelta=4;bars.nearbyProbes=1;
            bars.bottomReferenceBoundarySupport=16;bars.bottomReferenceBlackFraction=0.95;
            bars.bottomReferenceMaxIntrusion=1;
        };
        auto expanded=cue->preview;
        expanded.current.pictureBottom=1778;
        bindNearbyBoundary(expanded,3);
        auto expandedGeometry=geometry;
        expandedGeometry.pictureBottom=1778;

        // Without an already measured outline, the encoded black bar extends
        // to the bounded search limits. It is not a backing plate.
        const auto cold=ProveCurrentSubtitleBackingLip(frame.Source(),expanded,cue->accepted,
            Identity(3),7,8,65536,nullptr,&expandedGeometry);
        Assert::IsFalse(cold.valid);
        Assert::AreEqual("lip-side-search-limit",cold.reason);
        Assert::IsFalse(cold.candidatePresent);
        Assert::IsTrue(cold.pixelInspectionPerformed);

        // The nearby edge report is ambiguous, while the independently valid
        // composition still clips to the remembered 1774 edge. That only
        // nominates the outline: every current body pixel, flank and closure
        // is re-read before cleanup is returned.
        const auto revalidated=continuity.Consume(frame.Source(),expanded,cue->accepted,
            Identity(3),7,8,65536,&geometry);
        Assert::IsTrue(revalidated.valid && revalidated.revalidatedOutline);
        Assert::IsTrue(revalidated.candidatePresent && revalidated.candidateMatched);
        Assert::AreEqual(uint32_t(0),revalidated.candidateMismatchMask);
        Assert::IsTrue(revalidated.outlineBaseAnchored && revalidated.compositionEdgeClipped);
        Assert::AreEqual(1774,revalidated.pictureBottom);
        Assert::IsTrue(Same(first.cleanup,revalidated.cleanup) && Contains(lip,revalidated.cleanup));
        Assert::AreEqual(first.bodyRowCount,revalidated.bodyRowCount);
        Assert::AreEqual(first.roundingRows,revalidated.roundingRows);
        Assert::AreEqual(first.cornerPixels,revalidated.cornerPixels);
        AssertCurrentCleanupRows(revalidated,frame);
        const auto applied=ApplyCurrentSubtitleBackingLip(geometry,revalidated,Identity(3),7,8);
        AssertGeometryExceptCleanup(geometry,applied);
        Assert::IsTrue(Same(applied.generatedCleanup,first.cleanup));

        // A held same-cue gap may retain only outline coordinates. It cannot
        // apply cleanup until a fresh current cue and pixels revalidate them.
        auto held=cue->accepted;held.held=true;
        bindNearbyBoundary(expanded,4);
        const auto heldGap=continuity.Consume(frame.Source(),expanded,held,
            Identity(4),7,8,65536,&geometry);
        Assert::IsFalse(heldGap.valid);
        Assert::IsFalse(heldGap.pixelInspectionPerformed);
        Assert::IsTrue(heldGap.candidateRetained);
        Assert::IsTrue(heldGap.candidatePresent && heldGap.candidateMatched);
        Assert::AreEqual(uint32_t(LipContextLocalContinuationUnavailable),heldGap.contextMismatchMask);
        Assert::IsFalse(ApplyCurrentSubtitleBackingLip(geometry,heldGap,Identity(4),7,8).generatedCleanup.Valid());

        bindNearbyBoundary(expanded,5);
        const auto recovered=continuity.Consume(frame.Source(),expanded,cue->accepted,
            Identity(5),7,8,65536,&geometry);
        Assert::IsTrue(recovered.valid && recovered.revalidatedOutline);
        Assert::IsTrue(recovered.candidatePresent && recovered.candidateMatched);
        Assert::IsTrue(Same(recovered.cleanup,first.cleanup));

        // An independently supplied interval that moved with the ambiguous
        // edge no longer proves the remembered edge. Fail closed without
        // retaining cleanup authority.
        bindNearbyBoundary(expanded,6);
        const auto mismatched=ProveCurrentSubtitleBackingLip(frame.Source(),expanded,cue->accepted,
            Identity(6),7,8,65536,&recovered,&expandedGeometry);
        Assert::IsFalse(mismatched.valid);
        Assert::IsTrue(mismatched.candidatePresent && mismatched.candidateMatched);
        Assert::IsFalse(ApplyCurrentSubtitleBackingLip(expandedGeometry,mismatched,
            Identity(6),7,8).generatedCleanup.Valid());

        // A real current-body contradiction still retires the remembered
        // outline, even when composition remains stable.
        const int bodyX=(first.measured.left+first.measured.right)/2;
        const int bodyY=first.measured.bottom-2;
        frame.Pixel(bodyX,bodyY,300);
        bindNearbyBoundary(expanded,7);
        const auto changed=ProveCurrentSubtitleBackingLip(frame.Source(),expanded,cue->accepted,
            Identity(7),7,8,65536,&recovered,&geometry);
        Assert::IsFalse(changed.valid);
        Assert::IsTrue(changed.candidatePresent && changed.candidateMatched);
        Assert::IsFalse(ApplyCurrentSubtitleBackingLip(geometry,changed,
            Identity(7),7,8).generatedCleanup.Valid());
    }
    TEST_METHOD(EdgeWobbleReacquiresCurrentBackingWithoutOneFrameCleanupGap) {
        for(auto format:{Format::P010,Format::P210,Format::DecodedDv}) {
            Frame frame(6,format,false,0);frame.Lip(30,true);
            auto cue=AcquireOnHeap(frame,20);auto geometry=Geometry(*cue);
            SubtitleBackingLipContinuity state;
            auto first=state.Consume(frame.Source(),cue->preview,cue->accepted,Identity(2),7,8,65536,&geometry);
            Assert::IsTrue(first.valid);
            auto shallow=cue->preview;shallow.current.identity=Identity(3);
            shallow.current.pictureBottom=1773;shallow.current.barEvidence.bottom=1773;
            auto clipped=state.Consume(frame.Source(),shallow,cue->accepted,Identity(3),7,8,65536,&geometry);
            Assert::IsTrue(clipped.valid);Assert::AreEqual(1773,clipped.measured.bottom);
            auto restored=cue->preview;restored.current.identity=Identity(4);
            const auto current=state.Consume(frame.Source(),restored,cue->accepted,Identity(4),7,8,65536,&geometry);
            Assert::IsTrue(current.valid,L"A clipped remembered outline must not suppress a fresh current backing proof.");
            Assert::AreEqual(1776,current.measured.bottom);
            Assert::IsTrue(current.samples<=65536);AssertCurrentCleanupRows(current,frame);
            AssertGeometryExceptCleanup(geometry,ApplyCurrentSubtitleBackingLip(geometry,current,Identity(4),7,8));
        }
    }
    TEST_METHOD(RememberedLipCannotSurviveRealPictureExpansionOverFiniteDarkObject) {
        Frame frame(6,Format::P210,false,64);
        frame.pictureBottom=1774;
        frame.Fill({0,1774,frame.width,1776},frame.floor);
        frame.Lip(30,true); // It becomes a finite dark scene object after expansion.
        auto cue=AcquireOnHeap(frame,20);
        const auto geometry=Geometry(*cue);
        SubtitleBackingLipContinuity continuity;
        const auto first=continuity.Consume(frame.Source(),cue->preview,cue->accepted,
            Identity(2),7,8,65536,&geometry);
        Assert::IsTrue(first.valid);

        // Change the actual source raster: four rows of bright active picture
        // now extend past the old edge while the rounded object and glyphs stay
        // fixed. Keep the old composition interval to exercise both bounds.
        frame.Fill({0,1774,frame.width,1778},300);
        frame.pictureBottom=1778;
        const auto source=frame.Source();
        for(int y=1774;y<1778;++y)for(int i=0;i<64;++i) {
            AnalysisLumaSample value;
            const int x=int((int64_t(2*i+1)*frame.width)/128);
            Assert::IsTrue(source.Sample(x,y,value));
            Assert::IsTrue(value.luma>frame.floor+4,
                L"The changed current source really contains picture-level luma across the expansion strip.");
        }
        auto preview=cue->preview;
        auto& current=preview.current;
        current.identity=Identity(3);current.pictureBottom=1778;
        current.pendingRefresh=true; // Recheck every glyph classifier cell from this changed source.
        auto text=cue->accepted;

        // Supply independent source-boundary evidence at the expanded edge.
        auto& authority=current.sharedPicture;
        authority.required=true;authority.identity=Identity(3);
        authority.bounds.left=0;authority.bounds.right=frame.width;
        authority.bounds.top=frame.pictureTop;authority.bounds.bottom=1778;
        authority.bounds.rasterWidth=frame.width;authority.bounds.rasterHeight=frame.height;
        auto& bars=current.barEvidence;
        bars.bottom=1778;bars.bottomRevalidatedAtReference=true;bars.bottomRevalidatedNearby=false;
        bars.referenceBottom=1778;bars.bottomReferenceDelta=0;bars.bottomReferenceBoundarySupport=16;
        bars.bottomReferenceBlackFraction=0.95;bars.bottomReferenceMaxIntrusion=1;

        const auto rejected=ProveCurrentSubtitleBackingLip(source,preview,text,
            Identity(3),7,8,65536,&first,&geometry);
        Assert::IsFalse(rejected.valid);
        const auto currentRejected=continuity.Consume(source,preview,text,Identity(3),7,8,65536,&geometry);
        Assert::IsFalse(currentRejected.valid,L"Cold reacquisition must not erase a detached dark scene object after real expansion.");
        Assert::IsTrue(currentRejected.samples<=65536);
        Assert::AreEqual("lip-outline-edge-expansion-not-bar",rejected.reason);
        Assert::IsTrue(rejected.pixelInspectionPerformed && rejected.samples<=65536);
        Assert::IsFalse(ApplyCurrentSubtitleBackingLip(geometry,rejected,Identity(3),7,8).generatedCleanup.Valid());
    }
    TEST_METHOD(NearBlackEndpointAllowanceRejectsHolesWideChangesAndBudgetFailure) {
        for(bool top:{false,true})for(int fault=0;fault<4;++fault) {
            Frame frame(2,Format::P210,top,0);frame.Lip(16,true);auto cue=AcquireOnHeap(frame);
            SubtitleBackingLipContinuity state;
            const auto first=state.Consume(frame.Source(),cue->preview,cue->accepted,Identity(2),7,8);
            Assert::IsTrue(first.valid);
            const auto edge=first.bodyRows[first.bodyRowCount-1];
            const int y=top?frame.height-1-edge.top:edge.top;
            if(fault==0)frame.Pixel(edge.right-3,y,6); // disconnected hole, even though nearly black
            if(fault==1)frame.Fill({edge.right-7,y,edge.right,y+1},6); // beyond bounded fringe
            if(fault==2)frame.Fill({edge.right-3,y,edge.right,y+1},9); // meaningful brighter content
            if(fault==3)frame.Fill({edge.right-3,y,edge.right,y+1},6);
            auto observation=frame.Measure(3);auto preview=ResolveOnHeap(&observation,1);
            const auto text=cue->tracker.Consume(*preview);
            const auto proof=state.Consume(frame.Source(),*preview,text,Identity(3),7,8,fault==3?16:65536);
            Assert::IsFalse(proof.valid);
            Assert::IsFalse(ApplyCurrentSubtitleBackingLip(Geometry(*cue),proof,Identity(3),7,8).generatedCleanup.Valid());
            Assert::IsTrue(proof.samples<=size_t(fault==3?16:65536));
        }
    }
    TEST_METHOD(CurrentRowMaskRejectsDisconnectedUnsafePixelsInsideTheEdgeCollar) {
        for(bool top:{false,true})for(bool colored:{false,true}) {
            Frame frame(2,Format::P210,top);frame.Lip(16,false);auto cue=AcquireOnHeap(frame);
            SubtitleBackingLipContinuity continuity;
            const auto first=continuity.Consume(frame.Source(),cue->preview,cue->accepted,Identity(2),7,8);
            Assert::IsTrue(first.valid);
            const int x=first.measured.left+(colored?2:1),lowerY=frame.pictureBottom-5;
            if(colored)frame.Chroma({x,lowerY,x+2,lowerY+1},700,512);
            else frame.Pixel(x,lowerY,500);
            auto observation=frame.Measure(3);auto preview=ResolveOnHeap(&observation,1);
            const auto text=cue->tracker.Consume(*preview);
            const auto rejected=continuity.Consume(frame.Source(),*preview,text,Identity(3),7,8);
            Assert::IsFalse(rejected.valid);Assert::AreEqual("lip-outline-body-changed",rejected.reason);
            Assert::AreEqual(colored?"outline-disconnected-chroma":"outline-disconnected-luma",rejected.mismatchPhase);
            Assert::AreEqual(x,rejected.mismatchX);Assert::AreEqual(frame.Y(lowerY),rejected.mismatchY);
            Assert::AreEqual(frame.floor,rejected.mismatchFloor);
            Assert::IsTrue(rejected.mismatchDarkLimit>=frame.floor);
            Assert::IsTrue(rejected.mismatchExpectedRow.Valid() && rejected.mismatchExpectedCore.Valid());
            Assert::AreEqual(colored?700:512,rejected.mismatchU);
            Assert::AreEqual(colored?frame.floor:500,rejected.mismatchLuma);
        }
    }
    TEST_METHOD(CurrentOutlineCannotSurviveMissingCueAmbiguousBoundaryOrBudgetFailure) {
        for(int failure=0;failure<5;++failure) {
            Frame frame;frame.Lip(8,true);auto cue=Acquire(frame);SubtitleBackingLipContinuity continuity;
            const auto first=continuity.Consume(frame.Source(),cue.preview,cue.accepted,Identity(2),7,8);
            Assert::IsTrue(first.valid);
            auto preview=cue.preview;preview.current.identity=Identity(3);auto text=cue.accepted;
            if(failure==0)text.detected=false;
            if(failure==1)text.held=true;
            if(failure==2)preview.current.discontinuity=true;
            if(failure==3)frame.Fill({215,245,425,288},frame.floor);
            const auto proof=continuity.Consume(frame.Source(),preview,text,Identity(3),7,8,failure==4?16:65536);
            Assert::IsFalse(proof.valid);
            if(failure==1) {
                Assert::IsTrue(proof.candidatePresent && proof.candidateMatched && proof.candidateRetained);
                Assert::IsFalse(proof.pixelInspectionPerformed);
                Assert::IsFalse(ApplyCurrentSubtitleBackingLip(Geometry(cue),proof,Identity(3),7,8).generatedCleanup.Valid());
            }
            frame.Fill({215,280,425,288},300);
            preview=cue.preview;preview.current.identity=Identity(4);
            const auto next=continuity.Consume(frame.Source(),preview,cue.accepted,Identity(4),7,8);
            if(failure==1) {
                Assert::IsTrue(next.valid && next.revalidatedOutline,
                    L"A retained coordinate outline must pass fresh body and closure checks before recovery.");
                Assert::IsTrue(Same(next.cleanup,first.cleanup));
                Assert::IsTrue(ApplyCurrentSubtitleBackingLip(Geometry(cue),next,Identity(4),7,8).generatedCleanup.Valid());
            } else Assert::IsTrue(next.valid && !next.revalidatedOutline,L"failure must retire the remembered outline");
        }
    }
    TEST_METHOD(CurrentOutlineRetiresOnCuePolicyEpochAndSequenceChanges) {
        for(int change=0;change<10;++change) {
            Frame frame;frame.Lip(8,true);auto cue=Acquire(frame);SubtitleBackingLipContinuity continuity;
            Assert::IsTrue(continuity.Consume(frame.Source(),cue.preview,cue.accepted,Identity(2),7,8).valid);
            auto preview=cue.preview;auto text=cue.accepted;auto id=Identity(3);
            uint64_t policy=7,epoch=8;
            if(change==0)++text.cue;
            if(change==1){text.signature[0]^=1;preview.current.text.signature=text.signature;}
            if(change==2)++id.sourceFormatGeneration;
            if(change==3)++id.viewportGeneration;
            if(change==4)++id.rendererGeneration;
            if(change==5)++id.analysisDomainKey;
            if(change==6){++policy;preview.policyGeneration=preview.current.policyGeneration=policy;}
            if(change==7){++epoch;preview.continuityGeneration=preview.current.continuityGeneration=epoch;}
            if(change==8)id=Identity(11);
            if(change==9)continuity.Reset();
            preview.current.identity=id;
            const auto proof=continuity.Consume(frame.Source(),preview,text,id,policy,epoch);
            Assert::IsTrue(proof.valid && !proof.revalidatedOutline,L"fresh proof may acquire, but old authority cannot cross a reset");
            if(change==9)Assert::IsFalse(proof.candidatePresent);
            else {
                Assert::IsTrue(proof.candidatePresent && !proof.candidateMatched);
                const uint32_t expectedMask=change==0?LipCandidateMismatchCue:
                    change==1?LipCandidateMismatchGlyphs:
                    change>=2 && change<=5?LipCandidateMismatchFrame:
                    change==6?LipCandidateMismatchPolicy:
                    change==7?LipCandidateMismatchContinuity:LipCandidateMismatchAge;
                Assert::IsTrue((proof.candidateMismatchMask&expectedMask)!=0);
            }
        }
    }
    TEST_METHOD(ExplicitBarBackingRetainsOriginalGlyphWidthAfterTextReduction) {
        const SubtitleBoxPadding padding{73,60,25};
        for(bool top:{false,true})for(int reduction:{0,50,75}) {
            auto p=LayoutPreview(top);SubtitleLayoutAnchor anchor;
            const auto base=anchor.Consume(Layout(p,reduction,padding,false),p.text,p,padding,15,false);
            Assert::IsTrue(base.valid && base.centeredGlyphMapping && base.extendToBar);
            const auto result=PreserveExtendedSubtitleBackingWidth(base,padding,true);
            AssertOnlyHorizontalDestination(base,result);
            Assert::IsTrue(result.destination.right-result.destination.left>=1112+2*padding.sides);
            Assert::IsTrue(result.destination.left<=base.destination.left && result.destination.right>=base.destination.right);
            const float left=result.glyphScale*result.content.left+result.glyphTranslateX;
            const float right=result.glyphScale*result.content.right+result.glyphTranslateX;
            Assert::IsTrue(result.destination.left<=left && result.destination.right>=right);
            Assert::AreEqual(1362,p.current.text.bounds.left);Assert::AreEqual(2474,p.current.text.bounds.right);
        }
    }
    TEST_METHOD(FloatSettingDoesNotBorrowForcedNativeCardExtension) {
        const SubtitleBoxPadding padding{73,60,25};
        for(bool top:{false,true})for(int reduction:{0,50,75}) {
            auto p=LayoutPreview(top);auto base=Layout(p,reduction,padding,true);
            Assert::IsTrue(base.valid);
            // Native backing may force extension even with float configured.
            base.extendToBar=true;base.pictureIntrusion=true;
            const auto result=PreserveExtendedSubtitleBackingWidth(base,padding,false);
            AssertGeometryExceptCleanup(base,result);Assert::IsTrue(Same(base.generatedCleanup,result.generatedCleanup));
            Assert::IsTrue(result.destination.right-result.destination.left==base.destination.right-base.destination.left);
        }
    }
    TEST_METHOD(BackingWidthDecorationRunsAfterStableAnchorWithoutEnteringItsCache) {
        const SubtitleBoxPadding padding{73,60,25};
        for(bool top:{false,true}) {
            SubtitleLayoutAnchor anchor;auto p=LayoutPreview(top);
            const auto first=anchor.Consume(Layout(p,75,padding,false),p.text,p,padding,15,false);
            const auto decorated=PreserveExtendedSubtitleBackingWidth(first,padding,true);
            Assert::IsTrue(decorated.destination.right-decorated.destination.left>first.destination.right-first.destination.left);
            p=LayoutPreview(top,2);
            const auto next=anchor.Consume(Layout(p,75,padding,false),p.text,p,padding,15,false);
            Assert::IsTrue(Same(first.destination,next.destination),L"Display-only widening must not mutate the stored glyph anchor.");
            const auto nextDecorated=PreserveExtendedSubtitleBackingWidth(next,padding,true);
            Assert::IsTrue(Same(decorated.destination,nextDecorated.destination));
            AssertOnlyHorizontalDestination(next,nextDecorated);
        }
    }
    TEST_METHOD(BackingWidthClampsToViewportAndNeverShrinksLargerCoverage) {
        auto p=LayoutPreview(false);const SubtitleBoxPadding padding{73,60,25};
        auto base=Layout(p,75,padding,false);Assert::IsTrue(base.valid);
        base.placementLimits.left=1600;base.placementLimits.right=2200;
        base.destination.left=1700;base.destination.right=2100;
        const auto clipped=PreserveExtendedSubtitleBackingWidth(base,padding,true);
        AssertOnlyHorizontalDestination(base,clipped);Assert::AreEqual(1600,clipped.destination.left);Assert::AreEqual(2200,clipped.destination.right);
        base=Layout(p,75,padding,false);base.destination.left=900;base.destination.right=2900;
        const auto larger=PreserveExtendedSubtitleBackingWidth(base,padding,true);
        Assert::IsTrue(Same(base.destination,larger.destination));AssertOnlyHorizontalDestination(base,larger);
    }
    TEST_METHOD(BackingWidthFallbackAndInvalidGeometryStayDisplayOnly) {
        auto p=LayoutPreview(false);const SubtitleBoxPadding padding{73,60,25};
        const auto valid=Layout(p,75,padding,false);
        auto fallback=valid;fallback.layoutContent={};
        const auto widened=PreserveExtendedSubtitleBackingWidth(fallback,padding,true);
        Assert::IsTrue(widened.destination.right-widened.destination.left>=fallback.content.right-fallback.content.left+146);
        AssertOnlyHorizontalDestination(fallback,widened);
        for(int fault=0;fault<5;++fault) {
            auto base=valid;
            if(fault==0)base.valid=false;if(fault==1)base.extendToBar=false;
            if(fault==2)base.centeredGlyphMapping=false;if(fault==3)base.placementLimits={};
            if(fault==4)base.layoutContent=base.content={};
            const auto result=PreserveExtendedSubtitleBackingWidth(base,padding,true);
            Assert::IsTrue(Same(base.destination,result.destination));AssertOnlyHorizontalDestination(base,result);
        }
    }
    TEST_METHOD(CurrentBarOnlyGlyphsProveFiniteNativeLipAcrossFormatsAndBothBars) {
        for(int scale:{1,6})for(auto format:{Format::P010,Format::P210,Format::DecodedDv,Format::Rgb})
            for(bool top:{false,true})for(int depth:{2,3,4}) {
                Frame frame(scale,format,top);const auto lip=frame.Lip(depth);
                const auto cue=Acquire(frame);const auto original=cue.preview.current.text;
                const auto originalInk=cue.preview.current.ink;
                const auto rawBefore=ExtractActivePictureEvidence(frame.Source());
                const auto proof=ProveCurrentSubtitleBackingLip(frame.Source(),cue.preview,cue.accepted,Identity(2),7,8);
                LogProof(proof,frame,"finite");
                Assert::IsTrue(proof.valid);Assert::IsTrue(Contains(proof.cleanup,lip));
                Assert::IsTrue(proof.samples>=size_t(lip.right-lip.left)*(lip.bottom-lip.top) && proof.samples<=65536);
                Assert::IsTrue(SameAnalysisFrameIdentity(proof.identity,Identity(2)));
                Assert::IsTrue(cue.preview.current.ink==originalInk);
                Assert::IsTrue(Same(original.bounds,cue.preview.current.text.bounds) &&
                    Same(original.sourcePanel,cue.preview.current.text.sourcePanel) &&
                    Same(original.provenSourcePanel,cue.preview.current.text.provenSourcePanel) &&
                    Same(original.capturePanel,cue.preview.current.text.capturePanel));
                Assert::IsTrue(original.signature==cue.preview.current.text.signature &&
                    original.anchorSignature==cue.preview.current.text.anchorSignature);
                for(int i=0;i<original.lineCount;++i) {
                    Assert::IsTrue(Same(original.lineBounds[i],cue.preview.current.text.lineBounds[i]));
                    Assert::IsTrue(original.lineSignatures[i]==cue.preview.current.text.lineSignatures[i]);
                }
                const auto rawAfter=ExtractActivePictureEvidence(frame.Source());
                Assert::IsTrue(rawBefore.classification==rawAfter.classification &&
                    rawBefore.proposedBounds.left==rawAfter.proposedBounds.left && rawBefore.proposedBounds.top==rawAfter.proposedBounds.top &&
                    rawBefore.proposedBounds.right==rawAfter.proposedBounds.right && rawBefore.proposedBounds.bottom==rawAfter.proposedBounds.bottom &&
                    rawBefore.trustedBounds.left==rawAfter.trustedBounds.left && rawBefore.trustedBounds.top==rawAfter.trustedBounds.top &&
                    rawBefore.trustedBounds.right==rawAfter.trustedBounds.right && rawBefore.trustedBounds.bottom==rawAfter.trustedBounds.bottom,
                    L"Cleanup proof grants no new glyph, capture, detector-card or AR authority.");
            }
    }
    TEST_METHOD(UhdThirtyPixelLipUsesDefaultBoundedBudgetAndExactDvUpperTenBits) {
        for(auto format:{Format::P010,Format::P210,Format::DecodedDv,Format::Rgb})for(bool top:{false,true}) {
            Frame frame(6,format,top);const auto lip=frame.Lip(30);const auto cue=Acquire(frame);
            AnalysisLumaSample sample;Assert::IsTrue(frame.Source().Sample((lip.left+lip.right)/2,top?lip.top:lip.bottom-1,sample));
            Assert::IsTrue(sample.luma==64,L"Decoded DV low twelve-bit residuals must not round up the analysis code.");
            const auto proof=ProveCurrentSubtitleBackingLip(frame.Source(),cue.preview,cue.accepted,Identity(2),7,8);
            LogProof(proof,frame,"UHD30");Assert::IsTrue(proof.valid && Contains(proof.cleanup,lip));
            Assert::IsTrue(proof.samples>32768 && proof.samples<=65536,L"The current native card needs the 65,536-read default, including every interior pixel.");
        }
    }
    TEST_METHOD(BlackFloorParityAndSingleNativeRowRemainConservative) {
        for(int floor:{0,1,64})for(auto format:{Format::P010,Format::P210,Format::DecodedDv})for(bool top:{false,true}) {
            Frame frame(1,format,top,floor);const auto lip=frame.Lip(3);const auto cue=Acquire(frame);
            const auto proof=ProveCurrentSubtitleBackingLip(frame.Source(),cue.preview,cue.accepted,Identity(2),7,8);
            LogProof(proof,frame,"black-floor");Assert::IsTrue(proof.valid && Contains(proof.cleanup,lip));
            Frame one(1,format,top,floor);one.Lip(1);const auto oneCue=Acquire(one);
            const auto unsupported=ProveCurrentSubtitleBackingLip(one.Source(),oneCue.preview,oneCue.accepted,Identity(2),7,8);
            Assert::IsFalse(unsupported.valid,L"A one-native-row object lacks independent side corroboration; leave it rather than erase uncertain picture.");
        }
    }
    TEST_METHOD(RoundedFiniteLipKeepsBoundedCornersAndNativeAntialiasing) {
        for(auto format:{Format::P010,Format::P210,Format::DecodedDv,Format::Rgb})for(bool top:{false,true}) {
            Frame frame(6,format,top);const auto lip=frame.Lip(30,true);
            // Neutral native edge antialiasing, two levels above the bar floor,
            // remains within the same exhaustively checked black component.
            for(int y=frame.pictureBottom-30;y<frame.pictureBottom;++y) {
                const int inset=(std::max)(0,12-(y-(frame.pictureBottom-30)));
                frame.Pixel(1344+inset,y,66);frame.Pixel(2495-inset,y,66);
            }
            const auto cue=Acquire(frame);
            const auto proof=ProveCurrentSubtitleBackingLip(frame.Source(),cue.preview,cue.accepted,Identity(2),7,8);
            LogProof(proof,frame,"rounded");Assert::IsTrue(proof.valid);
            Assert::IsTrue(Contains(lip,proof.cleanup) && Same(proof.cleanup,proof.blackInterior),L"Cleanup is limited to the exhaustively black rounded-body intersection.");
            Assert::IsTrue(proof.cleanup.left>=lip.left && proof.cleanup.right<=lip.right);
            AssertCurrentCleanupRows(proof,frame);
            const size_t commonArea=size_t(proof.cleanup.right-proof.cleanup.left)*size_t(proof.cleanup.bottom-proof.cleanup.top);
            Assert::IsTrue(CleanupArea(proof)>commonArea,L"The mask covers proved rounded shoulders beyond the legacy rectangle.");
            size_t liveCorners=0;
            for(int y=proof.measured.top;y<proof.measured.bottom;++y)
                for(int x=proof.measured.left;x<proof.measured.right;++x) {
                    AnalysisLumaSample value;Assert::IsTrue(frame.Source().Sample(x,y,value));
                    if(value.luma>frame.floor+4) {
                        ++liveCorners;Assert::IsFalse(InCleanupRows(proof,x,y),L"Rounded live-picture corners are never erased.");
                    }
                }
            Assert::IsTrue(liveCorners>0);
            const auto base=Geometry(cue);const auto applied=ApplyCurrentSubtitleBackingLip(base,proof,Identity(2),7,8);
            AssertGeometryExceptCleanup(base,applied);
            Assert::AreEqual(proof.cleanupRowCount,applied.generatedCleanupRowCount);
            Assert::IsTrue(Same(proof.measured,applied.generatedCleanupExclusion));
            for(unsigned i=0;i<proof.cleanupRowCount;++i)Assert::IsTrue(Same(proof.cleanupRows[i],applied.generatedCleanupRows[i]));
        }
    }
    TEST_METHOD(SingleUnsampledNativeHoleAndColoredInteriorCannotBecomeCleanup) {
        for(auto format:{Format::P010,Format::P210,Format::DecodedDv})for(bool top:{false,true})for(int fault=0;fault<3;++fault) {
            Frame frame(6,format,top);frame.Lip(30);
            // None of these native positions lies on the ordinary four-pixel
            // detector grid. A cleanup certificate must still inspect them.
            if(fault==0)frame.Pixel(1873,frame.pictureBottom-13,300);
            if(fault==1)frame.Pixel(1381,frame.pictureBottom-17,300);
            if(fault==2)frame.Chroma({1860,frame.pictureBottom-20,1880,frame.pictureBottom-10},420,610);
            const auto cue=Acquire(frame);
            const auto proof=ProveCurrentSubtitleBackingLip(frame.Source(),cue.preview,cue.accepted,Identity(2),7,8);
            LogProof(proof,frame,"native-hole-or-color");Assert::IsFalse(proof.valid);
        }
    }
    TEST_METHOD(UnboundedOneSidedAndIrregularDarkSceneryCannotBorrowGlyphOwnership) {
        for(bool top:{false,true})for(int fault=0;fault<6;++fault) {
            Frame frame(1,Format::P010,top);frame.Lip(4);
            if(fault==0)frame.Fill({200,frame.pictureBottom-4,416,frame.pictureBottom},64);
            if(fault==1)frame.Fill({224,frame.pictureBottom-4,440,frame.pictureBottom},64);
            if(fault==2)frame.Fill({224,frame.pictureBottom-30,416,frame.pictureBottom},64);
            // Scenery contact persists beyond the bounded collar; a short
            // attached shadow is covered by the positive collar regression.
            if(fault==3)frame.Fill({270,frame.pictureBottom-20,300,frame.pictureBottom-4},64);
            if(fault==4) {
                // An expanding coat/rock shoulder, not a bounded rounded card.
                frame.Fill({210,frame.pictureBottom-3,430,frame.pictureBottom-2},64);
            }
            if(fault==5) {
                // One flank has a black texture interruption beyond the run.
                frame.Pixel(222,frame.pictureBottom-2,64);
            }
            const auto cue=Acquire(frame);
            const auto proof=ProveCurrentSubtitleBackingLip(frame.Source(),cue.preview,cue.accepted,Identity(2),7,8);
            LogProof(proof,frame,"non-card-dark-scenery");Assert::IsFalse(proof.valid);
        }
        // An identically shaped, identically colored scene object cannot be
        // semantically distinguished by pixels alone; no such claim is made.
    }
    TEST_METHOD(MissingLipAndAllBlackPictureNeverManufactureAPlate) {
        for(bool top:{false,true}) {
            Frame frame(1,Format::P010,top);const auto cue=Acquire(frame);
            Assert::IsFalse(ProveCurrentSubtitleBackingLip(frame.Source(),cue.preview,cue.accepted,Identity(2),7,8).valid);
            frame.Fill({0,frame.pictureTop,640,frame.pictureBottom},64);
            const auto black=frame.Measure(3);const auto current=Resolve({black});
            Assert::IsFalse(ProveCurrentSubtitleBackingLip(frame.Source(),current,cue.accepted,Identity(3),7,8).valid);
        }
    }
    TEST_METHOD(CurrentStrongOwnedGlyphsAreRequiredWithoutFallbackToDisplayBounds) {
        Frame frame;frame.Lip(3);const auto good=Acquire(frame);
        for(int fault=0;fault<15;++fault) {
            auto cue=good;
            if(fault==0)cue.accepted.detected=false;if(fault==1)cue.accepted.held=true;
            if(fault==2)cue.accepted.workLimit=true;if(fault==3)cue.accepted.revised=true;
            if(fault==4)cue.accepted.observations=0;if(fault==5)cue.accepted.nearBarEligible=false;
            if(fault==6)cue.preview.current.text.detected=false;if(fault==7)cue.preview.current.text.workLimit=true;
            if(fault==8)cue.preview.current.text.nearBarEligibilityMeasured=false;
            if(fault==9)cue.preview.current.ink.reset();
            if(fault>=10) {
                auto ink=std::make_shared<SubtitleInkSnapshot>(*cue.preview.current.ink);
                if(fault==10)std::fill(ink->ownedInk.begin(),ink->ownedInk.end(),0);
                if(fault==11)ink->paletteValid=false;if(fault==12)ink->rawEvidenceComplete=false;
                if(fault==13)std::fill(ink->rawInk.begin(),ink->rawInk.end(),0);
                cue.preview.current.ink=ink;
            }
            if(fault==14)cue.accepted.cue=0;
            const auto proof=ProveCurrentSubtitleBackingLip(frame.Source(),cue.preview,cue.accepted,Identity(2),7,8);
            std::ostringstream message;message<<"owned fault="<<fault<<" reason="<<proof.reason;Logger::WriteMessage(message.str().c_str());
            Assert::IsFalse(proof.valid);
        }
    }
    TEST_METHOD(EveryIdentityAndPhysicalMeasurementBindingIsExactCurrent) {
        Frame frame;const auto lip=frame.Lip(3);const auto good=Acquire(frame);
        for(int fault=0;fault<30;++fault) {
            auto cue=good;auto expected=Identity(2);auto source=frame.Source();
            if(fault==0)++expected.acceptedSequence;if(fault==1)++expected.sourceFrameNumber;
            if(fault==2)++expected.captureTimestamp;if(fault==3)++expected.transportGeneration;
            if(fault==4)++expected.sourceFormatGeneration;if(fault==5)++expected.viewportGeneration;
            if(fault==6)++expected.rendererGeneration;if(fault==7)++expected.analysisDomainKey;
            if(fault==8)cue.preview.available=false;if(fault==9)cue.preview.current.analyzed=false;
            if(fault==10)cue.preview.current.discontinuity=true;if(fault==11)cue.preview.current.barEvidence.topRevalidatedNearby=true;
            if(fault==12)cue.preview.current.analysisRefresh=true;if(fault==13)cue.preview.current.cadenceSkipped=true;
            if(fault==14)cue.preview.current.glyphLocalTop=true;if(fault==15)cue.preview.current.glyphLocalBottom=true;
            if(fault==16)cue.preview.current.independentBarAnalysis=false;if(fault==17)cue.preview.current.barAuthority=false;
            if(fault==18)cue.preview.current.barTrackingAuthority=true;if(fault==19)cue.preview.current.currentAnchorUsesTrackedEdge=true;
            if(fault==20)cue.preview.current.barEvidence.available=false;if(fault==21)cue.preview.current.barEvidence.captionBackedBottom=true;
            if(fault==22)cue.preview.current.barEvidence.bottomRevalidatedAtReference=true;
            if(fault==23)cue.preview.current.barEvidence.bottomRevalidatedNearby=true;
            if(fault==24)++cue.preview.current.pictureBottom;if(fault==25)++cue.preview.current.width;
            if(fault==26)++source.generation;if(fault==27)source.dataBytes=1;if(fault==28)source.rowBytes=1;
            if(fault==29)cue.preview.current.identity.acceptedSequence=expected.acceptedSequence=0;
            const auto proof=ProveCurrentSubtitleBackingLip(source,cue.preview,cue.accepted,expected,7,8);
            std::ostringstream message;message<<"context fault="<<fault<<" reason="<<proof.reason;Logger::WriteMessage(message.str().c_str());
            const bool oppositeOnly=fault==11 || fault==14 || fault==16 || fault==18;
            if(oppositeOnly)Assert::IsTrue(proof.valid && Contains(lip,proof.cleanup),L"A fresh cue-side edge remains sufficient when only opposite/global tracking context is unavailable.");
            else Assert::IsFalse(proof.valid);
            if(fault==19)Assert::IsFalse(proof.pixelInspectionPerformed,L"A cue anchor that relies on a tracked edge cannot establish fresh backing cleanup.");
        }
        for(int fault=0;fault<4;++fault) {
            auto cue=good;
            if(fault==0)++cue.preview.policyGeneration;if(fault==1)++cue.preview.current.policyGeneration;
            if(fault==2)++cue.preview.continuityGeneration;if(fault==3)++cue.preview.current.continuityGeneration;
            Assert::IsFalse(ProveCurrentSubtitleBackingLip(frame.Source(),cue.preview,cue.accepted,Identity(2),7,8).valid);
        }
    }
    TEST_METHOD(MalformedOwnershipGridAndSourceRowsFailClosedWithinBudget) {
        Frame frame;frame.Lip(3);const auto good=Acquire(frame);
        for(int fault=0;fault<10;++fault) {
            auto cue=good;auto ink=std::make_shared<SubtitleInkSnapshot>(*cue.preview.current.ink);
            if(fault==0)ink->step=0;if(fault==1)ink->step=17;if(fault==2)++ink->width;
            if(fault==3)ink->sourceRows.clear();if(fault==4)ink->sourceRows[4]=ink->sourceRows[3];
            if(fault==5)std::swap(ink->sourceRows[3],ink->sourceRows[4]);
            if(fault==6)ink->sourceRows.back()=360;if(fault==7)ink->sourceRows.front()=-1;
            if(fault==8)ink->ownedInk.pop_back();if(fault==9)ink->rawInk.pop_back();cue.preview.current.ink=ink;
            const auto proof=ProveCurrentSubtitleBackingLip(frame.Source(),cue.preview,cue.accepted,Identity(2),7,8);
            Assert::IsFalse(proof.valid);Assert::IsTrue(proof.samples==0,
                L"Malformed grids must be rejected before any sampling; normal budget exhaustion cannot mask a missing guard.");
        }
    }
    TEST_METHOD(AllNativeProbeReadsRespectTheCallerWorkLimit) {
        Frame frame(6,Format::DecodedDv);frame.Lip(30);const auto cue=Acquire(frame);
        const auto full=ProveCurrentSubtitleBackingLip(frame.Source(),cue.preview,cue.accepted,Identity(2),7,8);
        LogProof(full,frame,"budget-baseline");Assert::IsTrue(full.valid && full.samples>32768);
        for(size_t cap:{size_t(0),size_t(1),size_t(32768),full.samples-1}) {
            const auto proof=ProveCurrentSubtitleBackingLip(frame.Source(),cue.preview,cue.accepted,Identity(2),7,8,cap);
            Assert::IsFalse(proof.valid);Assert::IsTrue(proof.samples<=cap);
        }
        const auto exact=ProveCurrentSubtitleBackingLip(frame.Source(),cue.preview,cue.accepted,Identity(2),7,8,full.samples);
        Assert::IsTrue(exact.valid);Assert::IsTrue(exact.samples==full.samples);
    }
    TEST_METHOD(CurrentRowMaskDerivationSharesTheExactNativeRevalidationBudget) {
        Frame frame(6,Format::DecodedDv);frame.Lip(30,true);auto cue=AcquireOnHeap(frame);
        const auto first=ProveCurrentSubtitleBackingLip(frame.Source(),cue->preview,cue->accepted,Identity(2),7,8);
        Assert::IsTrue(first.valid);
        auto observation=frame.Measure(3);auto preview=ResolveOnHeap(&observation,1);
        const auto text=cue->tracker.Consume(*preview);
        const auto full=ProveCurrentSubtitleBackingLip(frame.Source(),*preview,text,Identity(3),7,8,65536,&first);
        AssertCurrentCleanupRows(full,frame);
        Assert::IsTrue(full.revalidatedOutline && full.samples>32768 && full.samples<=65536);
        const auto shortBudget=ProveCurrentSubtitleBackingLip(frame.Source(),*preview,text,Identity(3),7,8,full.samples-1,&first);
        Assert::IsFalse(shortBudget.valid);Assert::AreEqual("lip-work-budget",shortBudget.reason);
        Assert::IsTrue(shortBudget.samples==full.samples-1);
        const auto exact=ProveCurrentSubtitleBackingLip(frame.Source(),*preview,text,Identity(3),7,8,full.samples,&first);
        Assert::IsTrue(exact.valid && exact.samples==full.samples);
        Assert::AreEqual(CleanupArea(full),CleanupArea(exact));
    }
    TEST_METHOD(LipApplyDecoratesOnlyFreshCleanupWithoutMutatingGeometryOrCaches) {
        for(bool top:{false,true}) {
            Frame frame(1,Format::P210,top);const auto lip=frame.Lip(3);const auto cue=Acquire(frame);
            const auto proof=ProveCurrentSubtitleBackingLip(frame.Source(),cue.preview,cue.accepted,Identity(2),7,8);
            Assert::IsTrue(proof.valid);
            SubtitleCutPastePresentation presentation;
            const auto base=presentation.Consume(cue.accepted,cue.preview,SubtitleBoxPadding{12,8,6},4);
            Assert::IsTrue(base.valid && !base.generatedCleanup.Valid());
            const auto result=ApplyCurrentSubtitleBackingLip(base,proof,Identity(2),7,8);
            AssertGeometryExceptCleanup(base,result);Assert::IsTrue(Contains(result.generatedCleanup,lip));
            Assert::IsFalse(base.generatedCleanup.Valid(),L"The cached normal-card descriptor must remain undecorated.");
            const auto cached=presentation.Consume(cue.accepted,cue.preview,SubtitleBoxPadding{12,8,6},4);
            Assert::IsFalse(cached.generatedCleanup.Valid());AssertGeometryExceptCleanup(base,cached);
        }
    }
    TEST_METHOD(LipApplyCannotReplaceExistingCleanupOrLeaveEitherCurrentPicture) {
        Frame frame;frame.Lip(3);const auto cue=Acquire(frame);
        const auto proof=ProveCurrentSubtitleBackingLip(frame.Source(),cue.preview,cue.accepted,Identity(2),7,8);
        const auto base=Geometry(cue);Assert::IsTrue(proof.valid);
        for(int fault=0;fault<11;++fault) {
            auto g=base;auto p=proof;auto expected=Identity(2);
            if(fault==0)g.generatedCleanup={10,280,20,296};if(fault==1)g.cleanupLimit={0,280,640,296};
            if(fault==2)g.valid=false;if(fault==3)--g.pictureBottom;if(fault==4)g.fromTopBar=!g.fromTopBar;
            if(fault==5)++expected.acceptedSequence;if(fault==6)++expected.analysisDomainKey;
            if(fault==7)p.valid=false;if(fault==8)p.cleanup.bottom=297;
            if(fault==9)++p.policyGeneration;if(fault==10)++p.continuityGeneration;
            const auto result=ApplyCurrentSubtitleBackingLip(g,p,expected,7,8);
            AssertGeometryExceptCleanup(g,result);Assert::IsTrue(Same(g.generatedCleanup,result.generatedCleanup));
        }
    }
    TEST_METHOD(LipApplyRejectsMalformedPerRowAuthorityWithoutUsingItsBoundingBox) {
        for(bool top:{false,true}) {
            Frame frame(2,Format::P210,top);frame.Lip(16,true);auto cue=AcquireOnHeap(frame);
            const auto proof=ProveCurrentSubtitleBackingLip(frame.Source(),cue->preview,cue->accepted,Identity(2),7,8);
            const auto base=Geometry(*cue);Assert::IsTrue(proof.valid);
            for(int fault=0;fault<10;++fault) {
                auto invalid=proof;
                if(fault==0)invalid.cleanupRowCount=0;
                if(fault==1)invalid.cleanupRowCount=129;
                if(fault==2)--invalid.bodyRowCount;
                if(fault==3)invalid.cleanupRows[1]=invalid.cleanupRows[0];
                if(fault==4)++invalid.cleanupRows[1].top;
                if(fault==5)--invalid.cleanupRows[0].left;
                if(fault==6)invalid.cleanupRows[0].right=invalid.blackInterior.right-1;
                if(fault==7)invalid.bodyRows[1].left=invalid.bodyRows[0].left-1;
                if(fault==8)++invalid.measured.bottom;
                if(fault==9)invalid.cleanupRows[0]=invalid.measured;
                const char* reason=nullptr;
                const auto rejected=ApplyCurrentSubtitleBackingLip(base,invalid,Identity(2),7,8,&reason);
                AssertGeometryExceptCleanup(base,rejected);
                Assert::IsFalse(rejected.generatedCleanup.Valid() || rejected.generatedCleanupExclusion.Valid());
                Assert::AreEqual(0u,rejected.generatedCleanupRowCount);
                Assert::IsTrue(reason && std::string(reason)!="lip-current-cleanup-applied");
            }
        }
    }
    TEST_METHOD(LipDisappearanceHasNoTimerCacheOrOldIdentityCleanup) {
        for(bool top:{false,true}) {
            Frame withLip(1,Format::P010,top);withLip.Lip(3);const auto cue=Acquire(withLip);
            const auto proof=ProveCurrentSubtitleBackingLip(withLip.Source(),cue.preview,cue.accepted,Identity(2),7,8);
            Assert::IsTrue(proof.valid);const auto base=Geometry(cue);
            Frame withoutLip(1,Format::P010,top);const auto observation=withoutLip.Measure(3);
            const auto current=Resolve({observation});
            const auto absent=ProveCurrentSubtitleBackingLip(withoutLip.Source(),current,cue.accepted,Identity(3),7,8);
            Assert::IsFalse(absent.valid);
            Assert::IsFalse(ApplyCurrentSubtitleBackingLip(base,absent,Identity(3),7,8).generatedCleanup.Valid());
            Assert::IsFalse(ApplyCurrentSubtitleBackingLip(base,proof,Identity(3),7,8).generatedCleanup.Valid(),
                L"Even an unchanged cue cannot reuse a prior source-frame cleanup certificate.");
        }
    }
    TEST_METHOD(PendingGuardRevalidatesCurrentGlyphClassesAndNeverCachesTheLip) {
        for(auto format:{Format::P010,Format::P210,Format::DecodedDv,Format::Rgb})for(bool top:{false,true}) {
            Frame frame(1,format,top);frame.Lip(3);const auto cue=AcquireOnHeap(frame);
            auto guard=std::make_unique<SubtitlePendingMeasurementGuard>();
            Assert::IsTrue(guard->RememberAccepted(cue->preview,cue->accepted,frame.Source(),41.708,250));
            auto pendingFor=[&](uint64_t sequence) {
                auto key=std::make_unique<SubtitleBoxObservation>(cue->preview.current);
                key->identity=Identity(sequence);key->analyzed=false;key->text={};key->ink.reset();
                return ResolveOnHeap(key.get(),1);
            };
            auto pending=pendingFor(3);
            Assert::IsTrue(guard->Resolve(*pending,frame.Source(),41.708,250));
            Assert::IsTrue(pending->current.pendingRefresh && !pending->current.analysisRefresh);
            auto tracker=std::make_unique<SubtitleBoxPresentation>(cue->tracker);tracker->RefreshReferencePixels(*pending,frame.Source());
            const auto accepted=tracker->Consume(*pending,250,41.708);
            Assert::IsTrue(accepted.detected && !accepted.held && accepted.observations>=3);
            Assert::IsTrue(SameFreshSubtitleGlyphs(accepted,pending->current.text,0));
            const auto repeated=tracker->Consume(*pending,250,41.708);
            Assert::AreEqual(accepted.observations,repeated.observations);
            const auto proof=ProveCurrentSubtitleBackingLip(frame.Source(),*pending,accepted,Identity(3),7,8);
            LogProof(proof,frame,"native-pending-guard");Assert::IsTrue(proof.valid);
            Assert::IsFalse(pending->current.subtitleArProof.accepted,L"Fresh cleanup revalidation is not an AR lease.");
            for(bool removeInk:{false,true}) {
                Frame changed=frame;
                // Unit-level malformed producer: the newly identified source
                // carries old pending mask metadata. Lip proof independently
                // checks both positive and negative current classifier cells.
                changed.Pixel(removeInk?240:243,frame.pictureBottom+6,removeInk?64:700);
                auto staleMask=std::make_unique<SubtitleBoxPreview>(*pending);staleMask->current.identity=Identity(4);
                const auto rejected=ProveCurrentSubtitleBackingLip(changed.Source(),*staleMask,cue->accepted,Identity(4),7,8);
                LogProof(rejected,changed,"changed-pending-glyph-class");Assert::IsFalse(rejected.valid);
                auto actual=pendingFor(4);auto independentGuard=std::make_unique<SubtitlePendingMeasurementGuard>(*guard);
                Assert::IsFalse(independentGuard->Resolve(*actual,changed.Source(),41.708,250),
                    L"The production pending guard also rejects the changed current glyph pixels.");
            }
            Frame noLip(1,format,top);auto next=pendingFor(4);
            Assert::IsTrue(guard->Resolve(*next,noLip.Source(),41.708,250),L"An unchanged bar-only glyph cue may remain pending after its picture-side lip disappears.");
            tracker->RefreshReferencePixels(*next,noLip.Source());
            const auto nextAccepted=tracker->Consume(*next,250,41.708);
            Assert::IsTrue(nextAccepted.detected && !nextAccepted.held);
            const auto absent=ProveCurrentSubtitleBackingLip(noLip.Source(),*next,nextAccepted,Identity(4),7,8);
            Assert::IsFalse(absent.valid);
            const auto base=Geometry(*cue);
            Assert::IsFalse(ApplyCurrentSubtitleBackingLip(base,absent,Identity(4),7,8).generatedCleanup.Valid());
            Assert::IsFalse(ApplyCurrentSubtitleBackingLip(base,proof,Identity(4),7,8).generatedCleanup.Valid());
        }
    }
    TEST_METHOD(FirstAcceptedConfirmedLookaheadCueCanRestoreItsCurrentBackingLip) {
        for(auto format:{Format::P010,Format::P210,Format::DecodedDv,Format::Rgb})for(bool top:{false,true}) {
            Frame frame(1,format,top);const auto lip=frame.Lip(3);
            const auto first=frame.Measure(1),second=frame.Measure(2);
            const auto preview=Resolve({first,second});
            Assert::IsTrue(preview.futureAvailable && preview.matchingFrames>=2 && preview.currentLinesConfirmed);
            SubtitleBoxPresentation tracker;
            const auto accepted=tracker.Consume(preview);
            Assert::IsTrue(accepted.detected && !accepted.held && accepted.cue!=0);
            Assert::AreEqual(uint32_t(1),accepted.observations,
                L"One accepted presentation can already contain independent current-plus-future confirmation.");
            const auto proof=ProveCurrentSubtitleBackingLip(frame.Source(),preview,accepted,Identity(1),7,8);
            LogProof(proof,frame,"first-confirmed-lookahead");
            Assert::IsTrue(proof.valid && Contains(proof.cleanup,lip));
            Acquired cue;cue.preview=preview;cue.accepted=accepted;
            const auto base=Geometry(cue);
            const auto repaired=ApplyCurrentSubtitleBackingLip(base,proof,Identity(1),7,8);
            AssertGeometryExceptCleanup(base,repaired);
            Assert::IsTrue(Contains(repaired.generatedCleanup,lip));
            Assert::IsFalse(first.text.sourcePanel.Valid() || first.text.provenSourcePanel.Valid() ||
                first.text.capturePanel.Valid(),
                L"First-frame repair must not manufacture detector card, capture, or retained AR ownership.");
        }
    }
    TEST_METHOD(FirstAcceptedNoFutureCueUsesExistingImmediateAdmissionWithoutAnotherVote) {
        for(auto format:{Format::P010,Format::P210,Format::DecodedDv,Format::Rgb})for(bool top:{false,true}) {
            Frame frame(1,format,top);const auto lip=frame.Lip(3);
            const auto current=frame.Measure(1);const auto preview=Resolve({current});
            Assert::IsTrue(preview.available && !preview.futureAvailable);
            SubtitleBoxPresentation tracker;
            const auto accepted=tracker.Consume(preview);
            Assert::IsTrue(accepted.detected && !accepted.held && accepted.cue!=0,
                L"The existing no-lookahead current-cue admission remains the subtitle owner.");
            Assert::AreEqual(uint32_t(1),accepted.observations);
            const auto proof=ProveCurrentSubtitleBackingLip(frame.Source(),preview,accepted,Identity(1),7,8);
            LogProof(proof,frame,"first-no-future");
            Assert::IsTrue(proof.valid && Contains(proof.cleanup,lip));
            const auto repeated=tracker.Consume(preview);
            Assert::AreEqual(accepted.observations,repeated.observations,
                L"Repeating one source must not supply a second observation to enable repair.");
            const auto repeatedProof=ProveCurrentSubtitleBackingLip(frame.Source(),preview,repeated,Identity(1),7,8);
            Assert::IsTrue(repeatedProof.valid && Same(proof.cleanup,repeatedProof.cleanup));
        }
    }
    TEST_METHOD(RejectedCurrentCueAndZeroObservationHandoffCannotAcquireCleanup) {
        for(auto format:{Format::P010,Format::P210,Format::DecodedDv,Format::Rgb})for(bool top:{false,true}) {
            Frame frame(1,format,top);frame.Lip(3);
            const auto current=frame.Measure(1);
            Frame unrelated=frame;
            unrelated.Fill({0,unrelated.pictureBottom,unrelated.width,unrelated.height},unrelated.floor);
            const auto next=unrelated.Measure(2);
            Assert::IsTrue(current.text.detected);Assert::IsFalse(next.text.detected);
            const auto preview=Resolve({current,next});
            Assert::IsTrue(preview.futureAvailable && preview.matchingFrames==1);
            SubtitleBoxPresentation tracker;
            const auto rejected=tracker.Consume(preview);
            Assert::IsFalse(rejected.detected,
                L"The lip's shape cannot overrule the tracker when an available unrelated next source rejects the cue.");
            Assert::IsFalse(ProveCurrentSubtitleBackingLip(frame.Source(),preview,rejected,Identity(1),7,8).valid);

            const auto matching=frame.Measure(2);const auto confirmed=Resolve({current,matching});
            SubtitleBoxPresentation acceptedTracker;
            auto provisional=acceptedTracker.Consume(confirmed);
            Assert::IsTrue(provisional.detected && provisional.observations==1);
            Assert::IsTrue(ProveCurrentSubtitleBackingLip(frame.Source(),confirmed,provisional,Identity(1),7,8).valid);
            provisional.observations=0;
            Assert::IsFalse(ProveCurrentSubtitleBackingLip(frame.Source(),confirmed,provisional,Identity(1),7,8).valid,
                L"An emitted observations-zero handoff remains presentation-only and cannot seed backing cleanup.");
        }
    }

    TEST_METHOD(CurrentVisibleLipSurvivesOnePixelMeasuredCueSideExpansion) {
        for(auto format:{Format::P010,Format::P210,Format::DecodedDv,Format::Rgb})for(bool top:{false,true}) {
            Frame frame(6,format,top);const auto strip=frame.Lip(30);auto cue=Acquire(frame);
            const auto geometry=Geometry(cue);SubtitleBackingLipContinuity continuity;
            for(uint64_t seq=2;seq<10;++seq) {
                auto preview=cue.preview;preview.current.identity=Identity(seq);
                const int drift=int(seq%2);
                if(top) {preview.current.pictureTop-=drift;preview.current.barEvidence.top-=drift;}
                else {preview.current.pictureBottom+=drift;preview.current.barEvidence.bottom+=drift;}
                if(drift) {
                    const auto raw=ProveCurrentSubtitleBackingLip(frame.Source(),preview,cue.accepted,Identity(seq),7,8);
                    Assert::IsFalse(raw.valid && ApplyCurrentSubtitleBackingLip(geometry,raw,Identity(seq),7,8).generatedCleanup.Valid(),
                        L"Unbound measured-edge probing reproduces the logged cleanup dropout");
                }
                const auto proof=continuity.Consume(frame.Source(),preview,cue.accepted,Identity(seq),7,8,65536,&geometry);
                LogProof(proof,frame,"one-pixel-visible-edge");
                Assert::IsTrue(proof.valid);Assert::AreEqual(drift!=0,proof.compositionEdgeClipped);
                Assert::IsTrue(seq==2 || proof.revalidatedOutline);
                Assert::IsTrue(proof.samples<=65536 && Same(proof.cleanup,strip));
                const auto output=ApplyCurrentSubtitleBackingLip(geometry,proof,Identity(seq),7,8);
                Assert::IsTrue(Same(output.generatedCleanup,strip));AssertGeometryExceptCleanup(geometry,output);
                Assert::IsFalse(geometry.generatedCleanup.Valid(),L"Current cleanup cannot enter the layout cache");
            }
        }
    }
    TEST_METHOD(VisibleEdgeClippingStillRequiresExactCurrentBodyPixels) {
        for(bool top:{false,true})for(bool removed:{false,true}) {
            Frame frame(6,Format::P210,top);frame.Lip(30);auto cue=Acquire(frame);
            const auto geometry=Geometry(cue);SubtitleBackingLipContinuity continuity;
            Assert::IsTrue(continuity.Consume(frame.Source(),cue.preview,cue.accepted,Identity(2),7,8,65536,&geometry).valid);
            if(removed)frame.Fill({220*6,frame.pictureBottom-30,420*6,frame.pictureBottom},300);
            else frame.Pixel(frame.width/2,frame.pictureBottom-10,700);
            auto preview=cue.preview;preview.current.identity=Identity(3);
            if(top) {--preview.current.pictureTop;--preview.current.barEvidence.top;}
            else {++preview.current.pictureBottom;++preview.current.barEvidence.bottom;}
            const auto rejected=continuity.Consume(frame.Source(),preview,cue.accepted,Identity(3),7,8,65536,&geometry);
            Assert::IsFalse(rejected.valid,L"One-pixel rebinding never holds stale or non-black cleanup");
            Assert::IsFalse(ApplyCurrentSubtitleBackingLip(geometry,rejected,Identity(3),7,8).generatedCleanup.Valid());
        }
    }
    TEST_METHOD(CurrentBackingUsesNativePixelsInsideBothWiderAndNarrowerDisplayWindows) {
        for(auto format:{Format::P010,Format::P210,Format::DecodedDv,Format::Rgb})for(bool top:{false,true}) {
            Frame frame(6,format,top);const auto strip=frame.Lip(30,true);const auto cue=Acquire(frame);
            const auto base=Geometry(cue);
            for(int delta:{-8,-2,0,2,8}) {
                auto geometry=base;geometry.pictureTop-=delta;geometry.pictureBottom+=delta;
                const auto proof=ProveCurrentSubtitleBackingLip(frame.Source(),cue.preview,cue.accepted,Identity(2),7,8,65536,nullptr,&geometry);
                LogProof(proof,frame,"current-visible-intersection");Assert::IsTrue(proof.valid);
                auto expected=strip;expected.left+=12;expected.right-=12;
                expected.top=(std::max)(expected.top,geometry.pictureTop);
                expected.bottom=(std::min)(expected.bottom,geometry.pictureBottom);
                Assert::IsTrue(Same(expected,proof.cleanup));
                const auto output=ApplyCurrentSubtitleBackingLip(geometry,proof,Identity(2),7,8);
                Assert::IsTrue(Same(expected,output.generatedCleanup));
                AssertGeometryExceptCleanup(geometry,output);
                for(int i=0;i<cue.accepted.lineCount;++i) {
                    const auto& glyph=cue.accepted.lineBounds[i];
                    Assert::IsTrue(top?expected.top>=glyph.bottom:expected.bottom<=glyph.top,
                        L"Glyph-free backing restoration cannot erase original subtitle glyphs");
                }
            }
        }
    }
    TEST_METHOD(OptionalNativeBenHurTransitionRowsKeepRoundedBackingCleanup) {
        char* value=nullptr;size_t size=0;_dupenv_s(&value,&size,"VP_BENHUR_TRANSITION_REPLAY");
        const std::string path=value?value:"";std::free(value);
        if(path.empty()) {Logger::WriteMessage("Ben-Hur transition replay not requested");return;}
        std::ifstream data(path,std::ios::binary),metadata(path+".txt");
        Assert::IsTrue(bool(data) && bool(metadata));
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(data)),{});
        AnalysisLumaSource source;int format=0,encoding=0,color=0,top=0,bottom=0,script=0,range=0;
        metadata>>source.width>>source.height>>source.rowBytes>>source.chromaRowBytes>>format>>encoding>>color>>top>>bottom>>script>>range;
        source.data=bytes.data();source.dataBytes=bytes.size();source.generation=2;
        source.format=static_cast<AnalysisLumaFormat>(format);source.encoding=static_cast<VideoFrameEncoding>(encoding);
        source.colorspace=static_cast<ColorSpace>(color);source.range=static_cast<AnalysisLumaRange>(range);
        Assert::IsTrue(source.IsValid());
        SubtitlePictureAuthority authority;
        authority.required=true;
        authority.bounds.left=0;authority.bounds.right=source.width;
        authority.bounds.top=top;authority.bounds.bottom=bottom;
        authority.bounds.rasterWidth=source.width;authority.bounds.rasterHeight=source.height;
        auto continuity=std::make_unique<SubtitleBackingLipContinuity>();
        for(uint64_t sequence:{2,3}) {
            auto scanner=std::make_unique<SubtitleBoxDetector>();scanner->SetNearBarDistance(20);
            authority.identity=Identity(sequence);
            auto observation=std::make_unique<SubtitleBoxObservation>(SubtitleBoxLookahead::Measure(
                *scanner,source,ExtractActivePictureEvidence(source),authority.identity,false,{},7,8,authority));
            auto preview=ResolveOnHeap(observation.get(),1);
            auto accepted=preview->current.text;accepted.cue=1;
            Assert::IsTrue(accepted.detected && preview->current.glyphLocalBottom);
            SubtitleCutPasteGeometry geometry;geometry.valid=true;
            geometry.pictureTop=top;geometry.pictureBottom=bottom;
            const auto proof=continuity->Consume(source,*preview,accepted,authority.identity,7,8,65536,&geometry);
            Logger::WriteMessage(proof.reason);
            Assert::IsTrue(proof.valid);
            Assert::AreEqual(1776,proof.pictureBottom);
            Assert::AreEqual(1746,proof.cleanup.top);
            Assert::AreEqual(30u,proof.cleanupRowCount);
            Assert::IsTrue(proof.revalidatedOutline==(sequence==3));
            for(unsigned i=0;i<proof.cleanupRowCount;++i) {
                const auto row=proof.cleanupRows[i];
                Assert::IsTrue(row.left>=1209 && row.right<=2631 && row.bottom<=1776);
            }
            const auto applied=ApplyCurrentSubtitleBackingLip(geometry,proof,authority.identity,7,8);
            Assert::AreEqual(30u,applied.generatedCleanupRowCount);
            AssertGeometryExceptCleanup(geometry,applied);
            if(sequence==3) {
                // Removing one picture flank's independent support must
                // block the clipped seam path even with the same glyphs.
                for(int y:{1774,1775}) {
                    const auto offset=size_t(y)*source.rowBytes;
                    std::fill(bytes.begin()+offset+size_t(2640)*2,
                        bytes.begin()+offset+size_t(source.width)*2,uint8_t(0));
                }
                const auto unsupported=ProveCurrentSubtitleBackingLip(
                    source,*preview,accepted,authority.identity,7,8,65536,nullptr,&geometry);
                Assert::IsFalse(unsupported.valid);
                Assert::AreEqual("lip-attachment-seam-unbounded",unsupported.reason);
            }
        }
    }
    TEST_METHOD(OptionalNativePausedBackingCaptureCleansGlyphFreePictureIntrusion) {
        char* value=nullptr;size_t size=0;_dupenv_s(&value,&size,"VP_SUBTITLE_BACKING_REPLAY_PATH");
        const std::string path=value?value:"";std::free(value);
        if(path.empty()) {Logger::WriteMessage("Paused backing replay not requested");return;}
        std::ifstream data(path,std::ios::binary),metadata(path+".txt");
        Assert::IsTrue(bool(data) && bool(metadata),L"Explicit native replay requires its capture and metadata");
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(data)),{});
        AnalysisLumaSource source;int format=0,encoding=0,color=0,top=0,bottom=0,script=0,range=0;
        metadata>>source.width>>source.height>>source.rowBytes>>source.chromaRowBytes>>format>>encoding>>color>>top>>bottom>>script>>range;
        source.data=bytes.data();source.dataBytes=bytes.size();source.generation=2;
        source.format=static_cast<AnalysisLumaFormat>(format);source.encoding=static_cast<VideoFrameEncoding>(encoding);
        source.colorspace=static_cast<ColorSpace>(color);source.range=static_cast<AnalysisLumaRange>(range);
        Assert::IsTrue(source.IsValid());Assert::AreEqual(3840,source.width);Assert::AreEqual(2160,source.height);
        const auto measure=[&](uint64_t seq) {SubtitleBoxDetector scanner;
            return SubtitleBoxLookahead::Measure(scanner,source,ExtractActivePictureEvidence(source),Identity(seq),false,{},7,8);};
        const auto first=measure(1),second=measure(2);Acquired cue;
        Assert::IsTrue(first.text.detected && second.text.detected && second.independentBarAnalysis);
        cue.tracker.Consume(Resolve({first,second}));cue.preview=Resolve({second});cue.accepted=cue.tracker.Consume(cue.preview);
        Assert::IsTrue(cue.accepted.detected && !cue.accepted.held);
        auto geometry=Geometry(cue);geometry.pictureTop=382;geometry.pictureBottom=1778;
        const auto proof=ProveCurrentSubtitleBackingLip(source,cue.preview,cue.accepted,Identity(2),7,8,65536,nullptr,&geometry);
        std::ostringstream report;report<<"paused native backing valid="<<proof.valid<<" reason="<<proof.reason
            <<" native="<<second.pictureTop<<":"<<second.pictureBottom<<" composed=382:1778 cleanup="
            <<proof.cleanup.left<<","<<proof.cleanup.top<<"-"<<proof.cleanup.right<<","<<proof.cleanup.bottom;
        Logger::WriteMessage(report.str().c_str());Assert::IsTrue(proof.valid);
        const SubtitleBoxRect outer{1492,1746,2348,1776};
        const SubtitleBoxRect common{1516,1746,2325,1776};
        Assert::IsTrue(Same(outer,proof.measured) && Same(common,proof.cleanup));
        const auto output=ApplyCurrentSubtitleBackingLip(geometry,proof,Identity(2),7,8);
        AssertGeometryExceptCleanup(geometry,output);
        Assert::IsTrue(Same(common,output.generatedCleanup));
        Assert::AreEqual(30u,output.generatedCleanupRowCount);
        // Independently read the neutral-black run on each archived HDMI row.
        // The common rectangle excludes shoulders; the row spans must cover them.
        for(unsigned i=0;i<output.generatedCleanupRowCount;++i) {
            const int y=outer.bottom-1-static_cast<int>(i);
            const auto black=[&](int x) {
                AnalysisLumaSample pixel;
                Assert::IsTrue(source.Sample(x,y,pixel));
                return pixel.luma<=4 && std::abs(int(pixel.chromaU)-512)<=32 &&
                    std::abs(int(pixel.chromaV)-512)<=32;
            };
            int left=1920,right=1920;
            while(left>0 && black(left-1))--left;
            while(right<source.width && black(right))++right;
            const SubtitleBoxRect expected{left,y,right,y+1};
            Assert::IsTrue(Same(expected,output.generatedCleanupRows[i]),L"Clean the exact backed span and preserve both exterior corners.");
        }
        for(int i=0;i<cue.accepted.lineCount;++i)Assert::IsTrue(proof.cleanup.bottom<=cue.accepted.lineBounds[i].top);
    }
    TEST_METHOD(VisibleLipProofRejectsInvalidGeometryAndWrongContext) {
        for(bool top:{false,true}) {
            Frame frame(6,Format::P210,top);frame.Lip(30);const auto cue=Acquire(frame);
            const auto base=Geometry(cue);
            for(int fault=0;fault<10;++fault) {
                auto geometry=base;auto id=Identity(2);uint64_t policy=7,epoch=8;
                if(fault==0)geometry.valid=false;
                if(fault==1)geometry.fromTopBar=!geometry.fromTopBar;
                if(fault==2) {geometry.pictureTop=frame.height-1;geometry.pictureBottom=frame.height;}
                if(fault==3) {geometry.pictureTop=0;geometry.pictureBottom=1;}
                if(fault==4)geometry.pictureTop=-1;
                if(fault==5)geometry.pictureBottom=frame.height+1;
                if(fault==6)geometry.pictureBottom=geometry.pictureTop;
                if(fault==7)++id.acceptedSequence;
                if(fault==8)++policy;if(fault==9)++epoch;
                const auto proof=ProveCurrentSubtitleBackingLip(frame.Source(),cue.preview,cue.accepted,id,policy,epoch,65536,nullptr,&geometry);
                Assert::IsFalse(proof.valid);
            }
        }
    }
    TEST_METHOD(LipApplyToleratesOnlyTheOppositePhysicalEdgeWhenCleanupFitsBothPictures) {
        for(auto format:{Format::P010,Format::P210,Format::DecodedDv,Format::Rgb})for(bool top:{false,true}) {
            Frame frame(6,format,top);const auto lip=frame.Lip(30);const auto cue=Acquire(frame);
            const auto proof=ProveCurrentSubtitleBackingLip(frame.Source(),cue.preview,cue.accepted,Identity(2),7,8);
            Assert::IsTrue(proof.valid);const auto base=Geometry(cue);
            for(int delta:{-1,1}) {
                auto g=base;
                if(top)g.pictureBottom+=delta;else g.pictureTop+=delta;
                const SubtitleBoxRect visible{0,g.pictureTop,frame.width,g.pictureBottom};
                const SubtitleBoxRect measured{0,proof.pictureTop,frame.width,proof.pictureBottom};
                Assert::IsTrue(Contains(visible,proof.cleanup) && Contains(measured,proof.cleanup));
                const auto result=ApplyCurrentSubtitleBackingLip(g,proof,Identity(2),7,8);
                std::ostringstream diagnostic;diagnostic<<"opposite-edge top="<<top<<" delta="<<delta
                    <<" source="<<g.pictureTop<<":"<<g.pictureBottom<<" proof="<<proof.pictureTop<<":"<<proof.pictureBottom;
                Logger::WriteMessage(diagnostic.str().c_str());
                Assert::IsTrue(Contains(result.generatedCleanup,lip),
                    L"One-pixel opposite-edge jitter cannot discard an exact-current lip attached to the unchanged cue-side physical plane.");
                AssertGeometryExceptCleanup(g,result);
                Assert::IsFalse(base.generatedCleanup.Valid());
            }
        }
    }
    TEST_METHOD(LipApplyStillRequiresCurrentCoverageIdentityAndPolicy) {
        for(bool top:{false,true}) {
            Frame frame(6,Format::P210,top);frame.Lip(30);const auto cue=Acquire(frame);
            const auto proof=ProveCurrentSubtitleBackingLip(frame.Source(),cue.preview,cue.accepted,Identity(2),7,8);
            Assert::IsTrue(proof.valid);const auto base=Geometry(cue);
            for(int fault=0;fault<9;++fault) {
                auto g=base;auto expected=Identity(2);uint64_t policy=7,continuity=8;
                // The unrelated edge mismatch is deliberately present in
                // every fault, so it cannot bypass the cue-side or epoch gates.
                if(top)--g.pictureBottom;else --g.pictureTop;
                if(fault==0) {if(top)++g.pictureTop;else --g.pictureBottom;}
                if(fault==1)g.pictureBottom=g.pictureTop;
                if(fault==2)++expected.acceptedSequence;
                if(fault==3)++expected.sourceFrameNumber;
                if(fault==4)++expected.captureTimestamp;
                if(fault==5)++expected.analysisDomainKey;
                if(fault==6)++policy;if(fault==7)++continuity;
                if(fault==8)g.fromTopBar=!g.fromTopBar;
                const auto result=ApplyCurrentSubtitleBackingLip(g,proof,expected,policy,continuity);
                std::ostringstream diagnostic;diagnostic<<"cue-side-binding top="<<top<<" fault="<<fault;
                Logger::WriteMessage(diagnostic.str().c_str());
                Assert::IsFalse(result.generatedCleanup.Valid());AssertGeometryExceptCleanup(g,result);
            }
        }
    }
    TEST_METHOD(LipApplyRejectsInvalidOrPartialPictureIntervalsAndPreservesExistingCleanup) {
        for(bool top:{false,true}) {
            Frame frame(6,Format::P210,top);frame.Lip(30);const auto cue=Acquire(frame);
            const auto proof=ProveCurrentSubtitleBackingLip(frame.Source(),cue.preview,cue.accepted,Identity(2),7,8);
            Assert::IsTrue(proof.valid);const auto base=Geometry(cue);
            for(int fault=0;fault<9;++fault) {
                auto g=base;auto p=proof;
                if(fault==0) {if(top)g.pictureBottom=frame.height+1;else g.pictureTop=-1;}
                if(fault==1) {if(top)g.pictureBottom=g.pictureTop;else g.pictureTop=g.pictureBottom;}
                if(fault==2) {if(top)g.pictureBottom=g.pictureTop-1;else g.pictureTop=g.pictureBottom+1;}
                if(fault==3) {
                    // Valid intervals with a positive intersection are still
                    // insufficient when they clip even one proved cleanup row.
                    if(top)g.pictureBottom=p.cleanup.bottom-1;else g.pictureTop=p.cleanup.top+1;
                    Assert::IsTrue(g.pictureTop<g.pictureBottom);
                }
                if(fault==4)g.generatedCleanup=p.cleanup;
                if(fault==5)g.generatedCleanup={10,500,20,510};
                if(fault==6)g.cleanupLimit={0,384,frame.width,1776};
                if(fault==7) {
                    // A cleanup rectangle outside its independently measured
                    // picture is not rescued by a larger composition interval.
                    if(top) {
                        p.pictureBottom=p.cleanup.bottom-1;g.pictureBottom=1776;
                    } else {
                        p.pictureTop=p.cleanup.top+1;g.pictureTop=384;
                    }
                }
                if(fault==8)p.cleanup={};
                const auto result=ApplyCurrentSubtitleBackingLip(g,p,Identity(2),7,8);
                std::ostringstream diagnostic;diagnostic<<"cleanup-interval top="<<top<<" fault="<<fault;
                Logger::WriteMessage(diagnostic.str().c_str());
                Assert::IsTrue(Same(g.generatedCleanup,result.generatedCleanup));AssertGeometryExceptCleanup(g,result);
            }
        }
    }
    static void PaintAttachmentSceneContact(Frame& frame,int contact,bool right,int rows=1) {
        const int edge=(right?416:224)*frame.scale;
        for(int row=0;row<rows;++row) {
            const int y=frame.pictureBottom-1-row;
            frame.Fill(right?SubtitleBoxRect{edge,y,edge+contact,y+1}:
                SubtitleBoxRect{edge-contact,y,edge,y+1},frame.floor);
            // A separated scene pixel breaks the three-pixel exterior flank.
            // Only depth one may corroborate and clip this physical seam.
            frame.Pixel(right?edge+contact+1:edge-contact-2,y,frame.floor);
        }
    }
    TEST_METHOD(ClosureAllowsBoundedOneToThreeNativePixelSceneShadowsWithoutErasingThem) {
        for(int scale:{1,6})for(auto format:{Format::P010,Format::P210,Format::DecodedDv,Format::Rgb})
            for(bool top:{false,true})for(int darkPixels:{1,2,3}) {
                Frame frame(scale,format,top);const int depth=scale==1?4:30;
                const auto lip=frame.Lip(depth);const int closureY=frame.pictureBottom-depth-1;
                const int left=250*scale+1;
                frame.Fill({left,closureY,left+darkPixels,closureY+1},frame.floor);
                const auto shadow=frame.Rect({left,closureY,left+darkPixels,closureY+1});
                const auto cue=Acquire(frame);
                const auto proof=ProveCurrentSubtitleBackingLip(frame.Source(),cue.preview,cue.accepted,Identity(2),7,8);
                LogProof(proof,frame,"tiny-outside-closure-shadow");Assert::IsTrue(proof.valid);
                Assert::IsTrue(Same(lip,proof.cleanup));Assert::IsFalse(Contains(proof.cleanup,shadow));
                Assert::IsTrue(proof.closureDark==unsigned(darkPixels) && proof.closureLongestDarkRun==unsigned(darkPixels));
                const auto repaired=ApplyCurrentSubtitleBackingLip(Geometry(cue),proof,Identity(2),7,8);
                Assert::IsTrue(Same(lip,repaired.generatedCleanup));
                Assert::IsFalse(Contains(repaired.generatedCleanup,shadow),L"Outside scene detail can corroborate closure without becoming owned cleanup.");
            }
    }
    TEST_METHOD(UhdDistributedClosureShadowsAndOneRowSceneContactKeepTheExactFiniteLip) {
        for(auto format:{Format::P010,Format::P210,Format::DecodedDv,Format::Rgb})for(bool top:{false,true}) {
            Frame frame(6,format,top);const auto lip=frame.Lip(30);PaintAttachmentSceneContact(frame,16,false);
            const int left=1344+6,width=1152-12,y=frame.pictureBottom-31;
            unsigned totalDark=0;
            for(int bin=0;bin<8;++bin) {
                const int begin=left+width*bin/8,end=left+width*(bin+1)/8;
                const int count=bin<7?9:12,x=begin+(end-begin)/3;
                frame.Fill({x,y,x+count,y+1},frame.floor);totalDark+=count;
            }
            Assert::AreEqual(unsigned(75),totalDark);
            const auto cue=Acquire(frame);
            const auto proof=ProveCurrentSubtitleBackingLip(frame.Source(),cue.preview,cue.accepted,Identity(2),7,8);
            LogProof(proof,frame,"6.6-percent-closure-plus-seam");Assert::IsTrue(proof.valid);
            Assert::IsTrue(proof.attachmentSeamClipped && Same(proof.measured,lip) && Same(proof.cleanup,lip));
            Assert::IsTrue(proof.closureSamples==1140 && proof.closureDark==75 && proof.closureLongestDarkRun==12);
            Assert::IsTrue(proof.cornerPixels==0,L"Unowned attachment contact must not be counted as an owned rounded corner.");
            const auto outside=frame.Rect({1328,frame.pictureBottom-1,1344,frame.pictureBottom});
            Assert::IsFalse(Contains(proof.cleanup,outside));
        }
    }
    TEST_METHOD(RoundedBackingAboveTextMayNarrowInsideLowerGlyphProjection) {
        for(bool top:{false,true}) {
            Frame frame(6,Format::P010,top);auto cue=Acquire(frame);
            int glyphRight=0;
            for(int i=0;i<cue.accepted.lineCount;++i)glyphRight=(std::max)(glyphRight,cue.accepted.lineBounds[i].right);
            const int right=glyphRight+12,edge=frame.pictureBottom-30;
            frame.Fill({1344,edge,right,frame.pictureBottom},frame.floor);
            // The top three rounded rows step inward, entirely ABOVE glyphs.
            for(int row=0;row<3;++row)
                frame.Fill({right-(3-row)*8,edge+row,right,edge+row+1},300);
            cue=Acquire(frame);
            const auto proof=ProveCurrentSubtitleBackingLip(frame.Source(),cue.preview,cue.accepted,Identity(2),7,8);
            LogProof(proof,frame,"rounded-glyph-projection");Assert::IsTrue(proof.valid);
            Assert::AreEqual(right,proof.measured.right);
            Assert::AreEqual(size_t(48),proof.cornerPixels);
        }
    }
    TEST_METHOD(BoundedPictureCollarProvesBackingWithoutErasingAttachedSceneShadow) {
        for(bool top:{false,true})for(auto format:{Format::P010,Format::P210,Format::DecodedDv,Format::Rgb}) {
            Frame frame(6,format,top);const auto lip=frame.Lip(30);
            const int edge=frame.pictureBottom-31;
            // Wider than the old 32-pixel run limit, and directly attached.
            frame.Fill({1500,edge-3,1636,edge+1},frame.floor);
            const auto cue=Acquire(frame);SubtitleBackingLipContinuity continuity;
            const auto proof=continuity.Consume(frame.Source(),cue.preview,cue.accepted,Identity(2),7,8);
            LogProof(proof,frame,"bounded-shadow-collar");Assert::IsTrue(proof.valid);
            Assert::IsTrue(Same(lip,proof.cleanup));
            const auto next=Resolve({frame.Measure(3)});const auto text=cue.accepted;
            const auto rechecked=continuity.Consume(frame.Source(),next,text,Identity(3),7,8);
            Assert::IsTrue(rechecked.valid && rechecked.revalidatedOutline);
            Assert::IsTrue(Same(lip,rechecked.cleanup));
            const auto applied=ApplyCurrentSubtitleBackingLip(Geometry(cue),proof,Identity(2),7,8);
            Assert::IsTrue(Same(lip,applied.generatedCleanup));
            // The collar remains outside removal, even when it contains black.
            const auto shadow=frame.Rect({1500,edge-3,1636,edge+1});
            Assert::IsFalse(Contains(applied.generatedCleanup,shadow));
            const auto capped=ProveCurrentSubtitleBackingLip(frame.Source(),cue.preview,cue.accepted,Identity(2),7,8,proof.samples-1);
            Assert::IsFalse(capped.valid);Assert::IsTrue(capped.samples<=proof.samples-1);
        }
    }
    TEST_METHOD(ClosureRejectsLocalizedUnboundedOrExcessiveShadowsAndAFalseBodyClosure) {
        for(int scale:{1,6})for(auto format:{Format::P010,Format::P210,Format::DecodedDv,Format::Rgb})
            for(bool top:{false,true})for(int fault=0;fault<5;++fault) {
                Frame frame(scale,format,top);const int depth=scale==1?4:30;
                frame.Lip(depth);const int left=224*scale+6,width=192*scale-12,y=frame.pictureBottom-depth-1;
                const int binOne=left+width/8;
                if(fault==0) {
                    // Less than ten percent globally, but more than one third
                    // of a single bin; each separate run remains short.
                    const int runs=scale==1?3:6,length=scale==1?3:10,gap=scale==1?2:4;
                    for(int i=0;i<runs;++i) {
                        const int x=binOne+2+i*(length+gap);frame.Fill({x,y-32,x+length,y+1},frame.floor);
                    }
                }
                if(fault==1)frame.Fill({left,y-32,left+1,y+1},frame.floor); // Not bright-bounded at the closure edge.
                if(fault==2) {
                    const int length=scale==1?6:32;
                    frame.Fill({binOne+2,y-32,binOne+2+length,y+1},frame.floor);
                }
                if(fault==3)frame.Pixel(320*scale,frame.pictureBottom-(scale==1?2:16),300);
                if(fault==4)for(int bin=0;bin<8;++bin) {
                    const int begin=left+width*bin/8,end=left+width*(bin+1)/8;
                    const int length=scale==1?3:16,x=begin+(end-begin)/3;
                    frame.Fill({x,y-32,x+length,y+1},frame.floor);
                }
                const auto cue=Acquire(frame);
                const auto proof=ProveCurrentSubtitleBackingLip(frame.Source(),cue.preview,cue.accepted,Identity(2),7,8);
                std::ostringstream diagnostic;diagnostic<<"closure-negative scale="<<scale<<" top="<<top<<" fault="<<fault
                    <<" reason="<<proof.reason<<" dark="<<proof.closureDark<<" samples="<<proof.closureSamples;
                Logger::WriteMessage(diagnostic.str().c_str());Assert::IsFalse(proof.valid);
            }
    }
    TEST_METHOD(FirstAttachmentSeamUsesDepthOneBoundsAndNeverErasesItsSceneContact) {
        for(int scale:{1,6})for(auto format:{Format::P010,Format::P210,Format::DecodedDv,Format::Rgb})
            for(bool top:{false,true})for(bool right:{false,true}) {
                Frame frame(scale,format,top);const int depth=scale==1?4:30,contact=scale==1?2:16;
                const auto lip=frame.Lip(depth);PaintAttachmentSceneContact(frame,contact,right);
                const auto cue=Acquire(frame);
                const auto proof=ProveCurrentSubtitleBackingLip(frame.Source(),cue.preview,cue.accepted,Identity(2),7,8);
                LogProof(proof,frame,"bounded-first-native-seam");Assert::IsTrue(proof.valid);
                Assert::IsTrue(proof.attachmentSeamClipped && Same(proof.measured,lip) && Same(proof.cleanup,lip));
                Assert::IsTrue(Same(proof.blackInterior,lip) && proof.cornerPixels==0);
                const int edge=(right?416:224)*scale;
                const auto contactBounds=frame.Rect(right?
                    SubtitleBoxRect{edge,frame.pictureBottom-1,edge+contact,frame.pictureBottom}:
                    SubtitleBoxRect{edge-contact,frame.pictureBottom-1,edge,frame.pictureBottom});
                Assert::IsFalse(Contains(proof.cleanup,contactBounds));
                const auto base=Geometry(cue),result=ApplyCurrentSubtitleBackingLip(base,proof,Identity(2),7,8);
                AssertGeometryExceptCleanup(base,result);Assert::IsTrue(Same(result.generatedCleanup,lip));
                Assert::IsFalse(Contains(result.generatedCleanup,contactBounds));
            }
    }
    TEST_METHOD(AttachmentSeamRejectsLaterContactInsufficientBodyAndUnboundedOrDamagedRetainedPixels) {
        for(auto format:{Format::P010,Format::P210,Format::DecodedDv,Format::Rgb})for(bool top:{false,true})
            for(int fault=0;fault<6;++fault) {
                if(fault==5 && format==Format::Rgb)continue; // Planar UV-only contamination is tested independently of luma.
                Frame frame(6,format,top);frame.Lip(fault==1?2:30);
                PaintAttachmentSceneContact(frame,fault==2?32:16,false,fault==0?2:1);
                if(fault==3) {
                    // Rebuild a seam with no broad first-row run; a wider
                    // depth-one span cannot be claimed from the old row.
                    frame.Fill({1328,frame.pictureBottom-1,1344,frame.pictureBottom},300);
                    frame.Fill({1336,frame.pictureBottom-2,1344,frame.pictureBottom-1},frame.floor);
                    frame.Pixel(1342,frame.pictureBottom-1,frame.floor);
                }
                if(fault==4)frame.Pixel(1918,frame.pictureBottom-1,300);
                if(fault==5)frame.Chroma({1918,frame.pictureBottom-1,1920,frame.pictureBottom},420,610);
                const auto cue=Acquire(frame);
                const auto proof=ProveCurrentSubtitleBackingLip(frame.Source(),cue.preview,cue.accepted,Identity(2),7,8);
                std::ostringstream diagnostic;diagnostic<<"seam-negative format="<<int(format)<<" top="<<top<<" fault="<<fault
                    <<" reason="<<proof.reason<<" samples="<<proof.samples;
                Logger::WriteMessage(diagnostic.str().c_str());Assert::IsFalse(proof.valid);
            }
    }
    TEST_METHOD(ClosureAndAttachmentRechecksRemainInsideTheExactCallerBudget) {
        for(bool top:{false,true}) {
            Frame frame(6,Format::DecodedDv,top);const auto lip=frame.Lip(30);PaintAttachmentSceneContact(frame,16,false);
            const int left=1350,width=1140,y=frame.pictureBottom-31;
            for(int bin=0;bin<8;++bin) {
                const int begin=left+width*bin/8,end=left+width*(bin+1)/8;
                const int length=bin<7?9:12,x=begin+(end-begin)/3;frame.Fill({x,y,x+length,y+1},frame.floor);
            }
            const auto cue=Acquire(frame);
            const auto full=ProveCurrentSubtitleBackingLip(frame.Source(),cue.preview,cue.accepted,Identity(2),7,8);
            Assert::IsTrue(full.valid && Same(full.cleanup,lip) && full.attachmentSeamClipped);
            Assert::IsTrue(full.samples>32768 && full.samples<=65536);
            for(size_t cap:{size_t(1),size_t(1500),size_t(2500),full.samples-1}) {
                const auto limited=ProveCurrentSubtitleBackingLip(frame.Source(),cue.preview,cue.accepted,Identity(2),7,8,cap);
                Assert::IsFalse(limited.valid);Assert::IsTrue(limited.samples<=cap);
                Assert::IsTrue(std::string(limited.reason)=="lip-work-budget");
            }
            const auto exact=ProveCurrentSubtitleBackingLip(frame.Source(),cue.preview,cue.accepted,Identity(2),7,8,full.samples);
            Assert::IsTrue(exact.valid && exact.samples==full.samples && Same(exact.cleanup,lip));
        }
    }
};
}
