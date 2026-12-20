#include "pch.h"
#include "CppUnitTest.h"
#include <SubtitleBoxLookahead.h>
#include <ActivePictureDecisionTimeline.h>
#include <SubtitleCutPaste.h>
#include <SubtitleBackingPresentation.h>
#include <SubtitleBackingLip.h>
#include <SubtitleMeasurementWorker.h>
#include <SubtitleCueContinuation.h>
#include <vprenderer/SubtitleAspectRetention.h>
#include <vprenderer/SubtitleBarRecovery.h>
#include <vprenderer/AlphaQueuePolicy.h>
#include <future>
#include <memory>
#include <atomic>
#include <fstream>
#include <chrono>
#include <algorithm>
#include <cmath>
#define _SILENCE_EXPERIMENTAL_FILESYSTEM_DEPRECATION_WARNING
#include <experimental/filesystem>
#include <iterator>
#include <utility>
#include <cstring>
#include <vector>
#include <string>
using namespace Microsoft::VisualStudio::CppUnitTestFramework;

namespace Tests {
TEST_CLASS(SubtitleBoxLookaheadTests) {
    static ActivePictureFrameIdentity Identity(uint64_t sequence) {
        return {1,sequence,sequence,sequence*1000,2,3,4};
    }
    static SubtitleBoxObservation Cue(uint64_t sequence, bool twoLines=false) {
        SubtitleBoxObservation o;
        o.identity=Identity(sequence); o.analyzed=o.barAuthority=true;
        o.width=640; o.height=360; o.pictureTop=45; o.pictureBottom=315;
        o.text.detected=true; o.text.lineCount=twoLines?2:1;
        o.text.bounds={196,314,444,twoLines?352:336};
        o.text.lineBounds[0]={200,318,440,332};
        o.text.lineSignatures[0].fill(0x55);
        if(twoLines) {
            o.text.lineBounds[1]={240,338,400,348};
            o.text.lineSignatures[1].fill(0x33);
        }
        // Handcrafted grouping fixtures represent two physically present rows,
        // with the optional companion sometimes missed by segmentation.
        auto ink=std::make_shared<SubtitleInkSnapshot>();
        ink->width=640;ink->height=360;ink->step=1;ink->sourceRows.resize(360);
        ink->rawInk.resize((640*360+63)/64);ink->ownedInk.resize(ink->rawInk.size());
        for(int y=0;y<360;++y)ink->sourceRows[y]=y;
        const SubtitleBoxRect rows[2]={{200,318,440,332},{240,338,400,348}};
        for(int line=0;line<2;++line)for(int y=rows[line].top;y<rows[line].bottom;++y)
            for(int x=rows[line].left;x<rows[line].right;++x)if((x-rows[line].left)%9<5) {
                const size_t pixel=size_t(y)*640+x;
                ink->rawInk[pixel/64]|=uint64_t{1}<<(pixel%64);
                if(line==0 || twoLines)ink->ownedInk[pixel/64]|=uint64_t{1}<<(pixel%64);
            }
        o.ink=ink;
        return o;
    }
    static SubtitleBoxObservation CompleteBackedCue(uint64_t sequence) {
        auto cue=Cue(sequence,true);
        auto ink=std::make_shared<SubtitleInkSnapshot>(*cue.ink);
        ink->rawEvidenceComplete=true;
        ink->blackBacking.resize(ink->rawInk.size());
        for(size_t i=0;i<ink->rawInk.size();++i)ink->blackBacking[i]=~ink->rawInk[i];
        cue.ink=ink;return cue;
    }
    static SubtitleBoxObservation NearCardThreeRows(uint64_t sequence,bool top) {
        auto cue=Cue(sequence);cue.nearBarDistance=20;cue.text.lineCount=3;
        cue.text.nearBarEligibilityMeasured=cue.text.nearBarEligible=true;
        cue.text.capturePanelMeasured=true;
        auto ink=std::make_shared<SubtitleInkSnapshot>(*cue.ink);
        ink->rawEvidenceComplete=true;
        std::fill(ink->rawInk.begin(),ink->rawInk.end(),0);
        std::fill(ink->ownedInk.begin(),ink->ownedInk.end(),0);
        ink->blackBacking.assign(ink->rawInk.size(),~uint64_t(0));
        for(int line=0;line<3;++line) {
            const int y=top?50+line*16:264+line*16;
            const SubtitleBoxRect row{200,y,440,y+14};
            cue.text.lineBounds[line]=row;cue.text.lineSignatures[line].fill(0x55);
            for(int yy=row.top;yy<row.bottom;++yy)for(int x=row.left;x<row.right;++x)
                if((x-row.left)%9<5) {
                    const size_t b=size_t(yy)*640+x;const uint64_t bit=uint64_t(1)<<(b%64);
                    ink->rawInk[b/64]|=bit;ink->ownedInk[b/64]|=bit;ink->blackBacking[b/64]&=~bit;
                }
        }
        cue.text.bounds={196,cue.text.lineBounds[0].top-4,444,cue.text.lineBounds[2].bottom+4};
        cue.text.sourcePanel=cue.text.capturePanel=cue.text.bounds;
        for(int line=0;line<3;++line)
            cue.text.linePanels[line]=cue.text.lineCapturePanels[line]=cue.text.capturePanel;
        cue.ink=ink;return cue;
    }
    static SubtitleBoxObservation LowerOnlyCue(uint64_t sequence) {
        auto o=Cue(sequence,false);
        o.text.bounds={240,338,400,348};
        o.text.lineBounds[0]={240,338,400,348};
        o.text.lineSignatures[0].fill(0x33);
        return o;
    }
    static void AddNewGlyph(SubtitleInkSnapshot& ink,int left,int top,bool hShape=false) {
        for(int y=0;y<14;++y)for(int x=0;x<8;++x) {
            const bool pixel=hShape ? (x<2 || x>=6 || (y>=6 && y<=7)) :
                (x<2 || x>=6 || y<2 || y>=12);
            if(!pixel)continue;
            const size_t p=size_t(top+y)*ink.width+left+x;
            ink.rawInk[p/64]|=uint64_t{1}<<(p%64);
        }
    }
    static SubtitleBoxPreview Resolve(std::initializer_list<SubtitleBoxObservation> frames) {
        return SubtitleBoxLookahead::Resolve(frames.begin(),frames.size(),7,8);
    }
    // Large fixture sequences must not accumulate by-value preview/list
    // temporaries in their caller's one-megabyte test-runner stack frame.
    __declspec(noinline) static SubtitleBoxResult ConsumeOnHeap(SubtitleBoxPresentation& tracker,
        std::initializer_list<const SubtitleBoxObservation*> frames) {
        auto observations=std::make_unique<std::vector<SubtitleBoxObservation>>();
        observations->reserve(frames.size());
        for(const auto* frame:frames)observations->push_back(*frame);
        auto preview=std::make_unique<SubtitleBoxPreview>();
        *preview=SubtitleBoxLookahead::Resolve(observations->data(),observations->size(),7,8);
        return tracker.Consume(*preview);
    }
    static SubtitleBoxPreview ConfirmedPreview(const SubtitleBoxObservation& current) {
        auto b=current,c=current,d=current;
        b.identity=Identity(current.identity.acceptedSequence+1);
        c.identity=Identity(current.identity.acceptedSequence+2);
        d.identity=Identity(current.identity.acceptedSequence+3);
        return Resolve({current,b,c,d});
    }
    static void Fill(std::vector<uint16_t>& f,int left,int top,int right,int bottom,int code) {
        for(int y=top;y<bottom;++y) for(int x=left;x<right;++x) f[y*640+x]=uint16_t(code<<6);
    }
    static void Text(std::vector<uint16_t>& f,int left,int top,int count,bool changed=false) {
        // Supported subtitles have opaque cards, including between words.
        Fill(f,(std::max)(0,left-4),(std::max)(0,top-4),
            (std::min)(640,left+13*(count-1)+12),(std::min)(360,top+18),64);
        for(int n=0;n<count;++n) {
            const int x=left+13*n;
            Fill(f,x-1,top-1,x+9,top+15,64);
            if(!changed) {
                Fill(f,x,top,x+8,top+14,700); Fill(f,x+2,top+2,x+6,top+12,64);
            } else {
                Fill(f,x,top,x+2,top+14,700); Fill(f,x+6,top,x+8,top+14,700);
                Fill(f,x+2,top+6,x+6,top+8,700);
            }
        }
    }
    static void ArabicTextLine(std::vector<uint16_t>& f,int left,int top,int width,int height) {
        Fill(f,left-8,top-4,left+width+8,top+height+4,64);
        const int joinY=top+height*2/3;
        Fill(f,left,joinY,left+width,joinY+3,700);
        for(int x=left+7;x<left+width-5;x+=20) {
            Fill(f,x,top+2,x+3,top+height-3,700);
            Fill(f,x+8,top+4,x+11,top+height-1,700);
        }
        Fill(f,left+2,top+height/2,left+5,top+height-2,700);
        Fill(f,left+width-5,top+3,left+width-2,top+height/2,700);
        for(int x=left+12;x<left+width-5;x+=31)Fill(f,x,top,x+2,top+2,700);
    }
    static void MirrorLumaRows(std::vector<uint16_t>& f) {
        const std::vector<uint16_t> original(f.begin(),f.begin()+640*360);
        for(int y=0;y<360;++y)std::copy_n(original.begin()+size_t(359-y)*640,640,f.begin()+size_t(y)*640);
    }
    static void LocalBacking(std::vector<uint16_t>& f,int plane) {
        Fill(f,140,(std::max)(0,plane-32),500,(std::min)(360,plane+32),64);
    }
    static std::vector<uint16_t> Pixels(bool full=false) {
        std::vector<uint16_t> f(640*360*3/2,uint16_t(512<<6));
        Fill(f,0,0,640,360,64); Fill(f,0,full?0:45,640,full?360:315,300); return f;
    }
    static std::vector<uint16_t> BarredPixels(int top,int bottom) {
        auto f=Pixels(true);
        Fill(f,0,0,640,top,64);Fill(f,0,bottom,640,360,64);
        return f;
    }
    static AnalysisLumaSource Source(std::vector<uint16_t>& pixels) {
        AnalysisLumaSource source;
        source.data=reinterpret_cast<const uint8_t*>(pixels.data());source.dataBytes=pixels.size()*2;
        source.width=640;source.height=360;source.rowBytes=source.chromaRowBytes=1280;
        source.format=AnalysisLumaFormat::P010;source.generation=2;
        return source;
    }
    static SubtitleBoxObservation Measure(std::vector<uint16_t>& pixels,uint64_t sequence) {
        const auto source=Source(pixels);
        SubtitleBoxDetector scanner;
        return SubtitleBoxLookahead::Measure(scanner,source,ExtractActivePictureEvidence(source),Identity(sequence),false);
    }
    static std::vector<uint16_t> WeakBottomPixels(bool glyphs=true) {
        auto pixels=Pixels();Fill(pixels,0,0,640,360,64);
        // Keep independently strong top geometry, but only sixteen scattered
        // bright columns reveal the established bottom edge in the dark scene.
        Fill(pixels,0,45,640,100,300);
        for(int i=4;i<128;i+=8) {
            const int x=(640*(4*128+96*(2*i+1)))/(200*128);
            Fill(pixels,x,300,x+1,315,90);
        }
        if(glyphs)Text(pixels,240,310,12);
        return pixels;
    }
    static SubtitleBoxObservation MeasureWithBar(std::vector<uint16_t>& pixels,uint64_t sequence,
        const SubtitleBarTrackingReference& reference,uint64_t policy=0,uint64_t continuity=0) {
        const auto source=Source(pixels);SubtitleBoxDetector scanner;
        return SubtitleBoxLookahead::Measure(scanner,source,ExtractActivePictureEvidence(source),
            Identity(sequence),false,reference,policy,continuity);
    }
    static SubtitleBoxObservation MeasureShared(std::vector<uint16_t>& pixels,uint64_t sequence,
        const ActivePictureBounds& bounds,uint64_t policy=7,uint64_t continuity=9) {
        const auto identity=Identity(sequence);const auto source=Source(pixels);
        SubtitlePictureAuthority shared;shared.required=true;shared.identity=identity;shared.bounds=bounds;
        SubtitleBoxDetector scanner;scanner.SetNearBarDistance(20);
        // A valid shared native rectangle already owns geometry. Supplying no
        // raw band evidence makes accidental physical-bar probing visible.
        return SubtitleBoxLookahead::Measure(scanner,source,{},identity,false,{},
            policy,continuity,shared);
    }
    static std::wstring SharedMeasurementDiagnostics(const SubtitleBoxObservation& observation) {
        const auto widen=[](const char* value) {
            std::wstring result;
            if(value)for(;*value;++value)result.push_back(static_cast<wchar_t>(*value));
            return result;
        };
        return L" detected="+std::to_wstring(observation.text.detected)+
            L" workLimit="+std::to_wstring(observation.text.workLimit)+
            L" textReason="+widen(observation.text.diagnosticReason)+
            L" sharedProbeAttempted="+std::to_wstring(observation.sharedProbeAttempted)+
            L" sharedProbeDetected="+std::to_wstring(observation.sharedProbeDetected)+
            L" sharedProbeWorkLimit="+std::to_wstring(observation.sharedProbeWorkLimit)+
            L" sharedProbeReason="+widen(observation.sharedProbeReason)+
            L" glyphLocalProofReason="+widen(observation.glyphLocalProofReason)+
            L" localTop="+std::to_wstring(observation.glyphLocalTop)+
            L" localBottom="+std::to_wstring(observation.glyphLocalBottom)+
            L" mismatch="+std::to_wstring(observation.glyphLocalMismatchX)+L","+
            std::to_wstring(observation.glyphLocalMismatchY)+L" Y="+std::to_wstring(observation.glyphLocalMismatchLuma)+
            L" bounds="+std::to_wstring(observation.pictureTop)+L":"+
            std::to_wstring(observation.pictureBottom);
    }
    static AnalysisLumaSource RgbSource(std::vector<uint8_t>& pixels,int width,int height) {
        AnalysisLumaSource source;source.data=pixels.data();source.dataBytes=pixels.size();
        source.width=width;source.height=height;source.rowBytes=width*4;
        source.format=AnalysisLumaFormat::NativeRgb;source.encoding=VideoFrameEncoding::BGRA_8BIT;
        source.colorspace=ColorSpace::REC_709;source.generation=2;return source;
    }

    // Overload fallback keeps these regressions compilable and red before the
    // production queue bridge is present. It is test-only compatibility.
    template<class Guard>
    static auto ResolvePendingQueue(Guard& guard,SubtitleBoxPreview& preview,
        const AnalysisLumaSource& source,double frameMs,int holdMs,
        const ActivePictureFrameIdentity* identity,bool queueOnly,int)
        -> decltype(guard.Resolve(preview,source,frameMs,holdMs,identity,queueOnly)) {
        return guard.Resolve(preview,source,frameMs,holdMs,identity,queueOnly);
    }
    template<class Guard>
    static bool ResolvePendingQueue(Guard& guard,SubtitleBoxPreview& preview,
        const AnalysisLumaSource& source,double frameMs,int holdMs,
        const ActivePictureFrameIdentity*,bool,long) {
        return guard.Resolve(preview,source,frameMs,holdMs);
    }

    template<class Presentation>
    static auto ConsumePendingQueue(Presentation& presentation,const SubtitleBoxPreview& preview,
        int holdMs,double frameMs,const ActivePictureFrameIdentity* identity,
        bool queueOnly,bool currentPixelsVerified,int)
        -> decltype(presentation.Consume(preview,holdMs,frameMs,identity,queueOnly,currentPixelsVerified)) {
        return presentation.Consume(preview,holdMs,frameMs,identity,queueOnly,currentPixelsVerified);
    }
    template<class Presentation>
    static SubtitleBoxResult ConsumePendingQueue(Presentation& presentation,const SubtitleBoxPreview& preview,
        int holdMs,double frameMs,const ActivePictureFrameIdentity* identity,bool queueOnly,bool,long) {
        return presentation.Consume(preview,holdMs,frameMs,identity,queueOnly);
    }
    template<class Reason>
    static auto QueueCapacityReason(int) -> decltype(Reason::QueueCapacityOverflow) {
        return Reason::QueueCapacityOverflow;
    }
    template<class Reason>
    static Reason QueueCapacityReason(long) { return Reason::Unknown; }
    struct ContinuationFixture {
        std::vector<uint16_t> pixels;
        SubtitleBoxPreview acquired;
        ActivePictureBounds base{0,45,640,315,640,360};
        bool p210;
        explicit ContinuationFixture(bool planar422=false):pixels(Pixels()),p210(planar422) {
            if(p210)pixels.resize(640*360*2,uint16_t(512<<6));
            Text(pixels,240,310,12);
            auto& o=acquired.current;
            o.identity=Identity(1);o.identity.transportGeneration=2;
            o.width=640;o.height=360;o.pictureTop=45;o.pictureBottom=315;
            o.analyzed=o.barAuthority=true;
            o.policyGeneration=acquired.policyGeneration=7;
            o.continuityGeneration=acquired.continuityGeneration=9;
            o.text.detected=true;o.text.lineCount=1;o.text.cue=42;
            o.text.nearBarEligibilityMeasured=o.text.nearBarEligible=true;
            o.text.bounds={236,306,395,328};o.text.lineBounds[0]={240,310,391,324};
            o.text.lineSignatures[0].fill(0x55);
            o.text.sourcePanel=o.text.capturePanel=o.text.bounds;
            o.sharedPicture.required=true;o.sharedPicture.identity=o.identity;o.sharedPicture.bounds=base;
            auto ink=std::make_shared<SubtitleInkSnapshot>();
            ink->width=640;ink->height=360;ink->step=1;ink->sourceRows.resize(360);
            ink->rawInk.resize((640*360+63)/64);ink->ownedInk.resize(ink->rawInk.size());
            ink->blackBacking.resize(ink->rawInk.size());
            ink->rawEvidenceComplete=ink->paletteValid=true;ink->inkFloor=500;ink->blackLimit=96;
            ink->inkU=ink->inkV=512;
            for(int y=0;y<360;++y) {ink->sourceRows[y]=y;for(int x=0;x<640;++x) {
                const size_t i=size_t(y)*640+x;const uint64_t bit=uint64_t(1)<<(i%64);
                const int value=pixels[i]>>6;
                if(value>=500) {ink->rawInk[i/64]|=bit;ink->ownedInk[i/64]|=bit;}
                if(value<=96)ink->blackBacking[i/64]|=bit;
            }}
            o.ink=ink;acquired.text=o.text;acquired.available=acquired.currentLinesConfirmed=true;
            acquired.matchingFrames=3;
        }
        AnalysisLumaSource Native() {
            auto source=Source(pixels);if(p210)source.format=AnalysisLumaFormat::P210;return source;
        }
        SubtitleBoxPreview Missing(uint64_t sequence) const {
            auto p=acquired;p.current.identity=Identity(sequence);p.current.identity.transportGeneration=2;
            p.current.sharedPicture.identity=p.current.identity;
            p.current.pictureBottom=360;p.current.ink.reset();p.current.text={};p.text={};
            p.current.text.diagnosticReason="no-bright-ink";
            p.currentLinesConfirmed=false;p.matchingFrames=0;return p;
        }
    };
    // Ben-Hur's worker and retained native lock locate different physical rows.
    // The regression deliberately leaves those strips as picture, not black bars.
    struct NativeBarCueFixture {
        std::vector<uint16_t> pixels;
        AnalysisLumaFormat format;
        SubtitleBoxPreview acquired;
        ActivePictureBounds base{0,388,3840,1772,3840,2160};
        explicit NativeBarCueFixture(AnalysisLumaFormat nativeFormat=AnalysisLumaFormat::P010)
            :pixels(size_t(3840)*2160*(nativeFormat==AnalysisLumaFormat::P010?3:4)/2,
                uint16_t((512<<6)|(nativeFormat==AnalysisLumaFormat::DecodedDolbyVision422?0x30:0))),format(nativeFormat) {
            // P010 has half-height UV; P210/decoded DV have full-height UV.
            // DV residual bits exercise its production truncation to analysis codes.
            std::fill(pixels.begin(),pixels.begin()+3840*2160,Word(64));
            for(int y=384;y<1776;++y)for(int x=0;x<3840;++x)
                pixels[size_t(y)*3840+x]=Word(300);
            for(int y=1936;y<2028;++y)for(int x=1316;x<2516;++x)
                if((x-1316)%28<12)pixels[size_t(y)*3840+x]=Word(600);
            auto& o=acquired.current;o.identity=Identity(1);o.identity.transportGeneration=2;
            o.width=3840;o.height=2160;o.pictureTop=384;o.pictureBottom=1776;
            o.analyzed=o.barAuthority=o.independentBarAnalysis=true;
            o.barEvidence.available=true;o.barEvidence.top=384;o.barEvidence.bottom=1776;
            o.policyGeneration=acquired.policyGeneration=7;
            o.continuityGeneration=acquired.continuityGeneration=9;
            o.text.detected=true;o.text.lineCount=1;o.text.cue=42;o.text.observations=2;
            o.text.nearBarEligibilityMeasured=o.text.nearBarEligible=true;
            o.text.bounds={1306,1926,2526,2038};o.text.lineBounds[0]={1316,1936,2516,2028};
            o.text.lineSignatures[0].fill(0x55);o.text.capturePanelMeasured=true;
            o.sharedPicture.required=true;o.sharedPicture.identity=o.identity;o.sharedPicture.bounds=base;
            auto ink=std::make_shared<SubtitleInkSnapshot>();ink->width=960;ink->height=540;ink->step=4;
            ink->sourceRows.resize(540);const size_t words=(960*540+63)/64;
            ink->rawInk.resize(words);ink->ownedInk.resize(words);ink->blackBacking.resize(words);
            ink->paletteValid=ink->rawEvidenceComplete=true;ink->inkFloor=500;ink->blackLimit=96;ink->inkU=ink->inkV=512;
            for(int y=0;y<540;++y) {ink->sourceRows[y]=4*y;for(int x=0;x<960;++x) {
                const size_t i=size_t(y)*960+x;const uint64_t bit=uint64_t(1)<<(i%64);
                const int value=pixels[size_t(y*4)*3840+x*4]>>6;
                if(value>=500) {ink->rawInk[i/64]|=bit;ink->ownedInk[i/64]|=bit;}
                if(value<=96)ink->blackBacking[i/64]|=bit;
            }}
            o.ink=ink;acquired.text=o.text;acquired.available=acquired.currentLinesConfirmed=true;acquired.matchingFrames=3;
        }
        uint16_t Word(int code) const {
            return uint16_t((code<<6)|(format==AnalysisLumaFormat::DecodedDolbyVision422?0x30:0));
        }
        AnalysisLumaSource Native() {
            auto source=Source(pixels);source.width=3840;source.height=2160;source.format=format;
            source.rowBytes=source.chromaRowBytes=3840*2;
            Assert::IsTrue(source.IsValid(),L"The UHD fixture must provide both complete native planar planes.");
            return source;
        }
        void AddRoundedLipAndHollowGlyphs() {
            for(int y=1936;y<2028;++y)for(int x=1316;x<2516;++x)pixels[size_t(y)*3840+x]=Word(64);
            for(int n=0;n<15;++n)for(int y=1936;y<2028;++y)for(int x=1316+80*n;x<1364+80*n;++x)
                pixels[size_t(y)*3840+x]=Word(x>=1328+80*n && x<1352+80*n && y>=1948 && y<2016?64:700);
            for(int y=1768;y<1776;++y) {
                const int inset=(std::max)(0,2-(y-1768));
                for(int x=1290+inset;x<2542-inset;++x)pixels[size_t(y)*3840+x]=Word(64);
            }
        }
        SubtitleBoxObservation Measure(uint64_t sequence) {
            auto identity=Identity(sequence);identity.transportGeneration=2;
            auto shared=acquired.current.sharedPicture;shared.identity=identity;
            SubtitleBoxDetector detector;detector.SetNearBarDistance(20);
            const auto source=Native();
            return SubtitleBoxLookahead::Measure(detector,source,ExtractActivePictureEvidence(source),
                identity,false,{},7,9,shared);
        }
        // Explicit physical-scan fixtures preserve coverage of the old
        // edge-gap continuation guard. Shared-native presentation below has
        // a separate current-source support path and never fabricates edge0.
        SubtitleBoxObservation MeasureIndependent(uint64_t sequence) {
            auto identity=Identity(sequence);identity.transportGeneration=2;
            SubtitleBoxDetector detector;detector.SetNearBarDistance(20);
            auto measured=SubtitleBoxLookahead::Measure(detector,Native(),{},identity,false,{},7,9);
            measured.sharedPicture=acquired.current.sharedPicture;measured.sharedPicture.identity=identity;
            return measured;
        }
        SubtitleBoxPreview OppositeMissing(uint64_t sequence) const {
            auto p=acquired;p.current.identity=Identity(sequence);p.current.identity.transportGeneration=2;
            p.current.sharedPicture.identity=p.current.identity;p.current.pictureTop=0;p.current.barEvidence.top=0;
            p.current.independentBarAnalysis=false;p.futureAvailable=true;p.currentLinesConfirmed=false;p.matchingFrames=1;
            return p;
        }
    };
public:
    TEST_METHOD(PictureGlyphConfirmationFollowsIndependentInputAnalysisCadence) {
        auto first=CompleteBackedCue(1),next=CompleteBackedCue(3);
        first.text.diagnosticPictureGlyphProofRequired=true;
        next.text.diagnosticPictureGlyphProofRequired=true;
        first.analysisStride=next.analysisStride=2;
        Assert::IsTrue(SubtitleBoxLookahead::ConfirmPictureGlyphAcquisitionPair(first,next,true).confirmed);
        Assert::IsTrue(SubtitleBoxLookahead::ConfirmPictureGlyphAcquisitionPair(next,first,false).confirmed);
        next.analysisStride=1;
        Assert::IsFalse(SubtitleBoxLookahead::ConfirmPictureGlyphAcquisitionPair(first,next,true).confirmed);
        next.analysisStride=2;next.identity=Identity(5);
        Assert::IsFalse(SubtitleBoxLookahead::ConfirmPictureGlyphAcquisitionPair(first,next,true).confirmed);
        next.identity=Identity(3);next.analyzed=false;next.cadenceSkipped=true;
        Assert::IsFalse(SubtitleBoxLookahead::ConfirmPictureGlyphAcquisitionPair(first,next,true).confirmed);
        first.analysisStride=next.analysisStride=1;next=CompleteBackedCue(2);
        Assert::IsTrue(SubtitleBoxLookahead::ConfirmPictureGlyphAcquisitionPair(first,next,true).confirmed);
    }
    TEST_METHOD(AlternateInputCadenceCountsOnlyIndependentMeasuredFrames) {
        std::array<SubtitleBoxObservation,5> frames;
        std::array<ActivePictureFrameIdentity,5> owned;
        for(size_t i=0;i<frames.size();++i) {
            frames[i]=Cue(i+1);frames[i].analysisStride=2;
            frames[i].policyGeneration=7;frames[i].continuityGeneration=8;
            owned[i]=frames[i].identity;
            if(i%2) {frames[i].analyzed=false;frames[i].cadenceSkipped=true;}
        }
        const auto preview=SubtitleBoxLookahead::ResolveOwnedWindow(frames.data(),owned.data(),frames.size(),7,8);
        Assert::IsTrue(preview.available && preview.futureAvailable);
        Assert::AreEqual(3u,preview.matchingFrames);
        Assert::AreEqual(2u,preview.followingCount);
        Assert::AreEqual(uint64_t(3),preview.following[0].identity.acceptedSequence);
        Assert::AreEqual(uint64_t(5),preview.following[1].identity.acceptedSequence);
        frames[1].cadenceSkipped=false;
        Assert::AreEqual(1u,SubtitleBoxLookahead::ResolveOwnedWindow(frames.data(),owned.data(),frames.size(),7,8).matchingFrames);
        frames[1].cadenceSkipped=true;frames[1].discontinuity=true;
        Assert::AreEqual(1u,SubtitleBoxLookahead::ResolveOwnedWindow(frames.data(),owned.data(),frames.size(),7,8).matchingFrames);
        frames[1].discontinuity=false;frames[2].analyzed=false;
        Assert::AreEqual(1u,SubtitleBoxLookahead::ResolveOwnedWindow(frames.data(),owned.data(),frames.size(),7,8).matchingFrames);
    }

    TEST_METHOD(ContinuationRevalidatesNativeCueWithoutChangingMissingEdgeObservation) {
        for(bool p210:{false,true}) {
            ContinuationFixture f(p210);SubtitleCueContinuationGuard guard;
            Assert::IsTrue(guard.Remember(f.acquired,f.acquired.text,f.base,f.Native()));
            auto current=f.Missing(2);const auto raw=current;
            const auto proof=guard.Prepare(current,f.Native(),f.base,250,40);
            Assert::IsTrue(proof.valid);Assert::IsTrue(proof.accepted.detected&&proof.accepted.held);
            Assert::AreEqual(f.acquired.text.cue,proof.accepted.cue);
            Assert::AreEqual(315,proof.pictureBottom);Assert::AreEqual(45,proof.pictureTop);
            Assert::IsTrue(SameAnalysisFrameIdentity(proof.identity,current.current.identity));
            Assert::IsTrue(proof.ink!=nullptr);Assert::IsTrue(proof.samples>0&&proof.samples<=65536);
            Assert::AreEqual(360,current.current.pictureBottom);Assert::IsTrue(current.current.ink==nullptr);
            Assert::IsFalse(current.current.text.detected);Assert::IsFalse(current.text.detected);
            Assert::AreEqual(raw.current.barAuthority,current.current.barAuthority);
            Assert::AreEqual(raw.current.sharedPicture.bounds.bottom,current.current.sharedPicture.bounds.bottom);
            Assert::AreEqual(f.base.bottom,proof.physicalBase.bottom);
        }
    }
    TEST_METHOD(BenHurCueRemainsVisibleWhenOppositeEdgeReturns) {
        NativeBarCueFixture f(AnalysisLumaFormat::DecodedDolbyVision422);
        f.base={0,384,3840,1778,3840,2160};
        f.acquired.current.sharedPicture.bounds=f.base;
        f.acquired.current.pictureTop=0;f.acquired.current.barEvidence.top=0;
        f.acquired.current.pictureBottom=1778;f.acquired.current.barEvidence.bottom=1778;
        SubtitleBoxPresentation tracker;
        const auto first=tracker.Consume(f.acquired,250,41.708);
        Assert::IsTrue(first.detected);
        auto next=f.acquired;
        next.current.identity=Identity(2);next.current.identity.transportGeneration=2;
        next.current.sharedPicture.identity=next.current.identity;
        next.futureAvailable=true;next.currentLinesConfirmed=false;next.matchingFrames=1;
        const auto second=tracker.Consume(next,250,41.708);
        Assert::IsTrue(second.detected);
        auto restored=next;
        restored.current.identity=Identity(3);restored.current.identity.transportGeneration=2;
        restored.current.sharedPicture.identity=restored.current.identity;
        restored.current.pictureTop=384;restored.current.barEvidence.top=384;
        auto changedTracker=std::make_unique<SubtitleBoxPresentation>(tracker);
        auto changed=restored;
        auto altered=std::make_shared<SubtitleInkSnapshot>(*changed.current.ink);
        std::fill(altered->rawInk.begin(),altered->rawInk.end(),0);
        changed.current.ink=altered;
        Assert::IsFalse(changedTracker->Consume(changed,250,41.708).detected,
            L"A returned edge cannot retain missing current glyphs.");
        auto changedDomainTracker=std::make_unique<SubtitleBoxPresentation>(tracker);
        auto changedDomain=restored;
        ++changedDomain.current.identity.analysisDomainKey;
        changedDomain.current.sharedPicture.identity=changedDomain.current.identity;
        Assert::IsFalse(changedDomainTracker->Consume(changedDomain,250,41.708).detected,
            L"The continuation must not cross an analysis context change.");
        auto gapTracker=std::make_unique<SubtitleBoxPresentation>(tracker);
        auto gap=restored;
        ++gap.current.identity.sourceFrameNumber;
        gap.current.sharedPicture.identity=gap.current.identity;
        Assert::IsFalse(gapTracker->Consume(gap,250,41.708).detected,
            L"A source-frame gap cannot use the returning-edge exception.");
        auto changedBaseTracker=std::make_unique<SubtitleBoxPresentation>(tracker);
        auto changedBase=restored;
        changedBase.current.sharedPicture.bounds.top+=30;
        Assert::IsFalse(changedBaseTracker->Consume(changedBase,250,41.708).detected,
            L"The cue comparison cannot substitute a different shared picture base.");
        const auto third=tracker.Consume(restored,250,41.708);
        Assert::IsTrue(third.detected,L"A returning opposite edge must not hide unchanged, current subtitle pixels.");
        Assert::AreEqual(second.cue,third.cue);
        Assert::AreEqual(384,restored.current.pictureTop);
    }
    TEST_METHOD(BottomCueSurvivesUnknownOppositeEdgeOnlyWithCurrentEvidence) {
        NativeBarCueFixture f(AnalysisLumaFormat::DecodedDolbyVision422);
        f.base={0,384,3840,1778,3840,2160};
        f.acquired.current.sharedPicture.bounds=f.base;
        f.acquired.current.pictureBottom=1778;
        f.acquired.current.barEvidence.bottom=1778;
        SubtitleBoxPresentation tracker;
        const auto first=tracker.Consume(f.acquired,250,41.708);
        Assert::IsTrue(first.detected);
        auto next=f.OppositeMissing(2);
        next.current.sharedPicture.bounds=f.base;
        next.current.pictureBottom=1778;next.current.barEvidence.bottom=1778;
        next.futureAvailable=false;next.currentLinesConfirmed=false;next.matchingFrames=0;
        auto before=std::make_unique<SubtitleBoxPresentation>(tracker);
        const auto second=tracker.Consume(next,250,41.708);
        Assert::IsTrue(second.detected,
            L"Unchanged current glyphs and the verified bottom bar must survive an unknown top edge.");
        Assert::AreEqual(first.cue,second.cue);
        {
            auto changed=next;auto missing=std::make_shared<SubtitleInkSnapshot>(*next.current.ink);
            std::fill(missing->rawInk.begin(),missing->rawInk.end(),0);changed.current.ink=missing;
            auto changedTracker=std::make_unique<SubtitleBoxPresentation>(*before);
            const auto changedResult=changedTracker->Consume(changed,250,41.708);
            Assert::IsFalse(changedResult.detected && changedResult.cue==first.cue,
                L"Missing current glyphs cannot continue the established cue.");
        }
        {
            auto changed=next;changed.current.pictureBottom=2160;changed.current.barEvidence.bottom=2160;
            auto changedTracker=std::make_unique<SubtitleBoxPresentation>(*before);
            const auto changedResult=changedTracker->Consume(changed,250,41.708);
            Assert::IsFalse(changedResult.detected && changedResult.cue==first.cue,
                L"Lost bottom-edge proof cannot continue the established cue.");
        }
        {
            auto changed=next;changed.current.sharedPicture.bounds.top+=30;
            auto changedTracker=std::make_unique<SubtitleBoxPresentation>(*before);
            const auto changedResult=changedTracker->Consume(changed,250,41.708);
            Assert::IsFalse(changedResult.detected && changedResult.cue==first.cue,
                L"A different picture base cannot continue the established cue.");
        }
        for(bool tracked:{false,true}) {
            auto changed=next;
            if(tracked)changed.current.barTrackingAuthority=true;
            else changed.current.barEvidence.captionBackedBottom=true;
            auto changedTracker=std::make_unique<SubtitleBoxPresentation>(*before);
            const auto changedResult=changedTracker->Consume(changed,250,41.708);
            Assert::IsFalse(changedResult.detected && changedResult.cue==first.cue,
                L"Tracked or caption-backed bottom edges cannot use this exception.");
        }
        {
            auto changed=next;
            changed.current.text.provenSourcePanel={1306,1926,2526,2038};
            changed.text=changed.current.text;
            auto changedTracker=std::make_unique<SubtitleBoxPresentation>(*before);
            const auto changedResult=changedTracker->Consume(changed,250,41.708);
            Assert::IsFalse(changedResult.detected && changedResult.cue==first.cue,
                L"New backing proof cannot use the plain-glyph exception.");
        }
        {
            auto changed=next;++changed.current.identity.analysisDomainKey;
            changed.current.sharedPicture.identity=changed.current.identity;
            auto changedTracker=std::make_unique<SubtitleBoxPresentation>(*before);
            const auto changedResult=changedTracker->Consume(changed,250,41.708);
            Assert::IsFalse(changedResult.detected && changedResult.cue==first.cue,
                L"A changed source context cannot continue the established cue.");
        }
        Assert::AreEqual(0,next.current.pictureTop);
        Assert::AreEqual(384,next.current.sharedPicture.bounds.top);
        Assert::IsFalse(next.current.subtitleArProof.accepted);
    }
    TEST_METHOD(CurrentPixelBottomCueKeepsSharedNativeBoundsWhenTopProofIsUnknown) {
        NativeBarCueFixture f(AnalysisLumaFormat::DecodedDolbyVision422);
        f.AddRoundedLipAndHollowGlyphs();
        f.base={0,384,3840,1778,3840,2160};
        f.acquired.current.sharedPicture.bounds=f.base;
        auto first=f.Measure(1);
        Assert::IsTrue(first.text.detected && first.pictureTop>0);
        auto firstPreview=SubtitleBoxLookahead::Resolve(&first,1,7,9);
        SubtitleBoxPresentation tracker;
        tracker.RefreshReferencePixels(firstPreview,f.Native());
        const auto accepted=tracker.Consume(firstPreview,250,41.708);
        Assert::IsTrue(accepted.detected);
        std::array<SubtitleBoxObservation,2> observations{f.Measure(2),f.Measure(3)};
        auto& current=observations[0];
        Assert::IsTrue(current.text.detected && SubtitleBoxLookahead::HasSharedNativeGeometry(current));
        const auto currentSource=f.Native();
        const auto physical=ExtractSubtitleBarEvidence(currentSource);
        Assert::AreEqual(physical.available,current.barEvidence.available);
        Assert::AreEqual(physical.top,current.barEvidence.top);
        Assert::AreEqual(physical.bottom,current.barEvidence.bottom);
        Assert::AreEqual(physical.available,current.barAuthority);
        // Physical top confidence may be absent; the shared native rectangle
        // and current glyph support still identify the subtitle scan geometry.
        Assert::AreEqual(current.sharedPicture.bounds.top,current.pictureTop);
        Assert::AreEqual(current.sharedPicture.bounds.bottom,current.pictureBottom);
        auto preview=SubtitleBoxLookahead::Resolve(observations.data(),observations.size(),7,9);
        Assert::IsTrue(preview.available && preview.futureAvailable);
        tracker.RefreshReferencePixels(preview,f.Native());
        const auto shown=tracker.Consume(preview,250,41.708);
        Assert::IsTrue(shown.detected,L"Current subtitle pixels must not disappear because the opposite edge is unknown.");
        Assert::AreEqual(accepted.cue,shown.cue);
        Assert::AreEqual(384,preview.current.pictureTop);
        Assert::AreEqual(384,preview.current.sharedPicture.bounds.top);
        Assert::IsFalse(preview.current.subtitleArProof.accepted);
    }
    TEST_METHOD(OptionalBenHur61NativeCueReplayKeepsCurrentPlacement) {
        wchar_t* value=nullptr;size_t length=0;
        _wdupenv_s(&value,&length,L"VP_BENHUR_61_REPLAY_DIRECTORY");
        const std::experimental::filesystem::path directory(value?value:L"");std::free(value);
        if(directory.empty())return;
        Assert::IsTrue(std::experimental::filesystem::is_directory(directory));
        struct CapturedFrame {
            std::shared_ptr<std::vector<uint8_t>> pixels;
            AnalysisLumaSource source;
            ActivePictureFrameIdentity identity;
            uint64_t policy=0,continuity=0,frameDuration100ns=0;
            int top=0,bottom=0,nearBarDistance=0,optimizationMode=0,script=0;
            bool discontinuity=false;
        };
        const auto load=[&](uint64_t captureIndex) {
            std::wstring name=L"frame-";
            auto digits=std::to_wstring(captureIndex);
            name.append(digits.size()<6?6-digits.size():0,L'0');name+=digits;name+=L".bin";
            const auto path=directory/name;
            auto sidecar=path;sidecar.replace_extension(L".txt");
            CapturedFrame frame;
            std::ifstream metadata(sidecar);
            int format=0,encoding=0,colorSpace=0,range=0,alignment=0,repeat=0;
            std::string headerLine,version;
            std::getline(metadata,headerLine);std::istringstream header(headerLine);
            header>>frame.source.width>>frame.source.height>>frame.source.rowBytes>>
                frame.source.chromaRowBytes>>format>>encoding>>colorSpace>>frame.top>>
                frame.bottom>>frame.script>>range;
            Assert::IsTrue(bool(header)&&bool(metadata),L"Ben-Hur native-frame sidecar must parse.");
            metadata>>version>>frame.identity.transportGeneration>>frame.identity.acceptedSequence>>
                frame.identity.sourceFrameNumber>>frame.identity.captureTimestamp>>
                frame.identity.sourceFormatGeneration>>frame.identity.viewportGeneration>>
                frame.identity.rendererGeneration>>frame.identity.analysisDomainKey>>
                frame.policy>>frame.continuity>>frame.nearBarDistance>>frame.optimizationMode>>
                frame.frameDuration100ns>>frame.discontinuity>>repeat>>alignment;
            Assert::IsTrue(bool(metadata)&&version=="identity_v1",
                L"Replay uses the capture's exact source identity.");
            frame.source.format=static_cast<AnalysisLumaFormat>(format);
            frame.source.encoding=static_cast<VideoFrameEncoding>(encoding);
            frame.source.colorspace=static_cast<ColorSpace>(colorSpace);
            frame.source.range=static_cast<AnalysisLumaRange>(range);
            frame.source.rgbBitAlignment=static_cast<uint8_t>(alignment);
            frame.source.generation=frame.identity.transportGeneration;
            std::ifstream input(path,std::ios::binary|std::ios::ate);
            Assert::IsTrue(bool(input));const auto size=input.tellg();
            Assert::IsTrue(size>0 && size<=std::streamoff(128ull*1024*1024));
            frame.pixels=std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(size));
            input.seekg(0);input.read(reinterpret_cast<char*>(frame.pixels->data()),
                static_cast<std::streamsize>(size));Assert::IsTrue(bool(input));
            frame.source.data=frame.pixels->data();frame.source.dataBytes=frame.pixels->size();
            frame.source.backingOwner=frame.pixels;Assert::IsTrue(frame.source.IsValid());
            return frame;
        };

        SubtitleMeasurementSampler sampler;
        SubtitleBarTrackingReference tracking;
        SubtitleBoxPresentation presentation;
        SubtitlePaddingGuard padding;
        SubtitleCutPastePresentation compositor;
        SubtitlePaddingPolicy paddingPolicy;paddingPolicy.glyphRelative=true;
        const SubtitleBoxPadding requested{72,34,24};
        SubtitleCutPasteGeometry firstGeometry{};
        size_t emitted=0;
        uint64_t establishedCue=0;
        for(uint64_t index=0;index<61;++index) {
            auto frame=load(index+3);
            Assert::AreEqual(uint64_t(2147)+index,frame.identity.sourceFrameNumber);
            Assert::AreEqual(uint64_t(2000)+index,frame.identity.acceptedSequence);
            Assert::AreEqual(384,frame.top);Assert::AreEqual(1778,frame.bottom);
            SubtitleBoxObservation key;
            key.identity=frame.identity;key.width=frame.source.width;key.height=frame.source.height;
            key.policyGeneration=frame.policy;key.continuityGeneration=frame.continuity;
            key.nearBarDistance=frame.nearBarDistance;key.optimizationMode=frame.optimizationMode;
            key.scriptHint=static_cast<SubtitleScriptHint>(frame.script);
            key.discontinuity=frame.discontinuity;key.sharedPicture.required=true;
            key.sharedPicture.identity=frame.identity;
            key.sharedPicture.bounds={0,frame.top,frame.source.width,frame.bottom,
                frame.source.width,frame.source.height,0.0,ActivePictureBounds::BarAxes::TOP_BOTTOM};
            key.sharedPicture.bounds.aspectRatio=double(frame.source.width)/
                double(frame.bottom-frame.top);
            const double fps=10000000.0/double(frame.frameDuration100ns);
            const auto raw=ExtractActivePictureEvidence(frame.source);
            const auto observed=sampler.Measure(frame.source,key,tracking,fps,raw);
            Assert::IsTrue(observed.analyzed && observed.barAuthority);
            if(frame.identity.sourceFrameNumber==2149)
                Assert::AreEqual(384,observed.pictureTop,
                    L"The strict current-pixel top edge remains measurable on source 2149.");
            if(frame.identity.sourceFrameNumber==2150) {
                Assert::AreEqual(0,observed.pictureTop,
                    L"Without gradual-top proof, source 2150 stays top-unknown.");
                Assert::AreEqual(1778,observed.pictureBottom);
                Assert::IsTrue(observed.barAuthority && observed.barEvidence.available &&
                    observed.barEvidence.bottom==1778 && !observed.glyphLocalBottom &&
                    !observed.barTrackingAuthority && !observed.currentAnchorUsesTrackedEdge,
                    L"The bottom edge remains a fresh current-pixel cue-side proof.");
                Assert::IsFalse(observed.subtitleArProof.accepted,
                    L"A missing top cannot promote the subtitle observation to AR authority.");
            }
            tracking=SubtitleBoxLookahead::AdvanceBarTrackingReference(observed);
            auto preview=SubtitleBoxLookahead::Resolve(&observed,1,frame.policy,frame.continuity);
            presentation.RefreshReferencePixels(preview,frame.source);
            const auto text=presentation.Consume(preview,250,
                double(frame.frameDuration100ns)/10000.0);
            const bool captionExpected=frame.identity.sourceFrameNumber<=2186;
            Assert::AreEqual(captionExpected,text.detected,
                L"Every fresh Ben-Hur caption remains present, and captions do not extend past their current pixels.");
            if(captionExpected) {
                ++emitted;
                if(!establishedCue)establishedCue=text.cue;
                const std::wstring cueDetail=L"Cue identity changed at source "+
                    std::to_wstring(frame.identity.sourceFrameNumber);
                Assert::AreEqual(establishedCue,text.cue,cueDetail.c_str());
                const SubtitleBoxRect expected{1306,1926,2526,2038};
                Assert::IsTrue(SubtitleCueContinuation::SameRect(expected,text.bounds));
                const auto safe=padding.Consume(text,preview,requested,paddingPolicy);
                const auto display=padding.DisplayBounds();
                const auto rawGeometry=compositor.Consume(text,preview,safe,25,&display);
                Assert::IsTrue(rawGeometry.valid,
                    L"Current source caption pixels must produce a presentable composition geometry.");
                const auto shared=preview.current.sharedPicture.bounds;
                const auto geometry=FitSubtitleToVisiblePicture(rawGeometry,
                    {shared.left,shared.top,shared.right,shared.bottom},25);
                Assert::IsTrue(geometry.valid,
                    L"The normal shared-picture fit must keep the moved cue inside the same physical base.");
                Assert::IsFalse(geometry.generatedCleanup.Valid(),
                    L"No earlier frame may lend cleanup pixels to this source.");
                if(!firstGeometry.valid)firstGeometry=geometry;
                else {
                    Assert::IsTrue(SubtitleCueContinuation::SameRect(firstGeometry.source,geometry.source));
                    Assert::IsTrue(SubtitleCueContinuation::SameRect(firstGeometry.content,geometry.content));
                    const auto& firstDestination=firstGeometry.destination;
                    const auto& currentDestination=geometry.destination;
                    const std::wstring placementDetail=L"native destination changed at source "+
                        std::to_wstring(frame.identity.sourceFrameNumber)+L": first=["+
                        std::to_wstring(firstDestination.left)+L","+std::to_wstring(firstDestination.top)+
                        L","+std::to_wstring(firstDestination.right)+L","+std::to_wstring(firstDestination.bottom)+
                        L"] current=["+std::to_wstring(currentDestination.left)+L","+
                        std::to_wstring(currentDestination.top)+L","+std::to_wstring(currentDestination.right)+
                        L","+std::to_wstring(currentDestination.bottom)+L"]";
                    Assert::IsTrue(SubtitleCueContinuation::SameRect(firstDestination,currentDestination),
                        placementDetail.c_str());
                }
            }
        }
        Assert::AreEqual(size_t(40),emitted);
    }
    TEST_METHOD(NativeBarCueContinuityKeepsRawPositiveCueWhenOnlyOppositeEdgeIsUnknown) {
        for(auto format:{AnalysisLumaFormat::P010,AnalysisLumaFormat::P210,AnalysisLumaFormat::DecodedDolbyVision422}) {
        NativeBarCueFixture f(format);SubtitleCueContinuationGuard guard;SubtitleBoxPresentation tracker;
        const auto initial=tracker.Consume(f.acquired);Assert::IsTrue(initial.detected);
        Assert::IsTrue(guard.Remember(f.acquired,initial,f.base,f.Native()));
        Assert::AreEqual("seeded-local-bar-glyphs",guard.LastSeedReason());
        auto current=f.OppositeMissing(2);const auto raw=current;
        Assert::IsTrue(guard.NeedsCurrentProof(current));
        const auto proof=guard.Prepare(current,f.Native(),f.base,250,41.708);
        Assert::IsTrue(proof.valid && proof.localGlyphsOnly && proof.accepted.held);
        Assert::IsTrue(proof.samples>0 && proof.samples<=65536);
        Assert::IsFalse(proof.backingVerifiedBounds.Valid());
        const auto accepted=tracker.Consume(current,250,41.708,nullptr,false,false,&proof);
        Assert::IsTrue(accepted.detected && accepted.held);Assert::AreEqual(initial.cue,accepted.cue);
        Assert::IsTrue(tracker.InkDiagnostics().pixelComparisonPerformed);
        Assert::IsTrue((tracker.InkDiagnostics().contextMismatch&256u)!=0);
        Assert::AreEqual("current-cue-opposite-edge-pixels",tracker.InkDiagnostics().reason);
        Assert::AreEqual(384,proof.pictureTop);Assert::AreEqual(1776,proof.pictureBottom);
        Assert::AreEqual(388,proof.physicalBase.top);Assert::AreEqual(1772,proof.physicalBase.bottom);
        Assert::AreEqual(0,current.current.pictureTop);Assert::AreEqual(1776,current.current.pictureBottom);
        Assert::AreEqual(raw.current.text.lineCount,current.current.text.lineCount);
        Assert::IsTrue(current.current.ink==raw.current.ink);
        AnalysisLumaSample strip;Assert::IsTrue(f.Native().Sample(100,1774,strip));
        Assert::AreEqual(300u,unsigned(strip.luma));
        if(format==AnalysisLumaFormat::DecodedDolbyVision422)
            Assert::AreEqual(0x30u,unsigned(f.pixels[size_t(1774)*3840+100]&63));
        Assert::IsFalse(guard.NeedsCurrentProof(f.acquired));
        }
    }
    TEST_METHOD(NativeBarCuePipelinePreservesPreparedPlacementThroughOppositeEdgeLoss) {
        for(auto format:{AnalysisLumaFormat::P010,AnalysisLumaFormat::P210,AnalysisLumaFormat::DecodedDolbyVision422})
        for(int workerTop:{384,385,386})for(bool glyphRelative:{false,true}) {
            NativeBarCueFixture f(format);f.acquired.current.pictureTop=workerTop;
            f.acquired.current.barEvidence.top=workerTop;
            SubtitleBoxPresentation tracker;SubtitleCueContinuationGuard guard;
            SubtitlePaddingGuard paddingGuard;SubtitleCutPastePresentation compositor;SubtitleLayoutAnchor layout;
            SubtitlePaddingPolicy policy;policy.glyphRelative=glyphRelative;
            const SubtitleBoxPadding requested{72,34,24};
            const SubtitleBoxRect visible{0,388,3840,1772};
            const auto prepare=[&](const SubtitleBoxPreview& preview,const SubtitleBoxResult& text,
                const SubtitleCueContinuation* proof) {
                const auto padding=paddingGuard.Consume(text,preview,requested,policy,proof);
                const auto display=paddingGuard.DisplayBounds();
                const auto detected=compositor.Consume(text,preview,padding,25,glyphRelative?&display:nullptr,proof);
                auto move=ApplySubtitleTextReduction(FitSubtitleToVisiblePicture(detected,visible,25),
                    30,padding,true,false);
                move=layout.Consume(move,text,preview,padding,25,false);
                return PreserveExtendedSubtitleBackingWidth(move,padding,true);
            };
            tracker.RefreshReferencePixels(f.acquired,f.Native());
            const auto initial=tracker.Consume(f.acquired,250,41.708);
            Assert::IsTrue(initial.detected && !initial.held);
            Assert::IsTrue(guard.Remember(f.acquired,initial,f.base,f.Native()));
            const auto first=prepare(f.acquired,initial,nullptr);Assert::IsTrue(first.valid);
            Assert::AreEqual(workerTop==384?384:388,first.pictureTop);
            Assert::AreEqual(1776,first.pictureBottom,L"Four-pixel sampling disagreement is not reconciled.");
            Assert::IsFalse(first.generatedCleanup.Valid());
            for(uint64_t seq:{2ull,3ull}) {
                auto current=f.OppositeMissing(seq);Assert::IsTrue(guard.NeedsCurrentProof(current));
                const auto proof=guard.Prepare(current,f.Native(),f.base,250,41.708);
                Assert::IsTrue(proof.valid && proof.localGlyphsOnly);
                tracker.RefreshReferencePixels(current,f.Native());
                const auto accepted=tracker.Consume(current,250,41.708,nullptr,false,false,&proof);
                Assert::IsTrue(accepted.detected && accepted.held);Assert::AreEqual(initial.cue,accepted.cue);
                const auto next=prepare(current,accepted,&proof);Assert::IsTrue(next.valid);
                Assert::IsTrue(SubtitleCueContinuation::SameRect(first.source,next.source));
                Assert::IsTrue(SubtitleCueContinuation::SameRect(first.content,next.content));
                Assert::IsTrue(SubtitleCueContinuation::SameRect(first.destination,next.destination));
                Assert::AreEqual(first.pictureTop,next.pictureTop);Assert::AreEqual(first.pictureBottom,next.pictureBottom);
                Assert::AreEqual(first.glyphScale,next.glyphScale);Assert::AreEqual(first.glyphTranslateX,next.glyphTranslateX);
                Assert::AreEqual(first.glyphTranslateY,next.glyphTranslateY);
                Assert::IsFalse(next.generatedCleanup.Valid());
                Assert::AreEqual(0,current.current.pictureTop);Assert::AreEqual(388,current.current.sharedPicture.bounds.top);
            }
        }
    }
    TEST_METHOD(BenHurLocalProofSurvivesPairedEdgeSamplingJitter) {
        for(auto format:{AnalysisLumaFormat::P010,AnalysisLumaFormat::P210,AnalysisLumaFormat::DecodedDolbyVision422})
        for(int strongTop:{384,382,385}) {
            NativeBarCueFixture f(format);
            f.base={0,384,3840,1778,3840,2160};f.acquired.current.sharedPicture.bounds=f.base;
            SubtitleBoxPresentation tracker;SubtitleCueContinuationGuard guard;
            SubtitlePaddingGuard padding;SubtitleCutPastePresentation compositor;
            SubtitlePaddingPolicy policy;policy.glyphRelative=true;
            const SubtitleBoxPadding requested{72,34,24};
            const auto first=tracker.Consume(f.acquired,250,41.708);
            Assert::IsTrue(first.detected);
            const auto p1=padding.Consume(first,f.acquired,requested,policy);
            const auto d1=padding.DisplayBounds();
            const auto initial=compositor.Consume(first,f.acquired,p1,25,&d1);
            Assert::IsTrue(initial.valid);Assert::AreEqual(1776,initial.pictureBottom);
            auto jitter=f.acquired;
            jitter.current.identity=Identity(2);jitter.current.identity.transportGeneration=2;
            jitter.current.sharedPicture.identity=jitter.current.identity;
            jitter.current.pictureTop=strongTop;jitter.current.barEvidence.top=strongTop;
            jitter.current.pictureBottom=1778;jitter.current.barEvidence.bottom=1778;
            const auto strong=tracker.Consume(jitter,250,41.708);
            Assert::IsTrue(strong.detected);
            Assert::IsTrue(guard.Remember(jitter,strong,f.base,f.Native()));
            const auto p2=padding.Consume(strong,jitter,requested,policy);
            const auto d2=padding.DisplayBounds();
            const auto stable=compositor.Consume(strong,jitter,p2,25,&d2);
            Assert::IsTrue(stable.valid);Assert::AreEqual(1776,stable.pictureBottom);
            auto missing=jitter;
            missing.current.identity=Identity(3);missing.current.identity.transportGeneration=2;
            missing.current.sharedPicture.identity=missing.current.identity;
            missing.current.pictureTop=0;missing.current.barEvidence.top=0;
            missing.futureAvailable=true;missing.currentLinesConfirmed=false;missing.matchingFrames=1;
            const auto proof=guard.Prepare(missing,f.Native(),f.base,250,41.708);
            Assert::IsTrue(proof.valid && proof.localGlyphsOnly);
            const auto held=tracker.Consume(missing,250,41.708,nullptr,false,false,&proof);
            Assert::IsTrue(held.detected && held.held);
            const auto p3=padding.Consume(held,missing,requested,policy,&proof);
            const auto d3=padding.DisplayBounds();
            auto largeShift=proof;largeShift.pictureBottom=1782;
            auto shifted=missing;shifted.current.pictureBottom=1782;shifted.current.barEvidence.bottom=1782;
            auto shiftedCompositor=compositor;
            Assert::IsFalse(shiftedCompositor.Consume(held,shifted,p3,25,&d3,&largeShift).valid,
                L"A cue-side movement beyond one sampling step cannot use the jitter exception.");
            auto stale=proof;--stale.identity.acceptedSequence;
            auto staleCompositor=compositor;
            Assert::IsFalse(staleCompositor.Consume(held,missing,p3,25,&d3,&stale).valid,
                L"A certificate from another source cannot preserve placement.");
            const auto retained=compositor.Consume(held,missing,p3,25,&d3,&proof);
            Assert::IsTrue(retained.valid,L"Current verified bar glyphs must keep their prepared placement when the cue-side plane changes by two pixels.");
            Assert::IsFalse(retained.generatedCleanup.Valid());
            Assert::IsFalse(retained.pictureCapture.Valid());
            Assert::IsTrue(SubtitleCueContinuation::SameRect(initial.source,retained.source));
            Assert::IsTrue(SubtitleCueContinuation::SameRect(initial.content,retained.content));
            Assert::IsTrue(SubtitleCueContinuation::SameRect(initial.destination,retained.destination));
            Assert::AreEqual(initial.pictureTop,retained.pictureTop);
            Assert::AreEqual(initial.pictureBottom,retained.pictureBottom);
            Assert::AreEqual(0,missing.current.pictureTop);
            Assert::AreEqual(384,missing.current.sharedPicture.bounds.top);
        }
    }
    TEST_METHOD(NativeBarCuePipelineKeepsCachedGlyphGeometryAfterStrongOppositeEdgeJitter) {
        for(auto format:{AnalysisLumaFormat::P010,AnalysisLumaFormat::P210,AnalysisLumaFormat::DecodedDolbyVision422}) {
            NativeBarCueFixture f(format);f.AddRoundedLipAndHollowGlyphs();
            f.base={0,376,3840,1784,3840,2160};f.acquired.current.sharedPicture.bounds=f.base;
            const SubtitleBoxObservation observed[2]={f.MeasureIndependent(1),f.MeasureIndependent(2)};
            auto firstPreview=SubtitleBoxLookahead::Resolve(observed,2,7,9);
            SubtitleBoxPresentation tracker;SubtitleCueContinuationGuard guard;
            SubtitlePaddingGuard padding;SubtitleCutPastePresentation compositor;SubtitleLayoutAnchor layout;
            SubtitlePaddingPolicy policy;policy.glyphRelative=true;
            const SubtitleBoxPadding requested{72,34,24};
            const SubtitleBoxRect visible{0,376,3840,1784};
            const auto prepare=[&](SubtitleCutPastePresentation& cache,const SubtitleBoxPreview& p,
                const SubtitleBoxResult& text,const SubtitleCueContinuation* proof) {
                const auto safe=padding.Consume(text,p,requested,policy,proof);
                const auto display=padding.DisplayBounds();
                auto move=cache.Consume(text,p,safe,25,&display,proof);
                move=ApplySubtitleTextReduction(FitSubtitleToVisiblePicture(move,visible,25),30,safe,true,false);
                move=layout.Consume(move,text,p,safe,25,false);
                return PreserveExtendedSubtitleBackingWidth(move,safe,true);
            };
            tracker.RefreshReferencePixels(firstPreview,f.Native());
            const auto initial=tracker.Consume(firstPreview,250,41.708);
            Assert::IsTrue(initial.detected && !initial.held);
            Assert::IsTrue(guard.Remember(firstPreview,initial,f.base,f.Native()));
            const auto first=prepare(compositor,firstPreview,initial,nullptr);
            Assert::IsTrue(first.valid);Assert::AreEqual(384,first.pictureTop);
            auto jitter=f.MeasureIndependent(2);jitter.pictureTop=385;jitter.barEvidence.top=385;
            auto jitterPreview=SubtitleBoxLookahead::Resolve(&jitter,1,7,9);
            tracker.RefreshReferencePixels(jitterPreview,f.Native());
            const auto strong=tracker.Consume(jitterPreview,250,41.708);
            Assert::IsTrue(strong.detected && !strong.held);Assert::AreEqual(initial.cue,strong.cue);
            Assert::IsTrue(guard.Remember(jitterPreview,strong,f.base,f.Native()));
            const auto stable=prepare(compositor,jitterPreview,strong,nullptr);
            Assert::IsTrue(stable.valid);Assert::AreEqual(384,stable.pictureTop,
                L"The strong same cue keeps its already prepared source geometry despite one-row worker jitter.");
            auto missing=f.MeasureIndependent(3);missing.pictureTop=0;missing.barEvidence.top=0;
            auto p=SubtitleBoxLookahead::Resolve(&missing,1,7,9);
            auto before=guard;
            const auto proof=guard.Prepare(p,f.Native(),f.base,250,41.708);
            Assert::IsTrue(proof.valid && proof.localGlyphsOnly);Assert::AreEqual(385,proof.pictureTop);
            Assert::IsFalse(proof.backingVerifiedBounds.Valid());
            tracker.RefreshReferencePixels(p,f.Native());
            const auto accepted=tracker.Consume(p,250,41.708,nullptr,false,false,&proof);
            Assert::IsTrue(accepted.detected && accepted.held);Assert::AreEqual(initial.cue,accepted.cue);
            auto saved=compositor;
            const auto retained=prepare(compositor,p,accepted,&proof);
            Assert::IsTrue(retained.valid,L"A current local glyph certificate does not require the cached opposite physical plane to equal its reseeded plane.");
            Assert::AreEqual(384,retained.pictureTop);Assert::AreEqual(1776,retained.pictureBottom);
            Assert::IsTrue(SubtitleCueContinuation::SameRect(first.content,retained.content));
            Assert::IsTrue(SubtitleCueContinuation::SameRect(first.source,retained.source));
            Assert::IsTrue(SubtitleCueContinuation::SameRect(first.destination,retained.destination));
            Assert::IsFalse(retained.generatedCleanup.Valid());Assert::AreEqual(0,p.current.pictureTop);
            auto stale=proof;--stale.identity.acceptedSequence;
            auto staleCache=saved;
            Assert::IsFalse(prepare(staleCache,p,accepted,&stale).valid);
            auto wrongSide=proof;--wrongSide.pictureBottom;
            auto wrongSideCache=saved;
            Assert::IsFalse(prepare(wrongSideCache,p,accepted,&wrongSide).valid,
                L"Opposite-edge freedom cannot relax the exact cue-side plane.");
            auto unexpectedBacking=proof;unexpectedBacking.backingVerifiedBounds=proof.sampledBounds;
            auto backingCache=saved;
            Assert::IsFalse(prepare(backingCache,p,accepted,&unexpectedBacking).valid,
                L"The local opposite-plane bridge cannot acquire backing authority.");
            auto nonlocal=proof;nonlocal.localGlyphsOnly=false;
            auto nonlocalCache=saved;
            Assert::IsFalse(prepare(nonlocalCache,p,accepted,&nonlocal).valid,
                L"The physical continuation path retains exact plane matching.");
            auto changedSide=p;--changedSide.current.pictureBottom;
            Assert::IsFalse(before.Prepare(changedSide,f.Native(),f.base,250,41.708).valid);
        }
    }
    TEST_METHOD(NativeBarCueCurrentPositiveIgnoresMovingPictureButRejectsNewCaptionBarInk) {
        for(auto format:{AnalysisLumaFormat::P010,AnalysisLumaFormat::P210,AnalysisLumaFormat::DecodedDolbyVision422})
        for(bool topCue:{false,true}) {
            NativeBarCueFixture f(format);f.base={0,384,3840,1776,3840,2160};
            f.acquired.current.sharedPicture.bounds=f.base;
            for(int y=1776;y<2160;++y)for(int x=0;x<3840;++x)f.pixels[size_t(y)*3840+x]=f.Word(64);
            for(int rowTop:{1792,1936})for(int n=0;n<11;++n)
                for(int y=rowTop;y<rowTop+92;++y)for(int x=1492+72*n;x<1540+72*n;++x)
                    f.pixels[size_t(y)*3840+x]=f.Word(x>=1504+72*n && x<1528+72*n && y>=rowTop+12 && y<rowTop+80?64:700);
            if(topCue)for(int y=0;y<1080;++y)for(int x=0;x<3840;++x)
                std::swap(f.pixels[size_t(y)*3840+x],f.pixels[size_t(2159-y)*3840+x]);
            const SubtitleBoxObservation measured[2]={f.MeasureIndependent(1),f.MeasureIndependent(2)};
            auto acquired=SubtitleBoxLookahead::Resolve(measured,2,7,9);
            Assert::IsTrue(acquired.available && acquired.current.text.detected);
            Assert::AreEqual(2,acquired.current.text.lineCount);
            Assert::IsFalse(acquired.current.text.sourcePanel.Valid());
            SubtitleBoxPresentation tracker;SubtitleCueContinuationGuard guard;
            tracker.RefreshReferencePixels(acquired,f.Native());
            const auto initial=tracker.Consume(acquired,250,41.708);
            Assert::IsTrue(initial.detected && !initial.held);
            Assert::IsTrue(guard.Remember(acquired,initial,f.base,f.Native()));
            auto before=guard;
            const int pictureRow=topCue?384:1772;
            for(int y=pictureRow;y<pictureRow+4;++y)for(int x=1600;x<1632;++x)
                f.pixels[size_t(y)*3840+x]=f.Word(700);
            auto current=f.MeasureIndependent(2);
            if(topCue){current.pictureBottom=2160;current.barEvidence.bottom=2160;}
            else {current.pictureTop=0;current.barEvidence.top=0;}
            auto p=SubtitleBoxLookahead::Resolve(&current,1,7,9);
            const auto proof=guard.Prepare(p,f.Native(),f.base,250,41.708);
            Assert::IsTrue(proof.valid && proof.localGlyphsOnly,
                L"New palette-matching picture pixels inside the wide comparison ROI are not new caption ink.");
            Assert::IsFalse(proof.backingVerifiedBounds.Valid());
            tracker.RefreshReferencePixels(p,f.Native());
            const auto accepted=tracker.Consume(p,250,41.708,nullptr,false,false,&proof);
            Assert::IsTrue(accepted.detected && accepted.held);Assert::AreEqual(initial.cue,accepted.cue);
            auto absent=p;absent.current.text={};absent.text={};absent.current.ink.reset();
            if(topCue){absent.current.pictureTop=0;absent.current.pictureBottom=1776;}
            else {absent.current.pictureTop=384;absent.current.pictureBottom=2160;}
            const auto negative=before.Prepare(absent,f.Native(),f.base,250,41.708);
            Assert::IsFalse(negative.valid);Assert::AreEqual("new-ink-outside-cue",negative.reason,
                L"The current-positive picture exclusion does not weaken the missing-detector path.");
            const int barRow=topCue?380:1776;
            for(int y=barRow;y<barRow+4;++y)for(int x=1600;x<1632;++x)
                f.pixels[size_t(y)*3840+x]=f.Word(700);
            p.current.identity=Identity(3);p.current.identity.transportGeneration=2;
            p.current.sharedPicture.identity=p.current.identity;
            const auto extra=guard.Prepare(p,f.Native(),f.base,250,41.708);
            Assert::IsFalse(extra.valid);Assert::AreEqual("new-ink-outside-cue",extra.reason);
            Assert::AreEqual(1600,extra.mismatchX);Assert::AreEqual(topCue?barRow+3:barRow,extra.mismatchY);
            Assert::AreEqual(0u,extra.mismatchBandMask);
            Assert::AreEqual(6u,extra.mismatchPixelMask);
        }
    }
    TEST_METHOD(NativeBarCuePipelineReprovesBackingForHeldRawPositiveGlyphContinuity) {
        for(auto format:{AnalysisLumaFormat::P010,AnalysisLumaFormat::P210,AnalysisLumaFormat::DecodedDolbyVision422}) {
            NativeBarCueFixture f(format);f.AddRoundedLipAndHollowGlyphs();
            const SubtitleBoxObservation observed[2]={f.MeasureIndependent(1),f.MeasureIndependent(2)};
            auto preview=SubtitleBoxLookahead::Resolve(observed,2,7,9);
            Assert::IsTrue(preview.available && preview.current.text.detected);
            Assert::AreEqual(384,preview.current.pictureTop);Assert::AreEqual(1776,preview.current.pictureBottom);
            Assert::IsFalse(preview.current.text.sourcePanel.Valid());
            SubtitleBoxPresentation tracker;SubtitleCueContinuationGuard guard;
            SubtitlePaddingGuard padding;SubtitleCutPastePresentation compositor;SubtitleLayoutAnchor layout;
            SubtitleBackingLipContinuity lipContinuity;
            const SubtitleBoxPadding requested{72,34,24};const SubtitleBoxRect visible{0,388,3840,1772};
            const auto prepare=[&](const SubtitleBoxResult& text,const SubtitleBoxPreview& p,const SubtitleCueContinuation* proof) {
                const auto safe=padding.Consume(text,p,requested,{},proof);
                auto move=compositor.Consume(text,p,safe,25,nullptr,proof);
                move=ApplySubtitleTextReduction(FitSubtitleToVisiblePicture(move,visible,25),30,safe,true,false);
                move=layout.Consume(move,text,p,safe,25,false);
                return PreserveExtendedSubtitleBackingWidth(move,safe,true);
            };
            tracker.RefreshReferencePixels(preview,f.Native());
            const auto initial=tracker.Consume(preview,250,41.708);
            Assert::IsTrue(initial.detected && !initial.held);
            Assert::IsTrue(guard.Remember(preview,initial,f.base,f.Native()));
            auto move=prepare(initial,preview,nullptr);Assert::IsTrue(move.valid && !move.generatedCleanup.Valid());
            auto lip=lipContinuity.Consume(f.Native(),preview,initial,preview.current.identity,7,9,65536,&move);
            Assert::IsTrue(lip.valid && !lip.revalidatedOutline);
            const auto firstCleanup=lip.cleanup;
            const auto firstDestination=move.destination;
            for(uint64_t seq=2;seq<=32;++seq) {
                if(seq==32) {
                    auto negativeGuard=guard;auto negative=f.MeasureIndependent(seq);
                    negative.pictureBottom=2160;negative.barEvidence.bottom=2160;
                    negative.text={};negative.ink.reset();
                    auto negativePreview=SubtitleBoxLookahead::Resolve(&negative,1,7,9);
                    const auto absent=negativeGuard.Prepare(negativePreview,f.Native(),f.base,250,41.708);
                    Assert::IsFalse(absent.valid);
                    Assert::AreEqual("lease-expired",absent.reason,L"Current positives did not renew the missing-detector lease.");
                    auto changedGuard=guard;
                    for(int y=1936;y<2028;++y)for(int x=1316;x<1364;++x)
                        f.pixels[size_t(y)*3840+x]=f.Word(64);
                    auto changed=f.MeasureIndependent(seq);changed.pictureTop=0;changed.barEvidence.top=0;
                    const auto changedPreview=SubtitleBoxLookahead::Resolve(&changed,1,7,9);
                    const auto stale=changedGuard.Prepare(changedPreview,f.Native(),f.base,250,41.708);
                    Assert::IsFalse(stale.valid,L"A late changed glyph cannot borrow more than one second of prior current positives.");
                    for(int y=1936;y<2028;++y)for(int x=1316;x<1364;++x)
                        f.pixels[size_t(y)*3840+x]=f.Word(x>=1328 && x<1352 && y>=1948 && y<2016?64:700);
                }
                auto current=f.MeasureIndependent(seq);
                if(seq!=32) {current.pictureTop=0;current.barEvidence.top=0;current.independentBarAnalysis=false;}
                auto p=SubtitleBoxLookahead::Resolve(&current,1,7,9);
                SubtitleCueContinuation proof;
                if(guard.NeedsCurrentProof(p))proof=guard.Prepare(p,f.Native(),f.base,250,41.708);
                const auto* currentProof=proof.valid?&proof:nullptr;
                tracker.RefreshReferencePixels(p,f.Native());
                const auto accepted=tracker.Consume(p,250,41.708,nullptr,false,false,currentProof);
                Assert::IsTrue(accepted.detected);Assert::AreEqual(initial.cue,accepted.cue);
                Assert::AreEqual(seq!=32,accepted.held);
                if(seq!=32) {
                    Assert::IsTrue(proof.valid && proof.localGlyphsOnly && proof.ink && proof.sampledBounds.Valid());
                    Assert::IsFalse(proof.ink->rawEvidenceComplete,L"The real continuation certificate covers only its bounded native ROI.");
                    if(seq>=26)Assert::IsTrue(proof.elapsedMs>1000,L"Current positive pixels remain verified beyond the detector-miss grace.");
                }
                move=prepare(accepted,p,currentProof);Assert::IsTrue(move.valid && !move.generatedCleanup.Valid());
                Assert::IsTrue(SubtitleCueContinuation::SameRect(firstDestination,move.destination));
                lip=lipContinuity.Consume(f.Native(),p,accepted,current.identity,7,9,65536,&move,currentProof);
                Assert::IsTrue(lip.valid && lip.revalidatedOutline && lip.pixelInspectionPerformed);
                Assert::IsTrue(SubtitleCueContinuation::SameRect(firstCleanup,lip.cleanup));
                const auto composed=ApplyCurrentSubtitleBackingLip(move,lip,current.identity,7,9);
                Assert::IsTrue(SubtitleCueContinuation::SameRect(firstCleanup,composed.generatedCleanup));
                Assert::AreEqual(1776,p.current.pictureBottom);Assert::AreEqual(1776,composed.pictureBottom);
                Assert::AreEqual(seq==32?384:0,p.current.pictureTop);
            }
        }
    }
    TEST_METHOD(NativeBarCueBackingBridgeRejectsMissingStaleOrUnprovedOwnership) {
        for(int fault=0;fault<9;++fault) {
            NativeBarCueFixture f;f.AddRoundedLipAndHollowGlyphs();
            const SubtitleBoxObservation observed[2]={f.MeasureIndependent(1),f.MeasureIndependent(2)};
            const auto preview=SubtitleBoxLookahead::Resolve(observed,2,7,9);
            SubtitleBoxPresentation tracker;SubtitleCueContinuationGuard guard;
            const auto initial=tracker.Consume(preview);Assert::IsTrue(initial.detected);
            Assert::IsTrue(guard.Remember(preview,initial,f.base,f.Native()));
            if(fault==5)f.pixels[size_t(1772)*3840+1920]=f.Word(300);
            auto current=f.MeasureIndependent(2);current.pictureTop=0;current.barEvidence.top=0;current.independentBarAnalysis=false;
            auto p=SubtitleBoxLookahead::Resolve(&current,1,7,9);
            auto proof=guard.Prepare(p,f.Native(),f.base,250,41.708);
            Assert::IsTrue(proof.valid && proof.localGlyphsOnly);
            const auto held=tracker.Consume(p,250,41.708,nullptr,false,false,&proof);
            Assert::IsTrue(held.detected && held.held);
            const SubtitleBoxRect visible{0,388,3840,1772};
            SubtitleCutPastePresentation compositor;
            compositor.Consume(initial,preview,{},25);
            const auto move=FitSubtitleToVisiblePicture(compositor.Consume(held,p,{},25,nullptr,&proof),visible,25);
            Assert::IsTrue(move.valid && !move.generatedCleanup.Valid());
            const auto* certificate=&proof;
            if(fault==0)certificate=nullptr;
            if(fault==1)--proof.identity.acceptedSequence;
            if(fault==2)proof.localGlyphsOnly=false;
            if(fault==3) {p.current.text.detected=false;p.current.ink.reset();}
            if(fault==4)p.current.barEvidence.bottomRevalidatedAtReference=true;
            // Fault 5 changed native backing before the current measurement and
            // glyph proof; unchanged glyph ownership still cannot authorize cleanup.
            if(fault==6) {p.current.text.signature[0]^=1u;p.current.text.anchorSignature[0]^=1u;}
            if(fault==7)++proof.policyGeneration;
            if(fault==8)proof.sampledBounds.bottom=1930;
            const auto lip=ProveCurrentSubtitleBackingLip(f.Native(),p,held,current.identity,7,9,65536,nullptr,&move,certificate);
            Assert::IsFalse(lip.valid,L"A glyph continuity token cannot replace current ownership, raw bar or native body proof.");
            Assert::IsFalse(ApplyCurrentSubtitleBackingLip(move,lip,current.identity,7,9).generatedCleanup.Valid());
        }
    }
    TEST_METHOD(NativeBarCueContinuityMirrorsTheRawPositiveOppositeEdgeCase) {
        NativeBarCueFixture f;
        for(int y=0;y<1080;++y)for(int x=0;x<3840;++x)
            std::swap(f.pixels[size_t(y)*3840+x],f.pixels[size_t(2159-y)*3840+x]);
        auto& o=f.acquired.current;
        const auto mirror=[](SubtitleBoxRect r) {return SubtitleBoxRect{r.left,2160-r.bottom,r.right,2160-r.top};};
        o.text.bounds=mirror(o.text.bounds);o.text.lineBounds[0]=mirror(o.text.lineBounds[0]);
        auto ink=std::make_shared<SubtitleInkSnapshot>(*o.ink);
        std::fill(ink->rawInk.begin(),ink->rawInk.end(),0);std::fill(ink->ownedInk.begin(),ink->ownedInk.end(),0);
        std::fill(ink->blackBacking.begin(),ink->blackBacking.end(),0);
        for(int y=0;y<540;++y)for(int x=0;x<960;++x) {
            const size_t i=size_t(y)*960+x;const uint64_t bit=uint64_t(1)<<(i%64);
            const int value=f.pixels[size_t(y*4)*3840+x*4]>>6;
            if(value>=500) {ink->rawInk[i/64]|=bit;ink->ownedInk[i/64]|=bit;}
            if(value<=96)ink->blackBacking[i/64]|=bit;
        }
        o.ink=ink;f.acquired.text=o.text;
        SubtitleCueContinuationGuard guard;Assert::IsTrue(guard.Remember(f.acquired,f.acquired.text,f.base,f.Native()));
        auto current=f.acquired;current.current.identity=Identity(2);current.current.identity.transportGeneration=2;
        current.current.sharedPicture.identity=current.current.identity;current.current.pictureBottom=2160;
        current.current.barEvidence.bottom=2160;current.current.independentBarAnalysis=false;
        Assert::IsTrue(guard.NeedsCurrentProof(current));
        const auto proof=guard.Prepare(current,f.Native(),f.base,250,41.708);
        Assert::IsTrue(proof.valid && proof.localGlyphsOnly);
        Assert::AreEqual(384,proof.pictureTop);Assert::AreEqual(1776,proof.pictureBottom);
        Assert::AreEqual(2160,current.current.pictureBottom);
    }
    TEST_METHOD(NativeBarCueContinuityRejectsChangedGlyphsBackingAndNewInk) {
        for(int fault=0;fault<6;++fault) {
            NativeBarCueFixture f;SubtitleCueContinuationGuard guard;
            Assert::IsTrue(guard.Remember(f.acquired,f.acquired.text,f.base,f.Native()));
            auto current=f.OppositeMissing(2);
            if(fault==0)for(int y=1936;y<2028;++y)for(int x=1316;x<2516;++x)
                f.pixels[size_t(y)*3840+x]=uint16_t(64<<6);
            if(fault==1)for(int y=1936;y<2028;++y)for(int x=1316;x<1328;++x)
                f.pixels[size_t(y)*3840+x]=uint16_t(64<<6);
            if(fault==2)for(int y=1936;y<2028;++y)for(int x=1332;x<1344;++x)
                f.pixels[size_t(y)*3840+x]=uint16_t(600<<6);
            if(fault==3)for(int y=2072;y<2112;++y)for(int x=1500;x<1540;++x)
                f.pixels[size_t(y)*3840+x]=uint16_t(600<<6);
            if(fault==4) {current.current.text.lineCount=2;current.text=current.current.text;}
            if(fault==5)for(int y=1932;y<2032;++y)for(int x=1312;x<2520;++x)
                if(f.pixels[size_t(y)*3840+x]<(500<<6))f.pixels[size_t(y)*3840+x]=uint16_t(300<<6);
            Assert::IsFalse(guard.Prepare(current,f.Native(),f.base,250,41.708).valid);
        }
    }
    TEST_METHOD(NativeBarCueContinuityRejectsGapsCutsEpochAndCueSideChanges) {
        for(int fault=0;fault<25;++fault) {
            NativeBarCueFixture f;SubtitleCueContinuationGuard guard;
            Assert::IsTrue(guard.Remember(f.acquired,f.acquired.text,f.base,f.Native()));
            auto current=f.OppositeMissing(fault==0?3:2);auto source=f.Native();auto base=f.base;
            if(fault==1)current.current.discontinuity=true;
            if(fault==2)++current.current.identity.sourceFormatGeneration;
            if(fault==3)++current.current.identity.analysisDomainKey;
            if(fault==4)++current.current.identity.viewportGeneration;
            if(fault==5)++current.continuityGeneration;
            if(fault==6)++base.bottom;
            if(fault==7)current.current.pictureBottom=1772;
            if(fault==8)++source.generation;
            if(fault==9)++current.current.identity.transportGeneration;
            if(fault==10)++current.current.identity.rendererGeneration;
            if(fault==11)++current.policyGeneration;
            if(fault==12)current.current.text.workLimit=true;
            if(fault==13)current.current.scriptHint=SubtitleScriptHint::Arabic;
            if(fault==14)current.current.identity.sourceFrameNumber=f.acquired.current.identity.sourceFrameNumber;
            if(fault==15)current.current.identity.captureTimestamp=f.acquired.current.identity.captureTimestamp;
            if(fault==16)current.current.text.held=true;
            if(fault==17)current.current.text.confirmationPending=true;
            if(fault==18)current.current.text.revised=true;
            if(fault==19)current.current.cadenceSkipped=true;
            if(fault==20 || fault==21) {
                auto ink=std::make_shared<SubtitleInkSnapshot>(*current.current.ink);
                if(fault==20)ink->rawEvidenceComplete=false;
                if(fault==21)ink->paletteValid=false;
                current.current.ink=ink;
            }
            if(fault==22)current.current.pendingRefresh=true;
            if(fault==23)current.current.analysisRefresh=true;
            if(fault==24)current.current.ink.reset();
            Assert::IsFalse(guard.Prepare(current,source,base,250,41.708).valid);
        }
    }
    TEST_METHOD(NativeBarCueCandidateDoesNotBorrowPictureCaptureOrBackingAuthority) {
        for(int fault=0;fault<4;++fault) {
            NativeBarCueFixture f;auto& text=f.acquired.current.text;
            if(fault==0)text.sourcePanel={1300,1750,2530,1800};
            if(fault==1)text.capturePanel={1300,1750,2530,1800};
            if(fault==2)text.provenSourcePanel={1300,1750,2530,1800};
            if(fault==3)text.lineBounds[0].top=1774;
            f.acquired.text=text;SubtitleCueContinuationGuard guard;
            Assert::IsFalse(guard.Remember(f.acquired,text,f.base,f.Native()));
            Assert::AreEqual("native-base-physical-edge-mismatch",guard.LastSeedReason());
        }
    }
    TEST_METHOD(NativeBarCueCurrentPositiveProofOutlastsGraceWithoutRenewingNegativeLease) {
        NativeBarCueFixture f;SubtitleCueContinuationGuard guard;
        Assert::IsTrue(guard.Remember(f.acquired,f.acquired.text,f.base,f.Native()));
        for(uint64_t sequence=2;sequence<=30;++sequence) {
            const auto current=f.OppositeMissing(sequence);
            const auto proof=guard.Prepare(current,f.Native(),f.base,250,50);
            Assert::IsTrue(proof.valid && proof.localGlyphsOnly);
            const auto repeated=guard.Prepare(current,f.Native(),f.base,250,50);
            Assert::AreEqual(proof.elapsedMs,repeated.elapsedMs);
            Assert::IsFalse(guard.Remember(current,proof.accepted,f.base,f.Native()));
        }
        auto negative=f.OppositeMissing(31);negative.current.pictureTop=384;negative.current.pictureBottom=2160;
        negative.current.text={};negative.text={};negative.current.ink.reset();
        const auto expired=guard.Prepare(negative,f.Native(),f.base,250,50);
        Assert::IsFalse(expired.valid);Assert::AreEqual("lease-expired",expired.reason);
    }
    TEST_METHOD(InkMatchDiagnosticsDistinguishUnavailableContextFromComparedGlyphs) {
        ContinuationFixture f;
        auto current=f.acquired.current;current.pictureTop=0;
        SubtitleBoxLookahead::InkMatchDiagnostics diagnostic;
        Assert::IsFalse(SubtitleBoxLookahead::ConfidentSameInk(f.acquired.current,current,&diagnostic));
        Assert::IsTrue((diagnostic.contextMismatch&256u)!=0);
        Assert::IsFalse(diagnostic.pixelComparisonPerformed);
        current=f.acquired.current;current.ink.reset();
        Assert::IsFalse(SubtitleBoxLookahead::ConfidentSameInk(f.acquired.current,current,&diagnostic));
        Assert::AreEqual(0u,diagnostic.contextMismatch);Assert::IsTrue((diagnostic.preconditionFailure&2u)!=0);
        Assert::IsFalse(diagnostic.pixelComparisonPerformed);
        Assert::IsTrue(SubtitleBoxLookahead::ConfidentSameInk(f.acquired.current,f.acquired.current,&diagnostic));
        Assert::IsTrue(diagnostic.pixelComparisonPerformed);
    }
    TEST_METHOD(ContinuationRevalidatesMirroredMissingTopEdge) {
        ContinuationFixture f;
        // Mirror the source cue into the top letterbox and update the accepted
        // current-frame measurements while preserving the same physical base.
        const auto original=f.pixels;
        for(int y=0;y<360;++y)for(int x=0;x<640;++x)
            f.pixels[size_t(y)*640+x]=original[size_t(359-y)*640+x];
        auto& observation=f.acquired.current;
        observation.text.bounds={236,32,395,54};
        observation.text.lineBounds[0]={240,36,391,50};
        observation.text.sourcePanel=observation.text.capturePanel=observation.text.bounds;
        f.acquired.text=observation.text;
        auto ink=std::make_shared<SubtitleInkSnapshot>(*observation.ink);
        std::fill(ink->rawInk.begin(),ink->rawInk.end(),0);
        std::fill(ink->ownedInk.begin(),ink->ownedInk.end(),0);
        std::fill(ink->blackBacking.begin(),ink->blackBacking.end(),0);
        for(int y=0;y<360;++y)for(int x=0;x<640;++x) {
            const size_t i=size_t(y)*640+x;const uint64_t bit=uint64_t(1)<<(i%64);
            const int value=f.pixels[i]>>6;
            if(value>=ink->inkFloor) {ink->rawInk[i/64]|=bit;ink->ownedInk[i/64]|=bit;}
            if(value<=ink->blackLimit)ink->blackBacking[i/64]|=bit;
        }
        observation.ink=ink;
        SubtitleCueContinuationGuard guard;
        Assert::IsTrue(guard.Remember(f.acquired,f.acquired.text,f.base,f.Native()));
        auto missing=f.acquired;
        missing.current.identity=Identity(2);missing.current.identity.transportGeneration=2;
        missing.current.sharedPicture.identity=missing.current.identity;
        missing.current.pictureTop=0;missing.current.text={};missing.current.text.diagnosticReason="no-bright-ink";
        missing.current.ink.reset();missing.text={};missing.currentLinesConfirmed=false;missing.matchingFrames=0;
        const auto proof=guard.Prepare(missing,f.Native(),f.base,250,40);
        Assert::IsTrue(proof.valid);Assert::AreEqual(45,proof.pictureTop);Assert::AreEqual(315,proof.pictureBottom);
        Assert::AreEqual(f.acquired.text.cue,proof.accepted.cue);
        Assert::AreEqual(0,missing.current.pictureTop);Assert::IsFalse(missing.current.text.detected);
        Assert::IsTrue(missing.current.ink==nullptr);
    }
    TEST_METHOD(LocalCrossingCueRequiresCurrentBarSamplesAndPictureBackingSeparately) {
        ContinuationFixture f;SubtitleCueContinuationGuard guard;
        SubtitleCutPastePresentation compositor;
        SubtitleBoxPresentation presentation;
        auto& first=f.acquired.current;
        first.sharedNativeGeometry=first.glyphLocalBottom=true;
        first.glyphLocalVerifiedBounds=first.text.bounds;
        first.glyphSupportIdentity=first.identity;
        first.glyphSupportPolicy=first.policyGeneration;first.glyphSupportContinuity=first.continuityGeneration;
        first.glyphSupportTop=first.pictureTop;first.glyphSupportBottom=first.pictureBottom;
        first.text.sourcePanel.bottom=first.pictureBottom;
        f.acquired.text=first.text;
        const auto acquired=presentation.Consume(f.acquired);
        Assert::IsTrue(guard.Remember(f.acquired,acquired,f.base,f.Native()));
        const auto original=compositor.Consume(acquired,f.acquired);
        Assert::IsTrue(original.valid && original.generatedCleanup.Valid());
        auto current=f.Missing(2);
        auto& c=current.current;
        c.pictureBottom=f.base.bottom;c.glyphLocalBottom=false;c.glyphLocalVerifiedBounds={};
        auto ink=std::make_shared<SubtitleInkSnapshot>(*first.ink);
        std::fill(ink->ownedInk.begin(),ink->ownedInk.end(),0);c.ink=ink;
        const auto proof=guard.Prepare(current,f.Native(),f.base,90,40);
        Assert::IsTrue(proof.valid && proof.ink==c.ink && proof.acquisitionInk!=nullptr);
        const auto held=presentation.Consume(current,90,40,nullptr,false,false,&proof);
        Assert::IsTrue(held.detected && held.held);
        for(int i=0;i<3;++i) {
            auto insufficient=proof;
            if(i==0)--insufficient.backingVerifiedBounds.bottom;
            if(i==1)--insufficient.sampledBounds.bottom;
            if(i==2)++insufficient.identity.acceptedSequence;
            auto check=compositor;
            Assert::IsFalse(check.Consume(held,current,{},0,nullptr,&insufficient).valid);
        }
        for(int repeat=0;repeat<2;++repeat) {
            auto placed=compositor.Consume(held,current,{},0,nullptr,&proof);
            Assert::IsTrue(placed.valid);
            Assert::IsTrue(SubtitleCueContinuation::SameRect(placed.generatedCleanup,original.generatedCleanup));
            Assert::IsTrue(SubtitleCueContinuation::SameRect(placed.content,original.content));
            Assert::IsTrue(SubtitleCueContinuation::SameRect(placed.destination,original.destination));
            Assert::AreEqual(f.base.bottom,placed.generatedCleanup.bottom);
        }
    }
    TEST_METHOD(CertifiedCueCoverageMissOnlyRetriesWithNewCurrentProof) {
        ContinuationFixture f;
        SubtitleCueContinuationGuard guard;
        SubtitleCutPastePresentation compositor;
        SubtitleBoxPresentation presentation;
        auto& first=f.acquired.current;
        first.sharedNativeGeometry=first.sharedNativePhysicalSupport=true;
        first.barEvidence.available=true;first.barEvidence.top=first.pictureTop;
        first.barEvidence.bottom=first.pictureBottom;
        first.glyphLocalVerifiedBounds=first.text.bounds;first.glyphSupportIdentity=first.identity;
        first.glyphSupportPolicy=first.policyGeneration;first.glyphSupportContinuity=first.continuityGeneration;
        first.glyphSupportTop=first.pictureTop;first.glyphSupportBottom=first.pictureBottom;
        const auto acquired=presentation.Consume(f.acquired);
        Assert::IsTrue(guard.Remember(f.acquired,acquired,f.base,f.Native()));
        const auto original=compositor.Consume(acquired,f.acquired);
        Assert::IsTrue(original.valid && original.content.Valid());
        for(uint64_t sequence:{2u,3u}) {
            auto current=f.Missing(sequence);
            current.current.pictureBottom=f.base.bottom;current.current.barEvidence.bottom=current.current.height;
            current.current.sharedNativePhysicalSupport=false;current.current.glyphLocalVerifiedBounds={};
            auto ink=std::make_shared<SubtitleInkSnapshot>(*first.ink);
            std::fill(ink->ownedInk.begin(),ink->ownedInk.end(),0);
            // The scene moves above the stationary cue.
            const auto pixel=size_t(300)*640+230+sequence;
            ink->rawInk[pixel/64]|=uint64_t(1)<<(pixel%64);
            current.current.ink=ink;
            auto proof=guard.Prepare(current,f.Native(),f.base,90,40);
            Assert::IsTrue(proof.valid);
            const auto held=presentation.Consume(current,90,40,nullptr,false,false,&proof);
            Assert::IsTrue(held.detected && held.held);
            if(sequence==2) {
                // Model a current proof whose backing ends inside the saved panel.
                proof.backingVerifiedBounds.right=proof.backingVerifiedBounds.left+1;
                for(int repeat=0;repeat<3;++repeat) {
                    Assert::IsFalse(compositor.Consume(held,current,{},0,nullptr,&proof).valid);
                    const auto flags=compositor.LastRejectFlags();
                    Assert::IsTrue((flags & SubtitleCutPastePresentation::ContinuationPanelCoverage)!=0);
                    Assert::IsTrue((flags & ~(SubtitleCutPastePresentation::ContinuationPanelCoverage|
                        SubtitleCutPastePresentation::ContinuationCleanupCoverage))==0);
                }
            } else {
                auto wrongEpoch=compositor;
                auto wrongProof=proof;
                ++wrongProof.continuityGeneration;
                Assert::IsFalse(wrongEpoch.Consume(held,current,{},0,nullptr,&wrongProof).valid);
                Assert::IsFalse(wrongEpoch.Consume(held,current,{},0,nullptr,&proof).valid);
                for(int repeat=0;repeat<2;++repeat) {
                    const auto restored=compositor.Consume(held,current,{},0,nullptr,&proof);
                    Assert::IsTrue(restored.valid);
                    Assert::IsTrue(SubtitleCueContinuation::SameRect(original.destination,restored.destination));
                    Assert::IsTrue(SubtitleCueContinuation::SameRect(original.content,restored.content));
                    Assert::IsTrue(SubtitleCueContinuation::SameRect(original.generatedCleanup,restored.generatedCleanup));
                    Assert::IsTrue(proof.ink==current.current.ink);
                }
            }
        }
    }
    TEST_METHOD(SharedPictureContinuesEstablishedCueOnCurrentWorkerInkDuringGroupingMiss) {
        ContinuationFixture f;SubtitleCueContinuationGuard guard;
        SubtitleBoxPresentation presentation;SubtitleCutPastePresentation compositor;
        auto& first=f.acquired.current;
        first.sharedNativeGeometry=first.sharedNativePhysicalSupport=true;
        first.barEvidence.available=true;first.barEvidence.top=first.pictureTop;
        first.barEvidence.bottom=first.pictureBottom;
        first.glyphLocalVerifiedBounds=first.text.bounds;first.glyphSupportIdentity=first.identity;
        first.glyphSupportPolicy=first.policyGeneration;first.glyphSupportContinuity=first.continuityGeneration;
        first.glyphSupportTop=first.pictureTop;first.glyphSupportBottom=first.pictureBottom;
        const auto acquired=presentation.Consume(f.acquired);
        Assert::IsTrue(acquired.detected && guard.Remember(f.acquired,acquired,f.base,f.Native()));
        const auto original=compositor.Consume(acquired,f.acquired);
        Assert::IsTrue(original.valid);
        auto miss=[&](uint64_t sequence) {
            auto p=f.Missing(sequence);
            // The accepted native picture is still in use while the subtitle
            // sampler has lost the bottom bar and cannot group the caption.
            p.current.pictureBottom=f.base.bottom;p.current.barEvidence.bottom=p.current.height;
            p.current.sharedNativePhysicalSupport=false;p.current.glyphLocalVerifiedBounds={};
            auto ink=std::make_shared<SubtitleInkSnapshot>(*first.ink);
            std::fill(ink->ownedInk.begin(),ink->ownedInk.end(),0);
            // Moving foreground next to the backing changes independently.
            const size_t pixel=size_t(300)*640+230+sequence;
            ink->rawInk[pixel/64]|=uint64_t(1)<<(pixel%64);
            p.current.ink=ink;
            return p;
        };
        for(int i=0;i<5;++i) {
            auto cursor=guard;auto p=miss(2);
            auto changed=std::make_shared<SubtitleInkSnapshot>(*p.current.ink);
            if(i==0)std::fill(changed->rawInk.begin(),changed->rawInk.end(),0);
            if(i==1)std::fill(changed->blackBacking.begin(),changed->blackBacking.end(),0);
            if(i==2)changed->inkU+=128;
            if(i==3)p.current.discontinuity=true;
            if(i==4)p.current.cadenceSkipped=true;
            p.current.ink=changed;
            Assert::IsFalse(cursor.Prepare(p,f.Native(),f.base,90,40).valid);
        }
        for(uint64_t sequence:{2u,3u}) {
            auto p=miss(sequence);
            Assert::IsTrue(guard.NeedsCurrentProof(p));
            const auto proof=guard.Prepare(p,f.Native(),f.base,90,40);
            Assert::IsTrue(proof.valid);
            Assert::IsTrue(proof.ink==p.current.ink);
            Assert::IsFalse(p.current.ink->Get(240,310,true));
            Assert::IsTrue(proof.OwnsCurrentSample(240,310));
            Assert::IsFalse(proof.OwnsCurrentSample(244,315));
            Assert::IsFalse(proof.OwnsCurrentSample(1,1));
            Assert::IsTrue(proof.samples>0 && proof.samples<=65536);
            Assert::AreEqual("current-worker-cue-pixels",proof.reason);
            const auto held=presentation.Consume(p,90,40,nullptr,false,false,&proof);
            Assert::IsTrue(held.detected && held.held);Assert::AreEqual(acquired.cue,held.cue);
            const auto draw=compositor.Consume(held,p,{},0,nullptr,&proof);
            Assert::IsTrue(draw.valid);
            Assert::IsTrue(SubtitleCueContinuation::SameRect(original.source,draw.source));
            Assert::IsTrue(SubtitleCueContinuation::SameRect(original.destination,draw.destination));
            const auto repeated=guard.Prepare(p,f.Native(),f.base,90,40);
            Assert::IsTrue(repeated.valid && repeated.elapsedMs==proof.elapsedMs);
            Assert::IsTrue(presentation.Consume(p,90,40,nullptr,false,false,&repeated).held);
            auto stale=proof;++stale.identity.acceptedSequence;
            auto separated=compositor;Assert::IsFalse(separated.Consume(held,p,{},0,nullptr,&stale).valid);
        }
        auto exhausted=guard;
        Assert::IsFalse(exhausted.Prepare(miss(4),f.Native(),f.base,90,40).valid);
        auto restored=f.acquired;restored.current.identity=miss(4).current.identity;
        restored.current.sharedPicture.identity=restored.current.glyphSupportIdentity=restored.current.identity;
        const auto live=presentation.Consume(restored);
        Assert::IsTrue(live.detected && !live.held);Assert::AreEqual(acquired.cue,live.cue);
        Assert::IsTrue(compositor.Consume(live,restored).valid);
    }
    TEST_METHOD(WorkerContinuationRequiresExactAcceptedTemplateAndCurrentMovie) {
        for(bool p210:{false,true}) {
            ContinuationFixture f(p210);
            auto worker=std::make_unique<SubtitleWorkerPresentation>();
            auto tracker=std::make_unique<SubtitleBoxPresentation>();
            auto measurement=f.acquired.current;
            measurement.text.cue=873;
            worker->After(f.Native(),measurement,40);
            Assert::IsTrue(measurement.workerHasReference);
            const auto accepted=tracker->Consume(f.acquired);
            Assert::IsTrue(accepted.detected);
            auto missing=f.Missing(2);
            worker->After(f.Native(),missing.current,40);
            Assert::IsTrue(missing.current.workerContinuation && missing.current.workerContinuation->valid);
            SubtitleCueContinuation proof;
            auto other=f.base;other.bottom--;
            Assert::IsFalse(tracker->AdoptWorkerContinuation(missing,other,250,proof));
            Assert::IsFalse(tracker->AdoptWorkerContinuation(missing,f.base,0,proof));
            ++missing.current.continuityGeneration;
            Assert::IsFalse(tracker->AdoptWorkerContinuation(missing,f.base,250,proof));
            --missing.current.continuityGeneration;
            ++missing.current.identity.sourceFrameNumber;
            Assert::IsFalse(tracker->AdoptWorkerContinuation(missing,f.base,250,proof));
            --missing.current.identity.sourceFrameNumber;
            Assert::IsTrue(tracker->AdoptWorkerContinuation(missing,f.base,250,proof));
            Assert::AreEqual(accepted.cue,proof.accepted.cue);
            Assert::IsTrue(proof.samples>0 && proof.samples<=65536);
            tracker->RefreshReferencePixels(missing,f.Native(),true);
            Assert::AreEqual(0u,tracker->ReferenceSampleCount());
            const auto held=tracker->Consume(missing,250,40,nullptr,false,false,&proof);
            Assert::IsTrue(held.detected && held.held && held.cue==accepted.cue);
            Assert::IsFalse(tracker->AdoptWorkerContinuation(missing,f.base,250,proof));
            tracker->Reset();
            Assert::IsFalse(tracker->AdoptWorkerContinuation(missing,f.base,250,proof));
            auto next=f.Missing(3);
            std::fill(f.pixels.begin(),f.pixels.begin()+640*360,uint16_t(12<<6));
            worker->After(f.Native(),next.current,40);
            Assert::IsFalse(next.current.workerContinuation && next.current.workerContinuation->valid);
        }
    }
    TEST_METHOD(PresentationConsumeKeepsCueAndGeometryAcrossMissingEdgeAndRecovery) {
        ContinuationFixture f;SubtitleCueContinuationGuard guard;
        SubtitleBoxPresentation presentation;SubtitleCutPastePresentation compositor;
        const auto accepted=presentation.Consume(f.acquired);
        Assert::IsTrue(accepted.detected);Assert::IsFalse(accepted.held);
        Assert::IsTrue(guard.Remember(f.acquired,accepted,f.base,f.Native()));
        const auto initialGeometry=compositor.Consume(accepted,f.acquired);
        Assert::IsTrue(initialGeometry.valid);

        auto missing=f.Missing(2);const auto rawMissing=missing;
        const auto proof=guard.Prepare(missing,f.Native(),f.base,250,40);
        Assert::IsTrue(proof.valid);
        const auto continued=presentation.Consume(missing,250,40,nullptr,false,false,&proof);
        Assert::IsTrue(continued.detected);Assert::IsTrue(continued.held);
        Assert::AreEqual(accepted.cue,continued.cue);
        Assert::AreEqual(std::string("current-cue-missing-edge"),std::string(presentation.DecisionReason()));
        const auto continuedGeometry=compositor.Consume(continued,missing,{},0,nullptr,&proof);
        Assert::IsTrue(continuedGeometry.valid);
        Assert::IsTrue(SubtitleCueContinuation::SameRect(initialGeometry.source,continuedGeometry.source));
        Assert::IsTrue(SubtitleCueContinuation::SameRect(initialGeometry.destination,continuedGeometry.destination));
        Assert::IsTrue(SubtitleCueContinuation::SameRect(initialGeometry.generatedCleanup,continuedGeometry.generatedCleanup));
        Assert::AreEqual(360,missing.current.pictureBottom);Assert::IsTrue(missing.current.ink==nullptr);
        Assert::IsFalse(missing.current.text.detected);Assert::IsFalse(missing.text.detected);
        Assert::AreEqual(rawMissing.current.pictureBottom,missing.current.pictureBottom);
        Assert::IsTrue(rawMissing.current.ink==missing.current.ink);

        auto recovered=f.acquired;recovered.current.identity=Identity(3);
        recovered.current.identity.transportGeneration=2;recovered.current.sharedPicture.identity=recovered.current.identity;
        const auto normal=presentation.Consume(recovered);
        Assert::IsTrue(normal.detected);Assert::IsFalse(normal.held);
        Assert::AreEqual(accepted.cue,normal.cue);
        Assert::AreEqual(std::string("detected"),std::string(presentation.DecisionReason()));
        const auto recoveredGeometry=compositor.Consume(normal,recovered);
        Assert::IsTrue(recoveredGeometry.valid);
        Assert::IsTrue(SubtitleCueContinuation::SameRect(initialGeometry.source,recoveredGeometry.source));
        Assert::IsTrue(SubtitleCueContinuation::SameRect(initialGeometry.destination,recoveredGeometry.destination));
        Assert::IsTrue(SubtitleCueContinuation::SameRect(initialGeometry.generatedCleanup,recoveredGeometry.generatedCleanup));
    }
    TEST_METHOD(PresentationConsumeRejectsStaleOrMismatchedMissingEdgeProof) {
        for(int mismatch=0;mismatch<2;++mismatch) {
            ContinuationFixture f;SubtitleCueContinuationGuard guard;SubtitleBoxPresentation presentation;
            const auto accepted=presentation.Consume(f.acquired);
            Assert::IsTrue(accepted.detected);Assert::IsTrue(guard.Remember(f.acquired,accepted,f.base,f.Native()));
            auto missing=f.Missing(2);
            auto stale=guard.Prepare(missing,f.Native(),f.base,250,40);
            Assert::IsTrue(stale.valid);
            if(mismatch==0)--stale.identity.acceptedSequence;
            else ++stale.policyGeneration;
            const auto result=presentation.Consume(missing,250,40,nullptr,false,false,&stale);
            Assert::IsFalse(result.detected,
                L"A proof with another source identity or policy cannot preserve a missing-edge cue");
            Assert::IsFalse(missing.current.text.detected);Assert::IsTrue(missing.current.ink==nullptr);
            Assert::IsFalse(std::strcmp(presentation.DecisionReason(),"current-cue-missing-edge")==0);
        }
    }
    TEST_METHOD(ContinuationCompositorKeepsExactPreparedPlacementAndRejectsDifferentContract) {
        for(bool p210:{false,true})for(int invalid=0;invalid<7;++invalid) {
            ContinuationFixture f(p210);SubtitleCueContinuationGuard guard;
            Assert::IsTrue(guard.Remember(f.acquired,f.acquired.text,f.base,f.Native()));
            SubtitleCutPastePresentation compositor;
            const auto first=compositor.Consume(f.acquired.text,f.acquired);
            Assert::IsTrue(first.valid);
            auto current=f.Missing(2);
            auto proof=guard.Prepare(current,f.Native(),f.base,250,40);
            Assert::IsTrue(proof.valid);
            auto accepted=proof.accepted;SubtitleBoxPadding padding;
            if(invalid==1)--proof.identity.acceptedSequence;
            if(invalid==2)proof.physicalBase.bottom+=1;
            if(invalid==3)++proof.policyGeneration;
            if(invalid==4)proof.sampledBounds.bottom=310;
            if(invalid==5)accepted.cue+=1;
            if(invalid==6)proof.backingVerifiedBounds.bottom=310;
            const auto next=compositor.Consume(accepted,current,padding,0,nullptr,&proof);
            if(invalid)Assert::IsFalse(next.valid);
            else {
                Assert::IsTrue(next.valid);
                Assert::IsTrue(SubtitleCueContinuation::SameRect(first.source,next.source));
                Assert::IsTrue(SubtitleCueContinuation::SameRect(first.destination,next.destination));
                Assert::IsTrue(SubtitleCueContinuation::SameRect(first.generatedCleanup,next.generatedCleanup));
                Assert::AreEqual(315,next.pictureBottom);Assert::AreEqual(45,next.pictureTop);
                Assert::IsTrue(proof.ink!=f.acquired.current.ink,L"Composition uses fresh proof, never remembered pixels.");
            }
            Assert::AreEqual(360,current.current.pictureBottom);
            Assert::IsFalse(current.current.text.detected);Assert::IsTrue(current.current.ink==nullptr);
        }
    }
    TEST_METHOD(ContinuationVerifiedRefreshAdvancesCursorWithoutRenewingStartedLease) {
        for(bool p210:{false,true}) {
            ContinuationFixture f(p210);SubtitleCueContinuationGuard guard;
            Assert::IsTrue(guard.Remember(f.acquired,f.acquired.text,f.base,f.Native()));
            auto refresh=f.acquired;refresh.current.analysisRefresh=true;
            for(uint64_t sequence=2;sequence<=10;++sequence) {
                refresh.current.identity=Identity(sequence);refresh.current.identity.transportGeneration=2;
                refresh.current.sharedPicture.identity=refresh.current.identity;
                Assert::IsTrue(guard.AdvanceVerified(refresh,f.acquired.text,f.Native(),f.base,1000,50));
            }
            const auto first=guard.Prepare(f.Missing(11),f.Native(),f.base,1000,50);
            Assert::IsTrue(first.valid);Assert::AreEqual(50.0,first.elapsedMs);
            refresh.current.identity=Identity(12);refresh.current.identity.transportGeneration=2;
            refresh.current.sharedPicture.identity=refresh.current.identity;
            Assert::IsTrue(guard.AdvanceVerified(refresh,f.acquired.text,f.Native(),f.base,1000,50));
            for(uint64_t sequence=13;sequence<=15;++sequence) {
                const auto proof=guard.Prepare(f.Missing(sequence),f.Native(),f.base,1000,50);
                Assert::IsTrue(proof.valid);
                Assert::AreEqual(double((sequence-10)*50),proof.elapsedMs);
                Assert::AreEqual(sequence-1,proof.previousIdentity.acceptedSequence);
                Assert::AreEqual(uint64_t(1),proof.templateIdentity.acceptedSequence);
            }
            Assert::IsFalse(guard.Prepare(f.Missing(16),f.Native(),f.base,1000,50).valid,
                L"A verified refresh after the first missing edge cannot renew the250ms lease.");
        }
    }
    TEST_METHOD(ContinuationPaddingPreservesPreparedSafeLayoutOnMissingEdge) {
        ContinuationFixture f;SubtitleCueContinuationGuard guard;
        Assert::IsTrue(guard.Remember(f.acquired,f.acquired.text,f.base,f.Native()));
        SubtitlePaddingGuard padding;SubtitlePaddingPolicy policy;policy.glyphRelative=true;
        const SubtitleBoxPadding requested{75,35,25};
        const auto original=padding.Consume(f.acquired.text,f.acquired,requested,policy);
        const auto bounds=padding.DisplayBounds();const int height=padding.GlyphHeight();
        auto current=f.Missing(2);const auto proof=guard.Prepare(current,f.Native(),f.base,250,40);
        Assert::IsTrue(proof.valid);
        const auto retained=padding.Consume(proof.accepted,current,requested,policy,&proof);
        Assert::IsTrue(retained==original);
        Assert::IsTrue(SubtitleCueContinuation::SameRect(bounds,padding.DisplayBounds()));
        Assert::AreEqual(height,padding.GlyphHeight());Assert::AreEqual(360,current.current.pictureBottom);
    }
    TEST_METHOD(ContinuationCannotBorrowDisappearedChangedOrAdditionalGlyphs) {
        for(bool p210:{false,true})for(int change=0;change<4;++change) {
            ContinuationFixture f(p210);SubtitleCueContinuationGuard guard;
            Assert::IsTrue(guard.Remember(f.acquired,f.acquired.text,f.base,f.Native()));
            if(change==0)Fill(f.pixels,236,306,395,328,64);
            if(change==1)Text(f.pixels,240,310,1,true);
            if(change==2)Text(f.pixels,240,338,8);
            if(change==3)Fill(f.pixels,0,315,640,335,300);
            const auto proof=guard.Prepare(f.Missing(2),f.Native(),f.base,250,40);
            Assert::IsFalse(proof.valid,L"Current native disagreement must never emit old subtitle pixels.");
        }
    }
    TEST_METHOD(ContinuationRejectsChangedContextSourceAndPhysicalBase) {
        for(int change=0;change<14;++change) {
            ContinuationFixture f;SubtitleCueContinuationGuard guard;
            Assert::IsTrue(guard.Remember(f.acquired,f.acquired.text,f.base,f.Native()));
            auto current=f.Missing(2);auto source=f.Native();auto base=f.base;
            if(change==0)++current.current.identity.transportGeneration;
            if(change==1)++current.current.identity.sourceFormatGeneration;
            if(change==2)++current.current.identity.analysisDomainKey;
            if(change==3)++current.current.identity.viewportGeneration;
            if(change==4)++current.current.identity.rendererGeneration;
            if(change==5)++current.policyGeneration;
            if(change==6)++current.continuityGeneration;
            if(change==7)current.current.discontinuity=true;
            if(change==8)++source.generation;
            if(change==9)base.bottom+=10;
            if(change==10)current.current.pictureTop=0;
            if(change==11)++current.current.optimizationMode;
            if(change==12)current.current.scriptHint=SubtitleScriptHint::Arabic;
            if(change==13)current.current.identity=Identity(0);
            Assert::IsFalse(guard.Prepare(current,source,base,250,40).valid);
        }
    }
    TEST_METHOD(ContinuationProofDoesNotRenewLeaseAndRepeatedOutputDoesNotConsumeIt) {
        ContinuationFixture f;SubtitleCueContinuationGuard guard;
        Assert::IsTrue(guard.Remember(f.acquired,f.acquired.text,f.base,f.Native()));
        for(uint64_t sequence=2;sequence<=6;++sequence) {
            const auto current=f.Missing(sequence);
            const auto proof=guard.Prepare(current,f.Native(),f.base,250,50);
            Assert::IsTrue(proof.valid);
            for(int repeat=0;repeat<3;++repeat) {
                const auto again=guard.Prepare(current,f.Native(),f.base,250,50);
                Assert::IsTrue(again.valid);Assert::AreEqual(proof.elapsedMs,again.elapsedMs);
            }
        }
        Assert::IsFalse(guard.Prepare(f.Missing(7),f.Native(),f.base,250,50).valid);
    }
    TEST_METHOD(ContinuationRejectsReadFailureInsufficientBudgetAndAbsentSeed) {
        for(int failure=0;failure<4;++failure) {
            ContinuationFixture f;SubtitleCueContinuationGuard guard;
            if(failure!=0)Assert::IsTrue(guard.Remember(f.acquired,f.acquired.text,f.base,f.Native()));
            auto source=f.Native();size_t budget=65536;
            if(failure==1)source.dataBytes=1;
            if(failure==2)budget=1;
            if(failure==3)guard.Reset();
            const auto proof=guard.Prepare(f.Missing(2),source,f.base,250,40,budget);
            Assert::IsFalse(proof.valid);Assert::IsTrue(proof.samples<=budget);
        }
    }
    TEST_METHOD(CurrentReferencePixelsPreserveThreeLinesThroughPartialGroupingAndCapture) {
        for(bool top : {false,true}) {
            auto acquired=NearCardThreeRows(1,top);
            auto palette=std::make_shared<SubtitleInkSnapshot>(*acquired.ink);
            palette->paletteValid=true;palette->inkFloor=375;palette->blackLimit=80;
            acquired.ink=palette;
            auto pixels=Pixels();Fill(pixels,0,0,640,360,64);
            for(int y=0;y<360;++y)for(int x=0;x<640;++x)
                if(palette->Get(x,y))pixels[y*640+x]=uint16_t(600<<6);
            SubtitleBoxPresentation tracker;SubtitleCutPastePresentation compositor;
            auto initial=ConfirmedPreview(acquired);auto accepted=tracker.Consume(initial);
            Assert::IsTrue(accepted.detected);const auto cue=accepted.cue;
            const auto geometry=compositor.Consume(accepted,initial);
            Assert::IsTrue(geometry.valid);
            for(uint64_t sequence=2;sequence<=16;++sequence) {
                auto current=acquired;current.identity=Identity(sequence);
                auto ink=std::make_shared<SubtitleInkSnapshot>(*palette);
                const int missing=top?2:0;
                const auto lost=acquired.text.lineBounds[missing];
                // This is unknown/unsampled analysis coverage, not absent pixels.
                for(int y=lost.top-1;y<=lost.bottom;++y)for(int x=lost.left-1;x<=lost.right;++x) {
                    const size_t i=size_t(y)*640+x;const uint64_t bit=uint64_t(1)<<(i%64);
                    ink->rawInk[i/64]&=~bit;ink->ownedInk[i/64]&=~bit;ink->blackBacking[i/64]&=~bit;
                }
                current.ink=ink;
                if(sequence%2==0) {
                    current.text.lineCount=2;
                    if(!top)for(int i=0;i<2;++i)current.text.lineBounds[i]=acquired.text.lineBounds[i+1];
                    current.text.bounds.top=current.text.lineBounds[0].top;
                    current.text.bounds.bottom=current.text.lineBounds[1].bottom;
                }
                // Alternate lost grouping and same-count but narrowed copy mask.
                if(top)current.text.capturePanel.bottom=lost.top;
                else current.text.capturePanel.top=lost.bottom;
                auto preview=Resolve({current});
                Assert::IsTrue(tracker.RefreshReferencePixels(preview,Source(pixels)));
                Assert::IsTrue(tracker.ReferenceSampleCount()>0 && tracker.ReferenceSampleCount()<=65536);
                const auto result=tracker.Consume(preview);
                Assert::IsTrue(result.detected);Assert::AreEqual(cue,result.cue);
                Assert::AreEqual(3,result.lineCount);
                const auto move=compositor.Consume(result,preview);
                Assert::IsTrue(move.valid);
                Assert::AreEqual(geometry.pictureCapture.top,move.pictureCapture.top);
                Assert::AreEqual(geometry.pictureCapture.bottom,move.pictureCapture.bottom);
                for(int i=0;i<3;++i) {
                    Assert::AreEqual(acquired.text.lineBounds[i].top,result.lineBounds[i].top);
                    Assert::AreEqual(acquired.text.lineBounds[i].bottom,result.lineBounds[i].bottom);
                }
            }
            auto changed=acquired;changed.identity=Identity(17);
            const auto lost=acquired.text.lineBounds[top?2:0];
            Fill(pixels,lost.left,lost.top,lost.right,lost.bottom,64);
            changed.text.detected=false;changed.text.lineCount=0;changed.text.bounds={};
            auto preview=Resolve({changed});
            Assert::IsTrue(tracker.RefreshReferencePixels(preview,Source(pixels)));
            const auto gone=tracker.Consume(preview);
            Assert::IsFalse(gone.detected,L"A genuinely removed line cannot borrow remembered pixels");
        }
    }
    TEST_METHOD(CurrentReferenceSamplingRejectsDiscontinuityAndChangedContext) {
        for(int change=0;change<4;++change) {
            auto acquired=NearCardThreeRows(1,false);
            auto ink=std::make_shared<SubtitleInkSnapshot>(*acquired.ink);
            ink->paletteValid=true;ink->inkFloor=375;ink->blackLimit=80;acquired.ink=ink;
            SubtitleBoxPresentation tracker;Assert::IsTrue(tracker.Consume(ConfirmedPreview(acquired)).detected);
            auto next=acquired;next.identity=Identity(2);
            if(change==0)next.discontinuity=true;
            if(change==1)next.identity.sourceFormatGeneration++;
            if(change==2)next.barAuthority=false;
            if(change==3)next.identity.acceptedSequence++;
            auto preview=Resolve({next});auto pixels=Pixels();
            const auto before=preview.current.ink;
            Assert::IsFalse(tracker.RefreshReferencePixels(preview,Source(pixels)));
            Assert::IsTrue(preview.current.ink==before);
        }
    }
    TEST_METHOD(CurrentReferenceRefreshCannotPoisonReplacementPalette) {
        auto acquired=NearCardThreeRows(1,false);
        auto oldInk=std::make_shared<SubtitleInkSnapshot>(*acquired.ink);
        oldInk->paletteValid=true;oldInk->inkFloor=700;oldInk->blackLimit=80;
        acquired.ink=oldInk;
        SubtitleBoxPresentation tracker;
        const auto old=tracker.Consume(ConfirmedPreview(acquired));
        auto replacement=NearCardThreeRows(2,false);
        auto newInk=std::make_shared<SubtitleInkSnapshot>(*replacement.ink);
        newInk->paletteValid=true;newInk->inkFloor=375;newInk->blackLimit=80;
        replacement.ink=newInk;
        auto pixels=Pixels();Fill(pixels,0,0,640,360,64);
        for(int y=0;y<360;++y)for(int x=0;x<640;++x)
            if(newInk->Get(x,y))pixels[y*640+x]=uint16_t(600<<6);
        auto preview=ConfirmedPreview(replacement);
        Assert::IsTrue(tracker.RefreshReferencePixels(preview,Source(pixels)));
        Assert::IsTrue(preview.current.ink==newInk,L"Continuity palette must not overwrite acquisition evidence");
        const auto accepted=tracker.Consume(preview);
        Assert::IsTrue(accepted.detected);Assert::IsTrue(accepted.cue!=old.cue);
        auto partial=replacement;partial.identity=Identity(3);
        auto unknown=std::make_shared<SubtitleInkSnapshot>(*newInk);
        std::fill(unknown->rawInk.begin(),unknown->rawInk.end(),0);
        std::fill(unknown->blackBacking.begin(),unknown->blackBacking.end(),0);
        partial.ink=unknown;partial.text.detected=false;partial.text.lineCount=0;
        preview=Resolve({partial});
        Assert::IsTrue(tracker.RefreshReferencePixels(preview,Source(pixels)));
        const auto held=tracker.Consume(preview);
        Assert::IsTrue(held.detected);Assert::AreEqual(accepted.cue,held.cue);
        Assert::AreEqual(3,held.lineCount);
    }
    TEST_METHOD(CurrentReferenceFailedSamplingLeavesDetectorEvidenceUntouched) {
        auto acquired=NearCardThreeRows(1,false);
        auto ink=std::make_shared<SubtitleInkSnapshot>(*acquired.ink);
        ink->paletteValid=true;ink->inkFloor=375;ink->blackLimit=80;acquired.ink=ink;
        SubtitleBoxPresentation tracker;tracker.Consume(ConfirmedPreview(acquired));
        acquired.identity=Identity(2);auto preview=ConfirmedPreview(acquired);
        auto pixels=Pixels();auto source=Source(pixels);source.dataBytes=0;
        Assert::IsFalse(tracker.RefreshReferencePixels(preview,source));
        Assert::IsTrue(preview.current.ink==ink);
    }
    TEST_METHOD(ResolvedSubsetCannotDropVerifiedCaptureRows) {
        for(int omitted : {0,1}) {
            auto acquired=NearCardThreeRows(1,false);
            SubtitleBoxPresentation tracker;SubtitleCutPastePresentation compositor;
            auto first=ConfirmedPreview(acquired);const auto accepted=tracker.Consume(first);
            compositor.Consume(accepted,first);
            auto current=acquired;current.identity=Identity(2);
            auto preview=ConfirmedPreview(current);preview.futureAvailable=true;
            preview.currentLinesConfirmed=true;preview.matchingFrames=4;
            preview.text.lineCount=0;preview.text.lineBounds={};
            preview.text.lineCapturePanels={};preview.text.linePanels={};
            for(int i=0;i<3;++i)if(i!=omitted) {
                const int dst=preview.text.lineCount++;
                preview.text.lineBounds[dst]=current.text.lineBounds[i];
                preview.text.lineCapturePanels[dst]=current.text.lineCapturePanels[i];
                preview.text.linePanels[dst]=current.text.linePanels[i];
            }
            const auto held=tracker.Consume(preview);
            Assert::AreEqual(accepted.cue,held.cue);Assert::AreEqual(3,held.lineCount);
            const auto geometry=compositor.Consume(held,preview);Assert::IsTrue(geometry.valid);
            for(int i=0;i<3;++i) {
                const auto& row=acquired.text.lineBounds[i];
                Assert::AreEqual(row.top,held.lineBounds[i].top);
                const int center=(row.top+row.bottom)/2;
                bool covered=false;
                for(const auto& mask:geometry.glyphLines)
                    covered |= mask.Valid() && mask.top<=center && mask.bottom>center;
                Assert::IsTrue(covered,L"Every original row must remain in the extraction mask");
            }
        }
    }
    TEST_METHOD(ConfirmedSubsetCannotVetoCurrentPixelGraceAsFullReplacement) {
        for(bool fullReplacement : {false,true}) {
            auto acquired=NearCardThreeRows(1,false);
            SubtitleBoxPresentation tracker;const auto initial=tracker.Consume(ConfirmedPreview(acquired));
            auto current=acquired;current.identity=Identity(2);
            // Segmentation signatures vary while all but a fringe of actual ink remains.
            for(auto& signature:current.text.lineSignatures)signature.fill(0xaa);
            auto ink=std::make_shared<SubtitleInkSnapshot>(*acquired.ink);
            for(int y=264;y<267;++y)for(int x=200;x<205;++x) {
                const size_t p=size_t(y)*640+x;ink->rawInk[p/64]&=~(uint64_t(1)<<(p%64));
            }
            current.ink=ink;
            auto preview=ConfirmedPreview(current);preview.futureAvailable=true;
            preview.matchingFrames=2;preview.currentLinesConfirmed=true;
            if(!fullReplacement) {
                preview.text.lineCount=1;preview.text.lineBounds[0]=current.text.lineBounds[2];
                preview.text.lineBounds[1]={};preview.text.lineBounds[2]={};
            }
            const auto result=tracker.Consume(preview,250,40);
            Assert::IsTrue(result.detected);Assert::AreEqual(3,result.lineCount);
            if(fullReplacement)Assert::IsTrue(result.cue!=initial.cue);
            else {
                Assert::AreEqual(initial.cue,result.cue);
                Assert::IsTrue(result.held);
                Assert::AreEqual(acquired.text.lineBounds[0].top,result.lineBounds[0].top);
            }
        }
    }
    TEST_METHOD(RejectedCandidateRowIsNotRequiredForAcceptedCueContinuity) {
        auto current=NearCardThreeRows(1,false);
        auto preview=ConfirmedPreview(current);
        preview.text.lineCount=2;
        for(int i=0;i<2;++i)preview.text.lineBounds[i]=current.text.lineBounds[i+1];
        preview.text.lineBounds[2]={};
        preview.text.bounds.top=preview.text.lineBounds[0].top;
        SubtitleBoxPresentation tracker;const auto accepted=tracker.Consume(preview);
        Assert::IsTrue(accepted.detected);Assert::AreEqual(2,accepted.lineCount);
        auto next=current;next.identity=Identity(2);next.text=preview.text;
        auto ink=std::make_shared<SubtitleInkSnapshot>(*current.ink);
        const auto rejected=current.text.lineBounds[0];
        for(int y=rejected.top;y<rejected.bottom;++y)for(int x=rejected.left;x<rejected.right;++x) {
            const size_t p=size_t(y)*640+x;const uint64_t bit=uint64_t(1)<<(p%64);
            ink->rawInk[p/64]&=~bit;ink->ownedInk[p/64]&=~bit;ink->blackBacking[p/64]|=bit;
        }
        next.ink=ink;
        const auto held=tracker.Consume(ConfirmedPreview(next));
        Assert::AreEqual(accepted.cue,held.cue);
        Assert::AreEqual(2,held.lineCount);
        // A later fully confirmed row can still join this caption.
        current.identity=Identity(3);
        const auto expanded=tracker.Consume(ConfirmedPreview(current));
        Assert::AreEqual(accepted.cue,expanded.cue);Assert::AreEqual(3,expanded.lineCount);
        // Removing a genuinely accepted row must invalidate the template.
        next.identity=Identity(4);next.text.detected=false;next.text.lineCount=0;
        const auto gone=tracker.Consume(Resolve({next}));
        Assert::IsFalse(gone.detected);
    }
    TEST_METHOD(BackedTinyComponentRetentionAllowsOnlyOneFringeSample) {
        for(int count : {4,5,6})for(int lost : {1,2}) {
            auto old=CompleteBackedCue(1);
            auto ink=std::make_shared<SubtitleInkSnapshot>(*old.ink);
            // Isolate a tiny component in existing empty space on the first row.
            for(int y=318;y<332;++y)for(int x=205;x<209;++x) {
                const size_t p=size_t(y)*640+x;const uint64_t bit=uint64_t(1)<<(p%64);
                ink->rawInk[p/64]&=~bit;ink->ownedInk[p/64]&=~bit;ink->blackBacking[p/64]|=bit;
            }
            for(int i=0;i<count;++i) {
                const size_t p=size_t(321+i/2)*640+206+i%2;const uint64_t bit=uint64_t(1)<<(p%64);
                ink->rawInk[p/64]|=bit;ink->ownedInk[p/64]|=bit;ink->blackBacking[p/64]&=~bit;
            }
            old.ink=ink;auto now=old;now.identity=Identity(2);
            auto partial=std::make_shared<SubtitleInkSnapshot>(*ink);
            for(int i=count-lost;i<count;++i) {
                const size_t p=size_t(321+i/2)*640+206+i%2;
                partial->rawInk[p/64]&=~(uint64_t(1)<<(p%64));
            }
            now.ink=partial;
            const bool allowed=count>=5 && lost==1;
            Assert::AreEqual(allowed,SubtitleBoxLookahead::ConfidentSameInk(old,now));
            Assert::IsFalse(SubtitleBoxLookahead::SameInkAtReference(old,now),
                L"Acquisition and extension proof must retain the strict component rule");
            std::fill(partial->blackBacking.begin(),partial->blackBacking.end(),0);
            Assert::IsFalse(SubtitleBoxLookahead::ConfidentSameInk(old,now),
                L"Tiny loss exception requires freshly verified backing");
        }
    }
    TEST_METHOD(SharedPictureAuthorityKeepsCaptionAcrossAmbiguousBarPixels) {
        const ActivePictureBounds native{0,45,640,315,640,360,640.0/270,
            ActivePictureBounds::BarAxes::TOP_BOTTOM};
        for(bool top:{false,true}) {
            std::vector<uint16_t> pixels(640*360*3/2,uint16_t(512<<6));
            Fill(pixels,0,0,640,360,64); // unknown, uniformly dark title and bars
            Text(pixels,200,top?52:296,16);
            SubtitleBoxPresentation tracker;uint64_t cue=0;bool acquired=false;
            for(uint64_t frame=1;frame<=12;++frame) {
                auto observation=MeasureShared(pixels,frame,native);
                Assert::IsTrue(observation.analyzed && observation.text.detected,
                    L"shared native bounds permit a fresh current cue scan in a uniformly dark scene");
                Assert::IsTrue(SubtitleBoxLookahead::HasSharedNativeGeometry(observation));
                Assert::IsTrue(SubtitleBoxLookahead::HasSubtitleGeometry(observation));
                Assert::IsFalse(observation.barAuthority);
                Assert::IsFalse(observation.barEvidence.available,
                    L"the shared path must not extract physical bar evidence");
                Assert::AreEqual(std::string("no-current-flat-bar"),
                    std::string(observation.barEvidence.reason));
                Assert::AreEqual(45,observation.pictureTop);
                Assert::AreEqual(315,observation.pictureBottom);
                Assert::AreEqual(45,observation.sharedPicture.bounds.top);
                Assert::AreEqual(315,observation.sharedPicture.bounds.bottom);
                Assert::AreEqual(top,observation.glyphLocalTop,
                    L"the source side follows current glyph location, including top captions");
                Assert::AreEqual(!top,observation.glyphLocalBottom);
                Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(observation));
                Assert::IsFalse(observation.subtitleArProof.accepted,
                    L"local current glyph support does not turn subtitle pixels into crop authority");
                auto preview=SubtitleBoxLookahead::Resolve(&observation,1,7,9);
                const auto accepted=tracker.Consume(preview,250,1000.0/60);
                if(accepted.detected) {
                    if(!acquired) {cue=accepted.cue;acquired=true;}
                    Assert::AreEqual(cue,accepted.cue);
                }
                if(acquired)
                    Assert::IsTrue(accepted.detected,
                        L"after acquisition, each fresh same-cue dark-frame scan keeps the cue present");
            }
            Assert::IsTrue(acquired,L"consecutive current shared-geometry scans eventually acquire the cue");

            auto changedPixels=pixels;
            Fill(changedPixels,190,top?46:290,430,top?82:326,64);
            Text(changedPixels,200,top?52:296,16,true);
            auto changed=MeasureShared(changedPixels,13,native);
            Assert::IsTrue(changed.text.detected &&
                SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(changed),
                L"a changed current cue must prove its own present glyph and backing pixels");
            auto original=MeasureShared(pixels,13,native);
            Assert::IsFalse(SubtitleBoxLookahead::SameCue(original,changed),
                L"changed glyphs cannot keep the prior cue's identity");

            auto blankPixels=pixels;
            Fill(blankPixels,190,top?46:290,430,top?82:326,64);
            auto blank=MeasureShared(blankPixels,14,native);
            Assert::IsFalse(blank.text.detected,
                L"a blank current source cannot reuse the earlier glyph template");
            Assert::IsTrue(SubtitleBoxLookahead::HasSharedNativeGeometry(blank),
                L"a failed cue proof leaves the shared native rectangle intact");
            Assert::IsFalse(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(blank));

            auto staleSupport=changed;
            ++staleSupport.continuityGeneration;
            Assert::IsFalse(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(staleSupport),
                L"a context change invalidates the exact source support certificate");
            Assert::IsTrue(SubtitleBoxLookahead::HasSharedNativeGeometry(staleSupport),
                L"support reset does not rewrite the retained native geometry");
        }
    }
    TEST_METHOD(IndependentCurrentBarsAllowAnalysisWithoutSharedPresentationAuthority) {
        auto pixels=Pixels();Text(pixels,200,318,16);SubtitleMeasurementSampler sampler;
        for(int change=0;change<6;++change) {
            auto key=Cue(1);key.sharedPicture.required=true;key.sharedPicture.identity=Identity(1);
            key.sharedPicture.bounds={0,45,640,315,640,360};
            if(change==0)key.sharedPicture.bounds={};
            if(change==1)key.sharedPicture.bounds={0,0,640,360,640,360};
            if(change==2)++key.sharedPicture.identity.transportGeneration;
            if(change==3)++key.sharedPicture.identity.viewportGeneration;
            if(change==4)++key.sharedPicture.identity.sourceFormatGeneration;
            if(change==5)++key.sharedPicture.identity.rendererGeneration;
            auto observation=sampler.Measure(Source(pixels),key,{},60);
            Assert::IsTrue(observation.barAuthority);Assert::IsTrue(observation.text.detected);
            Assert::IsTrue(observation.independentBarAnalysis);
            Assert::AreEqual(45,observation.pictureTop);Assert::AreEqual(315,observation.pictureBottom);
            Assert::IsFalse(observation.sharedPicture.AvailableFor(key.identity,640,360),
                L"Independent scanning must not manufacture shared crop authority");
        }
        // Removing physical bars must still reject picture lights, regardless
        // of an old presentation snapshot or a previously detected cue.
        Fill(pixels,0,0,640,360,256);Text(pixels,200,318,16);
        auto key=Cue(2);key.sharedPicture.required=true;
        auto withoutBars=sampler.Measure(Source(pixels),key,{},60);
        Assert::IsFalse(withoutBars.barAuthority);
        Assert::IsFalse(withoutBars.text.detected);
        Assert::IsFalse(withoutBars.subtitleArProof.accepted);
    }
    TEST_METHOD(IndependentPixelMeasurementSurvivesPresentationSnapshotChangeOnly) {
        auto observation=Cue(7);observation.independentBarAnalysis=true;
        observation.sharedPicture.required=true;
        observation.sharedPicture.identity=observation.identity;
        SubtitlePictureAuthority published=observation.sharedPicture;
        published.bounds={0,45,640,315,640,360};
        Assert::IsTrue(SubtitleBoxLookahead::RebindIndependentPicture(observation,published));
        Assert::IsTrue(observation.sharedPicture.Matches(published));
        Assert::IsTrue(SameAnalysisFrameIdentity(observation.identity,Identity(7)));
        Assert::IsFalse(SubtitleBoxLookahead::CanReuseMeasurement(observation,Identity(8),640,360,0,0,false,{}));
        auto otherDomain=Identity(7);++otherDomain.analysisDomainKey;
        Assert::IsFalse(SubtitleBoxLookahead::CanReuseMeasurement(observation,otherDomain,640,360,0,0,false,{}));
        auto nextContinuity=observation;
        ++nextContinuity.continuityGeneration;
        Assert::IsFalse(SubtitleBoxLookahead::RebindIndependentMeasurement(
            observation,nextContinuity.continuityGeneration));
        Assert::IsFalse(SubtitleMeasurementWorker::SameKey(observation,nextContinuity),
            L"A stale independent proof must not suppress the new worker scan");
        for (int invalid=0;invalid<4;++invalid) {
            auto unsafe=observation;unsafe.sharedPicture.bounds={};
            if(invalid==0)unsafe.pendingRefresh=true;
            if(invalid==1)unsafe.analysisRefresh=true;
            if(invalid==2)unsafe.barTrackingAuthority=true;
            if(invalid==3)unsafe.independentBarAnalysis=false;
            Assert::IsFalse(SubtitleBoxLookahead::RebindIndependentPicture(unsafe,published));
        }
    }
    TEST_METHOD(IndependentCurrentBlankScanIgnoresUnconsumedWorkerPredecessor) {
        auto pixels=Pixels();
        auto key=Cue(151);
        key.policyGeneration=2;key.continuityGeneration=4;
        key.sharedPicture.required=true;
        key.sharedPicture.identity=key.identity;
        key.sharedPicture.bounds={0,45,640,315,640,360};
        SubtitleBarTrackingReference workerPrior;
        workerPrior.identity=Identity(150);
        workerPrior.width=640;workerPrior.height=360;
        workerPrior.pictureTop=45;workerPrior.pictureBottom=315;
        workerPrior.policyGeneration=2;workerPrior.continuityGeneration=4;
        workerPrior.scriptHint=key.scriptHint;workerPrior.valid=true;
        SubtitleMeasurementSampler sampler;
        const auto observation=sampler.Measure(Source(pixels),key,workerPrior,60);
        Assert::IsTrue(observation.analyzed);
        Assert::IsTrue(observation.barAuthority,
            L"the physical scan may provide source evidence while shared bounds own geometry");
        Assert::IsTrue(SubtitleBoxLookahead::HasSharedNativeGeometry(observation));
        Assert::IsTrue(observation.barEvidence.available);
        Assert::AreEqual(45,observation.barEvidence.top);
        Assert::AreEqual(315,observation.barEvidence.bottom);
        Assert::IsFalse(observation.independentBarAnalysis);
        Assert::IsFalse(observation.text.detected);
        Assert::IsFalse(observation.text.workLimit);
        Assert::IsTrue(observation.text.diagnosticReason &&
            std::strcmp(observation.text.diagnosticReason,"no-bright-ink")==0);
        Assert::IsFalse(observation.hasBarTrackingReference);
        Assert::IsTrue(SubtitleBoxLookahead::CanReuseMeasurement(observation,
            key.identity,640,360,2,4,false,{},key.scriptHint),
            L"The complete current blank scan used current bars, not the worker predecessor.");
        auto differentPrior=workerPrior;
        differentPrior.identity=Identity(149);
        Assert::IsTrue(SubtitleBoxLookahead::CanReuseMeasurement(observation,
            key.identity,640,360,2,4,false,differentPrior,key.scriptHint),
            L"This exact shared-picture scan returned before consulting either predecessor.");
        // Preserve the narrower generic independent-scan contract separately:
        // when this observation is not a shared-picture result, a different
        // newly supplied predecessor still requires a rescan.
        auto independentKey=key;independentKey.sharedPicture={};
        auto measuredPrior=workerPrior;
        auto independentOnly=sampler.Measure(Source(pixels),independentKey,measuredPrior,60);
        Assert::IsTrue(independentOnly.barAuthority);
        Assert::IsTrue(independentOnly.hasBarTrackingReference);
        Assert::IsTrue(independentOnly.barTrackingAuthority);
        Assert::IsFalse(independentOnly.independentBarAnalysis,
            L"this physical scan uses the measured immediate predecessor");
        Assert::IsTrue(SubtitleBoxLookahead::CanReuseMeasurement(independentOnly,
            key.identity,640,360,2,4,false,measuredPrior,key.scriptHint));
        Assert::IsFalse(SubtitleBoxLookahead::CanReuseMeasurement(independentOnly,
            key.identity,640,360,2,4,false,differentPrior,key.scriptHint),
            L"A generic independent negative scan remains tied to its measured predecessor.");

        auto otherFrame=key.identity;++otherFrame.acceptedSequence;
        Assert::IsFalse(SubtitleBoxLookahead::CanReuseMeasurement(observation,
            otherFrame,640,360,2,4,false,{},key.scriptHint));
        otherFrame=key.identity;++otherFrame.analysisDomainKey;
        Assert::IsFalse(SubtitleBoxLookahead::CanReuseMeasurement(observation,
            otherFrame,640,360,2,4,false,{},key.scriptHint));
        Assert::IsFalse(SubtitleBoxLookahead::CanReuseMeasurement(observation,
            key.identity,640,360,3,4,false,{},key.scriptHint));
        Assert::IsFalse(SubtitleBoxLookahead::CanReuseMeasurement(observation,
            key.identity,640,360,2,5,false,{},key.scriptHint));
        Assert::IsFalse(SubtitleBoxLookahead::CanReuseMeasurement(observation,
            key.identity,640,360,2,4,true,{},key.scriptHint));
        Assert::IsFalse(SubtitleBoxLookahead::CanReuseMeasurement(observation,
            key.identity,640,360,2,4,false,{},SubtitleScriptHint::Arabic));

        for(int unsafe=0;unsafe<14;++unsafe) {
            auto changed=independentOnly;
            if(unsafe==0)changed.independentBarAnalysis=false;
            if(unsafe==1)changed.barAuthority=false;
            if(unsafe==2)changed.barTrackingAuthority=true;
            if(unsafe==3)changed.hasBarTrackingReference=true;
            if(unsafe==4)changed.currentAnchorUsesTrackedEdge=true;
            if(unsafe==5)changed.analysisRefresh=true;
            if(unsafe==6)changed.pendingRefresh=true;
            if(unsafe==7)changed.barEvidence.topRevalidatedAtReference=true;
            if(unsafe==8)changed.barEvidence.captionBackedBottom=true;
            if(unsafe==9)changed.text.workLimit=true;
            if(unsafe==10)changed.text.diagnosticReason="no-centered-text-line";
            if(unsafe==11)++changed.pictureBottom;
            if(unsafe==12)changed.text.held=true;
            if(unsafe==13)changed.discontinuity=true;
            Assert::IsFalse(SubtitleBoxLookahead::CanReuseMeasurement(changed,
                key.identity,640,360,2,4,changed.discontinuity,{},key.scriptHint),
                L"tracked physical scans remain bound to the exact measured predecessor.");
        }
    }
    TEST_METHOD(SharedCurrentNegativeScansIgnoreUnusedWorkerPrior) {
        constexpr uint64_t policy=2,continuity=4;
        for(bool partialBottom:{false,true}) {
            const uint64_t sequence=partialBottom?153:152;
            // Both iterations use the same complete current picture band.
            // Shared native bounds decide subtitle scan coverage; worker bars
            // remain a separate physical observation.
            auto pixels=Pixels();
            auto key=Cue(sequence);key.identity=Identity(sequence);
            key.policyGeneration=policy;key.continuityGeneration=continuity;
            key.nearBarDistance=20;key.optimizationMode=0;
            key.sharedPicture.required=true;key.sharedPicture.identity=key.identity;
            key.sharedPicture.bounds={0,45,640,315,640,360};

            SubtitleBarTrackingReference workerPrior;
            workerPrior.identity=Identity(sequence-1);workerPrior.width=640;workerPrior.height=360;
            workerPrior.pictureTop=45;workerPrior.pictureBottom=315;
            workerPrior.policyGeneration=policy;workerPrior.continuityGeneration=continuity;
            workerPrior.scriptHint=key.scriptHint;workerPrior.valid=true;

            SubtitleMeasurementSampler sampler;
            const auto measured=sampler.Measure(Source(pixels),key,workerPrior,60);
            Assert::IsTrue(measured.analyzed);
            Assert::IsTrue(measured.barAuthority,
                L"physical edge evidence is retained for source safety");
            Assert::IsTrue(SubtitleBoxLookahead::HasSharedNativeGeometry(measured));
            Assert::IsTrue(measured.barEvidence.available,
                L"shared native geometry coexists with fresh physical-bar evidence");
            Assert::AreEqual(45,measured.barEvidence.top);
            Assert::AreEqual(315,measured.barEvidence.bottom);
            Assert::IsFalse(measured.text.detected);
            Assert::IsFalse(measured.text.workLimit);
            Assert::IsTrue(measured.text.diagnosticReason &&
                std::strcmp(measured.text.diagnosticReason,"no-bright-ink")==0);
            Assert::IsFalse(measured.hasBarTrackingReference,
                L"The valid shared picture path performs its exact current scan without consuming the worker predecessor.");
            Assert::IsFalse(measured.barTrackingAuthority);
            Assert::IsFalse(measured.currentAnchorUsesTrackedEdge);
            Assert::AreEqual(45,measured.pictureTop);
            Assert::AreEqual(315,measured.pictureBottom,
                L"both source variants keep the exact native shared rectangle");

            SubtitleBarTrackingReference emptyPrior;
            auto differentPrior=workerPrior;
            differentPrior.identity=Identity(sequence-2);
            differentPrior.pictureTop=60;differentPrior.pictureBottom=300;
            Assert::IsTrue(SubtitleBoxLookahead::CanReuseMeasurement(measured,key.identity,
                640,360,policy,continuity,false,emptyPrior,key.scriptHint),
                L"Renderer history may be empty even though the worker supplied an unused valid predecessor.");
            Assert::IsTrue(SubtitleBoxLookahead::CanReuseMeasurement(measured,key.identity,
                640,360,policy,continuity,false,differentPrior,key.scriptHint),
                L"A different tracking predecessor cannot change an exact shared-picture scan.");
            Assert::IsFalse(measured.text.detected,
                L"Reusing a negative/partial result must preserve its no-ink outcome.");
            Assert::AreEqual(315,measured.pictureBottom);

            auto other=key.identity;++other.acceptedSequence;
            Assert::IsFalse(SubtitleBoxLookahead::CanReuseMeasurement(measured,other,
                640,360,policy,continuity,false,emptyPrior,key.scriptHint));
            other=key.identity;++other.analysisDomainKey;
            Assert::IsFalse(SubtitleBoxLookahead::CanReuseMeasurement(measured,other,
                640,360,policy,continuity,false,emptyPrior,key.scriptHint));
            Assert::IsFalse(SubtitleBoxLookahead::CanReuseMeasurement(measured,key.identity,
                640,360,policy+1,continuity,false,emptyPrior,key.scriptHint));
            Assert::IsFalse(SubtitleBoxLookahead::CanReuseMeasurement(measured,key.identity,
                640,360,policy,continuity+1,false,emptyPrior,key.scriptHint));
            Assert::IsFalse(SubtitleBoxLookahead::CanReuseMeasurement(measured,key.identity,
                640,360,policy,continuity,true,emptyPrior,key.scriptHint));
            Assert::IsFalse(SubtitleBoxLookahead::CanReuseMeasurement(measured,key.identity,
                640,360,policy,continuity,false,emptyPrior,SubtitleScriptHint::Arabic));

            auto changed=measured;changed.barTrackingAuthority=true;
            Assert::IsFalse(SubtitleBoxLookahead::CanReuseMeasurement(changed,key.identity,
                640,360,policy,continuity,false,emptyPrior,key.scriptHint));
            changed=measured;changed.hasBarTrackingReference=true;
            Assert::IsFalse(SubtitleBoxLookahead::CanReuseMeasurement(changed,key.identity,
                640,360,policy,continuity,false,emptyPrior,key.scriptHint));
            changed=measured;changed.currentAnchorUsesTrackedEdge=true;
            Assert::IsFalse(SubtitleBoxLookahead::CanReuseMeasurement(changed,key.identity,
                640,360,policy,continuity,false,emptyPrior,key.scriptHint));
            changed=measured;changed.analysisRefresh=true;
            Assert::IsFalse(SubtitleBoxLookahead::CanReuseMeasurement(changed,key.identity,
                640,360,policy,continuity,false,emptyPrior,key.scriptHint));
            changed=measured;changed.pendingRefresh=true;
            Assert::IsFalse(SubtitleBoxLookahead::CanReuseMeasurement(changed,key.identity,
                640,360,policy,continuity,false,emptyPrior,key.scriptHint));

            Assert::IsTrue(SubtitleMeasurementWorker::SameKey(measured,key));
            auto changedKey=key;changedKey.nearBarDistance++;
            Assert::IsFalse(SubtitleMeasurementWorker::SameKey(measured,changedKey));
            changedKey=key;++changedKey.optimizationMode;
            Assert::IsFalse(SubtitleMeasurementWorker::SameKey(measured,changedKey));
            changedKey=key;++changedKey.policyGeneration;
            Assert::IsFalse(SubtitleMeasurementWorker::SameKey(measured,changedKey));
            changedKey=key;changedKey.sharedPicture.bounds.bottom=314;
            Assert::IsFalse(SubtitleMeasurementWorker::SameKey(measured,changedKey));
            changedKey=key;changedKey.scriptHint=SubtitleScriptHint::Arabic;
            Assert::IsFalse(SubtitleMeasurementWorker::SameKey(measured,changedKey));
        }
    }
    TEST_METHOD(WorkerSharedBlankScanIsReusableWithPhysicalSourceEvidence) {
        constexpr uint64_t policy=7,continuity=9;
        auto pixels=Pixels(); // same complete physical bands for both worker scans
        SubtitleMeasurementWorker worker;

        auto firstKey=Cue(160);firstKey.identity=Identity(160);
        firstKey.policyGeneration=policy;firstKey.continuityGeneration=continuity;
        firstKey.nearBarDistance=20;firstKey.optimizationMode=0;
        worker.Submit(firstKey,[pixels,firstKey](SubtitleMeasurementSampler& sampler,
            const SubtitleBarTrackingReference& prior) mutable {
            auto source=Source(pixels);
            return sampler.Measure(source,firstKey,prior,60);
        });
        SubtitleBoxObservation firstResult;bool firstReady=false;
        const auto firstUntil=std::chrono::steady_clock::now()+std::chrono::seconds(2);
        while(std::chrono::steady_clock::now()<firstUntil && !(firstReady=worker.TryTake(firstKey,firstResult)))
            std::this_thread::yield();
        Assert::IsTrue(firstReady,L"first measurement establishes worker tracking history");
        Assert::IsTrue(SubtitleBoxLookahead::AdvanceBarTrackingReference(firstResult).valid);

        auto currentKey=Cue(161);currentKey.identity=Identity(161);
        currentKey.policyGeneration=policy;currentKey.continuityGeneration=continuity;
        currentKey.nearBarDistance=20;currentKey.optimizationMode=0;
        currentKey.sharedPicture.required=true;currentKey.sharedPicture.identity=currentKey.identity;
        currentKey.sharedPicture.bounds={0,45,640,315,640,360};
        worker.Submit(currentKey,[pixels,currentKey](SubtitleMeasurementSampler& sampler,
            const SubtitleBarTrackingReference& prior) mutable {
            auto source=Source(pixels);
            return sampler.Measure(source,currentKey,prior,60);
        });
        SubtitleBoxObservation measured;bool ready=false;
        const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(2);
        while(std::chrono::steady_clock::now()<until && !(ready=worker.TryRead(currentKey,measured)))
            std::this_thread::yield();
        worker.Stop();
        Assert::IsTrue(ready,L"exact shared-current measurement remains readable");
        Assert::IsTrue(measured.incomingBarTrackingReference.valid,
            L"worker history supplied a prior to the measurement");
        Assert::IsFalse(measured.hasBarTrackingReference,
            L"shared-current measurement did not consume the tracking prior");
        Assert::IsTrue(measured.barAuthority,
            L"current physical bars remain available for source safety");
        Assert::IsTrue(SubtitleBoxLookahead::HasSharedNativeGeometry(measured));
        Assert::IsTrue(measured.barEvidence.available);
        Assert::AreEqual(45,measured.barEvidence.top);
        Assert::AreEqual(315,measured.barEvidence.bottom);
        Assert::AreEqual(45,measured.pictureTop);
        Assert::AreEqual(315,measured.pictureBottom,
            L"worker history cannot replace the available native shared rectangle");
        Assert::IsFalse(measured.text.detected);
        Assert::IsFalse(SubtitleAbsenceIsUnknown(measured),
            L"valid shared native bounds cover the complete current subtitle band");
        SubtitleBoxResult accepted;
        Assert::IsTrue(ConfirmedSubtitleAbsentForPresentation(measured,accepted,currentKey.identity),
            L"the exact shared scan covered the current cue range and both physical bounds were measured");

        SubtitleBarTrackingReference otherPrior;
        otherPrior.identity=Identity(158);otherPrior.width=640;otherPrior.height=360;
        otherPrior.pictureTop=60;otherPrior.pictureBottom=300;
        otherPrior.policyGeneration=policy;otherPrior.continuityGeneration=continuity;
        otherPrior.scriptHint=currentKey.scriptHint;otherPrior.valid=true;
        Assert::IsTrue(SubtitleBoxLookahead::CanReuseMeasurement(measured,currentKey.identity,
            640,360,policy,continuity,false,{},currentKey.scriptHint));
        Assert::IsTrue(SubtitleBoxLookahead::CanReuseMeasurement(measured,currentKey.identity,
            640,360,policy,continuity,false,otherPrior,currentKey.scriptHint));
        Assert::IsFalse(SubtitleAbsenceIsUnknown(measured),
            L"reusing the exact shared scan preserves its complete current blank result");
    }
    TEST_METHOD(CurrentNegativeScanCanRebindBetweenUnavailablePictureSnapshots) {
        const auto identity=Identity(37);
        for(int scenario=0;scenario<2;++scenario) {
            auto pixels=Pixels(true);
            if(scenario==1)Fill(pixels,0,0,640,45,64); // one strong edge, no bottom bar
            auto key=Cue(identity.acceptedSequence);
            key.identity=identity;key.policyGeneration=11;key.continuityGeneration=13;
            key.sharedPicture.required=true;
            key.sharedPicture.identity=identity;
            key.sharedPicture.identity.viewportGeneration++;
            key.sharedPicture.bounds={0,0,640,360,640,360}; // invalid full-raster authority
            SubtitleBarTrackingReference prior;
            prior.identity=Identity(identity.acceptedSequence-1);
            prior.width=640;prior.height=360;prior.pictureTop=45;prior.pictureBottom=315;
            prior.policyGeneration=key.policyGeneration;
            prior.continuityGeneration=key.continuityGeneration;
            prior.scriptHint=key.scriptHint;prior.valid=true;
            SubtitleMeasurementSampler sampler;
            auto observation=sampler.Measure(Source(pixels),key,prior,60);
            Assert::IsTrue(observation.analyzed);
            Assert::IsFalse(observation.text.detected);
            Assert::IsFalse(observation.independentBarAnalysis,
                L"A negative scan with no bars or only one edge is not an independent bar certificate.");
            Assert::IsTrue(observation.pictureAuthorityUnavailableForMeasurement);
            Assert::IsFalse(observation.sharedPicture.AvailableFor(identity,640,360));

            auto nextSnapshot=key.sharedPicture;
            nextSnapshot.identity.rendererGeneration++;
            nextSnapshot.bounds={};
            Assert::IsFalse(nextSnapshot.AvailableFor(identity,640,360));
            Assert::IsFalse(observation.sharedPicture.Matches(nextSnapshot));
            Assert::IsTrue(SubtitleBoxLookahead::RebindIndependentPicture(
                observation,nextSnapshot),
                L"This completed exact-frame scan used raw current bars; neither unavailable snapshot supplied geometry.");
            Assert::IsTrue(observation.sharedPicture.Matches(nextSnapshot));
            Assert::IsTrue(SubtitleBoxLookahead::CanReuseMeasurement(observation,
                identity,640,360,11,13,false,{}),
                L"The required-but-unavailable branch never consumed its supplied valid predecessor.");
            auto changedReference=prior;
            changedReference.identity=Identity(2);
            Assert::IsTrue(SubtitleBoxLookahead::CanReuseMeasurement(observation,
                identity,640,360,11,13,false,changedReference),
                L"Changing the irrelevant current predecessor cannot invalidate this exact-frame scan.");

            auto changedFrame=identity;
            ++changedFrame.acceptedSequence;++changedFrame.sourceFrameNumber;
            ++changedFrame.captureTimestamp;
            Assert::IsFalse(SubtitleBoxLookahead::CanReuseMeasurement(observation,
                changedFrame,640,360,11,13,false,{}),
                L"Snapshot rebinding does not relax exact source-frame identity.");
            Assert::IsFalse(SubtitleBoxLookahead::CanReuseMeasurement(observation,
                identity,640,360,11,14,false,{}),
                L"The cold-scan reuse path still requires the exact continuity generation.");
            Assert::IsFalse(SubtitleBoxLookahead::RebindIndependentMeasurement(
                observation,observation.continuityGeneration+1),
                L"Snapshot rebinding does not relax continuity-bound certificate rules.");

            auto authorityNowAvailable=observation;
            auto available=nextSnapshot;
            available.identity=identity;
            available.bounds={0,45,640,315,640,360};
            Assert::IsTrue(available.AvailableFor(identity,640,360));
            Assert::IsFalse(SubtitleBoxLookahead::RebindIndependentPicture(
                authorityNowAvailable,available),
                L"A newly available shared snapshot can change caption analysis and must trigger a rescan.");
            authorityNowAvailable.sharedPicture=available;
            Assert::IsFalse(SubtitleBoxLookahead::CanReuseMeasurement(authorityNowAvailable,
                identity,640,360,11,13,false,{}),
                L"A newly available shared authority disables the unavailable-snapshot shortcut.");

            for(int unsafe=0;unsafe<5;++unsafe) {
                auto guarded=observation;
                if(unsafe==0)guarded.barTrackingAuthority=true;
                if(unsafe==1)guarded.hasBarTrackingReference=true;
                if(unsafe==2)guarded.currentAnchorUsesTrackedEdge=true;
                if(unsafe==3)guarded.analysisRefresh=true;
                if(unsafe==4)guarded.pendingRefresh=true;
                Assert::IsFalse(SubtitleBoxLookahead::CanReuseMeasurement(guarded,
                    identity,640,360,11,13,false,{}),
                    L"Tracked, refreshed, or pending measurements cannot use the cold-scan shortcut.");
            }
        }
    }
    TEST_METHOD(RetainedNativeGeometryContinuesAfterSharedPlacementAuthorityExpires) {
        auto pixels=Pixels();Fill(pixels,0,0,640,360,64);Text(pixels,200,296,16);
        SubtitlePictureAuthority shared;shared.required=true;
        auto& retained=shared.inspectionCandidate;
        retained.valid=true;retained.bounds={0,45,640,315,640,360,640.0/270,ActivePictureBounds::BarAxes::NONE};
        retained.originIdentity=Identity(1);retained.originIdentity.analysisDomainKey=19;retained.policyGeneration=7;retained.continuityGeneration=9;
        retained.nativeGeometryRevision=13;
        SubtitleBoxDetector scanner;scanner.SetNearBarDistance(20);
        std::array<SubtitleBoxObservation,2> frames;
        for(unsigned i=0;i<2;++i) {
            auto id=Identity(i+1);id.analysisDomainKey=19;
            Assert::IsFalse(shared.AvailableFor(id,640,360),L"The old placement lease remains unavailable.");
            SubtitleBoxObservation pending;pending.sharedPicture=shared;pending.identity=id;
            pending.width=640;pending.height=360;pending.policyGeneration=7;pending.continuityGeneration=9;
            Assert::IsTrue(SubtitleBoxLookahead::BindNativeGeometryHint(pending));
            Assert::IsTrue(SubtitleBoxLookahead::HasSharedNativeGeometry(pending));
            Assert::IsFalse(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(pending));
            Assert::AreEqual(45,pending.pictureTop);Assert::AreEqual(315,pending.pictureBottom);
            frames[i]=SubtitleBoxLookahead::Measure(scanner,Source(pixels),{},id,false,{},7,9,shared);
            Assert::IsTrue(frames[i].inspectionCandidateUsed && frames[i].sharedNativeGeometry);
            Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(frames[i]),
                SharedMeasurementDiagnostics(frames[i]).c_str());
            Assert::AreEqual(45,frames[i].pictureTop);Assert::AreEqual(315,frames[i].pictureBottom);
            Assert::IsFalse(frames[i].barAuthority || frames[i].independentBarAnalysis || frames[i].subtitleArProof.accepted);
            Assert::IsFalse(SubtitleBoxLookahead::AdvanceBarTrackingReference(frames[i]).valid);
        }
        auto preview=SubtitleBoxLookahead::Resolve(frames.data(),frames.size(),7,9);
        SubtitleBoxPresentation presentation;
        Assert::IsTrue(presentation.Consume(preview).detected,
            L"Fresh captions use retained native positions without reviving physical/crop authority.");
        ++shared.inspectionCandidate.policyGeneration;
        auto wrongId=Identity(3);wrongId.analysisDomainKey=19;
        const auto wrongContext=SubtitleBoxLookahead::Measure(scanner,Source(pixels),{},wrongId,false,{},7,9,shared);
        Assert::IsFalse(wrongContext.sharedNativeGeometry);
    }
    TEST_METHOD(ReconstructionReadsExactNominatedGlyphsAfterNativePublication) {
        const uint64_t revision=13;
        SubtitleBoxObservation key;
        key.width=640;key.height=360;key.nearBarDistance=20;
        key.policyGeneration=7;key.continuityGeneration=9;
        key.sharedPicture.required=true;
        auto& hint=key.sharedPicture.inspectionCandidate;
        hint.valid=true;hint.bounds={0,45,640,315,640,360,640.0/270,ActivePictureBounds::BarAxes::NONE};
        hint.originIdentity=Identity(26015);hint.originIdentity.analysisDomainKey=19;
        hint.policyGeneration=7;hint.continuityGeneration=9;hint.nativeGeometryRevision=revision;
        key.sharedPicture.identity=hint.originIdentity;
        SubtitleMeasurementSampler sampler;
        std::array<SubtitleBoxObservation,3> frames;
        for(int i=0;i<3;++i) {
            auto pixels=Pixels();
            Fill(pixels,50+8*i,90,95+8*i,140,620);
            Text(pixels,175,307,22);Text(pixels,240,336,12);
            key.identity=Identity(26018+i);key.identity.analysisDomainKey=19;
            frames[i]=sampler.Measure(Source(pixels),key,{},24);
            Assert::AreEqual(2,frames[i].text.lineCount);
            Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(frames[i]),
                SharedMeasurementDiagnostics(frames[i]).c_str());
        }
        auto native=key;native.identity=frames[1].identity;
        native.sharedPicture.inspectionCandidate={};
        native.sharedPicture.identity=frames[0].identity;
        native.sharedPicture.bounds=hint.bounds;
        native.sharedPicture.bounds.trustedBarAxes=ActivePictureBounds::BarAxes::TOP_BOTTOM;
        const auto& measured=frames[1];
        SubtitleMeasurementWorker worker;
        auto nominated=key;nominated.identity=measured.identity;
        worker.Submit(nominated,[measured](SubtitleMeasurementSampler&,const SubtitleBarTrackingReference&) {return measured;});
        auto until=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        SubtitleBoxObservation read;
        while(!worker.TryRead(nominated,read) && std::chrono::steady_clock::now()<until)std::this_thread::yield();
        Assert::IsTrue(read.inspectionCandidateUsed);
        Assert::IsFalse(worker.TryRead(native,read));
        Assert::IsFalse(worker.TryRead(native,read,false,nullptr,nullptr,revision+1));
        Assert::IsTrue(worker.TryRead(native,read,false,nullptr,nullptr,revision));
        Assert::IsTrue(read.inspectionCandidateUsed && !read.sharedPicture.AvailableFor(read.identity,640,360));
        Assert::IsTrue(read.ink==measured.ink && SameAnalysisFrameIdentity(read.glyphSupportIdentity,native.identity));
        Assert::IsFalse(read.subtitleArProof.accepted || read.barStripClearance.available);
        Assert::AreEqual(0,MeasureCurrentCaptionForPresentation(read,read.text,native.identity,true,640,360).rasterWidth);

        SubtitleBoxPresentation tracker;
        auto previous=SubtitleBoxLookahead::Resolve(frames.data(),frames.size(),7,9);
        const auto acquired=tracker.Consume(previous,250,41.708);
        Assert::IsTrue(acquired.detected);
        auto preview=SubtitleBoxLookahead::Resolve(&read,1,7,9);
        const auto accepted=tracker.Consume(preview,250,41.708);
        Assert::IsTrue(accepted.detected && accepted.cue==acquired.cue);
        Assert::IsTrue(SubtitleCueContinuation::SameRect(accepted.bounds,acquired.bounds));
        Assert::IsFalse(ConfirmedSubtitleAbsentForPresentation(read,accepted,native.identity));

        auto wrong=native;wrong.identity=frames[2].identity;
        Assert::IsFalse(worker.TryRead(wrong,read,false,nullptr,nullptr,revision));
        wrong=native;++wrong.sharedPicture.bounds.top;
        Assert::IsFalse(worker.TryRead(wrong,read,false,nullptr,nullptr,revision));
        wrong=native;++wrong.continuityGeneration;
        Assert::IsFalse(worker.TryRead(wrong,read,false,nullptr,nullptr,revision));
        wrong=native;wrong.scriptHint=SubtitleScriptHint::Arabic;
        Assert::IsFalse(worker.TryRead(wrong,read,false,nullptr,nullptr,revision));
        auto invalid=measured;invalid.text.detected=false;
        Assert::IsFalse(SubtitleBoxLookahead::CanDrawInspectedCaption(invalid,native,revision));
        invalid=measured;invalid.sharedPicture.inspectionCandidate.discardedBottomOnly=true;
        Assert::IsFalse(SubtitleBoxLookahead::CanDrawInspectedCaption(invalid,native,revision));
        invalid=measured;++invalid.glyphSupportIdentity.captureTimestamp;
        Assert::IsFalse(SubtitleBoxLookahead::CanDrawInspectedCaption(invalid,native,revision));

        // A completed scan on the actual published planes wins, including a negative.
        worker.Submit(native,[native](SubtitleMeasurementSampler& scanner,const SubtitleBarTrackingReference& prior) {
            auto blank=Pixels();return scanner.Measure(Source(blank),native,prior,24);
        });
        until=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        while(!worker.TryRead(native,read) && std::chrono::steady_clock::now()<until)std::this_thread::yield();
        Assert::IsTrue(worker.TryRead(native,read,false,nullptr,nullptr,revision));
        Assert::IsTrue(read.analyzed && !read.text.detected && !read.inspectionCandidateUsed);
    }
    TEST_METHOD(ReconstructionInspectsCompletedLocalGlyphsWhenNativeSnapshotBecomesUnavailable) {
        const ActivePictureBounds bounds{0,45,640,315,640,360,640.0/270,ActivePictureBounds::BarAxes::TOP_BOTTOM};
        auto id=Identity(2954);id.analysisDomainKey=19;
        SubtitlePictureAuthority shared;shared.required=true;shared.identity=id;shared.bounds=bounds;
        shared.identity.acceptedSequence-=4;
        std::vector<uint16_t> pixels(640*360*3/2,uint16_t(512<<6));
        Fill(pixels,0,0,640,360,64);Text(pixels,200,296,16);
        SubtitleBoxDetector scanner;scanner.SetNearBarDistance(20);
        auto measured=SubtitleBoxLookahead::Measure(scanner,Source(pixels),{},id,false,{},7,9,shared);
        Assert::IsTrue(measured.glyphLocalBottom && !measured.sharedNativePhysicalSupport);
        auto request=measured;request.sharedPicture.bounds={};
        auto& hint=request.sharedPicture.inspectionCandidate;
        hint.valid=true;hint.nativeGeometryRevision=1;hint.originIdentity=id;hint.bounds=bounds;
        hint.bounds.trustedBarAxes=ActivePictureBounds::BarAxes::NONE;
        hint.policyGeneration=7;hint.continuityGeneration=9;
        Assert::IsTrue(SubtitleBoxLookahead::CanInspectPreviouslyMeasuredCaption(measured,request,1));
        SubtitleMeasurementWorker worker;
        worker.Submit(measured,[measured](SubtitleMeasurementSampler&,const SubtitleBarTrackingReference&){return measured;});
        const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        SubtitleBoxObservation read;
        while(!worker.TryRead(measured,read) && std::chrono::steady_clock::now()<until)std::this_thread::yield();
        Assert::IsTrue(read.analyzed);
        Assert::IsFalse(worker.TryRead(request,read));
        Assert::IsTrue(worker.TryRead(request,read,false,nullptr,nullptr,1));
        Assert::IsTrue(read.inspectionCandidateUsed && read.ink==measured.ink);
        Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(read));
        Assert::IsFalse(read.barAuthority || read.barStripClearance.available || read.subtitleArProof.accepted);
        Assert::AreEqual(0,MeasureCurrentCaptionForPresentation(read,read.text,id,true,640,360).rasterWidth);
        Assert::IsFalse(ConfirmedSubtitleAbsentForPresentation(read,read.text,id));
        std::array<SubtitleBoxObservation,3> movie;
        for(int i=0;i<2;++i) {
            auto prior=Identity(id.acceptedSequence-2+i);prior.analysisDomainKey=id.analysisDomainKey;
            Fill(pixels,40+8*i,90,48+8*i,98,88);
            movie[i]=SubtitleBoxLookahead::Measure(scanner,Source(pixels),{},prior,false,{},7,9,shared);
        }
        movie[2]=read;
        SubtitleBoxPresentation tracker;
        auto start=SubtitleBoxLookahead::Resolve(movie.data(),movie.size(),7,9);
        const auto first=tracker.Consume(start,250,41.708);
        Assert::IsTrue(first.detected);
        auto middle=SubtitleBoxLookahead::Resolve(movie.data()+1,2,7,9);
        Assert::IsTrue(tracker.Consume(middle,250,41.708).detected);
        auto inspected=SubtitleBoxLookahead::Resolve(&read,1,7,9);
        const auto presented=tracker.Consume(inspected,250,41.708);
        Assert::IsTrue(presented.detected && presented.cue==first.cue);
        Assert::IsTrue(SubtitleCueContinuation::SameRect(first.bounds,presented.bounds));
        Assert::IsFalse(worker.TryRead(request,read,false,nullptr,nullptr,2));
        auto wrong=request;++wrong.identity.captureTimestamp;
        Assert::IsFalse(worker.TryRead(wrong,read,false,nullptr,nullptr,1));
        wrong=request;--wrong.sharedPicture.inspectionCandidate.bounds.bottom;
        Assert::IsFalse(worker.TryRead(wrong,read,false,nullptr,nullptr,1));
        wrong=request;++wrong.continuityGeneration;
        Assert::IsFalse(worker.TryRead(wrong,read,false,nullptr,nullptr,1));
        wrong=request;wrong.sharedPicture.inspectionCandidate.discardedBottomOnly=true;
        Assert::IsFalse(worker.TryRead(wrong,read,false,nullptr,nullptr,1));
        auto invalid=measured;invalid.text.detected=false;
        Assert::IsFalse(SubtitleBoxLookahead::CanInspectPreviouslyMeasuredCaption(invalid,request,1));
        invalid=measured;invalid.glyphSupportIdentity.captureTimestamp++;
        Assert::IsFalse(SubtitleBoxLookahead::CanInspectPreviouslyMeasuredCaption(invalid,request,1));
        // A later exact requested negative has priority over the alternate positive.
        auto blank=request;blank.text={};blank.analyzed=true;blank.inspectionCandidateUsed=true;
        worker.Submit(request,[blank](SubtitleMeasurementSampler&,const SubtitleBarTrackingReference&){return blank;});
        const auto secondUntil=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        while(!worker.TryRead(request,read) && std::chrono::steady_clock::now()<secondUntil)std::this_thread::yield();
        Assert::IsTrue(worker.TryRead(request,read,false,nullptr,nullptr,1));
        Assert::IsFalse(read.text.detected);
    }
    TEST_METHOD(WorkerKeyIncludesSharedAuthorityEvenForSameSourceFrame) {
        auto a=Cue(1);a.sharedPicture.required=true;a.sharedPicture.identity=Identity(1);
        a.sharedPicture.bounds={0,45,640,315,640,360};auto b=a;
        Assert::IsTrue(SubtitleMeasurementWorker::SameKey(a,b));
        b.sharedPicture.bounds.bottom=310;Assert::IsFalse(SubtitleMeasurementWorker::SameKey(a,b));
        b=a;b.sharedPicture.bounds={};Assert::IsFalse(SubtitleMeasurementWorker::SameKey(a,b));
        b=a;b.sharedPicture.required=false;Assert::IsFalse(SubtitleMeasurementWorker::SameKey(a,b));
    }
    TEST_METHOD(PendingMeasurementUsesSharedAuthorityWhenCurrentBandsRemainValid) {
        auto pixels=Pixels();Fill(pixels,260,100,380,200,64);Text(pixels,200,290,16);
        auto key=Cue(1);key.nearBarDistance=20;
        key.sharedPicture.required=true;key.sharedPicture.identity=Identity(1);
        key.sharedPicture.bounds={0,45,640,315,640,360};SubtitleMeasurementSampler sampler;
        auto observed=sampler.Measure(Source(pixels),key,{},60);
        Assert::IsTrue(observed.text.detected,SharedMeasurementDiagnostics(observed).c_str());
        Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(observed),
            SharedMeasurementDiagnostics(observed).c_str());
        auto ready=SubtitleBoxLookahead::Resolve(&observed,1,7,8);SubtitlePendingMeasurementGuard guard;
        guard.Resolve(ready,Source(pixels),1000.0/60,250);
        SubtitleBoxPresentation presentation;
        const auto acquired=presentation.Consume(ConfirmedPreview(observed),250,1000.0/60);
        Assert::IsTrue(acquired.detected);
        for(uint64_t sequence=2;sequence<=4;++sequence) {
            SubtitleBoxPreview pending;pending.current=key;pending.current.identity=Identity(sequence);
            pending.current.sharedPicture.identity=pending.current.identity;
            Assert::IsTrue(guard.Resolve(pending,Source(pixels),1000.0/60,250));
            Assert::IsTrue(pending.current.pendingRefresh);
            Assert::AreEqual(ready.policyGeneration,pending.policyGeneration,
                L"Ordinary pending pixels preserve the accepted preview policy generation.");
            Assert::AreEqual(ready.continuityGeneration,pending.continuityGeneration,
                L"Ordinary pending pixels preserve wrapper continuity; default observation metadata cannot replace it.");
            Assert::IsTrue(SubtitleBoxLookahead::HasSharedNativeGeometry(pending.current));
            Assert::AreEqual(observed.sharedPicture.bounds.top,pending.current.pictureTop);
            Assert::AreEqual(observed.sharedPicture.bounds.bottom,pending.current.pictureBottom);
            Assert::IsFalse(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(pending.current),
                L"a pending line fingerprint cannot certify complete current glyph ownership");
            const auto pendingResult=presentation.Consume(pending,250,1000.0/60);
            Assert::IsFalse(pendingResult.detected,
                L"pending pixels keep native geometry while composition waits for a complete current scan");

            auto currentKey=key;currentKey.identity=Identity(sequence);
            currentKey.sharedPicture.identity=currentKey.identity;
            const auto current=sampler.Measure(Source(pixels),currentKey,{},60);
            Assert::IsTrue(current.text.detected,SharedMeasurementDiagnostics(current).c_str());
            Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(current),
                SharedMeasurementDiagnostics(current).c_str());
            Assert::AreEqual(observed.sharedPicture.bounds.top,current.pictureTop);
            Assert::AreEqual(observed.sharedPicture.bounds.bottom,current.pictureBottom);
            const auto currentPreview=SubtitleBoxLookahead::Resolve(&current,1,
                ready.policyGeneration,ready.continuityGeneration);
            const auto resumed=presentation.Consume(currentPreview,250,1000.0/60);
            Assert::IsTrue(resumed.detected);
            Assert::AreEqual(acquired.cue,resumed.cue,
                L"the exact current worker scan resumes the same cue at unchanged native geometry");
        }
        SubtitleBoxPreview stale;stale.current=key;stale.current.identity=Identity(5);
        stale.current.sharedPicture.bounds={};
        Assert::IsFalse(guard.Resolve(stale,Source(pixels),1000.0/60,250));
    }
    TEST_METHOD(SharedRetainedBoundsRemainNativeWhenCurrentPictureHasNoSubtitle) {
        auto pixels=BarredPixels(11,348);
        // Keep current active-picture texture and localized lights, but no
        // subtitle glyph/card component inside the retained scan rectangle.
        Fill(pixels,205,70,214,86,700);Fill(pixels,410,220,416,236,620);
        const auto source=Source(pixels);
        SubtitlePictureAuthority authority;authority.required=true;authority.identity=Identity(1);
        authority.bounds={0,45,640,315,640,360};
        auto key=Cue(1);key.nearBarDistance=0;key.sharedPicture=authority;
        SubtitleMeasurementSampler sampler;
        const auto observation=sampler.Measure(source,key,{},60);
        Assert::IsTrue(observation.sharedPicture.Matches(authority),L"Classic presentation snapshot stays intact");
        Assert::IsTrue(SubtitleBoxLookahead::HasSharedNativeGeometry(observation));
        Assert::IsTrue(observation.barAuthority);
        Assert::IsTrue(observation.barEvidence.available);
        Assert::AreEqual(11,observation.barEvidence.top);
        Assert::AreEqual(348,observation.barEvidence.bottom);
        Assert::IsFalse(observation.independentBarAnalysis,
            L"current physical boundaries remain source evidence and do not replace shared geometry");
        Assert::AreEqual(45,observation.pictureTop,L"subtitle analysis uses the retained native top");
        Assert::AreEqual(315,observation.pictureBottom,L"subtitle analysis uses the retained native bottom");
        Assert::IsFalse(observation.text.detected,
            L"unstructured current picture lights cannot acquire a caption template");
    }
    TEST_METHOD(UniformDarkRasterWithoutGlyphsDoesNotCreateSharedSubtitleSupport) {
        auto pixels=Pixels(true);Fill(pixels,0,0,640,360,64);
        SubtitlePictureAuthority authority;authority.required=true;authority.identity=Identity(1);
        authority.bounds={0,45,640,315,640,360};
        auto key=Cue(1);key.sharedPicture=authority;
        SubtitleMeasurementSampler sampler;
        const auto observation=sampler.Measure(Source(pixels),key,{},60);
        Assert::IsTrue(observation.sharedPicture.Matches(authority));
        Assert::IsFalse(observation.barAuthority,
            L"uniform darkness must not be turned into physical bar evidence");
        Assert::IsFalse(observation.text.detected);
        Assert::IsTrue(SubtitleBoxLookahead::HasSharedNativeGeometry(observation));
        Assert::IsFalse(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(observation));
    }
    TEST_METHOD(SharedCurrentSingleSideBarsDoNotReplaceNativeGeometryForTopOrBottomCue) {
        for(bool topOnly : {true,false}) {
            auto pixels=Pixels();
            if(topOnly) {
                Fill(pixels,0,315,640,360,300); // keep only the measured top bar
                Text(pixels,200,52,7);
            } else {
                Fill(pixels,0,0,640,45,300); // keep only the measured bottom bar
                Text(pixels,200,296,7);
            }
            const auto source=Source(pixels);
            SubtitlePictureAuthority authority;authority.required=true;authority.identity=Identity(1);
            authority.bounds={0,45,640,315,640,360};
            auto key=Cue(1);key.nearBarDistance=20;key.sharedPicture=authority;
            SubtitleMeasurementSampler sampler;
            const auto observation=sampler.Measure(source,key,{},60);
            Assert::IsTrue(SubtitleBoxLookahead::HasSharedNativeGeometry(observation));
            const auto physical=ExtractSubtitleBarEvidence(source);
            Assert::AreEqual(physical.available,observation.barEvidence.available);
            Assert::AreEqual(physical.top,observation.barEvidence.top);
            Assert::AreEqual(physical.bottom,observation.barEvidence.bottom);
            Assert::AreEqual(physical.available,observation.barAuthority);
            Assert::IsFalse(observation.independentBarAnalysis);
            Assert::AreEqual(45,observation.pictureTop);
            Assert::AreEqual(315,observation.pictureBottom);
            Assert::IsTrue(observation.text.detected,
                SharedMeasurementDiagnostics(observation).c_str());
            Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(observation),
                SharedMeasurementDiagnostics(observation).c_str());
        }
    }
    TEST_METHOD(SharedNativeGeometryRetainsArabicHintMultilineCaption) {
        auto pixels=BarredPixels(45,315);
        ArabicTextLine(pixels,220,258,180,14);ArabicTextLine(pixels,260,280,120,14);
        const auto source=Source(pixels);
        SubtitlePictureAuthority authority;authority.required=true;authority.identity=Identity(1);
        authority.bounds={0,45,640,315,640,360};
        auto key=Cue(1);key.nearBarDistance=20;key.scriptHint=SubtitleScriptHint::Arabic;
        key.sharedPicture=authority;
        SubtitleMeasurementSampler sampler;
        const auto observation=sampler.Measure(source,key,{},60);
        Assert::AreEqual(45,observation.pictureTop);
        Assert::AreEqual(315,observation.pictureBottom);
        Assert::IsTrue(observation.barAuthority);
        Assert::IsTrue(observation.sharedNativePhysicalSupport);
        Assert::IsTrue(observation.barEvidence.available);
        Assert::IsTrue(observation.text.detected,SharedMeasurementDiagnostics(observation).c_str());
        Assert::AreEqual(2,observation.text.lineCount,L"both Arabic-hint lines remain grouped");
    }
    TEST_METHOD(SharedCurrentEdgeThreeLineCaptionsSurviveSupportedScriptHints) {
        for(SubtitleScriptHint script : {SubtitleScriptHint::Latin,SubtitleScriptHint::Cjk,
            SubtitleScriptHint::Thai}) {
            auto pixels=BarredPixels(45,315);
            Text(pixels,200,250,15);Text(pixels,215,270,12);Text(pixels,240,290,8);
            const auto source=Source(pixels);
            SubtitlePictureAuthority authority;authority.required=true;authority.identity=Identity(1);
            authority.bounds={0,45,640,315,640,360};
            auto key=Cue(1);key.nearBarDistance=20;key.scriptHint=script;
            key.sharedPicture=authority;
            SubtitleMeasurementSampler sampler;
            const auto observation=sampler.Measure(source,key,{},60);
            Assert::AreEqual(45,observation.pictureTop);
            Assert::AreEqual(315,observation.pictureBottom);
            Assert::IsTrue(observation.barAuthority);
            Assert::IsTrue(observation.sharedNativePhysicalSupport);
            Assert::IsTrue(observation.barEvidence.available);
            Assert::IsTrue(observation.text.detected,SharedMeasurementDiagnostics(observation).c_str());
            Assert::AreEqual(3,observation.text.lineCount,
                L"three physically present rows remain grouped around the current edge anchor");
        }
        auto arabicPixels=BarredPixels(45,315);
        ArabicTextLine(arabicPixels,220,250,180,14);
        ArabicTextLine(arabicPixels,235,270,150,14);
        ArabicTextLine(arabicPixels,260,290,120,14);
        const auto arabicSource=Source(arabicPixels);
        SubtitlePictureAuthority arabicAuthority;arabicAuthority.required=true;
        arabicAuthority.identity=Identity(1);arabicAuthority.bounds={0,45,640,315,640,360};
        auto arabicKey=Cue(1);arabicKey.nearBarDistance=20;
        arabicKey.scriptHint=SubtitleScriptHint::Arabic;arabicKey.sharedPicture=arabicAuthority;
        SubtitleMeasurementSampler arabicSampler;
        const auto arabic=arabicSampler.Measure(arabicSource,arabicKey,{},60);
        Assert::AreEqual(45,arabic.pictureTop);Assert::AreEqual(315,arabic.pictureBottom);
        Assert::IsTrue(arabic.sharedNativePhysicalSupport);
        Assert::IsTrue(arabic.text.detected,SharedMeasurementDiagnostics(arabic).c_str());
        Assert::AreEqual(3,arabic.text.lineCount,
            L"three joined Arabic rows remain grouped around the current edge anchor");
    }
    TEST_METHOD(PendingSharedCueUsesCurrentGlyphSupportWithoutPhysicalBarEvidence) {
        auto pixels=Pixels();Fill(pixels,260,100,380,200,64);Text(pixels,200,290,16);
        SubtitlePictureAuthority authority;authority.required=true;authority.identity=Identity(1);
        authority.bounds={0,45,640,315,640,360};
        auto key=Cue(1);key.nearBarDistance=20;key.sharedPicture=authority;
        SubtitleMeasurementSampler sampler;
        const auto observed=sampler.Measure(Source(pixels),key,{},60);
        Assert::IsTrue(observed.text.detected,SharedMeasurementDiagnostics(observed).c_str());
        SubtitlePendingMeasurementGuard guard;
        auto accepted=SubtitleBoxLookahead::Resolve(&observed,1,0,0);
        guard.Resolve(accepted,Source(pixels),1000.0/60,250);

        // Keep the complete current cue support unchanged while replacing the
        // surrounding raster with bright picture pixels. Shared AR bounds are
        // still the scan rectangle; bar evidence is intentionally absent.
        auto noBars=Pixels(true);Fill(noBars,0,0,640,360,300);
        Text(noBars,200,290,16);
        SubtitleBoxPreview pending;pending.current=key;pending.current.identity=Identity(2);
        pending.current.sharedPicture.identity=pending.current.identity;
        Assert::IsFalse(guard.Resolve(pending,Source(noBars),1000.0/60,250),
            L"a pending fingerprint cannot invent complete current glyph/backing evidence");
        Assert::IsFalse(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(pending.current));
        key.identity=Identity(2);key.sharedPicture.identity=key.identity;
        const auto current=sampler.Measure(Source(noBars),key,{},60);
        Assert::IsTrue(SubtitleBoxLookahead::HasSharedNativeGeometry(current));
        Assert::IsTrue(current.text.detected,SharedMeasurementDiagnostics(current).c_str());
        Assert::IsFalse(current.barAuthority);
        Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(current));
        Assert::AreEqual(45,current.pictureTop);Assert::AreEqual(315,current.pictureBottom);
    }
    TEST_METHOD(PendingSharedCueKeepsFreshPixelsWhenPhysicalBandsMove) {
        auto pixels=Pixels();Fill(pixels,260,100,380,200,64);Text(pixels,200,290,16);
        SubtitlePictureAuthority authority;authority.required=true;authority.identity=Identity(1);
        authority.bounds={0,45,640,315,640,360};
        auto key=Cue(1);key.nearBarDistance=20;key.sharedPicture=authority;
        SubtitleMeasurementSampler sampler;
        const auto observed=sampler.Measure(Source(pixels),key,{},60);
        Assert::IsTrue(observed.text.detected,SharedMeasurementDiagnostics(observed).c_str());
        SubtitlePendingMeasurementGuard guard;
        guard.Resolve(SubtitleBoxLookahead::Resolve(&observed,1,0,0),Source(pixels),1000.0/60,250);
        auto shifted=BarredPixels(60,300);Text(shifted,200,290,16);
        auto pending=SubtitleBoxPreview{};pending.current=key;pending.current.identity=Identity(2);
        pending.current.sharedPicture.identity=pending.current.identity;
        Assert::IsFalse(guard.Resolve(pending,Source(shifted),1000.0/60,250),
            L"pending fingerprints do not grant a new current-source cleanup certificate");
        Assert::IsFalse(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(pending.current));
        key.identity=Identity(2);key.sharedPicture.identity=key.identity;
        const auto current=sampler.Measure(Source(shifted),key,{},60);
        Assert::IsTrue(SubtitleBoxLookahead::HasSharedNativeGeometry(current));
        Assert::IsTrue(current.text.detected,SharedMeasurementDiagnostics(current).c_str());
        Assert::AreEqual(45,current.pictureTop);Assert::AreEqual(315,current.pictureBottom);
    }

    TEST_METHOD(ActualBacklogDropPendingThenCurrentScanRetainsAcquiredCue) {
        ActivePictureDecisionTimeline timeline;
        timeline.Reset(1);
        auto first=CompleteBackedCue(4497);
        first.identity.analysisDomainKey=7;
        first.independentBarAnalysis=true;
        first.barEvidence.available=true;first.barEvidence.top=45;first.barEvidence.bottom=315;
        auto dropped=first.identity;dropped.acceptedSequence=4498;
        dropped.sourceFrameNumber=4498;dropped.captureTimestamp=4498000;
        auto pendingIdentity=first.identity;pendingIdentity.acceptedSequence=4499;
        pendingIdentity.sourceFrameNumber=4499;pendingIdentity.captureTimestamp=4499000;
        auto current=first;current.identity.acceptedSequence=4500;
        current.identity.sourceFrameNumber=4500;current.identity.captureTimestamp=4500000;
        for(const auto& id : {first.identity,dropped,pendingIdentity,current.identity})
            Assert::IsTrue(timeline.TrackAcceptedFrame(id));
        const auto before=timeline.ContinuityGeneration();
        SubtitleBoxPresentation tracker;
        auto initial=Resolve({first});initial.continuityGeneration=before;
        const auto acquired=tracker.Consume(initial);
        Assert::IsTrue(acquired.detected);
        Assert::IsTrue(tracker.HasAcceptedSourceTemplate());
        Assert::IsTrue(tracker.AcceptedTemplateIdentity().acceptedSequence==4497);
        // The submitted output may still select source 4496 here; the current
        // source tracker and future immutable output packet have distinct clocks.
        timeline.MarkConsumed(first.identity);
        timeline.MarkDiscarded(dropped,4498,ActivePictureDiscardReason::BacklogRecovery);
        const auto after=timeline.ContinuityGeneration();
        Assert::IsTrue(timeline.OnlyBacklogRetirementBetween(
            tracker.AcceptedTemplateIdentity(),pendingIdentity,
            tracker.AcceptedTemplateContinuity(),after));
        auto pending=SubtitleBoxPreview{};pending.current=current;
        pending.current.identity=pendingIdentity;
        pending.policyGeneration=initial.policyGeneration;
        pending.continuityGeneration=after;
        Assert::IsFalse(tracker.Consume(pending,250,1000.0/24.0,
            &first.identity,true).detected);
        timeline.MarkConsumed(pendingIdentity);
        Assert::IsTrue(timeline.OnlyBacklogRetirementBetween(
            tracker.AcceptedTemplateIdentity(),current.identity,
            tracker.AcceptedTemplateContinuity(),after),
            L"A processed but unproven intervening source is known, not a cue vote.");
        current.continuityGeneration=after;
        auto completed=Resolve({current});completed.continuityGeneration=after;
        const auto resumed=tracker.Consume(completed,250,1000.0/24.0,
            &first.identity,true);
        Assert::IsTrue(resumed.detected);
        Assert::IsFalse(resumed.held);
        Assert::AreEqual(acquired.cue,resumed.cue);
        Assert::IsTrue(tracker.AcceptedTemplateIdentity().acceptedSequence==4500);
    }
    TEST_METHOD(BacklogOnlyCurrentScanReassociatesSubmittedCueWithoutFutureVote) {
        auto first=CompleteBackedCue(1);
        first.independentBarAnalysis=true;
        first.barEvidence.available=true;first.barEvidence.top=45;first.barEvidence.bottom=315;
        auto initial=Resolve({first});
        SubtitleBoxPresentation tracker;
        const auto accepted=tracker.Consume(initial);
        Assert::IsTrue(accepted.detected);
        auto pending=SubtitleBoxPreview{};
        pending.current=first;pending.current.identity=Identity(4);
        pending.continuityGeneration=9;pending.policyGeneration=initial.policyGeneration;
        Assert::IsFalse(tracker.Consume(pending,250,1000.0/24.0,
            &first.identity,true).detected,
            L"A missing worker result must not emit remembered cue pixels.");
        auto current=first;current.identity=Identity(5);
        current.continuityGeneration=9;
        auto live=Resolve({current});live.continuityGeneration=9;
        const auto resumed=tracker.Consume(live,250,1000.0/24.0,
            &first.identity,true);
        Assert::IsTrue(resumed.detected);
        Assert::IsFalse(resumed.held);
        Assert::AreEqual(accepted.cue,resumed.cue);
        Assert::IsTrue(std::string(tracker.DecisionReason())=="backlog-current-cue-reassociated");
    }
    TEST_METHOD(BacklogReassociationAllowsOfferedButUnusedBarReference) {
        auto first=CompleteBackedCue(1);
        first.independentBarAnalysis=true;
        first.barEvidence.available=true;
        first.barEvidence.top=45;first.barEvidence.bottom=315;
        SubtitleBoxPresentation tracker;
        const auto acquired=tracker.Consume(Resolve({first}));
        Assert::IsTrue(acquired.detected);
        auto current=first;
        current.identity=Identity(5);
        current.continuityGeneration=9;
        current.hasBarTrackingReference=true; // Offered; neither edge consumed it.
        current.barTrackingAuthority=false;
        current.currentAnchorUsesTrackedEdge=false;
        current.barEvidence.topRevalidatedAtReference=false;
        current.barEvidence.bottomRevalidatedAtReference=false;
        auto live=Resolve({current});
        live.continuityGeneration=9;
        const auto resumed=tracker.Consume(live,250,1000.0/24.0,
            &first.identity,true);
        Assert::IsTrue(resumed.detected);
        Assert::IsFalse(resumed.held);
        Assert::AreEqual(acquired.cue,resumed.cue);
        Assert::IsTrue(std::string(tracker.DecisionReason())==
            "backlog-current-cue-reassociated");
    }
    TEST_METHOD(BacklogOnlyReassociationRejectsNewOwnedInkAndChangedGlyphs) {
        auto first=CompleteBackedCue(1);
        first.independentBarAnalysis=true;
        first.barEvidence.available=true;first.barEvidence.top=45;first.barEvidence.bottom=315;
        for(int scenario=0;scenario<3;++scenario) {
            SubtitleBoxPresentation tracker;
            const auto acquired=tracker.Consume(Resolve({first}));
            Assert::IsTrue(acquired.detected);
            auto current=first;current.identity=Identity(5);
            current.continuityGeneration=9;
            if(scenario==0) {
                auto ink=std::make_shared<SubtitleInkSnapshot>(*current.ink);
                const size_t pixel=size_t(340)*ink->width+480;
                ink->rawInk[pixel/64]|=uint64_t(1)<<(pixel%64);
                ink->ownedInk[pixel/64]|=uint64_t(1)<<(pixel%64);
                current.ink=ink;
            }
            if(scenario==1) {
                auto ink=std::make_shared<SubtitleInkSnapshot>(*current.ink);
                for(int y=318;y<332;++y)for(int x=200;x<440;++x) {
                    const size_t pixel=size_t(y)*ink->width+x;
                    ink->rawInk[pixel/64]&=~(uint64_t(1)<<(pixel%64));
                }
                current.ink=ink;
            }
            if(scenario==2)current.identity.analysisDomainKey++;
            auto preview=Resolve({current});preview.continuityGeneration=9;
            const auto result=tracker.Consume(preview,250,1000.0/24.0,
                &first.identity,true);
            Assert::IsFalse(result.detected && result.cue==acquired.cue,
                L"New ink, changed glyphs, or a changed domain cannot borrow the submitted cue.");
        }
    }
    TEST_METHOD(BackedMinorCoverageVariationRetainsCueBeyondGrace) {
        const auto initial=CompleteBackedCue(1);
        SubtitleBoxPresentation tracker;const auto acquired=tracker.Consume(Resolve({initial}));
        Assert::IsTrue(acquired.detected);
        for(int frame=2;frame<35;++frame) {
            auto current=CompleteBackedCue(frame);
            auto ink=std::make_shared<SubtitleInkSnapshot>(*current.ink);
            // Lose one of fourteen raster rows (7.1%) from every first-line
            // glyph. Local shape checks still pass; no new strokes appear.
            for(int x=200;x<440;++x) {
                const size_t bit=size_t(318)*640+x;
                ink->rawInk[bit/64]&=~(uint64_t(1)<<(bit%64));
            }
            current.ink=ink;
            SubtitleBoxLookahead::InkMatchDiagnostics d;
            Assert::IsFalse(SubtitleBoxLookahead::SameInkAtReference(initial,current));
            Assert::IsTrue(SubtitleBoxLookahead::ConfidentSameInk(initial,current,&d));
            Assert::IsTrue(d.backingConfirmed);Assert::IsTrue(d.minimumCoverage>=90);
            const auto result=tracker.Consume(Resolve({current}),250,1000.0/60);
            Assert::IsTrue(result.detected);Assert::AreEqual(acquired.cue,result.cue);
            Assert::AreEqual(acquired.bounds.top,result.bounds.top);
            Assert::AreEqual(acquired.bounds.right,result.bounds.right);
        }
    }
    TEST_METHOD(BackedConfidenceCannotHideRemovedGlyphOrInventBacking) {
        const auto initial=CompleteBackedCue(1);auto current=CompleteBackedCue(2);
        auto ink=std::make_shared<SubtitleInkSnapshot>(*current.ink);
        for(int y=318;y<332;++y)for(int x=200;x<205;++x) {
            const size_t bit=size_t(y)*640+x;ink->rawInk[bit/64]&=~(uint64_t(1)<<(bit%64));
        }
        current.ink=ink;
        Assert::IsFalse(SubtitleBoxLookahead::ConfidentSameInk(initial,current));
        current=CompleteBackedCue(3);ink=std::make_shared<SubtitleInkSnapshot>(*current.ink);
        ink->blackBacking.clear();
        for(int x=200;x<440;++x) {
            const size_t bit=size_t(318)*640+x;ink->rawInk[bit/64]&=~(uint64_t(1)<<(bit%64));
        }
        current.ink=ink;
        Assert::IsFalse(SubtitleBoxLookahead::ConfidentSameInk(initial,current));
    }

    TEST_METHOD(ConfirmedHeldExtensionUpdatesOnlyAnOverlappingCurrentCardCleanup) {
        for(bool overlaps:{false,true}) {
            auto first=Cue(1),lock=Cue(2);
            first.pictureBottom=lock.pictureBottom=329;
            first.text.sourcePanel=lock.text.sourcePanel={186,306,446,329};
            first.text.capturePanel=lock.text.capturePanel={190,310,442,329};
            first.text.capturePanelMeasured=lock.text.capturePanelMeasured=true;
            SubtitleBoxPresentation tracker;const auto acquired=tracker.Consume(Resolve({first,lock}));
            Assert::IsTrue(acquired.detected);
            auto current=Cue(2);current.pictureBottom=329;current.text.detected=false;
            current.text.capturePanelMeasured=true;
            current.text.capturePanel={overlaps?438:446,314,466,329};
            current.text.sourcePanel={overlaps?434:442,310,470,329};
            auto ink=std::make_shared<SubtitleInkSnapshot>(*current.ink);AddNewGlyph(*ink,448,318);
            current.ink=ink;auto next=current;next.identity=Identity(3);
            const auto extended=tracker.Consume(Resolve({current,next}));
            Assert::IsTrue(extended.detected);Assert::AreEqual(acquired.cue,extended.cue);
            Assert::IsTrue(extended.bounds.right>acquired.bounds.right);
            Assert::AreEqual(overlaps?470:446,extended.sourcePanel.right,
                L"only current card proof overlapping the acquired card may enlarge held cleanup");
            Assert::IsTrue(extended.capturePanel.right>=456 && extended.capturePanel.right<470,
                L"the full cleanup fringe must not become glyph capture authority");
        }
    }
    TEST_METHOD(CurrentVerifiedTerminalGlyphIsNotClippedByFrozenCueBounds) {
        auto first=Cue(1),locked=Cue(2);
        first.text.bounds=locked.text.bounds={196,314,440,336};
        SubtitleBoxPresentation tracker;SubtitlePaddingGuard padding;SubtitleCutPastePresentation placement;
        auto preview=Resolve({first,locked});const auto acquired=tracker.Consume(preview);
        const auto margin=padding.Consume(acquired,preview,SubtitleBoxPadding(30),SubtitlePaddingPolicy{true});
        auto display=padding.DisplayBounds();
        const auto before=placement.Consume(acquired,preview,margin,0,&display);
        Assert::IsTrue(before.valid);
        auto current=Cue(2);current.text.lineBounds[0].right=444;current.text.bounds.right=448;
        auto ink=std::make_shared<SubtitleInkSnapshot>(*current.ink);
        // A small currently measured terminal mark can stay below the separate
        // large-extension tracker's component threshold. It still belongs to
        // the detector's accepted line and must survive the frozen envelope.
        for(int y=325;y<328;++y)for(int x=441;x<444;++x) {
            const size_t pixel=size_t(y)*ink->width+x;
            ink->rawInk[pixel/64]|=uint64_t{1}<<(pixel%64);
            ink->ownedInk[pixel/64]|=uint64_t{1}<<(pixel%64);
        }
        current.ink=ink;auto next=current;next.identity=Identity(3);
        preview=Resolve({current,next});const auto tracked=tracker.Consume(preview);
        Assert::IsTrue(tracked.detected);Assert::AreEqual(acquired.cue,tracked.cue);
        Assert::AreEqual(acquired.bounds.right,tracked.bounds.right);
        const auto stableMargin=padding.Consume(tracked,preview,SubtitleBoxPadding(30),SubtitlePaddingPolicy{true});
        display=padding.DisplayBounds();const auto moved=placement.Consume(tracked,preview,stableMargin,0,&display);
        Assert::IsTrue(moved.valid);Assert::IsTrue(moved.glyphLines[0].right>=444);
        Assert::IsTrue(moved.content.right>=444,L"verified current punctuation must reach the composition mask");
        Assert::IsTrue(SubtitleBoxLookahead::SameLine(before.destination,moved.destination,0),
            L"correcting extraction inside existing headroom must not breathe the displayed panel");
    }
    TEST_METHOD(MovingInterGlyphPicturePreservesCompleteCueDuringRegrouping) {
        auto first=Cue(1,true),second=Cue(2,true);
        first.pictureBottom=second.pictureBottom=329;
        SubtitleBoxPresentation tracker;
        const auto acquired=tracker.Consume(Resolve({first,second}));
        Assert::IsTrue(acquired.detected);
        for(uint64_t sequence=2;sequence<62;++sequence) {
            auto current=LowerOnlyCue(sequence);
            current.pictureBottom=329;
            auto ink=std::make_shared<SubtitleInkSnapshot>(*current.ink);
            // Picture texture changes in every inter-glyph gap. None of these
            // short fragments is a glyph, and all acquired glyphs stay exact.
            for(int gap=0;gap<26;++gap)for(int dy=0;dy<6;++dy)for(int dx=0;dx<4;++dx) {
                const int y=318+int(sequence%2)*5+dy,x=205+gap*9+dx;
                const size_t pixel=size_t(y)*ink->width+x;
                ink->rawInk[pixel/64]|=uint64_t{1}<<(pixel%64);
            }
            current.ink=ink;
            Assert::IsTrue(SubtitleBoxLookahead::SameInkAtReference(first,current));
            auto next=current;next.identity=Identity(sequence+1);
            const auto result=tracker.Consume(Resolve({current,next}));
            Assert::IsTrue(result.detected);Assert::AreEqual(acquired.cue,result.cue);
            Assert::AreEqual(2,result.lineCount);
            Assert::IsTrue(SubtitleBoxLookahead::SameLine(acquired.bounds,result.bounds,0));
        }
    }
    TEST_METHOD(RealNewSecondLineExpandsCurrentCueAndBlankFrameStopsIt) {
        auto single=Pixels();Text(single,175,307,22);
        auto doubleLine=single;Text(doubleLine,240,336,12);
        auto blank=Pixels();
        const auto first=Measure(single,1),lock=Measure(single,2);
        const auto expanded=Measure(doubleLine,2),confirmed=Measure(doubleLine,3);
        const auto gone=Measure(blank,3);
        Assert::AreEqual(1,first.text.lineCount);
        Assert::AreEqual(2,expanded.text.lineCount);
        SubtitleBoxPresentation tracker;
        const auto acquired=tracker.Consume(Resolve({first,lock}));
        const auto complete=tracker.Consume(Resolve({expanded,confirmed}));
        Assert::IsTrue(complete.detected);Assert::AreEqual(2,complete.lineCount);
        Assert::AreEqual(acquired.cue,complete.cue);
        Assert::IsTrue(complete.bounds.bottom>acquired.bounds.bottom);
        auto returning=Measure(doubleLine,4);
        Assert::IsFalse(tracker.Consume(Resolve({gone,returning})).detected,
            L"future return cannot justify moving text absent from current pixels");
    }
    TEST_METHOD(CurrentGlyphsRemainMovedThroughLastFiveFramesBeforeDifferentCue) {
        auto pixels=Pixels();Text(pixels,175,307,22);Text(pixels,240,336,12);
        auto changed=Pixels();Text(changed,175,307,22,true);Text(changed,240,336,12,true);
        SubtitleBoxPresentation tracker;SubtitleCutPastePresentation placement;
        const auto first=Measure(pixels,1),lock=Measure(pixels,2);
        const auto acquiredPreview=Resolve({first,lock});
        const auto acquired=tracker.Consume(acquiredPreview);
        const auto originalPlacement=placement.Consume(acquired,acquiredPreview);
        Assert::IsTrue(originalPlacement.valid);
        for(uint64_t sequence=2;sequence<=6;++sequence) {
            auto current=Measure(pixels,sequence);current.text={};
            // The queue has already crossed the subtitle boundary. There is
            // no future old grouping available to authorize a timed bridge.
            auto next=Measure(changed,sequence+1);
            const auto preview=Resolve({current,next});
            const auto result=tracker.Consume(preview);
            const auto moved=placement.Consume(result,preview);
            Assert::IsTrue(result.detected && result.held && moved.valid);
            Assert::AreEqual(acquired.cue,result.cue);
            Assert::IsTrue(SubtitleBoxLookahead::SameLine(acquired.bounds,result.bounds,0));
            Assert::IsTrue(SubtitleBoxLookahead::SameLine(originalPlacement.destination,moved.destination,0));
        }
        auto next=Measure(changed,7),confirmed=Measure(changed,8);
        const auto replacement=tracker.Consume(Resolve({next,confirmed}));
        Assert::IsTrue(replacement.detected);Assert::IsTrue(replacement.cue!=acquired.cue);
        auto blank=Pixels();
        Assert::IsFalse(tracker.Consume(Resolve({Measure(blank,8),Measure(changed,9)})).detected);
    }
    TEST_METHOD(SegmentationMissWithNewSecondLineCannotReuseIncompleteOldCue) {
        auto single=Pixels();Text(single,175,307,22);
        auto both=single;Text(both,240,336,12);
        const auto first=Measure(single,1),lock=Measure(single,2);
        auto current=Measure(both,2);current.text={};
        SubtitleBoxRect novelLine;
        Assert::IsTrue(SubtitleBoxLookahead::FindNewInkExtension(*first.ink,*current.ink,
            first.text.lineBounds[0],first.width,first.height,novelLine),
            L"the current second line must be recognized as an unconfirmed glyph extension");
        SubtitleBoxPresentation tracker;
        Assert::IsTrue(tracker.Consume(Resolve({first,lock})).detected);
        auto oldReturns=Measure(single,3);
        Assert::IsFalse(tracker.Consume(Resolve({current,oldReturns})).detected,
            L"new current glyphs outside the reference require complete reacquisition");
    }
    TEST_METHOD(TotalSegmentationMissCanExpandEstablishedCueOnlyWithConfirmedCurrentInk) {
        auto single=Pixels();Text(single,175,307,22);
        auto both=single;Text(both,240,336,12);
        const auto first=Measure(single,1),lock=Measure(single,2);
        SubtitleBoxPresentation tracker;
        const auto acquired=tracker.Consume(Resolve({first,lock}));
        Assert::IsTrue(acquired.detected);
        auto missed=Measure(both,2);missed.text={};
        auto next1=Measure(both,3),next2=Measure(both,4),next3=Measure(both,5);
        next1.text={};next2.text={};next3.text={};
        const auto expanded=tracker.Consume(Resolve({missed,next1,next2,next3}));
        Assert::IsTrue(expanded.detected,
            L"current and queued glyph pixels can complete an already acquired cue through a grouping miss");
        Assert::AreEqual(acquired.cue,expanded.cue);
        Assert::IsTrue(expanded.bounds.bottom>acquired.bounds.bottom);
        const auto geometry=SubtitleCutPastePresentation{}.Consume(expanded,Resolve({missed,next1,next2,next3}));
        Assert::IsTrue(geometry.valid);Assert::IsTrue(geometry.content.bottom>=350,
            L"a confirmed second row must reach extraction, not only the displayed bounds");
        Assert::IsTrue(geometry.glyphLines[1].Valid());
        const auto retained=tracker.Consume(Resolve({next1,next2,next3}));
        Assert::IsTrue(retained.detected);
        Assert::AreEqual(expanded.cue,retained.cue);
        Assert::IsTrue(SubtitleBoxLookahead::SameLine(expanded.bounds,retained.bounds,0));
        auto blankPixels=Pixels();
        auto blank=Measure(blankPixels,4);blank.text={};
        Assert::IsFalse(tracker.Consume(Resolve({blank,next3})).detected,
            L"an accepted extension cannot carry the cue across a blank frame");
    }
    TEST_METHOD(TotalMissExtensionNeedsFullProofAndCannotCrossContextOrChangedText) {
        auto single=Pixels();Text(single,175,307,22);
        auto both=single;Text(both,240,336,12);
        const auto first=Measure(single,1),lock=Measure(single,2);
        auto missed=Measure(both,2);missed.text={};
        auto next1=Measure(both,3),next2=Measure(both,4),next3=Measure(both,5);
        next1.text={};next2.text={};next3.text={};
        auto checkRejected=[&](SubtitleBoxObservation current,
            std::initializer_list<SubtitleBoxObservation> following) {
            SubtitleBoxPresentation tracker;
            Assert::IsTrue(tracker.Consume(Resolve({first,lock})).detected);
            std::vector<SubtitleBoxObservation> frames{current};
            frames.insert(frames.end(),following.begin(),following.end());
            const auto preview=SubtitleBoxLookahead::Resolve(frames.data(),frames.size(),7,8);
            Assert::IsFalse(tracker.Consume(preview).detected);
        };
        checkRejected(missed,{next1,next2});
        auto vanished=Measure(single,3);
        checkRejected(missed,{vanished,next2,next3});
        auto workLimited=missed;workLimited.text.workLimit=true;
        checkRejected(workLimited,{next1,next2,next3});
        auto noBar=missed;noBar.barAuthority=false;noBar.barTrackingAuthority=false;
        checkRejected(noBar,{next1,next2,next3});
        auto gap=missed;gap.identity=Identity(3);
        checkRejected(gap,{next1,next2,next3});
        auto changed=Pixels();Text(changed,175,307,22,true);Text(changed,240,336,12);
        auto changedMiss=Measure(changed,2);changedMiss.text={};
        checkRejected(changedMiss,{next1,next2,next3});
        auto blankPixels=Pixels();auto blank=Measure(blankPixels,2);blank.text={};
        checkRejected(blank,{next1,next2,next3});
    }
    TEST_METHOD(WeakCurrentGlyphCoverageKeepsEstablishedBoxAcrossTenFrames) {
        const auto first=Cue(1,true),lock=Cue(2,true);
        auto weakened=[](uint64_t sequence,bool partial) {
            auto current=Cue(sequence,true);
            if(partial) {
                current.text.lineCount=1;
                current.text.bounds=current.text.lineBounds[0];
            } else current.text={};
            auto ink=std::make_shared<SubtitleInkSnapshot>(*current.ink);
            for(int y=0;y<ink->height;++y)for(int x=0;x<ink->width;++x) {
                if(!ink->Get(x,y,true) || (x+y+int(sequence)%3)%16!=0)continue;
                const size_t bit=size_t(y)*ink->width+x;
                ink->rawInk[bit/64]&=~(uint64_t{1}<<(bit%64));
            }
            current.ink=ink;
            return current;
        };
        auto sample=weakened(2,false);
        Assert::IsFalse(SubtitleBoxLookahead::SameInkAtReference(first,sample));
        Assert::IsTrue(SubtitleBoxLookahead::SameInkAtReference(first,sample,90));
        SubtitleBoxPresentation tracker;
        const auto acquired=tracker.Consume(Resolve({first,lock}));
        Assert::IsTrue(acquired.detected);
        for(uint64_t sequence=2;sequence<12;++sequence) {
            auto current=weakened(sequence,sequence%2==0);
            auto following=weakened(sequence+1,(sequence+1)%2==0);
            const auto held=tracker.Consume(Resolve({current,following}),250,20.0);
            Assert::IsTrue(held.detected && held.held,
                L"each distinct source frame must still supply positive per-line glyph and bar pixels");
            Assert::AreEqual(acquired.cue,held.cue);
            Assert::IsTrue(SubtitleBoxLookahead::SameLine(acquired.bounds,held.bounds,0));
        }
        for(uint64_t sequence=12;sequence<=13;++sequence) {
            auto current=weakened(sequence,false);
            auto following=weakened(sequence+1,false);
            const auto held=tracker.Consume(Resolve({current,following}),250,20.0);
            Assert::IsTrue(held.detected && held.held,
                L"the hysteresis margin must also cover 240 ms of the 250 ms grace period");
            Assert::AreEqual(acquired.cue,held.cue);
        }
        auto exhausted=weakened(14,false);
        const auto released=tracker.Consume(Resolve({exhausted}),250,20.0);
        Assert::IsFalse(released.detected,
            L"weak evidence alone must not preserve a stale subtitle indefinitely");
        auto missingUpper=Cue(12,true);missingUpper.text={};
        auto ink=std::make_shared<SubtitleInkSnapshot>(*missingUpper.ink);
        const auto& upper=first.text.lineBounds[0];
        for(int y=upper.top;y<upper.bottom;++y)for(int x=upper.left;x<upper.right;++x) {
            const size_t bit=size_t(y)*ink->width+x;
            ink->rawInk[bit/64]&=~(uint64_t{1}<<(bit%64));
        }
        missingUpper.ink=ink;
        Assert::IsFalse(tracker.Consume(Resolve({missingUpper,Cue(13,true)})).detected,
            L"an absent learned row cannot use the unchanged companion to extend the hold");
    }
    TEST_METHOD(BlackBackingAllowsPartialInkButNotBlankRowsOrNewStrokes) {
        auto reference=Cue(1,true);
        auto original=std::make_shared<SubtitleInkSnapshot>(*reference.ink);
        original->blackBacking.resize(original->rawInk.size());
        for(size_t i=0;i<original->rawInk.size();++i)original->blackBacking[i]=~original->rawInk[i];
        reference.ink=original;
        auto weaken=[&](uint64_t sequence,int divisor) {
            auto current=reference;current.identity=Identity(sequence);current.text={};
            auto ink=std::make_shared<SubtitleInkSnapshot>(*original);
            for(int y=0;y<ink->height;++y)for(int x=0;x<ink->width;++x)
                if(ink->Get(x,y,true) && (x+y)%divisor==0) {
                    const size_t bit=size_t(y)*ink->width+x;
                    ink->rawInk[bit/64]&=~(uint64_t{1}<<(bit%64));
                }
            current.ink=ink;return current;
        };
        auto weak=weaken(2,4);
        Assert::IsFalse(SubtitleBoxLookahead::SameInkAtReference(reference,weak,90));
        Assert::IsTrue(SubtitleBoxLookahead::BackedPartialInkAtReference(reference,weak));
        SubtitleBoxPresentation tracker;
        const auto acquired=tracker.Consume(Resolve({reference}));Assert::IsTrue(acquired.detected);
        for(int frame=2;frame<=16;++frame) {
            const auto held=tracker.Consume(Resolve({weaken(frame,4)}));
            Assert::IsTrue(held.detected && held.held);
            Assert::AreEqual(acquired.cue,held.cue);
            Assert::IsTrue(SubtitleBoxLookahead::SameLine(acquired.bounds,held.bounds,0));
            Assert::AreEqual(std::string("grace-black-panel-partial-ink"),std::string(tracker.DecisionReason()));
        }
        Assert::IsFalse(tracker.Consume(Resolve({weaken(17,4)})).detected);
        auto missing=weak;auto missingInk=std::make_shared<SubtitleInkSnapshot>(*weak.ink);
        for(int y=318;y<332;++y)for(int x=200;x<440;++x) {
            const size_t bit=size_t(y)*640+x;missingInk->rawInk[bit/64]&=~(uint64_t{1}<<(bit%64));
        }
        missing.ink=missingInk;
        Assert::IsFalse(SubtitleBoxLookahead::BackedPartialInkAtReference(reference,missing),
            L"unchanged backing and the remaining line cannot preserve a missing line");
        auto bright=weak;auto brightInk=std::make_shared<SubtitleInkSnapshot>(*weak.ink);
        std::fill(brightInk->blackBacking.begin(),brightInk->blackBacking.end(),0);
        bright.ink=brightInk;
        Assert::IsFalse(SubtitleBoxLookahead::BackedPartialInkAtReference(reference,bright));
        auto replacement=weak;auto changedInk=std::make_shared<SubtitleInkSnapshot>(*weak.ink);
        // Fill the gaps inside a learned glyph envelope: no new outer box is needed.
        for(int y=318;y<332;++y)for(int x=204;x<209;++x) {
            const size_t bit=size_t(y)*640+x;changedInk->rawInk[bit/64]|=uint64_t{1}<<(bit%64);
        }
        replacement.ink=changedInk;
        Assert::IsFalse(SubtitleBoxLookahead::BackedPartialInkAtReference(reference,replacement));
        auto third=weaken(2,3);
        Assert::IsFalse(SubtitleBoxLookahead::BackedPartialInkAtReference(reference,third));
        reference.text.sourcePanel={190,300,450,315};third.text=reference.text;
        Assert::IsTrue(SubtitleBoxLookahead::BackedPartialInkAtReference(reference,third),
            L"a matching freshly measured panel permits 60 percent coverage per line");
    }
    TEST_METHOD(BackedTrackingToleratesOneMissingGlyphAndConfirmedNewCueOverrides) {
        auto reference=Cue(1,true);
        auto old=std::make_shared<SubtitleInkSnapshot>(*reference.ink);
        old->blackBacking.resize(old->rawInk.size());
        for(size_t i=0;i<old->rawInk.size();++i)old->blackBacking[i]=~old->rawInk[i];
        reference.ink=old;
        auto partial=reference;partial.identity=Identity(2);
        auto ink=std::make_shared<SubtitleInkSnapshot>(*old);
        for(int y=318;y<332;++y)for(int x=200;x<205;++x) {
            const size_t bit=size_t(y)*640+x;ink->rawInk[bit/64]&=~(uint64_t{1}<<(bit%64));
        }
        partial.ink=ink;
        Assert::IsFalse(SubtitleBoxLookahead::SameInkAtReference(reference,partial,90));
        Assert::IsTrue(SubtitleBoxLookahead::BackedPartialInkAtReference(reference,partial));
        SubtitleBoxPresentation tracker;
        const auto first=tracker.Consume(Resolve({reference}));
        auto changed=partial;changed.text.lineSignatures[0].fill(0xff);
        auto following=changed;following.identity=Identity(3);
        const auto next=tracker.Consume(Resolve({changed,following}));
        Assert::IsTrue(next.detected && !next.held);Assert::IsTrue(next.cue!=first.cue);
    }
    TEST_METHOD(DetectorPublishesIndependentBlackBackingOnGroupingMiss) {
        auto pixels=Pixels();Text(pixels,175,307,22);Text(pixels,240,336,12);
        const auto first=Measure(pixels,1);
        auto current=Measure(pixels,2);current.text={};
        Assert::IsTrue(first.text.detected);
        Assert::IsTrue(SubtitleBoxLookahead::StableBlackBacking(first,current));
        Assert::IsTrue(SubtitleBoxLookahead::BackedPartialInkAtReference(first,current));
    }
    TEST_METHOD(StabilityTelemetryIdentifiesBriefSameCueRecoveryWithoutRepeatNoise) {
        SubtitleStabilityTelemetry telemetry;
        auto a=Cue(1,true);auto result=a.text;result.cue=1;
        Assert::IsTrue(telemetry.Observe(a,result,true,20).changed);
        Assert::IsFalse(telemetry.Observe(a,result,true,20).changed);
        auto miss=Cue(2,true);miss.text={};
        auto held=result;held.held=true;
        const auto detectorDrop=telemetry.Observe(miss,held,true,20);
        Assert::IsTrue(detectorDrop.detectorLost && detectorDrop.holdStarted);
        Assert::IsFalse(detectorDrop.outputLost);
        miss.identity=Identity(3);
        Assert::IsTrue(telemetry.Observe(miss,{},false,20).outputLost);
        const auto recovered=telemetry.Observe(Cue(4,true),result,true,20);
        Assert::IsTrue(recovered.outputRegained && recovered.detectorRegained && recovered.suspectedFlash);
        Assert::AreEqual(20.0,recovered.gapMs);
        Assert::AreEqual(uint64_t{1},recovered.flashes);
        miss.identity=Identity(5);telemetry.Observe(miss,{},false,20);
        auto reset=Cue(6,true);reset.discontinuity=true;
        Assert::IsFalse(telemetry.Observe(reset,result,true,20).suspectedFlash);
    }
    TEST_METHOD(ResourceLimitHoldsOnlyCompleteCurrentBackedInkForConfiguredSourceTime) {
        for(const double rate:{24.0,60.0})for(const int hold:{0,250,500}) {
            SubtitleBoxPresentation tracker;
            const auto acquired=tracker.Consume(Resolve({CompleteBackedCue(1),CompleteBackedCue(2)}),hold,1000.0/rate);
            Assert::IsTrue(acquired.detected);
            const int allowed=int(hold*rate/1000.0+0.000001);
            for(int frame=1;frame<=allowed+1;++frame) {
                auto limited=CompleteBackedCue(frame+1);limited.text={};limited.text.workLimit=true;
                const auto preview=Resolve({limited});
                const auto result=tracker.Consume(preview,hold,1000.0/rate);
                Assert::AreEqual(frame<=allowed,result.detected);
                if(result.detected) {
                    Assert::IsTrue(result.held);Assert::AreEqual(acquired.cue,result.cue);
                    Assert::AreEqual(std::string("grace-resource-limit-current-ink"),std::string(tracker.DecisionReason()));
                    for(int repeat=0;repeat<5;++repeat)
                        Assert::AreEqual(result.cue,tracker.Consume(preview,hold,1000.0/rate).cue);
                }
            }
        }
    }
    TEST_METHOD(ResourceLimitCannotAcquireOrUseIncompleteStaleChangedOrUnbackedInk) {
        for(int damage=0;damage<10;++damage) {
            auto first=CompleteBackedCue(1),limited=CompleteBackedCue(2);
            SubtitleBoxPresentation tracker;
            Assert::IsTrue(tracker.Consume(Resolve({first,CompleteBackedCue(2)})).detected);
            auto ink=std::make_shared<SubtitleInkSnapshot>(*limited.ink);
            limited.text.workLimit=true; // even a partial positive grouping cannot acquire
            if(damage==0)ink->rawEvidenceComplete=false;
            if(damage==1)std::fill(ink->rawInk.begin(),ink->rawInk.end(),0);
            if(damage==2)std::fill(ink->blackBacking.begin(),ink->blackBacking.end(),0);
            if(damage==3)limited.analysisRefresh=true;
            if(damage==4)limited.pendingRefresh=true;
            if(damage==5)AddNewGlyph(*ink,445,318);
            if(damage==6) {AddNewGlyph(*ink,290,297);AddNewGlyph(*ink,303,297);}
            if(damage==7)limited.identity.transportGeneration++;
            if(damage==8)ink->rawInk.pop_back();
            limited.ink=damage==9?first.ink:ink;
            Assert::IsFalse(tracker.Consume(Resolve({limited})).detected);
            SubtitleBoxPresentation onset;
            Assert::IsFalse(onset.Consume(Resolve({limited})).detected);
        }
    }
    TEST_METHOD(ResourceLimitLocalWordOrCompanionLossCannotBorrowQueuedRestoration) {
        for(bool entireLine:{false,true}) {
            auto first=CompleteBackedCue(1),limited=CompleteBackedCue(2);
            SubtitleBoxPresentation tracker;
            Assert::IsTrue(tracker.Consume(Resolve({first,CompleteBackedCue(2)})).detected);
            auto ink=std::make_shared<SubtitleInkSnapshot>(*limited.ink);
            for(int y=318;y<332;++y)for(int x=200;x<(entireLine?440:203);++x) {
                const size_t p=size_t(y)*ink->width+x;
                ink->rawInk[p/64]&=~(uint64_t(1)<<(p%64));
            }
            limited.ink=ink;limited.text={};limited.text.workLimit=true;
            Assert::IsFalse(tracker.Consume(Resolve({limited,CompleteBackedCue(3)})).detected,
                L"current local text change or missing companion overrides a queued identical return");
        }
    }
    TEST_METHOD(ResourceLimitBriefRecoveryRetainsCueAndFreshDetectionRenewsGrace) {
        SubtitleBoxPresentation tracker;
        const auto acquired=tracker.Consume(Resolve({CompleteBackedCue(1),CompleteBackedCue(2)}));
        for(uint64_t sequence=2;sequence<20;++sequence) {
            auto current=CompleteBackedCue(sequence);
            if(sequence%3) {current.text={};current.text.workLimit=true;}
            const auto result=tracker.Consume(Resolve({current}),250,1000.0/24);
            Assert::IsTrue(result.detected);Assert::AreEqual(acquired.cue,result.cue);
            Assert::AreEqual(sequence%3!=0,result.held);
        }
    }
    TEST_METHOD(GraceDurationUsesSourceCadenceAndRepeatedFramesDoNotRenewIt) {
        for(const double rate:{24.0,30.0,60.0,120.0}) for(const int hold:{0,250,500}) {
            SubtitleBoxPresentation tracker;
            const auto reference=Cue(1,true);
            const auto acquired=tracker.Consume(Resolve({reference,Cue(2,true)}),hold,1000.0/rate);
            Assert::IsTrue(acquired.detected);
            const int allowed=int(hold*rate/1000.0+0.000001);
            for(int frame=1;frame<=allowed+1;++frame) {
                auto weak=Cue(frame+1,true);weak.text={};
                auto ink=std::make_shared<SubtitleInkSnapshot>(*weak.ink);
                for(int y=0;y<ink->height;++y)for(int x=0;x<ink->width;++x)
                    if(ink->Get(x,y,true) && (x+y)%16==0) {
                        const size_t bit=size_t(y)*ink->width+x;
                        ink->rawInk[bit/64]&=~(uint64_t{1}<<(bit%64));
                    }
                weak.ink=ink;
                const auto preview=Resolve({weak});
                const auto result=tracker.Consume(preview,hold,1000.0/rate);
                Assert::AreEqual(frame<=allowed,result.detected);
                if(result.detected) {
                    Assert::AreEqual(acquired.cue,result.cue);
                    for(int repeat=0;repeat<5;++repeat)
                        Assert::AreEqual(result.cue,tracker.Consume(preview,hold,1000.0/rate).cue);
                }
            }
        }
    }
    TEST_METHOD(ConfirmedLargeNewRowCanExpandBeyondNinetyPercentOfRaster) {
        auto reference=Cue(1,false);
        auto current=std::make_shared<SubtitleInkSnapshot>(*reference.ink);
        // A large-font upper row spans 94% of the raster. Its individual
        // glyph components are modest; only the full row exceeds the former
        // 90% extension cap.
        for(int glyph=0;glyph<38;++glyph)
            AddNewGlyph(*current,10+glyph*16,292);
        SubtitleBoxRect extension;
        Assert::IsTrue(SubtitleBoxLookahead::FindNewInkExtension(*reference.ink,*current,
            reference.text.lineBounds[0],reference.width,reference.height,extension),
            L"a plausible centered large-font row below the detector's 98% cap must be discoverable");
        const std::wstring evidence=L"extension="+std::to_wstring(extension.left)+L","+
            std::to_wstring(extension.top)+L".."+std::to_wstring(extension.right)+L","+
            std::to_wstring(extension.bottom);
        Assert::IsTrue(extension.left<=10 && extension.right>=610 && extension.top<=292 && extension.bottom>=306,
            evidence.c_str());
    }
    TEST_METHOD(WeakTemplateCannotHideNewInkOrChangedDetectedRow) {
        const auto first=Cue(1,true),lock=Cue(2,true);
        auto weak=Cue(2,true);
        auto ink=std::make_shared<SubtitleInkSnapshot>(*weak.ink);
        for(int y=0;y<ink->height;++y)for(int x=0;x<ink->width;++x)
            if(ink->Get(x,y,true) && (x+y)%16==0) {
                const size_t bit=size_t(y)*ink->width+x;
                ink->rawInk[bit/64]&=~(uint64_t{1}<<(bit%64));
            }
        weak.ink=ink;
        Assert::IsTrue(SubtitleBoxLookahead::SameInkAtReference(first,weak,90));
        auto checkRejected=[&](SubtitleBoxObservation current) {
            SubtitleBoxPresentation tracker;
            Assert::IsTrue(tracker.Consume(Resolve({first,lock})).detected);
            Assert::IsFalse(tracker.Consume(Resolve({current})).detected);
        };
        auto changedLine=weak;
        changedLine.text.lineSignatures[0].fill(0xaa);
        {
            SubtitleBoxPresentation tracker;
            const auto acquired=tracker.Consume(Resolve({first,lock}));
            const auto changed=tracker.Consume(Resolve({changedLine}));
            Assert::IsTrue(!changed.detected || changed.cue!=acquired.cue,
                L"a detected changed row cannot borrow the old cue identity");
        }
        auto newInk=weak;newInk.text={};
        auto extendedInk=std::make_shared<SubtitleInkSnapshot>(*ink);
        for(int glyph=0;glyph<3;++glyph)AddNewGlyph(*extendedInk,455+glyph*12,318);
        newInk.ink=extendedInk;
        checkRejected(newInk);
        auto noBar=weak;noBar.text={};noBar.barAuthority=false;
        checkRejected(noBar);
        auto gap=weak;gap.text={};gap.identity=Identity(3);
        checkRejected(gap);
        auto workLimit=weak;workLimit.text={};workLimit.text.workLimit=true;
        checkRejected(workLimit);
    }
    TEST_METHOD(UnchangedGroupingStillDiscoversAndTracksAnActualNewSecondLine) {
        struct Workspace {
            SubtitleBoxObservation first,lock,current,next,next2,next3,removed,stillRemoved;
            SubtitleBoxPresentation tracker,unconfirmed;
        };
        auto workspace=std::make_unique<Workspace>();
        auto& first=workspace->first;
        auto& lock=workspace->lock;
        auto& current=workspace->current;
        auto& next=workspace->next;
        auto& next2=workspace->next2;
        auto& next3=workspace->next3;
        auto& removed=workspace->removed;
        auto& stillRemoved=workspace->stillRemoved;
        auto& tracker=workspace->tracker;
        auto& unconfirmed=workspace->unconfirmed;
        auto single=Pixels();Text(single,175,307,22);
        auto both=single;Text(both,240,336,12);
        first=Measure(single,1);lock=Measure(single,2);
        current=Measure(both,2);next=Measure(both,3);
        const auto completeBounds=current.text.bounds;
        // Simulate repeated detector under-grouping while raw current pixels
        // contain a newly appeared second line on every frame.
        current.text=first.text;next.text=first.text;
        const auto acquired=ConsumeOnHeap(tracker,{&first,&lock});
        next2=next;next2.identity=Identity(4);next2.text=first.text;
        next3=next;next3.identity=Identity(5);next3.text=first.text;
        const auto expanded=ConsumeOnHeap(tracker,{&current,&next,&next2,&next3});
        Assert::IsTrue(expanded.detected);Assert::AreEqual(acquired.cue,expanded.cue);
        Assert::IsTrue(expanded.bounds.bottom>=completeBounds.bottom-4);
        Assert::IsTrue(expanded.bounds.bottom>acquired.bounds.bottom);
        const auto retained=ConsumeOnHeap(tracker,{&next});
        Assert::IsTrue(retained.detected);Assert::AreEqual(expanded.cue,retained.cue);
        Assert::IsTrue(SubtitleBoxLookahead::SameLine(expanded.bounds,retained.bounds,0));
        removed=Measure(single,4);stillRemoved=Measure(single,5);
        const auto shortened=ConsumeOnHeap(tracker,{&removed,&stillRemoved});
        Assert::IsTrue(shortened.detected);Assert::IsTrue(shortened.cue!=expanded.cue);
        Assert::IsTrue(shortened.bounds.bottom<expanded.bounds.bottom);
        ConsumeOnHeap(unconfirmed,{&first,&lock});
        const auto awaiting=ConsumeOnHeap(unconfirmed,{&current,&next});
        Assert::IsTrue(awaiting.detected);
        Assert::IsTrue(SubtitleBoxLookahead::SameLine(acquired.bounds,awaiting.bounds,0),
            L"unconfirmed scene candidates cannot resize or revoke the validated current cue");
    }
    TEST_METHOD(NormalDetectedLocalGlyphChangeCannotReuseCoarseCueIdentity) {
        auto before=Pixels();Text(before,175,307,22);Text(before,240,336,12);
        auto changed=before;Text(changed,175+13*10,307,1,true);
        const auto first=Measure(before,1),lock=Measure(before,2);
        const auto current=Measure(changed,2),next=Measure(changed,3);
        Assert::IsTrue(current.text.detected);
        Assert::IsTrue(SubtitleBoxLookahead::SameCue(first,current),
            L"one changed letter can fit the coarse whole-line signature tolerance");
        Assert::IsFalse(SubtitleBoxLookahead::SameInkAtReference(first,current));
        SubtitleBoxPresentation tracker;
        const auto acquired=tracker.Consume(Resolve({first,lock}));
        const auto replacement=tracker.Consume(Resolve({current,next}));
        Assert::IsTrue(replacement.detected);Assert::IsTrue(replacement.cue!=acquired.cue);
    }
    TEST_METHOD(OneSampleStemThickeningIsNotANewDetachedCharacter) {
        auto first=Cue(1,true),current=LowerOnlyCue(2);
        auto ink=std::make_shared<SubtitleInkSnapshot>(*current.ink);
        // Captured antialiasing can add a one-sample column alongside an
        // unchanged stem. The original stem remains present at every row.
        for(int y=320;y<329;++y) {
            const size_t pixel=size_t(y)*ink->width+205;
            ink->rawInk[pixel/64]|=uint64_t{1}<<(pixel%64);
        }
        current.ink=ink;
        Assert::IsTrue(SubtitleBoxLookahead::SameInkAtReference(first,current));
        SubtitleBoxPresentation tracker;
        const auto acquired=tracker.Consume(Resolve({first,Cue(2,true)}));
        const auto held=tracker.Consume(Resolve({current}));
        Assert::IsTrue(held.detected);Assert::AreEqual(acquired.cue,held.cue);
    }
    TEST_METHOD(IsolatedStableSceneComponentsCannotInventALineOrDistantWord) {
        auto first=Cue(1,true),lock=Cue(2,true);
        SubtitleBoxPresentation tracker;
        const auto acquired=tracker.Consume(Resolve({first,lock}));
        auto current=Cue(2,true),next=Cue(3,true);
        auto ink=std::make_shared<SubtitleInkSnapshot>(*current.ink);
        AddNewGlyph(*ink,310,292); // One centered bright shape above the row.
        AddNewGlyph(*ink,100,318); // Baseline aligned, implausibly distant.
        current.ink=ink;next.ink=ink;
        const auto result=tracker.Consume(Resolve({current,next}));
        Assert::IsTrue(result.detected);Assert::AreEqual(acquired.cue,result.cue);
        Assert::IsTrue(SubtitleBoxLookahead::SameLine(acquired.bounds,result.bounds,0));
        auto extendedInk=std::make_shared<SubtitleInkSnapshot>(*ink);
        AddNewGlyph(*extendedInk,448,318); // A legitimate nearby extension.
        current.ink=extendedInk;next.ink=extendedInk;
        current.identity=Identity(3);next.identity=Identity(4);
        const auto extended=tracker.Consume(Resolve({current,next}));
        Assert::IsTrue(extended.detected);Assert::IsTrue(extended.bounds.right>acquired.bounds.right);
        Assert::AreEqual(acquired.bounds.left,extended.bounds.left,
            L"a valid nearby extension cannot lend support to a disconnected distant scene component");
    }
    TEST_METHOD(NewGlyphInsideOldLineWhitespaceRejectsCachedIdentity) {
        auto first=Cue(1,true),current=LowerOnlyCue(2);
        auto ink=std::make_shared<SubtitleInkSnapshot>(*current.ink);
        // A new full-height narrow character occupies an old gap. It lies
        // outside all acquired component envelopes but inside the old line.
        for(int y=318;y<332;++y)for(int x=206;x<208;++x) {
            const size_t pixel=size_t(y)*ink->width+x;
            ink->rawInk[pixel/64]|=uint64_t{1}<<(pixel%64);
        }
        current.ink=ink;
        Assert::IsFalse(SubtitleBoxLookahead::SameInkAtReference(first,current));
        SubtitleBoxPresentation tracker;
        Assert::IsTrue(tracker.Consume(Resolve({first,Cue(2,true)})).detected);
        current.text={};
        Assert::IsFalse(tracker.Consume(Resolve({current,Cue(3,true)})).detected);
    }
    TEST_METHOD(NewStrokeInsideAcquiredGlyphHoleRejectsCachedIdentity) {
        auto before=Pixels();Text(before,175,307,22);Text(before,240,336,12);
        auto after=before;
        // Fill one letter's previously empty interior without removing any
        // old stroke. Coverage alone would incorrectly accept this edit.
        Fill(after,175+13*10+2,309,175+13*10+6,319,700);
        const auto reference=Measure(before,1),current=Measure(after,2);
        Assert::IsFalse(SubtitleBoxLookahead::SameInkAtReference(reference,current));
    }
    TEST_METHOD(FreshAcceptedCueAfterBridgeDoesNotRetainHeldDiagnosticFlag) {
        SubtitleBoxPresentation tracker;
        const auto first=tracker.Consume(Resolve({Cue(1),Cue(2)}));
        auto miss=Cue(2);miss.text={};
        const auto held=tracker.Consume(Resolve({miss,Cue(3)}));
        Assert::IsTrue(held.detected && held.held);
        const auto fresh=tracker.Consume(Resolve({Cue(3,true),Cue(4)}));
        Assert::IsTrue(fresh.detected);Assert::IsFalse(fresh.held);
        Assert::AreEqual(first.cue,fresh.cue);Assert::AreEqual(1,fresh.lineCount);
    }
    TEST_METHOD(OneSegmentationMissBridgesOnlyWithCurrentInkAndQueuedReturn) {
        auto pixels=Pixels();Text(pixels,175,307,22);Text(pixels,240,336,12);
        const auto first=Measure(pixels,1),second=Measure(pixels,2),third=Measure(pixels,3);
        Assert::IsTrue(SubtitleBoxLookahead::SameInkAtReference(first,second));
        auto miss=second;miss.text={};
        SubtitleBoxPresentation tracker;const auto acquired=tracker.Consume(Resolve({first,second}));
        const auto held=tracker.Consume(Resolve({miss,third}));
        Assert::IsTrue(held.detected && held.held);Assert::AreEqual(acquired.cue,held.cue);
        Assert::AreEqual(acquired.observations,held.observations,L"rescue is not segmentation confirmation");
        Assert::IsTrue(SubtitleBoxLookahead::SameLine(acquired.bounds,held.bounds,0));
        const auto returned=tracker.Consume(Resolve({third}));
        Assert::IsTrue(returned.detected && !returned.held);Assert::AreEqual(acquired.cue,returned.cue);
    }
    TEST_METHOD(ExactCurrentInkSurvivesLookaheadCueBoundaryButConfirmedChangedTextDoesNot) {
        auto oldPixels=Pixels();Text(oldPixels,175,307,22);Text(oldPixels,240,336,12);
        const auto first=Measure(oldPixels,1),lockedFrame=Measure(oldPixels,2),
            current=Measure(oldPixels,3);
        SubtitleBoxPresentation tracker;
        const auto acquired=tracker.Consume(Resolve({first,lockedFrame}));
        Assert::IsTrue(acquired.detected);
        Assert::AreEqual(acquired.cue,tracker.Consume(Resolve({lockedFrame})).cue);

        auto changedPixels=Pixels();Text(changedPixels,175,307,22,true);Text(changedPixels,240,336,12);
        const auto changed=Measure(changedPixels,4),changedNext=Measure(changedPixels,5);
        const auto boundary=Resolve({current,changed});
        Assert::AreEqual(1u,boundary.matchingFrames,L"the next frame starts a different cue");
        Assert::IsFalse(boundary.currentLinesConfirmed);
        const auto retained=tracker.Consume(boundary);
        Assert::IsTrue(retained.detected,L"exact current pixels still prove the established cue");
        Assert::AreEqual(acquired.cue,retained.cue);
        Assert::IsTrue(SubtitleBoxLookahead::SameLine(acquired.bounds,retained.bounds,0));

        const auto newCue=tracker.Consume(Resolve({changed,changedNext}));
        Assert::IsTrue(newCue.detected,L"two frames confirm the changed text");
        Assert::IsTrue(newCue.cue!=acquired.cue,L"changed fixed-coordinate glyphs break the old cue");
    }
    TEST_METHOD(ExactCurrentGlyphValidationOutlivesSegmentationBudgetWithoutRepeatConfirmation) {
        auto pixels=Pixels();Text(pixels,175,307,22);Text(pixels,240,336,12);
        auto a=Measure(pixels,1),b=Measure(pixels,2),c=Measure(pixels,3),d=Measure(pixels,4),e=Measure(pixels,5);
        SubtitleBoxPresentation tracker;const auto acquired=tracker.Consume(Resolve({a,b}));
        b.text={};c.text={};
        const auto one=tracker.Consume(Resolve({b,c,d}));
        Assert::IsTrue(one.detected && one.held);
        const auto repeat=tracker.Consume(Resolve({b,c,d}));
        Assert::AreEqual(one.cue,repeat.cue);Assert::AreEqual(one.observations,repeat.observations);
        const auto two=tracker.Consume(Resolve({c,d}));Assert::IsTrue(two.detected && two.held);
        d.text={};
        const auto third=tracker.Consume(Resolve({d,e}));
        Assert::IsTrue(third.detected && third.held,
            L"fresh exact current glyph proof does not expire with the segmentation bridge budget");
        Assert::AreEqual(acquired.cue,third.cue);
        Assert::AreEqual(acquired.observations,third.observations);
        Assert::IsTrue(acquired.detected);
    }
    TEST_METHOD(UnconfirmedExpandedGroupingMayBridgeButConfirmedNewTextWins) {
        auto pixels=Pixels();Text(pixels,175,307,22);Text(pixels,240,336,12);
        const auto a=Measure(pixels,1),b=Measure(pixels,2),c=Measure(pixels,3);
        SubtitleBoxPresentation tracker;const auto old=tracker.Consume(Resolve({a,b}));
        auto noisy=b;noisy.text.bounds.left-=20;noisy.text.lineBounds[0].left-=20;
        const auto held=tracker.Consume(Resolve({noisy,c}));
        Assert::IsTrue(held.detected && held.held);Assert::AreEqual(old.cue,held.cue);
        auto changed=Pixels();Text(changed,175,307,22,true);Text(changed,240,336,12);
        const auto n3=Measure(changed,3),n4=Measure(changed,4);
        const auto next=tracker.Consume(Resolve({n3,n4}));
        Assert::IsTrue(next.detected && !next.held);Assert::IsTrue(next.cue!=old.cue);
    }
    TEST_METHOD(BlankCueEndCannotBridgeEvenWhenIdenticalTextReturnsNextFrame) {
        auto pixels=Pixels();Text(pixels,175,307,22);Text(pixels,240,336,12);
        auto blank=Pixels();SubtitleBoxPresentation tracker;
        const auto a=Measure(pixels,1),b=Measure(pixels,2),returned=Measure(pixels,3);
        Assert::IsTrue(tracker.Consume(Resolve({a,b})).detected);
        Assert::IsFalse(tracker.Consume(Resolve({Measure(blank,2),returned})).detected);
        SubtitleBoxPresentation fresh;auto miss=b;miss.text={};
        Assert::IsFalse(fresh.Consume(Resolve({miss,returned})).detected,L"rescue cannot start a cue");
    }
    enum class ReplacementGlyphs { Previous, Current, BarFringe, ChangedCompanion };
    enum class UpperEdgeDetail {
        OriginalTrial, Normal, BottomFringe, EditedCharacter, AddedCharacter, MissingCharacter,
        InteriorStroke, DetachedDot, LowerStroke, Overlay
    };

    static SubtitleBoxObservation MeasureRecordedReplacement(uint64_t sequence, ReplacementGlyphs glyphs,
        UpperEdgeDetail detail=UpperEdgeDetail::OriginalTrial)
    {
        const int width=3840, height=2160;
        std::vector<uint16_t> pixels(size_t(width)*height*3/2, uint16_t(512<<6));
        const auto fill=[&](int left,int top,int right,int bottom,int level) {
            for(int y=top;y<bottom;++y)
                std::fill_n(pixels.begin()+size_t(y)*width+left,right-left,uint16_t(level<<6));
        };
        const bool previous=glyphs==ReplacementGlyphs::Previous;
        const bool upperEdgeTrial=detail!=UpperEdgeDetail::OriginalTrial;
        const int frameOffset=int(sequence-(upperEdgeTrial?500:1901));
        fill(0,0,width,height,64);
        fill(0,263,width,1897,300+20*frameOffset);
        const int movingLeft=500+250*frameOffset;
        fill(movingLeft,1200,movingLeft+254,1897,350);
        const int upperLeft=previous?1152:1468;
        fill(upperLeft-42,1719,width-upperLeft+42,1897,64);
        for(int row=0;row<2;++row) {
            const bool upper=row==0;
            const int left=upper?upperLeft:(previous?1432:1648);
            const int count=upper?(previous?29:17):(previous?19:10);
            const int top=upper?(upperEdgeTrial?1754:1756):1904;
            const int bottom=upper && upperEdgeTrial && !previous?1825:top+(!upper && previous?76:92);
            for(int i=0;i<count;++i) {
                if(upper && i==5 && detail==UpperEdgeDetail::MissingCharacter)continue;
                const int x=left+i*54;
                const int right=x+32+(upper && !previous && i==count-1?4:0);
                if(upper && (glyphs==ReplacementGlyphs::ChangedCompanion ||
                    (i==5 && detail==UpperEdgeDetail::EditedCharacter))) {
                    fill(x,top,x+8,bottom,700);
                    fill(x,top,right,top+8,700);
                    fill(x,top+40,x+28,top+52,700);
                    fill(x,bottom-8,right,bottom,700);
                } else {
                    fill(x,top,right,bottom,700);
                    if(previous) {
                        fill(x+8,top,x+24,top+40,64);
                        fill(x+8,top+50,x+24,bottom,64);
                    } else {
                        fill(x+8,top+8,x+24,bottom-8,64);
                    }
                }
            }
        }
        // Three step-four sample cells at the edge of a single lower glyph.
        // Upper and lower rows keep the same overall two-line cue rectangle.
        if(glyphs==ReplacementGlyphs::BarFringe)fill(1644,1912,1648,1924,700);

        if(upperEdgeTrial && !previous) {
            // A fixed two-pixel native descender supplies the exact narrow row
            // bound without adding any ink to the detector's step-four grid.
            fill(1577,1825,1579,1832,700);
            if(detail==UpperEdgeDetail::BottomFringe)fill(1522,1825,1526,1829,700);
            const int x=1468+5*54;
            if(detail==UpperEdgeDetail::AddedCharacter)fill(x+36,1770,x+44,1816,700);
            if(detail==UpperEdgeDetail::InteriorStroke)fill(x+8,1788,x+12,1792,700);
            if(detail==UpperEdgeDetail::DetachedDot)fill(x+44,1796,x+48,1800,700);
            if(detail==UpperEdgeDetail::LowerStroke)fill(1656,1936,1660,1940,700);
            if(detail==UpperEdgeDetail::Overlay)fill(x+32,1768,x+52,1824,700);
        }

        auto source=Source(pixels);
        source.width=width;source.height=height;source.rowBytes=source.chromaRowBytes=width*2;
        source.range=AnalysisLumaRange::Limited;
        const ActivePictureFrameIdentity id{2,sequence,sequence+(upperEdgeTrial?44:15718),sequence*417083,5,1,1,12123};
        SubtitlePictureAuthority shared;
        shared.required=true;shared.identity=id;
        const int sharedTop=upperEdgeTrial?254:262;
        shared.bounds={0,sharedTop,width,height-sharedTop,width,height,double(width)/(height-2*sharedTop),
            ActivePictureBounds::BarAxes::TOP_BOTTOM};
        SubtitleBoxDetector detector;detector.SetNearBarDistance(20);
        return SubtitleBoxLookahead::Measure(detector,source,ExtractActivePictureEvidence(source),
            id,false,{},7,9,shared);
    }

    __declspec(noinline) static std::unique_ptr<SubtitleBoxPreview> RecordedReplacementWindow(
        const SubtitleBoxObservation& first,const SubtitleBoxObservation& second,bool trace=true)
    {
        const std::vector<SubtitleBoxObservation> frames={first,second};
        const ActivePictureFrameIdentity owned[]={first.identity,second.identity};
        return std::make_unique<SubtitleBoxPreview>(SubtitleBoxLookahead::ResolveOwnedWindow(
            frames.data(),owned,2,7,9,trace?"test-owned":nullptr));
    }

    TEST_METHOD(RecordedUpperEdgeJitterAcquiresTheReplacementOnSource502)
    {
        using namespace SubtitleBoxLookahead;
        const auto measure=[](uint64_t seq,ReplacementGlyphs glyphs,UpperEdgeDetail detail) {
            return MeasureRecordedReplacement(seq,glyphs,detail);
        };
        const std::vector<SubtitleBoxObservation> frames={
            measure(500,ReplacementGlyphs::Previous,UpperEdgeDetail::Normal),
            measure(501,ReplacementGlyphs::Previous,UpperEdgeDetail::Normal),
            measure(502,ReplacementGlyphs::Current,UpperEdgeDetail::BottomFringe),
            measure(503,ReplacementGlyphs::Current,UpperEdgeDetail::Normal),
            measure(504,ReplacementGlyphs::Current,UpperEdgeDetail::BottomFringe),
            measure(505,ReplacementGlyphs::Current,UpperEdgeDetail::BottomFringe)};
        auto tracker=std::make_unique<SubtitleBoxPresentation>();
        auto placement=std::make_unique<SubtitleCutPastePresentation>();
        uint64_t previousCue=0,replacementCue=0;
        for(size_t i=0;i+1<frames.size();++i) {
            const auto& current=frames[i];const auto& next=frames[i+1];
            const auto preview=RecordedReplacementWindow(current,next);
            const auto text=tracker->Consume(*preview);
            const auto move=placement->Consume(text,*preview);
            if(i<2) {
                Assert::IsTrue(text.detected && move.valid);
                if(i==0)previousCue=text.cue;
                Assert::AreEqual(previousCue,text.cue);
                continue;
            }
            const int bottom=i==3?1832:1836;
            const SubtitleBoxRect upper{1468,1754,2368,bottom};
            Assert::IsTrue(current.ink && next.ink && current.ink!=next.ink);
            Assert::IsTrue(SameLine(current.text.lineBounds[1],upper,0));
            Assert::IsTrue(SameLine(current.text.lineBounds[0],next.text.lineBounds[0],0));
            Assert::IsTrue(SimilarSignature(current.text.lineSignatures[0],next.text.lineSignatures[0]));
            if(i==2 || i==3) {
                SubtitleCuePairTrace normalized;
                Assert::IsFalse(SimilarSignature(current.text.lineSignatures[1],next.text.lineSignatures[1],&normalized));
                Assert::IsTrue(normalized.signatureDelta*100>normalized.signatureTotal*MaxLineSignatureDifferencePercent);
            }
            Assert::IsTrue(preview->futureAvailable && preview->currentLinesConfirmed);
            Assert::AreEqual(2u,preview->matchingFrames);
            Assert::IsTrue(preview->current.ink==current.ink && SameLine(preview->text.lineBounds[1],upper,0));
            Assert::AreEqual(uint64_t(544+i),preview->current.identity.sourceFrameNumber);
            Assert::IsTrue(text.detected && move.valid && move.pictureCapture.Valid());
            if(i==2) {
                Assert::IsFalse(text.held || text.confirmationPending);
                Assert::IsTrue(text.cue!=previousCue && SameLine(text.lineBounds[1],upper,0));
                replacementCue=text.cue;
            }
            Assert::AreEqual(replacementCue,text.cue);
        }
    }

    TEST_METHOD(RecordedUpperEdgeJitterCannotConfirmChangedCharactersOrOverlayPixels)
    {
        using namespace SubtitleBoxLookahead;
        const auto tall=MeasureRecordedReplacement(502,ReplacementGlyphs::Current,UpperEdgeDetail::BottomFringe);
        const auto tallNext=MeasureRecordedReplacement(503,ReplacementGlyphs::Current,UpperEdgeDetail::BottomFringe);
        const auto old=MeasureRecordedReplacement(500,ReplacementGlyphs::Previous,UpperEdgeDetail::Normal);
        const auto lock=MeasureRecordedReplacement(501,ReplacementGlyphs::Previous,UpperEdgeDetail::Normal);
        auto established=std::make_unique<SubtitleBoxPresentation>();
        Assert::IsTrue(established->Consume(*RecordedReplacementWindow(old,lock)).detected);
        Assert::IsTrue(established->Consume(*RecordedReplacementWindow(lock,tall)).detected);
        for(const auto detail:{UpperEdgeDetail::EditedCharacter,UpperEdgeDetail::AddedCharacter,
            UpperEdgeDetail::MissingCharacter,UpperEdgeDetail::InteriorStroke,UpperEdgeDetail::DetachedDot,
            UpperEdgeDetail::LowerStroke,UpperEdgeDetail::Overlay}) {
            for(bool reverse:{false,true}) {
                const auto changed=MeasureRecordedReplacement(reverse?502:503,ReplacementGlyphs::Current,detail);
                const auto& first=reverse?changed:tall;
                const auto& next=reverse?tallNext:changed;
                Assert::AreEqual(2,first.text.lineCount);Assert::AreEqual(2,next.text.lineCount);
                Assert::IsTrue(SameLine(changed.text.lineBounds[1],{1468,1754,2368,1832},0));
                Assert::IsTrue(SameLine(first.text.bounds,next.text.bounds,0));
                Assert::IsFalse(SimilarSignature(first.text.lineSignatures[1],next.text.lineSignatures[1]));
                const auto preview=RecordedReplacementWindow(first,next);
                Assert::IsTrue(preview->futureAvailable && !preview->currentLinesConfirmed);
                Assert::AreEqual(1u,preview->matchingFrames);
                auto tracker=std::make_unique<SubtitleBoxPresentation>(*established);
                Assert::IsFalse(tracker->Consume(*preview).detected);
            }
        }
    }

    TEST_METHOD(RecordedUpperEdgeJitterRequiresTwoIndependentReadySourcesInOneContext)
    {
        const auto first=MeasureRecordedReplacement(502,ReplacementGlyphs::Current,UpperEdgeDetail::BottomFringe);
        const auto shortRow=MeasureRecordedReplacement(503,ReplacementGlyphs::Current,UpperEdgeDetail::Normal);
        for(const std::string reason:{"not-analyzed","not-independent","source-context","not-owned-or-wrong-epoch"}) {
            auto next=shortRow;
            if(reason=="not-analyzed")next.analyzed=false;
            if(reason=="not-independent")next.identity=first.identity;
            if(reason=="source-context")++next.identity.sourceFormatGeneration;
            if(reason=="not-owned-or-wrong-epoch")++next.continuityGeneration;
            const auto preview=RecordedReplacementWindow(first,next);
            Assert::IsTrue(preview->available && !preview->futureAvailable);
            Assert::AreEqual(1u,preview->matchingFrames);
            Assert::IsTrue(reason==preview->confirmationTrace.stopReason);
            Assert::AreEqual(uint64_t(502),preview->current.identity.acceptedSequence);
            Assert::IsTrue(preview->current.ink==first.ink);
            auto tracker=std::make_unique<SubtitleBoxPresentation>();
            const auto currentOnly=tracker->Consume(*preview);
            Assert::IsTrue(currentOnly.detected && !currentOnly.held);
        }
    }

    TEST_METHOD(RecordedTwoLineReplacementReportsTheExactRejectedRowOnTheFirstSource)
    {
        using namespace SubtitleBoxLookahead;
        const auto old=MeasureRecordedReplacement(1901,ReplacementGlyphs::Previous);
        const auto lock=MeasureRecordedReplacement(1902,ReplacementGlyphs::Previous);
        const auto current=MeasureRecordedReplacement(1903,ReplacementGlyphs::Current);
        Assert::IsTrue(SameLine(old.text.bounds,{1142,1746,2706,1990},0));
        Assert::IsTrue(SameLine(current.text.bounds,{1458,1746,2378,2006},0));
        Assert::IsTrue(current.text.capturePanelMeasured && current.text.capturePanel.Valid());
        Assert::IsFalse(current.text.diagnosticPictureGlyphProofRequired);
        const auto warm=RecordedReplacementWindow(old,lock);
        auto established=std::make_unique<SubtitleBoxPresentation>();
        const auto previous=established->Consume(*warm);
        const auto lockPreview=RecordedReplacementWindow(lock,current);
        const auto locked=established->Consume(*lockPreview);
        Assert::IsTrue(previous.detected && locked.detected && previous.cue==locked.cue);

        for(const auto glyphs:{ReplacementGlyphs::Current,ReplacementGlyphs::BarFringe,
                               ReplacementGlyphs::ChangedCompanion}) {
            const auto next=MeasureRecordedReplacement(1904,glyphs);
            Assert::AreEqual(2,next.text.lineCount);
            Assert::IsTrue(SameLine(current.text.bounds,next.text.bounds,0));
            Assert::IsTrue(current.ink && next.ink && current.ink!=next.ink);
            const auto preview=RecordedReplacementWindow(current,next);
            const auto quiet=RecordedReplacementWindow(current,next,false);
            const auto& trace=preview->confirmationTrace;
            const auto& pair=trace.pair;
            Assert::IsTrue(preview->available && preview->futureAvailable && trace.previewStartUs>0);
            Assert::IsTrue(std::strcmp(trace.site,"test-owned")==0 && quiet->confirmationTrace.site==nullptr);
            Assert::AreEqual(uint64_t(1903),pair.base);Assert::AreEqual(uint64_t(1904),pair.candidate);
            Assert::AreEqual(uint64_t(17621),pair.baseFrame);Assert::AreEqual(uint64_t(17622),pair.candidateFrame);
            Assert::AreEqual(2,pair.baseLines);Assert::AreEqual(2,pair.candidateLines);
            Assert::AreEqual(0u,pair.contextMask);
            Assert::AreEqual(preview->matchingFrames,quiet->matchingFrames);
            auto tracker=std::make_unique<SubtitleBoxPresentation>(*established);
            const auto text=tracker->Consume(*preview);
            auto quietTracker=std::make_unique<SubtitleBoxPresentation>(*established);
            const auto quietText=quietTracker->Consume(*quiet);
            Assert::AreEqual(text.detected,quietText.detected);
            Assert::AreEqual(text.cue,quietText.cue);

            if(glyphs==ReplacementGlyphs::Current) {
                Assert::IsTrue(std::strcmp(pair.reason,"all-lines-match")==0);
                Assert::AreEqual(2,pair.matched);Assert::AreEqual(2u,preview->matchingFrames);
                Assert::IsTrue(preview->currentLinesConfirmed && text.detected && !text.held);
                Assert::IsTrue(text.cue!=previous.cue && SameLine(text.bounds,current.text.bounds,0));
                continue;
            }
            Assert::IsTrue(std::strcmp(pair.reason,"line-signature")==0);
            Assert::AreEqual(1u,preview->matchingFrames);
            Assert::IsTrue(pair.signatureTotal>0 &&
                pair.signatureDelta*100>pair.signatureTotal*MaxLineSignatureDifferencePercent);
            Assert::IsTrue(SameLine(pair.baseRect,pair.candidateRect,pair.tolerance));
            const bool fringe=glyphs==ReplacementGlyphs::BarFringe;
            const int anchor=BarAnchorLine(current);
            const int expectRow=fringe?anchor:1-anchor;
            Assert::AreEqual(expectRow,pair.row);Assert::AreEqual(expectRow,pair.other);
            Assert::IsTrue(SameLine(pair.baseRect,current.text.lineBounds[expectRow],0));
            Assert::IsTrue(SameLine(pair.candidateRect,next.text.lineBounds[expectRow],0));
            Assert::AreEqual(fringe,SameLinePixels(current,expectRow,next,expectRow));
            Assert::AreEqual(fringe,SameInkAtReference(current,next));
            Assert::AreEqual(fringe,SameInkAtReference(next,current));
            Assert::IsFalse(text.detected);
            Assert::IsTrue(std::strcmp(tracker->DecisionReason(),"current-cue-await-lookahead-confirmation")==0);
        }
    }

    TEST_METHOD(RecordedTwoLineReplacementExcludesUnreadyAndResetFutureMeasurements)
    {
        using namespace SubtitleBoxLookahead;
        const auto old=MeasureRecordedReplacement(1901,ReplacementGlyphs::Previous);
        const auto lock=MeasureRecordedReplacement(1902,ReplacementGlyphs::Previous);
        const auto current=MeasureRecordedReplacement(1903,ReplacementGlyphs::Current);
        const auto measuredNext=MeasureRecordedReplacement(1904,ReplacementGlyphs::Current);
        auto established=std::make_unique<SubtitleBoxPresentation>();
        const auto warm=RecordedReplacementWindow(old,lock);
        const auto previous=established->Consume(*warm);
        const auto lockPreview=RecordedReplacementWindow(lock,current);
        const auto locked=established->Consume(*lockPreview);
        Assert::IsTrue(previous.detected && locked.detected && previous.cue==locked.cue);

        for(const std::string stop:{"not-analyzed","work-limit","source-context","not-owned-or-wrong-epoch"}) {
            auto next=measuredNext;
            if(stop=="not-analyzed")next.analyzed=false;
            if(stop=="work-limit")next.text.workLimit=true;
            if(stop=="source-context")++next.identity.viewportGeneration;
            if(stop=="not-owned-or-wrong-epoch")++next.policyGeneration;
            const auto preview=RecordedReplacementWindow(current,next);
            const auto& trace=preview->confirmationTrace;
            Assert::IsTrue(preview->available && !preview->futureAvailable);
            Assert::AreEqual(1u,preview->matchingFrames);Assert::AreEqual(0u,preview->followingCount);
            Assert::IsTrue(stop==trace.stopReason);Assert::AreEqual(uint64_t(1904),trace.stopSource);
            Assert::IsTrue(std::strcmp(trace.pair.reason,"not-compared")==0);
            Assert::AreEqual(uint64_t(1903),preview->current.identity.acceptedSequence);
            Assert::IsTrue(preview->current.ink==current.ink);
            auto tracker=std::make_unique<SubtitleBoxPresentation>(*established);
            const auto text=tracker->Consume(*preview);
            Assert::IsTrue(text.detected && !text.held && text.cue!=previous.cue);
            Assert::IsTrue(SameLine(text.bounds,current.text.bounds,0));
        }
    }
    TEST_METHOD(EstablishedTwoLineGlyphTemplateSurvivesScenePixelsAndOneLineRegrouping) {
        auto first=Cue(1,true),lock=Cue(2,true);
        SubtitleBoxPresentation tracker;
        const auto accepted=tracker.Consume(Resolve({first,lock}));
        Assert::IsTrue(accepted.detected);Assert::AreEqual(2,accepted.lineCount);
        auto noisy=LowerOnlyCue(3);
        auto changed=std::make_shared<SubtitleInkSnapshot>(*noisy.ink);
        // Current picture texture changes inside the upper line envelope, while
        // both acquired rows remain present in the raw glyph mask.
        const auto& upper=first.text.lineBounds[0];
        for(int y=upper.top;y<upper.bottom;++y)for(int x=upper.left;x<upper.right;++x)
            if((x+y)%40==0 && !changed->Get(x,y)) {
                const size_t p=size_t(y)*changed->width+x;
                changed->rawInk[p/64]|=uint64_t{1}<<(p%64);
            }
        noisy.ink=changed;
        const auto established=tracker.Consume(Resolve({lock,noisy}));
        Assert::IsTrue(established.detected);Assert::AreEqual(2,established.lineCount);
        const auto held=tracker.Consume(Resolve({noisy}));
        Assert::IsTrue(held.detected && held.held);
        Assert::AreEqual(2,held.lineCount);
        Assert::AreEqual(established.cue,held.cue);
        Assert::IsTrue(SubtitleBoxLookahead::SameLine(established.bounds,held.bounds,0));
    }
    TEST_METHOD(AlternatingDetectorBoundsCannotFlashAnUnchangedSubtitleByFiftyPixels) {
        auto first=Cue(1,true),lock=Cue(2,true);
        SubtitleBoxPresentation tracker;SubtitleCutPastePresentation placement;
        const auto firstPreview=Resolve({first,lock});
        const auto acquired=tracker.Consume(firstPreview);
        const auto originalMove=placement.Consume(acquired,firstPreview);
        Assert::IsTrue(acquired.detected && originalMove.valid);
        const auto lockPreview=Resolve({lock});
        const auto locked=tracker.Consume(lockPreview);
        const auto lockedMove=placement.Consume(locked,lockPreview);
        Assert::AreEqual(acquired.cue,locked.cue);
        Assert::IsTrue(lockedMove.valid);

        // The OCR-free grouping estimate alternates by 10px between frames,
        // which prevents its short lookahead from confirming any position.
        // The complete current source-pixel glyph mask remains unchanged.
        const int offsets[]={-50,-40,-30,-40};
        for(int i=0;i<3;++i) {
            auto current=Cue(uint64_t(3+i),true);
            auto following=Cue(uint64_t(4+i),true);
            auto shiftGrouping=[](SubtitleBoxObservation& observation,int offset) {
                observation.text.bounds.top+=offset;
                observation.text.bounds.bottom+=offset;
                for(int line=0;line<observation.text.lineCount;++line) {
                    observation.text.lineBounds[line].top+=offset;
                    observation.text.lineBounds[line].bottom+=offset;
                }
            };
            shiftGrouping(current,offsets[i]);
            shiftGrouping(following,offsets[i+1]);
            Assert::IsTrue(SubtitleBoxLookahead::SameInkAtReference(first,current),
                L"fixed-coordinate glyphs in the current frame prove the same subtitle");
            Assert::IsFalse(SubtitleBoxLookahead::SameCue(first,current),
                L"the detector's shifting group estimate cannot confirm a stable position");
            const auto preview=Resolve({current,following});
            Assert::AreEqual(1u,preview.matchingFrames);
            const auto result=tracker.Consume(preview);
            const auto moved=placement.Consume(result,preview);
            Assert::IsTrue(result.detected && result.held && moved.valid);
            Assert::AreEqual(acquired.cue,result.cue);
            Assert::IsTrue(SubtitleBoxLookahead::SameLine(acquired.bounds,result.bounds,0));
            Assert::IsTrue(SubtitleBoxLookahead::SameLine(originalMove.destination,moved.destination,0),
                L"the moved subtitle stays at one destination through alternating 50px grouping errors");
        }
    }
    static void AddWideJoinedWord(SubtitleInkSnapshot& ink,int left,int top,
        int width,int height) {
        for(int y=top;y<top+height;++y) for(int x=left;x<left+width;++x) {
            const bool pixel=(y>=top+height*2/3 && y<top+height*2/3+2) ||
                ((x-left)%18<2 && y>=top+2 && y<top+height-1);
            if(!pixel)continue;
            const size_t p=size_t(y)*ink.width+x;
            ink.rawInk[p/64]|=uint64_t{1}<<(p%64);
        }
    }
    TEST_METHOD(SolidScenePatchCannotImpersonateAnAcquiredGlyphTemplate) {
        auto first=Cue(1,true),lock=Cue(2,true);
        SubtitleBoxPresentation tracker;
        const auto accepted=tracker.Consume(Resolve({first,lock}));
        auto scene=LowerOnlyCue(3);
        auto changed=std::make_shared<SubtitleInkSnapshot>(*scene.ink);
        const auto& upper=first.text.lineBounds[0];
        for(int y=upper.top;y<upper.bottom;++y)for(int x=upper.left;x<upper.right;++x) {
            const size_t p=size_t(y)*changed->width+x;
            changed->rawInk[p/64]|=uint64_t{1}<<(p%64);
        }
        scene.ink=changed;
        tracker.Consume(Resolve({lock,scene}));
        const auto next=tracker.Consume(Resolve({scene}));
        Assert::IsTrue(next.detected);
        Assert::IsFalse(next.held);
        Assert::IsTrue(next.cue!=accepted.cue,L"a bright block cannot keep the old cue identity");
        Assert::AreEqual(1,next.lineCount);
    }
    TEST_METHOD(ExistingAndSlightlyMovingSceneStrokeOutsideCueDoesNotInvalidateItsMask) {
        auto reference=Cue(1,true),current=Cue(2,true);
        auto oldInk=std::make_shared<SubtitleInkSnapshot>(*reference.ink);
        auto nowInk=std::make_shared<SubtitleInkSnapshot>(*current.ink);
        for(int y=318;y<332;++y) {
            const size_t oldPixel=size_t(y)*oldInk->width+190;
            oldInk->rawInk[oldPixel/64]|=uint64_t{1}<<(oldPixel%64);
            const size_t newPixel=size_t(y+1)*nowInk->width+190;
            nowInk->rawInk[newPixel/64]|=uint64_t{1}<<(newPixel%64);
        }
        reference.ink=oldInk;current.ink=nowInk;
        Assert::IsTrue(SubtitleBoxLookahead::SameInkAtReference(reference,current),
            L"a pre-existing railing stroke or one-row scene shift is not new subtitle extent");
    }
    TEST_METHOD(ConfirmedDifferentCueWinsWhenCurrentGlyphMaskChanges) {
        auto first=Cue(1,true),lock=Cue(2,true);
        SubtitleBoxPresentation tracker;
        const auto accepted=tracker.Consume(Resolve({first,lock}));
        auto changed=Cue(3,true),confirmed=Cue(4,true);
        for(auto* cue:{&changed,&confirmed}) {
            cue->text.lineSignatures[0].fill(0xaa);
            cue->text.lineSignatures[1].fill(0x77);
            auto ink=std::make_shared<SubtitleInkSnapshot>(*cue->ink);
            for(int line=0;line<cue->text.lineCount;++line) {
                const auto& bounds=cue->text.lineBounds[line];
                for(int y=bounds.top;y<bounds.bottom;++y)
                    for(int x=bounds.left;x<bounds.right;++x) {
                        const size_t pixel=size_t(y)*ink->width+x;
                        ink->rawInk[pixel/64]&=~(uint64_t{1}<<(pixel%64));
                    }
                for(int glyph=0;glyph<(bounds.right-bounds.left)/13;++glyph)
                    AddNewGlyph(*ink,bounds.left+glyph*13,bounds.top,true);
            }
            cue->ink=ink;
        }
        Assert::IsFalse(SubtitleBoxLookahead::SameInkAtReference(first,changed));
        tracker.Consume(Resolve({lock,changed}));
        const auto next=tracker.Consume(Resolve({changed,confirmed}));
        Assert::IsTrue(next.detected);
        Assert::IsFalse(next.held);
        Assert::IsTrue(next.cue!=accepted.cue,L"confirmed text change takes precedence over the old template");
    }
    TEST_METHOD(ChangedMissingUpperLineCannotHoldTheOldTwoLineCue) {
        auto first=Cue(1,true),lock=Cue(2,true);
        SubtitleBoxPresentation tracker;
        const auto acquired=tracker.Consume(Resolve({first,lock}));
        Assert::IsTrue(acquired.detected && acquired.lineCount==2);
        const auto locked=tracker.Consume(Resolve({lock}));
        Assert::AreEqual(acquired.cue,locked.cue);
        for(uint64_t sequence=3;sequence<=5;++sequence) {
            auto partial=LowerOnlyCue(sequence);
            auto ink=std::make_shared<SubtitleInkSnapshot>(*partial.ink);
            const auto& upper=first.text.lineBounds[0];
            for(int y=upper.top;y<upper.bottom;++y)for(int x=upper.left;x<upper.right;++x) {
                const int glyphX=(x-upper.left)%9,glyphY=y-upper.top;
                const bool hShape=glyphX<2 || glyphX>=7 || (glyphY>=6 && glyphY<=7);
                const size_t p=size_t(y)*ink->width+x;
                const uint64_t bit=uint64_t{1}<<(p%64);
                if(hShape)ink->rawInk[p/64]|=bit;else ink->rawInk[p/64]&=~bit;
            }
            partial.ink=ink;
            const auto current=tracker.Consume(Resolve({partial}));
            Assert::IsTrue(current.detected);
            Assert::IsFalse(current.held,L"changed upper strokes cannot be carried by the unchanged lower line");
            Assert::AreEqual(1,current.lineCount);
            Assert::IsTrue(current.cue!=acquired.cue);
        }
    }
    TEST_METHOD(NewGlyphsJustOutsideMissingLineExpandInsteadOfKeepingTheOldNarrowBox) {
        auto first=Cue(1,true),lock=Cue(2,true);
        SubtitleBoxPresentation tracker;
        const auto acquired=tracker.Consume(Resolve({first,lock}));
        const auto locked=tracker.Consume(Resolve({lock}));
        Assert::AreEqual(acquired.cue,locked.cue);
        auto partial=LowerOnlyCue(3);
        auto ink=std::make_shared<SubtitleInkSnapshot>(*partial.ink);
        for(int glyph=0;glyph<3;++glyph) {
            AddNewGlyph(*ink,130+glyph*13,318);
            AddNewGlyph(*ink,470+glyph*13,318);
        }
        partial.ink=ink;
        SubtitleBoxRect extension;
        Assert::IsTrue(SubtitleBoxLookahead::FindNewInkExtension(
            *first.ink,*ink,first.text.lineBounds[0],first.width,first.height,extension));
        Assert::IsTrue(extension.Valid());
        auto following=partial;
        following.identity=Identity(4);
        auto followingInk=std::make_shared<SubtitleInkSnapshot>(*ink);
        following.ink=followingInk;
        const auto current=tracker.Consume(Resolve({partial,following}));
        Assert::IsTrue(current.detected);
        Assert::AreEqual(acquired.cue,current.cue,L"confirmed new glyphs extend the established cue instead of reacquiring it");
        Assert::AreEqual(2,current.lineCount);
        Assert::IsTrue(current.bounds.left<acquired.bounds.left,
            L"the established box expands to include the persistent glyphs outside its prior bounds");
        Assert::IsTrue(current.bounds.right>acquired.bounds.right,
            L"pixels between both existing line extents do not suppress a right-side extension");
        const auto geometry=SubtitleCutPastePresentation{}.Consume(current,Resolve({partial,following}));
        Assert::IsTrue(geometry.valid);
        Assert::IsTrue(geometry.glyphLines[0].left<=130 && geometry.glyphLines[0].right>=504,
            L"confirmed side glyphs must extend their own row's extraction mask");
        Assert::IsTrue(geometry.glyphLines[1].left>geometry.glyphLines[0].left,
            L"the shorter second row must not gain the first row's picture corridor");
    }
    TEST_METHOD(SingleNarrowSubtitleGlyphCanExtendAfterContiguousConfirmation) {
        auto first=Cue(1,true),lock=Cue(2,true);
        SubtitleBoxPresentation tracker;
        const auto acquired=tracker.Consume(Resolve({first,lock}));
        tracker.Consume(Resolve({lock}));
        auto partial=LowerOnlyCue(3);
        auto ink=std::make_shared<SubtitleInkSnapshot>(*partial.ink);
        for(int y=318;y<332;++y) {
            const size_t p=size_t(y)*ink->width+448;
            ink->rawInk[p/64]|=uint64_t{1}<<(p%64);
        }
        partial.ink=ink;
        auto following=partial;following.identity=Identity(4);
        const auto current=tracker.Consume(Resolve({partial,following}));
        Assert::AreEqual(acquired.cue,current.cue);
        Assert::IsTrue(current.bounds.right>acquired.bounds.right,
            L"a persistent one-pixel-wide glyph is retained in the cue bounds");
    }
    TEST_METHOD(WideJoinedArabicWordCanExtendBeyondTheAcquiredLine) {
        auto reference=LowerOnlyCue(1);
        auto current=LowerOnlyCue(2);
        auto ink=std::make_shared<SubtitleInkSnapshot>(*current.ink);
        AddWideJoinedWord(*ink,420,338,60,10);
        current.ink=ink;
        SubtitleBoxRect extension;
        Assert::IsTrue(SubtitleBoxLookahead::FindNewInkExtension(
            *reference.ink,*current.ink,reference.text.lineBounds[0],640,360,extension));
        Assert::IsTrue(extension.left<=420 && extension.right>=480,
            L"a joined word wider than twice the line height remains eligible on the established baseline");
    }
TEST_METHOD(ConfirmedExtensionOutsideCurrentCaptureIsNotPublishedAsNarrowCue) {
    const auto withCurrentSupport=[](SubtitleBoxObservation o) {
        o.sharedNativeGeometry=true;
        o.sharedPicture.required=true;
        o.sharedPicture.identity=o.identity;
        o.sharedPicture.bounds={0,45,640,315,640,360,640.0/270,
            ActivePictureBounds::BarAxes::TOP_BOTTOM};
        o.glyphLocalBottom=true;
        o.glyphLocalVerifiedBounds={140,300,500,360};
        o.glyphSupportIdentity=o.identity;
        o.glyphSupportPolicy=o.policyGeneration;
        o.glyphSupportContinuity=o.continuityGeneration;
        o.glyphSupportTop=o.pictureTop;
        o.glyphSupportBottom=o.pictureBottom;
        auto ink=std::make_shared<SubtitleInkSnapshot>(*o.ink);
        ink->rawEvidenceComplete=true;
        ink->paletteValid=true;
        o.ink=std::move(ink);
        return o;
    };
    const auto addRetainedExtension=[](SubtitleBoxObservation o) {
        auto ink=std::make_shared<SubtitleInkSnapshot>(*o.ink);
        AddNewGlyph(*ink,160,318);
        o.ink=std::move(ink);
        return o;
    };

    auto first=withCurrentSupport(Cue(1,true));
    auto lock=withCurrentSupport(Cue(2,true));
    SubtitleBoxPresentation tracker;
    const auto acquired=tracker.Consume(Resolve({first,lock}));
    Assert::IsTrue(acquired.detected);
    tracker.Consume(Resolve({lock}));

    auto partial=addRetainedExtension(withCurrentSupport(Cue(3,true)));
    partial.text.lineBounds[0].left=158;partial.text.bounds.left=154;
    auto following=partial;
    following.identity=Identity(4);
    following.sharedPicture.identity=following.identity;
    following.glyphSupportIdentity=following.identity;
    const auto expanded=tracker.Consume(Resolve({partial,following}));
    Assert::IsTrue(expanded.detected);
    Assert::AreEqual(acquired.cue,expanded.cue);
    Assert::IsTrue(expanded.bounds.left<acquired.bounds.left,
        L"the two-source addition must first become an accepted extension");
    const auto held=tracker.Consume(Resolve({following}));
    Assert::IsTrue(!held.detected || held.cue==acquired.cue);

    // Preserve every source ink sample, including the accepted extension, but
    // present a fresh detector extraction that reports only the original rows.
    // Extra two-pixel margins keep the original acquired component footprint
    // fully inside current line captures, isolating the learned extension gate.
    auto contracted=withCurrentSupport(Cue(5,true));
    contracted.text.lineBounds[0]={198,316,442,334};
    contracted.text.lineBounds[1]={238,336,402,350};
    contracted.text.bounds={194,312,446,354};
    contracted=addRetainedExtension(std::move(contracted));
    Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(contracted));
    Assert::IsTrue(SubtitleBoxLookahead::ConfidentSameInk(first,contracted),
        L"the original acquired glyphs remain strictly present in this current source");

    const auto result=tracker.Consume(Resolve({contracted}));
    Assert::IsFalse(tracker.CurrentExtractionRefreshed(),
        L"the contracted per-line extraction cannot pass the accepted-extension footprint check");
    const auto currentLines=SubtitleGlyphCaptureLines(result,contracted.width,contracted.height);
    const bool containsLearnedGlyph=std::any_of(currentLines.begin(),currentLines.end(),[](const auto& r) {
        return r.Valid() && r.left<=158 && r.top<=316 && r.right>=170 && r.bottom>=334;
    });
    Assert::IsTrue(!result.detected || containsLearnedGlyph,
        L"when current extraction omits a still-visible accepted glyph, reject this composition; never publish a narrower detected capture");
    const auto repeated=tracker.Consume(Resolve({contracted}));
    Assert::IsFalse(repeated.detected,
        L"repeating the rejected source cannot resurrect a cached prior extraction");
    auto combined=contracted;combined.identity=Identity(6);
    combined.sharedPicture.identity=combined.identity;combined.glyphSupportIdentity=combined.identity;
    auto combinedInk=std::make_shared<SubtitleInkSnapshot>(*combined.ink);
    AddNewGlyph(*combinedInk,480,318);combined.ink=std::move(combinedInk);
    Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(combined));
    Assert::IsTrue(SubtitleBoxLookahead::ConfidentSameInk(first,combined));
    Assert::IsFalse(tracker.Consume(Resolve({combined})).detected,
        L"unrelated new ink cannot bypass a missing previously accepted glyph footprint");
    Assert::IsFalse(tracker.Consume(Resolve({combined})).detected);

}

    TEST_METHOD(ExpandedBoxRequiresTheSameAddedGlyphsToRemainVisible) {
        auto first=Cue(1,true),lock=Cue(2,true);
        SubtitleBoxPresentation tracker;
        const auto acquired=tracker.Consume(Resolve({first,lock}));
        tracker.Consume(Resolve({lock}));
        auto partial=LowerOnlyCue(3);
        auto ink=std::make_shared<SubtitleInkSnapshot>(*partial.ink);
        AddNewGlyph(*ink,160,318);
        partial.ink=ink;
        auto following=partial;following.identity=Identity(4);
        const auto expanded=tracker.Consume(Resolve({partial,following}));
        Assert::AreEqual(acquired.cue,expanded.cue);
        Assert::IsTrue(expanded.bounds.left<acquired.bounds.left);
        tracker.Consume(Resolve({following}));
        auto vanished=LowerOnlyCue(5),stillGone=LowerOnlyCue(6);
        const auto reacquired=tracker.Consume(Resolve({vanished,stillGone}));
        Assert::IsTrue(reacquired.detected);
        Assert::IsTrue(reacquired.cue!=acquired.cue,
            L"removing the newly acquired glyphs cannot preserve a stale expanded cue box");
        Assert::AreEqual(1,reacquired.lineCount);
    }
    TEST_METHOD(ExpandedCueSurvivesDetectorMissWithEmptyOwnedInk) {
        auto first=Cue(1,true),lock=Cue(2,true);
        SubtitleBoxPresentation tracker;
        const auto acquired=tracker.Consume(Resolve({first,lock}));
        tracker.Consume(Resolve({lock}));
        auto partial=LowerOnlyCue(3);
        auto ink=std::make_shared<SubtitleInkSnapshot>(*partial.ink);
        AddNewGlyph(*ink,160,318);
        partial.ink=ink;
        auto following=partial;following.identity=Identity(4);
        const auto expanded=tracker.Consume(Resolve({partial,following}));
        Assert::AreEqual(acquired.cue,expanded.cue);
        Assert::IsTrue(expanded.bounds.left<acquired.bounds.left);
        tracker.Consume(Resolve({following}));

        auto miss=partial;miss.identity=Identity(5);miss.text={};
        auto missedInk=std::make_shared<SubtitleInkSnapshot>(*partial.ink);
        missedInk->ownedInk.clear();
        miss.ink=missedInk;
        auto recovered=partial;recovered.identity=Identity(6);
        const auto result=tracker.Consume(Resolve({miss,recovered}));
        Assert::IsTrue(result.detected && result.held,
            L"a raw-ink grouping miss must not crash or lose a proven cue");
        Assert::AreEqual(acquired.cue,result.cue);
        Assert::IsTrue(SubtitleBoxLookahead::SameLine(expanded.bounds,result.bounds,0));
    }
    TEST_METHOD(DifferentExtensionGlyphStrokesCannotConfirmTheSameBounds) {
        auto first=Cue(1,true),lock=Cue(2,true);
        SubtitleBoxPresentation tracker;
        const auto acquired=tracker.Consume(Resolve({first,lock}));
        tracker.Consume(Resolve({lock}));
        auto outlined=LowerOnlyCue(3),confirmed=LowerOnlyCue(4);
        auto o=std::make_shared<SubtitleInkSnapshot>(*outlined.ink);
        AddNewGlyph(*o,160,318,false);
        outlined.ink=o;confirmed.ink=std::make_shared<SubtitleInkSnapshot>(*o);
        const auto expanded=tracker.Consume(Resolve({outlined,confirmed}));
        Assert::AreEqual(acquired.cue,expanded.cue);
        Assert::IsTrue(expanded.bounds.left<acquired.bounds.left);
        tracker.Consume(Resolve({confirmed}));
        auto changed=LowerOnlyCue(5),returning=LowerOnlyCue(6);
        auto h=std::make_shared<SubtitleInkSnapshot>(*changed.ink);
        AddNewGlyph(*h,160,318,true);
        changed.ink=h;
        returning.ink=std::make_shared<SubtitleInkSnapshot>(*o);
        const auto result=tracker.Consume(Resolve({changed,returning}));
        Assert::IsTrue(result.detected);
        Assert::IsTrue(result.cue!=acquired.cue,
            L"a changed glyph takes precedence over the old box even if old-shaped pixels return next");
        Assert::AreEqual(1,result.lineCount);
    }
    TEST_METHOD(LaterExpansionInkIsTrackedAndCannotDisappearBehindTheFirstGlyph) {
        struct Workspace {
            SubtitleBoxObservation first,lock,initial,initialFollowing,later,laterFollowing,oneFrameDropout,returned,lostSecond,stillLost;
            SubtitleBoxPresentation tracker;
        };
        auto workspace=std::make_unique<Workspace>();
        auto& first=workspace->first;
        auto& lock=workspace->lock;
        auto& initial=workspace->initial;
        auto& initialFollowing=workspace->initialFollowing;
        auto& later=workspace->later;
        auto& laterFollowing=workspace->laterFollowing;
        auto& oneFrameDropout=workspace->oneFrameDropout;
        auto& returned=workspace->returned;
        auto& lostSecond=workspace->lostSecond;
        auto& stillLost=workspace->stillLost;
        auto& tracker=workspace->tracker;
        first=Cue(1,true);lock=Cue(2,true);
        const auto acquired=ConsumeOnHeap(tracker,{&first,&lock});
        ConsumeOnHeap(tracker,{&lock});

        initial=LowerOnlyCue(3);
        auto initialInk=std::make_shared<SubtitleInkSnapshot>(*initial.ink);
        AddNewGlyph(*initialInk,448,318);
        initial.ink=initialInk;
        initialFollowing=initial;initialFollowing.identity=Identity(4);
        const auto firstExpansion=ConsumeOnHeap(tracker,{&initial,&initialFollowing});
        Assert::AreEqual(acquired.cue,firstExpansion.cue);
        Assert::IsTrue(firstExpansion.bounds.right>acquired.bounds.right);
        ConsumeOnHeap(tracker,{&initialFollowing});

        later=LowerOnlyCue(5);
        auto laterInk=std::make_shared<SubtitleInkSnapshot>(*later.ink);
        AddNewGlyph(*laterInk,448,318);
        AddNewGlyph(*laterInk,470,318);
        later.ink=laterInk;
        laterFollowing=later;laterFollowing.identity=Identity(6);
        const auto secondExpansion=ConsumeOnHeap(tracker,{&later,&laterFollowing});
        Assert::AreEqual(acquired.cue,secondExpansion.cue);
        Assert::IsTrue(secondExpansion.bounds.right>firstExpansion.bounds.right,
            L"a second confirmed glyph expands the existing cue box");
        ConsumeOnHeap(tracker,{&laterFollowing});

        oneFrameDropout=LowerOnlyCue(7);
        auto oneFrameInk=std::make_shared<SubtitleInkSnapshot>(*oneFrameDropout.ink);
        AddNewGlyph(*oneFrameInk,448,318);
        oneFrameDropout.ink=oneFrameInk;
        returned=LowerOnlyCue(8);
        auto returnedInk=std::make_shared<SubtitleInkSnapshot>(*returned.ink);
        AddNewGlyph(*returnedInk,448,318);
        AddNewGlyph(*returnedInk,470,318);
        returned.ink=returnedInk;
        const auto bridged=ConsumeOnHeap(tracker,{&oneFrameDropout,&returned});
        Assert::IsTrue(bridged.detected && bridged.held,
            L"a single missing extension glyph bridges only when the exact learned mask returns next");
        Assert::AreEqual(acquired.cue,bridged.cue);
        Assert::IsTrue(SubtitleBoxLookahead::SameLine(bridged.bounds,secondExpansion.bounds,0));
        ConsumeOnHeap(tracker,{&returned});

        lostSecond=LowerOnlyCue(9);
        auto lostSecondInk=std::make_shared<SubtitleInkSnapshot>(*lostSecond.ink);
        AddNewGlyph(*lostSecondInk,448,318);
        lostSecond.ink=lostSecondInk;
        stillLost=lostSecond;stillLost.identity=Identity(10);
        const auto reacquired=ConsumeOnHeap(tracker,{&lostSecond,&stillLost});
        Assert::IsTrue(reacquired.detected);
        Assert::AreEqual(1,reacquired.lineCount);
        Assert::IsTrue(reacquired.cue!=acquired.cue,
            L"losing a later extension cannot preserve the stale expanded cue");
        Assert::IsTrue(reacquired.bounds.right<secondExpansion.bounds.right);
    }
    TEST_METHOD(ChangingPictureTextureInsideTheLineDoesNotBecomeExpansionEvidence) {
        auto first=Cue(1,true),lock=Cue(2,true);
        first.pictureBottom=lock.pictureBottom=320;
        SubtitleBoxPresentation tracker;
        const auto acquired=tracker.Consume(Resolve({first,lock}));
        tracker.Consume(Resolve({lock}));

        auto partial=LowerOnlyCue(3);
        partial.pictureBottom=320;
        auto noisy=std::make_shared<SubtitleInkSnapshot>(*partial.ink);
        AddNewGlyph(*noisy,448,318);
        // Two new picture-side specks in each original inter-glyph gap. They
        // are tolerated by the acquired-line mask and lie inside its envelope.
        for(int gap=0;gap<26;++gap)for(int y=320;y<322;++y) {
            const int x=205+gap*9;
            const size_t p=size_t(y)*noisy->width+x;
            noisy->rawInk[p/64]|=uint64_t{1}<<(p%64);
        }
        partial.ink=noisy;
        auto following=partial;following.identity=Identity(4);
        Assert::IsTrue(SubtitleBoxLookahead::SameInkAtReference(first,partial));
        const auto expanded=tracker.Consume(Resolve({partial,following}));
        Assert::AreEqual(acquired.cue,expanded.cue);
        Assert::AreEqual(2,expanded.lineCount);
        tracker.Consume(Resolve({following}));

        auto clean=LowerOnlyCue(5);
        clean.pictureBottom=320;
        auto cleanInk=std::make_shared<SubtitleInkSnapshot>(*clean.ink);
        AddNewGlyph(*cleanInk,448,318);
        clean.ink=cleanInk;
        auto cleanFollowing=clean;cleanFollowing.identity=Identity(6);
        const auto stillSame=tracker.Consume(Resolve({clean,cleanFollowing}));
        Assert::IsTrue(stillSame.detected);
        Assert::AreEqual(acquired.cue,stillSame.cue,
            L"tolerated picture texture vanishing cannot discard the subtitle extension");
        Assert::AreEqual(2,stillSame.lineCount);
    }
    TEST_METHOD(PermanentlyMissingExtensionGlyphCannotHideInsideGlobalCoverage) {
        auto first=Cue(1,true),lock=Cue(2,true);
        SubtitleBoxPresentation tracker;
        const auto acquired=tracker.Consume(Resolve({first,lock}));
        tracker.Consume(Resolve({lock}));

        auto expanded=LowerOnlyCue(3);
        auto allGlyphs=std::make_shared<SubtitleInkSnapshot>(*expanded.ink);
        for(int glyph=0;glyph<8;++glyph)AddNewGlyph(*allGlyphs,448+glyph*10,318);
        expanded.ink=allGlyphs;
        auto confirmed=expanded;confirmed.identity=Identity(4);
        const auto wider=tracker.Consume(Resolve({expanded,confirmed}));
        Assert::AreEqual(acquired.cue,wider.cue);
        Assert::IsTrue(wider.bounds.right>acquired.bounds.right);
        tracker.Consume(Resolve({confirmed}));

        auto missing=LowerOnlyCue(5);
        auto sevenGlyphs=std::make_shared<SubtitleInkSnapshot>(*missing.ink);
        for(int glyph=0;glyph<7;++glyph)AddNewGlyph(*sevenGlyphs,448+glyph*10,318);
        missing.ink=sevenGlyphs;
        auto stillMissing=missing;stillMissing.identity=Identity(6);
        const auto reacquired=tracker.Consume(Resolve({missing,stillMissing}));
        Assert::IsTrue(reacquired.detected);
        Assert::AreEqual(1,reacquired.lineCount);
        Assert::IsTrue(reacquired.cue!=acquired.cue,
            L"global coverage by the other seven extensions cannot keep a missing glyph");
        Assert::IsTrue(reacquired.bounds.right<wider.bounds.right);
    }
    TEST_METHOD(VerticalSceneExtensionNeedsFullFixedPixelHorizon) {
        auto acquire=Cue(1,true),lock=Cue(2,true);
        SubtitleBoxPresentation transient;
        const auto original=transient.Consume(Resolve({acquire,lock}));
        transient.Consume(Resolve({lock}));
        auto rail=Cue(3,true);
        auto railInk=std::make_shared<SubtitleInkSnapshot>(*rail.ink);
        AddNewGlyph(*railInk,310,292);
        rail.ink=railInk;
        auto near1=rail;near1.identity=Identity(4);
        auto near2=rail;near2.identity=Identity(5);
        auto drift=Cue(6,true);
        const auto rejected=transient.Consume(Resolve({rail,near1,near2,drift}));
        Assert::AreEqual(original.bounds.top,rejected.bounds.top,
            L"a transient vertical scene row cannot enlarge the measured subtitle");

        SubtitleBoxPresentation shortHorizon;
        const auto shortOriginal=shortHorizon.Consume(Resolve({acquire,lock}));
        shortHorizon.Consume(Resolve({lock}));
        const auto held=shortHorizon.Consume(Resolve({rail,near1}));
        Assert::AreEqual(shortOriginal.bounds.top,held.bounds.top,
            L"a short queue retains the proven subtitle instead of accepting a vertical candidate");
    }
    TEST_METHOD(ShiftedGlyphWhollyInsidePictureCannotCountAsCurrentBarText) {
        auto reference=Cue(1,false),current=Cue(2,false);
        reference.pictureBottom=current.pictureBottom=331;
        auto shifted=std::make_shared<SubtitleInkSnapshot>(*current.ink);
        std::fill(shifted->rawInk.begin(),shifted->rawInk.end(),0);
        const auto& line=current.text.lineBounds[0];
        for(int y=line.top;y<line.bottom;++y)for(int x=line.left;x<line.right;++x)
            if(current.ink->Get(x,y)) {
                const int movedY=y-1;
                const size_t p=size_t(movedY)*shifted->width+x;
                shifted->rawInk[p/64]|=uint64_t{1}<<(p%64);
            }
        current.ink=shifted;
        Assert::IsFalse(SubtitleBoxLookahead::SameInkAtReference(reference,current),
            L"the actual matched current rows are all above the black-bar boundary");
    }
    TEST_METHOD(SameCueRemainsAnchoredByOneExactCurrentBlackBarRow) {
        auto reference=Cue(1,false),current=Cue(2,false);
        reference.pictureBottom=current.pictureBottom=331;
        Assert::IsTrue(SubtitleBoxLookahead::SameInkAtReference(reference,current),
            L"the last exact glyph row at y=331 is still current bar evidence");
    }
    TEST_METHOD(LocalChangedGlyphCannotHideInsideAnOtherwiseUnchangedLongCue) {
        auto original=Pixels();Text(original,175,307,22);Text(original,240,336,12);
        auto changed=original;Text(changed,175+13*10,307,1,true);
        const auto a=Measure(original,1),b=Measure(original,2),later=Measure(original,3);
        auto miss=Measure(changed,2);miss.text={};
        Assert::IsFalse(SubtitleBoxLookahead::SameInkAtReference(a,miss));
        SubtitleBoxPresentation tracker;Assert::IsTrue(tracker.Consume(Resolve({a,b})).detected);
        Assert::IsFalse(tracker.Consume(Resolve({miss,later})).detected);
    }
    TEST_METHOD(RemovedUpperLineCannotBorrowFutureInkOrPreserveTheOldFullBox) {
        auto both=Pixels();Text(both,175,307,22);Text(both,240,336,12);
        auto lower=Pixels();Text(lower,240,336,12);
        const auto a=Measure(both,1),b=Measure(both,2),c=Measure(both,3),d=Measure(both,4);
        const auto current=Measure(lower,2);
        const auto preview=Resolve({current,c,d});
        Assert::AreEqual(1,preview.text.lineCount,L"future pixels cannot supply the removed line");
        SubtitleBoxPresentation tracker;const auto old=tracker.Consume(Resolve({a,b}));
        auto miss=current;miss.text={};
        Assert::IsFalse(tracker.Consume(Resolve({miss,c,d})).detected);
        Assert::IsTrue(old.detected);
    }
    TEST_METHOD(CurrentGlyphReuseCannotCrossUnknownBarsOrCurrentSequenceGap) {
        auto pixels=Pixels();Text(pixels,175,307,22);Text(pixels,240,336,12);
        const auto a=Measure(pixels,1),b=Measure(pixels,2),c=Measure(pixels,3),d=Measure(pixels,4);
        for(int kind=0;kind<7;++kind) {
            SubtitleBoxPresentation tracker;Assert::IsTrue(tracker.Consume(Resolve({a,b})).detected);
            auto miss=b,future=c;miss.text={};
            if(kind==0)miss.barAuthority=false;
            if(kind==1)miss.pictureBottom-=2;
            if(kind==2)miss.discontinuity=true;
            if(kind==3)miss.text.workLimit=true;
            if(kind==4)miss.identity.acceptedSequence++;
            if(kind==5){future.text={};future.ink.reset();}
            if(kind==6)future.identity.acceptedSequence++;
            const auto result=tracker.Consume(Resolve({miss,future,d}));
            if(kind==3) {
                Assert::IsTrue(miss.ink && miss.ink->rawEvidenceComplete,
                    L"the real detector completed independent current pixel evidence before grouping failed");
                Assert::IsTrue(result.detected && result.held,
                    L"component budget exhaustion alone must use the configured current-pixel grace");
                Assert::AreEqual(std::string("grace-resource-limit-current-ink"),std::string(tracker.DecisionReason()));
                auto incomplete=miss;
                auto partial=std::make_shared<SubtitleInkSnapshot>(*miss.ink);
                partial->rawEvidenceComplete=false;incomplete.ink=partial;
                SubtitleBoxPresentation partialTracker;
                Assert::IsTrue(partialTracker.Consume(Resolve({a,b})).detected);
                Assert::IsFalse(partialTracker.Consume(Resolve({incomplete,future,d})).detected,
                    L"identical pixels in an incomplete snapshot cannot rescue a failed grouping");
            } else if(kind<5)Assert::IsFalse(result.detected);
            else Assert::IsTrue(result.detected && result.held,
                L"future gaps or missing future analysis cannot revoke valid current glyphs");
        }
    }
    TEST_METHOD(CurrentGlyphValidationDoesNotRequireFutureGroupingRecovery) {
        auto pixels=Pixels();Text(pixels,175,307,22);Text(pixels,240,336,12);
        const auto a=Measure(pixels,1),b=Measure(pixels,2),c=Measure(pixels,3),d=Measure(pixels,4),e=Measure(pixels,5);
        for(bool noFuture:{false,true}) {
            SubtitleBoxPresentation tracker;Assert::IsTrue(tracker.Consume(Resolve({a,b})).detected);
            auto m2=b,m3=c,m4=d;m2.text={};m3.text={};m4.text={};
            const auto current=tracker.Consume(noFuture?Resolve({m2}):Resolve({m2,m3,m4,e}));
            Assert::IsTrue(current.detected && current.held);
        }
    }
    TEST_METHOD(MovingCurrentInkCannotDriftTheFixedAcquisitionReference) {
        auto pixels=Pixels();Text(pixels,175,307,22);Text(pixels,240,336,12);
        auto shifted=Pixels();Text(shifted,176,307,22);Text(shifted,241,336,12);
        const auto a=Measure(pixels,1),b=Measure(pixels,2),c=Measure(pixels,3);
        auto miss=Measure(shifted,2);miss.text={};
        Assert::IsFalse(SubtitleBoxLookahead::SameInkAtReference(a,miss));
        SubtitleBoxPresentation tracker;Assert::IsTrue(tracker.Consume(Resolve({a,b})).detected);
        Assert::IsFalse(tracker.Consume(Resolve({miss,c})).detected);
    }
    TEST_METHOD(SnapshotRowsAndOwnershipMustSupportEveryReferenceLine) {
        auto pixels=Pixels();Text(pixels,175,307,22);Text(pixels,240,336,12);
        const auto a=Measure(pixels,1);auto b=Measure(pixels,2);
        Assert::IsTrue(a.ink && b.ink);Assert::IsTrue(SubtitleBoxLookahead::SameInkAtReference(a,b));
        auto moved=std::make_shared<SubtitleInkSnapshot>(*b.ink);moved->sourceRows[307]++;
        b.ink=moved;Assert::IsFalse(SubtitleBoxLookahead::SameInkAtReference(a,b));
        b=a;auto noOwner=std::make_shared<SubtitleInkSnapshot>(*a.ink);noOwner->ownedInk.clear();
        b.ink=noOwner;Assert::IsFalse(SubtitleBoxLookahead::SameInkAtReference(b,a));
    }
    TEST_METHOD(MissingSnapshotFailsClosedForFutureCompanionsAndBridging) {
        auto first=Cue(1),future=Cue(2,true),later=Cue(3,true);
        first.ink.reset();Assert::AreEqual(1,Resolve({first,future,later}).text.lineCount);
        SubtitleBoxPresentation tracker;const auto initial=tracker.Consume(Resolve({Cue(1),Cue(2)}));
        auto miss=Cue(2);miss.text={};miss.ink.reset();
        Assert::IsTrue(initial.detected);Assert::IsFalse(tracker.Consume(Resolve({miss,Cue(3)})).detected);
    }
    TEST_METHOD(OnePixelMeasuredBarFringeDoesNotInterruptTheSameProvenCue) {
        auto first=Cue(1),second=Cue(2),third=Cue(3),fourth=Cue(4);
        second.pictureBottom--;fourth.pictureTop++;
        SubtitleBoxPresentation tracker;
        const auto a=tracker.Consume(Resolve({first,second,third,fourth}));
        const auto b=tracker.Consume(Resolve({second,third,fourth}));
        const auto c=tracker.Consume(Resolve({third,fourth}));
        const auto d=tracker.Consume(Resolve({fourth}));
        Assert::IsTrue(a.detected && b.detected && c.detected && d.detected);
        Assert::AreEqual(a.cue,d.cue);
        Assert::IsTrue(SubtitleBoxLookahead::SameLine(a.bounds,d.bounds,0));
    }
    TEST_METHOD(BarFringeToleranceCannotBridgeMissingBarsOrAnActualBoundaryMove) {
        auto first=Cue(1),next=Cue(2);
        next.pictureBottom-=2;
        Assert::IsFalse(SubtitleBoxLookahead::SameContext(first,next));
        first.pictureTop=1;next=first;next.pictureTop=0;
        Assert::IsFalse(SubtitleBoxLookahead::SameContext(first,next));
        next=first;next.barAuthority=false;
        Assert::IsFalse(SubtitleBoxLookahead::SameContext(first,next));
    }
    TEST_METHOD(ScaleRelativeBoundaryWobbleKeepsCueContextButAspectChangeBreaksIt) {
        auto first=Cue(1),wobble=Cue(2);
        first.width=wobble.width=2560;first.height=wobble.height=1440;
        first.pictureTop=180;first.pictureBottom=1260;
        wobble.pictureTop=187;wobble.pictureBottom=1253;
        Assert::IsTrue(SubtitleBoxLookahead::SameContext(first,wobble),
            L"a seven-pixel boundary wobble at 1440p is within the scale-relative allowance");
        wobble.pictureBottom=1252;
        Assert::IsFalse(SubtitleBoxLookahead::SameContext(first,wobble),
            L"a larger boundary shift breaks continuity and requires reacquisition");
    }
    TEST_METHOD(BlackSceneCannotHideClearlyBackedBarCaptionFromAutomaticPipeline) {
        for(bool top:{false,true}) {
            auto pixels=Pixels();
            // A dark sloping horizon hides the lower encoded bar boundary.
            for(int x=0;x<640;++x)Fill(pixels,x,245+x/20,x+1,315,64);
            Text(pixels,200,324,22);
            if(top)for(int y=0;y<180;++y)for(int x=0;x<640;++x)std::swap(pixels[y*640+x],pixels[(359-y)*640+x]);
            const auto source=Source(pixels);const auto raw=ExtractActivePictureEvidence(source);
            const auto unchanged=raw.proposedBounds;
            SubtitleBoxDetector detector;
            const auto o=SubtitleBoxLookahead::Measure(detector,source,raw,Identity(1),false);
            Assert::IsTrue(o.text.detected && (top?o.barEvidence.captionBackedTop:o.barEvidence.captionBackedBottom));
            Assert::AreEqual(unchanged.top,raw.proposedBounds.top);Assert::AreEqual(unchanged.bottom,raw.proposedBounds.bottom);
            const auto ref=SubtitleBoxLookahead::AdvanceBarTrackingReference(o);
            Assert::AreEqual(top?0:360,top?ref.pictureTop:ref.pictureBottom,L"caption strip is not a physical bar reference");
            auto next=SubtitleBoxLookahead::Measure(detector,source,raw,Identity(2),false,ref);
            Assert::IsTrue(next.text.detected);
        }
    }
    TEST_METHOD(CaptionStripProofRejectsUnownedPictureAndMissingOppositeBar) {
        auto pixels=Pixels();
        for(int x=0;x<640;++x)Fill(pixels,x,245+x/20,x+1,315,64);
        Text(pixels,200,324,22);
        SubtitleBoxDetector detector;
        auto source=Source(pixels);auto text=detector.Analyze(source,45,240,1,1);
        Assert::IsTrue(text.detected);
        int plane=0;const auto ink=detector.InkSnapshot();
        Assert::IsTrue(ProveSubtitleCaptionStrip(source,text,ink.get(),true,64,plane));
        Fill(pixels,30,337,170,348,300);
        Assert::IsFalse(ProveSubtitleCaptionStrip(Source(pixels),text,ink.get(),true,64,plane),L"picture stripe cannot be masked by a caption rectangle");
        Fill(pixels,0,0,640,360,64);
        Text(pixels,200,324,22);
        source=Source(pixels);const auto o=SubtitleBoxLookahead::Measure(detector,source,ExtractActivePictureEvidence(source),Identity(1),false);
        Assert::IsFalse(o.barEvidence.captionBackedBottom,L"no unconditional full-black-frame acquisition");
    }
    TEST_METHOD(DistributedBarsRecoverDarkFlanksWithoutMirroring) {
        for(bool darkLeft:{false,true}) {
            auto pixels=Pixels();
            const int left=darkLeft?0:440,right=darkLeft?200:640;
            Fill(pixels,left,45,right,75,70);
            Fill(pixels,left,285,right,315,70);
            const auto bars=ExtractSubtitleBarEvidence(Source(pixels));
            Assert::AreEqual(45,bars.top);Assert::AreEqual(315,bars.bottom);
            Assert::IsTrue(bars.topDistributedBoundary && bars.bottomDistributedBoundary);
            Assert::IsTrue(bars.topBoundarySupport>=16 && bars.bottomBoundarySupport>=16);
            Assert::IsTrue(bars.topBlackFraction>=0.97 && bars.bottomBlackFraction>=0.97);
            Assert::IsTrue(bars.samples<70000,L"The failed-flank fallback has a fixed sampling budget.");
        }
    }
    TEST_METHOD(DistributedBarsRequireSeparateOpposingEvidenceAndRejectIntrusion) {
        for(int mode=0;mode<4;++mode) {
            auto pixels=Pixels();
            Fill(pixels,0,45,200,75,70);
            if(mode==0)Fill(pixels,0,315,640,360,300); // no opposite bar
            if(mode==1)Fill(pixels,0,315,640,325,300); // asymmetric opposite bar
            if(mode==2)Fill(pixels,180,25,440,45,300); // connected picture
            if(mode==3) { // compact interior light, no broad edge evidence
                Fill(pixels,0,45,640,75,70);
                Fill(pixels,250,45,340,65,300);
            }
            const auto bars=ExtractSubtitleBarEvidence(Source(pixels));
            Assert::IsFalse(bars.topDistributedBoundary);
            if(mode!=3)Assert::AreEqual(0,bars.top,L"Failure must preserve the unproved top edge, not mirror the bottom.");
            else Assert::IsTrue(bars.top!=45,L"A compact interior light must not establish its own bar plane.");
        }
    }
    TEST_METHOD(DistributedBarsDoNotAlterOrdinaryWideCardGeometry) {
        auto pixels=Pixels();Fill(pixels,80,280,560,340,64);Text(pixels,255,301,10);
        const auto bars=ExtractSubtitleBarEvidence(Source(pixels));
        Assert::AreEqual(45,bars.top);Assert::AreEqual(315,bars.bottom);
        Assert::IsFalse(bars.topDistributedBoundary || bars.bottomDistributedBoundary);
    }
    TEST_METHOD(SubtitleBarsProveAsymmetricAndSingleEdgesIndependently) {
        for(int mode=0;mode<3;++mode) {
            auto pixels=Pixels();Fill(pixels,0,0,640,360,64);
            const int top=mode==1?0:35,bottom=mode==2?360:305;
            Fill(pixels,0,top,640,bottom,300);
            const auto evidence=ExtractSubtitleBarEvidence(Source(pixels));
            Assert::IsTrue(evidence.available);Assert::AreEqual(top,evidence.top);
            Assert::AreEqual(bottom,evidence.bottom);
        }
    }
    TEST_METHOD(SubtitleBarsKeepActualBoundaryUnderWideCenteredOpaquePanels) {
        for(int width:{192,352,480}) {
            auto pixels=Pixels();
            const int left=(640-width)/2;
            // The black panel crosses the picture/bar edge. At 55% and 75%
            // width its upper edge would win an all-column run median.
            Fill(pixels,left,280,left+width,340,64);
            Text(pixels,255,301,10);
            const auto evidence=ExtractSubtitleBarEvidence(Source(pixels));
            Assert::IsTrue(evidence.available);
            Assert::AreEqual(45,evidence.top);
            Assert::AreEqual(315,evidence.bottom,
                L"a centered subtitle panel must not become the bar plane");
            Assert::IsTrue(evidence.bottomBoundarySupport>=8);
        }
    }
    TEST_METHOD(SubtitleBarsDoNotInventBoundaryFromCenteredPanelWithoutSideBars) {
        for(int width:{192,352,480}) {
            auto pixels=Pixels(true);
            const int left=(640-width)/2;
            Fill(pixels,left,280,left+width,360,64);
            Assert::IsFalse(ExtractSubtitleBarEvidence(Source(pixels)).available,
                L"an interior panel edge cannot establish a full-width bar");
        }
    }
    TEST_METHOD(SubtitleBarsRejectConnectedPictureOnOnlyTheAffectedEdge) {
        for(bool top:{false,true}) {
            auto pixels=Pixels();
            Fill(pixels,190,top?35:315,450,top?45:325,300);
            const auto evidence=ExtractSubtitleBarEvidence(Source(pixels));
            Assert::IsTrue(evidence.available,L"unaffected bar remains usable");
            Assert::AreEqual(top?0:45,evidence.top);
            Assert::AreEqual(top?315:360,evidence.bottom);
        }
    }
    TEST_METHOD(SubtitleBarsRejectSmoothFullRasterDarkGradients) {
        const int w=1040,h=585;
        for(int mode=0;mode<5;++mode) {
            std::vector<uint8_t> pixels(w*h*4,255);
            for(int y=0;y<h;++y)for(int x=0;x<w;++x) {
                const int distance=(std::min)(y,h-1-y);
                const int ramp=mode==0?distance/2:mode==1?distance/10:
                    mode==2?distance*2:mode==3?distance*3:(std::max)(0,distance-30)*2;
                const auto level=uint8_t((std::min)(100,ramp));
                auto* pixel=&pixels[(y*w+x)*4];pixel[0]=pixel[1]=pixel[2]=level;
            }
            Assert::IsFalse(ExtractSubtitleBarEvidence(RgbSource(pixels,w,h)).available);
        }
    }
    TEST_METHOD(SubtitleBarsRejectUniformBlackDarkAndFullRasterPicture) {
        for(int level:{0,64,90,300}) {
            auto pixels=Pixels();Fill(pixels,0,0,640,360,level);
            Assert::IsFalse(ExtractSubtitleBarEvidence(Source(pixels)).available);
        }
    }
    TEST_METHOD(SubtitleBarsAcceptSparseCrossingGlyphsAndPreserveExactBoundary) {
        auto pixels=Pixels();Text(pixels,180,310,22);
        const auto evidence=ExtractSubtitleBarEvidence(Source(pixels));
        Assert::IsTrue(evidence.available);Assert::AreEqual(45,evidence.top);
        Assert::AreEqual(315,evidence.bottom);
        Assert::IsTrue(Measure(pixels,1).text.detected);
        auto above=Pixels();Text(above,180,299,22);
        Assert::IsFalse(Measure(above,2).text.detected,L"glyphs entirely inside picture have no bar anchor");
    }
    TEST_METHOD(SubtitleBarsUseBothSidesOfLearnedBlackFloor) {
        auto pixels=Pixels();
        // Retain the learned64 edge floor but give the alleged bars alternating
        // dark texture below it; one-sided luma<=floor+12 would accept this.
        for(int y=3;y<45;++y)for(int x=0;x<640;++x) {
            const int code=((x/8+y/3)%2)?0:64;
            pixels[y*640+x]=uint16_t(code<<6);
            pixels[(359-y)*640+x]=uint16_t(code<<6);
        }
        Assert::IsFalse(ExtractSubtitleBarEvidence(Source(pixels)).available);
    }
    TEST_METHOD(SubtitleBottomBarIgnoresOneDarkSceneRowWithoutRelaxingIntrusionGate) {
        auto pixels=Pixels();
        // One row of dark picture is accidentally included by the median run.
        // The adjacent shallower edge is independently visible in this frame.
        Fill(pixels,0,314,640,315,64);
        Fill(pixels,380,314,530,315,700);
        const auto evidence=ExtractSubtitleBarEvidence(Source(pixels));
        Assert::IsTrue(evidence.available);
        Assert::AreEqual(315,evidence.bottom);
        Assert::IsTrue(evidence.bottomRecoveredAtShallowerEdge);

        auto unsafe=Pixels();
        // A long moving-image intrusion deeper than the two-row recovery window
        // remains vetoed; a merely dark median cannot certify a bar.
        Fill(unsafe,0,310,640,315,64);
        Fill(unsafe,380,310,530,315,700);
        const auto rejected=ExtractSubtitleBarEvidence(Source(unsafe));
        Assert::AreEqual(360,rejected.bottom,
            L"persistent content must leave the bottom edge uncertified");
        Assert::IsFalse(rejected.bottomRecoveredAtShallowerEdge,
            L"shallower recovery must not leap over persistent picture content");
    }
    TEST_METHOD(SubtitleBarsRgbOddHeightAndLimitedRangeLumaHaveExactGeometry) {
        const int w=1040,h=585,top=74,bottom=511;
        std::vector<uint8_t> pixels(w*h*4,255);
        for(int y=0;y<h;++y)for(int x=0;x<w;++x) {
            const auto value=uint8_t(y>=top&&y<bottom?100:0);
            auto* pixel=&pixels[(y*w+x)*4];pixel[0]=pixel[1]=pixel[2]=value;
        }
        const auto evidence=ExtractSubtitleBarEvidence(RgbSource(pixels,w,h));
        Assert::IsTrue(evidence.available);Assert::AreEqual(top,evidence.top);
        Assert::AreEqual(bottom,evidence.bottom);
        auto limited=Pixels();Fill(limited,0,45,640,315,80);
        const auto dim=ExtractSubtitleBarEvidence(Source(limited));
        Assert::IsTrue(dim.available);Assert::AreEqual(45,dim.top);Assert::AreEqual(315,dim.bottom);
    }
    TEST_METHOD(SubtitleBarAnalysisReprovesNearbyReferencePlaneFromCurrentPixels) {
        constexpr int width=3840,height=2160;
        for(bool p210:{false,true}) for(bool top:{false,true}) {
            std::vector<uint16_t> pixels(p210?size_t(width)*height*2:size_t(width)*height*3/2,uint16_t(512<<6));
            std::fill_n(pixels.begin(),size_t(width)*height,uint16_t(64<<6));
            for(int i=4;i<128;i+=8) {
                const int x=(width*(4*128+96*(2*i+1)))/(200*128);
                const int first=top?276:1864,last=top?296:1884;
                for(int y=first;y<last;++y)pixels[size_t(y)*width+x]=uint16_t(90<<6);
            }
            AnalysisLumaSource source;source.data=reinterpret_cast<const uint8_t*>(pixels.data());
            source.dataBytes=pixels.size()*sizeof(uint16_t);source.width=width;source.height=height;
            source.rowBytes=source.chromaRowBytes=size_t(width)*2;
            source.format=p210?AnalysisLumaFormat::P210:AnalysisLumaFormat::P010;
            const auto current=ExtractSubtitleBarEvidence(source);
            Assert::IsFalse(current.available,L"weak edge fragments cannot acquire bar authority");
            const int hintTop=top?268:0,hintBottom=top?height:1892;
            const auto exact=RevalidateSubtitleBarEvidence(source,current,hintTop,hintBottom);
            Assert::IsFalse(top?exact.topRevalidatedAtReference:exact.bottomRevalidatedAtReference,
                L"the exact retained plane is eight pixels away from the native boundary");
            const auto exactOnly=ResolveCurrentSubtitleAnalysisBars(source,current,hintTop,hintBottom,nullptr,nullptr,false);
            Assert::IsFalse(exactOnly.available,L"the disabled fallback path keeps the legacy render-thread answer");
            Assert::AreEqual(0u,exactOnly.nearbyProbes,L"render-thread resolver does not sample nearby fallback planes");
            const auto resolved=ResolveCurrentSubtitleAnalysisBars(source,current,hintTop,hintBottom);
            Assert::IsTrue(top?resolved.topRevalidatedNearby:resolved.bottomRevalidatedNearby,
                L"a nearby edge within two sampling steps should be re-proved");
            Assert::IsFalse(resolved.topRevalidatedAtReference||resolved.bottomRevalidatedAtReference,
                L"a shifted proof must not claim an exact reference-plane proof");
            Assert::IsTrue(top?(resolved.top!=hintTop&&std::abs(resolved.top-276)<=8):resolved.top==0,
                L"the resolved top plane must come from current pixels near the shifted edge");
            Assert::IsTrue(top?resolved.bottom==height:(resolved.bottom!=hintBottom&&std::abs(resolved.bottom-1884)<=8),
                L"analysis must use a nearby current-pixel plane, not the retained hint");
            const auto strictlyReproved=RevalidateSubtitleBarEvidence(source,resolved,resolved.top,resolved.bottom);
            Assert::IsTrue(top?strictlyReproved.topRevalidatedAtReference:strictlyReproved.bottomRevalidatedAtReference,
                L"the returned nearby plane must itself pass the unchanged exact current-pixel proof");
            Assert::IsTrue(resolved.available);
            Assert::IsTrue(resolved.nearbyProbes>0);
            const int delta=top?resolved.topReferenceDelta:resolved.bottomReferenceDelta;
            Assert::IsTrue(delta!=0&&std::abs(delta)<=8,
                L"the reported plane offset must reflect the nearby current-pixel proof");
        }
    }
    TEST_METHOD(SubtitleBarAnalysisNearbyProofRejectsGradientIntrusionAndFreshLargerPicture) {
        auto gradient=Pixels();Fill(gradient,0,0,640,360,64);
        for(int y=0;y<360;++y)Fill(gradient,0,y,640,y+1,64+(359-y)/2);
        const auto gradientSource=Source(gradient);
        const auto gradientCurrent=ExtractSubtitleBarEvidence(gradientSource);
        const auto gradientResult=ResolveCurrentSubtitleAnalysisBars(gradientSource,gradientCurrent,0,317);
        Assert::IsFalse(gradientResult.bottomRevalidatedNearby,
            L"smooth dark gradients do not form a sharply bounded native edge");

        auto intrusion=Pixels();Fill(intrusion,0,0,640,360,64);
        for(int i=4;i<128;i+=8) {
            const int x=(640*(4*128+96*(2*i+1)))/(200*128);
            Fill(intrusion,x,300,x+1,315,90);
        }
        Fill(intrusion,320,315,520,321,700);
        const auto intrusionSource=Source(intrusion);
        const auto intrusionCurrent=ExtractSubtitleBarEvidence(intrusionSource);
        const auto intrusionResult=ResolveCurrentSubtitleAnalysisBars(intrusionSource,intrusionCurrent,0,317);
        Assert::IsFalse(intrusionResult.available,
            L"an intrusion in the actual bottom bar must leave the analysis edge unresolved");
        Assert::AreEqual(360,intrusionResult.bottom);

        auto largerPicture=Pixels();Fill(largerPicture,0,0,640,360,64);
        Fill(largerPicture,0,45,640,300,300);
        const auto largerSource=Source(largerPicture);
        const auto largerCurrent=ExtractSubtitleBarEvidence(largerSource);
        const auto largerResult=ResolveCurrentSubtitleAnalysisBars(largerSource,largerCurrent,45,317);
        Assert::AreEqual(300,largerResult.bottom,
            L"a fresh current edge takes precedence over the stale retained hint");
        Assert::IsFalse(largerResult.bottomRevalidatedNearby,
            L"the old nearby hint cannot override a freshly measured larger picture");
    }
    TEST_METHOD(SubtitleReferencePlaneUsesFreshDistributedEdgeWithoutAcquisitionAuthority) {
        auto strong=Pixels();
        const auto reference=ExtractSubtitleBarEvidence(Source(strong));
        Assert::AreEqual(315,reference.bottom);
        auto dark=Pixels();Fill(dark,0,0,640,360,64);
        // Most picture columns blend into black. Sixteen isolated portions of
        // the old encoded edge remain visible across all four horizontal zones.
        for(int i=4;i<128;i+=8) {
            const int x=(640*(4*128+96*(2*i+1)))/(200*128);
            Fill(dark,x,300,x+1,315,90);
        }
        const auto acquired=ExtractSubtitleBarEvidence(Source(dark));
        Assert::IsFalse(acquired.available);
        const auto revisited=RevalidateSubtitleBarEvidence(Source(dark),acquired,reference.top,reference.bottom);
        Assert::IsTrue(revisited.bottomRevalidatedAtReference);
        Assert::IsFalse(revisited.available,L"reference proof must never masquerade as strong acquisition");
        Assert::AreEqual(acquired.bottom,revisited.bottom);
        Assert::AreEqual(acquired.bottomDepth,revisited.bottomDepth);
        Assert::IsTrue(revisited.bottomReferenceBoundarySupport>=8);
        const auto absent=RevalidateSubtitleBarEvidence(Source(dark),acquired,0,360);
        Assert::IsFalse(absent.topRevalidatedAtReference || absent.bottomRevalidatedAtReference);
    }
    TEST_METHOD(SubtitleReferencePlaneRejectsStrongAspectChangesAndUniformFrames) {
        for(int bottom:{300,330,360}) {
            auto pixels=Pixels();Fill(pixels,0,0,640,360,64);Fill(pixels,0,45,640,bottom,300);
            const auto raw=ExtractSubtitleBarEvidence(Source(pixels));
            const auto revisited=RevalidateSubtitleBarEvidence(Source(pixels),raw,45,315);
            Assert::IsFalse(revisited.bottomRevalidatedAtReference);
        }
        for(int level:{0,64,90,300}) {
            auto pixels=Pixels();Fill(pixels,0,0,640,360,level);
            const auto raw=ExtractSubtitleBarEvidence(Source(pixels));
            const auto revisited=RevalidateSubtitleBarEvidence(Source(pixels),raw,45,315);
            Assert::IsFalse(revisited.topRevalidatedAtReference || revisited.bottomRevalidatedAtReference);
        }
        auto fringe=Pixels();Fill(fringe,0,314,640,315,64);
        const auto raw=ExtractSubtitleBarEvidence(Source(fringe));
        Assert::AreEqual(314,raw.bottom);
        Assert::IsTrue(RevalidateSubtitleBarEvidence(Source(fringe),raw,45,315).bottomRevalidatedAtReference,
            L"a nearby edge can normalize only with fresh proof at the reference plane");
    }
    TEST_METHOD(SubtitleReferencePlaneRejectsSmoothSlopeAndClusteredBoundaryPatch) {
        auto gradient=Pixels();Fill(gradient,0,0,640,360,64);
        for(int y=0;y<360;++y)Fill(gradient,0,y,640,y+1,64+(359-y)/2);
        const auto raw=ExtractSubtitleBarEvidence(Source(gradient));
        Assert::IsFalse(RevalidateSubtitleBarEvidence(Source(gradient),raw,0,315).bottomRevalidatedAtReference);
        auto clustered=Pixels();Fill(clustered,0,0,640,360,64);Fill(clustered,30,300,100,315,90);
        const auto patch=ExtractSubtitleBarEvidence(Source(clustered));
        const auto revisited=RevalidateSubtitleBarEvidence(Source(clustered),patch,0,315);
        Assert::IsTrue(revisited.bottomReferenceBoundarySupport>=8);
        Assert::IsFalse(revisited.bottomRevalidatedAtReference,L"one horizontal zone cannot prove an old plane");
    }
    TEST_METHOD(SubtitleReferencePlaneRejectsConnectedIntrusionEvenWhenAlmostAllBarIsBlack) {
        auto pixels=Pixels();Fill(pixels,190,326,450,330,300);
        const auto raw=ExtractSubtitleBarEvidence(Source(pixels));
        const auto revisited=RevalidateSubtitleBarEvidence(Source(pixels),raw,45,315);
        Assert::IsTrue(revisited.bottomReferenceBlackFraction>0.85);
        Assert::IsTrue(revisited.bottomReferenceMaxIntrusion>=25);
        Assert::IsFalse(revisited.bottomRevalidatedAtReference);
    }
    TEST_METHOD(SubtitleOwnedCrossingStrokesCanExplainOnlyTheirBarSamples) {
        auto pixels=Pixels();
        auto sampleX=[](int i) {return (640*(4*128+96*(2*i+1)))/(200*128);};
        auto ink=std::make_shared<SubtitleInkSnapshot>();
        ink->width=640;ink->height=360;ink->step=1;ink->sourceRows.resize(360);
        ink->rawInk.resize((640*360+63)/64);ink->ownedInk.resize(ink->rawInk.size());
        for(int y=0;y<360;++y)ink->sourceRows[size_t(y)]=y;
        // Thirty bright samples in one bar row create a false long intrusion
        // unless they are explained by the provisional detector's owned text.
        for(int i=48;i<78;++i) {
            const int x=sampleX(i);Fill(pixels,x,330,x+1,331,700);
            if((i-48)%4==0) {
                const size_t p=size_t(330)*640+x;
                ink->ownedInk[p/64]|=uint64_t{1}<<(p%64);
            }
        }
        const auto source=Source(pixels);
        const auto current=ExtractSubtitleBarEvidence(source);
        const auto ordinary=RevalidateSubtitleBarEvidence(source,current,45,315);
        Assert::IsTrue(ordinary.bottomReferenceMaxIntrusion>=25);
        Assert::IsFalse(ordinary.bottomRevalidatedAtReference,
            L"unexplained bright pixels still invalidate a tracked bar plane");
        const SubtitleBoxRect crossingLine{sampleX(48),300,sampleX(78),340};
        const auto masked=RevalidateSubtitleBarEvidence(source,current,45,315,ink.get(),&crossingLine);
        Assert::IsTrue(masked.bottomRevalidatedAtReference,
            L"only the bounded, detector-owned text samples may be excluded from the bar test");
        Assert::AreEqual(current.available,masked.available,
            L"candidate-masked proof must not create acquisition authority");
        Assert::AreEqual(current.bottom,masked.bottom,
            L"candidate-masked proof must not change the acquired lower edge");
        for(int i=48;i<78;++i) {
            const int x=sampleX(i);const size_t p=size_t(330)*640+x;
            ink->ownedInk[p/64]|=uint64_t{1}<<(p%64);
        }
        const auto broadPatch=RevalidateSubtitleBarEvidence(source,current,45,315,ink.get(),&crossingLine);
        Assert::IsFalse(broadPatch.bottomRevalidatedAtReference,
            L"a broad contiguous patch cannot be excused as subtitle-owned ink");
    }
    TEST_METHOD(SubtitleBarMaskMapsAgainstDetectorSamplingAt1440p) {
        constexpr int width=2560,height=1440,top=184,bottom=1256;
        std::vector<uint8_t> pixels(size_t(width)*height*4,0);
        for(int y=top;y<bottom;++y)for(int x=0;x<width;++x) {
            auto* p=&pixels[(size_t(y)*width+x)*4];p[0]=p[1]=p[2]=100;p[3]=255;
        }
        auto sampleX=[](int i) {return (2560*(4*128+96*(2*i+1)))/(200*128);};
        auto ink=std::make_shared<SubtitleInkSnapshot>();
        ink->width=(width+2)/3;ink->height=(height+2)/3;ink->step=3;
        ink->sourceRows.resize(size_t(ink->height));
        ink->rawInk.resize((size_t(ink->width)*ink->height+63)/64);
        ink->ownedInk.resize(ink->rawInk.size());
        for(int y=0;y<ink->height;++y)ink->sourceRows[size_t(y)]=y*3;
        for(int i=48;i<78;++i) {
            const int x=sampleX(i);auto* p=&pixels[(size_t(1301)*width+x)*4];
            p[0]=p[1]=p[2]=255;p[3]=255;
            if((i-48)%4==0) {
                const size_t pixel=size_t(1302/3)*ink->width+x/3;
                ink->ownedInk[pixel/64]|=uint64_t{1}<<(pixel%64);
            }
        }
        const auto source=RgbSource(pixels,width,height);
        const auto current=ExtractSubtitleBarEvidence(source);
        const auto ordinary=RevalidateSubtitleBarEvidence(source,current,top,bottom);
        Assert::IsTrue(ordinary.bottomReferenceMaxIntrusion>=25);
        Assert::IsFalse(ordinary.bottomRevalidatedAtReference);
        const SubtitleBoxRect crossingLine{sampleX(48),1200,sampleX(78),1330};
        const auto masked=RevalidateSubtitleBarEvidence(source,current,top,bottom,ink.get(),&crossingLine);
        Assert::IsTrue(masked.bottomRevalidatedAtReference,
            L"native bar stride and detector mask stride differ at 1440p");
    }
    TEST_METHOD(SubtitleReferencePlaneChecksLastNativeBarRowBetweenAnalysisSamples) {
        const int w=1040,h=1080,top=135,bottom=945;
        std::vector<uint8_t> pixels(size_t(w)*h*4,255);
        for(int y=0;y<h;++y)for(int x=0;x<w;++x) {
            auto* p=&pixels[(size_t(y)*w+x)*4];
            p[0]=p[1]=p[2]=uint8_t(y>=top&&y<bottom?100:0);
        }
        // Bottom depth135 has an even final sample, so use depth134 where the
        // last native row is odd and would otherwise escape the step2 scan.
        const int referenceBottom=946;
        for(int x=300;x<740;++x) {
            auto* p=&pixels[(size_t(referenceBottom)*w+x)*4];p[0]=p[1]=p[2]=100;
        }
        const auto source=RgbSource(pixels,w,h);
        const auto raw=ExtractSubtitleBarEvidence(source);
        const auto revisited=RevalidateSubtitleBarEvidence(source,raw,top,referenceBottom);
        Assert::IsFalse(revisited.bottomRevalidatedAtReference);
        Assert::IsTrue(revisited.bottomReferenceMaxIntrusion>=25);
    }
    TEST_METHOD(TrackedBarPlaneKeepsOneCueAndBoxThroughMoreThanOneHundredDarkFrames) {
        auto strong=Pixels(),weak=WeakBottomPixels();SubtitleBoxPresentation tracker;
        Assert::IsFalse(tracker.Consume(Resolve({Measure(strong,1)})).detected);
        SubtitleBoxResult first;
        for(uint64_t sequence=2;sequence<123;++sequence) {
            const auto prior=tracker.BarTrackingReferenceFor(Identity(sequence),640,360);
            Assert::IsTrue(prior.valid);Assert::AreEqual(sequence-1,prior.identity.acceptedSequence);
            Assert::AreEqual(315,prior.pictureBottom);
            const auto current=MeasureWithBar(weak,sequence,prior);
            Assert::AreEqual(360,current.barEvidence.bottom,L"ordinary bottom acquisition remains unavailable");
            Assert::IsTrue(current.barEvidence.bottomRevalidatedAtReference);
            Assert::IsTrue(current.barTrackingAuthority && current.text.detected);
            const auto next=MeasureWithBar(weak,sequence+1,SubtitleBoxLookahead::AdvanceBarTrackingReference(current));
            const auto shown=tracker.Consume(Resolve({current,next}));
            Assert::IsTrue(shown.detected);
            if(sequence==2)first=shown;
            else {
                Assert::AreEqual(first.cue,shown.cue);
                Assert::IsTrue(SubtitleBoxLookahead::SameLine(first.bounds,shown.bounds,0));
            }
        }
    }
    TEST_METHOD(WeakBottomStartupCannotAcquireWithoutStrongPrecedingPlane) {
        auto weak=WeakBottomPixels();
        const auto first=Measure(weak,1),second=Measure(weak,2);
        Assert::AreEqual(360,first.pictureBottom);
        Assert::IsFalse(first.barTrackingAuthority || first.text.detected);
        SubtitleBoxPresentation tracker;
        Assert::IsFalse(tracker.Consume(Resolve({first,second})).detected);
    }
    TEST_METHOD(NewCueAtTrackedBottomRequiresDistinctLookaheadEvenWithStrongTopBar) {
        auto strong=Pixels(),weak=WeakBottomPixels();SubtitleBoxPresentation tracker;
        tracker.Consume(Resolve({Measure(strong,1)}));
        const auto current=MeasureWithBar(weak,2,tracker.BarTrackingReferenceFor(Identity(2),640,360));
        Assert::IsTrue(current.barAuthority,L"the unrelated top bar is still independently strong");
        Assert::IsTrue(current.barEvidence.bottomRevalidatedAtReference && current.text.detected);
        SubtitleBoxPresentation single;
        Assert::IsFalse(single.Consume(Resolve({current})).detected,
            L"a strong unrelated edge cannot grant acquisition to a weak tracked caption edge");
        SubtitleBoxPresentation repeated;
        Assert::IsFalse(repeated.Consume(Resolve({current,current})).detected);
        const auto next=MeasureWithBar(weak,3,SubtitleBoxLookahead::AdvanceBarTrackingReference(current));
        const auto result=tracker.Consume(Resolve({current,next}));
        Assert::IsTrue(result.detected);
        Assert::AreEqual(315,tracker.BarTrackingReferenceFor(Identity(3),640,360).pictureBottom);
    }
    TEST_METHOD(SubtitleEntirelyInsideTrackedBarRequiresLookaheadDespiteStrongOppositeBar) {
        auto strong=Pixels(false);SubtitleBoxPresentation tracker;
        Assert::IsFalse(tracker.Consume(Resolve({Measure(strong,1)})).detected);
        auto weak=WeakBottomPixels(false);Text(weak,240,334,12);
        const auto prior=tracker.BarTrackingReferenceFor(Identity(2),640,360);
        const auto current=MeasureWithBar(weak,2,prior);
        Assert::IsTrue(current.barAuthority && current.barTrackingAuthority);
        Assert::IsTrue(current.text.detected);
        Assert::IsTrue(current.currentAnchorUsesTrackedEdge,
            L"all anchor ink in the tracked bar depends on that boundary, even away from its edge");
        Assert::IsFalse(tracker.Consume(Resolve({current})).detected,
            L"a strong opposite bar cannot authorize a singleton entirely inside the tracked bar");
        const auto next=MeasureWithBar(weak,3,SubtitleBoxLookahead::AdvanceBarTrackingReference(current));
        Assert::IsFalse(tracker.Consume(Resolve({current,next})).detected,
            L"replaying an already presented identity cannot add lookahead confirmation");
        SubtitleBoxPresentation confirmed;
        confirmed.Consume(Resolve({Measure(strong,1)}));
        const auto confirmedCurrent=MeasureWithBar(weak,2,
            confirmed.BarTrackingReferenceFor(Identity(2),640,360));
        const auto confirmedNext=MeasureWithBar(weak,3,
            SubtitleBoxLookahead::AdvanceBarTrackingReference(confirmedCurrent));
        Assert::IsTrue(confirmed.Consume(Resolve({confirmedCurrent,confirmedNext})).detected,
            L"two distinct source frames confirm the stable tracked-bar cue");
    }
    TEST_METHOD(CadenceRepeatReusesExactPreviewAndKeepsCutPastePlacement) {
        auto strong=Pixels(false);SubtitleBoxPresentation tracker;
        tracker.Consume(Resolve({Measure(strong,1)}));
        auto weak=WeakBottomPixels();
        const auto current=MeasureWithBar(weak,2,tracker.BarTrackingReferenceFor(Identity(2),640,360));
        const auto next=MeasureWithBar(weak,3,SubtitleBoxLookahead::AdvanceBarTrackingReference(current));
        auto firstPreview=Resolve({current,next});
        firstPreview.newScanMs=4.0;firstPreview.newScanFrames=2;
        const auto first=tracker.Consume(firstPreview);
        SubtitleCutPastePresentation cutPaste;
        const auto placed=cutPaste.Consume(first,firstPreview);
        Assert::IsTrue(first.detected && placed.valid);
        Assert::AreEqual(315,placed.pictureBottom);

        const auto rawRepeat=Measure(weak,2);
        auto repeatedPreview=Resolve({rawRepeat});
        Assert::IsTrue(tracker.ReusePreviewForRepeatedSourceFrame(Identity(2),640,360,false,
            repeatedPreview.policyGeneration,repeatedPreview.continuityGeneration,repeatedPreview));
        Assert::IsTrue(repeatedPreview.current.barTrackingAuthority);
        Assert::AreEqual(0.0,repeatedPreview.newScanMs);
        Assert::AreEqual(0u,repeatedPreview.newScanFrames);
        const auto repeated=tracker.Consume(repeatedPreview);
        const auto repeatedPlacement=cutPaste.Consume(repeated,repeatedPreview);
        Assert::AreEqual(first.cue,repeated.cue);
        Assert::IsTrue(repeatedPlacement.valid,
            L"repeating the same pixels reuses their proof instead of losing the tracked plane");
        Assert::AreEqual(315,repeatedPlacement.pictureBottom);
    }
    TEST_METHOD(IndependentDetectedMeasurementSurvivesDiscardedPredecessor) {
        auto strong=Pixels(false);Text(strong,230,305,12);const auto measured=MeasureWithBar(strong,2,{},11,21);
        Assert::IsTrue(measured.text.detected);Assert::IsTrue(measured.barAuthority);
        const auto prior=SubtitleBoxLookahead::AdvanceBarTrackingReference(MeasureWithBar(strong,1,{},11,21));
        Assert::IsTrue(SubtitleBoxLookahead::CanReuseMeasurement(measured,Identity(2),640,360,11,21,false,prior));
        Assert::IsFalse(SubtitleBoxLookahead::CanReuseMeasurement(measured,Identity(2),640,360,12,21,false,prior));
        Assert::IsFalse(SubtitleBoxLookahead::CanReuseMeasurement(measured,Identity(3),640,360,11,21,false,prior));
    }
    TEST_METHOD(FreshMeasurementsValidateEveryCurrentFrameAndChangedGlyphs) {
        auto pixels=Pixels(false);Text(pixels,230,305,12);
        SubtitleMeasurementSampler sampler;
        SubtitleBoxObservation key;key.identity=Identity(1);key.width=640;key.height=360;
        key.policyGeneration=11;key.continuityGeneration=21;
        const auto first=sampler.Measure(Source(pixels),key,{},60);
        Assert::IsTrue(first.text.detected);
        auto previous=SubtitleBoxLookahead::AdvanceBarTrackingReference(first);
        key.identity=Identity(2);
        const auto same=sampler.Measure(Source(pixels),key,previous,60);
        Assert::IsTrue(same.text.detected);Assert::IsTrue(SubtitleBoxLookahead::SameCue(first,same));
        Text(pixels,230,305,12,true);key.identity=Identity(3);
        const auto changed=sampler.Measure(Source(pixels),key,SubtitleBoxLookahead::AdvanceBarTrackingReference(same),60);
        Assert::IsTrue(changed.text.detected);Assert::IsFalse(SubtitleBoxLookahead::SameCue(first,changed));
        Fill(pixels,0,295,640,360,64);key.identity=Identity(4);
        const auto blank=sampler.Measure(Source(pixels),key,SubtitleBoxLookahead::AdvanceBarTrackingReference(changed),60);
        Assert::IsFalse(blank.text.detected);
    }


    TEST_METHOD(SameFrameReuseModesMatchFreshBaselineThroughCueChangesAndBlankFrames) {
        for(int mode:{1,2}){
            SubtitleMeasurementSampler a,b;SubtitleBarTrackingReference ap,bp;
            for(int frame=1;frame<=30;++frame){
                auto pixels=Pixels(false);if(frame<20)Text(pixels,230,305,12,frame>=10);
                SubtitleBoxObservation key;key.identity=Identity(frame);key.width=640;key.height=360;
                key.policyGeneration=11;key.continuityGeneration=21;key.nearBarDistance=20;
                const auto x=a.Measure(Source(pixels),key,ap,60);key.optimizationMode=mode;
                const auto y=b.Measure(Source(pixels),key,bp,60);
                Assert::AreEqual(x.text.detected,y.text.detected);Assert::IsFalse(x.analysisRefresh);Assert::IsFalse(y.analysisRefresh);
                Assert::IsTrue(x.text.lineSignatures==y.text.lineSignatures);
                Assert::AreEqual(x.text.bounds.left,y.text.bounds.left);Assert::AreEqual(x.text.bounds.top,y.text.bounds.top);
                Assert::AreEqual(x.text.bounds.right,y.text.bounds.right);Assert::AreEqual(x.text.bounds.bottom,y.text.bounds.bottom);
                ap=SubtitleBoxLookahead::AdvanceBarTrackingReference(x);bp=SubtitleBoxLookahead::AdvanceBarTrackingReference(y);
            }
        }
    }
    TEST_METHOD(EverySamplingModeDiscoversAndRemovesCompanionOutsideOldGlyphRectangleImmediately) {
        for(int mode:{0,1,2})for(double rate:{24.0,60.0}) {
            auto single=Pixels(false);Text(single,240,336,12);
            SubtitleMeasurementSampler sampler;
            SubtitleBoxObservation key;key.identity=Identity(1);key.width=640;key.height=360;
            key.optimizationMode=mode;key.nearBarDistance=20;
            auto first=sampler.Measure(Source(single),key,{},rate);
            Assert::IsTrue(first.text.detected);Assert::AreEqual(1,first.text.lineCount);
            auto two=single;Text(two,175,307,22);key.identity=Identity(2);
            const auto added=sampler.Measure(Source(two),key,SubtitleBoxLookahead::AdvanceBarTrackingReference(first),rate);
            Assert::IsFalse(added.analysisRefresh);Assert::AreEqual(2,added.text.lineCount);
            Assert::IsTrue(added.ink && added.ink!=first.ink && added.ink->rawEvidenceComplete);
            Assert::IsTrue(added.ink->Get(175,307));Assert::IsFalse(first.ink->Get(175,307));
            key.identity=Identity(3);
            const auto removed=sampler.Measure(Source(single),key,SubtitleBoxLookahead::AdvanceBarTrackingReference(added),rate);
            Assert::IsFalse(removed.analysisRefresh);Assert::AreEqual(1,removed.text.lineCount);
            Assert::IsFalse(removed.ink->Get(175,307));
        }
    }

    TEST_METHOD(ActualQueueRetirementPendingPixelsPreserveCueThenExpireWithoutWorkerRenewal) {
        for(const auto reason:{ActivePictureDiscardReason::BacklogRecovery,
            QueueCapacityReason<ActivePictureDiscardReason>(0)}) {
            ActivePictureDecisionTimeline timeline;timeline.Reset(1);
            auto identity=[](uint64_t sequence) {auto id=Identity(sequence);id.analysisDomainKey=7;return id;};
            for(uint64_t sequence=1;sequence<=7;++sequence)
                Assert::IsTrue(timeline.TrackAcceptedFrame(identity(sequence)));
            const auto before=timeline.ContinuityGeneration();
            auto pixels=Pixels(false);Text(pixels,230,305,12);
            auto first=MeasureWithBar(pixels,1,{},11,before);first.identity=identity(1);
            auto initial=SubtitleBoxLookahead::Resolve(&first,1,11,before);
            SubtitleBoxPresentation tracker;SubtitlePendingMeasurementGuard guard;
            const auto acquired=tracker.Consume(initial,250,50);
            Assert::IsTrue(acquired.detected && tracker.HasAcceptedSourceTemplate());
            Assert::IsTrue(guard.RememberAccepted(initial,acquired,Source(pixels),50,250));
            timeline.MarkConsumed(identity(1));
            timeline.MarkDiscarded(identity(2),2,reason);
            for(uint64_t sequence:{uint64_t(3),uint64_t(4),uint64_t(6)}) {
                if(sequence==6)timeline.MarkDiscarded(identity(5),5,reason);
                const auto currentContinuity=timeline.ContinuityGeneration();
                auto key=first;key.identity=identity(sequence);key.analyzed=false;key.text={};key.ink.reset();
                key.continuityGeneration=currentContinuity;
                auto pending=SubtitleBoxLookahead::Resolve(&key,1,11,currentContinuity);
                const auto token=tracker.AcceptedTemplateIdentity();
                const bool queueOnly=timeline.OnlyBacklogRetirementBetween(token,key.identity,
                    tracker.AcceptedTemplateContinuity(),currentContinuity);
                Assert::AreEqual(sequence!=4,queueOnly);
                const bool verified=ResolvePendingQueue(guard,pending,Source(pixels),50,250,
                    queueOnly?&token:nullptr,queueOnly,0);
                Assert::IsTrue(verified);
                const auto kept=ConsumePendingQueue(tracker,pending,250,50,
                    queueOnly?&token:nullptr,queueOnly,verified,0);
                Assert::IsTrue(kept.detected);
                Assert::AreEqual(acquired.cue,kept.cue);
                Assert::AreEqual(acquired.lineCount,kept.lineCount);
                Assert::AreEqual(acquired.bounds.top,kept.bounds.top);
                Assert::AreEqual(acquired.bounds.bottom,kept.bounds.bottom);
                Assert::IsTrue(SameAnalysisFrameIdentity(key.identity,tracker.AcceptedTemplateIdentity()));
                Assert::AreEqual(currentContinuity,tracker.AcceptedTemplateContinuity());
                Assert::IsFalse(pending.futureAvailable || pending.currentLinesConfirmed);
                Assert::IsFalse(pending.current.subtitleArProof.accepted);
                auto reseedAttempt=guard;
                Assert::IsFalse(reseedAttempt.RememberAccepted(pending,kept,Source(pixels),50,250),
                    L"Recovered pending output is never a new accepted measurement seed.");
                timeline.MarkConsumed(key.identity);
            }
            auto key=first;key.identity=identity(7);key.analyzed=false;key.text={};key.ink.reset();
            key.continuityGeneration=timeline.ContinuityGeneration();
            auto expired=SubtitleBoxLookahead::Resolve(&key,1,11,key.continuityGeneration);
            const bool verified=ResolvePendingQueue(guard,expired,Source(pixels),50,250,nullptr,false,0);
            Assert::IsFalse(verified);
            Assert::AreEqual("pending-budget-expired",guard.DecisionReason());
            Assert::IsFalse(ConsumePendingQueue(tracker,expired,250,50,nullptr,false,verified,0).detected);
        }
    }
    TEST_METHOD(PendingPresentationReassociationRequiresExactTokenAndSuccessfulCurrentProof) {
        for(int scenario=0;scenario<8;++scenario) {
            auto pixels=Pixels(false);Text(pixels,230,305,12);
            auto first=MeasureWithBar(pixels,1,{},11,21);
            auto initial=SubtitleBoxLookahead::Resolve(&first,1,11,21);
            SubtitleBoxPresentation tracker;SubtitlePendingMeasurementGuard guard;
            const auto acquired=tracker.Consume(initial);
            Assert::IsTrue(acquired.detected);
            Assert::IsTrue(guard.RememberAccepted(initial,acquired,Source(pixels),40,250));
            auto key=first;key.identity=Identity(3);key.analyzed=false;key.text={};key.ink.reset();
            key.continuityGeneration=22;
            auto pending=SubtitleBoxLookahead::Resolve(&key,1,11,22);
            auto token=tracker.AcceptedTemplateIdentity();
            Assert::IsTrue(ResolvePendingQueue(guard,pending,Source(pixels),40,250,&token,true,0));
            bool verified=true,queueOnly=true;const ActivePictureFrameIdentity* tokenPointer=&token;
            switch(scenario) {
            case 0: verified=false;break;
            case 1: queueOnly=false;break;
            case 2: tokenPointer=nullptr;break;
            case 3: ++token.acceptedSequence;break;
            case 4: ++token.analysisDomainKey;break;
            case 5: ++pending.policyGeneration;break;
            case 6: ++pending.continuityGeneration;break;
            case 7: pending.current.discontinuity=true;break;
            }
            const auto result=ConsumePendingQueue(tracker,pending,250,40,tokenPointer,queueOnly,verified,0);
            Assert::IsTrue(!result.detected || result.cue!=acquired.cue,
                L"A pending queue token or copied pixels cannot independently reconnect an acquired cue.");
        }
    }
    TEST_METHOD(QueueCapacityWitnessAllowsOnlyKnownRetirementsAndNeverRestoresArContinuity) {
        for(int scenario=0;scenario<10;++scenario) {
            ActivePictureDecisionTimeline timeline;timeline.Reset(1);
            auto previous=Identity(1),dropped=Identity(2),current=Identity(3);
            for(auto* item:{&previous,&dropped,&current})item->analysisDomainKey=7;
            const ActivePictureFrameIdentity buffered[]={previous,dropped,current};
            for(const auto& item:buffered)Assert::IsTrue(timeline.TrackAcceptedFrame(item));
            Assert::IsTrue(timeline.CanProveBufferedFrames(buffered,3));
            const auto before=timeline.ContinuityGeneration();timeline.MarkConsumed(previous);
            if(scenario!=3)timeline.MarkDiscarded(dropped,2,scenario==1?
                ActivePictureDiscardReason::Unknown:QueueCapacityReason<ActivePictureDiscardReason>(0));
            if(scenario==2)timeline.BreakContinuity(3);
            const auto after=timeline.ContinuityGeneration();
            if(scenario==4)++current.transportGeneration;
            if(scenario==5)++current.sourceFormatGeneration;
            if(scenario==6)++current.analysisDomainKey;
            if(scenario==7)++current.viewportGeneration;
            if(scenario==8)++current.rendererGeneration;
            if(scenario==9)++current.sourceFrameNumber;
            const bool witness=timeline.OnlyBacklogRetirementBetween(previous,current,before,after);
            Assert::AreEqual(scenario==0,witness);
            Assert::IsFalse(timeline.CanProveBufferedFrames(buffered,3));
            if(scenario!=3) { Assert::IsTrue(after>before);Assert::IsFalse(timeline.CanProveBufferedFrames(&buffered[2],1)); }
        }
    }
    TEST_METHOD(PendingWorkerKeepsCueOnlyWithCurrentPixelsAndBoundedBudget) {
        auto pixels=Pixels(false);Text(pixels,230,305,12);constexpr uint64_t policy=11,continuity=21;
        auto first=MeasureWithBar(pixels,1,{},policy,continuity);
        Assert::IsTrue(first.text.detected);
        SubtitlePendingMeasurementGuard guard;SubtitleBoxPresentation presentation;
        auto good=SubtitleBoxLookahead::Resolve(&first,1,policy,continuity);
        guard.Resolve(good,Source(pixels),50,250);
        const auto acquired=presentation.Consume(good);
        Assert::IsTrue(acquired.detected);
        for(int i=2;i<=6;++i) {
            auto key=first;key.identity=Identity(i);key.analyzed=false;key.text={};
            auto pending=SubtitleBoxLookahead::Resolve(&key,1,policy,continuity);
            Assert::IsTrue(guard.Resolve(pending,Source(pixels),50,250));
            Assert::IsTrue(pending.current.pendingRefresh);
            const auto kept=presentation.Consume(pending);
            Assert::IsTrue(kept.detected);Assert::AreEqual(acquired.cue,kept.cue);
            // Re-presenting the frame must neither spend nor replenish grace.
            guard.Resolve(pending,Source(pixels),50,250);
        }
        auto key=first;key.identity=Identity(7);key.analyzed=false;
        auto expired=SubtitleBoxLookahead::Resolve(&key,1,policy,continuity);
        Assert::IsFalse(guard.Resolve(expired,Source(pixels),50,250));
        Assert::IsFalse(expired.available);
    }
    TEST_METHOD(PendingWorkerRejectsChangedGlyphsBlankFramesAndNewEpoch) {
        for(int scenario=0;scenario<4;++scenario) {
            auto pixels=Pixels(false);Text(pixels,230,305,12);auto first=MeasureWithBar(pixels,1,{},11,21);
            Assert::IsTrue(first.text.detected);
            SubtitlePendingMeasurementGuard guard;
            auto good=SubtitleBoxLookahead::Resolve(&first,1,11,21);
            guard.Resolve(good,Source(pixels),40,250);
            auto key=first;key.identity=Identity(2);key.analyzed=false;
            if(scenario==0)Fill(pixels,0,295,640,360,64);
            if(scenario==1)Text(pixels,230,305,12,true);
            if(scenario==2)++key.identity.viewportGeneration;
            if(scenario==3)key.discontinuity=true;
            auto pending=SubtitleBoxLookahead::Resolve(&key,1,11,21);
            Assert::IsFalse(guard.Resolve(pending,Source(pixels),40,250));
        }
    }
    TEST_METHOD(WorkerBarProofSurvivesStrideTwoLookaheadWithoutVotingOrRetainingErasedText) {
        for(bool dark:{false,true}) {
            auto pixels=std::make_shared<std::vector<uint16_t>>(Pixels(!dark));
            if(dark)Fill(*pixels,0,0,640,360,64);
            Text(*pixels,220,324,12);
            PreparedAnalysisFrame frame;
            frame.source=Source(*pixels);frame.sourceOwner=pixels;frame.domainKey=19;
            frame.domain=AnalysisFrameDomain::ConvertedP010;
            auto key=[&](int n) {
                SubtitleBoxObservation k;
                k.width=640;k.height=360;k.identity=Identity(n);k.identity.analysisDomainKey=19;
                k.identity.captureTimestamp=n*16667;k.analysisStride=2;k.cadenceSkipped=n%2!=0;
                k.policyGeneration=7;k.continuityGeneration=9;k.nearBarDistance=20;
                k.sharedPicture.required=true;k.sharedPicture.identity=k.identity;
                k.sharedPicture.bounds={0,45,640,315,640,360,640.0/270,ActivePictureBounds::BarAxes::TOP_BOTTOM};
                SubtitleBoxLookahead::BindNativeGeometryHint(k);
                return k;
            };
            auto worker=std::make_unique<SubtitleMeasurementWorker>();
            auto tracker=std::make_unique<SubtitleBoxPresentation>();
            auto get=[&](int n,const PreparedAnalysisFrame& data) {
                auto k=key(n);worker->SubmitPrepared(k,data,{},60,{},false);
                SubtitleBoxObservation ready;
                const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(2);
                while(!worker->TryRead(k,ready) && std::chrono::steady_clock::now()<end)
                    std::this_thread::yield();
                Assert::IsTrue(SameAnalysisFrameIdentity(k.identity,ready.identity));
                return ready;
            };
            auto a=get(2,frame);get(3,frame);auto b=get(4,frame);
            auto pair=std::make_unique<std::array<SubtitleBoxObservation,2>>();
            (*pair)[0]=a;(*pair)[1]=b;
            auto preview=std::make_unique<SubtitleBoxPreview>();
            SubtitleBoxLookahead::ResolveInto(*preview,pair->data(),2,7,9);
            tracker->Consume(*preview,250,1000./60);
            SubtitleBoxLookahead::ResolveInto(*preview,&b,1,7,9);
            auto accepted=tracker->Consume(*preview,250,1000./60);
            Assert::IsTrue(accepted.detected && !accepted.held);
            auto ready=get(5,frame);
            Assert::IsFalse(ready.analyzed);
            get(6,frame);
            auto k=key(5);
            SubtitleBoxLookahead::ResolveInto(*preview,&k,1,7,9);
            Assert::IsFalse(worker->TryPendingBar(*preview,*tracker,0));
            ++preview->current.identity.sourceFrameNumber;
            Assert::IsFalse(worker->TryPendingBar(*preview,*tracker,250));
            --preview->current.identity.sourceFrameNumber;
            Assert::IsTrue(worker->TryPendingBar(*preview,*tracker,250));
            Assert::IsFalse(preview->current.ink->rawEvidenceComplete ||
                preview->current.subtitleArProof.accepted || preview->currentLinesConfirmed);
            const auto kept=tracker->Consume(*preview,250,1000./60);
            Assert::IsTrue(kept.detected && kept.cue==accepted.cue && kept.observations==accepted.observations);
            auto current=key(7);
            auto blank=std::make_shared<std::vector<uint16_t>>(Pixels(!dark));
            if(dark)Fill(*blank,0,0,640,360,64);
            frame.source=Source(*blank);frame.sourceOwner=blank;
            get(7,frame);
            SubtitleBoxLookahead::ResolveInto(*preview,&current,1,7,9);
            Assert::IsFalse(worker->TryPendingBar(*preview,*tracker,250));
            Assert::IsFalse(tracker->Consume(*preview,250,1000./60).detected);
        }
    }
    TEST_METHOD(PendingSharedBarGlyphsRemainCurrentAcrossStrideTwoAndExpireWithoutRenewal) {
        constexpr uint64_t policy=7,continuity=9,domain=19;
        constexpr double frameMs=1000.0/60.0;
        const ActivePictureBounds native{0,45,640,315,640,360,640.0/270,
            ActivePictureBounds::BarAxes::TOP_BOTTOM};
        for(bool unknownEdges:{false,true}) {
            auto pixels=Pixels(!unknownEdges);
            if(unknownEdges)Fill(pixels,0,0,640,360,64);
            Text(pixels,220,324,12);
            SubtitleMeasurementSampler sampler;
            auto makeKey=[&](uint64_t logicalSequence) {
                SubtitleBoxObservation key;
                key.width=640;key.height=360;
                key.identity=Identity(logicalSequence*2);
                key.identity.sourceFrameNumber=logicalSequence*2;
                key.identity.captureTimestamp=logicalSequence*33334;
                key.identity.analysisDomainKey=domain;
                key.analysisStride=2;key.nearBarDistance=20;
                key.policyGeneration=policy;key.continuityGeneration=continuity;
                key.sharedPicture.required=true;key.sharedPicture.identity=key.identity;
                key.sharedPicture.bounds=native;
                return key;
            };

            // The two fresh measurements are separated by one 60 Hz source
            // frame. The pending checks below model later stride-two work.
            auto firstKey=makeKey(1);
            auto first=sampler.Measure(Source(pixels),firstKey,{},60);
            Assert::IsTrue(first.text.detected,SharedMeasurementDiagnostics(first).c_str());
            Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(first),
                SharedMeasurementDiagnostics(first).c_str());
            auto secondKey=makeKey(2);
            auto second=sampler.Measure(Source(pixels),secondKey,{},60);
            Assert::IsTrue(second.text.detected,SharedMeasurementDiagnostics(second).c_str());
            Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(second),
                SharedMeasurementDiagnostics(second).c_str());
            Assert::AreEqual(45,second.pictureTop);Assert::AreEqual(315,second.pictureBottom);

            SubtitleBoxObservation acquisitionFrames[]={first,second};
            auto ready=SubtitleBoxLookahead::Resolve(acquisitionFrames,2,policy,continuity);
            Assert::IsTrue(ready.available && ready.futureAvailable);
            SubtitleBoxPresentation tracker;
            auto accepted=tracker.Consume(ready,250,frameMs);
            if(!accepted.detected) {
                ready=SubtitleBoxLookahead::Resolve(&second,1,policy,continuity);
                accepted=tracker.Consume(ready,250,frameMs);
            }
            Assert::IsTrue(accepted.detected,
                L"two exact current source measurements acquire the cue before analysis is skipped");
            Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(ready.current));
            SubtitlePendingMeasurementGuard guard;
            Assert::IsTrue(guard.RememberAccepted(ready,accepted,Source(pixels),frameMs,250),
                L"only the complete current measurement seeds pending verification");
            const auto acquiredCue=accepted.cue;
            const auto acquiredBounds=accepted.bounds;

            for(uint64_t logicalSequence=3;logicalSequence<=6;++logicalSequence) {
                auto key=second;key.identity=makeKey(logicalSequence).identity;
                key.sharedPicture=makeKey(logicalSequence).sharedPicture;
                key.analyzed=false;key.text={};key.ink.reset();key.barEvidence={};
                key.barAuthority=false;key.independentBarAnalysis=false;
                key.sharedNativePhysicalSupport=false;key.sharedNativeGeometry=false;
                key.glyphLocalTop=key.glyphLocalBottom=false;
                key.glyphLocalVerifiedBounds={};key.pendingRefresh=false;
                SubtitleBoxLookahead::BindNativeGeometryHint(key);
                auto pending=SubtitleBoxLookahead::Resolve(&key,1,policy,continuity);
                Assert::IsFalse(pending.available);
                Assert::IsTrue(SubtitleBoxLookahead::HasSharedNativeGeometry(pending.current),
                    L"an unfinished source keeps the exact native geometry hint");
                Assert::IsTrue(guard.Resolve(pending,Source(pixels),frameMs,250));
                Assert::IsTrue(pending.current.pendingRefresh);
                Assert::IsTrue(SubtitleBoxLookahead::HasPendingSharedBarGlyphSupport(pending.current));
                Assert::IsFalse(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(pending.current),
                    L"pending pixels never become a fresh full-measurement certificate");
                const auto kept=tracker.Consume(pending,250,frameMs);
                Assert::IsTrue(kept.detected,L"each current glyph fingerprint preserves the acquired cue");
                Assert::AreEqual(acquiredCue,kept.cue);
                Assert::AreEqual(acquiredBounds.top,kept.bounds.top);
                Assert::AreEqual(acquiredBounds.bottom,kept.bounds.bottom);
                Assert::AreEqual(45,pending.current.pictureTop);
                Assert::AreEqual(315,pending.current.pictureBottom);
                SubtitleCutPastePresentation compositor;
                const auto geometry=compositor.Consume(kept,pending,{},25);
                Assert::IsTrue(geometry.valid && geometry.pendingGlyphsOnly);
                Assert::IsFalse(geometry.generatedCleanup.Valid());
                Assert::IsFalse(geometry.generatedCleanupExclusion.Valid());
                Assert::AreEqual(0u,geometry.generatedCleanupRowCount);
                auto reseed=guard;
                Assert::IsFalse(reseed.RememberAccepted(pending,kept,Source(pixels),frameMs,250),
                    L"pending output cannot renew the original accepted seed or its hold budget");
            }

            // One 250 ms lease is spent by source time, including stride-two
            // gaps. It cannot be refreshed by presenting the held result.
            auto expiryGuard=guard;
            auto expiryKey=second;expiryKey.identity=makeKey(10).identity;
            expiryKey.sharedPicture=makeKey(10).sharedPicture;
            expiryKey.analyzed=false;expiryKey.text={};expiryKey.ink.reset();
            expiryKey.barEvidence={};expiryKey.barAuthority=false;
            expiryKey.independentBarAnalysis=false;expiryKey.sharedNativeGeometry=false;
            expiryKey.glyphLocalTop=expiryKey.glyphLocalBottom=false;
            SubtitleBoxLookahead::BindNativeGeometryHint(expiryKey);
            auto expired=SubtitleBoxLookahead::Resolve(&expiryKey,1,policy,continuity);
            Assert::IsFalse(expiryGuard.Resolve(expired,Source(pixels),frameMs,250));
            Assert::AreEqual("pending-budget-expired",expiryGuard.DecisionReason());
            Assert::IsFalse(tracker.Consume(expired,250,frameMs).detected);

            auto changed=pixels;Text(changed,220,324,12,true);
            auto changedKey=second;changedKey.identity=makeKey(7).identity;
            changedKey.sharedPicture=makeKey(7).sharedPicture;
            changedKey.analyzed=false;changedKey.text={};changedKey.ink.reset();
            changedKey.barEvidence={};changedKey.barAuthority=false;
            changedKey.independentBarAnalysis=false;changedKey.sharedNativeGeometry=false;
            changedKey.glyphLocalTop=changedKey.glyphLocalBottom=false;
            SubtitleBoxLookahead::BindNativeGeometryHint(changedKey);
            auto changedPreview=SubtitleBoxLookahead::Resolve(&changedKey,1,policy,continuity);
            Assert::IsFalse(guard.Resolve(changedPreview,Source(changed),frameMs,250));
            Assert::AreEqual("current-pixels-changed",guard.DecisionReason());
            Assert::IsFalse(tracker.Consume(changedPreview,250,frameMs).detected,
                L"a changed current cue cannot borrow the old glyph template");
            Assert::IsTrue(SubtitleBoxLookahead::HasSharedNativeGeometry(changedPreview.current));
        }
    }
    TEST_METHOD(SubtitleWorkerIsNonblockingDeduplicatesAndBoundsPendingWork) {
        SubtitleMeasurementWorker worker;
        std::promise<void> entered,release;auto released=release.get_future().share();
        std::atomic<int> runs{0};std::atomic<bool> wrongThread{false};
        const auto caller=std::this_thread::get_id();
        SubtitleBoxObservation first;first.identity=Identity(1);
        worker.Submit(first,[&](SubtitleMeasurementSampler&,const SubtitleBarTrackingReference&){
            wrongThread=std::this_thread::get_id()==caller;++runs;entered.set_value();
            released.wait_for(std::chrono::seconds(2));auto result=first;result.analyzed=true;return result;
        });
        entered.get_future().wait();
        SubtitleBoxObservation out;
        const bool wasReady=worker.TryTake(first,out);
        for(int i=0;i<20;++i)worker.Submit(first,[&](SubtitleMeasurementSampler&,const SubtitleBarTrackingReference&){++runs;return first;});
        for(int i=2;i<=20;++i) {
            auto key=first;key.identity=Identity(i);
            worker.Submit(key,[&,key](SubtitleMeasurementSampler&,const SubtitleBarTrackingReference&){++runs;auto result=key;result.analyzed=true;return result;});
        }
        release.set_value();
        const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(2);
        // Keep the next eight accepted sources, not the farthest speculative
        // frame. Dropping near frames here made their exact display scans late.
        auto nearestTail=first;nearestTail.identity=Identity(9);bool gotNearestTail=false;
        while(std::chrono::steady_clock::now()<until && !(gotNearestTail=worker.TryTake(nearestTail,out)))std::this_thread::yield();
        worker.Stop();
        auto latest=first;latest.identity=Identity(20);
        Assert::IsFalse(worker.TryTake(latest,out),L"Far future work must not displace the imminent sources.");
        Assert::IsFalse(wasReady);Assert::IsFalse(wrongThread.load());
        Assert::IsTrue(gotNearestTail);Assert::AreEqual(9,runs.load());
        const auto diagnostics=worker.TakeDiagnostics();
        Assert::AreEqual(uint64_t(9),diagnostics.fullScans);
        Assert::AreEqual(uint64_t(11),diagnostics.dropped);
        Assert::AreEqual(uint64_t(0),diagnostics.failed);
        Assert::IsTrue(diagnostics.requestMisses>0);
        Assert::AreEqual(uint64_t(0),worker.TakeDiagnostics().fullScans);
        auto wrong=latest;++wrong.policyGeneration;Assert::IsFalse(worker.TryTake(wrong,out));
        wrong=latest;wrong.optimizationMode=2;Assert::IsFalse(SubtitleMeasurementWorker::SameKey(latest,wrong));
    }
    TEST_METHOD(CachedTrackedMeasurementMustMatchItsIncomingReferenceAndGenerations) {
        constexpr uint64_t policy=11,continuity=21;
        auto strong=Pixels(false);auto first=MeasureWithBar(strong,1,{},policy,continuity);
        const auto firstReference=SubtitleBoxLookahead::AdvanceBarTrackingReference(first);
        auto weak=WeakBottomPixels();
        const auto second=MeasureWithBar(weak,2,firstReference,policy,continuity);
        Assert::IsTrue(second.barTrackingAuthority);
        Assert::IsTrue(SubtitleBoxLookahead::CanReuseMeasurement(second,Identity(2),640,360,
            policy,continuity,false,firstReference));
        Assert::IsFalse(SubtitleBoxLookahead::CanReuseMeasurement(second,Identity(2),640,360,
            policy+1,continuity,false,firstReference));
        Assert::IsFalse(SubtitleBoxLookahead::CanReuseMeasurement(second,Identity(2),640,360,
            policy,continuity,false,{}));
        const auto secondReference=SubtitleBoxLookahead::AdvanceBarTrackingReference(second);
        const auto third=MeasureWithBar(weak,3,secondReference,policy,continuity);
        Assert::IsTrue(third.barTrackingAuthority);
        Assert::IsFalse(SubtitleBoxLookahead::CanReuseMeasurement(third,Identity(3),640,360,
            policy,continuity,false,firstReference),
            L"a cached frame cannot restore proof whose immediate predecessor was discarded");
    }
    TEST_METHOD(CachedMeasurementMissMustNotSurviveNewIncomingTrackingReference) {
        constexpr uint64_t policy=11,continuity=21;
        auto strong=Pixels(false);auto first=MeasureWithBar(strong,1,{},policy,continuity);
        const auto newlyAvailableReference=SubtitleBoxLookahead::AdvanceBarTrackingReference(first);
        auto weak=WeakBottomPixels();
        const auto oldAttempt=MeasureWithBar(weak,2,{},policy,continuity);
        const auto freshAttempt=MeasureWithBar(weak,2,newlyAvailableReference,policy,continuity);
        Assert::IsTrue(freshAttempt.barTrackingAuthority,
            L"the pixels can be validated when the newly available predecessor is supplied");
        Assert::IsFalse(SubtitleBoxLookahead::CanReuseMeasurement(oldAttempt,Identity(2),640,360,
            policy,continuity,false,newlyAvailableReference),
            L"a cached miss measured without that predecessor must be rescanned");
        const auto wrongPolicy=MeasureWithBar(weak,2,newlyAvailableReference,policy+1,continuity);
        const auto wrongContinuity=MeasureWithBar(weak,2,newlyAvailableReference,policy,continuity+1);
        Assert::IsFalse(wrongPolicy.barTrackingAuthority);
        Assert::IsFalse(wrongContinuity.barTrackingAuthority);
    }
    TEST_METHOD(RepeatedPreviewReuseRejectsChangedSourceAndContext) {
        auto strong=Pixels(false);SubtitleBoxPresentation tracker;
        auto original=Resolve({MeasureWithBar(strong,1,{},7,8)});
        original.newScanMs=3.0;original.newScanFrames=1;
        tracker.Consume(original);
        SubtitleBoxPreview repeated;
        Assert::IsTrue(tracker.ReusePreviewForRepeatedSourceFrame(Identity(1),640,360,false,
            7,8,repeated));
        Assert::AreEqual(0.0,repeated.newScanMs);Assert::AreEqual(0u,repeated.newScanFrames);
        Assert::IsFalse(tracker.ReusePreviewForRepeatedSourceFrame(Identity(2),640,360,false,
            7,8,repeated),L"a different accepted source frame is never treated as cadence reuse");
        Assert::IsFalse(tracker.ReusePreviewForRepeatedSourceFrame(Identity(1),1280,720,false,
            7,8,repeated));
        Assert::IsFalse(tracker.ReusePreviewForRepeatedSourceFrame(Identity(1),640,360,true,
            7,8,repeated));
        Assert::IsFalse(tracker.ReusePreviewForRepeatedSourceFrame(Identity(1),640,360,false,
            9,8,repeated));
        Assert::IsFalse(tracker.ReusePreviewForRepeatedSourceFrame(Identity(1),640,360,false,
            7,9,repeated));
    }
    TEST_METHOD(StrongAspectChangeRejectsOldTrackedPlaneAndAcquiresNewCueGeometry) {
        auto firstPixels=Pixels();Text(firstPixels,240,310,12);
        const auto first=Measure(firstPixels,1);SubtitleBoxPresentation tracker;
        const auto old=tracker.Consume(Resolve({first}));Assert::IsTrue(old.detected);
        auto changed=Pixels();Fill(changed,0,0,640,360,64);Fill(changed,0,60,640,300,300);
        Text(changed,240,294,12);
        const auto current=MeasureWithBar(changed,2,tracker.BarTrackingReferenceFor(Identity(2),640,360));
        Assert::IsTrue(current.barAuthority);
        Assert::IsFalse(current.barTrackingAuthority);
        Assert::AreEqual(60,current.pictureTop);Assert::AreEqual(300,current.pictureBottom);
        const auto next=MeasureWithBar(changed,3,SubtitleBoxLookahead::AdvanceBarTrackingReference(current));
        const auto result=tracker.Consume(Resolve({current,next}));
        Assert::IsTrue(result.detected);Assert::AreNotEqual(old.cue,result.cue);
        Assert::AreEqual(300,tracker.BarTrackingReferenceFor(Identity(3),640,360).pictureBottom);
    }
    TEST_METHOD(OneFailedPlaneValidationBreaksTheLowerReferenceChain) {
        auto strong=Pixels(),weak=WeakBottomPixels();SubtitleBoxPresentation tracker;
        tracker.Consume(Resolve({Measure(strong,1)}));
        const auto current=MeasureWithBar(weak,2,tracker.BarTrackingReferenceFor(Identity(2),640,360));
        const auto next=MeasureWithBar(weak,3,SubtitleBoxLookahead::AdvanceBarTrackingReference(current));
        Assert::IsTrue(tracker.Consume(Resolve({current,next})).detected);
        auto absent=WeakBottomPixels(false);Fill(absent,0,300,640,360,64);
        const auto failed=MeasureWithBar(absent,3,tracker.BarTrackingReferenceFor(Identity(3),640,360));
        Assert::IsFalse(failed.barEvidence.bottomRevalidatedAtReference);
        Assert::IsFalse(tracker.Consume(Resolve({failed})).detected);
        const auto prior=tracker.BarTrackingReferenceFor(Identity(4),640,360);
        Assert::IsTrue(prior.valid,L"unaffected strong top edge remains usable");
        Assert::AreEqual(360,prior.pictureBottom,L"lost bottom history must not survive through the top edge");
        const auto returned=MeasureWithBar(weak,4,prior);
        Assert::IsFalse(returned.barEvidence.bottomRevalidatedAtReference || returned.text.detected);
        const auto reacquired=MeasureWithBar(strong,5,SubtitleBoxLookahead::AdvanceBarTrackingReference(returned));
        Assert::IsTrue(reacquired.barAuthority);Assert::AreEqual(315,reacquired.pictureBottom);
    }
    TEST_METHOD(SubtitleBarsUhdSamplingWorkIsBounded) {
        const int w=3840,h=2160;std::vector<uint8_t> pixels(size_t(w)*h*4,255);
        for(int y=0;y<h;++y)for(int x=0;x<w;++x) {
            auto* pixel=&pixels[(size_t(y)*w+x)*4];
            pixel[0]=pixel[1]=pixel[2]=uint8_t(y>=276&&y<1884?100:0);
        }
        const auto evidence=ExtractSubtitleBarEvidence(RgbSource(pixels,w,h));
        Assert::IsTrue(evidence.available);Assert::AreEqual(276,evidence.top);
        Assert::AreEqual(1884,evidence.bottom);Assert::IsTrue(evidence.samples<50000);
    }
    TEST_METHOD(FuturePictureCompanionRequiresCurrentOpaqueBacking) {
        auto current=LowerOnlyCue(1),next=Cue(2,true),last=Cue(3,true);
        current.pictureBottom=next.pictureBottom=last.pictureBottom=336;
        current.text.anchor=current.text.lineBounds[0];
        next.text.anchor=last.text.anchor=current.text.anchor;
        next.text.sourcePanel=last.text.sourcePanel={190,310,450,336};
        const auto rejected=Resolve({current,next,last});
        Assert::AreEqual(1,rejected.text.lineCount,
            L"future black-card evidence cannot create backing on the current frame");
        Assert::IsFalse(rejected.text.sourcePanel.Valid());
        current.text.sourcePanel={190,310,450,336};
        const auto accepted=Resolve({current,next,last});
        Assert::AreEqual(2,accepted.text.lineCount);
        Assert::AreEqual(190,accepted.text.sourcePanel.left);
        Assert::AreEqual(310,accepted.text.sourcePanel.top);
    }
    TEST_METHOD(FirstDisplayedFrameIncludesFutureCompanionWithoutChangingCurrentIdentity) {
        SubtitleBoxPresentation tracker;
        const auto preview=Resolve({Cue(1),Cue(2,true),Cue(3,true)});
        const auto result=tracker.Consume(preview);
        Assert::IsTrue(result.detected);Assert::AreEqual(2,result.lineCount);
        Assert::AreEqual(352,result.bounds.bottom);Assert::AreEqual(uint64_t(1),preview.current.identity.acceptedSequence);
        Assert::AreEqual(3u,preview.matchingFrames);
    }
    TEST_METHOD(ThreeVerifiedOpaqueNearBarRowsUseDetectorAdmissionAtEitherPictureEdge) {
        for(bool top:{false,true}) {
            const auto preview=Resolve({NearCardThreeRows(1,top),NearCardThreeRows(2,top),
                NearCardThreeRows(3,top),NearCardThreeRows(4,top)});
            Assert::AreEqual(top?0:2,SubtitleBoxLookahead::BarAnchorLine(preview.current));
            Assert::IsTrue(preview.currentLinesConfirmed);Assert::AreEqual(3,preview.text.lineCount);
            SubtitleBoxPresentation tracker;
            Assert::IsTrue(tracker.Consume(preview).detected);
            // Eligibility remains detector-owned even when scenery merges with
            // the card and its finite cleanup/capture rectangle is unavailable.
            auto ambiguous=NearCardThreeRows(10,top);ambiguous.text.sourcePanel={};ambiguous.text.capturePanel={};
            Assert::AreEqual(top?0:2,SubtitleBoxLookahead::BarAnchorLine(ambiguous));
            for(int rejected=0;rejected<3;++rejected) {
                auto a=NearCardThreeRows(1,top),b=NearCardThreeRows(2,top),
                    c=NearCardThreeRows(3,top),d=NearCardThreeRows(4,top);
                for(auto* o:{&a,&b,&c,&d}) {
                    if(rejected==0)o->text.nearBarEligible=false;
                    if(rejected==1)o->text.nearBarEligibilityMeasured=false;
                    if(rejected==2)o->nearBarDistance=0;
                }
                Assert::IsFalse(Resolve({a,b,c,d}).text.detected,
                    L"cleanup rectangles alone cannot authorize a near-bar crowded cue");
            }
        }
    }
    TEST_METHOD(CrowdedThirdRowCannotPoisonTwoStableBarAnchoredRows) {
        auto crowded=[](uint64_t sequence,int sceneShift) {
            SubtitleBoxObservation o=Cue(sequence,true);
            o.pictureBottom=340;o.text.lineCount=3;
            o.text.lineBounds[2]={280+sceneShift,280,360+sceneShift,296};
            o.text.linePanels[0]={190,310,450,340};
            o.text.linePanels[2]={270+sceneShift,270,370+sceneShift,340};
            o.text.sourcePanel={190,270,450,340};
            o.text.lineSignatures[2].fill(0x77);
            auto ink=std::make_shared<SubtitleInkSnapshot>(*o.ink);
            for(int y=280;y<296;++y)for(int x=280+sceneShift;x<360+sceneShift;++x)
                if((x-(280+sceneShift))%8<4) {
                    const size_t p=size_t(y)*640+x;
                    const uint64_t bit=uint64_t{1}<<(p%64);
                    ink->rawInk[p/64]|=bit;ink->ownedInk[p/64]|=bit;
                }
            o.ink=ink;
            return o;
        };
        const auto steady=Resolve({crowded(10,0),crowded(11,0),crowded(12,0),crowded(13,0)});
        Assert::IsTrue(steady.currentLinesConfirmed);
        Assert::AreEqual(3,steady.text.lineCount,L"a stable genuine third row remains eligible");
        const auto preview=Resolve({crowded(1,0),crowded(2,0),crowded(3,0),crowded(4,3)});
        Assert::AreEqual(4u,preview.matchingFrames);
        Assert::IsTrue(preview.currentLinesConfirmed);
        Assert::AreEqual(2,preview.text.lineCount);
        Assert::AreEqual(310,preview.text.sourcePanel.top,
            L"rejected scene row must not survive in source-card cleanup");
        Assert::AreEqual(318,preview.text.bounds.top);
        Assert::AreEqual(348,preview.text.bounds.bottom);
    }
    TEST_METHOD(TranslucentBackingTopEdgeIsAuxiliaryEvidenceOnly) {
        auto blank=Pixels();
        SubtitleBoxDetector scanner;
        Assert::IsFalse(scanner.Analyze(Source(blank),45,315,1,1).detected);
        auto backed=blank;
        Fill(backed,150,280,500,315,190);
        Text(backed,175,307,22);Text(backed,240,336,12);
        scanner.Reset();
        const auto result=scanner.Analyze(Source(backed),45,315,2,1);
        Assert::IsTrue(result.detected);
        bool found=false;
        for(int line=0;line<result.lineCount;++line)
            if(result.panelTopEdges[line].Valid() &&
                std::abs(result.panelTopEdges[line].y-280)<=2 &&
                result.panelTopEdges[line].supportBasisPoints>=9000)found=true;
        Assert::IsTrue(found,L"detector-owned line has broad backing edge on sampled grid");
        auto narrow=blank;
        Fill(narrow,220,280,250,315,190);
        Text(narrow,175,307,22);Text(narrow,240,336,12);
        scanner.Reset();
        const auto narrowResult=scanner.Analyze(Source(narrow),45,315,3,1);
        Assert::IsTrue(narrowResult.detected);
        for(int line=0;line<narrowResult.lineCount;++line)
            Assert::IsFalse(narrowResult.panelTopEdges[line].Valid(),
                L"a narrow picture edge cannot masquerade as broad subtitle backing");
    }
    TEST_METHOD(MeasuredOpaqueCardSupportsBorderlineCrowdedRowWithoutLegacyContrastEdge) {
        auto crowded=[](uint64_t sequence,int lostEvery,bool measuredCard=true) {
            auto o=NearCardThreeRows(sequence,false);
            // The top row is farthest from the bottom-card anchor.
            auto ink=std::make_shared<SubtitleInkSnapshot>(*o.ink);
            unsigned ordinal=0;const auto& row=o.text.lineBounds[0];
            for(int y=row.top;y<row.bottom;++y)for(int x=row.left;x<row.right;++x)
                if(ink->Get(x,y,true) && lostEvery && (++ordinal%lostEvery)==0) {
                    const size_t p=size_t(y)*ink->width+x;
                    ink->rawInk[p/64]&=~(uint64_t(1)<<(p%64));
                }
            o.ink=ink;
            if(!measuredCard) {
                o.text.capturePanel={};o.text.lineCapturePanels={};
                o.text.panelTopEdges[0]={260,200,440,10000};
            }
            return o;
        };
        const auto backed=Resolve({crowded(1,0),crowded(2,0),crowded(3,0),crowded(4,13)});
        Assert::AreEqual(3,backed.text.lineCount,
            L"a stable measured opaque card supports 90% fixed current/future glyph coverage");
        const auto cardGone=Resolve({crowded(1,0,false),crowded(2,0,false),
            crowded(3,0,false),crowded(4,13,false)});
        Assert::AreEqual(2,cardGone.text.lineCount,
            L"legacy contrast edges cannot replace an empty measured opaque interior");
        const auto glyphsGone=Resolve({crowded(1,0),crowded(2,0),crowded(3,0),crowded(4,4)});
        Assert::IsTrue(glyphsGone.text.lineCount<3,L"black card alone cannot preserve missing glyphs");
    }
    TEST_METHOD(StablePanelCanResolveBorderlineCrowdedRowButNotMissingGlyphs) {
        auto crowded=[](uint64_t sequence,bool panel,int lostEvery) {
            auto o=Cue(sequence,true);o.pictureBottom=340;o.text.lineCount=3;
            const SubtitleBoxRect pictureRow={280,280,360,296};
            o.text.lineBounds[2]=pictureRow;o.text.lineSignatures[2].fill(0x77);
            auto ink=std::make_shared<SubtitleInkSnapshot>(*o.ink);
            unsigned ordinal=0;
            for(int y=pictureRow.top;y<pictureRow.bottom;++y)
                for(int x=pictureRow.left;x<pictureRow.right;++x)
                    if((x-pictureRow.left)%8<4) {
                        const size_t p=size_t(y)*640+x;
                        const uint64_t bit=uint64_t{1}<<(p%64);
                        if(!lostEvery || (++ordinal%lostEvery)!=0)
                            ink->rawInk[p/64]|=bit;
                        ink->ownedInk[p/64]|=bit;
                    }
            o.ink=ink;
            if(panel)o.text.panelTopEdges[2]={270,280,360,8000};
            return o;
        };
        const auto noPanel=Resolve({crowded(1,false,0),crowded(2,false,0),
            crowded(3,false,0),crowded(4,false,13)});
        Assert::AreEqual(2,noPanel.text.lineCount,
            L"borderline picture ink alone is insufficient for the farthest row");
        const auto backed=Resolve({crowded(1,true,0),crowded(2,true,0),
            crowded(3,true,0),crowded(4,true,13)});
        Assert::AreEqual(3,backed.text.lineCount,
            L"stable backing supports a row with independently persistent glyphs");
        const auto panelGone=Resolve({crowded(1,true,0),crowded(2,true,0),
            crowded(3,true,0),crowded(4,false,13)});
        Assert::AreEqual(2,panelGone.text.lineCount);
        const auto glyphsGone=Resolve({crowded(1,true,0),crowded(2,true,0),
            crowded(3,true,0),crowded(4,true,4)});
        Assert::AreEqual(2,glyphsGone.text.lineCount,
            L"stable backing cannot replace current/future glyph proof");
    }
    TEST_METHOD(FutureOnlyThirdRowNeedsCurrentAndFarthestFixedPixelProof) {
        auto withPictureRow=[](uint64_t sequence,int shift,bool grouped) {
            SubtitleBoxObservation o=Cue(sequence,true);o.pictureBottom=340;
            auto ink=std::make_shared<SubtitleInkSnapshot>(*o.ink);
            const SubtitleBoxRect row={280+shift,280,360+shift,296};
            o.text.sourcePanel={190,270,450,340}; // Current opaque backing is independently verified.
            for(int y=row.top;y<row.bottom;++y)for(int x=row.left;x<row.right;++x)
                if((x-row.left)%8<4) {
                    const size_t p=size_t(y)*640+x;const uint64_t bit=uint64_t{1}<<(p%64);
                    ink->rawInk[p/64]|=bit;
                    if(grouped)ink->ownedInk[p/64]|=bit;
                }
            o.ink=ink;
            if(grouped) {
                o.text.lineCount=3;o.text.lineBounds[2]=row;
                o.text.lineSignatures[2].fill(0x77);
                o.text.bounds.top=(std::min)(o.text.bounds.top,row.top);
            }
            return o;
        };
        const auto transient=Resolve({withPictureRow(1,0,false),withPictureRow(2,0,true),
            withPictureRow(3,0,true),withPictureRow(4,3,true)});
        Assert::AreEqual(2,transient.text.lineCount);
        Assert::AreEqual(314,transient.text.bounds.top,
            L"future duplicate grouping cannot bloat the current two-line bounds");
        const auto currentInk=Resolve({withPictureRow(10,0,false),withPictureRow(11,0,true),
            withPictureRow(12,0,true),withPictureRow(13,0,true)});
        Assert::AreEqual(3,currentInk.text.lineCount,
            L"a genuine third row already present in current pixels may be added with full-window proof");
        Assert::AreEqual(280,currentInk.text.bounds.top);
    }
    TEST_METHOD(BlankCurrentFrameCannotBorrowFutureCue) {
        auto blank=Cue(1);blank.text={};blank.ink.reset();SubtitleBoxPresentation tracker;
        Assert::IsFalse(tracker.Consume(Resolve({blank,Cue(2),Cue(3)})).detected);
    }
    TEST_METHOD(OneFrameFlashIsRejectedButLastFrameOfEstablishedCueRemains) {
        auto blank=Cue(2);blank.text={};blank.ink.reset();SubtitleBoxPresentation tracker;
        Assert::IsFalse(tracker.Consume(Resolve({Cue(1),blank})).detected);
        tracker.Reset();Assert::IsTrue(tracker.Consume(Resolve({Cue(1),Cue(2)})).detected);
        blank.identity=Identity(3);
        Assert::IsTrue(tracker.Consume(Resolve({Cue(2),blank})).detected);
        Assert::IsFalse(tracker.Consume(Resolve({blank,Cue(4)})).detected);
    }
    TEST_METHOD(ChangedUpperLineCannotBorrowUnchangedLowerLine) {
        auto first=Cue(1,true),next=Cue(2,true);
        next.text.lineSignatures[0].fill(0xAA);
        Assert::AreEqual(1u,Resolve({first,next}).matchingFrames);
        SubtitleBoxPresentation tracker;Assert::IsFalse(tracker.Consume(Resolve({first,next})).detected);
    }
    TEST_METHOD(AnchorOrderCanChangeWhenSecondLineAppears) {
        auto second=Cue(2,true);
        std::swap(second.text.lineBounds[0],second.text.lineBounds[1]);
        std::swap(second.text.lineSignatures[0],second.text.lineSignatures[1]);
        Assert::AreEqual(2u,Resolve({Cue(1),second}).matchingFrames);
    }
    TEST_METHOD(OneFutureCompanionCannotEnlargePersistentBarCue) {
        const auto transient=Resolve({Cue(1),Cue(2,true),Cue(3),Cue(4)});
        Assert::AreEqual(1,transient.text.lineCount);Assert::AreEqual(336,transient.text.bounds.bottom);
        const auto confirmed=Resolve({Cue(1),Cue(2,true),Cue(3,true),Cue(4)});
        Assert::AreEqual(2,confirmed.text.lineCount);Assert::AreEqual(352,confirmed.text.bounds.bottom);
    }
    TEST_METHOD(UnconfirmedCurrentCompanionCannotAcquireOrEnlargeCue) {
        const auto transient=Resolve({Cue(1,true),Cue(2),Cue(3)});
        Assert::IsFalse(transient.currentLinesConfirmed);
        SubtitleBoxPresentation tracker;
        Assert::IsFalse(tracker.Consume(transient).detected);
        Assert::IsTrue(tracker.Consume(Resolve({Cue(2),Cue(3)})).detected);
        const auto result=tracker.Consume(Resolve({Cue(3,true),Cue(4),Cue(5)}));
        Assert::IsTrue(result.detected);Assert::AreEqual(1,result.lineCount);Assert::AreEqual(336,result.bounds.bottom);
        auto otherTransient=Cue(4,true);otherTransient.text.lineSignatures[1].fill(0xAA);
        const auto another=tracker.Consume(Resolve({otherTransient,Cue(5),Cue(6)}));
        Assert::IsTrue(another.detected);Assert::AreEqual(1,another.lineCount);Assert::AreEqual(result.cue,another.cue);
        const auto clear=tracker.Consume(Resolve({Cue(5),Cue(6)}));
        Assert::IsTrue(clear.detected);Assert::AreEqual(result.cue,clear.cue);
    }
    TEST_METHOD(GeometryFullRasterSequenceAndGenerationChangesBreakProof) {
        for(int kind=0;kind<8;++kind) {
            auto next=Cue(2);
            if(kind==0)next.pictureTop=43;
            if(kind==1)next.barAuthority=false;
            if(kind==2)next.identity.acceptedSequence=3;
            if(kind==3)next.identity.sourceFormatGeneration++;
            if(kind==4)next.identity.viewportGeneration++;
            if(kind==5)next.discontinuity=true;
            if(kind==6)next.identity.transportGeneration++;
            if(kind==7)next.identity.rendererGeneration++;
            Assert::AreEqual(1u,Resolve({Cue(1),next,Cue(3)}).matchingFrames);
        }
    }
    TEST_METHOD(ProofCannotCrossBlankThenResumeSameCue) {
        auto blank=Cue(2);blank.text={};blank.ink.reset();
        Assert::AreEqual(1u,Resolve({Cue(1),blank,Cue(3)}).matchingFrames);
    }
    TEST_METHOD(ExactIdentityPolicyAndContinuityAreRequiredAtConsumption) {
        const auto preview=Resolve({Cue(1),Cue(2)});
        Assert::IsTrue(SubtitleBoxLookahead::IsCurrent(preview,Identity(1),7,8));
        for(int kind=0;kind<7;++kind) {
            auto identity=Identity(1);
            if(kind==0)identity.transportGeneration++;if(kind==1)identity.acceptedSequence++;
            if(kind==2)identity.sourceFrameNumber++;if(kind==3)identity.captureTimestamp++;
            if(kind==4)identity.sourceFormatGeneration++;if(kind==5)identity.viewportGeneration++;
            if(kind==6)identity.rendererGeneration++;
            Assert::IsFalse(SubtitleBoxLookahead::IsCurrent(preview,identity,7,8));
        }
        Assert::IsFalse(SubtitleBoxLookahead::IsCurrent(preview,Identity(1),9,8));
        Assert::IsFalse(SubtitleBoxLookahead::IsCurrent(preview,Identity(1),7,9));
    }
    TEST_METHOD(RepeatDoesNotAddConfirmationOrChangeAlreadyPresentedBounds) {
        SubtitleBoxPresentation tracker;
        const auto first=tracker.Consume(Resolve({Cue(1)}));
        const auto repeated=tracker.Consume(Resolve({Cue(1),Cue(2,true)}));
        Assert::AreEqual(first.bounds.bottom,repeated.bounds.bottom);
        Assert::AreEqual(first.observations,repeated.observations);
        Assert::AreEqual(first.cue,repeated.cue);
    }
    TEST_METHOD(PendingUnknownFutureDoesNotVetoOnsetOrBorrowProofThroughAGap) {
        for(int unknown=0;unknown<6;++unknown) {
            auto pending=Cue(2);pending.text={};
            if(unknown==0)pending.analyzed=false;
            if(unknown==1)pending.analysisRefresh=true;
            if(unknown==2)pending.pendingRefresh=true;
            if(unknown==3)pending.text.workLimit=true;
            if(unknown==4)pending.discontinuity=true;
            if(unknown==5)pending.identity.transportGeneration++;
            const auto preview=Resolve({Cue(1),pending,Cue(3)});
            Assert::IsTrue(preview.available);Assert::IsFalse(preview.futureAvailable);
            Assert::AreEqual(0u,preview.followingCount);Assert::AreEqual(1u,preview.matchingFrames);
            SubtitleBoxPresentation tracker;
            Assert::IsTrue(tracker.Consume(preview).detected);
        }
        auto blank=Cue(2);blank.text={};
        const auto knownAbsent=Resolve({Cue(1),blank});
        Assert::IsTrue(knownAbsent.futureAvailable);
        SubtitleBoxPresentation tracker;
        Assert::IsFalse(tracker.Consume(knownAbsent).detected,
            L"an independently measured blank frame retains onset rejection");
    }
    TEST_METHOD(ZeroFutureFramesUsesImmediateCurrentDetection) {
        SubtitleBoxPresentation tracker;const auto result=tracker.Consume(Resolve({Cue(1)}));
        Assert::IsTrue(result.detected);Assert::AreEqual(1u,result.observations);
    }
    TEST_METHOD(DriftingSegmentationBoundsCannotMoveUnchangedGlyphPixels) {
        SubtitleBoxPresentation tracker;SubtitleBoxResult acquired;
        for(int shift=0;shift<20;++shift) {
            auto cue=Cue(shift+1);cue.text.bounds.left+=shift;cue.text.bounds.right+=shift;
            cue.text.lineBounds[0].left+=shift;cue.text.lineBounds[0].right+=shift;
            const auto result=tracker.Consume(Resolve({cue}));
            if(!shift)acquired=result;
            Assert::IsTrue(result.detected);Assert::AreEqual(acquired.cue,result.cue);
            Assert::IsTrue(SubtitleBoxLookahead::SameLine(acquired.bounds,result.bounds,0));
        }
    }
    TEST_METHOD(SlowDriftCannotAccumulateAnUnboundedCueBox) {
        SubtitleBoxPresentation tracker;uint64_t firstCue=0,lastCue=0;
        for(int shift=0;shift<20;++shift) {
            auto cue=Cue(shift+1);cue.text.bounds.left+=shift;cue.text.bounds.right+=shift;
            cue.text.lineBounds[0].left+=shift;cue.text.lineBounds[0].right+=shift;
            auto shifted=std::make_shared<SubtitleInkSnapshot>(*cue.ink);
            std::fill(shifted->rawInk.begin(),shifted->rawInk.end(),0);
            std::fill(shifted->ownedInk.begin(),shifted->ownedInk.end(),0);
            for(int y=0;y<shifted->height;++y)for(int x=shift;x<shifted->width;++x) {
                const size_t pixel=size_t(y)*shifted->width+x;
                if(cue.ink->Get(x-shift,y))shifted->rawInk[pixel/64]|=uint64_t{1}<<(pixel%64);
                if(cue.ink->Get(x-shift,y,true))shifted->ownedInk[pixel/64]|=uint64_t{1}<<(pixel%64);
            }
            cue.ink=shifted;
            const auto result=tracker.Consume(Resolve({cue}));
            if(!shift)firstCue=result.cue;lastCue=result.cue;
            Assert::AreEqual(248,result.bounds.right-result.bounds.left);
        }
        Assert::IsTrue(firstCue!=lastCue);
    }
    TEST_METHOD(FrozenBoundsMustContainCurrentGlyphsEvenWithinIdentityTolerance) {
        SubtitleBoxPresentation tracker;auto cue=Cue(1);cue.height=2160;
        cue.text.bounds=cue.text.lineBounds[0];
        const auto first=tracker.Consume(Resolve({cue}));
        cue.identity=Identity(2);cue.text.lineBounds[0].left+=4;cue.text.lineBounds[0].right+=4;
        cue.text.bounds=cue.text.lineBounds[0];
        const auto shifted=tracker.Consume(Resolve({cue}));
        Assert::IsTrue(shifted.cue!=first.cue);Assert::IsTrue(shifted.bounds.right>=cue.text.lineBounds[0].right);
    }
    TEST_METHOD(UnconfirmedCompanionCannotHideEscapeOfAnEstablishedLine) {
        SubtitleBoxPresentation tracker;auto first=Cue(1);first.height=2160;
        first.text.bounds=first.text.lineBounds[0];
        Assert::IsTrue(tracker.Consume(Resolve({first})).detected);
        auto shifted=Cue(2,true);shifted.height=2160;
        shifted.text.lineBounds[0].left+=4;shifted.text.lineBounds[0].right+=4;
        auto future=Cue(3);future.height=2160;future.text.lineBounds[0]=shifted.text.lineBounds[0];
        const auto result=tracker.Consume(Resolve({shifted,future}));
        Assert::IsFalse(result.detected,L"cannot retain old box after known glyphs escape it");
    }
    TEST_METHOD(RealPixelsRecoverContaminatedBarsAndBothBoundaryCrossingLines) {
        auto pixels=Pixels();Text(pixels,175,307,22);Text(pixels,240,336,12);
        const auto first=Measure(pixels,1),second=Measure(pixels,2);
        Assert::IsTrue(first.barAuthority);Assert::IsTrue(first.text.detected);Assert::AreEqual(2,first.text.lineCount);
        SubtitleBoxPresentation tracker;const auto result=tracker.Consume(Resolve({first,second}));
        Assert::IsTrue(result.detected);Assert::IsTrue(result.bounds.top<=307);Assert::IsTrue(result.bounds.bottom>=350);
        auto expanded=Pixels(true);Text(expanded,175,307,22);Text(expanded,240,336,12);
        const auto full=Measure(expanded,3);
        Assert::IsFalse(full.barAuthority);Assert::IsFalse(tracker.Consume(Resolve({full})).detected);
    }
    TEST_METHOD(RealPixelsDetectEqualBoundsChangedTextDespiteUnchangedCompanion) {
        auto first=Pixels(),second=Pixels();
        Text(first,175,307,22);Text(first,240,336,12);
        Text(second,175,307,22,true);Text(second,240,336,12);
        const auto a=Measure(first,1),b=Measure(second,2);
        Assert::IsTrue(a.barAuthority,L"original cue has fresh bars");
        Assert::IsTrue(b.barAuthority,L"changed cue has fresh bars");
        Assert::IsTrue(a.text.detected,L"original cue detected");
        Assert::IsTrue(b.text.detected,L"changed cue detected");
        Assert::AreEqual(2,a.text.lineCount,L"original cue lines");
        Assert::AreEqual(2,b.text.lineCount,L"changed cue lines");
        Assert::IsFalse(SubtitleBoxLookahead::SameCue(a,b));
        Assert::AreEqual(1u,Resolve({a,b}).matchingFrames);
    }
    TEST_METHOD(RealPixelsAspectChangesUseTheCurrentBoundaryInBothDirections) {
        auto narrow=Pixels();Fill(narrow,0,0,640,360,64);Fill(narrow,0,60,640,300,300);
        Text(narrow,200,300,18);
        auto wide=Pixels();Text(wide,200,300,18);
        const auto n1=Measure(narrow,1),n2=Measure(narrow,2);
        Assert::IsTrue(n1.barAuthority&&n1.text.detected);
        SubtitleBoxPresentation tracker;const auto first=tracker.Consume(Resolve({n1,n2}));
        Assert::IsTrue(first.detected);
        const auto w3=Measure(wide,3),w4=Measure(wide,4);
        Assert::IsTrue(w3.barAuthority);Assert::IsFalse(w3.text.detected);
        Assert::IsFalse(tracker.Consume(Resolve({w3,w4})).detected);
        const auto n5=Measure(narrow,5),n6=Measure(narrow,6);
        const auto reacquired=tracker.Consume(Resolve({n5,n6}));
        Assert::IsTrue(reacquired.detected);Assert::IsTrue(first.cue!=reacquired.cue);
        Assert::AreEqual(0u,Resolve({w4,n5,n6}).matchingFrames);
        auto stableNarrow=Pixels();Fill(stableNarrow,0,0,640,360,64);Fill(stableNarrow,0,60,640,300,300);
        auto stableWide=Pixels();Text(stableNarrow,200,336,18);Text(stableWide,200,336,18);
        const auto sw=Measure(stableWide,10),sn=Measure(stableNarrow,11);
        const std::wstring geometry = L"wide="+std::to_wstring(sw.pictureTop)+L","+
            std::to_wstring(sw.pictureBottom)+L" detected="+std::to_wstring(sw.text.detected)+
            L" narrow="+std::to_wstring(sn.pictureTop)+L","+std::to_wstring(sn.pictureBottom)+
            L" detected="+std::to_wstring(sn.text.detected);
        Logger::WriteMessage(geometry.c_str());
        Assert::IsTrue(sw.barAuthority,L"wide lower-bar cue authority");
        Assert::IsTrue(sn.barAuthority,L"narrow lower-bar cue authority");
        Assert::IsTrue(sw.text.detected,L"wide lower-bar cue detected");
        Assert::IsTrue(sn.text.detected,L"narrow lower-bar cue detected");
        Assert::AreEqual(1u,Resolve({sw,sn}).matchingFrames);
    }
    TEST_METHOD(InspectionNominationSurvivesPresentationHoldExpiryWithoutBecomingAuthority) {
        for(auto format:{AnalysisLumaFormat::P010,AnalysisLumaFormat::P210,AnalysisLumaFormat::DecodedDolbyVision422}) {
            NativeBarCueFixture f(format);f.base={0,392,3840,1776,3840,2160,0.0,ActivePictureBounds::BarAxes::TOP_BOTTOM};
            f.AddRoundedLipAndHollowGlyphs();
            for(int y=384;y<1776;++y)for(int x=0;x<3840;++x)f.pixels[size_t(y)*3840+x]=f.Word(64);
            for(int x0:{864,2592}) {
                for(int y=384;y<392;++y)for(int x=x0;x<x0+384;++x)f.pixels[size_t(y)*3840+x]=f.Word(300);
                for(int y=1768;y<1776;++y)for(int x=x0;x<x0+384;++x)f.pixels[size_t(y)*3840+x]=f.Word(300);
            }
            f.acquired.current.identity.analysisDomainKey=55;
            const auto source=f.Native();auto identity=f.acquired.current.identity;
            AlphaSourceCrop::VerticalBarPresentationState presentation;
            presentation.action=AlphaSourceCrop::VerticalBarPresentationAction::TRANSLATE;
            presentation.translationPixels=290;presentation.lastDetectionTick=1000;presentation.sourceSequence=1;
            Assert::IsFalse(AlphaSourceCrop::CanRetainVerticalBarPresentationAcrossAuthorityGap(presentation,2,2,4001,2000,2));
            Assert::AreEqual(0,RecoverSubtitleInspectionBars(source,f.base,2,ActivePictureClassification::PROVISIONAL,true,false).rasterWidth,
                L"Exact two-edge inspection recovery cannot reprove this old plane.");
            SubtitleBoxObservation key;key.identity=identity;key.width=3840;key.height=2160;
            key.policyGeneration=7;key.continuityGeneration=9;key.nearBarDistance=20;
            key.sharedPicture.required=true;key.sharedPicture.identity=identity;
            SubtitleMeasurementSampler sampler;const auto unavailable=sampler.Measure(source,key,{},24);
            Assert::IsFalse(unavailable.text.detected);
            key.sharedPicture.inspectionCandidate=NominateSubtitleInspectionCandidate(source,f.base,2,
                identity.sourceFormatGeneration,ActivePictureAuthorityOrigin::NATIVE,ActivePictureClassification::BAR_CROP_TRUSTED,
                1,identity,7,9,true,false);
            Assert::IsTrue(key.sharedPicture.inspectionCandidate.valid);
            Assert::IsFalse(key.sharedPicture.AvailableFor(identity,3840,2160));
            auto cold=unavailable;Assert::IsFalse(SubtitleBoxLookahead::RebindIndependentPicture(cold,key.sharedPicture));
            Assert::IsFalse(SubtitleMeasurementWorker::SameKey(unavailable,key));
            SubtitleBoxPresentation tracker;SubtitlePaddingGuard padding;SubtitleCutPastePresentation compositor;
            SubtitleLayoutAnchor layout;SubtitlePaddingPolicy policy;policy.glyphRelative=true;
            SubtitleBoxRect firstDestination{};
            for(uint64_t i=0;i<12;++i) {
                key.identity=Identity(2+i);key.identity.transportGeneration=2;key.identity.analysisDomainKey=55;
                key.sharedPicture.identity=key.identity;
                const auto measured=sampler.Measure(source,key,{},24);
                Assert::IsTrue(measured.inspectionCandidateUsed && measured.text.detected && !measured.text.held);
                Assert::IsFalse(measured.independentBarAnalysis);
                Assert::IsFalse(measured.subtitleArProof.accepted);
                Assert::IsFalse(measured.sharedPicture.AvailableFor(key.identity,3840,2160));
                auto p=SubtitleBoxLookahead::Resolve(&measured,1,7,9);
                tracker.RefreshReferencePixels(p,source);const auto accepted=tracker.Consume(p,250,41.708);
                Assert::IsTrue(accepted.detected && !accepted.held);
                const auto safe=padding.Consume(accepted,p,{72,34,24},policy);
                const auto display=padding.DisplayBounds();
                auto move=compositor.Consume(accepted,p,safe,25,&display);
                move=ApplySubtitleTextReduction(FitSubtitleToVisiblePicture(move,{0,392,3840,1776},25),30,safe,true,false);
                move=layout.Consume(move,accepted,p,safe,25,false);
                Assert::IsTrue(move.valid);
                if(i==0)firstDestination=move.destination;
                else Assert::IsTrue(SubtitleCueContinuation::SameRect(firstDestination,move.destination));
                Assert::AreEqual(0,MeasureCurrentCaptionForPresentation(measured,accepted,key.identity,true,3840,2160).rasterWidth);
                auto noNomination=key.sharedPicture;noNomination.inspectionCandidate={};
                auto dependent=measured;Assert::IsFalse(SubtitleBoxLookahead::RebindIndependentPicture(dependent,noNomination));
            }
        }
    }
    TEST_METHOD(InspectionNominationRejectsChangedContextAndCannotAliasEmptyHintCache) {
        NativeBarCueFixture f;f.base.trustedBarAxes=ActivePictureBounds::BarAxes::TOP_BOTTOM;
        f.acquired.current.identity.analysisDomainKey=55;f.acquired.current.sharedPicture.identity=f.acquired.current.identity;
        const auto source=f.Native();const auto identity=f.acquired.current.identity;
        const auto candidate=NominateSubtitleInspectionCandidate(source,f.base,2,identity.sourceFormatGeneration,
            ActivePictureAuthorityOrigin::NATIVE,ActivePictureClassification::BAR_CROP_TRUSTED,1,identity,7,9,true,false);
        Assert::IsTrue(candidate.valid);
        for(int fault=0;fault<11;++fault) {
            auto changed=candidate;auto current=identity;int width=3840,height=2160;uint64_t policy=7,continuity=9;
            if(fault==0)++current.transportGeneration;
            if(fault==1)++current.sourceFormatGeneration;
            if(fault==2)++current.analysisDomainKey;
            if(fault==3)++current.viewportGeneration;
            if(fault==4)++current.rendererGeneration;
            if(fault==5)--width;
            if(fault==6)++policy;
            if(fault==7)++continuity;
            if(fault==8)++changed.originIdentity.acceptedSequence;
            if(fault==9)changed.nativeGeometryRevision=0;
            if(fault==10)changed.bounds.trustedBarAxes=ActivePictureBounds::BarAxes::TOP_BOTTOM;
            Assert::IsFalse(changed.AvailableFor(current,width,height,policy,continuity));
        }
        for(int fault=0;fault<7;++fault) {
            auto base=f.base;uint64_t generation=2,format=identity.sourceFormatGeneration,revision=1;
            auto origin=ActivePictureAuthorityOrigin::NATIVE;auto classification=ActivePictureClassification::BAR_CROP_TRUSTED;
            bool enabled=true,blocked=false;
            if(fault==0)++generation;
            if(fault==1)++format;
            if(fault==2)revision=0;
            if(fault==3)classification=ActivePictureClassification::FULL_RASTER_TRUSTED;
            if(fault==4)origin=ActivePictureAuthorityOrigin::REMEMBERED_EDGE_RETURN;
            if(fault==5)enabled=false;
            if(fault==6)blocked=true;
            Assert::IsFalse(NominateSubtitleInspectionCandidate(source,base,generation,format,origin,classification,
                revision,identity,7,9,enabled,blocked).valid);
        }
        auto a=f.acquired.current,b=a;a.sharedPicture.bounds={};b.sharedPicture.bounds={};
        a.pictureAuthorityUnavailableForMeasurement=b.pictureAuthorityUnavailableForMeasurement=true;
        b.sharedPicture.inspectionCandidate=candidate;
        Assert::IsFalse(SubtitleMeasurementWorker::SameKey(a,b));
        Assert::IsFalse(SubtitleBoxLookahead::RebindIndependentPicture(a,b.sharedPicture));
        a=b;Assert::IsTrue(SubtitleMeasurementWorker::SameKey(a,b));
        b.sharedPicture.inspectionCandidate.nativeGeometryRevision++;
        Assert::IsFalse(SubtitleMeasurementWorker::SameKey(a,b));
        Assert::IsFalse(SubtitleBoxLookahead::RebindIndependentPicture(a,b.sharedPicture));
        b=a;b.sharedPicture.inspectionCandidate.originIdentity.acceptedSequence++;
        Assert::IsFalse(SubtitleMeasurementWorker::SameKey(a,b));
        Assert::IsFalse(SubtitleBoxLookahead::RebindIndependentPicture(a,b.sharedPicture));
    }
    TEST_METHOD(NativeHeldCropBottomInspectionFindsCurrentCaption) {
        char* value=nullptr;size_t size=0;
        _dupenv_s(&value,&size,"VP_SUBTITLE_HELD_CROP_REPLAY_PATH");
        const std::string path=value?value:"";std::free(value);
        if(path.empty()) {Logger::WriteMessage(L"Held crop replay skipped: VP_SUBTITLE_HELD_CROP_REPLAY_PATH is absent.");return;}
        std::ifstream input(path,std::ios::binary);
        Assert::IsTrue(bool(input));
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(input)),{});
        AnalysisLumaSource source;source.data=bytes.data();source.dataBytes=bytes.size();
        source.width=3840;source.height=2160;source.rowBytes=source.chromaRowBytes=7680;
        source.format=AnalysisLumaFormat::DecodedDolbyVision422;
        source.encoding=VideoFrameEncoding::BGRA_8BIT;source.colorspace=ColorSpace::BT_2020;
        source.range=AnalysisLumaRange::Full;source.generation=1;
        Assert::IsTrue(source.IsValid());
        auto key=Cue(92851);key.width=source.width;key.height=source.height;
        key.identity.transportGeneration=1;key.identity.analysisDomainKey=1;key.nearBarDistance=20;
        key.policyGeneration=2;key.continuityGeneration=4;
        key.sharedPicture.required=true;key.sharedPicture.identity=key.identity;
        const ActivePictureBounds held{0,272,3840,1888,3840,2160,0.0,ActivePictureBounds::BarAxes::TOP_BOTTOM};
        auto& candidate=key.sharedPicture.inspectionCandidate;
        candidate=NominateSubtitleInspectionCandidate(source,held,1,key.identity.sourceFormatGeneration,
            ActivePictureAuthorityOrigin::NATIVE,ActivePictureClassification::BAR_CROP_TRUSTED,
            1,key.identity,key.policyGeneration,key.continuityGeneration,true,false);
        Assert::IsTrue(candidate.valid);
        candidate.discardedBottomOnly=true;
        SubtitleMeasurementSampler sampler;
        const auto result=sampler.Measure(source,key,{},24);
        const auto reason=std::string(result.text.diagnosticReason)+" / "+result.glyphLocalProofReason;
        Logger::WriteMessage(reason.c_str());
        Assert::IsTrue(result.text.detected && result.text.lineCount==1,
            std::wstring(reason.begin(),reason.end()).c_str());
        Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(result));
        Assert::IsTrue(result.inspectionCandidateUsed && result.glyphLocalBottom);
        Assert::IsTrue(result.glyphLocalVerifiedBounds.top>=held.bottom);
        Assert::IsFalse(result.subtitleArProof.accepted || result.sharedNativePhysicalSupport);
        auto preview=SubtitleBoxLookahead::Resolve(&result,1,key.policyGeneration,key.continuityGeneration);
        SubtitleBoxPresentation presentation;
        const auto accepted=presentation.Consume(preview,250,41.667);
        Assert::IsTrue(accepted.detected);
        SubtitleCutPastePresentation compositor;
        const auto relocated=compositor.Consume(accepted,preview,{},20);
        Assert::IsTrue(relocated.valid && relocated.destination.bottom<=held.bottom);
        auto next=key;
        ++next.identity.acceptedSequence;
        ++next.identity.sourceFrameNumber;
        ++next.identity.captureTimestamp;
        next.sharedPicture.identity=next.identity;
        sampler.TakeDetectorDiagnostics();
        const auto verifiedReuse=sampler.Measure(source,next,{},24);
        Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(verifiedReuse));
        Assert::IsTrue(SameAnalysisFrameIdentity(next.identity,verifiedReuse.glyphSupportIdentity));
        Assert::AreEqual(uint64_t(0),sampler.TakeDetectorDiagnostics().detectPasses);
        // The immediately preceding recorded input carries the same moving
        // picture but has no card. It cannot replay the cached subtitle.
        std::ifstream before(path.substr(0,path.size()-10)+"000040.bin",std::ios::binary);
        Assert::IsTrue(bool(before.read(reinterpret_cast<char*>(bytes.data()),bytes.size())));
        ++next.identity.acceptedSequence;
        next.sharedPicture.identity=next.identity;
        const auto absent=sampler.Measure(source,next,{},24);
        Assert::IsFalse(absent.text.detected || absent.text.held || absent.subtitleArProof.accepted);
    }

    TEST_METHOD(NativePausedInspectionCandidateFindsCurrentCaptionWithoutSharedAuthority) {
        char* value=nullptr;size_t size=0;_dupenv_s(&value,&size,"VP_SUBTITLE_PAUSED_REPLAY_PATH");
        const std::string path=value?value:"";std::free(value);
        if(path.empty()) {Logger::WriteMessage(L"Paused inspection replay skipped: VP_SUBTITLE_PAUSED_REPLAY_PATH is not set.");return;}
        std::ifstream input(path,std::ios::binary);
        Assert::IsTrue(bool(input),L"Explicit paused replay input must exist.");
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(input)),{});
        std::ifstream metadata(path.substr(0,path.size()-4)+".txt");
        int width=0,height=0,format=0,encoding=0,colorspace=0,top=0,bottom=0,script=0,range=0;
        size_t rowBytes=0,chromaRowBytes=0;
        metadata>>width>>height>>rowBytes>>chromaRowBytes>>format>>encoding>>colorspace>>top>>bottom>>script>>range;
        std::string version;ActivePictureFrameIdentity identity;
        uint64_t policy=0,continuity=0,duration=0;int nearBar=0,optimization=0,discontinuity=0,cadence=0,rgbAlignment=0;
        metadata>>version>>identity.transportGeneration>>identity.acceptedSequence>>identity.sourceFrameNumber>>
            identity.captureTimestamp>>identity.sourceFormatGeneration>>identity.viewportGeneration>>identity.rendererGeneration>>
            identity.analysisDomainKey>>policy>>continuity>>nearBar>>optimization>>duration>>discontinuity>>cadence>>rgbAlignment;
        Assert::IsTrue(bool(metadata));Assert::AreEqual(std::string("identity_v1"),version);
        AnalysisLumaSource source;source.data=bytes.data();source.dataBytes=bytes.size();
        source.width=width;source.height=height;source.rowBytes=rowBytes;source.chromaRowBytes=chromaRowBytes;
        source.format=AnalysisLumaFormat(format);source.encoding=VideoFrameEncoding(encoding);source.colorspace=ColorSpace(colorspace);
        source.range=AnalysisLumaRange(range);source.generation=identity.transportGeneration;source.rgbBitAlignment=uint8_t(rgbAlignment);
        Assert::IsTrue(source.IsValid());
        SubtitleBoxObservation key;key.identity=identity;key.width=width;key.height=height;
        key.policyGeneration=policy;key.continuityGeneration=continuity;key.nearBarDistance=nearBar;
        key.optimizationMode=optimization;key.scriptHint=SubtitleScriptHint(script);key.discontinuity=discontinuity!=0;
        key.sharedPicture.required=true;key.sharedPicture.identity=identity;
        SubtitleMeasurementSampler coldSampler;const auto cold=coldSampler.Measure(source,key,{},24);
        const ActivePictureBounds native{0,top,width,bottom,width,height,0.0,ActivePictureBounds::BarAxes::TOP_BOTTOM};
        auto candidateKey=key;
        candidateKey.sharedPicture.inspectionCandidate=NominateSubtitleInspectionCandidate(source,native,
            identity.transportGeneration,identity.sourceFormatGeneration,ActivePictureAuthorityOrigin::NATIVE,
            ActivePictureClassification::BAR_CROP_TRUSTED,1,identity,policy,continuity,true,false);
        Assert::IsTrue(candidateKey.sharedPicture.inspectionCandidate.valid);
        Assert::IsFalse(candidateKey.sharedPicture.AvailableFor(identity,width,height));
        SubtitleMeasurementSampler candidateSampler;const auto found=candidateSampler.Measure(source,candidateKey,{},24);
        const auto report=[&](const wchar_t* label,const SubtitleBoxObservation& o) {
            const auto& b=o.barEvidence;
            const std::wstring text=std::wstring(label)+L" analyzed="+std::to_wstring(o.analyzed)+
                L" detected="+std::to_wstring(o.text.detected)+L" lines="+std::to_wstring(o.text.lineCount)+
                L" planes="+std::to_wstring(o.pictureTop)+L"/"+std::to_wstring(o.pictureBottom)+
                L" bar="+std::wstring(b.reason,b.reason+strlen(b.reason))+
                L" text="+std::wstring(o.text.diagnosticReason,o.text.diagnosticReason+strlen(o.text.diagnosticReason))+
                L" reference="+std::to_wstring(b.topRevalidatedAtReference)+L"/"+std::to_wstring(b.bottomRevalidatedAtReference)+
                L" nearby="+std::to_wstring(b.topRevalidatedNearby)+L"/"+std::to_wstring(b.bottomRevalidatedNearby)+
                L" support="+std::to_wstring(b.topReferenceBoundarySupport)+L"/"+std::to_wstring(b.bottomReferenceBoundarySupport)+
                L" black="+std::to_wstring(b.topReferenceBlackFraction)+L"/"+std::to_wstring(b.bottomReferenceBlackFraction)+
                L" intrusion="+std::to_wstring(b.topReferenceMaxIntrusion)+L"/"+std::to_wstring(b.bottomReferenceMaxIntrusion);
            Logger::WriteMessage(text.c_str());
        };
        report(L"empty shared",cold);report(L"supplied inspection plane",found);
        Assert::IsTrue(cold.analyzed && !cold.text.detected);
        Assert::IsTrue(found.analyzed && found.text.detected && !found.text.held && !found.text.workLimit,
            L"A supplied inspection candidate must discover current native glyphs before changing publication policy.");
        Assert::IsTrue(found.ink && found.ink->rawEvidenceComplete);
        Assert::IsFalse(found.subtitleArProof.accepted,L"Fresh caption discovery under a candidate is not crop authority.");
        Assert::IsTrue(SameAnalysisFrameIdentity(identity,found.identity));
        Assert::IsTrue(found.inspectionCandidateUsed && !found.independentBarAnalysis);
        Assert::IsFalse(found.sharedPicture.AvailableFor(identity,width,height));
        auto coldCopy=cold;Assert::IsFalse(SubtitleBoxLookahead::RebindIndependentPicture(coldCopy,candidateKey.sharedPicture));
        Assert::IsFalse(SubtitleMeasurementWorker::SameKey(cold,candidateKey));
        SubtitleBoxPresentation tracker;SubtitlePaddingGuard padding;SubtitleCutPastePresentation compositor;
        SubtitleLayoutAnchor layout;SubtitleBackingLipContinuity backing;
        SubtitlePaddingPolicy scalePolicy;scalePolicy.glyphRelative=true;
        SubtitleBoxRect firstDestination{},firstCleanup{};
        for(uint64_t i=0;i<12;++i) {
            auto currentKey=candidateKey;currentKey.identity.acceptedSequence+=i;
            currentKey.identity.sourceFrameNumber+=i;currentKey.identity.captureTimestamp+=duration*i/10;
            currentKey.sharedPicture.identity=currentKey.identity;
            const auto current=candidateSampler.Measure(source,currentKey,{},24);
            Assert::IsTrue(current.inspectionCandidateUsed && current.text.detected && !current.text.held);
            Assert::IsFalse(current.sharedPicture.AvailableFor(currentKey.identity,width,height));
            Assert::IsFalse(current.subtitleArProof.accepted);
            auto p=SubtitleBoxLookahead::Resolve(&current,1,policy,continuity);
            tracker.RefreshReferencePixels(p,source);const auto accepted=tracker.Consume(p,250,41.708);
            Assert::IsTrue(accepted.detected && !accepted.held);
            const auto safe=padding.Consume(accepted,p,{72,34,24},scalePolicy);
            const auto display=padding.DisplayBounds();
            auto move=compositor.Consume(accepted,p,safe,25,&display);
            move=ApplySubtitleTextReduction(FitSubtitleToVisiblePicture(move,{0,top,width,bottom},25),30,safe,true,false);
            move=layout.Consume(move,accepted,p,safe,25,false);
            move=PreserveExtendedSubtitleBackingWidth(move,safe,true);
            Assert::IsTrue(move.valid && !move.generatedCleanup.Valid());
            const auto lip=backing.Consume(source,p,accepted,currentKey.identity,policy,continuity,65536,&move);
            const std::wstring lipReport=L"paused candidate frame="+std::to_wstring(i)+L" lip="+
                std::wstring(lip.reason,lip.reason+strlen(lip.reason));Logger::WriteMessage(lipReport.c_str());
            Assert::IsTrue(lip.valid && lip.pixelInspectionPerformed,
                L"Cold inspection recovery must earn fresh finite backing cleanup, not only glyph display.");
            Assert::IsTrue(SubtitleCueContinuation::SameRect({1442,1746,2398,1776},lip.measured));
            Assert::AreEqual(lip.bodyRowCount,lip.cleanupRowCount);
            size_t shoulderPixels=0,liveCorners=0;
            for(unsigned row=0;row<lip.cleanupRowCount;++row) {
                const auto& span=lip.cleanupRows[row];const auto& body=lip.bodyRows[row];
                Assert::IsTrue(span.top==body.top && span.bottom==body.bottom &&
                    span.left>=body.left && span.right<=body.right);
                for(int x=lip.measured.left;x<lip.measured.right;++x) {
                    const bool erased=x>=span.left && x<span.right;
                    AnalysisLumaSample pixel;Assert::IsTrue(source.Sample(x,span.top,pixel));
                    if(erased) {
                        Assert::IsTrue(pixel.luma<=current.barEvidence.bottomFloor+4 &&
                            std::abs(int(pixel.chromaU)-512)<=32 && std::abs(int(pixel.chromaV)-512)<=32);
                        shoulderPixels+=x<lip.cleanup.left || x>=lip.cleanup.right;
                    }
                    else if((x<body.left || x>=body.right) && pixel.luma>current.barEvidence.bottomFloor+4)
                        ++liveCorners;
                }
            }
            Assert::IsTrue(shoulderPixels>0,L"Current native row masks must include proved backing shoulders outside the common rectangle.");
            Assert::IsTrue(liveCorners>0,L"Actual bright rounded corner pixels remain outside every emitted cleanup span.");
            move=ApplyCurrentSubtitleBackingLip(move,lip,currentKey.identity,policy,continuity);
            Assert::IsTrue(move.valid && move.generatedCleanup.Valid());
            Assert::AreEqual(lip.cleanupRowCount,move.generatedCleanupRowCount);
            if(i==0){firstDestination=move.destination;firstCleanup=move.generatedCleanup;}
            else {
                Assert::IsTrue(lip.revalidatedOutline);
                Assert::IsTrue(SubtitleCueContinuation::SameRect(firstDestination,move.destination));
                Assert::IsTrue(SubtitleCueContinuation::SameRect(firstCleanup,move.generatedCleanup));
            }
            Assert::AreEqual(0,MeasureCurrentCaptionForPresentation(current,accepted,currentKey.identity,true,width,height).rasterWidth);
        }
    }
    TEST_METHOD(UnsharedInspectionCandidateHoldsOnlyVerifiedCueCoordinates) {
        auto fixture=std::make_unique<NativeBarCueFixture>();
        fixture->base.trustedBarAxes=ActivePictureBounds::BarAxes::TOP_BOTTOM;
        auto source=fixture->Native();source.generation=2;
        auto seedIdentity=Identity(1);seedIdentity.transportGeneration=2;seedIdentity.analysisDomainKey=55;
        const auto candidate=NominateSubtitleInspectionCandidate(source,fixture->base,
            source.generation,seedIdentity.sourceFormatGeneration,ActivePictureAuthorityOrigin::NATIVE,
            ActivePictureClassification::BAR_CROP_TRUSTED,1,seedIdentity,7,9,true,false);
        Assert::IsTrue(candidate.valid,L"the fixture needs an exact native inspection coordinate candidate");
        const auto makeObservation=[&](uint64_t sequence,bool missingTop,bool tracked=false) {
            auto observation=fixture->acquired.current;
            auto identity=Identity(sequence);identity.transportGeneration=2;identity.analysisDomainKey=55;
            observation.identity=identity;observation.policyGeneration=7;observation.continuityGeneration=9;
            observation.analyzed=true;observation.discontinuity=false;observation.analysisRefresh=false;
            observation.pendingRefresh=false;observation.glyphLocalTop=observation.glyphLocalBottom=false;
            observation.sharedPicture.required=true;observation.sharedPicture.identity=identity;
            observation.sharedPicture.bounds={};observation.sharedPicture.inspectionCandidate=candidate;
            observation.pictureAuthorityUnavailableForMeasurement=true;
            observation.inspectionCandidateUsed=true;
            observation.barAuthority=!tracked;observation.barTrackingAuthority=tracked;
            observation.hasBarTrackingReference=tracked;observation.currentAnchorUsesTrackedEdge=false;
            observation.independentBarAnalysis=false;
            observation.pictureTop=missingTop?0:384;observation.pictureBottom=1776;
            observation.barEvidence={};observation.barEvidence.available=true;
            observation.barEvidence.top=observation.pictureTop;
            observation.barEvidence.bottom=observation.pictureBottom;
            observation.barEvidence.bottomBoundarySupport=24;
            observation.barEvidence.topBoundarySupport=missingTop?0:24;
            observation.barEvidence.bottomRevalidatedAtReference=true;
            observation.barEvidence.bottomReferenceBoundarySupport=24;
            if(!missingTop) {
                observation.barEvidence.topRevalidatedAtReference=true;
                observation.barEvidence.topReferenceBoundarySupport=24;
            }
            observation.barEvidence.reason=missingTop?"current-pixel-revalidated-shared-bar":
                "current-pixel-revalidated-shared-bar";
            observation.text=fixture->acquired.current.text;
            observation.text.held=false;observation.text.confirmationPending=false;
            observation.text.workLimit=false;observation.text.observations=2;
            return observation;
        };

        auto tracker=std::make_unique<SubtitleBoxPresentation>();
        auto padding=std::make_unique<SubtitlePaddingGuard>();
        auto compositor=std::make_unique<SubtitleCutPastePresentation>();
        auto guard=std::make_unique<SubtitleCueContinuationGuard>();
        SubtitlePaddingPolicy scale;scale.glyphRelative=true;
        const SubtitleBoxPadding requested{72,34,24};
        auto first=makeObservation(1,false);
        auto firstPreview=std::make_unique<SubtitleBoxPreview>(
            SubtitleBoxLookahead::Resolve(&first,1,7,9));
        const auto firstText=tracker->Consume(*firstPreview,250,41.708);
        Assert::IsTrue(firstText.detected && !firstText.held);
        auto seed=makeObservation(2,false);
        auto seedPreview=std::make_unique<SubtitleBoxPreview>(
            SubtitleBoxLookahead::Resolve(&seed,1,7,9));
        const auto seedText=tracker->Consume(*seedPreview,250,41.708);
        Assert::IsTrue(seedText.detected && !seedText.held && seedText.observations>=2);
        Assert::IsTrue(seed.barAuthority && !seed.independentBarAnalysis &&
            seed.inspectionCandidateUsed && seed.pictureTop>0 && seed.pictureBottom<seed.height);
        Assert::IsFalse(seed.sharedPicture.AvailableFor(seed.identity,seed.width,seed.height));
        Assert::IsTrue(guard->Remember(*seedPreview,seedText,fixture->base,source),
            L"only the exact candidate with freshly revalidated two-edge evidence can seed local glyph continuity");
        const auto safe=padding->Consume(seedText,*seedPreview,requested,scale);
        const auto display=padding->DisplayBounds();
        const auto original=compositor->Consume(seedText,*seedPreview,safe,25,&display);
        Assert::IsTrue(original.valid);
        Assert::IsFalse(original.generatedCleanup.Valid());
        Assert::IsFalse(original.pictureCapture.Valid());
        const auto originalDestination=original.destination;
        const auto originalSource=original.source;
        const auto originalContent=original.content;
        SubtitleCutPastePresentation largePaddingCompositor;
        const SubtitleBoxPadding largePadding{72,174,24};
        const auto largeSource=largePaddingCompositor.Consume(seedText,*seedPreview,
            largePadding,25,&display);
        Assert::IsTrue(largeSource.valid);
        Assert::IsTrue(largeSource.source.top<seed.pictureBottom,
            L"the negative fixture must include unverified source padding inside the picture");

        for(uint64_t sequence=3;sequence<=10;++sequence) {
            auto current=makeObservation(sequence,true);
            auto preview=std::make_unique<SubtitleBoxPreview>(
                SubtitleBoxLookahead::Resolve(&current,1,7,9));
            Assert::IsTrue(current.text.detected && current.pictureTop==0 &&
                current.pictureBottom==1776 && current.barEvidence.available);
            Assert::IsTrue(guard->NeedsCurrentProof(*preview));
            const auto token=guard->Prepare(*preview,source,fixture->base,250,41.708);
            Assert::IsTrue(token.valid,L"the current local cue-side pixels must verify the held caption");
            Assert::IsTrue(token.localGlyphsOnly);
            Assert::IsFalse(token.backingVerifiedBounds.Valid());
            Assert::IsFalse(current.sharedPicture.AvailableFor(current.identity,current.width,current.height));
            Assert::IsFalse(current.subtitleArProof.accepted);

            const auto accepted=tracker->Consume(*preview,250,41.708,nullptr,false,false,&token);
            Assert::IsTrue(accepted.detected && accepted.held,
                L"the tracker must retain only the freshly verified unchanged glyphs");
            const auto heldPadding=padding->Consume(accepted,*preview,requested,scale,&token);
            Assert::AreEqual(safe.sides,heldPadding.sides);
            Assert::AreEqual(safe.top,heldPadding.top);
            Assert::AreEqual(safe.bottom,heldPadding.bottom);
            const auto heldDisplay=padding->DisplayBounds();
            auto held=compositor->Consume(accepted,*preview,heldPadding,25,&heldDisplay,&token);
            Assert::IsTrue(held.valid,L"verified local glyphs may retain display coordinates");
            Assert::IsTrue(SubtitleCueContinuation::SameRect(originalDestination,held.destination));
            Assert::IsTrue(SubtitleCueContinuation::SameRect(originalSource,held.source));
            Assert::IsTrue(SubtitleCueContinuation::SameRect(originalContent,held.content));
            Assert::IsFalse(held.generatedCleanup.Valid());
            Assert::IsFalse(held.pictureCapture.Valid());
            Assert::IsFalse(held.cleanupLimit.Valid());
            Assert::IsFalse(held.layoutCoverage.Valid());
            Assert::AreEqual(0u,held.generatedCleanupRowCount);
            Assert::IsTrue(std::strcmp(compositor->BackingDecisionReason(),
                "current-local-glyph-coordinate-hold")==0);
            if(sequence==3) {
                const auto rejectedLargeSource=largePaddingCompositor.Consume(accepted,*preview,
                    largePadding,25,&heldDisplay,&token);
                Assert::IsTrue(rejectedLargeSource.valid,
                    L"masked source padding may cross the physical edge without granting capture authority");
                Assert::IsTrue(rejectedLargeSource.source.top<seed.pictureBottom);
                Assert::IsTrue(rejectedLargeSource.content.top>=seed.pictureBottom);
                Assert::IsFalse(rejectedLargeSource.pictureCapture.Valid());
                Assert::IsFalse(rejectedLargeSource.generatedCleanup.Valid());
            }
            if(sequence==10)Assert::IsTrue(token.elapsedMs>250.0,
                L"fresh positive glyph and cue-side boundary proofs do not expire as stale holds");
        }

        auto next=makeObservation(11,true);
        auto nextPreview=std::make_unique<SubtitleBoxPreview>(
            SubtitleBoxLookahead::Resolve(&next,1,7,9));
        const auto nextToken=guard->Prepare(*nextPreview,source,fixture->base,250,41.708);
        Assert::IsTrue(nextToken.valid);
        auto changedCue=tracker->Consume(*nextPreview,250,41.708,nullptr,false,false,&nextToken);
        changedCue.cue++;
        auto changedCompositor=*compositor;
        const auto changedResult=changedCompositor.Consume(changedCue,*nextPreview,safe,25,
            &display,&nextToken);
        Assert::IsFalse(changedResult.valid,
            L"a new cue cannot borrow coordinates from the previous cue's local proof");

        auto trackedGuard=std::make_unique<SubtitleCueContinuationGuard>();
        Assert::IsTrue(trackedGuard->Remember(*seedPreview,seedText,fixture->base,source));
        auto tracked=makeObservation(3,true,true);
        auto trackedPreview=std::make_unique<SubtitleBoxPreview>(
            SubtitleBoxLookahead::Resolve(&tracked,1,7,9));
        const auto trackedToken=trackedGuard->Prepare(*trackedPreview,source,fixture->base,250,41.708);
        Assert::IsFalse(trackedToken.valid,
            L"tracked-only edge evidence cannot continue a local cue");

        auto gapGuard=std::make_unique<SubtitleCueContinuationGuard>(*guard);
        auto gap=makeObservation(13,true);
        auto gapPreview=std::make_unique<SubtitleBoxPreview>(
            SubtitleBoxLookahead::Resolve(&gap,1,7,9));
        const auto gapToken=gapGuard->Prepare(*gapPreview,source,fixture->base,250,41.708);
        Assert::IsFalse(gapToken.valid,
            L"local glyph proof cannot skip an analyzed source sequence");

        auto glyphGuard=std::make_unique<SubtitleCueContinuationGuard>();
        Assert::IsTrue(glyphGuard->Remember(*seedPreview,seedText,fixture->base,source));
        for(int y=1936;y<2028;++y)for(int x=1316;x<1328;++x)
            fixture->pixels[size_t(y)*3840+x]=fixture->Word(64);
        auto changedGlyph=makeObservation(3,true);
        auto changedGlyphPreview=std::make_unique<SubtitleBoxPreview>(
            SubtitleBoxLookahead::Resolve(&changedGlyph,1,7,9));
        const auto changedGlyphToken=glyphGuard->Prepare(*changedGlyphPreview,source,
            fixture->base,250,41.708);
        Assert::IsFalse(changedGlyphToken.valid,
            L"a changed current glyph component must fail native pixel verification");
        // The actual byte change above is restored for the independent geometry/context negatives.
        for(int y=1936;y<2028;++y)for(int x=1316;x<1328;++x)
            fixture->pixels[size_t(y)*3840+x]=fixture->Word(600);

        auto baseGuard=std::make_unique<SubtitleCueContinuationGuard>();
        Assert::IsTrue(baseGuard->Remember(*seedPreview,seedText,fixture->base,source));
        auto baseChanged=makeObservation(3,true);
        auto basePreview=std::make_unique<SubtitleBoxPreview>(
            SubtitleBoxLookahead::Resolve(&baseChanged,1,7,9));
        auto changedBase=fixture->base;--changedBase.bottom;
        const auto baseToken=baseGuard->Prepare(*basePreview,source,changedBase,250,41.708);
        Assert::IsFalse(baseToken.valid,L"a changed base cannot borrow local cue proof");

        auto policyGuard=std::make_unique<SubtitleCueContinuationGuard>();
        Assert::IsTrue(policyGuard->Remember(*seedPreview,seedText,fixture->base,source));
        auto policyChanged=makeObservation(3,true);policyChanged.policyGeneration=8;
        auto policyPreview=std::make_unique<SubtitleBoxPreview>(
            SubtitleBoxLookahead::Resolve(&policyChanged,1,8,9));
        const auto policyToken=policyGuard->Prepare(*policyPreview,source,fixture->base,250,41.708);
        Assert::IsFalse(policyToken.valid,L"a policy change cannot borrow local cue proof");
    }

    TEST_METHOD(NativePausedReplayReportsSubtitleBarReferenceSensitivity) {
        char* pathValue=nullptr;size_t pathSize=0;
        _dupenv_s(&pathValue,&pathSize,"VP_SUBTITLE_REPLAY_PATH");
        const std::string path=pathValue?pathValue:"";std::free(pathValue);
        if(path.empty()) { Logger::WriteMessage(L"Native replay diagnostic skipped: VP_SUBTITLE_REPLAY_PATH is not set."); return; }
        std::ifstream input(path,std::ios::binary);
        if(!input) { Logger::WriteMessage(L"Native replay diagnostic skipped: capture file is unavailable."); return; }
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(input)),{});
        Assert::AreEqual(size_t(3840)*2160*4,bytes.size(),L"capture must match 3840x2160 4:2:2");
        AnalysisLumaSource source;source.data=bytes.data();source.dataBytes=bytes.size();
        source.width=3840;source.height=2160;source.rowBytes=source.chromaRowBytes=7680;
        source.format=AnalysisLumaFormat::DecodedDolbyVision422;
        source.encoding=VideoFrameEncoding::R210;source.colorspace=ColorSpace::BT_2020;
        source.range=AnalysisLumaRange::Full;source.generation=2;
        Assert::IsTrue(source.IsValid(),L"captured native source must be valid");
        const auto current=ExtractSubtitleBarEvidence(source);
        std::wstring report=L"current available="+std::to_wstring(current.available)+L" top/bottom="+
            std::to_wstring(current.top)+L"/"+std::to_wstring(current.bottom)+L" floor="+
            std::to_wstring(current.topFloor)+L"/"+std::to_wstring(current.bottomFloor)+L" samples="+
            std::to_wstring(current.samples)+L" reason="+std::wstring(current.reason,current.reason+strlen(current.reason));
        Logger::WriteMessage(report.c_str());

        for(const auto pair:{std::pair<int,int>{268,1892},{276,1884}}) {
            const auto exact=RevalidateSubtitleBarEvidence(source,current,pair.first,pair.second);
            if(pair.first==268) Assert::IsFalse(exact.topRevalidatedAtReference||exact.bottomRevalidatedAtReference,
                L"the quantized retained scope must fail exact proof for both native edges");
            else Assert::IsTrue(exact.bottomRevalidatedAtReference,
                L"the captured physical bottom edge must pass exact proof");
            report=L"exact ref="+std::to_wstring(pair.first)+L"/"+std::to_wstring(pair.second)+
                L" top/bottom="+std::to_wstring(exact.topRevalidatedAtReference)+L"/"+
                std::to_wstring(exact.bottomRevalidatedAtReference)+L" support="+
                std::to_wstring(exact.topReferenceBoundarySupport)+L"/"+
                std::to_wstring(exact.bottomReferenceBoundarySupport)+L" black="+
                std::to_wstring(exact.topReferenceBlackFraction)+L"/"+
                std::to_wstring(exact.bottomReferenceBlackFraction)+L" intrusion="+
                std::to_wstring(exact.topReferenceMaxIntrusion)+L"/"+
                std::to_wstring(exact.bottomReferenceMaxIntrusion);
            Logger::WriteMessage(report.c_str());
        }
        SubtitleBoxDetector scanner;
        const auto provisional=scanner.Analyze(source,268,1892,2168,3);auto ink=scanner.InkSnapshot();int plane=0;
        for(bool withCandidateInk:{false,true}) {
            const auto started=std::chrono::steady_clock::now();
            SubtitleBarEvidence last;
            for(int i=0;i<20;++i) last=ResolveCurrentSubtitleAnalysisBars(source,current,268,1892,
                withCandidateInk?ink.get():nullptr,withCandidateInk?&provisional.anchor:nullptr);
            const double elapsed=std::chrono::duration<double,std::milli>(
                std::chrono::steady_clock::now()-started).count();
            report=L"resolver benchmark candidateMask="+std::to_wstring(withCandidateInk)+
                L" iterations=20 avgMs="+std::to_wstring(elapsed/20.0)+
                L" samplesEach="+std::to_wstring(last.samples)+L" probesEach="+
                std::to_wstring(last.nearbyProbes)+L" available="+
                std::to_wstring(last.available)+L" planes="+
                std::to_wstring(last.top)+L"/"+std::to_wstring(last.bottom);
            Logger::WriteMessage(report.c_str());
            Assert::IsTrue(last.nearbyProbes<=8,L"nearby fallback is capped at four probes per missing side");
        }
        const bool strip=ProveSubtitleCaptionStrip(source,provisional,ink.get(),true,current.bottomFloor,plane);
        report=L"provisional detected="+std::to_wstring(provisional.detected)+L" reason="+
            std::wstring(provisional.diagnosticReason,provisional.diagnosticReason+strlen(provisional.diagnosticReason))+
            L" workLimit="+std::to_wstring(provisional.workLimit)+L" anchor="+
            std::to_wstring(provisional.anchor.left)+L","+std::to_wstring(provisional.anchor.top)+L"-"+
            std::to_wstring(provisional.anchor.right)+L","+std::to_wstring(provisional.anchor.bottom)+
            L" lines="+std::to_wstring(provisional.lineCount)+L" snapshot="+std::to_wstring(bool(ink))+
            L" complete="+std::to_wstring(ink&&ink->rawEvidenceComplete)+L" captionStrip="+
            std::to_wstring(strip)+L" plane="+std::to_wstring(plane);
        Logger::WriteMessage(report.c_str());
        for(const auto pair:{std::pair<int,int>{268,1892},{272,1884},{276,1884},
            {276,1880},{276,1888},{272,1888},{276,1892}}) {
            const auto bars=ResolveCurrentSubtitleAnalysisBars(source,current,pair.first,pair.second);
            report=L"reference="+std::to_wstring(pair.first)+L"/"+std::to_wstring(pair.second)+L" resolved="+
                std::to_wstring(bars.top)+L"/"+std::to_wstring(bars.bottom)+L" available="+
                std::to_wstring(bars.available)+L" reason="+std::wstring(bars.reason,bars.reason+strlen(bars.reason))+
                L" refSupport="+std::to_wstring(bars.topReferenceBoundarySupport)+L"/"+
                std::to_wstring(bars.bottomReferenceBoundarySupport)+L" black="+
                std::to_wstring(bars.topReferenceBlackFraction)+L"/"+
                std::to_wstring(bars.bottomReferenceBlackFraction)+L" intrusion="+
                std::to_wstring(bars.topReferenceMaxIntrusion)+L"/"+
                std::to_wstring(bars.bottomReferenceMaxIntrusion);
            Logger::WriteMessage(report.c_str());
        }
        for(const auto pair:{std::pair<int,int>{268,1892},{272,1884},{276,1884}}) {
            ActivePictureFrameIdentity identity{2,2168,2168,2168000,2,3,4,55};
            auto previous=identity;previous.acceptedSequence=2167;previous.sourceFrameNumber=2167;previous.captureTimestamp=2167000;
            SubtitleBoxObservation key;key.identity=identity;key.width=3840;key.height=2160;
            key.sharedPicture.required=true;key.sharedPicture.identity=previous;
            key.sharedPicture.bounds={0,pair.first,3840,pair.second,3840,2160};
            SubtitleBarTrackingReference prior;prior.valid=true;prior.identity=previous;prior.width=3840;prior.height=2160;
            prior.pictureTop=276;prior.pictureBottom=1884;prior.policyGeneration=key.policyGeneration;
            prior.continuityGeneration=key.continuityGeneration;
            SubtitleMeasurementSampler sampler;const auto measured=sampler.Measure(source,key,prior,60);
            report=L"worker reference="+std::to_wstring(pair.first)+L"/"+std::to_wstring(pair.second)+
                L" analyzed="+std::to_wstring(measured.analyzed)+L" fullMeasureMs="+std::to_wstring(measured.analysisMs)+L" authority="+
                std::to_wstring(measured.barAuthority)+L" geometry="+
                std::to_wstring(measured.pictureTop)+L"/"+std::to_wstring(measured.pictureBottom)+
                L" text="+std::to_wstring(measured.text.detected)+L" reason="+
                std::wstring(measured.text.diagnosticReason,measured.text.diagnosticReason+strlen(measured.text.diagnosticReason))+
                L" barReason="+std::wstring(measured.barEvidence.reason,measured.barEvidence.reason+strlen(measured.barEvidence.reason));
            Logger::WriteMessage(report.c_str());
            if(pair.first==268 && pair.second==1892) {
                Assert::IsTrue(measured.barAuthority,L"nearby current-pixel proof supplies subtitle analysis authority");
                Assert::IsTrue(measured.text.detected,L"the captured cue is recognized under the original retained scope");
                Assert::AreEqual(268,measured.sharedPicture.bounds.top,L"subtitle analysis must not rewrite shared AR geometry");
                Assert::AreEqual(1892,measured.sharedPicture.bounds.bottom,L"subtitle analysis must not rewrite shared AR geometry");
                Assert::IsFalse(measured.subtitleArProof.accepted,L"nearby subtitle edge recovery cannot promote subtitle evidence into AR");
                auto first=measured,second=measured,third=measured,fourth=measured;
                SubtitleBoxObservation* frames[]={&first,&second,&third,&fourth};
                for(unsigned i=0;i<4;++i) {
                    frames[i]->identity.acceptedSequence=2168+i;
                    frames[i]->identity.sourceFrameNumber=2168+i;
                    frames[i]->identity.captureTimestamp=2168000+i*16667;
                    frames[i]->sharedPicture.identity=frames[i]->identity;
                }
                const auto nativePreview=Resolve({first,second,third,fourth});
                SubtitleBoxPresentation presentation;
                const auto accepted=presentation.Consume(nativePreview);
                Assert::IsTrue(accepted.detected,L"repeated exact paused-source pixels confirm the native cue at presentation");
                const auto geometry=ComputeSubtitleCutPaste(accepted.bounds,3840,2160,
                    measured.pictureTop,measured.pictureBottom,{},0,&accepted.sourcePanel,
                    measured.nearBarDistance,&accepted.capturePanel,accepted.nearBarEligible);
                Assert::IsTrue(geometry.valid,L"accepted native subtitle produces cut-paste geometry");
                Assert::AreEqual(measured.pictureTop,geometry.pictureTop);
                Assert::AreEqual(measured.pictureBottom,geometry.pictureBottom);
                Assert::AreEqual(268,measured.sharedPicture.bounds.top);
                Assert::AreEqual(1892,measured.sharedPicture.bounds.bottom);
            }
        }
    }
    TEST_METHOD(NativePausedReplayRuntimeNearBar20ReuseDiagnostic) {
        char* pathValue=nullptr;size_t pathSize=0;
        _dupenv_s(&pathValue,&pathSize,"VP_SUBTITLE_REPLAY_PATH");
        const std::string path=pathValue?pathValue:"";std::free(pathValue);
        if(path.empty()) { Logger::WriteMessage(L"Runtime near-bar diagnostic skipped: VP_SUBTITLE_REPLAY_PATH is not set."); return; }
        std::ifstream input(path,std::ios::binary);
        if(!input) { Logger::WriteMessage(L"Runtime near-bar diagnostic skipped: capture file is unavailable."); return; }
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(input)),{});
        Assert::AreEqual(size_t(3840)*2160*4,bytes.size(),L"capture must match 3840x2160 4:2:2");
        AnalysisLumaSource source;source.data=bytes.data();source.dataBytes=bytes.size();
        source.width=3840;source.height=2160;source.rowBytes=source.chromaRowBytes=7680;
        source.format=AnalysisLumaFormat::DecodedDolbyVision422;
        source.encoding=VideoFrameEncoding::R210;source.colorspace=ColorSpace::BT_2020;
        source.range=AnalysisLumaRange::Full;source.generation=2;
        Assert::IsTrue(source.IsValid(),L"captured native source must be valid");
        const auto current=ExtractSubtitleBarEvidence(source);
        SubtitleBoxDetector detector;
        detector.SetNearBarDistance(20);
        detector.SetOptimizationMode(0);
        detector.SetScriptHint(SubtitleScriptHint::Latin);
        auto provisional=detector.Analyze(source,268,1892,2168,3);
        auto ink=detector.InkSnapshot();
        auto countBits=[](const std::vector<uint64_t>& words) {
            size_t count=0;
            for(uint64_t word:words) while(word) { word&=word-1; ++count; }
            return count;
        };
        const size_t rawInk=ink?countBits(ink->rawInk):0;
        const size_t ownedInk=ink?countBits(ink->ownedInk):0;
        std::wstring report=L"candidate mode=0 nearBar=20 script=Latin detected="+
            std::to_wstring(provisional.detected)+L" reason="+
            std::wstring(provisional.diagnosticReason,provisional.diagnosticReason+strlen(provisional.diagnosticReason))+
            L" anchor="+std::to_wstring(provisional.anchor.left)+L","+
            std::to_wstring(provisional.anchor.top)+L"-"+std::to_wstring(provisional.anchor.right)+L","+
            std::to_wstring(provisional.anchor.bottom)+L" ink_raw="+std::to_wstring(rawInk)+
            L" ink_owned="+std::to_wstring(ownedInk)+L" complete="+
            std::to_wstring(ink&&ink->rawEvidenceComplete);
        Logger::WriteMessage(report.c_str());
        const ActivePictureFrameIdentity identity{2,2168,2168,2168000,2,3,4,55};
        auto previous=identity;previous.acceptedSequence=2167;previous.sourceFrameNumber=2167;
        previous.captureTimestamp=2167000;
        SubtitleBarTrackingReference prior;prior.valid=true;prior.identity=previous;
        prior.width=3840;prior.height=2160;prior.pictureTop=276;prior.pictureBottom=1884;
        prior.policyGeneration=0;prior.continuityGeneration=0;
        for(const auto pair:{std::pair<int,int>{268,1892},{272,1884},{276,1884}}) {
            const auto exact=RevalidateSubtitleBarEvidence(source,current,pair.first,pair.second);
            const auto unmasked=ResolveCurrentSubtitleAnalysisBars(source,current,pair.first,pair.second,
                nullptr,nullptr,false);
            const auto masked=ResolveCurrentSubtitleAnalysisBars(source,current,pair.first,pair.second,
                ink.get(),&provisional.anchor,false);
            auto key=SubtitleBoxObservation{};key.identity=identity;key.width=3840;key.height=2160;
            key.nearBarDistance=20;key.optimizationMode=0;key.scriptHint=SubtitleScriptHint::Latin;
            key.sharedPicture.required=true;key.sharedPicture.identity=previous;
            key.sharedPicture.bounds={0,pair.first,3840,pair.second,3840,2160};
            SubtitleMeasurementSampler sampler;
            const auto withPrior=sampler.Measure(source,key,prior,24);
            const auto withoutPrior=sampler.Measure(source,key,{},24);
            const bool reuseWithPrior=SubtitleBoxLookahead::CanReuseMeasurement(withPrior,identity,
                3840,2160,0,0,false,prior,SubtitleScriptHint::Latin);
            const bool reuseWithoutPrior=SubtitleBoxLookahead::CanReuseMeasurement(withoutPrior,identity,
                3840,2160,0,0,false,{},SubtitleScriptHint::Latin);
            report=L"plane="+std::to_wstring(pair.first)+L"/"+std::to_wstring(pair.second)+
                L" exact="+std::to_wstring(exact.topRevalidatedAtReference)+L"/"+
                std::to_wstring(exact.bottomRevalidatedAtReference)+L" exactSupport="+
                std::to_wstring(exact.topReferenceBoundarySupport)+L"/"+
                std::to_wstring(exact.bottomReferenceBoundarySupport)+
                L" unmasked="+std::to_wstring(unmasked.available)+L":"+
                std::to_wstring(unmasked.top)+L"/"+std::to_wstring(unmasked.bottom)+
                L" masked="+std::to_wstring(masked.available)+L":"+
                std::to_wstring(masked.top)+L"/"+std::to_wstring(masked.bottom)+
                L" candidateProbes="+std::to_wstring(masked.nearbyProbes)+
                L" prior analyzed/authority/geometry/text="+std::to_wstring(withPrior.analyzed)+L"/"+
                std::to_wstring(withPrior.barAuthority)+L":"+std::to_wstring(withPrior.pictureTop)+L"/"+
                std::to_wstring(withPrior.pictureBottom)+L"/"+std::to_wstring(withPrior.text.detected)+
                L" reason="+std::wstring(withPrior.text.diagnosticReason,
                    withPrior.text.diagnosticReason+strlen(withPrior.text.diagnosticReason))+
                L" barReason="+std::wstring(withPrior.barEvidence.reason,
                    withPrior.barEvidence.reason+strlen(withPrior.barEvidence.reason))+
                L" reuse="+std::to_wstring(reuseWithPrior)+L"/"+
                std::to_wstring(reuseWithoutPrior)+L" empty analyzed/authority/geometry/text="+
                std::to_wstring(withoutPrior.analyzed)+L"/"+std::to_wstring(withoutPrior.barAuthority)+L":"+
                std::to_wstring(withoutPrior.pictureTop)+L"/"+std::to_wstring(withoutPrior.pictureBottom)+
                L"/"+std::to_wstring(withoutPrior.text.detected)+L" emptyReason="+
                std::wstring(withoutPrior.text.diagnosticReason,
                    withoutPrior.text.diagnosticReason+strlen(withoutPrior.text.diagnosticReason));
            Logger::WriteMessage(report.c_str());
        }
    }
    TEST_METHOD(EstablishedBarCueMeasuresDimMovingGlyphsButReleasesEmptyBar) {
        constexpr int width=3840,height=2160;
        std::vector<uint16_t> pixels(size_t(width)*height*2,512<<6);
        AnalysisLumaSource source;source.data=reinterpret_cast<const uint8_t*>(pixels.data());
        source.dataBytes=pixels.size()*2;source.width=width;source.height=height;
        source.rowBytes=source.chromaRowBytes=width*2;source.format=AnalysisLumaFormat::P210;
        source.range=AnalysisLumaRange::Full;source.generation=1;
        SubtitleMeasurementSampler sampler;
        SubtitleBoxObservation key;key.width=width;key.height=height;key.nearBarDistance=20;
        key.policyGeneration=2;key.continuityGeneration=4;key.scriptHint=SubtitleScriptHint::Latin;
        key.sharedPicture.required=true;key.sharedPicture.bounds={0,384,width,1776,width,height};
        auto measure=[&](unsigned sequence,int brightness,int shift,int letters,bool extraRow=false) {
            std::fill_n(pixels.begin(),size_t(width)*height,0);
            std::fill(pixels.begin()+width*384,pixels.begin()+width*1776,(100+sequence)<<6);
            for(int line=0;line<(extraRow?2:1);++line)for(int j=0;j<letters;++j) {
                const int x=1770+j*48+shift,y=1934-line*68;
                for(int dy=0;dy<52;++dy)for(int dx=0;dx<28;++dx)
                    if(dx<6 || dx>=22 || dy<6 || dy>=46)
                        pixels[(y+dy)*width+x+dx]=uint16_t(brightness<<6);
            }
            key.identity={6,sequence,sequence,uint64_t(sequence)*41708,99,1,1,5};
            key.sharedPicture.identity=key.identity;
            return sampler.Measure(source,key,{},24);
        };
        Assert::IsTrue(measure(1,510,0,7).text.detected);
        for(unsigned i=2;i<=4;++i) {
            auto dim=measure(i,84-int(i)*8,i>2?1:0,7);
            Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(dim));
            Assert::AreEqual(1,dim.text.lineCount);
            Assert::AreEqual(uint64_t(i),dim.glyphSupportIdentity.sourceFrameNumber);
        }
        auto expanded=measure(5,68,1,7,true);
        Assert::AreEqual(2,expanded.text.lineCount,L"new row must be grouped from current pixels");
        Assert::IsFalse(measure(6,0,0,0).text.detected);
        auto replacement=measure(7,510,0,3);
        Assert::IsTrue(replacement.text.detected && replacement.text.bounds.right<1950);
        ++key.continuityGeneration;
        Assert::IsFalse(measure(8,60,0,3).text.detected,L"new context must acquire independently");
    }
    TEST_METHOD(NativeReplayLocalGlyphProofSupportsSubtitleOnlyPlacement) {
        char* pathValue=nullptr;size_t pathSize=0;
        _dupenv_s(&pathValue,&pathSize,"VP_SUBTITLE_REPLAY_PATH");
        const std::string path=pathValue?pathValue:"";std::free(pathValue);
        if(path.empty()) { Logger::WriteMessage(L"Native local-glyph regression skipped: VP_SUBTITLE_REPLAY_PATH is not set."); return; }
        std::ifstream input(path,std::ios::binary);
        if(!input) { Logger::WriteMessage(L"Native local-glyph regression skipped: capture file is unavailable."); return; }
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(input)),{});
        Assert::AreEqual(size_t(3840)*2160*4,bytes.size());
        AnalysisLumaSource source;source.data=bytes.data();source.dataBytes=bytes.size();
        source.width=3840;source.height=2160;source.rowBytes=source.chromaRowBytes=7680;
        source.format=AnalysisLumaFormat::DecodedDolbyVision422;
        source.encoding=VideoFrameEncoding::R210;source.colorspace=ColorSpace::BT_2020;
        source.range=AnalysisLumaRange::Full;source.generation=2;
        Assert::IsTrue(source.IsValid());

        ActivePictureFrameIdentity identity{1,437,442,859326510460ULL,
            16737396327766010546ULL,3,1,3440028774926749422ULL};
        SubtitleBoxObservation key;key.identity=identity;key.width=3840;key.height=2160;
        key.policyGeneration=2;key.continuityGeneration=5;key.nearBarDistance=20;
        key.optimizationMode=0;key.scriptHint=SubtitleScriptHint::Latin;
        key.sharedPicture.required=true;key.sharedPicture.identity=identity;
        key.sharedPicture.bounds={0,276,3840,1884,3840,2160};
        SubtitleBarTrackingReference prior;prior.valid=true;prior.identity=identity;
        --prior.identity.acceptedSequence;--prior.identity.sourceFrameNumber;
        --prior.identity.captureTimestamp;
        prior.width=3840;prior.height=2160;prior.pictureTop=276;prior.pictureBottom=1884;
        prior.policyGeneration=key.policyGeneration;prior.continuityGeneration=key.continuityGeneration;
        prior.scriptHint=key.scriptHint;
        SubtitleMeasurementSampler sampler;
        const auto measured=sampler.Measure(source,key,prior,24);
        std::wstring report=L"local proof="+
            std::wstring(measured.glyphLocalProofReason,
                measured.glyphLocalProofReason+std::strlen(measured.glyphLocalProofReason))+
            L" detected="+std::to_wstring(measured.text.detected)+L" anchor="+
            std::to_wstring(measured.text.anchor.left)+L","+std::to_wstring(measured.text.anchor.top)+L"-"+
            std::to_wstring(measured.text.anchor.right)+L","+std::to_wstring(measured.text.anchor.bottom)+
            L" verified="+std::to_wstring(measured.glyphLocalVerifiedBounds.left)+L","+
            std::to_wstring(measured.glyphLocalVerifiedBounds.top)+L"-"+
            std::to_wstring(measured.glyphLocalVerifiedBounds.right)+L","+
            std::to_wstring(measured.glyphLocalVerifiedBounds.bottom);
        Logger::WriteMessage(report.c_str());
        Assert::IsTrue(measured.analyzed && measured.barAuthority);
        Assert::IsTrue(measured.text.detected && !measured.text.workLimit);
        Assert::IsTrue(measured.sharedProbeAttempted && measured.sharedProbeDetected);
        Assert::IsTrue(measured.glyphLocalBottom && !measured.glyphLocalTop,
            L"the live [Sighs] cue should get a fresh local bottom-backing proof");
        Assert::IsTrue(measured.barEvidence.captionBackedBottom);
        Assert::AreEqual(276,measured.barEvidence.top);
        Assert::AreEqual(2160,measured.barEvidence.bottom,
            L"local glyph backing must not rewrite the unproved physical bottom edge");
        Assert::AreEqual(1884,measured.pictureBottom,
            L"subtitle placement may use the retained hint without changing the shared AR snapshot");
        Assert::AreEqual(1884,measured.sharedPicture.bounds.bottom);
        Assert::IsFalse(measured.independentBarAnalysis);
        Assert::IsFalse(measured.subtitleArProof.accepted,
            L"a subtitle-only local proof cannot authorize crop/AR geometry");
        Assert::IsTrue(measured.glyphLocalVerifiedBounds.Valid());
        const auto nativeCapture=SubtitleGlyphCaptureBounds(measured.text,source.width,source.height);
        Assert::IsTrue(nativeCapture.left>=measured.glyphLocalVerifiedBounds.left &&
            nativeCapture.top>=measured.glyphLocalVerifiedBounds.top &&
            nativeCapture.right<=measured.glyphLocalVerifiedBounds.right &&
            nativeCapture.bottom<=measured.glyphLocalVerifiedBounds.bottom,
            L"fresh local pixels cover the compositor capture mask");
        Assert::IsFalse(ConfirmedSubtitleAbsentForPresentation(measured,{},identity));

        auto preview=SubtitleBoxLookahead::Resolve(&measured,1,key.policyGeneration,key.continuityGeneration);
        SubtitleCutPastePresentation compositor;
        const auto geometry=compositor.Consume(preview.text,preview);
        Assert::IsTrue(geometry.valid,L"the local proof supports bounded subtitle placement");
        Assert::AreEqual(276,geometry.pictureTop);Assert::AreEqual(1884,geometry.pictureBottom);
        Assert::IsTrue(geometry.generatedCleanup.Valid());
        Assert::IsTrue(geometry.generatedCleanup.left>=0 && geometry.generatedCleanup.right<=source.width);
        Assert::IsTrue(geometry.generatedCleanup.top>=0 && geometry.generatedCleanup.bottom<=source.height);
        Assert::IsTrue(geometry.generatedCleanup.right-geometry.generatedCleanup.left<source.width*4/5,
            L"cleanup remains limited to this cue instead of expanding across the frame");
    }

    TEST_METHOD(LocalGlyphBackingProofIsFreshBoundedAndSymmetricAcrossScripts) {
        for(bool top:{false,true})for(SubtitleScriptHint script:{SubtitleScriptHint::Latin,SubtitleScriptHint::Thai}) {
            auto pixels=Pixels();
            const int plane=top?45:315;
            LocalBacking(pixels,plane);
            Text(pixels,220,top?36:307,script==SubtitleScriptHint::Thai?4:12);
            const auto source=Source(pixels);
            SubtitleBoxDetector detector;detector.SetNearBarDistance(20);detector.SetScriptHint(script);
            const auto candidate=detector.Analyze(source,45,315,1,1);
            const auto ink=detector.InkSnapshot();
            Assert::IsTrue(candidate.detected && !candidate.held && !candidate.workLimit,
                L"fixture must contain a fresh detector-owned caption candidate");
            Assert::IsTrue(candidate.nearBarEligibilityMeasured && candidate.nearBarEligible);
            const auto proof=ProveLocalSubtitleGlyphBacking(source,candidate,ink.get(),plane,!top);
            if(!proof.accepted) {
                const wchar_t* scriptName=script==SubtitleScriptHint::Latin?L"Latin":
                    script==SubtitleScriptHint::Arabic?L"Arabic":L"Thai";
                const std::wstring diagnostic=L"local proof rejected script="+std::wstring(scriptName)+
                    L" top="+(top?L"true":L"false")+L" reason="+std::wstring(proof.reason,proof.reason+std::strlen(proof.reason))+
                    L" anchor="+std::to_wstring(candidate.anchor.left)+L","+
                    std::to_wstring(candidate.anchor.top)+L"-"+std::to_wstring(candidate.anchor.right)+L","+
                    std::to_wstring(candidate.anchor.bottom);
                Logger::WriteMessage(diagnostic.c_str());
            }
            Assert::IsTrue(proof.accepted,L"local backing proof supports mirrored edges and supported scripts");
            const auto capture=SubtitleGlyphCaptureBounds(candidate,source.width,source.height);
            Assert::IsTrue(capture.left>=proof.verifiedBounds.left && capture.top>=proof.verifiedBounds.top &&
                capture.right<=proof.verifiedBounds.right && capture.bottom<=proof.verifiedBounds.bottom,
                L"the local proof covers the actual glyph capture mask");

            auto nonCrossing=candidate;nonCrossing.anchor.bottom=plane;
            Assert::IsFalse(ProveLocalSubtitleGlyphBacking(source,nonCrossing,ink.get(),plane,!top).accepted,
                L"a line that does not cross the proposed edge cannot claim local backing");
            auto held=candidate;held.held=true;
            Assert::IsFalse(ProveLocalSubtitleGlyphBacking(source,held,ink.get(),plane,!top).accepted,
                L"held detector output is not fresh glyph evidence");
            auto unavailable=std::make_shared<SubtitleInkSnapshot>(*ink);
            unavailable->rawEvidenceComplete=false;
            Assert::IsFalse(ProveLocalSubtitleGlyphBacking(source,candidate,unavailable.get(),plane,!top).accepted,
                L"incomplete current-pixel ownership cannot pass the local proof");
        }

        auto pixels=Pixels();LocalBacking(pixels,315);Text(pixels,260,307,4); // short, centered [You]-sized line
        const auto source=Source(pixels);SubtitleBoxDetector detector;
        detector.SetNearBarDistance(20);
        const auto shortCue=detector.Analyze(source,45,315,1,1);
        Assert::IsTrue(shortCue.detected && shortCue.nearBarEligible);
        Assert::IsTrue(ProveLocalSubtitleGlyphBacking(source,shortCue,detector.InkSnapshot().get(),315,true).accepted,
            L"a short cue can pass when its owned glyphs and backing meet the sampling contract");
    }

    TEST_METHOD(ArabicLocalGlyphProofNeedsSparseBarSideBacking) {
        // This dense connected baseline crosses well into the missing-bar side;
        // its owned halo leaves too little distributed backing to certify.
        auto densePixels=Pixels();LocalBacking(densePixels,315);
        ArabicTextLine(densePixels,220,307,180,14);
        auto denseSource=Source(densePixels);SubtitleBoxDetector denseDetector;
        denseDetector.SetNearBarDistance(20);denseDetector.SetScriptHint(SubtitleScriptHint::Arabic);
        const auto dense=denseDetector.Analyze(denseSource,45,315,1,1);
        Assert::IsTrue(dense.detected && dense.nearBarEligible);
        const auto denseProof=ProveLocalSubtitleGlyphBacking(denseSource,dense,
            denseDetector.InkSnapshot().get(),315,true);
        Assert::IsFalse(denseProof.accepted);
        Assert::AreEqual(0,std::strcmp(denseProof.reason,"insufficient-unowned-backing"),
            L"dense owned Arabic strokes do not leave enough current dark backing");

        for(bool top:{false,true}) {
            auto pixels=Pixels();LocalBacking(pixels,315);
            ArabicTextLine(pixels,220,297,180,22);
            if(top)MirrorLumaRows(pixels);
            const auto source=Source(pixels);SubtitleBoxDetector detector;
            detector.SetNearBarDistance(20);detector.SetScriptHint(SubtitleScriptHint::Arabic);
            const auto candidate=detector.Analyze(source,45,315,1,1);
            Assert::IsTrue(candidate.detected && !candidate.held && !candidate.workLimit &&
                candidate.nearBarEligibilityMeasured && candidate.nearBarEligible,
                L"sparse Arabic descenders produce a fresh near-edge candidate");
            const int plane=top?45:315;
            const auto proof=ProveLocalSubtitleGlyphBacking(source,candidate,
                detector.InkSnapshot().get(),plane,!top);
            Assert::IsTrue(proof.accepted,
                L"sparse Arabic descenders crossing the edge retain distributed neutral backing");
            const auto capture=SubtitleGlyphCaptureBounds(candidate,source.width,source.height);
            Assert::IsTrue(capture.left>=proof.verifiedBounds.left && capture.top>=proof.verifiedBounds.top &&
                capture.right<=proof.verifiedBounds.right && capture.bottom<=proof.verifiedBounds.bottom);
        }
    }
    TEST_METHOD(LocalGlyphBackingCannotReuseDisappearedOrChangedCurrentInk) {
        auto pixels=Pixels();LocalBacking(pixels,315);Text(pixels,220,307,12);
        const auto source=Source(pixels);SubtitleBoxDetector detector;
        detector.SetNearBarDistance(20);
        const auto first=detector.Analyze(source,45,315,1,1);const auto firstInk=detector.InkSnapshot();
        Assert::IsTrue(first.detected);
        Assert::IsTrue(ProveLocalSubtitleGlyphBacking(source,first,firstInk.get(),315,true).accepted);
        const auto unchanged=detector.Analyze(source,45,315,2,1);const auto unchangedInk=detector.InkSnapshot();
        Assert::IsTrue(unchanged.detected && unchanged.cue==first.cue && unchangedInk!=firstInk,
            L"unchanged pixels are freshly sampled while retaining the detector cue");
        Assert::IsTrue(ProveLocalSubtitleGlyphBacking(source,unchanged,unchangedInk.get(),315,true).accepted);

        Text(pixels,220,307,12,true);
        const auto changedSource=Source(pixels);
        const auto changed=detector.Analyze(changedSource,45,315,3,1);const auto changedInk=detector.InkSnapshot();
        Assert::IsTrue(changed.detected && changedInk!=firstInk);
        SubtitleBoxObservation firstObservation,changedObservation;
        firstObservation.identity=Identity(1);firstObservation.width=640;firstObservation.height=360;
        firstObservation.pictureTop=45;firstObservation.pictureBottom=315;
        firstObservation.text=first;firstObservation.barAuthority=true;
        changedObservation.identity=Identity(2);changedObservation.width=640;changedObservation.height=360;
        changedObservation.pictureTop=45;changedObservation.pictureBottom=315;
        changedObservation.text=changed;changedObservation.barAuthority=true;
        Assert::IsFalse(SubtitleBoxLookahead::SameCue(firstObservation,changedObservation),
            L"changed fresh glyph evidence does not keep the earlier cue identity");
        Assert::IsTrue(ProveLocalSubtitleGlyphBacking(changedSource,changed,changedInk.get(),315,true).accepted,
            L"a changed cue can prove only its own current glyph/backing pixels");

        Fill(pixels,216,303,380,325,64);
        const auto blankSource=Source(pixels);
        const auto blank=detector.Analyze(blankSource,45,315,4,1);const auto blankInk=detector.InkSnapshot();
        Assert::IsFalse(blank.detected);
        Assert::IsFalse(ProveLocalSubtitleGlyphBacking(blankSource,first,firstInk.get(),315,true).accepted,
            L"stale owned masks cannot pass after source glyph pixels disappear");
        Assert::IsFalse(ProveLocalSubtitleGlyphBacking(blankSource,blank,blankInk.get(),315,true).accepted,
            L"disappearance cannot reuse a prior cue or its ink snapshot");
    }
    TEST_METHOD(LocalGlyphProofRejectsNarrowLightsWithoutPromotingCaptionBackingToAr) {
        auto light=Pixels();Fill(light,300,307,308,322,700);
        const auto lightSource=Source(light);SubtitleBoxDetector lightDetector;
        lightDetector.SetNearBarDistance(20);
        const auto lightCue=lightDetector.Analyze(lightSource,45,315,1,1);
        Assert::IsFalse(ProveLocalSubtitleGlyphBacking(lightSource,lightCue,
            lightDetector.InkSnapshot().get(),315,true).accepted,
            L"a narrow interior light cannot masquerade as a crossing caption");

        auto expanded=Pixels(true);Fill(expanded,0,0,640,360,300);Text(expanded,220,307,12);
        const auto expandedSource=Source(expanded);
        auto key=Cue(1);key.nearBarDistance=20;key.policyGeneration=2;key.continuityGeneration=5;
        key.sharedPicture.required=true;key.sharedPicture.identity=key.identity;
        key.sharedPicture.bounds={0,45,640,315,640,360};
        SubtitleMeasurementSampler sampler;
        const auto result=sampler.Measure(expandedSource,key,{},24);
        // Text paints a real current dark caption card over an otherwise
        // expanded picture. That local capture is valid, but cannot prove bars.
        Assert::IsTrue(result.text.detected && SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(result));
        Assert::IsTrue(result.glyphLocalBottom && !result.glyphLocalTop);
        Assert::IsFalse(result.sharedNativePhysicalSupport || result.barAuthority || result.barEvidence.available);
        Assert::IsFalse(result.independentBarAnalysis);
        Assert::IsFalse(result.subtitleArProof.accepted);
        Assert::IsFalse(SubtitleBoxLookahead::HasPendingSharedBarGlyphSupport(result));
        Assert::AreEqual(45,result.pictureTop);Assert::AreEqual(315,result.pictureBottom);
        Assert::AreEqual(315,result.sharedPicture.bounds.bottom);
        const auto raw=ExtractActivePictureEvidence(expandedSource);
        Assert::IsTrue(raw.classification==ActivePictureClassification::FULL_RASTER_TRUSTED);
        Assert::IsTrue(CurrentPictureRejectsSubtitleContinuation(raw,key.sharedPicture.bounds));
        const auto retention=EvaluateActivePicturePresentationRetention(expandedSource,key.sharedPicture.bounds);
        Assert::IsFalse(retention.excludedBandsPixelSafe);
        auto preview=SubtitleBoxLookahead::Resolve(&result,1,2,5);
        auto accepted=result.text;accepted.cue=1;accepted.observations=1;
        SubtitleCutPastePresentation compositor;
        const auto move=compositor.Consume(accepted,preview,{},25);
        Assert::IsTrue(move.valid);
        QualifiedSubtitlePresentationInput input;
        input.mode=SubtitlePreviewMode::GeneratedGrayBackground;
        input.currentIdentity=result.identity;input.observation=&result;input.accepted=&accepted;
        input.composition=&move;input.physicalBase=key.sharedPicture.bounds;
        input.currentDisplayPicture=key.sharedPicture;input.policyGeneration=2;input.continuityGeneration=5;
        input.sourcePrepared=true;
        const auto semantic=EvaluateSubtitlePresentationEvidence(expandedSource,retention,input,false);
        const auto prepared=EvaluateSubtitlePresentationEvidence(expandedSource,retention,input,true);
        Assert::IsFalse(semantic.qualified || semantic.renewsHold);
        Assert::IsFalse(prepared.qualified || prepared.renewsHold);
        Assert::IsTrue(prepared.status==QualifiedSubtitlePresentationStatus::Conflict);
        Assert::AreEqual("independent-picture-expansion",prepared.reason);
    }
    TEST_METHOD(PolicyContinuityAndSourceDiscontinuityResetEstablishedCue) {
        for(int kind=0;kind<3;++kind) {
            SubtitleBoxPresentation tracker;const auto first=tracker.Consume(Resolve({Cue(1),Cue(2)}));
            auto preview=Resolve({Cue(2),Cue(3)});
            if(kind==0)preview.policyGeneration++;if(kind==1)preview.continuityGeneration++;
            if(kind==2)preview.current.discontinuity=true;
            const auto next=tracker.Consume(preview);
            Assert::IsTrue(next.detected);Assert::IsTrue(next.cue!=first.cue);Assert::AreEqual(1u,next.observations);
        }
    }
    TEST_METHOD(AlignedRejectedCaptionEdgeIsOnlyRelaxedForDiagnosticWithFreshPixelProof) {
        auto pixels=Pixels();Text(pixels,200,336,18);
        const auto source=Source(pixels);const auto raw=ExtractActivePictureEvidence(source);
        Assert::IsTrue(raw.classification==ActivePictureClassification::PROVISIONAL);
        Assert::IsTrue(EvaluateSymmetricVerticalBarHypothesis(source,raw).classification==
            ActivePictureClassification::PROVISIONAL,L"default crop acquisition unchanged");
        const auto diagnostic=EvaluateSymmetricVerticalBarHypothesis(source,raw,true);
        Assert::IsTrue(diagnostic.classification==ActivePictureClassification::BAR_CROP_TRUSTED);
        Assert::IsTrue(diagnostic.trustedBounds.top>=42&&diagnostic.trustedBounds.bottom<=318);
        auto expanded=Pixels();Fill(expanded,0,315,640,330,300);Text(expanded,200,336,18);
        const auto expandedSource=Source(expanded);const auto expandedRaw=ExtractActivePictureEvidence(expandedSource);
        const auto rejected=EvaluateSymmetricVerticalBarHypothesis(expandedSource,expandedRaw,true);
        Assert::IsTrue(rejected.classification!=ActivePictureClassification::BAR_CROP_TRUSTED ||
            rejected.trustedBounds.bottom>=330,L"connected picture must not become an inferred subtitle bar");
    }
    TEST_METHOD(ReconstructionWindowMatchesEnabledPreviewThroughOnsetLossAndReset) {
        struct Entry { bool cadenceRepeat; size_t index; };
        for (bool top : {false,true}) {
            std::array<SubtitleBoxResult,13> reference{};
            // Measure the normal AR preview first, then require exactly the
            // same outputs from the independent zero-lookahead window.
            for (size_t depth : {size_t{3},size_t{0}}) {
                SubtitleBoxPresentation tracker;
                for (size_t head=1;head<=12;++head) {
                    const std::array<Entry,5> queue{{{false,head},{true,head},
                        {false,head+1},{false,head+2},{false,head+3}}};
                    const auto picture=AlphaQueuePolicy::SelectActivePicturePreview(queue,depth,8);
                    auto frames=std::make_unique<std::array<SubtitleBoxObservation,4>>();
                    std::array<ActivePictureFrameIdentity,4> owned;
                    size_t count=0;
                    const auto add=[&](const Entry& entry) {
                        Assert::IsTrue(count<owned.size() && entry.index==head+count);
                        auto& f=(*frames)[count];
                        f=NearCardThreeRows(entry.index,top);
                        f.policyGeneration=entry.index<7 ? 11 : 12;
                        f.continuityGeneration=21;
                        if (entry.index==1 || entry.index==6 || entry.index==12) {
                            f.text={};
                            auto empty=std::make_shared<SubtitleInkSnapshot>(*f.ink);
                            std::fill(empty->rawInk.begin(),empty->rawInk.end(),0);
                            std::fill(empty->ownedInk.begin(),empty->ownedInk.end(),0);
                            f.ink=empty;
                        }
                        if (entry.index==4) f.analyzed=false;
                        owned[count++]=f.identity;
                    };
                    for(auto index:picture.indices) add(queue[index]);
                    AlphaQueuePolicy::VisitReconstructionWindow(queue,depth,add);
                    Assert::IsTrue(count==4 && picture.effectiveFutureFrames==depth);
                    const auto preview=SubtitleBoxLookahead::ResolveOwnedWindow(
                        frames->data(),owned.data(),count,head<7?11:12,21);
                    if (head==4) {
                        Assert::IsFalse(preview.available,L"Missing current work cannot borrow the next source");
                        continue;
                    }
                    Assert::IsTrue(preview.available && preview.current.identity.acceptedSequence==head);
                    if (head==6) Assert::IsFalse(preview.futureAvailable,L"New profile cannot vote for old profile");
                    const auto accepted=tracker.Consume(preview);
                    if (head==1 || head==6 || head==12)
                        Assert::IsFalse(accepted.detected);
                    if (head==2) {
                        // Source 4 is unfinished. Only the anchor and nearest
                        // row have proof on this unbounded synthetic card.
                        Assert::AreEqual(1u,preview.followingCount);
                        Assert::AreEqual(2,accepted.lineCount);
                    }
                    if (head==7 || head==8)
                        Assert::IsTrue(accepted.detected && accepted.lineCount==3);
                    if (depth) reference[head]=accepted;
                    else {
                        const auto& expected=reference[head];
                        Assert::IsTrue(expected.detected==accepted.detected && expected.cue==accepted.cue &&
                            expected.held==accepted.held && expected.lineCount==accepted.lineCount &&
                            expected.bounds.left==accepted.bounds.left && expected.bounds.right==accepted.bounds.right &&
                            expected.bounds.top==accepted.bounds.top && expected.bounds.bottom==accepted.bounds.bottom);
                    }
                }
            }
        }
    }
    TEST_METHOD(OwnedSubtitleWindowAcquiresAllThreeRowsFromItsOwnReadyEvidence) {
        for(bool top:{false,true}) {
            std::array<SubtitleBoxObservation,4> frames;
            std::array<ActivePictureFrameIdentity,4> owned;
            for(size_t i=0;i<frames.size();++i) {
                frames[i]=NearCardThreeRows(i+1,top);
                frames[i].policyGeneration=11;frames[i].continuityGeneration=21;
                owned[i]=frames[i].identity;
            }
            const auto preview=SubtitleBoxLookahead::ResolveOwnedWindow(
                frames.data(),owned.data(),frames.size(),11,21);
            Assert::IsTrue(preview.available && preview.futureAvailable);
            Assert::AreEqual(3u,preview.followingCount);
            Assert::AreEqual(3,preview.text.lineCount);
            SubtitleBoxPresentation tracker;
            const auto accepted=tracker.Consume(preview);
            Assert::IsTrue(accepted.detected);
            Assert::AreEqual(3,accepted.lineCount);
        }
    }
    TEST_METHOD(OwnedSubtitleWindowNeverBridgesAMissingOrForeignFutureSample) {
        for(int scenario=0;scenario<13;++scenario) {
            std::array<SubtitleBoxObservation,4> frames;
            std::array<ActivePictureFrameIdentity,4> owned;
            for(size_t i=0;i<frames.size();++i) {
                frames[i]=NearCardThreeRows(i+1,false);
                frames[i].policyGeneration=11;frames[i].continuityGeneration=21;
                owned[i]=frames[i].identity;
            }
            auto& future=frames[1];
            if(scenario==0)future.analyzed=false;
            if(scenario==1)future.pendingRefresh=true;
            if(scenario==2)future.analysisRefresh=true;
            if(scenario==3)future.text.workLimit=true;
            if(scenario==4)future.discontinuity=true;
            if(scenario==5)future.identity.acceptedSequence++;
            if(scenario==6)future.identity.analysisDomainKey++;
            if(scenario==7)future.identity.sourceFormatGeneration++;
            if(scenario==8)future.identity.viewportGeneration++;
            if(scenario==9)future.identity.rendererGeneration++;
            if(scenario==10)future.policyGeneration++;
            if(scenario==11)future.continuityGeneration++;
            if(scenario==12)owned[1].captureTimestamp++;
            const auto preview=SubtitleBoxLookahead::ResolveOwnedWindow(
                frames.data(),owned.data(),frames.size(),11,21);
            Assert::IsTrue(preview.available);
            Assert::IsFalse(preview.futureAvailable);
            Assert::AreEqual(0u,preview.followingCount);
            Assert::AreEqual(0,preview.text.lineCount);
        }
    }
    TEST_METHOD(OwnedSubtitleWindowRequiresExactCurrentQueueOwnershipAndContext) {
        for(int scenario=0;scenario<5;++scenario) {
            auto frame=NearCardThreeRows(1,false);
            frame.policyGeneration=11;frame.continuityGeneration=21;
            auto owned=frame.identity;
            if(scenario==0)owned.acceptedSequence++;
            if(scenario==1)owned.analysisDomainKey++;
            if(scenario==2)frame.policyGeneration++;
            if(scenario==3)frame.continuityGeneration++;
            if(scenario==4)frame.analyzed=false;
            const auto preview=SubtitleBoxLookahead::ResolveOwnedWindow(&frame,&owned,1,11,21);
            Assert::IsFalse(preview.available);
        }
        Assert::IsFalse(SubtitleBoxLookahead::ResolveOwnedWindow(nullptr,nullptr,0,11,21).available);
    }
    TEST_METHOD(OwnedSubtitleWindowCannotUseFutureCaptionToFillACurrentCueEnd) {
        std::array<SubtitleBoxObservation,4> frames;
        std::array<ActivePictureFrameIdentity,4> owned;
        for(size_t i=0;i<frames.size();++i) {
            frames[i]=NearCardThreeRows(i+1,false);
            frames[i].policyGeneration=11;frames[i].continuityGeneration=21;
            owned[i]=frames[i].identity;
        }
        frames[0].text={};
        auto empty=std::make_shared<SubtitleInkSnapshot>(*frames[0].ink);
        std::fill(empty->rawInk.begin(),empty->rawInk.end(),0);
        std::fill(empty->ownedInk.begin(),empty->ownedInk.end(),0);
        frames[0].ink=empty;
        const auto preview=SubtitleBoxLookahead::ResolveOwnedWindow(
            frames.data(),owned.data(),frames.size(),11,21);
        Assert::IsTrue(preview.available);
        Assert::IsFalse(preview.text.detected);
        SubtitleBoxPresentation tracker;
        Assert::IsFalse(tracker.Consume(preview).detected);
    }
};
}
