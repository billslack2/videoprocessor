#include "pch.h"
#include "CppUnitTest.h"
#include <SubtitleMeasurementWorker.h>
#include <vprenderer/InputAnalysisCadence.h>
#include <vprenderer/AlphaSourceCropPolicy.h>
#include <SubtitleEstimatedCleanup.h>
#include <SubtitleBackingPresentation.h>
#include <SubtitleCueContinuation.h>
#include "SubtitleTerminalCrossingFixture.h"
#include "SubtitleCurrentExtractionFixture.h"
#include <atomic>
#include <chrono>
#include <mutex>
#include <malloc.h>
#include <thread>
#include <vector>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string>
#include <cstdlib>
using namespace Microsoft::VisualStudio::CppUnitTestFramework;

namespace Tests {
TEST_CLASS(SubtitleMeasurementWorkerTests) {
    static ActivePictureFrameIdentity Identity(uint64_t sequence) {
        return {1,sequence,sequence,sequence*1000,2,3,4};
    }
    struct CrossingCue {
        std::vector<uint16_t> pixels;
        CrossingCue():pixels(size_t(3840)*2160*3/2,uint16_t(512<<6)) {
            std::fill(pixels.begin(),pixels.begin()+3840*2160,uint16_t(64<<6));
            for(int y=262;y<1898;++y)for(int x=0;x<3840;++x)pixels[size_t(y)*3840+x]=uint16_t(300<<6);
            for(int y=1826;y<1898;++y)for(int x=1400;x<2440;++x)pixels[size_t(y)*3840+x]=uint16_t(64<<6);
            for(int y=1862;y<1978;++y)for(int x=1440;x<2404;++x)
                if((x-1440)%28<12)pixels[size_t(y)*3840+x]=uint16_t(700<<6);
        }
        AnalysisLumaSource Source() {
            AnalysisLumaSource source;source.data=reinterpret_cast<const uint8_t*>(pixels.data());
            source.dataBytes=pixels.size()*2;source.width=3840;source.height=2160;
            source.rowBytes=source.chromaRowBytes=7680;source.format=AnalysisLumaFormat::P010;source.generation=1;return source;
        }
        SubtitleBoxObservation Observation(uint64_t sequence,int bottom) {
            SubtitleBoxObservation o;o.identity=Identity(sequence);o.width=3840;o.height=2160;
            o.policyGeneration=11;o.continuityGeneration=21;o.analyzed=o.barAuthority=o.independentBarAnalysis=true;
            o.pictureTop=262;o.pictureBottom=bottom;o.barEvidence.available=true;
            o.barEvidence.top=262;o.barEvidence.bottom=bottom;o.nearBarDistance=20;
            o.sharedPicture.required=true;o.sharedPicture.identity=o.identity;
            o.sharedPicture.bounds={0,262,3840,1898,3840,2160};
            auto& t=o.text;t.detected=true;t.lineCount=1;t.observations=1;t.bounds={1434,1862,2414,1978};
            t.lineBounds[0]={1440,1862,2404,1978};t.sourcePanel=t.capturePanel=t.provenSourcePanel={1400,1826,2440,1898};
            t.capturePanelMeasured=true;t.nearBarEligibilityMeasured=t.nearBarEligible=true;
            t.signature.fill(0x55);t.anchorSignature.fill(0x55);t.lineSignatures[0].fill(0x55);
            auto ink=std::make_shared<SubtitleInkSnapshot>();ink->width=960;ink->height=540;ink->step=4;
            ink->sourceRows.resize(540);ink->rawInk.resize(8100);ink->ownedInk.resize(8100);ink->blackBacking.resize(8100);
            ink->paletteValid=ink->rawEvidenceComplete=true;ink->inkFloor=500;ink->blackLimit=96;
            for(int y=0;y<540;++y) {
                const int sy=y==65?261:(y==(bottom+3)/4?bottom:4*y);ink->sourceRows[y]=sy;
                for(int x=0;x<960;++x) {
                    const size_t i=size_t(y)*960+x;const auto bit=uint64_t(1)<<(i%64);
                    const int value=pixels[size_t(sy)*3840+x*4]>>6;
                    if(value>=500){ink->rawInk[i/64]|=bit;ink->ownedInk[i/64]|=bit;}
                    if(value<=96)ink->blackBacking[i/64]|=bit;
                }
            }
            o.ink=ink;AttachCanonicalSubtitleContinuityInk(o,Source());return o;
        }
    };
    struct PaddingFrame {
        std::vector<uint16_t> pixels;
        PaddingFrame():pixels(size_t(320)*180*3/2,uint16_t(512<<6)) {
            std::fill(pixels.begin(),pixels.begin()+320*180,uint16_t(300<<6));
            for(int y=115;y<160;++y)for(int x=85;x<235;++x)
                pixels[size_t(y)*320+x]=uint16_t(64<<6);
        }
        AnalysisLumaSource Source() {
            AnalysisLumaSource s;s.data=reinterpret_cast<const uint8_t*>(pixels.data());
            s.dataBytes=pixels.size()*2;s.width=320;s.height=180;s.rowBytes=s.chromaRowBytes=640;
            s.format=AnalysisLumaFormat::P010;s.generation=2;return s;
        }
        SubtitleBoxObservation Cue(uint64_t sequence,bool proven=false) {
            SubtitleBoxObservation o;o.identity=Identity(sequence);o.width=320;o.height=180;
            o.pictureTop=20;o.pictureBottom=160;o.analyzed=true;o.policyGeneration=1;o.continuityGeneration=1;
            auto& t=o.text;t.detected=true;t.lineCount=1;t.bounds=t.lineBounds[0]={130,130,190,142};
            t.sourcePanel={128,128,192,150};
            if(proven)t.sourcePanel=t.provenSourcePanel={118,124,202,150};
            auto ink=std::make_shared<SubtitleInkSnapshot>();ink->paletteValid=true;
            ink->blackLimit=96;ink->inkFloor=500;o.ink=ink;return o;
        }
    };
    TEST_METHOD(BackingPaddingMeasuredHistoryAndDefaultsHaveSimplePriority) {
        PaddingFrame f;SubtitleBackingPaddingEstimate history;
        auto measured=f.Cue(1,true);history.Apply(f.Source(),measured);
        Assert::IsTrue(measured.text.cleanupEstimate.Valid());
        Assert::AreEqual(118,measured.text.cleanupEstimate.left);
        Assert::AreEqual(123,measured.text.cleanupEstimate.top);
        Assert::AreEqual(151,measured.text.cleanupEstimate.bottom);
        auto retained=f.Cue(2);history.Apply(f.Source(),retained);
        Assert::AreEqual(118,retained.text.cleanupEstimate.left);
        Assert::AreEqual(123,retained.text.cleanupEstimate.top);
        Assert::AreEqual(151,retained.text.cleanupEstimate.bottom);
        // Fresh smaller measured margins supersede a larger old maximum.
        auto smaller=f.Cue(3,true);smaller.text.provenSourcePanel={126,128,194,146};
        history.Apply(f.Source(),smaller);
        Assert::AreEqual(125,smaller.text.cleanupEstimate.left);
        Assert::AreEqual(127,smaller.text.cleanupEstimate.top);
        Assert::AreEqual(147,smaller.text.cleanupEstimate.bottom);
        Assert::AreEqual(126,smaller.text.provenSourcePanel.left);
        Assert::AreEqual(118,smaller.text.sourcePanel.left);
    }
    TEST_METHOD(BackingPaddingDefaultsCoverAllFourEdgesWithoutFullGlyphInflation) {
        PaddingFrame f;SubtitleBackingPaddingEstimate history;auto cue=f.Cue(1);
        cue.text.capturePanelMeasured=true;cue.text.capturePanel={128,128,192,150};
        history.Apply(f.Source(),cue);
        Assert::IsTrue(cue.text.cleanupEstimate.Valid());
        Assert::AreEqual(120,cue.text.cleanupEstimate.left);Assert::AreEqual(200,cue.text.cleanupEstimate.right);
        Assert::AreEqual(124,cue.text.cleanupEstimate.top);Assert::AreEqual(146,cue.text.cleanupEstimate.bottom);
        Assert::IsTrue(std::string(cue.text.cleanupEstimateReason)=="glyph-relative-default");
        Assert::IsTrue(cue.text.cleanupEstimateSamples<=284);
        // An independent finite measurement at the maximum includes the five
        // percent allowance in the same one-glyph cap on every margin.
        auto maximum=f.Cue(2,true);maximum.text.provenSourcePanel={118,118,202,154};
        history.Apply(f.Source(),maximum);
        Assert::AreEqual(118,maximum.text.cleanupEstimate.left);Assert::AreEqual(118,maximum.text.cleanupEstimate.top);
        Assert::AreEqual(202,maximum.text.cleanupEstimate.right);Assert::AreEqual(154,maximum.text.cleanupEstimate.bottom);
    }
    TEST_METHOD(BackingPaddingUnknownEdgesCoverCapturedNinetyEightPixelGlyphHeadroom) {
        // Native source933 has98px glyphs at1678 and backing beginning1638.
        // Dark scenery can hide both probe boundaries; defaults must cover it.
        std::vector<uint16_t> pixels(size_t(3840)*2160*3/2,uint16_t(64<<6));
        AnalysisLumaSource source;source.data=reinterpret_cast<const uint8_t*>(pixels.data());
        source.dataBytes=pixels.size()*2;source.width=3840;source.height=2160;
        source.rowBytes=source.chromaRowBytes=7680;source.format=AnalysisLumaFormat::P010;source.generation=2;
        SubtitleBoxObservation o;o.identity=Identity(1);o.width=3840;o.height=2160;
        o.pictureTop=276;o.pictureBottom=1884;o.analyzed=true;o.nearBarDistance=20;
        o.text.detected=true;o.text.lineCount=1;o.text.bounds=o.text.lineBounds[0]={1115,1678,2716,1776};
        auto ink=std::make_shared<SubtitleInkSnapshot>();ink->paletteValid=true;ink->blackLimit=96;ink->inkFloor=500;o.ink=ink;
        SubtitleBackingPaddingEstimate history;history.Apply(source,o);
        Assert::IsTrue(o.text.cleanupEstimate.Valid());
        Assert::IsTrue(o.text.cleanupEstimate.top<=1638,L"Unknown edges must not leave the captured top border uncovered");
        Assert::IsTrue(o.text.cleanupEstimate.top>=1678-98);
        Assert::IsTrue(o.text.cleanupEstimateSamples<=284);
    }
    TEST_METHOD(BackingPaddingSameVerifiedCueRetainsEnvelopeWhenMeasuredHistoryExpires) {
        PaddingFrame f;SubtitleBackingPaddingEstimate history;auto first=f.Cue(1,true);
        history.Apply(f.Source(),first);
        auto beforeExpiry=f.Cue(601);history.Apply(f.Source(),beforeExpiry);
        auto lostEdges=f.Cue(602);history.Apply(f.Source(),lostEdges);
        Assert::AreEqual(118,lostEdges.text.cleanupEstimate.left);
        Assert::AreEqual(123,lostEdges.text.cleanupEstimate.top);
        Assert::AreEqual(151,lostEdges.text.cleanupEstimate.bottom);
        auto newCue=f.Cue(603);newCue.text.signature.fill(9);history.Apply(f.Source(),newCue);
        Assert::AreEqual(120,newCue.text.cleanupEstimate.left);Assert::AreEqual(124,newCue.text.cleanupEstimate.top);
        Assert::AreEqual(146,newCue.text.cleanupEstimate.bottom);
        // Defaults and retained coordinates do not renew measured history.
        Assert::IsTrue(std::string(newCue.text.cleanupEstimateReason)=="glyph-relative-default");
    }
    TEST_METHOD(BackingPaddingBroadBrightContradictionIsPerEdgeAndMissingSourceRejects) {
        PaddingFrame f;SubtitleBackingPaddingEstimate history;
        for(int y=115;y<160;++y)for(int x=120;x<130;++x)f.pixels[size_t(y)*320+x]=uint16_t(300<<6);
        auto partial=f.Cue(1);history.Apply(f.Source(),partial);
        Assert::IsTrue(partial.text.cleanupEstimate.Valid());
        Assert::AreEqual(130,partial.text.cleanupEstimate.left);Assert::AreEqual(200,partial.text.cleanupEstimate.right);
        Assert::AreEqual(124,partial.text.cleanupEstimate.top);Assert::AreEqual(146,partial.text.cleanupEstimate.bottom);
        std::fill(f.pixels.begin(),f.pixels.begin()+320*180,uint16_t(300<<6));
        auto bright=f.Cue(2);history.Apply(f.Source(),bright);
        Assert::IsFalse(bright.text.cleanupEstimate.Valid());
        Assert::IsTrue(std::string(bright.text.cleanupEstimateReason)=="padding-bright-contradiction");
        auto unavailable=f.Source();unavailable.dataBytes=1;auto missing=f.Cue(3);
        history.Apply(unavailable,missing);Assert::IsFalse(missing.text.cleanupEstimate.Valid());
        Assert::IsTrue(missing.text.cleanupEstimateContext==std::array<uint64_t,10>{});
    }
    TEST_METHOD(BackingPaddingContextAndStyleResetRetainedCoordinates) {
        PaddingFrame f;
        for(int variant=0;variant<8;++variant) {
            SubtitleBackingPaddingEstimate history;auto old=f.Cue(1,true);history.Apply(f.Source(),old);
            auto current=f.Cue(2);auto source=f.Source();
            switch(variant) {
            case 0:++current.identity.transportGeneration;break;
            case 1:++current.identity.sourceFormatGeneration;source.generation=current.identity.sourceFormatGeneration;break;
            case 2:++current.identity.viewportGeneration;break;
            case 3:++current.identity.rendererGeneration;break;
            case 4:++current.identity.analysisDomainKey;break;
            case 5:++current.policyGeneration;break;
            case 6:++current.continuityGeneration;break;
            case 7:{auto ink=std::make_shared<SubtitleInkSnapshot>(*current.ink);ink->inkU+=80;current.ink=ink;break;}
            }
            history.Apply(source,current);Assert::IsTrue(current.text.cleanupEstimate.Valid());
            Assert::AreEqual(120,current.text.cleanupEstimate.left);Assert::AreEqual(124,current.text.cleanupEstimate.top);
            Assert::AreEqual(146,current.text.cleanupEstimate.bottom);
        }
    }
    TEST_METHOD(BackingPaddingTopCaptionMirrorsDefaultsWithoutBorrowingBottomHistory) {
        PaddingFrame f;SubtitleBackingPaddingEstimate history;
        auto bottom=f.Cue(1,true);history.Apply(f.Source(),bottom);
        for(int y=20;y<100;++y)for(int x=85;x<235;++x)f.pixels[size_t(y)*320+x]=uint16_t(64<<6);
        auto top=f.Cue(2);top.text.bounds=top.text.lineBounds[0]={130,40,190,52};
        top.text.sourcePanel={128,38,192,54};
        history.Apply(f.Source(),top);Assert::IsTrue(top.text.cleanupEstimate.Valid());
        Assert::AreEqual(120,top.text.cleanupEstimate.left);Assert::AreEqual(36,top.text.cleanupEstimate.top);
        Assert::AreEqual(200,top.text.cleanupEstimate.right);Assert::AreEqual(58,top.text.cleanupEstimate.bottom);
    }
    TEST_METHOD(BackingPaddingDefaultsRemainBoundToExactQueuedSourceContext) {
        PaddingFrame f;SubtitleBackingPaddingEstimate history;auto current=f.Cue(10);
        history.Apply(f.Source(),current);Assert::IsTrue(current.text.cleanupEstimate.Valid());
        const auto& id=current.identity;
        const std::array<uint64_t,10> expected{id.transportGeneration,id.acceptedSequence,id.sourceFrameNumber,
            id.captureTimestamp,id.sourceFormatGeneration,id.viewportGeneration,id.rendererGeneration,
            id.analysisDomainKey,current.policyGeneration,current.continuityGeneration};
        Assert::IsTrue(current.text.cleanupEstimateContext==expected);
        auto wrong=f.Source();wrong.generation=3;auto rejected=f.Cue(11);
        history.Apply(wrong,rejected);Assert::IsFalse(rejected.text.cleanupEstimate.Valid());
        Assert::IsTrue(std::string(rejected.text.cleanupEstimateReason)=="queued-format-generation-mismatch");
        Assert::IsTrue(rejected.text.cleanupEstimateContext==std::array<uint64_t,10>{});
    }
    TEST_METHOD(BackingPaddingEstimateProductionSamplerUsesQueuedFormatGeneration) {
        constexpr uint64_t format=16737396327766010546ull;
        CrossingCue frame;
        // Dedicated positive fixture: symmetric sixty-four-pixel physical
        // backing margins keep fixed cleanup fringe below the eighty-percent
        // current-black threshold. Preserve the original glyph strokes.
        for(int y=1798;y<1898;++y)for(int x=1376;x<2468;++x)
            if(y<1862 || x<1440 || x>=2404)
                frame.pixels[size_t(y)*3840+x]=uint16_t(64<<6);
        auto source=frame.Source();source.generation=format;
        auto key=frame.Observation(10,1898);
        key.identity.sourceFormatGeneration=format;key.identity.analysisDomainKey=19;
        key.sharedPicture.identity=key.identity;
        SubtitleMeasurementSampler sampler;
        const auto measured=sampler.Measure(source,key,{},24.0);
        Assert::IsTrue(measured.analyzed && measured.text.detected);
        const std::string cleanupReason=measured.text.cleanupEstimateReason;
        const std::wstring cleanupDiagnostic(cleanupReason.begin(),cleanupReason.end());
        Assert::IsTrue(measured.text.cleanupEstimate.Valid(),cleanupDiagnostic.c_str());
        Assert::AreEqual(key.identity.acceptedSequence,measured.text.cleanupEstimateSource);
        Assert::AreEqual(uint64_t(1),measured.text.cleanupEstimateGeneration);
        const auto& id=measured.identity;
        const std::array<uint64_t,10> expected{id.transportGeneration,id.acceptedSequence,id.sourceFrameNumber,
            id.captureTimestamp,id.sourceFormatGeneration,id.viewportGeneration,id.rendererGeneration,
            id.analysisDomainKey,measured.policyGeneration,measured.continuityGeneration};
        Assert::IsTrue(measured.text.cleanupEstimateContext==expected);
        // Same native pixels with the live-renderer namespace are not a queued
        // source-format certificate, despite transport generation matching.
        source.generation=key.identity.transportGeneration;
        SubtitleMeasurementSampler wrongNamespaceSampler;
        const auto rejected=wrongNamespaceSampler.Measure(source,key,{},24.0);
        Assert::IsTrue(rejected.analyzed && rejected.text.detected);
        Assert::IsFalse(rejected.text.cleanupEstimate.Valid());
        Assert::IsTrue(std::string(rejected.text.cleanupEstimateReason)=="queued-format-generation-mismatch");
        Assert::IsTrue(rejected.text.cleanupEstimateContext==std::array<uint64_t,10>{});
    }
    TEST_METHOD(BackingPaddingEstimateFindsColdTopAndMirrorsOnlySideNomination) {
        constexpr int width=600,height=240;
        std::vector<uint16_t> pixels(size_t(width)*height*3/2,uint16_t(512<<6));
        std::fill(pixels.begin(),pixels.begin()+width*height,uint16_t(300<<6));
        // Physical card top64, left100, right500: top36 and sides56/64
        // relative to glyphs centred four pixels left of the native raster.
        // The right backing edge merges into a current dark object.
        for(int y=64;y<220;++y)for(int x=100;x<595;++x)pixels[size_t(y)*width+x]=uint16_t(64<<6);
        // One top probe column also joins darkness to the picture edge; the
        // other independently finite top boundary must remain usable.
        for(int y=20;y<64;++y)for(int x=300;x<400;++x)pixels[size_t(y)*width+x]=uint16_t(64<<6);
        AnalysisLumaSource source;source.data=reinterpret_cast<const uint8_t*>(pixels.data());
        source.dataBytes=pixels.size()*2;source.width=width;source.height=height;
        source.rowBytes=source.chromaRowBytes=width*2;source.format=AnalysisLumaFormat::P010;source.generation=2;
        SubtitleBoxObservation cue;cue.identity=Identity(10);cue.identity.viewportGeneration=2;
        cue.width=width;cue.height=height;cue.pictureTop=20;cue.pictureBottom=220;
        cue.policyGeneration=2;cue.continuityGeneration=6;cue.nearBarDistance=20;cue.analyzed=true;
        cue.text.detected=true;cue.text.lineCount=1;cue.text.bounds=cue.text.lineBounds[0]={156,100,436,200};
        cue.text.sourcePanel={94,58,599,220};cue.text.capturePanelMeasured=true;
        cue.text.capturePanel={100,64,500,220};
        auto ink=std::make_shared<SubtitleInkSnapshot>();ink->paletteValid=true;ink->blackLimit=96;ink->inkFloor=500;cue.ink=ink;
        SubtitleBackingPaddingEstimate history;
        PaddingFrame oldFrame;auto old=oldFrame.Cue(1,true);history.Apply(oldFrame.Source(),old);
        // Different raster/viewport/continuity discards all old learned padding.
        history.Apply(source,cue);
        Assert::IsTrue(cue.text.cleanupEstimate.Valid());
        Assert::AreEqual(88,cue.text.cleanupEstimate.left);
        Assert::AreEqual(504,cue.text.cleanupEstimate.right);
        Assert::AreEqual(62,cue.text.cleanupEstimate.top);
        Assert::IsTrue(cue.text.cleanupEstimateSamples<=284);
        Assert::IsFalse(cue.text.provenSourcePanel.Valid());
        Assert::AreEqual(94,cue.text.sourcePanel.left);
        // Only the independently observed56px side may train history. Make
        // both current sides unresolved and disable the opaque-card cap.
        for(int y=64;y<220;++y)for(int x=0;x<width;++x)pixels[size_t(y)*width+x]=uint16_t(64<<6);
        auto next=cue;next.identity=Identity(11);next.identity.viewportGeneration=2;
        next.text.bounds=next.text.lineBounds[0]={160,100,440,200};next.text.capturePanelMeasured=false;
        history.Apply(source,next);
        Assert::IsTrue(next.text.cleanupEstimate.Valid());
        Assert::AreEqual(101,next.text.cleanupEstimate.left);
        Assert::AreEqual(499,next.text.cleanupEstimate.right);
    }
    TEST_METHOD(BackedCueShadowChecksCurrentSourceAndNeverCreatesAuthority) {
        CrossingCue f;auto observation=f.Observation(10,1898);
        observation.identity.analysisDomainKey=19;observation.identity.viewportGeneration=0;observation.text.cue=77;
        observation.text.lineCapturePanels[0]=observation.text.capturePanel;
        SubtitleBoxPreview preview;preview.available=true;preview.current=observation;
        preview.policyGeneration=observation.policyGeneration;preview.continuityGeneration=observation.continuityGeneration;
        SubtitleBackedCueShadow::Seed seed;
        Assert::IsTrue(SubtitleBackedCueShadow::ExtractAccepted(preview,observation.text,seed));
        SubtitleBackedCueShadow shadow;Assert::IsTrue(shadow.SetSeed(seed));
        auto next=observation;next.identity=Identity(11);next.identity.analysisDomainKey=19;next.identity.viewportGeneration=0;
        next.text.topSearchComplete=next.text.bottomSearchComplete=true;
        auto r=shadow.Observe(f.Source(),next);
        Assert::AreEqual(int(SubtitleBackedCueShadow::Result::Match),int(r.decision));
        Assert::IsTrue(r.samples>0);Assert::AreEqual(uint64_t(1),r.seedGap);
        Assert::AreEqual(3,shadow.CompareFullResult(next));
        auto wrongBar=next;++wrongBar.barEvidence.bottom;
        Assert::AreEqual(0,shadow.CompareFullResult(wrongBar));
        auto incomplete=next;incomplete.text.workLimit=true;
        Assert::AreEqual(0,shadow.CompareFullResult(incomplete));
        auto changedPanel=next;++changedPanel.text.lineCapturePanels[0].left;
        Assert::AreEqual(4,shadow.CompareFullResult(changedPanel));
        // Changing an acquired glyph is a mismatch even when geometry remains.
        f.pixels[size_t(1864)*3840+1440]=uint16_t(64<<6);
        next.identity=Identity(12);next.identity.analysisDomainKey=19;next.identity.viewportGeneration=0;
        r=shadow.Observe(f.Source(),next);
        Assert::AreEqual(int(SubtitleBackedCueShadow::Result::Changed),int(r.decision));
        Assert::IsFalse(next.analysisRefresh);Assert::IsFalse(next.pendingRefresh);
        // An invalidated comparison cannot be reused as crop, absence, cleanup or current-source evidence.
        next.identity=Identity(13);next.identity.analysisDomainKey=19;
        Assert::AreEqual(int(SubtitleBackedCueShadow::Result::Unknown),int(shadow.Observe(f.Source(),next).decision));
    }
    TEST_METHOD(PreparedWorkerBindsSourceAndMakesNoEarlyPanelClaim) {
        auto frame=std::make_shared<TerminalCrossingFixture>();
        auto scanner=std::make_unique<SubtitleMeasurementSampler>();
        SubtitleMeasurementWorker worker;
        PreparedAnalysisFrame prepared;
        prepared.source=frame->Source();prepared.sourceOwner=frame;
        prepared.domain=AnalysisFrameDomain::ConvertedP210;
        prepared.domainKey=frame->Key().identity.analysisDomainKey;
        SubtitleBoxObservation ready;
        for(int i=100;i<104;++i) {
            auto key=frame->Key(i);
            auto mismatch=prepared;mismatch.domainKey++;
            worker.SubmitPrepared(key,mismatch,{},24.0,{},false);
            Assert::AreEqual(uint64_t(0),worker.TakeDiagnostics().submitted);
            worker.SubmitPrepared(key,prepared,{},24.0,{},false);
            Assert::IsTrue(WaitForTake(worker,key,ready));
            Assert::IsTrue(ready.analyzed && ready.text.detected &&
                SameAnalysisFrameIdentity(key.identity,ready.identity));
            Assert::IsTrue(ready.text.sourcePanel.Valid() && !ready.workerBacking);
            Assert::AreEqual(uint64_t(1),worker.TakeDiagnostics().submitted);
            auto parallel=scanner->MeasureForPresentation(prepared.source,key,{},24.0,{},false,
                [](std::shared_ptr<const SubtitleWorkerPresentation::Early>){Assert::Fail(L"Panel cannot be a bar shortcut");});
            Assert::IsTrue(ready.text.signature==parallel.text.signature &&
                ready.ink->ownedInk==parallel.ink->ownedInk && ready.ink->blackBacking==parallel.ink->blackBacking);
        }
        auto preview=std::make_unique<SubtitleBoxPreview>();
        auto tracker=std::make_unique<SubtitleBoxPresentation>();
        preview->current=frame->Key(104);
        Assert::IsFalse(worker.TryPendingBar(*preview,*tracker,250));
        Assert::IsFalse(preview->available);
    }
    TEST_METHOD(VerifiedGroupingEqualsFullDetectionAcrossNativeChanges) {
        auto f=std::make_unique<CurrentExtractionFixture>();
        auto baseline=std::make_unique<SubtitleMeasurementSampler>();
        baseline->SetVerifiedReuseForTesting(false);
        std::vector<double> timings[2];
        using Clock=std::chrono::steady_clock;
        for(int i=0;i<53;++i) {
            auto key=f->frame.Key(100+i);
            f->frame.Fill(64,900,160,980,uint16_t(200+i));
            if(i==41)key.discontinuity=true;
            if(i==42)key.policyGeneration++;
            if(i==44)f->frame.Fill(900,1824,936,1920,568);
            if(i==46)f->frame.Fill(900,1824,936,1920,12);
            if(i==47)f->frame.Fill(970,1790,2900,1805,330);
            if(i==48)f->frame.Fill(970,1790,2900,1805,12);
            if(i==49)f->frame.Fill(900,1600,2940,1800,12);
            if(i==50)f->frame.Fill(100,40,148,126,568);
            if(i==51)f->frame.Fill(0,0,3840,2160,12);
            SubtitleBoxObservation observations[2];
            for(int j=0;j<2;++j) {
                int index=(i+j)%2;
                auto& scanner=index?f->sampler:*baseline;
                auto start=Clock::now();
                observations[index]=scanner.Measure(f->frame.Source(),key,{},24.0);
                if(i>=1 && i<=40)timings[index].push_back(
                    std::chrono::duration<double,std::milli>(Clock::now()-start).count());
            }
            const auto d=f->sampler.TakeDetectorDiagnostics();
            if(i>=1 && i<=40)Assert::IsTrue(d.verifiedMaskHits>0 && d.verifiedLayoutHits>0);
            if(i==41 || i==42 || i==43 || i==44 || i==46 || i==49 || i==50 || i==51)
                Assert::IsTrue(d.verifiedMaskHits==0);
            const auto& a=observations[0];const auto& b=observations[1];
            Assert::IsTrue(a.analyzed==b.analyzed && a.text.detected==b.text.detected &&
                a.text.lineCount==b.text.lineCount && a.text.signature==b.text.signature &&
                a.text.anchorSignature==b.text.anchorSignature);
            if(i<41)Assert::IsTrue(b.text.detected && b.text.lineCount==2);
            if(i>=51)Assert::IsFalse(b.text.detected);
            auto same=CurrentExtractionFixture::SameRect;
            Assert::IsTrue(same(a.text.bounds,b.text.bounds) && same(a.text.sourcePanel,b.text.sourcePanel) &&
                same(a.text.provenSourcePanel,b.text.provenSourcePanel) && same(a.text.capturePanel,b.text.capturePanel));
            for(int row=0;row<a.text.lineCount;++row)
                Assert::IsTrue(same(a.text.lineBounds[row],b.text.lineBounds[row]) &&
                    same(a.text.lineCapturePanels[row],b.text.lineCapturePanels[row]));
            Assert::IsTrue(bool(a.ink)==bool(b.ink));
            if(a.ink)Assert::IsTrue(a.ink->rawInk==b.ink->rawInk && a.ink->ownedInk==b.ink->ownedInk &&
                a.ink->blackBacking==b.ink->blackBacking);
        }
        for(int i=0;i<2;++i) {
            auto& v=timings[i];std::sort(v.begin(),v.end());
            double sum=0;for(double t:v)sum+=t;
            char message[200];
            sprintf_s(message,"UHD grouping reuse=%d n=40 mean=%.3f p95=%.3f max=%.3f ms\n",
                i,sum/v.size(),v[37],v.back());
            Logger::WriteMessage(message);
        }
    }
    TEST_METHOD(TopologyViewportEpochZeroIsValidAndDistinct) {
        Assert::AreEqual(uint64_t(1),EncodeSubtitleTopologyViewport(0));
        Assert::AreEqual(uint64_t(2),EncodeSubtitleTopologyViewport(1));
        Assert::AreEqual(uint64_t(0),EncodeSubtitleTopologyViewport(UINT64_MAX));
    }
    TEST_METHOD(BackedCueShadowHandlesInputCadenceAndInvalidation) {
        CrossingCue f;auto o=f.Observation(10,1898);o.identity.analysisDomainKey=19;
        o.text.cue=77;o.text.lineCapturePanels[0]=o.text.capturePanel;o.analysisStride=2;
        SubtitleBoxPreview p;p.available=true;p.current=o;p.policyGeneration=o.policyGeneration;p.continuityGeneration=o.continuityGeneration;
        SubtitleBackedCueShadow::Seed seed;Assert::IsTrue(SubtitleBackedCueShadow::ExtractAccepted(p,o.text,seed));
        SubtitleBackedCueShadow shadow;Assert::IsTrue(shadow.SetSeed(seed));
        auto next=o;next.identity=Identity(12);next.identity.analysisDomainKey=19;
        Assert::AreEqual(int(SubtitleBackedCueShadow::Result::Match),int(shadow.Observe(f.Source(),next).decision));
        next.identity=Identity(14);next.identity.analysisDomainKey=19;
        Assert::AreEqual(int(SubtitleBackedCueShadow::Result::Match),int(shadow.Observe(f.Source(),next).decision));
        next.identity=Identity(18);next.identity.analysisDomainKey=19;
        Assert::AreEqual(int(SubtitleBackedCueShadow::Result::Unknown),int(shadow.Observe(f.Source(),next).decision));
        Assert::IsTrue(shadow.SetSeed(seed));next.identity=Identity(12);next.identity.analysisDomainKey=20;
        Assert::AreEqual(int(SubtitleBackedCueShadow::Result::Unknown),int(shadow.Observe(f.Source(),next).decision));
        Assert::IsTrue(shadow.SetSeed(seed));next.identity=Identity(12);next.identity.analysisDomainKey=19;
        ++next.identity.viewportGeneration;
        Assert::AreEqual(int(SubtitleBackedCueShadow::Result::Unknown),int(shadow.Observe(f.Source(),next).decision));
        p.current.pendingRefresh=true;
        Assert::IsFalse(SubtitleBackedCueShadow::ExtractAccepted(p,o.text,seed));
    }
    TEST_METHOD(SyntheticCrossingCaptionsKeepCurrentSupportAcrossSamplingPhases) {
        for(int py=0;py<4;++py)for(int px=0;px<4;++px) {
            TerminalCrossingFixture fixture(px,py);
            const auto result=MeasureTerminalCrossing(fixture);
            Assert::IsTrue(result.analyzed && result.text.detected);
            Assert::AreEqual(2,result.text.lineCount);
            Assert::IsTrue(result.glyphLocalBottom && SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(result));
            Assert::IsTrue(ProveCurrentSubtitleGlyphBacking(fixture.Source(),result.text,result.ink.get()).accepted);
            Assert::AreEqual(276,result.pictureTop);Assert::AreEqual(1884,result.pictureBottom);
            Assert::AreEqual(276,result.sharedPicture.bounds.top);Assert::AreEqual(1884,result.sharedPicture.bounds.bottom);
        }
    }
    TEST_METHOD(SyntheticCrossingCaptionsRejectNonblackBackingAndIncompatiblePalette) {
        for(int variant=0;variant<2;++variant) {
            TerminalCrossingFixture fixture;
            for(int y=1820;y<1884;++y)for(int x=2824;x<2866;++x) {
                if(variant==0) {
                    if((fixture.words[size_t(y)*TerminalCrossingFixture::Width+x]>>6)<397)
                        fixture.SetY(x,y,72);
                } else if((fixture.words[size_t(y)*TerminalCrossingFixture::Width+x]>>6)>=397)
                    fixture.SetUV(x,y,640,512);
            }
            const auto result=MeasureTerminalCrossing(fixture);
            Assert::IsTrue(result.sharedProbeDetected);Assert::AreEqual(2,result.text.lineCount);
            Assert::IsFalse(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(result));
            Assert::AreEqual(276,result.pictureTop);Assert::AreEqual(1884,result.pictureBottom);
        }
    }
TEST_METHOD(NativeMovingLeadingGlyphKeepsCurrentOwnershipAndStableCuePlan) {
    char* value=nullptr;
    size_t length=0;
    _dupenv_s(&value,&length,"VP_NATIVE_LEADING_REPLAY");
    const std::string root=value?value:"";
    std::free(value);
    if(root.empty()) {
        Logger::WriteMessage("NATIVE LEADING REPLAY NOT RUN: set VP_NATIVE_LEADING_REPLAY. No movie pixels are stored in Git.");
        return;
    }

    constexpr int dashX=1328,dashY=1724;
    std::vector<SubtitleBoxObservation> frames;
    frames.reserve(22);
    SubtitleMeasurementSampler sampler;
    uint64_t priorAcceptedSequence=0,priorSourceFrame=0,priorTimestamp=0;

    for(int frameNumber=3;frameNumber<=24;++frameNumber) {
        std::ostringstream name;
        name << "frame-" << std::setw(6) << std::setfill('0') << frameNumber;
        const std::string stem=root+"/"+name.str();

        std::ifstream meta(stem+".txt");
        Assert::IsTrue(bool(meta),L"native leading-glyph frame metadata must exist");
        int width=0,height=0,rowBytes=0,chromaRowBytes=0,format=0,encoding=0;
        int colorspace=0,top=0,bottom=0,script=0,range=0;
        meta>>width>>height>>rowBytes>>chromaRowBytes>>format>>encoding>>colorspace
            >>top>>bottom>>script>>range;
        std::string version;
        meta>>version;
        SubtitleBoxObservation key;
        auto& id=key.identity;
        meta>>id.transportGeneration>>id.acceptedSequence>>id.sourceFrameNumber>>id.captureTimestamp
            >>id.sourceFormatGeneration>>id.viewportGeneration>>id.rendererGeneration>>id.analysisDomainKey
            >>key.policyGeneration>>key.continuityGeneration>>key.nearBarDistance>>key.optimizationMode;
        Assert::IsTrue(bool(meta) && version=="identity_v1");
        Assert::AreEqual(3840,width);Assert::AreEqual(2160,height);
        Assert::AreEqual(uint64_t(4318+frameNumber-3),id.acceptedSequence);
        Assert::AreEqual(274,top);Assert::AreEqual(1884,bottom);
        if(frameNumber>3) {
            Assert::AreEqual(priorAcceptedSequence+1,id.acceptedSequence);
            Assert::AreEqual(priorSourceFrame+1,id.sourceFrameNumber);
            Assert::IsTrue(id.captureTimestamp>priorTimestamp);
        }
        priorAcceptedSequence=id.acceptedSequence;
        priorSourceFrame=id.sourceFrameNumber;
        priorTimestamp=id.captureTimestamp;

        std::ifstream file(stem+".bin",std::ios::binary|std::ios::ate);
        Assert::IsTrue(bool(file));
        const auto size=file.tellg();
        Assert::IsTrue(size>0);
        std::vector<uint8_t> bytes(static_cast<size_t>(size));
        file.seekg(0);
        file.read(reinterpret_cast<char*>(bytes.data()),bytes.size());
        Assert::IsTrue(bool(file));

        AnalysisLumaSource source;
        source.data=bytes.data();source.dataBytes=bytes.size();
        source.width=width;source.height=height;source.rowBytes=rowBytes;
        source.chromaRowBytes=chromaRowBytes;
        source.format=static_cast<AnalysisLumaFormat>(format);
        source.encoding=static_cast<VideoFrameEncoding>(encoding);
        source.colorspace=static_cast<ColorSpace>(colorspace);
        source.range=static_cast<AnalysisLumaRange>(range);
        source.generation=id.sourceFormatGeneration;
        Assert::IsTrue(source.format==AnalysisLumaFormat::DecodedDolbyVision422);
        key.width=width;key.height=height;
        key.scriptHint=static_cast<SubtitleScriptHint>(script);
        key.sharedPicture.required=true;
        key.sharedPicture.identity=id;
        key.sharedPicture.bounds={0,top,width,bottom,width,height};

        auto current=sampler.Measure(source,key,{},24.0);
        Assert::IsTrue(current.text.detected && current.text.lineCount==2);
        Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(current),
            L"every preserved source identity must provide exact current shared-picture glyph support");
        Assert::IsTrue(bool(current.ink) && current.ink->rawEvidenceComplete && current.ink->paletteValid);

        Assert::AreEqual(0,dashX%current.ink->step);
        const auto dashRow=std::lower_bound(
            current.ink->sourceRows.begin(),current.ink->sourceRows.end(),dashY);
        Assert::IsTrue(dashRow!=current.ink->sourceRows.end() && *dashRow==dashY);
        Assert::IsTrue(current.ink->Get(
            dashX/current.ink->step,static_cast<int>(dashRow-current.ink->sourceRows.begin()),true),
            L"the leading dash sample must be currently owned at its original source coordinate");
        const auto strict=ProveCurrentSubtitleGlyphBacking(source,current.text,current.ink.get());
        Assert::IsTrue(strict.accepted,
            L"strict current backing proof must accept the captured leading glyph");
        const auto lines=SubtitleGlyphCaptureLines(current.text,current.width,current.height);
        bool dashInLineCapture=false;
        for(int row=0;row<current.text.lineCount;++row)
            dashInLineCapture |= lines[row].Valid() && dashX>=lines[row].left && dashX<lines[row].right &&
                dashY>=lines[row].top && dashY<lines[row].bottom;
        Assert::IsTrue(dashInLineCapture,
            L"detector-owned leading ink must reach current subtitle extraction");

        if(frameNumber==8) {
            const auto original=bytes;
            for(int negative=0;negative<2;++negative) {
                bytes=original;source.data=bytes.data();
                auto* samples=reinterpret_cast<uint16_t*>(bytes.data());
                for(int y=1718;y<1731;++y)for(int x=1316;x<1341;++x) {
                    if(negative==0) {
                        if(x<1318 || x>=1339 || y<1720 || y>=1729)
                            samples[size_t(y)*(rowBytes/2)+x]=uint16_t(128<<6);
                    } else {
                        const int chromaY=source.format==AnalysisLumaFormat::P010 ? y/2 : y;
                        const size_t uv=size_t(rowBytes/2)*height+size_t(chromaY)*(chromaRowBytes/2)+(x&~1);
                        Assert::IsTrue(uv+1<bytes.size()/sizeof(uint16_t));
                        samples[uv]=uint16_t(700<<6);
                    }
                }
                SubtitleMeasurementSampler independent;
                const auto rejected=independent.Measure(source,key,{},24.0);
                Assert::IsTrue(rejected.analyzed && rejected.text.detected && rejected.text.lineCount==2 &&
                    rejected.ink && rejected.ink->rawEvidenceComplete,L"negative must retain the current caption body");
                bool wronglyOwned=false;
                if(rejected.ink) {
                    const auto row=std::lower_bound(rejected.ink->sourceRows.begin(),rejected.ink->sourceRows.end(),dashY);
                    wronglyOwned=row!=rejected.ink->sourceRows.end() && *row==dashY &&
                        rejected.ink->Get(dashX/rejected.ink->step,int(row-rejected.ink->sourceRows.begin()),true);
                }
                Assert::IsFalse(wronglyOwned,L"broken backing or foreign palette cannot gain leading-component ownership");
                Assert::AreEqual(top,rejected.sharedPicture.bounds.top);Assert::AreEqual(bottom,rejected.sharedPicture.bounds.bottom);
            }
        }
        frames.push_back(std::move(current));
    }

    SubtitleBoxPresentation tracker;
    SubtitleCutPastePresentation cutter;
    SubtitleLayoutAnchor anchor;
    SubtitleCutPasteGeometry initial;
    uint64_t cue=0;
    unsigned checked=0;
    const SubtitleBoxPadding padding{75,35,25};

    for(size_t index=0;index<frames.size();++index) {
        const auto& current=frames[index];
        const size_t count=(std::min)(size_t(3),frames.size()-index);
        auto preview=SubtitleBoxLookahead::Resolve(
            frames.data()+index,count,current.policyGeneration,current.continuityGeneration);
        Assert::IsTrue(SameAnalysisFrameIdentity(preview.current.identity,current.identity));
        Assert::AreEqual(current.sharedPicture.bounds.top,preview.current.sharedPicture.bounds.top);
        Assert::AreEqual(current.sharedPicture.bounds.bottom,preview.current.sharedPicture.bounds.bottom);

        const auto accepted=tracker.Consume(preview,250,1000.0/24);
        Assert::IsTrue(accepted.detected,L"the current cue must remain available on every native source frame");
        Assert::AreEqual(current.text.lineCount,accepted.lineCount);
        if(index==0)cue=accepted.cue;
        Assert::AreEqual(cue,accepted.cue);
        Assert::AreEqual(current.identity.acceptedSequence,tracker.HistoryForTrace().source);
        if(index>0)Assert::IsTrue(tracker.CurrentExtractionRefreshed(),
            L"each new source uses its current owned line extraction");

        auto geometry=cutter.Consume(accepted,preview,padding,10);
        const auto& native=current.sharedPicture.bounds;
        const SubtitleBoxRect visible{native.left,native.top,native.right,native.bottom};
        geometry=FitSubtitleToVisiblePicture(geometry,visible,10);
        geometry=ApplySubtitleTextReduction(geometry,30,padding,true,false);
        geometry=anchor.Consume(geometry,accepted,preview,padding,10,false);
        Assert::IsTrue(geometry.valid,L"each original source frame remains composable with the same cue plan");
        Assert::IsTrue(CurrentExtractionFixture::SameRect(
            SubtitleGlyphCaptureBounds(current.text,current.width,current.height),geometry.content));
        const auto glyphLines=SubtitleGlyphCaptureLines(current.text,current.width,current.height);
        Assert::IsTrue(CurrentExtractionFixture::SameRect(glyphLines[0],geometry.glyphLines[0]));
        Assert::IsTrue(CurrentExtractionFixture::SameRect(glyphLines[1],geometry.glyphLines[1]));
        bool outputContainsDash=false;
        for(int row=0;row<geometry.glyphLines.size();++row)
            outputContainsDash |= geometry.glyphLines[row].Valid() &&
                dashX>=geometry.glyphLines[row].left && dashX<geometry.glyphLines[row].right &&
                dashY>=geometry.glyphLines[row].top && dashY<geometry.glyphLines[row].bottom;
        Assert::IsTrue(outputContainsDash,L"the current leading dash must survive final cut-paste extraction");

        if(index==0)initial=geometry;
        else {
            Assert::IsTrue(CurrentExtractionFixture::SameRect(initial.destination,geometry.destination));
            Assert::AreEqual(initial.glyphScale,geometry.glyphScale);
            Assert::AreEqual(initial.glyphTranslateX,geometry.glyphTranslateX);
            Assert::AreEqual(initial.glyphTranslateY,geometry.glyphTranslateY);
            Assert::AreEqual(initial.roundedCorners,geometry.roundedCorners);
        }
        Assert::AreEqual(274,current.sharedPicture.bounds.top);
        Assert::AreEqual(1884,current.sharedPicture.bounds.bottom);

        const auto repeated=tracker.Consume(preview,250,1000.0/60);
        Assert::IsTrue(repeated.detected);
        Assert::AreEqual(cue,repeated.cue);
        Assert::IsFalse(tracker.CurrentExtractionRefreshed(),
            L"repeated output does not refresh or advance extraction for this source identity");
        ++checked;
    }
    Assert::AreEqual(22u,checked);
    Logger::WriteMessage("native-leading-replay=22-original-contiguous-frames; current-dash-owned=1; strict-proof=1; stable-plan=1");
}

    TEST_METHOD(NativeBackingEstimateUsesOneAnchoredFootprint) {
        char* value=nullptr;size_t length=0;
        _dupenv_s(&value,&length,"VP_NATIVE_BACKING_REPLAY");
        const std::string root=value?value:"";std::free(value);
        if(root.empty()) {Logger::WriteMessage("NATIVE BACKING REPLAY NOT RUN: set VP_NATIVE_BACKING_REPLAY; private movie pixels are not in Git.");return;}
        SubtitleMeasurementSampler sampler;SubtitleCutPastePresentation cutter;
        SubtitleLayoutAnchor anchor;SubtitlePaddingGuard paddingGuard;
        SubtitleBoxRect acquired;float tx=0,ty=0;
        const auto contains=[](const SubtitleBoxRect& a,const SubtitleBoxRect& b) {
            return a.Valid() && b.Valid() && a.left<=b.left && a.top<=b.top && a.right>=b.right && a.bottom>=b.bottom;
        };
        for(int frame=1;frame<=2;++frame) {
            std::ostringstream name;name<<"/frame-"<<std::setw(6)<<std::setfill('0')<<frame;
            const auto stem=root+name.str();std::ifstream meta(stem+".txt");
            int w=0,h=0,rb=0,cb=0,fmt=0,enc=0,cs=0,top=0,bottom=0,script=0,range=0;
            meta>>w>>h>>rb>>cb>>fmt>>enc>>cs>>top>>bottom>>script>>range;
            std::string version;meta>>version;SubtitleBoxObservation key;auto& id=key.identity;
            meta>>id.transportGeneration>>id.acceptedSequence>>id.sourceFrameNumber>>id.captureTimestamp
                >>id.sourceFormatGeneration>>id.viewportGeneration>>id.rendererGeneration>>id.analysisDomainKey
                >>key.policyGeneration>>key.continuityGeneration>>key.nearBarDistance>>key.optimizationMode;
            Assert::IsTrue(bool(meta) && version=="identity_v1");
            Assert::AreEqual(3840,w);Assert::AreEqual(2160,h);
            Assert::AreEqual(uint64_t(7159+frame),id.acceptedSequence);
            Assert::AreEqual(274,top);Assert::AreEqual(1884,bottom);
            std::ifstream input(stem+".bin",std::ios::binary|std::ios::ate);
            Assert::IsTrue(bool(input));const auto size=input.tellg();Assert::IsTrue(size>0);
            std::vector<uint8_t> bytes(static_cast<size_t>(size));input.seekg(0);
            input.read(reinterpret_cast<char*>(bytes.data()),bytes.size());Assert::IsTrue(bool(input));
            AnalysisLumaSource source;source.data=bytes.data();source.dataBytes=bytes.size();
            source.width=w;source.height=h;source.rowBytes=rb;source.chromaRowBytes=cb;
            source.format=static_cast<AnalysisLumaFormat>(fmt);source.encoding=static_cast<VideoFrameEncoding>(enc);
            source.colorspace=static_cast<ColorSpace>(cs);source.range=static_cast<AnalysisLumaRange>(range);
            source.generation=id.sourceFormatGeneration;
            Assert::IsTrue(source.format==AnalysisLumaFormat::DecodedDolbyVision422);
            AnalysisLumaSample above,backing;
            Assert::IsTrue(source.Sample(1200,1636,above) && source.Sample(1200,1638,backing));
            Assert::IsTrue(above.luma>100 && backing.luma<=2,L"native frame must retain the measured picture/backing edge");
            key.width=w;key.height=h;key.scriptHint=static_cast<SubtitleScriptHint>(script);
            key.sharedPicture.required=true;key.sharedPicture.identity=id;
            key.sharedPicture.bounds={0,top,w,bottom,w,h};
            auto current=sampler.Measure(source,key,{},23.976);
            Assert::IsTrue(current.text.detected && current.text.lineCount==2);
            Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(current));
            // The exact native source owns the glyphs. Inject only the recorded
            // heuristic candidate to isolate planning from unavailable earlier
            // padding-history acquisition; it is not a measured source edge.
            auto& t=current.text;t.cleanupEstimate=frame==1?SubtitleBoxRect{1033,1599,2800,1884}:
                SubtitleBoxRect{1000,1500,2850,1884};
            t.cleanupEstimateSamples=187;t.cleanupEstimateSource=id.acceptedSequence;
            t.cleanupEstimateGeneration=id.transportGeneration;
            t.cleanupEstimateContext={{id.transportGeneration,id.acceptedSequence,id.sourceFrameNumber,id.captureTimestamp,
                id.sourceFormatGeneration,id.viewportGeneration,id.rendererGeneration,id.analysisDomainKey,
                current.policyGeneration,current.continuityGeneration}};
            SubtitleBoxPreview preview;preview.available=true;preview.current=current;preview.text=current.text;
            preview.policyGeneration=current.policyGeneration;preview.continuityGeneration=current.continuityGeneration;
            auto accepted=current.text;accepted.cue=49;
            SubtitlePaddingPolicy policy;policy.glyphRelative=true;policy.minimumHeadroomPixels=30;
            const auto padding=paddingGuard.Consume(accepted,preview,{},policy);
            const auto display=paddingGuard.DisplayBounds();
            auto move=cutter.Consume(accepted,preview,padding,10,&display);
            move=ApplySubtitleTextReduction(FitSubtitleToVisiblePicture(move,{0,top,w,bottom},10),30,padding,true,false);
            move=PreserveExtendedSubtitleBackingWidth(move,padding,true);
            Assert::IsTrue(ApplyCurrentSubtitleEstimatedCleanup(move,current,id));
            const auto sourceCapture=move.pictureCapture;
            move=anchor.Consume(move,accepted,preview,padding,10,false);
            Assert::IsTrue(move.valid);
            if(frame==1) {
                Assert::IsTrue(move.destination.top<=1599,L"recorded cleanup coverage must enter the acquired backing plan");
                Assert::IsTrue(contains(SubtitleGeneratedBackingBounds(move),{1044,1638,2798,1884}),
                    L"new backing must cover the original native backing position");
                acquired=move.destination;tx=move.glyphTranslateX;ty=move.glyphTranslateY;
            } else {
                Assert::IsTrue(contains(acquired,move.destination) && contains(move.destination,acquired),
                    L"late wider estimate cannot change the same cue backing");
                Assert::AreEqual(tx,move.glyphTranslateX);Assert::AreEqual(ty,move.glyphTranslateY);
                Assert::IsTrue(ConstrainSubtitleCleanupToBacking(move));
            }
            ConstrainSubtitleCleanupToBacking(move);
            Assert::IsTrue(contains(SubtitleGeneratedBackingBounds(move),move.generatedCleanup));
            Assert::IsTrue(contains(sourceCapture,move.pictureCapture) && contains(move.pictureCapture,sourceCapture));
            Assert::AreEqual(top,move.acceptedMovie.top);Assert::AreEqual(bottom,move.acceptedMovie.bottom);
            Assert::AreEqual(0,move.acceptedMovie.left);Assert::AreEqual(w,move.acceptedMovie.right);
            Assert::AreEqual(id.acceptedSequence,current.identity.acceptedSequence);
        }
        Logger::WriteMessage("native-backing-inputs=2; original-source=7160-7161; recorded-estimate=1599; original-edge=1638; acquired-cover=1; late-estimate-clipped=1; cue-plan-fixed=1");
    }

    TEST_METHOD(NativeMovingCueExtractionRetainsPlanAcrossVerifiedEnvelopeChanges) {
        char* value=nullptr;size_t length=0;_dupenv_s(&value,&length,"VP_NATIVE_MOTION_REPLAY");
        const std::string root=value?value:"";std::free(value);
        if(root.empty()){Logger::WriteMessage("NATIVE MOTION REPLAY NOT RUN: set VP_NATIVE_MOTION_REPLAY. No movie pixels in Git.");return;}
        unsigned inputs=0,checked=0;
        for(const char* name:{"frame-000001","frame-000002"}) {
            const std::string stem=root+"/"+name;std::ifstream meta(stem+".txt");
            int w,h,rb,cb,fmt,enc,cs,top,bottom,script,range;
            meta>>w>>h>>rb>>cb>>fmt>>enc>>cs>>top>>bottom>>script>>range;
            std::string version;meta>>version;SubtitleBoxObservation key;auto& id=key.identity;
            meta>>id.transportGeneration>>id.acceptedSequence>>id.sourceFrameNumber>>id.captureTimestamp
                >>id.sourceFormatGeneration>>id.viewportGeneration>>id.rendererGeneration>>id.analysisDomainKey
                >>key.policyGeneration>>key.continuityGeneration>>key.nearBarDistance>>key.optimizationMode;
            Assert::IsTrue(bool(meta) && version=="identity_v1");
            std::ifstream file(stem+".bin",std::ios::binary|std::ios::ate);Assert::IsTrue(bool(file));
            const auto size=file.tellg();Assert::IsTrue(size>0);std::vector<uint8_t> bytes(static_cast<size_t>(size));
            file.seekg(0);file.read(reinterpret_cast<char*>(bytes.data()),bytes.size());Assert::IsTrue(bool(file));
            AnalysisLumaSource source;source.data=bytes.data();source.dataBytes=bytes.size();
            source.width=w;source.height=h;source.rowBytes=rb;source.chromaRowBytes=cb;
            source.format=static_cast<AnalysisLumaFormat>(fmt);source.encoding=static_cast<VideoFrameEncoding>(enc);
            source.colorspace=static_cast<ColorSpace>(cs);source.range=static_cast<AnalysisLumaRange>(range);source.generation=id.sourceFormatGeneration;
            key.width=w;key.height=h;key.scriptHint=static_cast<SubtitleScriptHint>(script);
            key.sharedPicture.required=true;key.sharedPicture.bounds={0,top,w,bottom,w,h};
            SubtitleBoxPresentation tracker;SubtitleCutPastePresentation cutter;SubtitleLayoutAnchor anchor;
            SubtitleMeasurementSampler sampler;SubtitleCutPasteGeometry initial;unsigned i=0;
            const auto original=id;
            for(int margin:{3,0,3,0,0,3,0,3,0}) {
                id=original;id.acceptedSequence+=i;id.sourceFrameNumber+=i;id.captureTimestamp+=uint64_t(i)*417083;
                key.sharedPicture.identity=id;
                // Move picture pixels outside the subtitle while keeping the
                // real captured glyph/AA/backing pixels unmodified.
                auto* y=reinterpret_cast<uint16_t*>(bytes.data());
                for(int row=900;row<980;++row)for(int x=64;x<160;++x)
                    y[size_t(row)*(rb/2)+x]=uint16_t((200+i*10)<<6);
                auto current=sampler.Measure(source,key,{},24.0);
                Assert::IsTrue(current.text.detected && current.text.lineCount==2);
                int selected=0;for(int row=1;row<current.text.lineCount;++row)
                    if(current.text.lineBounds[row].right>current.text.lineBounds[selected].right)selected=row;
                current.text.lineBounds[selected].right+=margin;
                const auto proof=ProveCurrentSubtitleGlyphBacking(source,current.text,current.ink.get());
                Assert::IsTrue(proof.accepted);current.glyphLocalVerifiedBounds=proof.verifiedBounds;
                Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(current));
                const auto p=CurrentExtractionFixture::Preview(current);
                const auto text=tracker.Consume(p,250,1000.0/24);
                if(i>0)Assert::IsTrue(tracker.CurrentExtractionRefreshed());
                auto g=CurrentExtractionFixture::Compose(cutter,anchor,text,p);
                Assert::IsTrue(g.valid,L"Captured moving-cue failure must stay composed through old/current envelope changes");
                Assert::IsTrue(CurrentExtractionFixture::SameRect(SubtitleGlyphCaptureBounds(current.text,w,h),g.content));
                Assert::IsTrue(CurrentExtractionFixture::Contains(proof.verifiedBounds,g.pictureCapture));
                if(i==0)initial=g;
                Assert::IsTrue(CurrentExtractionFixture::SameRect(initial.destination,g.destination));
                Assert::AreEqual(initial.glyphScale,g.glyphScale);Assert::AreEqual(initial.glyphTranslateX,g.glyphTranslateX);
                Assert::AreEqual(initial.glyphTranslateY,g.glyphTranslateY);Assert::AreEqual(initial.roundedCorners,g.roundedCorners);
                Assert::AreEqual(top,current.sharedPicture.bounds.top);Assert::AreEqual(bottom,current.sharedPicture.bounds.bottom);
                ++i;++checked;
            }
            ++inputs;
        }
        Assert::AreEqual(2u,inputs);Assert::AreEqual(18u,checked);
        Logger::WriteMessage("native-current-extraction-inputs=2; sequence-frames=18; strict-proof=1; frozen-plan=1; moving-background=1");
    }

    TEST_METHOD(NativeCrossingQuestionMarkKeepsOwnedInkAndCurrentWorkerSupport) {
        char* path=nullptr;size_t length=0;
        _dupenv_s(&path,&length,"VP_NATIVE_TERMINAL_REPLAY");
        const std::string root=path?path:"";std::free(path);
        if(root.empty()) {
            Logger::WriteMessage("NATIVE REPLAY NOT RUN: set VP_NATIVE_TERMINAL_REPLAY to the private capture. No movie pixels are stored in the repository.");return;
        }
        unsigned replayed=0;
        for(const char* frame:{"frame-000001","frame-000032","frame-000064"}) {
            const std::string stem=root+"/"+frame;
            std::ifstream metadata(stem+".txt");
            int width,height,rowBytes,chromaRowBytes,format,encoding,colorspace,top,bottom,script,range;
            metadata>>width>>height>>rowBytes>>chromaRowBytes>>format>>encoding>>colorspace>>top>>bottom>>script>>range;
            std::string version;metadata>>version;
            SubtitleBoxObservation key;auto& id=key.identity;
            metadata>>id.transportGeneration>>id.acceptedSequence>>id.sourceFrameNumber>>id.captureTimestamp
                >>id.sourceFormatGeneration>>id.viewportGeneration>>id.rendererGeneration>>id.analysisDomainKey
                >>key.policyGeneration>>key.continuityGeneration>>key.nearBarDistance>>key.optimizationMode;
            Assert::IsTrue(bool(metadata) && version=="identity_v1");
            Assert::AreEqual(3840,width);Assert::AreEqual(2160,height);
            Assert::AreEqual(276,top);Assert::AreEqual(1884,bottom);
            std::ifstream file(stem+".bin",std::ios::binary|std::ios::ate);
            Assert::IsTrue(bool(file));const auto bytes=file.tellg();Assert::IsTrue(bytes>0);
            std::vector<uint8_t> pixels(static_cast<size_t>(bytes));file.seekg(0);
            file.read(reinterpret_cast<char*>(pixels.data()),pixels.size());Assert::IsTrue(bool(file));
            AnalysisLumaSource source;source.data=pixels.data();source.dataBytes=pixels.size();
            source.width=width;source.height=height;source.rowBytes=rowBytes;source.chromaRowBytes=chromaRowBytes;
            source.format=static_cast<AnalysisLumaFormat>(format);source.encoding=static_cast<VideoFrameEncoding>(encoding);
            source.colorspace=static_cast<ColorSpace>(colorspace);source.range=static_cast<AnalysisLumaRange>(range);
            source.generation=id.sourceFormatGeneration;key.width=width;key.height=height;
            key.scriptHint=static_cast<SubtitleScriptHint>(script);key.sharedPicture.required=true;
            key.sharedPicture.identity=id;key.sharedPicture.bounds={0,top,width,bottom,width,height};
            SubtitleMeasurementSampler sampler;const auto result=sampler.Measure(source,key,{},24);
            Assert::IsTrue(result.analyzed && result.text.detected);
            Assert::AreEqual(2,result.text.lineCount);
            Assert::IsTrue(result.sharedNativeGeometry && result.glyphLocalBottom &&
                SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(result));
            Assert::AreEqual(top,result.pictureTop);Assert::AreEqual(bottom,result.pictureBottom);
            Assert::AreEqual(0,result.sharedPicture.bounds.left);Assert::AreEqual(width,result.sharedPicture.bounds.right);
            Assert::AreEqual(top,result.sharedPicture.bounds.top);Assert::AreEqual(bottom,result.sharedPicture.bounds.bottom);
            Assert::IsTrue(bool(result.ink));const auto& ink=*result.ink;
            const auto row=std::lower_bound(ink.sourceRows.begin(),ink.sourceRows.end(),1828);
            Assert::IsTrue(row!=ink.sourceRows.end() && *row==1828);
            Assert::IsTrue(ink.Get(2832/ink.step,int(row-ink.sourceRows.begin()),true),
                L"The bright question-mark head must be detector-owned, not merely included in line bounds.");
            Assert::IsTrue(ProveCurrentSubtitleGlyphBacking(source,result.text,result.ink.get()).accepted,
                L"The original strict current-pixel proof must pass without permitting unowned bright pixels.");
            if(std::string(frame)=="frame-000001") {
                const auto original=pixels;
                for(int variant=0;variant<2;++variant) {
                    pixels=original;source.data=pixels.data();
                    auto* values=reinterpret_cast<uint16_t*>(pixels.data());
                    for(int y=1823;y<1881;++y)for(int x=2826;x<2863;++x) {
                        if(variant==0) {
                            // Corrupt only the two-pixel halo; keep the exact
                            // question-mark core rather than erasing the glyph.
                            if(x<2828 || x>=2861 || y<1825 || y>=1879)
                                values[size_t(y)*(rowBytes/2)+x]=uint16_t(72<<6);
                        } else if((values[size_t(y)*(rowBytes/2)+x]>>6)>=397) {
                            const size_t uv=size_t(rowBytes/2)*height+size_t(y)*(chromaRowBytes/2)+(x&~1);
                            values[uv]=uint16_t(700<<6);
                        }
                    }
                    AnalysisLumaSample core;Assert::IsTrue(source.Sample(2832,1828,core));
                    Assert::AreEqual(568,int(core.luma),L"Negative controls must preserve the bright question-mark core.");
                    auto negativeKey=key;negativeKey.identity.acceptedSequence+=100+variant;
                    negativeKey.sharedPicture.identity=negativeKey.identity;
                    SubtitleMeasurementSampler negativeSampler;
                    const auto rejected=negativeSampler.Measure(source,negativeKey,{},24);
                    Assert::IsTrue(rejected.sharedProbeDetected);Assert::AreEqual(2,rejected.text.lineCount);
                    Assert::IsFalse(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(rejected),
                        L"Nonblack backing or incompatible palette cannot gain glyph support from proximity.");
                    Assert::AreEqual(top,rejected.pictureTop);Assert::AreEqual(bottom,rejected.pictureBottom);
                }
            }
            ++replayed;
        }
        Assert::AreEqual(3u,replayed);
        Logger::WriteMessage("native-terminal-frames=3; owned-question-mark=1; strict-proof=1; negative-controls=2; unchanged-picture=276,1884");
    }

    TEST_METHOD(CurrentOwnedAntialiasEdgesRequireNearbyCurrentCoreAtEverySamplingStep) {
        unsigned cases=0;
        for(int step:{1,2,3,4})for(bool top:{false,true}) {
            const int width=960*step,height=540*step;
            std::vector<uint16_t> pixels(size_t(width)*height*3/2,uint16_t(512<<6));
            std::fill(pixels.begin(),pixels.begin()+size_t(width)*height,uint16_t(64<<6));
            const int edge=top?64*step:height-64*step;
            const SubtitleBoxRect line{100*step,edge-4*step,140*step+1,edge+4*step+1};
            // Separated strokes leave real black backing inside the line;
            // a solid white tile is not valid subtitle backing evidence.
            const auto fill=[&](int luma) {for(int y=line.top;y<line.bottom;++y)
                for(int x=line.left;x<line.right;++x)
                    pixels[size_t(y)*width+x]=uint16_t((((x-line.left)%(8*step)<4*step)?luma:64)<<6);};
            fill(700);
            AnalysisLumaSource source;source.data=reinterpret_cast<uint8_t*>(pixels.data());
            source.dataBytes=pixels.size()*2;source.width=width;source.height=height;
            source.rowBytes=source.chromaRowBytes=width*2;source.format=AnalysisLumaFormat::P010;
            Assert::AreEqual(step,SubtitleBoxDetector::SamplingStep(width,height));
            SubtitleBoxResult text;text.detected=true;text.lineCount=1;
            text.bounds={line.left-2*step,line.top-2*step,line.right+2*step,line.bottom+2*step};
            text.anchor=text.lineBounds[0]=line;
            text.nearBarEligibilityMeasured=text.nearBarEligible=true;
            SubtitleInkSnapshot ink;ink.width=960;ink.height=540;ink.step=step;
            ink.sourceRows.resize(540);ink.rawInk.resize(8100);ink.ownedInk.resize(8100);
            ink.blackBacking.resize(8100);ink.paletteValid=ink.rawEvidenceComplete=true;
            ink.inkFloor=500;ink.blackLimit=96;
            for(int iy=0;iy<540;++iy) {
                const int y=iy*step;ink.sourceRows[iy]=y;
                for(int ix=0;ix<960;++ix) {
                    const size_t cell=size_t(iy)*960+ix;const auto bit=uint64_t{1}<<(cell%64);
                    if(pixels[size_t(y)*width+ix*step]>>6>=500)
                        ink.rawInk[cell/64]|=bit,ink.ownedInk[cell/64]|=bit;
                    else ink.blackBacking[cell/64]|=bit;
                }
            }
            for(int corner=0;corner<4;++corner) {
                fill(700);
                const int x=corner&1?line.right-1:line.left;
                const int y=corner&2?line.bottom-1:line.top;
                const size_t at=size_t(y)*width+x;
                pixels[at]=uint16_t(363<<6);
                Assert::IsTrue(ProveCurrentSubtitleGlyphBacking(source,text,&ink).accepted,
                    L"a current antialias edge with a same-line native core must remain supported");
                pixels[at]=uint16_t(64<<6);
                auto erased=ProveCurrentSubtitleGlyphBacking(source,text,&ink);
                Assert::IsFalse(erased.accepted,L"black/erased ownership cannot borrow an adjacent stroke");
                Assert::AreEqual(x,erased.mismatchX);Assert::AreEqual(y,erased.mismatchY);
                pixels[at]=uint16_t(363<<6);
                const size_t uv=size_t(width)*height+size_t(y/2)*width+(x&~1);
                pixels[uv]=uint16_t(700<<6);
                Assert::IsFalse(ProveCurrentSubtitleGlyphBacking(source,text,&ink).accepted,
                    L"an incompatible current palette must fail even beside a white core");
                pixels[uv]=uint16_t(512<<6);
                fill(363);pixels[size_t(y)*width+line.left-1]=uint16_t(700<<6);
                Assert::IsFalse(ProveCurrentSubtitleGlyphBacking(source,text,&ink).accepted,
                    L"brightness outside the current line cannot prove a missing core");
                pixels[size_t(y)*width+line.left-1]=uint16_t(64<<6);
                Assert::IsFalse(ProveCurrentSubtitleGlyphBacking(source,text,&ink,1).accepted);
                ++cases;
            }
        }
        Assert::AreEqual(32u,cases);
        Logger::WriteMessage("owned-native-edge-cases=32; sampling-steps=1-4; bars=2; corners=4; negative-controls=96");
    }
    static void LoadCapturedSource(const std::string& root,int frame,std::vector<uint8_t>& bytes,
        AnalysisLumaSource& source,SubtitleBoxObservation& key) {
        std::ostringstream name;name<<"/frame-"<<std::setw(6)<<std::setfill('0')<<frame;
        const auto stem=root+name.str();std::ifstream meta(stem+".txt");
        int w,h,rb,cb,fmt,enc,cs,top,bottom,script,range;
        meta>>w>>h>>rb>>cb>>fmt>>enc>>cs>>top>>bottom>>script>>range;
        std::string version;meta>>version;auto& id=key.identity;
        meta>>id.transportGeneration>>id.acceptedSequence>>id.sourceFrameNumber>>id.captureTimestamp
            >>id.sourceFormatGeneration>>id.viewportGeneration>>id.rendererGeneration>>id.analysisDomainKey
            >>key.policyGeneration>>key.continuityGeneration>>key.nearBarDistance>>key.optimizationMode;
        Assert::IsTrue(bool(meta) && version=="identity_v1");
        std::ifstream input(stem+".bin",std::ios::binary|std::ios::ate);Assert::IsTrue(bool(input));
        const auto size=input.tellg();Assert::IsTrue(size>0);
        bytes.resize(static_cast<size_t>(size));input.seekg(0);
        input.read(reinterpret_cast<char*>(bytes.data()),bytes.size());Assert::IsTrue(bool(input));
        source.data=bytes.data();source.dataBytes=bytes.size();
        source.width=w;source.height=h;source.rowBytes=rb;source.chromaRowBytes=cb;
        source.format=static_cast<AnalysisLumaFormat>(fmt);source.encoding=static_cast<VideoFrameEncoding>(enc);
        source.colorspace=static_cast<ColorSpace>(cs);source.range=static_cast<AnalysisLumaRange>(range);
        source.generation=id.sourceFormatGeneration;key.width=w;key.height=h;
        key.scriptHint=static_cast<SubtitleScriptHint>(script);key.sharedPicture.required=true;
        key.sharedPicture.identity=id;key.sharedPicture.bounds={0,top,w,bottom,w,h};
    }
    TEST_METHOD(ConnectedThinEndStrokesRequireCurrentInkOnBothSidesOfTheBar) {
        // A slanted connector between two blocks can fall entirely between
        // samples at the picture edge. Vary its width and the grid phase.
        auto f=std::make_unique<TerminalCrossingFixture>();
        auto& pixels=f->words;
        std::fill(pixels.begin(),pixels.begin()+3840*2160,uint16_t(32));
        for(int y=262;y<1898;++y)for(int x=0;x<3840;++x)
            pixels[y*3840+x]=uint16_t(14000+3*x);
        auto fill=[&](int l,int t,int r,int b,int code=36000) {
            for(int y=t;y<b;++y)std::fill(pixels.begin()+y*3840+l,pixels.begin()+y*3840+r,uint16_t(code));
        };
        fill(996,1832,2844,1898,0);
        for(int x=1160;x<2660;x+=54) {
            fill(x,1872,x+36,1972);fill(x+7,1879,x+29,1965,0);
        }
        auto source=f->Source();source.range=AnalysisLumaRange::Full;
        source.format=AnalysisLumaFormat::DecodedDolbyVision422;
        auto check=[&](bool expected) {
            SubtitleBoxDetector detector;detector.SetNearBarDistance(20);
            const auto text=detector.Analyze(source,262,1898,1,0,false,true);
            const auto ink=detector.InkSnapshot();
            Assert::IsTrue(text.detected && bool(ink));
            const auto proof=ProveCurrentSubtitleGlyphBacking(source,text,ink.get());
            Assert::IsTrue(proof.accepted==expected);
        };
        for(int width:{1,2,3})for(int phase=0;phase<4;++phase) {
            for(int start:{1050,2740}) {
                const int left=start+phase;
                fill(start-6,1860,start+74,1980,0);
                for(int y=1877;y<1945;++y) {
                    const int x=left+41-(y-1877)/5;
                    fill(x,y,x+(y<1896?5:width),y+1);
                }
                fill(left+41,1877,left+57,1884);fill(left+52,1884,left+58,1892);
                fill(left,1929,left+34,1945);
            }
            check(true);
            if(width==2 && phase==0) {
                // A separate bright mark below a broken stem is not connected.
                fill(2738,1893,2810,1898,0);check(false);
            }
        }
    }

    TEST_METHOD(TrialAcquiresNativeBarsFromPausedCaptionAndUsesOnlyPublishedRectangle) {
        char* path=nullptr;size_t length=0;
        _dupenv_s(&path,&length,"VP_NATIVE_PAUSED_REPLAY");
        const std::string root=path?path:"";std::free(path);
        if(root.empty()){Logger::WriteMessage("VP_NATIVE_PAUSED_REPLAY unavailable.");return;}
        SubtitleMeasurementSampler sampler;SubtitleBoxPresentation tracker;
        SubtitleCutPastePresentation cutter;SubtitleLayoutAnchor anchor;
        ActivePictureTransitionModel model;ActivePictureBounds accepted{};
        size_t total=0,confirmed=0;uint64_t last=0;
        SubtitleBoxRect destination{};
        for(int frame=1;frame<=64;++frame) {
            std::vector<uint8_t> bytes;AnalysisLumaSource source;SubtitleBoxObservation key;
            LoadCapturedSource(root,frame,bytes,source,key);
            const auto& id=key.identity;
            Assert::IsTrue(id.acceptedSequence>last);last=id.acceptedSequence;
            source.generation=id.transportGeneration;
            key.sharedPicture.bounds=accepted;
            auto raw=ExtractActivePictureEvidence(source);
            const auto m=sampler.Measure(source,key,{},23.976,raw,true);
            const auto& proof=m.subtitleArProof;
            Assert::IsTrue(proof.IsCurrentFor(source,id,key.policyGeneration,key.continuityGeneration,key.scriptHint));
            Assert::IsFalse(m.subtitleArDarkness.EffectiveNearBlack());
            const auto selected=SelectSubtitleAssistedPictureEvidence(source,raw,id,proof,
                key.policyGeneration,key.continuityGeneration,key.scriptHint,true);
            const auto d=model.Observe(MakeActivePictureObservation(selected,id.acceptedSequence,23.976));
            ++total;
            if(accepted.rasterWidth) {
                Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(m));
                Assert::AreEqual(accepted.top,m.pictureTop);Assert::AreEqual(accepted.bottom,m.pictureBottom);
                const auto p=CurrentExtractionFixture::Preview(m);
                const auto text=tracker.Consume(p,250,1000./23.976);
                const auto move=CurrentExtractionFixture::Compose(cutter,anchor,text,p);
                Assert::IsTrue(move.valid && text.lineCount==2);
                Assert::IsTrue(move.content.left<=1017 && move.content.right>=2820);
                if(!destination.Valid())destination=move.destination;
                Assert::IsTrue(CurrentExtractionFixture::SameRect(move.destination,destination));
                ++confirmed;
            }
            if(d.publish) {
                Assert::AreEqual((int)ActivePictureTransitionModel::INITIAL_CONFIRMATIONS,(int)total);
                Assert::IsTrue(d.stable);accepted=d.bounds;
                Assert::AreEqual(254,accepted.top);Assert::AreEqual(1906,accepted.bottom);
            }
        }
        Assert::AreEqual(60,int(confirmed));
    }

    TEST_METHOD(NativePausedTwoLineCueUsesTheSubmittedMovieEvenWithRejectedFreshBars) {
        char* path=nullptr;size_t length=0;
        _dupenv_s(&path,&length,"VP_NATIVE_PAUSED_REPLAY");
        const std::string root=path?path:"";std::free(path);
        if(root.empty()){Logger::WriteMessage("Set VP_NATIVE_PAUSED_REPLAY to the paused capture directory.");return;}
        // Deliberately supply a prior submission. The capture itself started
        // without one. This exercises both accepted histories, not cold start.
        for(int top:{254,262}) {
            SubtitleMeasurementSampler sampler;SubtitleBoxPresentation tracker;
            SubtitleCutPastePresentation cutter;SubtitleLayoutAnchor anchor;
            SubtitleBoxRect destination{};uint64_t last=0;unsigned count=0;
            for(int frame=1;frame<=64;++frame) {
                std::vector<uint8_t> bytes;AnalysisLumaSource source;SubtitleBoxObservation key;
                LoadCapturedSource(root,frame,bytes,source,key);
                const auto& id=key.identity;
                if(last==id.acceptedSequence)continue;
                Assert::IsTrue(id.acceptedSequence>last);last=id.acceptedSequence;
                source.generation=id.transportGeneration;
                AlphaSourceCrop::PresentationRecoveryInput input;
                auto& crop=input.crop;
                crop.frameSourceGeneration=id.transportGeneration;
                crop.frameSourceSequence=id.acceptedSequence;
                crop.framePresentationEpoch=input.presentationEpoch=id.viewportGeneration;
                crop.rasterWidth=source.width;crop.rasterHeight=source.height;
                crop.automaticCropEnabled=true;
                crop.latestObservationIsProvisional=true;
                auto& shown=input.submittedScopeAnchor;
                shown.available=true;shown.sourceGeneration=id.transportGeneration;
                shown.presentationEpoch=id.viewportGeneration;
                shown.lastSubmittedSourceSequence=id.acceptedSequence-1;
                shown.crop={0,top,source.width,source.height-top,source.width,source.height,
                    double(source.width)/(source.height-2*top),ActivePictureBounds::BarAxes::TOP_BOTTOM};
                const auto movie=AlphaSourceCrop::SelectMovieGeometry(crop,shown,input.presentationEpoch);
                Assert::IsTrue(movie.Available() && !movie.published);
                key.sharedPicture.bounds=movie.bounds;
                const auto current=sampler.MeasureForPresentation(source,key,{},23.976,{},false,
                    [](std::shared_ptr<const SubtitleWorkerPresentation::Early>){});
                Assert::IsTrue(SameAnalysisFrameIdentity(current.identity,id));
                Assert::IsTrue(current.text.detected && current.text.lineCount==2 &&
                    SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(current));
                const auto final=AlphaSourceCrop::ResolveMoviePresentation(input,{});
                Assert::IsTrue(final.applyCrop && final.sourceBounds.SameRectangleAndAxes(shown.crop));
                Assert::AreEqual(final.sourceBounds.top,current.pictureTop);
                Assert::AreEqual(final.sourceBounds.bottom,current.pictureBottom);
                const auto preview=CurrentExtractionFixture::Preview(current);
                const auto text=tracker.Consume(preview,250,1000./23.976);
                const auto move=CurrentExtractionFixture::Compose(cutter,anchor,text,preview);
                Assert::IsTrue(move.valid && text.lineCount==2);
                Assert::IsTrue(move.content.left<=1017 && move.content.right>=2820);
                if(!destination.Valid())destination=move.destination;
                Assert::IsTrue(CurrentExtractionFixture::SameRect(destination,move.destination));
                ++count;
            }
            Assert::AreEqual(64u,count);
        }
    }

    TEST_METHOD(NativeTwoLineCueKeepsPlacementAcrossBothAcceptedPictureHistories) {
        char* path=nullptr;size_t length=0;
        _dupenv_s(&path,&length,"VP_NATIVE_TWO_LINE_REPLAY");
        const std::string root=path?path:"";std::free(path);
        if(root.empty()){Logger::WriteMessage("Set VP_NATIVE_TWO_LINE_REPLAY to the private two-line capture directory.");return;}
        for(const auto& folder:{"analysis-20261215-214929-41360-6","analysis-20261215-215046-41360-7"})
        for(int top:{254,262}) {
            SubtitleMeasurementSampler sampler;SubtitleBoxPresentation tracker;
            SubtitleCutPastePresentation cutter;SubtitleLayoutAnchor anchor;
            SubtitleBoxRect destination{};uint64_t last=0;int count=0,local=0;
            for(int frame=1;frame<=64;++frame) {
                std::vector<uint8_t> bytes;AnalysisLumaSource source;SubtitleBoxObservation key;
                LoadCapturedSource(root+"/"+folder,frame,bytes,source,key);
                if(last==key.identity.acceptedSequence)continue;
                last=key.identity.acceptedSequence;++count;
                source.generation=key.identity.transportGeneration;
                key.sharedPicture.bounds={0,top,source.width,source.height-top,source.width,source.height};
                const auto current=sampler.MeasureForPresentation(source,key,{},23.976,{},false,
                    [](std::shared_ptr<const SubtitleWorkerPresentation::Early>){});
                const auto label=std::wstring(L"top=")+std::to_wstring(top)+L" packet="+std::to_wstring(frame);
                Assert::IsTrue(SameAnalysisFrameIdentity(current.identity,key.identity));
                Assert::IsTrue(current.text.detected && current.text.lineCount==2 &&
                    SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(current),label.c_str());
                local+=current.glyphLocalBottom;
                Assert::AreEqual(top,current.pictureTop);
                Assert::AreEqual(source.height-top,current.pictureBottom);
                const auto p=CurrentExtractionFixture::Preview(current);
                auto text=tracker.Consume(p,250,1000./23.976);
                const auto move=CurrentExtractionFixture::Compose(cutter,anchor,text,p);
                Assert::IsTrue(move.valid && text.lineCount==2,label.c_str());
                Assert::IsTrue(move.content.left<=1017 && move.content.right>=2820,label.c_str());
                if(!destination.Valid())destination=move.destination;
                Assert::IsTrue(CurrentExtractionFixture::SameRect(destination,move.destination),label.c_str());
            }
            Assert::AreEqual(std::string(folder).find("214929")!=std::string::npos?33:64,count);
            Assert::IsTrue(local>0);
        }
    }

    TEST_METHOD(NativeCrossingEndStrokesSurviveCurrentProofAndComposition) {
        char* path=nullptr;size_t length=0;
        _dupenv_s(&path,&length,"VP_NATIVE_CROSSING_EDGES");
        const std::string root=path?path:"";std::free(path);
        if(root.empty()){Logger::WriteMessage("Set VP_NATIVE_CROSSING_EDGES to replay the private UHD capture.");return;}
        SubtitleMeasurementSampler sampler;SubtitleBoxPresentation tracker;
        SubtitleCutPastePresentation cutter;SubtitleLayoutAnchor anchor;
        SubtitleCutPasteGeometry first;uint64_t cue=0,last=0;unsigned distinct=0;
        for(int frame=1;frame<=64;++frame) {
            std::vector<uint8_t> bytes;AnalysisLumaSource source;SubtitleBoxObservation key;
            LoadCapturedSource(root,frame,bytes,source,key);
            source.generation=key.identity.transportGeneration;
            const auto current=sampler.MeasureForPresentation(source,key,{},23.976,{},false,
                    [](std::shared_ptr<const SubtitleWorkerPresentation::Early>){});
            Assert::AreEqual(key.identity.acceptedSequence,current.identity.acceptedSequence);
            Assert::AreEqual(key.identity.sourceFrameNumber,current.identity.sourceFrameNumber);
            Assert::AreEqual(262,current.pictureTop);Assert::AreEqual(1898,current.pictureBottom);
            Assert::IsTrue(current.text.detected && current.ink &&
                SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(current));
            Assert::IsTrue(ProveCurrentSubtitleGlyphBacking(source,current.text,current.ink.get()).accepted);
            const auto& ink=*current.ink;
            for(const int x:{1084,2776}) {
                const int y=x==1084?1904:1898;
                const auto row=std::lower_bound(ink.sourceRows.begin(),ink.sourceRows.end(),y);
                Assert::IsTrue(row!=ink.sourceRows.end() && *row==y &&
                    ink.Get(x/ink.step,int(row-ink.sourceRows.begin()),true));
            }
            const auto preview=CurrentExtractionFixture::Preview(current);
            auto text=tracker.Consume(preview,250,1000.0/23.976);
            const auto move=CurrentExtractionFixture::Compose(cutter,anchor,text,preview);
            Assert::IsTrue(text.detected && move.valid && text.lineCount==1);
            Assert::IsTrue(text.lineBounds[0].left<=1052 && text.lineBounds[0].right>=2802);
            Assert::IsTrue(move.destination.top>=262 && move.destination.bottom<=1898);
            if(frame==1)first=move;
            // Three missing source identities between packets 2 and 3
            // require reacquisition. Placement must stay fixed even then.
            if(!last || current.identity.acceptedSequence>last+1)cue=text.cue;
            Assert::AreEqual(cue,text.cue,(std::wstring(L"packet ")+std::to_wstring(frame)).c_str());
            Assert::IsTrue(CurrentExtractionFixture::SameRect(first.destination,move.destination));
            if(last!=current.identity.acceptedSequence)++distinct;
            last=current.identity.acceptedSequence;
        }
        Assert::AreEqual(35u,distinct);
    }

    TEST_METHOD(AlternatingRecoveryUsesFullAnalysisStrideWithoutRenewingAcquisition) {
        auto f=std::make_unique<CurrentExtractionFixture>();
        SubtitleWorkerCueRecovery recovery;
        const auto key=[&](uint64_t seq) {
            auto c=f->frame.Key(seq);c.analysisStride=2;c.cadenceSkipped=(seq%2==0);
            SubtitleBoxLookahead::BindNativeGeometryHint(c);return c;
        };
        auto first=f->Measure(101);first.analysisStride=2;
        recovery.Apply(f->frame.Source(),first,59.94);
        for(uint64_t seq:{103ull,105ull,107ull}) {
            auto even=key(seq-1);
            Assert::IsTrue(recovery.VerifyIntervening(f->frame.Source(),even));
            Assert::IsTrue(even.interveningGlyphs && !even.text.provenSourcePanel.Valid());
            auto next=f->Measure(seq);next.analysisStride=2;
            ++next.text.bounds.left;
            auto broken=next;
            ++broken.identity.sourceFrameNumber;broken.sharedPicture.identity=broken.identity;
            broken.glyphSupportIdentity=broken.identity;
            auto copy=recovery;
            copy.Apply(f->frame.Source(),broken,59.94);
            Assert::IsTrue(broken.text.bounds.left==first.text.bounds.left+1);
            recovery.Apply(f->frame.Source(),next,59.94);
            Assert::IsTrue(next.text.bounds.left==first.text.bounds.left+(seq==107?1:0));
        }
        auto repaired=f->Measure(109);repaired.analysisStride=2;
        recovery.SetInterveningReference(repaired);
        auto next=key(110);
        Assert::IsTrue(recovery.VerifyIntervening(f->frame.Source(),next));
        auto later=key(112);
        Assert::IsFalse(recovery.VerifyIntervening(f->frame.Source(),later));
        f->frame.Fill(900,1600,2940,2040,12);
        auto erased=key(110);
        Assert::IsFalse(recovery.VerifyIntervening(f->frame.Source(),erased));
    }

    TEST_METHOD(InterveningVerificationIncludesTheLastNativeCaptureRowAtUhd) {
        // 59.94 HDMI 24645-24683. The padded box stopped at 1974 and the
        // previous guard stopped at 1982 exclusive. Capture includes row 1982.
        SubtitleBoxResult cue;
        cue.lineCount=1;cue.lineBounds[0]={1189,1837,2652,1983};
        cue.sourcePanel={1126,1826,2718,1896};
        const auto capture=SubtitleMeasuredGlyphBounds(cue,3840,2160);
        Assert::AreEqual(1983,capture.bottom);
        const auto roi=SubtitleWorkerCueRecovery::InterveningBounds({1126,1826,2718,1974},cue,3840,2160,4);
        Assert::IsTrue(CurrentExtractionFixture::Contains(roi,capture));
        Assert::AreEqual(1991,roi.bottom);
        cue.lineCapturePanels[0]={1132,1832,2712,1998};
        const auto full=SubtitleWorkerCueRecovery::InterveningBounds({1126,1826,2718,1974},cue,3840,2160,4);
        Assert::AreEqual(2006,full.bottom);
        cue.capturePanel={0,0,3841,100};
        Assert::IsFalse(SubtitleWorkerCueRecovery::InterveningBounds(roi,cue,3840,2160,4).Valid());
    }

    TEST_METHOD(InterveningRecheckRequiresCurrentInkEvenWithIncompletePanelEvidence) {
        auto f=std::make_unique<CurrentExtractionFixture>();
        auto a=f->Measure(101);a.analysisStride=2;
        // Force the bounded comparison to refuse an oversized search.
        a.glyphLocalVerifiedBounds={0,0,3840,2160};
        SubtitleWorkerCueRecovery recovery;
        recovery.Apply(f->frame.Source(),a,59.94);
        auto next=f->frame.Key(102);next.analysisStride=2;next.cadenceSkipped=true;
        auto fresh=next;
        Assert::IsFalse(recovery.VerifyIntervening(f->frame.Source(),fresh));
        auto scanner=std::make_unique<SubtitleBoxDetector>();
        Assert::IsTrue(recovery.VerifyIntervening(f->frame.Source(),fresh,scanner.get()));
        Assert::IsTrue(fresh.interveningGlyphs && fresh.ink!=a.ink && !fresh.subtitleArProof.accepted &&
            !SubtitleBoxLookahead::NextIndependentAnalysis(a,fresh));
        Assert::IsTrue(SameAnalysisFrameIdentity(next.identity,fresh.glyphSupportIdentity));
        f->frame.Fill(900,1600,2940,2040,12);
        Assert::IsFalse(recovery.VerifyIntervening(f->frame.Source(),next,scanner.get()));
    }

    TEST_METHOD(HighRateVerifiedCueRechecksCompanionsContextAndErasure) {
        auto f=std::make_unique<CurrentExtractionFixture>();
        auto& frame=f->frame;
        SubtitleWorkerCueRecovery recovery;
        const auto key=[&](uint64_t n) {
            auto k=frame.Key(n);k.identity.captureTimestamp=n*166833;k.sharedPicture.identity=k.identity;
            return k;
        };
        for(uint64_t i:{101ull,102ull}) {
            auto c=f->sampler.Measure(frame.Source(),key(i),{},59.94);
            Assert::IsTrue(c.text.detected);
            recovery.Apply(frame.Source(),c,59.94);
        }
        auto current=key(103);
        frame.Fill(40,800,192,980,256);
        auto copy=recovery;
        const auto check=[&](SubtitleBoxObservation c) {auto trial=recovery;return trial.VerifyUnchanged(frame.Source(),c,59.94);};
        auto changed=current;changed.policyGeneration++;
        Assert::IsFalse(check(changed));
        changed=current;changed.discontinuity=true;Assert::IsFalse(check(changed));
        changed=current;changed.identity.sourceFrameNumber++;Assert::IsFalse(check(changed));
        changed=current;changed.sharedPicture.bounds.bottom++;Assert::IsFalse(check(changed));
        Assert::IsTrue(copy.VerifyUnchanged(frame.Source(),current,59.94));
        Assert::IsTrue(current.interveningGlyphs && current.text.detected &&
            !current.subtitleArProof.accepted && !current.text.provenSourcePanel.Valid());
        for(uint64_t n=104;n<=109;++n) {
            auto k=key(n);
            Assert::IsTrue(copy.VerifyUnchanged(frame.Source(),k,59.94)==(n<=108));
        }
        frame.Fill(800,60,850,140,568);
        Assert::IsFalse(check(key(103)));
        frame.Fill(800,60,850,140,12);
        frame.Fill(910,1490,960,1560,568);
        Assert::IsFalse(check(key(103)));
        frame.Fill(900,1400,2940,2040,12);
        Assert::IsFalse(check(key(103)));
    }

    TEST_METHOD(InterveningCaptionRequiresFreshInkAndUnbrokenSourceContext) {
        auto fixture=std::make_unique<CurrentExtractionFixture>();
        auto& frame=fixture->frame;
        SubtitleMeasurementSampler sampler;
        const auto key=[&](uint64_t n) {
            auto k=frame.Key(n);
            k.analysisStride=2;k.cadenceSkipped=(n%2==0);
            k.identity.captureTimestamp=n*166833;k.sharedPicture.identity=k.identity;
            SubtitleBoxLookahead::BindNativeGeometryHint(k);
            return k;
        };
        auto measure=[&](const SubtitleBoxObservation& k) {
            return sampler.Measure(frame.Source(),k,{},59.94);
        };
        const auto first=measure(key(101));
        Assert::IsTrue(first.text.detected && first.text.sourcePanel.Valid());
        frame.Fill(40,800,192,980,256);
        const auto second=measure(key(102));
        Assert::IsTrue(second.interveningGlyphs && second.text.detected && second.ink!=first.ink);
        Assert::IsFalse(second.barAuthority || second.independentBarAnalysis || second.text.provenSourcePanel.Valid());
        Assert::IsFalse(SubtitleBoxLookahead::NextIndependentAnalysis(first,second));
        auto reset=key(102);++reset.continuityGeneration;
        Assert::IsFalse(measure(reset).analyzed);
        reset=key(102);reset.discontinuity=true;
        Assert::IsFalse(measure(reset).analyzed);
        reset=key(102);++reset.policyGeneration;
        Assert::IsFalse(measure(reset).analyzed);
        reset=key(102);++reset.identity.sourceFormatGeneration;reset.sharedPicture.identity=reset.identity;
        Assert::IsFalse(measure(reset).analyzed);
        Assert::IsFalse(measure(key(104)).analyzed);
        frame.Fill(900,1600,2940,2040,12);
        Assert::IsFalse(measure(key(102)).text.detected);
    }

    TEST_METHOD(NativeHighRateCaptionComposesOnBothParitiesAndClearsOnFirstBlank) {
        char* path=nullptr;size_t length=0;
        _dupenv_s(&path,&length,"VP_NATIVE_CADENCE_REPLAY");
        const std::string root=path?path:"";std::free(path);
        if(root.empty()){Logger::WriteMessage("Set VP_NATIVE_CADENCE_REPLAY to replay the private 59.94 Hz capture.");return;}
        std::array<std::vector<uint8_t>,5> bytes;
        std::array<AnalysisLumaSource,5> sources;
        std::array<std::shared_ptr<std::vector<uint8_t>>,5> owners;
        std::array<SubtitleBoxObservation,5> keys,results;
        std::array<ActivePictureFrameIdentity,5> ids;
        SubtitleMeasurementWorker worker;
        for(int i=0;i<5;++i) {
            auto& k=keys[i];
            LoadCapturedSource(root,i+3,bytes[i],sources[i],k);
            Assert::AreEqual(uint64_t(973+i),k.identity.acceptedSequence);
            ids[i]=k.identity;k.analysisStride=2;k.cadenceSkipped=(i%2==1);
            SubtitleBoxLookahead::BindNativeGeometryHint(k);
        }
        for(int i=0;i<5;++i) {
            PreparedAnalysisFrame prepared;
            auto storage=std::make_shared<std::vector<uint8_t>>(std::move(bytes[i]));
            prepared.sourceOwner=storage;prepared.source=sources[i];prepared.domainKey=keys[i].identity.analysisDomainKey;
            prepared.domain=AnalysisFrameDomain::NativeYuv422;
            worker.SubmitPrepared(keys[i],prepared,{},59.94,{},false);
            // Keep test-side native reads alive independently of worker lifetime.
            owners[i]=std::move(storage);
        }
        for(int i=0;i<5;++i) {
            Assert::IsTrue(WaitForRead(worker,keys[i],results[i]));
            Assert::IsTrue(SameAnalysisFrameIdentity(ids[i],results[i].identity));
            Assert::IsTrue(results[i].interveningGlyphs==(i==1));
            if(i<3)Assert::IsTrue(SubtitleBoxLookahead::CanReuseMeasurement(results[i],ids[i],
                keys[i].width,keys[i].height,keys[i].policyGeneration,keys[i].continuityGeneration,false,{},keys[i].scriptHint));
        }
        Assert::IsTrue(SubtitleBoxLookahead::NextIndependentAnalysis(results[0],results[2]));
        SubtitleBoxPresentation tracker;
        SubtitleCutPastePresentation cutter;SubtitleLayoutAnchor anchor;
        SubtitleCutPasteGeometry first;uint64_t cue=0;
        for(int i=0;i<5;++i) {
            const auto& k=keys[i];
            auto p=SubtitleBoxLookahead::ResolveOwnedWindow(results.data()+i,ids.data()+i,5-i,k.policyGeneration,k.continuityGeneration);
            if(!p.available) {
                p.current=k;p.policyGeneration=k.policyGeneration;p.continuityGeneration=k.continuityGeneration;
                Assert::IsFalse(worker.TryPendingBar(p,tracker,250));
            }
            tracker.RefreshReferencePixels(p,sources[i],true);
            Assert::AreEqual(0u,tracker.ReferenceSampleCount());
            const auto text=tracker.Consume(p,250,1000./59.94);
            const auto move=CurrentExtractionFixture::Compose(cutter,anchor,text,p);
            if(i>=3) {Assert::IsFalse(text.detected || move.valid);continue;}
            Assert::IsTrue(text.detected && move.valid);
            if(!i){first=move;cue=text.cue;}
            Assert::AreEqual(cue,text.cue);
            Assert::IsTrue(CurrentExtractionFixture::SameRect(first.destination,move.destination));
        }
    }

    TEST_METHOD(NativeHighRatePhysicalBarsStayConsistentAcrossAnEdgeCrossingCaption) {
        char* path=nullptr;size_t length=0;
        _dupenv_s(&path,&length,"VP_NATIVE_CADENCE_PHYSICAL");
        const std::string root=path?path:"";std::free(path);
        if(root.empty()){Logger::WriteMessage("Set VP_NATIVE_CADENCE_PHYSICAL to replay the private crossed-edge capture.");return;}
        SubtitleMeasurementSampler sampler;
        SubtitleBoxPresentation tracker;SubtitleCutPastePresentation cutter;SubtitleLayoutAnchor anchor;
        SubtitleCutPasteGeometry first;uint64_t cue=0;
        // These consecutive packets contained an unchanged caption whose local
        // proof fails. Both frames independently have physical bar support.
        for(int i=0;i<2;++i) {
            std::vector<uint8_t> bytes;AnalysisLumaSource source;SubtitleBoxObservation k;
            LoadCapturedSource(root,i+3,bytes,source,k);
            Assert::AreEqual(uint64_t(7255+i),k.identity.acceptedSequence);
            k.analysisStride=2;k.cadenceSkipped=i==1;
            SubtitleBoxLookahead::BindNativeGeometryHint(k);
            const auto current=sampler.Measure(source,k,{},59.94);
            Assert::IsTrue(current.interveningGlyphs==(i==1));
            Assert::IsTrue(current.sharedNativePhysicalSupport && current.barEvidence.available);
            Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(current));
            Assert::IsTrue(SameAnalysisFrameIdentity(k.identity,current.glyphSupportIdentity));
            Assert::IsFalse(ProveCurrentSubtitleGlyphBacking(source,current.text,current.ink.get()).accepted);
            const auto preview=CurrentExtractionFixture::Preview(current);
            const auto text=tracker.Consume(preview,250,1000./59.94);
            const auto move=CurrentExtractionFixture::Compose(cutter,anchor,text,preview);
            Assert::IsTrue(text.detected && move.valid);
            if(!i){first=move;cue=text.cue;}
            Assert::AreEqual(cue,text.cue);
            Assert::IsTrue(CurrentExtractionFixture::SameRect(first.destination,move.destination));
        }
    }

    TEST_METHOD(BacklogRetirementRejectsPriorContinuityIncludingExactPositiveHandoff) {
        // Way-of-Life S132670 kept the frame identity and accepted planes
        // while its worker and consumer saw continuity 2 and 4 respectively.
        auto f=std::make_unique<TerminalCrossingFixture>();
        auto original=f->Key(132670);
        original.identity.sourceFrameNumber=136681;original.identity.captureTimestamp=505495123880;
        original.continuityGeneration=2;
        original.policyGeneration=2;
        original.sharedPicture.identity=original.identity;
        auto current=original;current.continuityGeneration=4;
        SubtitleMeasurementSampler sampler;
        const auto direct=sampler.Measure(f->Source(),original,{},24);
        Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(direct));
        SubtitleMeasurementWorker worker;
        auto waitFor=[&](const SubtitleBoxObservation& key,const SubtitleBoxObservation& measured) {
            worker.Submit(key,[measured](SubtitleMeasurementSampler&,const SubtitleBarTrackingReference&){return measured;});
            SubtitleBoxObservation ready;
            const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(3);
            while(!worker.TryRead(key,ready) && std::chrono::steady_clock::now()<until)std::this_thread::yield();
            Assert::IsTrue(ready.analyzed);
            Assert::AreEqual(key.continuityGeneration,ready.continuityGeneration);
        };
        waitFor(original,direct);
        SubtitleBoxObservation result;
        Assert::IsFalse(worker.TryRead(current,result,true,nullptr,nullptr,1));
        auto inspected=original;
        auto& hint=inspected.sharedPicture.inspectionCandidate;
        hint.valid=true;hint.originIdentity=original.identity;hint.originIdentity.acceptedSequence-=4;
        hint.bounds=original.sharedPicture.bounds;hint.bounds.trustedBarAxes=ActivePictureBounds::BarAxes::NONE;
        hint.policyGeneration=2;hint.continuityGeneration=2;hint.nativeGeometryRevision=1;
        inspected.sharedPicture.bounds={};
        const auto nominated=sampler.Measure(f->Source(),inspected,{},24);
        Assert::IsTrue(SubtitleBoxLookahead::CanDrawInspectedCaption(nominated,original,1));
        Assert::IsFalse(SubtitleBoxLookahead::CanDrawInspectedCaption(nominated,current,1));
        waitFor(inspected,nominated);
        Assert::IsFalse(worker.TryRead(current,result,true,nullptr,nullptr,1));
        const auto fresh=sampler.Measure(f->Source(),current,{},24);
        waitFor(current,fresh);
        Assert::IsTrue(worker.TryRead(current,result,true,nullptr,nullptr,1));
        Assert::AreEqual(uint64_t(4),result.continuityGeneration);
        Assert::IsFalse(result.inspectionCandidateUsed);
        worker.Submit(current,[fresh](SubtitleMeasurementSampler&,const SubtitleBarTrackingReference&){return fresh;});
        const auto counts=worker.TakeDiagnostics();
        Assert::AreEqual(uint64_t(3),counts.submitted);
        Assert::AreEqual(uint64_t(3),counts.completedJobs);
        Assert::AreEqual(uint64_t(1),counts.deduplicated);
    }
    TEST_METHOD(DisplayedCueRechecksWholeSearchOnRejectedCardAndExtraRow) {
        // Run the production detector on each moving native source. Inject only
        // the two logged grouping failures; their exact HDMI rasters are absent.
        // The current raw/owned masks and all recovery samples stay native.
        for(int variant=0;variant<15;++variant) {
            auto f=std::make_unique<TerminalCrossingFixture>();
            if(variant!=1 && variant!=8) f->Fill(1200,1630,2700,1800,12); // single-line source
            f->Fill(0,276,3840,1650,130);
            f->Fill(0,1650,940,1884,130);f->Fill(2890,1650,3840,1884,130);
            // A stable disconnected highlight in the picture-side search band.
            f->Fill(1800,1580,1812,1592,568);
            SubtitleMeasurementSampler sampler;
            std::array<SubtitleBoxObservation,3> acquisition;
            for(int i=0;i<3;++i)acquisition[i]=sampler.Measure(f->Source(),f->Key(98+i),{},24);
            auto preview=SubtitleBoxLookahead::Resolve(acquisition.data(),acquisition.size(),11,21);
            SubtitleBoxPresentation tracker;
            SubtitleCutPastePresentation cutter;
            SubtitleLayoutAnchor anchor;
            const SubtitleBoxPadding padding{75,35,25};
            auto draw=[&](const SubtitleBoxPreview& p,const SubtitleBoxResult& text) {
                auto move=cutter.Consume(text,p,padding,10);
                move=ApplySubtitleTextReduction(FitSubtitleToVisiblePicture(move,{0,276,3840,1884},10),30,padding,true,false);
                move=anchor.Consume(move,text,p,padding,10,false);
                ConstrainSubtitleCleanupToBacking(move);return move;
            };
            auto accepted=tracker.Consume(preview,250,1000.0/24);
            Assert::IsTrue(accepted.detected && accepted.sourcePanel.Valid());
            const auto originalMove=draw(preview,accepted);
            Assert::IsTrue(originalMove.valid);
            for(int i=1;i<3;++i) {
                auto p=SubtitleBoxLookahead::Resolve(&acquisition[i],3-i,11,21);
                auto text=tracker.Consume(p,250,1000.0/24);
                Assert::IsTrue(draw(p,text).valid);
            }
            SubtitleBackedCueShadow::Seed seed;
            Assert::IsTrue(SubtitleBackedCueShadow::ExtractAccepted(preview,accepted,seed));
            SubtitleDisplayedRecovery recovery;recovery.Learn(seed);
            f->Fill(190,800,490,950,155); // moving picture under the ink threshold
            if(variant==2 || variant==10)f->Fill(976,1824,1020,1924,12); // erase glyph
            if(variant==3)f->Fill(1850,234,1874,260,568); // opposite-bar addition
            if(variant==4)f->Fill(1300,1810,1490,1822,180); // disturbed backing
            if(variant==5)f->Fill(1040,1850,1048,1870,568); // changed existing character
            if(variant==6)f->Fill(900,1812,912,1894,568); // appended mark outside card
            if(variant==8)f->Fill(1780,1570,1830,1610,12); // changed backing at extra row
            // This detached picture highlight is far from every caption and
            // is entirely surrounded by midtone source pixels, including its
            // exterior. A new bright mark in a black bar must still fail.
            if(variant==11)f->Fill(1850,1580,1862,1592,568);
            if(variant==12)f->Fill(1020,1860,1024,1864,568); // punctuation in a row's inter-letter gap
            if(variant==13)for(int y=1822;y<1926;++y)for(int x=976;x<1020;++x)
                if((f->words[size_t(y)*f->Width+x]>>6)>450)f->SetY(x,y,180); // replace a complete glyph's cores by gray
            if(variant==14) {
                // A real added character changes a strong current cue. Even
                // if a later incomplete input again resembles the old prefix,
                // that previous displayed cue can no longer authorize reuse.
                f->Fill(2868,1824,2880,1924,568);
                auto addition=sampler.Measure(f->Source(),f->Key(101),{},24);
                Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(addition));
                Assert::IsTrue(addition.text.signature!=seed.cue.signature);
                Assert::IsFalse(recovery.Apply(f->Source(),addition,24));
                f->Fill(2868,1824,2880,1924,12);
            }
            auto key=f->Key(variant==14?102:101);
            auto current=sampler.Measure(f->Source(),key,{},24);
            current.text.detected=variant==9 || variant==10 || variant==12;
            if(variant==1 || variant==8) {
                Assert::AreEqual(2,current.text.lineCount);
                current.text.lineBounds[2]={1776,1564,1836,1620};
                current.text.lineCount=3;current.text.diagnosticReason="unbounded-current-cue";
            } else if(variant==9 || variant==10 || variant==12) {
                current.text.lineBounds[0].left+=4;current.text.bounds.left+=4;
            } else {
                current.text={};current.text.topSearchComplete=current.text.bottomSearchComplete=true;
                current.text.diagnosticReason="card-background-not-dark";
            }
            if(!current.text.detected) {
                current.sharedProbeDetected=current.text.lineCount>0;
                current.sharedNativePhysicalSupport=current.glyphLocalTop=current.glyphLocalBottom=false;
                current.glyphLocalVerifiedBounds={};current.glyphSupportIdentity={};
                current.glyphSupportPolicy=current.glyphSupportContinuity=0;
                current.glyphSupportTop=current.glyphSupportBottom=0;
            }
            if(variant==14)current.text.diagnosticReason="partial-current-cue";
            if(variant==7)++current.continuityGeneration;
            const bool recovered=recovery.Apply(f->Source(),current,24);
            if(variant<2 || variant==9 || variant==11) {
                Assert::IsTrue(recovered);
                Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(current));
                Assert::IsTrue(SameAnalysisFrameIdentity(current.identity,current.glyphSupportIdentity));
                Assert::IsTrue(SubtitleBoxLookahead::SameLine(accepted.bounds,current.text.bounds,0));
                Assert::IsFalse(current.text.provenSourcePanel.Valid());
                Assert::IsFalse(current.text.cleanupEstimate.Valid());
                Assert::IsTrue(current.ink.get()!=seed.ink.get());
                AttachCanonicalSubtitleContinuityInk(current,f->Source());
                auto p=SubtitleBoxLookahead::Resolve(&current,1,11,21);
                for(int repeat=0;repeat<3;++repeat) {
                    auto presented=tracker.Consume(p,250,repeat?1000.0/60:1000.0/24);
                    Assert::AreEqual(accepted.cue,presented.cue);
                    const auto move=draw(p,presented);
                    Assert::IsTrue(move.valid);
                    Assert::IsTrue(SubtitleBoxLookahead::SameLine(originalMove.destination,move.destination,0));
                    Assert::AreEqual(originalMove.glyphTranslateX,move.glyphTranslateX);
                    Assert::AreEqual(originalMove.glyphTranslateY,move.glyphTranslateY);
                }
            } else {
                Assert::IsFalse(recovered);
                Assert::IsTrue(current.text.detected==(variant==10 || variant==12));
            }
        }
    }
    TEST_METHOD(WidenedOneLineThenRejectedCardRequiresCurrentGlyphsAndBacking) {
        // The original HDMI pixels are unavailable. The small P210 scene has a real
        // measured card and a moving, lit, unbacked object. Assign only its sampled
        // native ink to the reported widened row, then inject the zero-row decision.
        enum class Change { None, Erased, ExtraCharacter, ChangedBacking, ChangedContext,
            WorkLimit, Expired, ExtraCharacterDuringWidening, SignatureCollision, DenseScenery, BackedPoint, NarrowMarginPoint,
            NarrowMarginDuringWidening, MarkAtCardDuringMiss, AttachedPointDuringWidening, TinyPointDuringWidening,
            RemoteMovieEdge, RemoteBackedPointDuringWidening, RemoteBackedPointDuringMiss,
            RemoteMovieEdgeDuringMiss, RemoteThinRingDuringWidening,
            NewPointOnMovingScene, ShiftedPointOnMovingScene, NewLetterOnMovingScene, TranslatedOpenScene, RasterEdgeBackedPoint, BottomRowBackedPoint,
            OpenSecondWidening, BackedSecondWidening, OpenSecondMarkOnMiss, NovelSecondMark, BackedSecondMarkOnMiss, NovelBackedSecondMark, RemoteScenery, SceneryWithNewPunctuation,
            SceneryWithTransientPunctuation, SceneryWithSecondRow, SceneryWithRemoteCard, SceneryWithBlank,
            SceneryWithChangedStroke, SceneryWithSlitInBacking, SceneryWithNewSubgridBacking };
        for(const auto change:{Change::None,Change::Erased,Change::ExtraCharacter,Change::ChangedBacking,
                Change::ChangedContext,Change::WorkLimit,Change::Expired,Change::ExtraCharacterDuringWidening,
                Change::SignatureCollision,Change::DenseScenery,Change::BackedPoint,Change::NarrowMarginPoint,
                Change::NarrowMarginDuringWidening,Change::MarkAtCardDuringMiss,Change::AttachedPointDuringWidening,
                Change::TinyPointDuringWidening,Change::RemoteMovieEdge,Change::RemoteBackedPointDuringWidening,
                Change::RemoteBackedPointDuringMiss,Change::RemoteMovieEdgeDuringMiss,Change::RemoteThinRingDuringWidening,
                Change::NewPointOnMovingScene,Change::ShiftedPointOnMovingScene,Change::NewLetterOnMovingScene,Change::RasterEdgeBackedPoint,Change::BottomRowBackedPoint,
                Change::TranslatedOpenScene,Change::OpenSecondWidening,Change::BackedSecondWidening,
                Change::OpenSecondMarkOnMiss,Change::NovelSecondMark,Change::BackedSecondMarkOnMiss,
                Change::NovelBackedSecondMark,Change::RemoteScenery,Change::SceneryWithNewPunctuation,
                Change::SceneryWithTransientPunctuation,Change::SceneryWithSecondRow,Change::SceneryWithRemoteCard,
                Change::SceneryWithBlank,Change::SceneryWithChangedStroke,Change::SceneryWithSlitInBacking,Change::SceneryWithNewSubgridBacking}) {
            auto f=std::make_unique<TerminalCrossingFixture>();
            f->Fill(0,0,f->Width,f->Height,12);
            f->Fill(0,276,3840,1884,180);
            f->Fill(1650,1784,2184,1884,12);
            const auto letter=[&](int x) {
                f->Fill(x,1824,x+32,1920,568);
                f->Fill(x+8,1832,x+24,1912,12);
            };
            for(int i=0;i<8;++i)letter(1708+52*i+(i==7?20:0));
            // At S1159 and S1413 the native verifier found a raw run at x2472,y1840
            // beyond both the displayed and newly measured rows. An open movie edge
            // and a period on a separate black card both have two dark lateral flanks.
            const auto remoteMark=[&](int x,bool backed,bool thinRing=false) {
                if(backed) {
                    if(thinRing)f->Fill(x-1,1836,x+10,1847,12);
                    else f->Fill(x-24,1812,x+32,1872,12);
                    f->Fill(x,1837,x+9,1846,568);
                } else {
                    f->Fill(x-12,1840,x+16,1848,12);
                    f->Fill(x,1832,x+4,1856,568);
                }
            };
            // Preserve adjacent scene features while moving them eight native pixels.
            // An authored black-backed mark can move with this scene or first appear
            // on the uncertain source, despite a strong local translation match.
            const bool movingScene=change==Change::NewPointOnMovingScene || change==Change::ShiftedPointOnMovingScene ||
                change==Change::NewLetterOnMovingScene || change==Change::TranslatedOpenScene;
            const auto paintMovingScene=[&](bool shifted) {
                if(!movingScene)return;
                const int dx=shifted?8:0;
                f->Fill(1316,1736,1584,1884,180);
                for(int row=0;row<12;++row)for(int col=0;col<21;++col) {
                    const int x=1320+12*col+dx,y=1736+12*row;
                    if((col*7+row*13+row*col)%7<3)f->Fill(x,y,x+8,y+8,12);
                }
                for(int i=0;i<9;++i) {
                    const int x=1360+20*i+dx,y=1780+4*((i*7)%11);
                    f->Fill(x-4,y-8,x+8,y+16,12);
                    f->Fill(x,y-12,x+4,y+20,568);
                }
                remoteMark(1480+dx,false);
                if(change==Change::ShiftedPointOnMovingScene || (shifted && change==Change::NewPointOnMovingScene))
                    remoteMark(1480+dx,true,true);
                if(shifted && change==Change::NewLetterOnMovingScene) {
                    f->Fill(1473+dx,1818,1503+dx,1870,12);
                    f->Fill(1480+dx,1828,1486+dx,1860,568);
                    f->Fill(1480+dx,1854,1496+dx,1860,568);
                }
            };
            paintMovingScene(false);
            // S273 and S559 had the same second-width rejection. The mark
            // continues vertically into the moving, already grouped object and has
            // dim native pixels on the left and black on the right at y1876.
            const auto secondFlank=[&](bool closed,bool previous) {
                const int dx=previous?-12:0,dy=previous?4:0;
                const auto rect=[&](int l,int t,int r,int b,int value) {
                    f->Fill(l+dx,t+dy,r+dx,(std::min)(b+dy,1884),value);
                };
                // Independent native shadows travel with the small bright end of the object.
                for(int k=0;k<4;++k) {
                    rect(2225+8*k,1851+(k%2)*6,2231+8*k,1859+(k%2)*6,12);
                }
                rect(2248,1848,2260,1876,568);
                rect(2236,1873,2248,1879,50);
                rect(2236,1880,2248,1882,50);
                rect(2256,1873,2272,1882,12);
                if(closed)rect(2247,1874,2257,1881,12);
                rect(2248,1876,2256,1880,568);
            };
            // Reproduce the fourth strong source in all three 11:52 visits. Three native
            // grid cells are bright on the movie side, well outside the caption. Its
            // dark and dim flanks share a corner with an exposed lighter movie region.
            // Two unrelated moving features also change size and position on this sequence.
            const auto paintExterior=[&](int phase) {
                if(change<Change::RemoteScenery)return;
                f->Fill(2752,1768,3128,1856,180);
                f->Fill(664,1792,828,1868,180);
                const int tip=2928+16*phase;
                if(phase>=3) {
                    f->Fill(tip-12,1792,tip,1801,50);
                    f->Fill(tip+12,1792,tip+28,1801,12);
                }
                f->Fill(tip,1796,tip+12,1804,568);
                f->Fill(tip+4,1804,tip+14,1813,568);
                f->Fill(2772+8*phase,1813,2780+10*phase,1836,568);
                f->Fill(718-7*phase,1820,740-6*phase,1829,568);
                if(change==Change::SceneryWithNewSubgridBacking) {
                    if(phase==4)f->Fill(3073,1861,3083,1871,12);
                    f->Fill(3074,1862,3082,1870,568);
                }
            };
            const auto backedPeriod=[&](int x) {
                // A one-native-pixel opaque rim falls between sampled columns and rows.
                f->Fill(x-1,1859,x+9,1869,12);
                f->Fill(x,1860,x+8,1868,568);
            };
            paintExterior(-1);
            const auto remoteRawOnly=[&](const SubtitleInkSnapshot& ink,int x) {
                const auto row=std::lower_bound(ink.sourceRows.begin(),ink.sourceRows.end(),1840);
                if(row==ink.sourceRows.end() || *row!=1840)return false;
                const int index=int(row-ink.sourceRows.begin());
                return ink.Get(x/ink.step,index) && !ink.Get(x/ink.step,index,true);
            };
            const auto appendCharacter=[&] {
                // Detached black-backed character beside the original card on the same line.
                f->Fill(2208,1784,2280,1884,12);
                letter(2224);
            };
            SubtitleMeasurementSampler sampler;
            SubtitleBoxPresentation tracker;
            SubtitleCutPastePresentation cutter;
            SubtitleLayoutAnchor anchor;
            const SubtitleBoxPadding padding{75,35,25};
            const auto draw=[&](const SubtitleBoxPreview& p,const SubtitleBoxResult& cue) {
                auto move=cutter.Consume(cue,p,padding,10);
                move=ApplySubtitleTextReduction(FitSubtitleToVisiblePicture(move,{0,276,3840,1884},10),30,padding,true,false);
                move=anchor.Consume(move,cue,p,padding,10,false);
                ConstrainSubtitleCleanupToBacking(move);
                return move;
            };
            const auto first=sampler.Measure(f->Source(),f->Key(3235),{},24);
            auto preview=SubtitleBoxLookahead::Resolve(&first,1,11,21);
            const auto original=tracker.Consume(preview,250,1000./24);
            const auto originalMove=draw(preview,original);
            Assert::IsTrue(originalMove.valid);
            Assert::AreEqual(1698,original.bounds.left);
            Assert::AreEqual(2134,original.bounds.right);
            SubtitleBackedCueShadow::Seed seed;
            Assert::IsTrue(SubtitleBackedCueShadow::ExtractAccepted(preview,original,seed));
            SubtitleDisplayedRecovery recovery;
            recovery.Learn(seed);
            for(int i=3236;i<=3241;++i) {
                auto clean=sampler.Measure(f->Source(),f->Key(i),{},24);
                Assert::IsFalse(recovery.Apply(f->Source(),clean,24));
                preview=SubtitleBoxLookahead::Resolve(&clean,1,11,21);
                Assert::AreEqual(original.cue,tracker.Consume(preview,250,1000./24).cue);
            }
            const int rights[]={2258,2270,2282,2290};
            int sequence=3242;
            const int count=change==Change::Expired?10:4;
            for(int i=0;i<count;++i,++sequence) {
                const int right=rights[(std::min)(i,3)], x=right-22;
                f->Fill(2184,1780,2310,1884,180);
                f->Fill(x,1824,x+12,1876,568);
                if(change==Change::ExtraCharacterDuringWidening && i==2) {
                    appendCharacter();
                    f->Fill(x,1824,x+12,1876,568);
                }
                if(change==Change::NarrowMarginDuringWidening && i==2) {
                    f->Fill(2208,1856,2244,1882,12);
                    f->Fill(2233,1868,2242,1877,568);
                }
                if(i==2 && (change==Change::AttachedPointDuringWidening || change==Change::TinyPointDuringWidening)) {
                    f->Fill(2184,1856,2202,1882,12);
                    const int size=change==Change::TinyPointDuringWidening?3:9;
                    f->Fill(2184,1868,2184+size,1868+size,568);
                }
                f->Fill(2416,1800,2560,1876,180);
                const int remoteX=2472+4*i;
                const bool thinRing=change==Change::RemoteThinRingDuringWidening;
                const bool remotePeriod=(change==Change::RemoteBackedPointDuringWidening || thinRing) && i==2;
                const bool remoteEdge=change==Change::RemoteMovieEdge || change==Change::RemoteMovieEdgeDuringMiss;
                if(remotePeriod || remoteEdge)remoteMark(remoteX,remotePeriod,thinRing);
                const bool secondEdge=i==1 && (change==Change::OpenSecondWidening ||
                    change==Change::BackedSecondWidening || change==Change::OpenSecondMarkOnMiss ||
                    change==Change::NovelSecondMark || change==Change::BackedSecondMarkOnMiss || change==Change::NovelBackedSecondMark);
                const bool priorEdge=i==0 && (change==Change::OpenSecondWidening ||
                    change==Change::BackedSecondWidening || change==Change::OpenSecondMarkOnMiss || change==Change::BackedSecondMarkOnMiss);
                if(i==0 && (change==Change::NovelSecondMark || change==Change::NovelBackedSecondMark))f->Fill(2220,1856,2276,1884,180);
                if(priorEdge || secondEdge)secondFlank(secondEdge && (change==Change::BackedSecondWidening || change==Change::NovelBackedSecondMark),priorEdge);
                paintExterior(i);
                if(i==3 && change==Change::SceneryWithTransientPunctuation)backedPeriod(2228);
                auto widened=sampler.Measure(f->Source(),f->Key(sequence),{},24);
                Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(widened));
                auto currentInk=std::make_shared<SubtitleInkSnapshot>(*widened.ink);
                unsigned owned=0;
                for(int row=0;row<currentInk->height;++row) {
                    const int y=currentInk->sourceRows[row];
                    if(y<1824 || (y>=1876 && !(secondEdge && y==1876) && !(priorEdge && y<=1880)))continue;
                    for(int col=(x+currentInk->step-1)/currentInk->step;col*currentInk->step<x+12;++col) {
                        if(!currentInk->Get(col,row))continue;
                        const size_t bit=size_t(row)*currentInk->width+col;
                        currentInk->ownedInk[bit/64]|=uint64_t{1}<<(bit%64);
                        ++owned;
                    }
                }
                Assert::IsTrue(owned>0);
                widened.ink=currentInk;
                if(secondEdge) {
                    const auto it=std::lower_bound(currentInk->sourceRows.begin(),currentInk->sourceRows.end(),1876);
                    Assert::IsTrue(it!=currentInk->sourceRows.end() && *it==1876);
                    for(int cx:{2248,2252})Assert::IsTrue(currentInk->Get(cx/currentInk->step,int(it-currentInk->sourceRows.begin()),true));
                }
                if(remotePeriod || remoteEdge) {
                    Assert::IsTrue(remoteX>right);
                    Assert::IsTrue(remoteRawOnly(*widened.ink,remoteX));
                }
                // The recorded changed-ownership rejection proves a different grouping signature.
                if(change!=Change::SignatureCollision)widened.text.signature[0]^=1;
                widened.text.bounds.right=widened.text.lineBounds[0].right=widened.text.anchor.right=right;
                Assert::IsFalse(recovery.Apply(f->Source(),widened,24));
                Assert::AreEqual(right,widened.text.bounds.right);
                AttachCanonicalSubtitleContinuityInk(widened,f->Source());
                preview=SubtitleBoxLookahead::Resolve(&widened,1,11,21);
                const auto held=tracker.Consume(preview,250,1000./24);
                if(change==Change::None) {
                    Assert::IsTrue(held.detected && held.held);
                    Assert::AreEqual(original.cue,held.cue);
                    Assert::AreEqual(original.bounds.right,held.bounds.right);
                    SubtitleBackedCueShadow::Seed rejected;
                    Assert::IsFalse(SubtitleBackedCueShadow::ExtractAccepted(preview,held,rejected));
                }
            }
            f->Fill(2184,1780,2310,1934,12);
            f->Fill(2184,1780,2310,1884,180);
            f->Fill(2416,1800,2560,1876,180);
            if(change==Change::RemoteBackedPointDuringMiss || change==Change::RemoteMovieEdgeDuringMiss)
                remoteMark(2488,change==Change::RemoteBackedPointDuringMiss);
            paintMovingScene(true);
            paintExterior(4);
            if(change==Change::SceneryWithTransientPunctuation)f->Fill(2227,1859,2237,1869,180);
            if(change==Change::SceneryWithNewPunctuation)backedPeriod(2228);
            if(change==Change::SceneryWithRemoteCard)backedPeriod(3076);
            if(change==Change::SceneryWithSlitInBacking) {
                f->Fill(2208,1848,2256,1880,12);
                f->Fill(2228,1860,2236,1868,568);
                // A single lit native scanline crosses an otherwise opaque plate.
                f->Fill(2236,1864,2256,1865,180);
            }
            if(change==Change::SceneryWithSecondRow) {
                f->Fill(1800,1588,2032,1740,12);
                for(int x=1824;x<1996;x+=48) {
                    f->Fill(x,1612,x+20,1716,568);
                    f->Fill(x+4,1620,x+16,1708,12);
                }
            }
            if(change==Change::SceneryWithBlank)f->Fill(1650,1784,2184,1934,12);
            if(change==Change::SceneryWithChangedStroke)f->Fill(1708,1824,1740,1920,12);
            if(change==Change::OpenSecondMarkOnMiss || change==Change::BackedSecondMarkOnMiss) {
                f->Fill(2248,1824,2260,1876,568);
                secondFlank(change==Change::BackedSecondMarkOnMiss,false);
            }
            if(change==Change::RasterEdgeBackedPoint) {
                // The omitted flank extends beyond x0. A dark sampled border
                // still separates this new punctuation from the visible movie.
                f->Fill(0,1856,20,1884,12);
                f->Fill(4,1868,12,1877,568);
            }
            if(change==Change::BottomRowBackedPoint) {
                // A short backed mark terminating with the movie. The black
                // native lip can be much thinner than the 4-pixel ink grid.
                f->Fill(2226,1877,2248,1884,12);
                f->Fill(2228,1879,2244,1883,568);
            }
            if(change==Change::Erased)f->Fill(1650,1784,2184,1934,12);
            if(change==Change::ChangedBacking)f->Fill(1650,1784,2184,1824,180);
            if(change==Change::ExtraCharacter)appendCharacter();
            if(change==Change::MarkAtCardDuringMiss) {
                // One-sided dark flank immediately beside the already measured card.
                // Unresolved ink on the missing source cannot authorize the old row.
                f->Fill(2184,1856,2202,1882,12);
                f->Fill(2184,1868,2194,1877,568);
            }
            if(change==Change::BackedPoint || change==Change::NarrowMarginPoint) {
                // The narrower card has two actual black pixels beyond the last white
                // pixel, which a four-pixel horizontal detector grid can entirely miss.
                const int cardRight=change==Change::NarrowMarginPoint?2244:2256;
                f->Fill(2208,1856,cardRight,1882,12);
                f->Fill(2233,1868,2242,1877,568);
            }
            if(change==Change::DenseScenery) {
                // These complete independent bright runs exceed the finite lateral sampling budget.
                for(int x=320;x<1536;x+=8)f->Fill(x,1784,x+4,1884,568);
            }
            for(int miss=0;miss<2;++miss,++sequence) {
                auto current=sampler.Measure(f->Source(),f->Key(sequence),{},24);
                if(current.ink) {
                    auto raw=std::make_shared<SubtitleInkSnapshot>(*current.ink);
                    std::fill(raw->ownedInk.begin(),raw->ownedInk.end(),uint64_t{});
                    current.ink=raw;
                }
                if(change==Change::RemoteBackedPointDuringMiss || change==Change::RemoteMovieEdgeDuringMiss)
                    Assert::IsTrue(current.ink && remoteRawOnly(*current.ink,2488));
                if(movingScene)Assert::IsTrue(current.ink && remoteRawOnly(*current.ink,1488));
                if(change==Change::SceneryWithNewSubgridBacking) {
                    // Every grid point around the static core is identical, even though a
                    // new one-native-pixel opaque border now encloses it on all four sides.
                    for(int y=1856;y<=1876;y+=4) {
                        auto it=std::lower_bound(current.ink->sourceRows.begin(),current.ink->sourceRows.end(),y);
                        Assert::IsTrue(it!=current.ink->sourceRows.end() && *it==y);
                        const int row=int(it-current.ink->sourceRows.begin());
                        for(int x=3068;x<=3088;x+=4) {
                            const int col=x/current.ink->step;
                            Assert::IsTrue(current.ink->Get(col,row)==first.ink->Get(col,row));
                            Assert::IsTrue(current.ink->Black(col,row)==first.ink->Black(col,row));
                        }
                    }
                }
                current.text={}; current.text.topSearchComplete=current.text.bottomSearchComplete=true;
                current.text.diagnosticReason="card-background-not-dark";
                current.sharedProbeDetected=current.sharedNativePhysicalSupport=current.glyphLocalTop=current.glyphLocalBottom=false;
                current.glyphLocalVerifiedBounds={};current.glyphSupportIdentity={};
                if(change==Change::ChangedContext)++current.continuityGeneration;
                if(change==Change::WorkLimit)current.text.workLimit=true;
                const bool recovered=recovery.Apply(f->Source(),current,24);
                // These movie objects are drawn with exposed native margins. Their backed
                // twins use the same movements or appear at the same positions. Only the
                // current pixels in each source distinguish the two kinds of input.
                const bool sameCue=change==Change::None || change==Change::SignatureCollision ||
                    change==Change::RemoteMovieEdgeDuringMiss || change==Change::TranslatedOpenScene ||
                    change==Change::OpenSecondMarkOnMiss || change==Change::NovelSecondMark ||
                    change==Change::RemoteMovieEdge || change==Change::OpenSecondWidening || change==Change::RemoteScenery;
                Assert::IsTrue(recovered==(sameCue && miss==0));
                if(!recovered)continue;
                Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(current));
                Assert::IsTrue(SameAnalysisFrameIdentity(current.identity,current.glyphSupportIdentity));
                Assert::IsTrue(SubtitleBoxLookahead::SameLine(original.bounds,current.text.bounds,0));
                Assert::IsFalse(current.text.provenSourcePanel.Valid() || current.text.cleanupEstimate.Valid());
                AttachCanonicalSubtitleContinuityInk(current,f->Source());
                preview=SubtitleBoxLookahead::Resolve(&current,1,11,21);
                for(int repeat=0;repeat<3;++repeat) {
                    const auto presented=tracker.Consume(preview,250,repeat?1000./60:1000./24);
                    Assert::AreEqual(original.cue,presented.cue);
                    const auto move=draw(preview,presented);
                    Assert::IsTrue(move.valid && SubtitleBoxLookahead::SameLine(originalMove.destination,move.destination,0));
                    Assert::AreEqual(originalMove.glyphTranslateX,move.glyphTranslateX);
                    Assert::AreEqual(originalMove.glyphTranslateY,move.glyphTranslateY);
                }
            }
        }
        Logger::WriteMessage("native-widened-card=2258,2270,2282,2290; current-only rescue; single use; changed and competing cue controls verified");
    }
    TEST_METHOD(OhDearCapturedSourcesIndependentlyReproduceWideningAndRecovery) {
        char* value=nullptr;size_t length=0;
        _dupenv_s(&value,&length,"VP_NATIVE_OH_DEAR_REPLAY");
        const std::string root=value?value:"";std::free(value);
        if(root.empty()) {
            Logger::WriteMessage("Private Oh dear native frames unavailable");
            return;
        }
        // These are two distinct captured sources and one bit-identical cadence
        // repeat. Start cold for each; neither missing source was captured.
        for(int frame:{1,2,3}) {
            std::vector<uint8_t> bytes;
            AnalysisLumaSource src;
            SubtitleBoxObservation key;
            LoadCapturedSource(root,frame,bytes,src,key);
            src.generation=key.identity.transportGeneration;
            const bool wide=frame!=3;
            Assert::AreEqual(uint64_t(wide?1415:1445),key.identity.acceptedSequence);
            Assert::AreEqual(uint64_t(wide?7154:7184),key.identity.sourceFrameNumber);
            SubtitleMeasurementSampler sampler;
            const auto current=sampler.Measure(src,key,{},24000./1001.);
            Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(current));
            Assert::AreEqual(1,current.text.lineCount);
            const SubtitleBoxRect expected{1698,1814,wide?2282:2134,1930};
            Assert::IsTrue(SubtitleBoxLookahead::SameLine(expected,current.text.bounds,0));
            Assert::IsTrue(current.text.provenSourcePanel.Valid()==!wide);
            Assert::IsTrue(bool(current.ink));
            const auto& ink=*current.ink;
            const auto it=std::lower_bound(ink.sourceRows.begin(),ink.sourceRows.end(),1840);
            Assert::IsTrue(it!=ink.sourceRows.end() && *it==1840);
            const int row=int(it-ink.sourceRows.begin());
            Assert::IsTrue(ink.Get(2492/ink.step,row)==wide);
            Assert::IsFalse(ink.Get(2492/ink.step,row,true));
        }
    }
    TEST_METHOD(OhDearCapturedWideningsAndRestoredSourcesMeasureIndependently) {
        char* value=nullptr;size_t length=0;
        _dupenv_s(&value,&length,"VP_NATIVE_OH_DEAR_CAPTURE_ROOT");
        const std::string root=value?value:"";std::free(value);
        if(root.empty()) {
            Logger::WriteMessage("Captured Oh dear source timeline unavailable");
            return;
        }
        // These are independently identified HDMI sources from different visits.
        // The second/fourth widened sources and the missed source were not saved.
        struct Capture { const char* folder;int file;uint64_t source,frame;int right; };
        const Capture captures[]={
            {"live-evidence-1055",1,10967,10971,2258},
            {"live-recurrence-1125/analysis-20261201-112521-39080-2",1,560,565,2282},
            {"live-recurrence-1024",1,28562,34301,2134},
            {"live-recurrence-1152/analysis-20261201-115307-37540-2",1,126,948,2134},
            {"live-recurrence-1152/analysis-20261201-115307-37540-2",2,127,949,2134},
            {"live-recurrence-1152/analysis-20261201-115307-37540-2",5,147,969,2134}
        };
        for(const auto& c:captures) {
            std::vector<uint8_t> data;AnalysisLumaSource source;SubtitleBoxObservation key;
            LoadCapturedSource(root+"/"+c.folder,c.file,data,source,key);
            Assert::AreEqual(c.source,key.identity.acceptedSequence);
            Assert::AreEqual(c.frame,key.identity.sourceFrameNumber);
            source.generation=key.identity.transportGeneration;
            SubtitleMeasurementSampler sampler;
            const auto current=sampler.Measure(source,key,{},24000./1001.);
            Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(current));
            Assert::IsTrue(SameAnalysisFrameIdentity(current.identity,key.identity));
            Assert::AreEqual(1,current.text.lineCount);
            Assert::IsTrue(SubtitleBoxLookahead::SameLine(current.text.bounds,{1698,1814,c.right,1930},0));
        }
    }
    TEST_METHOD(FiniteCrossingCardRecapturesCurrentGlyphsAndRejectsChangedText) {
        for(int variant=0;variant<11;++variant) {
            auto f=std::make_unique<TerminalCrossingFixture>();
            f->Fill(0,0,f->Width,f->Height,12);
            f->Fill(0,276,3840,1884,180);
            f->Fill(1650,1784,2184,1884,12);
            const auto letter=[&](int x,int y) {
                f->Fill(x,y,x+32,y+96,568);f->Fill(x+8,y+8,x+24,y+88,12);
            };
            for(int j=0;j<8;++j)letter(1708+52*j,1824);
            SubtitleMeasurementSampler sampler;
            std::array<SubtitleBoxObservation,3> acquired;
            for(int i=0;i<3;++i)acquired[i]=sampler.Measure(f->Source(),f->Key(100+i),{},24);
            auto p=SubtitleBoxLookahead::Resolve(acquired.data(),3,11,21);
            SubtitleBoxPresentation tracker;const auto text=tracker.Consume(p,250,1000./24);
            SubtitleCutPastePresentation cutter;
            SubtitleLayoutAnchor anchor;
            const SubtitleBoxPadding padding{75,35,25};
            auto draw=[&](const SubtitleBoxPreview& preview,const SubtitleBoxResult& cue) {
                auto move=cutter.Consume(cue,preview,padding,10);
                move=ApplySubtitleTextReduction(FitSubtitleToVisiblePicture(move,{0,276,3840,1884},10),30,padding,true,false);
                move=anchor.Consume(move,cue,preview,padding,10,false);
                ConstrainSubtitleCleanupToBacking(move);return move;
            };
            const auto originalMove=draw(p,text);
            Assert::IsTrue(originalMove.valid);
            for(int j=1;j<3;++j) {
                const auto q=SubtitleBoxLookahead::Resolve(&acquired[j],3-j,11,21);
                Assert::IsTrue(draw(q,tracker.Consume(q,250,1000./24)).valid);
            }
            SubtitleBackedCueShadow::Seed seed;
            Assert::IsTrue(SubtitleBackedCueShadow::ExtractAccepted(p,text,seed));
            SubtitleDisplayedRecovery recovery;recovery.Learn(seed);
            // Change the picture while retaining the separately measured dark card.
            f->Fill(850,1600,920,1640,568);
            if(variant==1)f->Fill(1708,1824,1740,1920,12); // erase an acquired letter
            if(variant==2)f->Fill(2104,1888,2116,1900,568); // appended punctuation on the card
            if(variant==3){ // separate valid companion; the original line remains intact
                f->Fill(1720,1596,2116,1736,12);
                for(int j=0;j<6;++j)letter(1770+48*j,1620);
            }
            if(variant==4){ // just one tall centered character on a separate card
                f->Fill(1832,1540,2000,1688,12);letter(1900,1570);
            }
            if(variant==7){ // a reachable singleton above the ordinary near-bar search
                f->Fill(1832,1460,2000,1580,12);letter(1900,1476);
            }
            if(variant==5)f->Fill(1850,224,1874,248,568); // opposite actual bar addition
            if(variant==6)f->Fill(1650,1760,2184,1814,180); // the upper edge loses its opaque margin
            if(variant==8)f->Fill(1740,1860,1744,1864,568); // attached current punctuation
            if(variant==9)f->Fill(1600,1136,2100,1232,568); // distant moving picture detail
            if(variant==10) {
                // A busy movie exterior on an ordinary weak grouping has never widened
                // the measured row. The adjacent-card conflict search belongs only to a
                // widened hypothesis; the existing finite card and glyph checks suffice.
                for(int x=320;x<1536;x+=8)f->Fill(x,1784,x+4,1884,568);
            }
            auto current=sampler.Measure(f->Source(),f->Key(103),{},24);
            const auto currentLine=current.text.lineBounds[0];
            current.text={};current.text.topSearchComplete=current.text.bottomSearchComplete=true;
            current.text.diagnosticReason="card-background-not-dark";
            current.sharedProbeDetected=current.sharedNativePhysicalSupport=current.glyphLocalTop=current.glyphLocalBottom=false;
            current.glyphLocalVerifiedBounds={};current.glyphSupportIdentity={};
            if(variant==9) {
                current.text.lineBounds[0]={1600,1136,2100,1232};
                current.text.lineBounds[1]=currentLine;current.text.lineCount=2;
                current.text.diagnosticReason="local-work-limit";
            }
            const bool recovered=recovery.Apply(f->Source(),current,24);
            if(variant==8 && recovered) {
                const auto row=std::lower_bound(current.ink->sourceRows.begin(),current.ink->sourceRows.end(),1860);
                Assert::IsTrue(row!=current.ink->sourceRows.end() && *row==1860);
                Assert::IsTrue(current.ink->Get(1740/current.ink->step,int(row-current.ink->sourceRows.begin()),true));
            } else if(variant!=8) Assert::IsTrue(recovered==(variant==0 || variant==9 || variant==10));
            if(recovered) {
                Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(current));
                Assert::IsTrue(SameAnalysisFrameIdentity(current.identity,current.glyphSupportIdentity));
                Assert::IsTrue(SubtitleBoxLookahead::SameLine(current.text.lineBounds[0],text.lineBounds[0],0));
                AttachCanonicalSubtitleContinuityInk(current,f->Source());
                const auto preview=SubtitleBoxLookahead::Resolve(&current,1,11,21);
                for(int repeat=0;repeat<3;++repeat) {
                    const auto result=tracker.Consume(preview,250,repeat?1000./60:1000./24);
                    Assert::AreEqual(text.cue,result.cue);
                    const auto move=draw(preview,result);
                    Assert::IsTrue(move.valid);
                    Assert::IsTrue(SubtitleBoxLookahead::SameLine(originalMove.destination,move.destination,0));
                    Assert::AreEqual(originalMove.glyphTranslateX,move.glyphTranslateX);
                    Assert::AreEqual(originalMove.glyphTranslateY,move.glyphTranslateY);
                }
            }
        }
    }
    TEST_METHOD(FreshRetiredSeedPublishesOnceInsideNormalDedupWindow) {
        if(!SubtitleMeasurementWorker::SeedMailboxEnabled()) {
            Logger::WriteMessage("Seed mailbox disabled for this run.");return;
        }
        auto f=std::make_unique<TerminalCrossingFixture>();
        SubtitleMeasurementSampler sampler;SubtitleMeasurementWorker worker;
        std::array<SubtitleBoxObservation,3> input;
        for(int i=0;i<3;++i)input[i]=sampler.Measure(f->Source(),f->Key(100+i),{},24);
        SubtitleBoxPresentation tracker;
        auto first=SubtitleBoxLookahead::Resolve(input.data(),3,11,21);
        auto accepted=tracker.Consume(first,250,1000./24);
        worker.PublishBackedShadowSeed(first,accepted);
        Assert::AreEqual(uint64_t(1),worker.TakeDiagnostics().shadowPublished);
        worker.Submit(input[0],[&](SubtitleMeasurementSampler&,const SubtitleBarTrackingReference&){return input[0];});
        SubtitleBoxObservation ready;
        const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        while(!worker.TryRead(input[0],ready) && std::chrono::steady_clock::now()<until)std::this_thread::yield();
        Assert::IsTrue(ready.analyzed);
        auto next=SubtitleBoxLookahead::Resolve(&input[1],2,11,21);
        accepted=tracker.Consume(next,250,1000./24);
        next.current.displayedSeedReplacementFor=99;
        worker.PublishBackedShadowSeed(next,accepted);
        Assert::AreEqual(uint64_t(0),worker.TakeDiagnostics().shadowPublished);
        next.current.displayedSeedReplacementFor=100;
        const auto reason=next.current.text.diagnosticReason;
        next.current.text.diagnosticReason="displayed-cue-current-pixels";
        worker.PublishBackedShadowSeed(next,accepted);
        Assert::AreEqual(uint64_t(0),worker.TakeDiagnostics().shadowPublished);
        next.current.text.diagnosticReason=reason;
        worker.PublishBackedShadowSeed(next,accepted);
        Assert::AreEqual(uint64_t(1),worker.TakeDiagnostics().shadowPublished);
        worker.PublishBackedShadowSeed(next,accepted);
        auto third=SubtitleBoxLookahead::Resolve(&input[2],1,11,21);
        third.current.displayedSeedReplacementFor=100;
        worker.PublishBackedShadowSeed(third,tracker.Consume(third,250,1000./24));
        const auto counts=worker.TakeDiagnostics();
        Assert::AreEqual(uint64_t(0),counts.shadowPublished);
        Assert::AreEqual(uint64_t(0),counts.shadowMailboxDrops);
    }
    TEST_METHOD(RecoveredStrokePublicationCannotConsumeFreshDisplayedReplacement) {
        if(!SubtitleMeasurementWorker::SeedMailboxEnabled()) {
            Logger::WriteMessage("All subtitle seed consumers disabled.");
            return;
        }
        auto f=std::make_unique<TerminalCrossingFixture>();
        SubtitleMeasurementSampler sampler;
        SubtitleMeasurementWorker worker;
        SubtitleBoxPresentation tracker;
        const auto publish=[&](int source,bool held,bool recovered,uint64_t replacement) {
            auto measured=sampler.Measure(f->Source(),f->Key(source),{},24);
            measured.displayedSeedReplacementFor=replacement;
            if(recovered)measured.text.diagnosticReason="displayed-cue-current-pixels";
            auto preview=SubtitleBoxLookahead::Resolve(&measured,1,11,21);
            auto accepted=tracker.Consume(preview,250,1000./24);
            Assert::IsTrue(accepted.detected);
            accepted.held=held;
            worker.PublishBackedShadowSeed(preview,accepted);
            const auto count=worker.TakeDiagnostics().shadowPublished;
            // Ensure this bounded mailbox has drained before its next submission.
            worker.Submit(measured,[measured](SubtitleMeasurementSampler&,const SubtitleBarTrackingReference&){return measured;});
            SubtitleBoxObservation ready;
            const auto limit=std::chrono::steady_clock::now()+std::chrono::seconds(3);
            while(!worker.TryRead(measured,ready) && std::chrono::steady_clock::now()<limit)std::this_thread::yield();
            Assert::IsTrue(ready.analyzed);
            return count;
        };
        Assert::AreEqual(uint64_t(1),publish(100,false,false,0));
        for(int source=101;source<=103;++source)
            Assert::AreEqual(uint64_t(0),publish(source,true,false,0));
        Assert::AreEqual(uint64_t(1),publish(104,false,true,100));  // Stroke diagnostics only.
        Assert::AreEqual(uint64_t(1),publish(105,false,false,100)); // Genuinely fresh replacement.
        Assert::AreEqual(uint64_t(0),publish(106,false,false,100)); // Spent token.
    }
    TEST_METHOD(PhysicalToLocalRecoveryRechecksNativeCaptureFringeBeforePublishing) {
        for(bool upper:{false,true}) {
            auto f=std::make_unique<CurrentExtractionFixture>(upper,2);
            auto first=f->Measure(100);
            const auto capture=SubtitleGlyphCaptureBounds(first.text,first.width,first.height);
            first.glyphLocalTop=first.glyphLocalBottom=false;
            first.barAuthority=first.barEvidence.available=first.sharedNativePhysicalSupport=true;
            first.barEvidence.top=first.pictureTop;first.barEvidence.bottom=first.pictureBottom;
            // Physical support may stop at the last measured glyph column.
            first.text.bounds.right=capture.right-2;
            first.glyphLocalVerifiedBounds=first.text.bounds;
            Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(first));
            SubtitleWorkerCueRecovery recovery;
            recovery.Apply(f->frame.Source(),first,24);
            auto next=f->Measure(101);
            next.sharedNativePhysicalSupport=false;
            next.glyphLocalTop=upper;next.glyphLocalBottom=!upper;
            next.text.bounds=first.text.bounds;
            ++next.text.bounds.left;
            const auto original=next;
            auto negative=recovery;
            recovery.Apply(f->frame.Source(),next,24);
            Assert::IsTrue(!std::strcmp(next.text.diagnosticReason,"current-worker-recovered-cue"));
            Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(next));
            Assert::IsTrue(CurrentExtractionFixture::SameRect(capture,next.glyphLocalVerifiedBounds));
            Assert::IsTrue(SameAnalysisFrameIdentity(next.glyphSupportIdentity,next.identity));
            Assert::AreEqual(first.pictureBottom,next.pictureBottom);
            Assert::AreEqual(first.pictureTop,next.pictureTop);
            auto preview=CurrentExtractionFixture::Preview(next);
            SubtitleCutPastePresentation cutter;
            Assert::IsTrue(cutter.Consume(next.text,preview).valid);
            auto shortBudget=first.glyphLocalVerifiedBounds;
            Assert::IsFalse(VerifyRecoveredSubtitleFringe(f->frame.Source(),first.text,*next.ink,shortBudget,1));
            f->frame.SetY(capture.right-1,capture.bottom-1,600);
            Assert::IsFalse(VerifyRecoveredSubtitleFringe(f->frame.Source(),first.text,*next.ink,shortBudget,65536));
            Assert::IsTrue(CurrentExtractionFixture::SameRect(shortBudget,first.glyphLocalVerifiedBounds));
            // Erase the card. A failed check must leave the incoming result alone.
            f->frame.Fill(capture.left,capture.top,capture.right,capture.bottom,12);
            auto erased=original;
            erased.sharedProbeDetected=true;erased.text.detected=false;
            erased.glyphLocalProofReason="unowned-local-pixel-not-dark";
            negative.Apply(f->frame.Source(),erased,24);
            Assert::IsFalse(erased.text.detected);
        }
    }
    TEST_METHOD(VerifiedWidthContractionKeepsEstablishedCapture) {
        char* value=nullptr; size_t length=0;
        _dupenv_s(&value,&length,"VP_NATIVE_ORBIT_REPLAY");
        const std::string root=value?value:""; std::free(value);
        if(root.empty()){Logger::WriteMessage("Native width contraction input unavailable");return;}
        std::vector<uint8_t> bytes; AnalysisLumaSource source; SubtitleBoxObservation key;
        LoadCapturedSource(root,1,bytes,source,key);
        SubtitleMeasurementSampler sampler;
        auto measured=sampler.Measure(source,key,{},23.976);
        Assert::IsTrue(measured.text.detected);
        SubtitleWorkerCueRecovery recovery;
        recovery.Apply(source,measured,23.976);
        const auto acquired=measured.text;
        ++key.identity.acceptedSequence; ++key.identity.sourceFrameNumber;
        key.identity.captureTimestamp+=417083;
        key.sharedPicture.identity=key.identity;
        auto narrower=sampler.Measure(source,key,{},23.976);
        const int step=narrower.ink->step;
        narrower.text.bounds.left+=step; narrower.text.bounds.right-=step;
        for(int i=0;i<narrower.text.lineCount;++i) {
            narrower.text.lineBounds[i].left+=step;
            narrower.text.lineBounds[i].right-=step;
        }
        recovery.Apply(source,narrower,23.976);
        Assert::IsTrue(SubtitleBoxLookahead::SameLine(acquired.bounds,narrower.text.bounds,0));
        Assert::IsTrue(SubtitleBoxLookahead::SameLine(acquired.capturePanel,narrower.text.capturePanel,0));
        Logger::WriteMessage("native-width-contraction=verified");
    }

    TEST_METHOD(NativeThreeLineCueRecoversTopRowThroughShadowJoinedToCard) {
        char* value=nullptr; size_t length=0; _dupenv_s(&value,&length,"VP_NATIVE_ORBIT_REPLAY");
        const std::string root=value?value:""; std::free(value);
        if(root.empty()){Logger::WriteMessage("NATIVE ORBIT REPLAY NOT RUN: set VP_NATIVE_ORBIT_REPLAY.");return;}
        for(bool moving : {false,true}) {
            SubtitleMeasurementSampler sampler;
            std::array<SubtitleBoxObservation,4> observations;
            for(size_t i=0;i<observations.size();++i) {
                std::vector<uint8_t> bytes; AnalysisLumaSource source; SubtitleBoxObservation key;
                LoadCapturedSource(root,static_cast<int>(i)+3,bytes,source,key);
                if(moving) {
                    // Change the lower-picture shadow outside the real backing on each input.
                    for(int y=1530;y<1790;++y) {
                        auto* row=reinterpret_cast<uint16_t*>(bytes.data()+size_t(y)*source.rowBytes);
                        const int x=1000+static_cast<int>(i)*36;
                        std::fill(row+x,row+x+40,uint16_t(160<<6));
                    }
                }
                observations[i]=sampler.Measure(source,key,{},23.976);
                Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(observations[i]));
                Assert::AreEqual(3,observations[i].text.lineCount);
                if(!moving && i==0) {
                    // Keep all three glyph rows, both lower lines' backing, and the adjacent
                    // scene shadow. Removing the first row's backing breaks its ownership.
                    for(int y=1496;y<1632;++y) {
                        auto* row=reinterpret_cast<uint16_t*>(bytes.data()+size_t(y)*source.rowBytes);
                        for(int x=1307;x<2533;++x)
                            if((row[x]>>6)<397)row[x]=uint16_t(256<<6);
                    }
                    SubtitleMeasurementSampler independent;
                    const auto separated=independent.Measure(source,key,{},23.976);
                    Assert::AreEqual(2,separated.text.lineCount);
                    Assert::IsTrue(separated.text.bounds.top>1632);
                }
            }
            SubtitleBoxPresentation tracker;
            SubtitleCutPastePresentation cutter;
            SubtitleCutPasteGeometry first;
            uint64_t cue=0;
            for(size_t i=0;i+1<observations.size();++i) {
                const auto& current=observations[i];
                auto preview=SubtitleBoxLookahead::Resolve(&current,2,current.policyGeneration,current.continuityGeneration);
                auto text=tracker.Consume(preview,250,1000.0/23.976);
                Assert::AreEqual(3,text.lineCount);
                const auto drawn=cutter.Consume(text,preview,{75,35,25},10);
                Assert::IsTrue(drawn.valid);
                if(!i){cue=text.cue;first=drawn;}
                Assert::AreEqual(cue,text.cue);
                Assert::IsTrue(SubtitleBoxLookahead::SameLine(first.destination,drawn.destination,0));
                for(int y : {1570,1720,1870}) {
                    bool included=false;
                    for(int line=0;line<text.lineCount;++line) {
                        const auto& row=text.lineBounds[line];
                        included|=row.top<=y && row.bottom>y && row.left<1910 && row.right>1910;
                    }
                    Assert::IsTrue(included,L"Each centered row must survive acquisition and presentation.");
                }
            }
        }
        Logger::WriteMessage("native-orbit-inputs=4; three-rows=3; composed=3; simulated-motion-outputs=3; disconnected-row-excluded=1");
    }

    TEST_METHOD(NativeOrbitPartialGroupingKeepsVerifiedRowsAndReleasesChangedText) {
        char* env=nullptr; size_t length=0; _dupenv_s(&env,&length,"VP_NATIVE_PARTIAL_ORBIT_REPLAY");
        const std::string root=env?env:""; std::free(env);
        if(root.empty()){Logger::WriteMessage("NATIVE PARTIAL ORBIT REPLAY NOT RUN.");return;}
        std::vector<uint8_t> native;
        AnalysisLumaSource source;
        SubtitleBoxObservation key;
        LoadCapturedSource(root,9,native,source,key);
        Assert::AreEqual(uint64_t(10371),key.identity.acceptedSequence);
        source.generation=key.identity.transportGeneration;
        enum class Change { Shadow, EraseTop, ReplaceTop };
        auto replay=[&](int length,Change change) {
            SubtitleMeasurementSampler sampler;
            SubtitleBoxPresentation tracker;
            SubtitleCutPastePresentation cutter;
            SubtitleLayoutAnchor anchor;
            SubtitleCueContinuationGuard guard;
            std::vector<SubtitleBoxObservation> measured;
            std::vector<uint8_t> bytes;
            const int begin=3,end=begin+length;
            auto setSource=[&](int index) {
                bytes=native;
                source.data=bytes.data();
                if(index<begin || index>=end)return;
                // The backing starts at x=1307. Only join the neighboring scene
                // shadow to it, varying its outer edge as the picture moves.
                for(int y=1500;y<1884;++y) {
                    const int left=1307-120-std::abs(y-1560)-index*2;
                    auto* row=reinterpret_cast<uint16_t*>(bytes.data()+size_t(y)*source.rowBytes);
                    std::fill(row+left,row+1306,uint16_t(0));
                    auto* uv=reinterpret_cast<uint16_t*>(bytes.data()+
                        size_t(source.height)*source.rowBytes+size_t(y)*source.chromaRowBytes);
                    std::fill(uv+(left&~1),uv+1306,uint16_t(512<<6));
                }
                if(change==Change::Shadow)return;
                for(int y=1526;y<1622;++y) {
                    auto* row=reinterpret_cast<uint16_t*>(bytes.data()+size_t(y)*source.rowBytes);
                    if(change==Change::EraseTop)std::fill(row+1310,row+2530,uint16_t(0));
                    else std::copy(row+1510,row+1660,row+1360);
                }
            };
            for(int index=0;index<end+3;++index) {
                setSource(index);
                auto k=key;
                k.identity.acceptedSequence+=index;k.identity.sourceFrameNumber+=index;
                k.identity.captureTimestamp+=int64_t(index)*417083;k.sharedPicture.identity=k.identity;
                measured.push_back(sampler.Measure(source,k,{},23.976));
                const auto& o=measured.back();
                if(change==Change::Shadow) {
                    Assert::AreEqual(3,o.text.lineCount);
                    if(index>=begin && index<end) {
                        Assert::IsTrue(std::strcmp(o.glyphLocalProofReason,"current-worker-recovered-rows")==0);
                        if(index==begin) {
                            SubtitleMeasurementSampler cold;
                            const auto partial=cold.Measure(source,k,{},23.976);
                            Assert::AreEqual(2,partial.text.lineCount,L"The same current pixels must reproduce the real cold grouping loss.");
                        }
                    }
                }
            }
            uint64_t cue=0;
            SubtitleCutPasteGeometry first;
            for(int i=0;i<end+1;++i) {
                setSource(i);
                const auto& o=measured[i];
                auto p=SubtitleBoxLookahead::Resolve(&o,2,o.policyGeneration,o.continuityGeneration);
                const auto& base=o.sharedPicture.bounds;
                SubtitleCueContinuation proof;
                if(guard.NeedsCurrentProof(p))proof=guard.Prepare(p,source,base,250,1000.0/23.976);
                const auto* verified=proof.valid?&proof:nullptr;
                auto text=tracker.Consume(p,250,1000.0/23.976,nullptr,false,false,verified);
                const SubtitleBoxPadding padding{75,35,25};
                auto move=cutter.Consume(text,p,padding,10,nullptr,verified);
                move=ApplySubtitleTextReduction(FitSubtitleToVisiblePicture(move,
                    {0,base.top,source.width,base.bottom},10),30,padding,true,false);
                move=anchor.Consume(move,text,p,padding,10,false);
                ConstrainSubtitleCleanupToBacking(move);
                if(text.confirmationPending || !text.detected)guard.Reset();
                else if(!proof.valid && !guard.Remember(p,text,base,source))
                    guard.AdvanceVerified(p,text,source,base,250,1000.0/23.976);
                if(i==0){cue=text.cue;first=move;}
                if(change!=Change::Shadow && i>=begin) {
                    Assert::IsFalse(proof.valid);
                    Assert::IsFalse(text.held && text.cue==cue);
                    Assert::AreEqual(2,o.text.lineCount);
                    Assert::AreEqual(2,text.lineCount);
                    return;
                }
                Assert::AreEqual(3,text.lineCount);
                Assert::AreEqual(cue,text.cue);
                Assert::IsTrue(move.valid && SubtitleBoxLookahead::SameLine(first.destination,move.destination,0));
                if(i>=begin && i<end) {
                    Assert::IsFalse(proof.valid);
                    Assert::AreEqual(0u,proof.samples);
                    Assert::IsTrue(o.ink!=nullptr);
                    const auto sameRect=[](const SubtitleBoxRect& a,const SubtitleBoxRect& b) {
                        return a.left==b.left && a.top==b.top && a.right==b.right && a.bottom==b.bottom;
                    };
                    Assert::IsTrue(sameRect(o.text.capturePanel,measured.front().text.capturePanel));
                    Assert::IsTrue(sameRect(o.text.sourcePanel,measured.front().text.sourcePanel));
                    Assert::IsTrue(sameRect(move.source,first.source));
                    Assert::IsTrue(sameRect(move.pictureCapture,first.pictureCapture));
                    Assert::IsTrue(sameRect(move.content,first.content));
                    Assert::IsTrue(sameRect(move.generatedCleanup,first.generatedCleanup));
                    Assert::AreEqual(first.glyphTranslateX,move.glyphTranslateX);
                    Assert::AreEqual(first.glyphTranslateY,move.glyphTranslateY);
                    const auto& original=*measured.front().ink;
                    for(int band=0;band<3;++band) {
                        const auto row=measured.front().text.lineBounds[band];
                        unsigned expected=0,copied=0;
                        for(int y=0;y<original.height;++y) {
                            const int sy=original.sourceRows[y];
                            if(sy<row.top || sy>=row.bottom)continue;
                            for(int x=(row.left+original.step-1)/original.step;x*original.step<row.right;++x) {
                                if(!original.Get(x,y,true))continue;
                                AnalysisLumaSample pixel;
                                Assert::IsTrue(source.Sample(x*original.step,sy,pixel));
                                if(pixel.luma<original.inkFloor)continue;
                                ++expected;
                                copied+=o.ink->Get(x,y,true);
                            }
                        }
                        Assert::IsTrue(expected>250 && copied==expected,
                            L"Every acquired bright native glyph sample must remain available for current extraction.");
                    }
                }
            }
        };
        replay(1,Change::Shadow);
        replay(5,Change::Shadow);
        replay(1,Change::EraseTop);
        replay(1,Change::ReplaceTop);
        Logger::WriteMessage("native-partial-orbit=10371; real-worker-subset=2; held-gaps=1,5; lookahead=2; erased-and-changed-release=2");
    }

    TEST_METHOD(NativeUnchangedCueSurvivesLocalBarConfidenceDipWithoutReacquisition) {
        char* value=nullptr;size_t length=0;_dupenv_s(&value,&length,"VP_NATIVE_BOOSTER_REPLAY");
        const std::string root=value?value:"";std::free(value);
        if(root.empty()){Logger::WriteMessage("NATIVE BOOSTER REPLAY NOT RUN: set VP_NATIVE_BOOSTER_REPLAY.");return;}
        SubtitleMeasurementSampler sampler;SubtitleBoxPresentation tracker;
        SubtitleCutPastePresentation cutter;SubtitleLayoutAnchor anchor;
        SubtitleCutPasteGeometry first;uint64_t cue=0;unsigned checked=0,repeats=0;
        for(int frame=17;frame<=19;++frame) {
            std::vector<uint8_t> bytes; AnalysisLumaSource source; SubtitleBoxObservation key;
            LoadCapturedSource(root,frame,bytes,source,key);
            const auto& id=key.identity;
            Assert::AreEqual(uint64_t(1195+frame),id.acceptedSequence);
            const auto& bounds=key.sharedPicture.bounds;
            const int w=source.width,h=source.height,top=bounds.top,bottom=bounds.bottom;
            auto current=sampler.Measure(source,key,{},23.976);
            Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(current));
            const auto proof=ProveCurrentSubtitleGlyphBacking(source,current.text,current.ink.get());
            Assert::IsTrue(proof.accepted);
            if(frame==18) {
                Assert::IsFalse(current.sharedNativePhysicalSupport,
                    L"the original frame must retain its local bottom-edge uncertainty");
                Assert::AreEqual(h,current.barEvidence.bottom);
                AnalysisLumaSample edge,core;
                Assert::IsTrue(source.Sample(1072,1884,edge)&&source.Sample(1073,1884,core));
                Assert::AreEqual(363,int(edge.luma));Assert::AreEqual(568,int(core.luma));
            }
            Assert::AreEqual(276,current.pictureTop);Assert::AreEqual(1884,current.pictureBottom);
            auto preview=SubtitleBoxLookahead::Resolve(&current,1,current.policyGeneration,current.continuityGeneration);
            for(int output=0;output<3;++output) {
                auto text=tracker.Consume(preview,250,output?1000.0/60:1000.0/23.976);
                Assert::IsTrue(text.detected);
                const SubtitleBoxPadding padding{75,35,25};
                auto move=cutter.Consume(text,preview,padding,10);
                move=ApplySubtitleTextReduction(FitSubtitleToVisiblePicture(move,{0,top,w,bottom},10),30,padding,true,false);
                move=anchor.Consume(move,text,preview,padding,10,false);
                ConstrainSubtitleCleanupToBacking(move);
                Assert::IsTrue(move.valid,L"every original source and repeated output must compose");
                if(frame==17 && output==0){first=move;cue=text.cue;}
                Assert::AreEqual(cue,text.cue);
                Assert::IsTrue(SubtitleBoxLookahead::SameLine(first.destination,move.destination,0));
                Assert::AreEqual(first.glyphTranslateX,move.glyphTranslateX);
                Assert::AreEqual(first.glyphTranslateY,move.glyphTranslateY);
                Assert::AreEqual(first.roundedCorners,move.roundedCorners);
                Assert::AreEqual(id.acceptedSequence,current.identity.acceptedSequence);
                if(output)++repeats;
            }
            ++checked;
        }
        Assert::AreEqual(3u,checked);Assert::AreEqual(6u,repeats);
        Logger::WriteMessage("native-booster-inputs=3; exact-current=3; no-composition-loss=1; same-cue=1; stable-plan=1; repeated-outputs=6");
    }

    TEST_METHOD(NativeTwoRowCueKeepsUnchangedGlyphsAcrossIsolatedBackingSpecks) {
        char* env=nullptr; size_t length=0;
        _dupenv_s(&env,&length,"VP_NATIVE_TERMINAL_REPLAY");
        const std::string root=env?env:""; std::free(env);
        if(root.empty()){Logger::WriteMessage("NATIVE TWO-ROW BACKING SPECK REPLAY NOT RUN.");return;}
        std::vector<uint8_t> original;
        AnalysisLumaSource source;
        SubtitleBoxObservation key;
        LoadCapturedSource(root,1,original,source,key);
        Assert::AreEqual(uint64_t(33094),key.identity.acceptedSequence);
        source.generation=key.identity.transportGeneration;

        // The input is a real black-backed two-row cue. The spot and controls
        // below are simulated. The reported incident had no retained pixels.
        enum class Change { IsolatedSpeck, ErasedGlyph, AddedPunctuation };
        for(const auto change:{Change::IsolatedSpeck,Change::ErasedGlyph,Change::AddedPunctuation}) {
            SubtitleMeasurementSampler sampler;
            SubtitleBoxPresentation tracker;
            SubtitleCutPastePresentation cutter;
            SubtitleLayoutAnchor anchor;
            SubtitleCueContinuationGuard guard;
            SubtitleCutPasteGeometry originalMove;
            SubtitleBoxResult acquired;
            for(int index=0;index<7;++index) {
                std::vector<uint8_t> bytes=original;
                source.data=bytes.data();
                const bool disturbed=index==3 || index==5;
                const int spotX=index==5?1204:1200,spotY=1720;
                if(disturbed) {
                    auto fill=[&](int left,int top,int right,int bottom,int luma) {
                        for(int y=top;y<bottom;++y) {
                            auto* row=reinterpret_cast<uint16_t*>(bytes.data()+size_t(y)*source.rowBytes);
                            std::fill(row+left,row+right,uint16_t(luma<<6));
                        }
                    };
                    // A 3x3 source feature hits just one cell of the 4K grid.
                    // It is inside the sampled backing and clear of the glyphs.
                    fill(spotX-1,spotY-1,spotX+2,spotY+2,430);
                    if(change==Change::ErasedGlyph)fill(1256,1680,1332,1776,0);
                    if(change==Change::AddedPunctuation) {
                        // A detached exclamation mark has a connected stroke
                        // and a separate dot. Retaining the old text would omit it.
                        fill(1197,1700,1204,1749,565);
                        fill(1197,1756,1204,1761,565);
                    }
                }
                auto k=key;
                k.identity.acceptedSequence+=index;
                k.identity.sourceFrameNumber+=index;
                k.identity.captureTimestamp+=int64_t(index)*417083;
                k.sharedPicture.identity=k.identity;
                auto o=sampler.Measure(source,k,{},23.976);
                auto p=SubtitleBoxLookahead::Resolve(&o,1,k.policyGeneration,k.continuityGeneration);
                const auto& base=k.sharedPicture.bounds;
                SubtitleCueContinuation proof;
                if(guard.NeedsCurrentProof(p))proof=guard.Prepare(p,source,base,250,1000.0/23.976);
                const auto* verified=proof.valid?&proof:nullptr;
                const auto text=tracker.Consume(p,250,1000.0/23.976,nullptr,false,false,verified);
                if(disturbed && change!=Change::IsolatedSpeck) {
                    Assert::IsFalse(proof.valid);
                    Assert::IsFalse(std::string(o.glyphLocalProofReason)=="current-worker-recovered-cue");
                    Assert::IsFalse(text.detected && text.cue==acquired.cue,
                        L"An erased glyph or added punctuation must release or replace the old cue.");
                    break;
                }
                const SubtitleBoxPadding padding{75,35,25};
                auto move=cutter.Consume(text,p,padding,10,nullptr,verified);
                move=ApplySubtitleTextReduction(FitSubtitleToVisiblePicture(move,
                    {0,base.top,source.width,base.bottom},10),30,padding,true,false);
                move=anchor.Consume(move,text,p,padding,10,false);
                ConstrainSubtitleCleanupToBacking(move);
                if(index==0){acquired=text;originalMove=move;}
                Assert::IsTrue(text.detected && move.valid);
                Assert::AreEqual(2,text.lineCount);
                Assert::AreEqual(acquired.cue,text.cue);
                for(int row=0;row<2;++row)
                    Assert::IsTrue(SubtitleBoxLookahead::SameLine(acquired.lineBounds[row],text.lineBounds[row],0));
                Assert::IsTrue(SubtitleBoxLookahead::SameLine(originalMove.destination,move.destination,0));
                Assert::AreEqual(originalMove.glyphTranslateX,move.glyphTranslateX);
                Assert::AreEqual(originalMove.glyphTranslateY,move.glyphTranslateY);
                if(disturbed) {
                    Assert::AreEqual("current-worker-recovered-cue",o.glyphLocalProofReason);
                    Assert::IsTrue(SubtitleBoxLookahead::SameLine(originalMove.source,move.source,0));
                    Assert::IsTrue(SubtitleBoxLookahead::SameLine(originalMove.content,move.content,0));
                    Assert::IsTrue(SubtitleBoxLookahead::SameLine(originalMove.generatedCleanup,move.generatedCleanup,0));
                    Assert::IsTrue(o.sharedProbeDetected && o.ink && o.ink->step==4);
                    Assert::AreEqual(spotX,o.glyphLocalMismatchX);
                    Assert::AreEqual(spotY,o.glyphLocalMismatchY);
                    Assert::AreEqual(430,o.glyphLocalMismatchLuma);
                    const auto& ink=*o.ink;
                    const auto row=std::find(ink.sourceRows.begin(),ink.sourceRows.end(),spotY);
                    Assert::IsTrue(row!=ink.sourceRows.end());
                    const int iy=int(row-ink.sourceRows.begin());
                    Assert::IsTrue(ink.Get(spotX/ink.step,iy));
                    Assert::IsFalse(ink.Get(spotX/ink.step,iy,true));
                    if(verified)Assert::IsFalse(verified->OwnsCurrentSample(spotX/ink.step,iy));
                }
                if(!proof.valid && !guard.Remember(p,text,base,source))
                    guard.AdvanceVerified(p,text,source,base,250,1000.0/23.976);
            }
        }
        Logger::WriteMessage("native-two-row-speck-inputs=1; simulated-speck-frames=2; changed-glyph-controls=2");
    }

    TEST_METHOD(NativeMovingBoosterRetainsGlyphOwnershipAndAnchoredDrawingAcrossGroupingMiss) {
        char* value=nullptr;size_t length=0;_dupenv_s(&value,&length,"VP_NATIVE_BOOSTER_REPLAY");
        const std::string root=value?value:"";std::free(value);
        if(root.empty()){Logger::WriteMessage("NATIVE BOOSTER GROUPING MISS NOT RUN.");return;}
        SubtitleMeasurementSampler sampler;SubtitleBoxPresentation tracker;
        SubtitleCutPastePresentation cutter;SubtitleLayoutAnchor anchor;SubtitleCueContinuationGuard guard;
        SubtitleCutPasteGeometry original;uint64_t cue=0;
        for(int frame=17;frame<=19;++frame) {
            std::vector<uint8_t> bytes;AnalysisLumaSource source;SubtitleBoxObservation key;
            LoadCapturedSource(root,frame,bytes,source,key);
            source.generation=key.identity.transportGeneration;
            auto current=sampler.Measure(source,key,{},23.976);
            Assert::IsTrue(current.text.detected);
            Assert::AreEqual(uint64_t(1195+frame),current.identity.acceptedSequence);
            if(frame==18) {
                // Preserve the native moving source, independent bar dip and
                // current raw classifications. Only grouping/ownership is lost.
                Assert::AreEqual(current.height,current.barEvidence.bottom);
                auto raw=std::make_shared<SubtitleInkSnapshot>(*current.ink);
                std::fill(raw->ownedInk.begin(),raw->ownedInk.end(),0);
                current.ink=raw;current.text.detected=false;
                current.glyphLocalVerifiedBounds={};
                current.glyphLocalBottom=current.glyphLocalTop=current.sharedNativePhysicalSupport=false;
            }
            auto preview=SubtitleBoxLookahead::Resolve(&current,1,current.policyGeneration,current.continuityGeneration);
            for(int output=0;output<3;++output) {
                SubtitleCueContinuation proof;
                if(guard.NeedsCurrentProof(preview))
                    proof=guard.Prepare(preview,source,key.sharedPicture.bounds,250,1000.0/23.976);
                const auto* verified=proof.valid?&proof:nullptr;
                auto text=tracker.Consume(preview,250,1000.0/23.976,nullptr,false,false,verified);
                Assert::IsTrue(text.detected);
                if(frame==18) {
                    Assert::IsTrue(proof.valid && text.held && proof.samples>0 && proof.samples<=65536);
                    unsigned strokeSamples=0;
                    const auto& ink=*proof.ink;
                    for(int y=0;y<ink.height;++y) {
                        if(ink.sourceRows[y]<text.lineBounds[0].top || ink.sourceRows[y]>=text.lineBounds[0].bottom)continue;
                        for(int x=text.lineBounds[0].left/ink.step;x*ink.step<text.lineBounds[0].right;++x)
                            strokeSamples+=proof.OwnsCurrentSample(x,y);
                    }
                    Assert::IsTrue(strokeSamples>100);
                } else if(output==0)
                    Assert::IsTrue(guard.Remember(preview,text,key.sharedPicture.bounds,source));
                const SubtitleBoxPadding padding{75,35,25};
                auto move=cutter.Consume(text,preview,padding,10,nullptr,verified);
                move=ApplySubtitleTextReduction(FitSubtitleToVisiblePicture(move,{0,current.pictureTop,
                    current.width,current.pictureBottom},10),30,padding,true,false);
                move=anchor.Consume(move,text,preview,padding,10,false);
                ConstrainSubtitleCleanupToBacking(move);
                Assert::IsTrue(move.valid);
                if(frame==17 && output==0){original=move;cue=text.cue;}
                Assert::AreEqual(cue,text.cue);
                Assert::IsTrue(SubtitleBoxLookahead::SameLine(original.destination,move.destination,0));
                Assert::AreEqual(original.glyphTranslateX,move.glyphTranslateX);
                Assert::AreEqual(original.glyphTranslateY,move.glyphTranslateY);
            }
        }
        Logger::WriteMessage("native-booster-grouping-miss-inputs=3; held-source=1213; current-ownership=1; anchored-outputs=9");
    }

    TEST_METHOD(CurrentSharedGlyphSupportDoesNotRequireACrossingPlane) {
        CrossingCue f;auto o=f.Observation(1,1898);o.text.anchor=o.text.lineBounds[0];
        const auto source=f.Source();
        auto proof=ProveCurrentSubtitleGlyphBacking(source,o.text,o.ink.get());
        Assert::IsTrue(proof.accepted);
        Assert::IsTrue(proof.verifiedBounds.Valid());
        Assert::IsFalse(ProveLocalSubtitleGlyphBacking(source,o.text,o.ink.get(),1800,false).accepted,
            L"Old crossing-plane proof remains strict.");
        Assert::IsFalse(ProveCurrentSubtitleGlyphBacking(source,o.text,o.ink.get(),0).accepted);
        Assert::IsFalse(ProveCurrentSubtitleGlyphBacking(source,o.text,o.ink.get(),1).accepted);
        auto stale=o;
        f.pixels[size_t(1864)*3840+1440]=uint16_t(64<<6);
        Assert::IsFalse(ProveCurrentSubtitleGlyphBacking(f.Source(),o.text,o.ink.get()).accepted,
            L"Current owned pixels cannot be supplied by a stale cue mask.");
    }
    TEST_METHOD(CurrentSharedBackingVerifiesEveryLineAndTheUnionGap) {
        CrossingCue f;
        const auto candidate=[&]() {
            auto o=f.Observation(1,1898);o.text.anchor=o.text.lineBounds[0];o.text.lineCount=2;
            o.text.lineBounds[0].bottom=1904;o.text.lineBounds[1]={1440,1932,2404,1978};return o;
        };
        auto o=candidate();
        Assert::IsFalse(ProveCurrentSubtitleGlyphBacking(f.Source(),o.text,o.ink.get()).accepted,
            L"Unowned bright pixels between lines cannot be erased as a black gap.");
        for(int y=1904;y<1932;++y)for(int x=1400;x<2440;++x)f.pixels[size_t(y)*3840+x]=uint16_t(64<<6);
        o=candidate();
        Assert::IsTrue(ProveCurrentSubtitleGlyphBacking(f.Source(),o.text,o.ink.get()).accepted);
        f.pixels[size_t(1920)*3840+1800]=uint16_t(400<<6);
        o=candidate();
        Assert::IsFalse(ProveCurrentSubtitleGlyphBacking(f.Source(),o.text,o.ink.get()).accepted);
    }
    TEST_METHOD(SharedGeometryCannotRebindPixelSupportToAnotherSourceOrEpoch) {
        CrossingCue f;auto o=f.Observation(1,1898);o.text.anchor=o.text.lineBounds[0];
        const auto proof=ProveCurrentSubtitleGlyphBacking(f.Source(),o.text,o.ink.get());
        Assert::IsTrue(proof.accepted);
        o.sharedNativeGeometry=true;o.barAuthority=o.independentBarAnalysis=false;o.barEvidence={};
        o.glyphLocalBottom=true;o.glyphLocalVerifiedBounds=proof.verifiedBounds;
        o.glyphSupportIdentity=o.identity;o.glyphSupportPolicy=o.policyGeneration;
        o.glyphSupportContinuity=o.continuityGeneration;o.glyphSupportTop=o.pictureTop;o.glyphSupportBottom=o.pictureBottom;
        Assert::IsTrue(SubtitleBoxLookahead::HasSubtitleGeometry(o));
        Assert::IsFalse(SubtitleBoxLookahead::HasBarEvidence(o));
        Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(o));
        auto changed=o;changed.identity=Identity(2);
        Assert::IsFalse(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(changed));
        changed=o;++changed.policyGeneration;
        Assert::IsFalse(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(changed));
        changed=o;++changed.continuityGeneration;
        Assert::IsFalse(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(changed));
        changed=o;changed.pendingRefresh=true;
        Assert::IsFalse(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(changed));
        changed=o;++changed.pictureBottom;
        Assert::IsFalse(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(changed));
        SubtitleBarTrackingReference prior;
        Assert::IsTrue(SubtitleBoxLookahead::CanReuseMeasurement(o,o.identity,3840,2160,11,21,false,prior));
        Assert::IsFalse(SubtitleBoxLookahead::AdvanceBarTrackingReference(o).valid);
    }
    TEST_METHOD(StableCrossingCueSurvivesMultiPixelBoundarySamplingWobble) {
        CrossingCue f;auto a=f.Observation(1,1895),b=f.Observation(2,1896);
        Assert::IsTrue(bool(a.continuityEvidence)&&bool(b.continuityEvidence));
        Assert::IsFalse(a.ink->sourceRows==b.ink->sourceRows);
        Assert::IsTrue(a.continuityEvidence->comparison->sourceRows==b.continuityEvidence->comparison->sourceRows);
        auto rawA=a,rawB=b;rawA.continuityEvidence.reset();rawB.continuityEvidence.reset();
        Assert::IsFalse(SubtitleBoxLookahead::SameLinePixels(rawA,0,rawB,0),L"The old boundary-sensitive grid cannot confirm these identical source glyphs.");
        SubtitleBoxPresentation oldGrid;
        const auto oldFirst=oldGrid.Consume(SubtitleBoxLookahead::Resolve(&rawA,1,11,21));
        const auto oldNext=oldGrid.Consume(SubtitleBoxLookahead::Resolve(&rawB,1,11,21));
        Assert::IsTrue(oldFirst.detected);
        Assert::IsTrue(!oldNext.detected || oldNext.cue!=oldFirst.cue,L"Control reproduces state loss/reacquisition without stable worker evidence.");
        Assert::IsTrue(SubtitleBoxLookahead::SameLinePixels(a,0,b,0));
        std::array<SubtitleBoxObservation,2> first{a,b};
        auto preview=SubtitleBoxLookahead::Resolve(first.data(),first.size(),11,21);
        SubtitleBoxPresentation tracker;auto accepted=tracker.Consume(preview);
        Assert::IsTrue(accepted.detected);const auto cue=accepted.cue;
        SubtitleBoxPreview repeated;
        Assert::IsTrue(tracker.ReusePreviewForRepeatedSourceFrame(a.identity,3840,2160,false,11,21,repeated));
        Assert::IsTrue(repeated.current.ink==a.ink,L"Repeated output must export the original detector snapshot.");
        Assert::IsTrue(repeated.following[0].ink==b.ink);
        uint64_t seq=2;
        for(int edge:{1893,1896,1897,1894,1895,1898,1893,1897}) {
            auto current=f.Observation(seq++,edge);auto next=f.Observation(seq,edge==1893?1896:1893);
            std::array<SubtitleBoxObservation,2> window{current,next};
            preview=SubtitleBoxLookahead::Resolve(window.data(),window.size(),11,21);
            Assert::IsTrue(tracker.RefreshReferencePixels(preview,f.Source()));
            Assert::AreEqual(0u,tracker.ReferenceSampleCount(),L"Worker current pixels must not trigger native render-thread resampling.");
            accepted=tracker.Consume(preview);
            Assert::IsTrue(accepted.detected,L"Small edge changes must not discard an unchanged crossing cue.");
            Assert::AreEqual(cue,accepted.cue);
            Assert::AreEqual(edge,preview.current.pictureBottom,L"Raw geometry remains measured.");
        }
        auto changed=f.Observation(seq++,1895);
        for(int y=1862;y<1978;++y)for(int x=1440;x<1480;++x)f.pixels[size_t(y)*3840+x]=uint16_t(64<<6);
        changed=f.Observation(seq,1896);preview=SubtitleBoxLookahead::Resolve(&changed,1,11,21);
        const auto result=tracker.Consume(preview);
        Assert::IsTrue(!result.detected||result.cue!=cue,L"A real glyph removal cannot reuse the established cue identity.");
    }
    TEST_METHOD(CanonicalComparisonPreservesRawEvidenceAndRejectsUnprovedOwnership) {
        CrossingCue f;auto o=f.Observation(1,1893);const auto raw=o.ink;
        Assert::IsTrue(bool(o.continuityEvidence));
        Assert::AreEqual(1893,raw->sourceRows[474]);Assert::AreEqual(1896,o.continuityEvidence->comparison->sourceRows[474]);
        Assert::IsFalse(bool(BuildCanonicalSubtitleContinuityInk(o,f.Source(),1)),L"No over-budget proof.");
        auto invalid=f.Source();invalid.dataBytes=0;
        Assert::IsFalse(bool(BuildCanonicalSubtitleContinuityInk(o,invalid)));
        // A fresh bright sample not owned by the current detector stays raw,
        // even though it lies within the line's broad bounding rectangle.
        f.pixels[size_t(1896)*3840+1460]=uint16_t(700<<6);
        auto extra=BuildCanonicalSubtitleContinuityInk(o,f.Source());Assert::IsTrue(bool(extra));
        Assert::IsTrue(extra->Get(365,474));Assert::IsFalse(extra->Get(365,474,true));
        Assert::IsTrue(o.ink==raw);Assert::IsFalse(raw->Get(365,474));
        // Never bridge a current dark hole between two bright endpoints.
        f.pixels[size_t(1894)*3840+1440]=uint16_t(64<<6);
        auto broken=BuildCanonicalSubtitleContinuityInk(o,f.Source());Assert::IsTrue(bool(broken));
        Assert::IsTrue(broken->Get(360,474));Assert::IsFalse(broken->Get(360,474,true));
        auto isolated=std::make_shared<SubtitleInkSnapshot>(*raw);
        const size_t index=size_t(474)*960+365;const auto bit=uint64_t(1)<<(index%64);
        isolated->rawInk[index/64]|=bit;isolated->ownedInk[index/64]|=bit;
        o.ink=isolated;f.pixels[size_t(1893)*3840+1460]=uint16_t(700<<6);
        f.pixels[size_t(1896)*3840+1460]=uint16_t(64<<6);
        Assert::IsFalse(bool(BuildCanonicalSubtitleContinuityInk(o,f.Source())),L"An isolated boundary-only dot cannot silently disappear.");
    }
    TEST_METHOD(CanonicalEvidenceCannotCrossSourcesContextsOrSpecializedMasks) {
        CrossingCue f;auto a=f.Observation(1,1893);auto b=f.Observation(2,1895);
        Assert::IsTrue(SubtitleBoxLookahead::HasCanonicalContinuity(a));
        auto copied=a;copied.identity=Identity(2);
        Assert::IsFalse(SubtitleBoxLookahead::HasCanonicalContinuity(copied));
        copied=a;copied.analyzed=false;
        Assert::IsFalse(SubtitleBoxLookahead::HasCanonicalContinuity(copied));
        copied=a;copied.pendingRefresh=true;
        Assert::IsFalse(SubtitleBoxLookahead::HasCanonicalContinuity(copied));
        copied=a;++copied.policyGeneration;
        Assert::IsFalse(SubtitleBoxLookahead::HasCanonicalContinuity(copied));
        copied=a;++copied.continuityGeneration;
        Assert::IsFalse(SubtitleBoxLookahead::HasCanonicalContinuity(copied));
        copied=a;copied.ink=std::make_shared<SubtitleInkSnapshot>(*a.ink);
        Assert::IsFalse(SubtitleBoxLookahead::HasCanonicalContinuity(copied),L"Specialized exact-pixel proofs cannot be bypassed by inherited worker metadata.");
        Assert::IsTrue(&SubtitleBoxLookahead::ComparisonInk(copied,b)==copied.ink.get());
        copied=a;copied.ink.reset();
        Assert::IsFalse(SubtitleBoxLookahead::HasCanonicalContinuity(copied));
    }
    TEST_METHOD(CurrentOwnedHandoffToleratesBoundedEdgeWobbleWithoutNativeDrift) {
        CrossingCue f;const auto reference=f.Observation(1,1895);
        for(int y=1862;y<1978;++y)for(int x=2000;x<2404;++x)f.pixels[size_t(y)*3840+x]=uint16_t(64<<6);
        auto current=f.Observation(2,1893);current.text.lineBounds[0].right=1994;current.text.bounds.right=2004;
        AttachCanonicalSubtitleContinuityInk(current,f.Source());
        auto proof=SubtitleBoxLookahead::ProveCurrentOwnedContraction(reference,current);
        Assert::IsTrue(proof.valid,L"Current prefix ownership must survive a minor analysis-edge change.");
        Assert::IsTrue(proof.inspectedSamples<=65536);
        auto nearby=current;nearby.pictureBottom=1909;nearby.barEvidence.bottom=1909;
        nearby.sharedPicture.bounds.bottom=1909;
        Assert::IsTrue(SubtitleBoxLookahead::StableNativeSubtitleGeometry(reference,nearby));
        Assert::IsTrue(SubtitleBoxLookahead::StableNativeSubtitleGeometry(nearby,reference));
        Assert::IsTrue(SubtitleBoxLookahead::SameContext(reference,nearby));
        Assert::IsTrue(SubtitleBoxLookahead::SameContext(nearby,reference));
        Assert::IsTrue(SubtitleBoxLookahead::ProveCurrentOwnedContraction(reference,nearby).valid,
            L"The whole fixed native band is continuity tolerance, not exact previous-plane equality.");
        auto drift=nearby;drift.pictureBottom=1910;drift.barEvidence.bottom=1910;drift.sharedPicture.bounds.bottom=1910;
        Assert::IsFalse(SubtitleBoxLookahead::StableNativeSubtitleGeometry(reference,drift),L"The acquisition anchor prevents cumulative small shifts from drifting beyond its band.");
        Assert::IsFalse(SubtitleBoxLookahead::ProveCurrentOwnedContraction(reference,drift).valid);
        auto wrongContext=current;++wrongContext.policyGeneration;
        Assert::IsFalse(SubtitleBoxLookahead::ProveCurrentOwnedContraction(reference,wrongContext).valid);
        // A genuinely added current glyph inside the retained prefix still fails.
        f.pixels[size_t(1880)*3840+1460]=uint16_t(700<<6);
        auto changed=f.Observation(3,1893);changed.text.lineBounds[0].right=1994;changed.text.bounds.right=2004;
        AttachCanonicalSubtitleContinuityInk(changed,f.Source());
        Assert::IsFalse(SubtitleBoxLookahead::ProveCurrentOwnedContraction(reference,changed).valid);
    }
    TEST_METHOD(UncertifiedBoundaryGlyphCannotHideBehindCanonicalReference) {
        CrossingCue f;auto reference=f.Observation(1,1895);auto current=f.Observation(2,1893);
        // Add a detector-owned isolated dot at the exact substituted row,
        // with no corresponding canonical-row pixel/vertical path.
        auto mask=std::make_shared<SubtitleInkSnapshot>(*current.ink);
        const size_t index=size_t(474)*960+365;const auto bit=uint64_t(1)<<(index%64);
        mask->rawInk[index/64]|=bit;mask->ownedInk[index/64]|=bit;
        current.ink=mask;f.pixels[size_t(1893)*3840+1460]=uint16_t(700<<6);
        AttachCanonicalSubtitleContinuityInk(current,f.Source());
        Assert::IsFalse(bool(current.continuityEvidence));
        SubtitleBoxLookahead::InkMatchDiagnostics diagnostic;
        Assert::IsFalse(SubtitleBoxLookahead::SameInkAtReference(reference,current,95,false,&diagnostic));
        Assert::AreEqual("continuity-grid-certification-unavailable",diagnostic.reason);
    }
    static SubtitleBoxPreview Ready(uint64_t sequence) {
        SubtitleBoxPreview preview;preview.available=true;
        preview.policyGeneration=11;preview.continuityGeneration=21;
        auto& current=preview.current;
        current.identity=Identity(sequence);current.analyzed=current.barAuthority=true;
        current.width=160;current.height=90;current.pictureTop=12;current.pictureBottom=78;
        current.policyGeneration=11;current.continuityGeneration=21;
        current.sharedPicture.required=true;current.sharedPicture.identity=current.identity;
        current.sharedPicture.bounds={0,12,160,78,160,90};
        auto& text=current.text;text.detected=true;text.lineCount=3;text.cue=1;
        text.bounds={50,50,110,80};text.capturePanelMeasured=true;
        text.capturePanel=text.sourcePanel={40,47,120,82};
        for(int line=0;line<3;++line) {
            text.lineBounds[line]={50,50+12*line,110,56+12*line};
            text.lineCapturePanels[line]=text.capturePanel;text.linePanels[line]=text.sourcePanel;
        }
        preview.text=text;return preview;
    }
    static std::vector<uint16_t> Pixels() {
        std::vector<uint16_t> pixels(160*90*3/2,uint16_t(512<<6));
        std::fill(pixels.begin(),pixels.begin()+160*90,uint16_t(64<<6));
        for(int line=0;line<3;++line)for(int y=50+12*line;y<56+12*line;++y)
            for(int x=50;x<110;++x)if(x%7<3)pixels[y*160+x]=uint16_t(700<<6);
        return pixels;
    }
    static std::vector<uint16_t> PixelsWithCurrentBars() {
        auto pixels=Pixels();
        for(int y=12;y<78;++y)for(int x=0;x<160;++x)pixels[y*160+x]=uint16_t(300<<6);
        // Preserve the same accepted glyph rows, including the two bottom-row
        // pixels that cross the current lower bar plane.
        for(int line=0;line<3;++line)for(int y=50+12*line;y<56+12*line;++y)
            for(int x=50;x<110;++x)if(x%7<3)pixels[y*160+x]=uint16_t(700<<6);
        return pixels;
    }
    static AnalysisLumaSource Source(std::vector<uint16_t>& pixels) {
        AnalysisLumaSource source;source.data=reinterpret_cast<const uint8_t*>(pixels.data());
        source.dataBytes=pixels.size()*sizeof(uint16_t);source.width=160;source.height=90;
        source.rowBytes=source.chromaRowBytes=320;source.format=AnalysisLumaFormat::P010;
        source.generation=2;return source;
    }
    static SubtitleBoxPreview Pending(uint64_t sequence) {
        auto preview=Ready(sequence);preview.available=false;preview.text={};
        preview.current.analyzed=false;preview.current.text={};return preview;
    }
    static SubtitleBoxObservation CompleteThreeLineScan(uint64_t sequence,
        const std::vector<uint16_t>& pixels,uint64_t continuity=21) {
        auto scan=Ready(sequence).current;scan.continuityGeneration=continuity;
        scan.independentBarAnalysis=true;scan.barEvidence.available=true;
        scan.barEvidence.top=scan.pictureTop;scan.barEvidence.bottom=scan.pictureBottom;
        scan.text.signature.fill(0x55);
        for(auto& signature:scan.text.lineSignatures)signature.fill(0x55);
        auto ink=std::make_shared<SubtitleInkSnapshot>();
        ink->width=160;ink->height=90;ink->step=1;ink->sourceRows.resize(90);
        ink->rawEvidenceComplete=ink->paletteValid=true;ink->inkFloor=500;ink->blackLimit=96;
        ink->rawInk.resize((160*90+63)/64);ink->ownedInk.resize(ink->rawInk.size());
        ink->blackBacking.resize(ink->rawInk.size());
        for(int y=0;y<90;++y) {ink->sourceRows[y]=y;for(int x=0;x<160;++x) {
            const size_t i=size_t(y)*160+x;const uint64_t bit=uint64_t(1)<<(i%64);
            const int value=pixels[i]>>6;
            if(value>=500) {ink->rawInk[i/64]|=bit;ink->ownedInk[i/64]|=bit;}
            if(value<=96)ink->blackBacking[i/64]|=bit;
        }}
        scan.ink=ink;return scan;
    }
    static SubtitleBoxPreview ReassociateThreeLineCue(SubtitleBoxPresentation& tracker,
        const std::vector<uint16_t>& pixels,SubtitleBoxResult& accepted) {
        std::array<SubtitleBoxObservation,4> initial;
        for(size_t i=0;i<initial.size();++i)initial[i]=CompleteThreeLineScan(i+1,pixels);
        const auto acquired=tracker.Consume(SubtitleBoxLookahead::Resolve(initial.data(),initial.size(),11,21));
        Assert::IsTrue(acquired.detected);Assert::AreEqual(3,acquired.lineCount);
        auto current=CompleteThreeLineScan(5,pixels,22);
        auto preview=SubtitleBoxLookahead::Resolve(&current,1,11,22);
        Assert::IsFalse(preview.text.detected,L"One ready frame cannot freshly acquire a crowded cue.");
        accepted=tracker.Consume(preview,250,40,&initial[0].identity,true);
        Assert::IsTrue(accepted.detected);Assert::AreEqual(3,accepted.lineCount);
        Assert::IsFalse(accepted.held);Assert::AreEqual(acquired.cue,accepted.cue);
        Assert::AreEqual("backlog-current-cue-reassociated",tracker.DecisionReason());
        Assert::IsTrue(tracker.AcceptedCueSeedCertificate().Matches(preview,accepted));
        return preview;
    }
    static SubtitleBoxPreview PendingAfterReassociation(uint64_t sequence) {
        auto pending=Pending(sequence);pending.continuityGeneration=pending.current.continuityGeneration=22;
        return pending;
    }
    static SubtitleBoxObservation WorkerKey(uint64_t sequence,uint64_t analysisDomain) {
        SubtitleBoxObservation key;key.identity=Identity(sequence);
        key.identity.analysisDomainKey=analysisDomain;
        key.width=640;key.height=360;key.policyGeneration=11;key.continuityGeneration=21;
        return key;
    }
    static bool WaitForTake(SubtitleMeasurementWorker& worker,
        const SubtitleBoxObservation& key,SubtitleBoxObservation& result) {
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(2);
        while(std::chrono::steady_clock::now()<deadline) {
            if(worker.TryTake(key,result))return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return false;
    }
    static bool WaitForRead(SubtitleMeasurementWorker& worker,
        const SubtitleBoxObservation& key,SubtitleBoxObservation& result) {
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(2);
        while(std::chrono::steady_clock::now()<deadline) {
            if(worker.TryRead(key,result))return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return false;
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
public:
    TEST_METHOD(DetectorTelemetryCountsRetryPassesAndSameFrameReuseSeparately) {
        auto pixels=Pixels();
        std::fill(pixels.begin(),pixels.begin()+160*90,uint16_t(64<<6));
        const auto source=Source(pixels);
        SubtitleBoxDetector detector;detector.SetNearBarDistance(20);
        const auto first=detector.Analyze(source,12,78,17,1);
        const auto reused=detector.Analyze(source,12,78,17,1);
        Assert::IsFalse(first.detected);Assert::IsFalse(reused.detected);
        // Reset must not erase work already done in this diagnostic interval.
        detector.Reset();
        const auto work=detector.TakeDiagnostics();
        Assert::AreEqual<uint64_t>(2,work.analyzeCalls);
        Assert::AreEqual<uint64_t>(2,work.detectPasses);
        Assert::AreEqual<uint64_t>(1,work.sameFrameReuses);
        Assert::AreEqual<uint64_t>(0,work.rejectedInputs);
        Assert::IsTrue(work.analyzeElapsedMs>=work.detectElapsedMs);
        Assert::IsTrue(work.analyzeElapsedMs>=work.analyzePeakMs);
        Assert::IsTrue(work.detectElapsedMs>=work.detectPeakMs);
        detector.Analyze({},12,78,18,1);
        const auto rejected=detector.TakeDiagnostics();
        Assert::AreEqual<uint64_t>(1,rejected.analyzeCalls);
        Assert::AreEqual<uint64_t>(0,rejected.detectPasses);
        Assert::AreEqual<uint64_t>(1,rejected.rejectedInputs);
        Assert::AreEqual<uint64_t>(0,detector.TakeDiagnostics().analyzeCalls);
    }
    TEST_METHOD(DetailedDetectorTelemetrySeparatesPassesWithoutChangingResults) {
        auto pixels=Pixels();
        std::fill(pixels.begin(),pixels.begin()+160*90,uint16_t(64<<6));
        const auto source=Source(pixels);
        SubtitleBoxDetector control,measured;
        control.SetNearBarDistance(20);measured.SetNearBarDistance(20);
        measured.SetDetailedDiagnostics(true);
        const auto baseline=control.Analyze(source,12,78,17,1);
        const auto observed=measured.Analyze(source,12,78,17,1);
        Assert::AreEqual(baseline.detected,observed.detected);
        Assert::AreEqual(baseline.lineCount,observed.lineCount);
        Assert::IsTrue(baseline.signature==observed.signature);
        const auto silent=control.TakeDiagnostics();
        const auto details=measured.TakeDiagnostics();
        Assert::AreEqual<uint64_t>(0,silent.overlapPasses);
        Assert::AreEqual<uint64_t>(0,silent.widenedPasses);
        Assert::AreEqual<uint64_t>(1,details.overlapPasses);
        Assert::AreEqual<uint64_t>(1,details.widenedPasses);
        Assert::AreEqual<uint64_t>(2,details.detectPasses);
        Assert::IsTrue(details.overlapElapsedMs>=0.0 && details.widenedElapsedMs>=0.0);
        Assert::IsTrue(details.detectElapsedMs+0.000001>=details.overlapElapsedMs+details.widenedElapsedMs);
        Assert::AreEqual<uint64_t>(0,measured.TakeDiagnostics().overlapPasses);
        measured.SetDetailedDiagnostics(false);
        measured.Analyze(source,12,78,18,1);
        Assert::AreEqual<uint64_t>(0,measured.TakeDiagnostics().overlapPasses);
    }
    TEST_METHOD(WorkerTelemetryDistinguishesCompletedJobsFromDetectorWorkAndFailures) {
        SubtitleMeasurementWorker worker;
        const auto key=WorkerKey(17,0xA11CE);
        worker.Submit(key,[key](SubtitleMeasurementSampler&,const SubtitleBarTrackingReference&) {
            auto result=key;result.analyzed=true;return result;
        });
        SubtitleBoxObservation ready;
        Assert::IsTrue(WaitForTake(worker,key,ready));
        const auto completed=worker.TakeDiagnostics();
        Assert::AreEqual<uint64_t>(1,completed.completedJobs);
        Assert::AreEqual<uint64_t>(1,completed.successfulJobs);
        Assert::AreEqual<uint64_t>(1,completed.jobsWithoutAnalyze);
        Assert::AreEqual<uint64_t>(0,completed.analyzeCalls);
        Assert::AreEqual<uint64_t>(0,completed.detectPasses);
        Assert::AreEqual<uint64_t>(0,completed.failed);
        auto failedKey=key;failedKey.identity.acceptedSequence++;
        worker.Submit(failedKey,[](SubtitleMeasurementSampler&,const SubtitleBarTrackingReference&)
            -> SubtitleBoxObservation {throw 1;});
        Assert::IsTrue(WaitForTake(worker,failedKey,ready));
        const auto failed=worker.TakeDiagnostics();
        Assert::AreEqual<uint64_t>(1,failed.completedJobs);
        Assert::AreEqual<uint64_t>(0,failed.successfulJobs);
        Assert::AreEqual<uint64_t>(1,failed.failed);
        Assert::AreEqual<uint64_t>(1,failed.jobsWithoutAnalyze);
        Assert::AreEqual(failed.jobElapsedMs,failed.failedJobElapsedMs);
        Assert::AreEqual(failed.jobElapsedMs,failed.jobPeakMs);
        Assert::AreEqual<uint64_t>(0,worker.TakeDiagnostics().completedJobs);
    }
    TEST_METHOD(DetailedWorkerTelemetryAggregatesDetectorPassesPerJob) {
        SubtitleMeasurementWorker worker;
        auto pixels=PixelsWithCurrentBars();
        const auto source=Source(pixels);
        auto key=Ready(17).current;
        key.nearBarDistance=20;
        worker.Submit(key,[key,source](SubtitleMeasurementSampler& sampler,const SubtitleBarTrackingReference& prior) {
            sampler.SetDetailedDiagnostics(true);
            return sampler.Measure(source,key,prior,24);
        });
        SubtitleBoxObservation ready;
        Assert::IsTrue(WaitForTake(worker,key,ready));
        const auto details=worker.TakeDiagnostics();
        Assert::AreEqual<uint64_t>(1,details.completedJobs);
        Assert::IsTrue(details.overlapPasses>0);
        Assert::AreEqual(details.detectPasses,details.overlapPasses+details.widenedPasses);
        Assert::IsTrue(details.detectElapsedMs+0.000001>=details.overlapElapsedMs+details.widenedElapsedMs);
        Assert::IsTrue(details.physicalRegroupAttempts>=details.physicalRegroupCompleted);
        Assert::IsTrue(details.guardRegroupAttempts>=details.guardRegroupCompleted);
        Assert::AreEqual<uint64_t>(0,worker.TakeDiagnostics().overlapPasses);
    }
    TEST_METHOD(WorkerTelemetryAggregatesMultipleMeasurementsPerJob) {
        SubtitleMeasurementWorker worker;
        auto pixels=PixelsWithCurrentBars();
        const auto source=Source(pixels);
        const auto key=Ready(17).current;
        worker.Submit(key,[key,source](SubtitleMeasurementSampler& sampler,const SubtitleBarTrackingReference& prior) {
            sampler.Measure(source,key,prior,24);
            return sampler.Measure(source,key,prior,24);
        });
        SubtitleBoxObservation ready;
        Assert::IsTrue(WaitForTake(worker,key,ready));
        const auto work=worker.TakeDiagnostics();
        Assert::AreEqual<uint64_t>(1,work.completedJobs);
        Assert::AreEqual<uint64_t>(1,work.successfulJobs);
        Assert::AreEqual<uint64_t>(0,work.jobsWithoutAnalyze);
        Assert::IsTrue(work.analyzeCalls>=2);
        Assert::IsTrue(work.detectPasses>=work.analyzeCalls);
        Assert::IsTrue(work.jobElapsedMs>=work.analyzeElapsedMs);
        Assert::IsTrue(work.analyzeElapsedMs>=work.detectElapsedMs);
    }
    TEST_METHOD(FaultCapturePredicateRequiresCurrentSharedFailureAndBoundedSource) {
        auto pixels=Pixels();
        auto source=Source(pixels);
        auto key=Ready(17).current;
        auto result=key;
        result.text={};
        result.pictureBottom=source.height;
        result.sharedProbeAttempted=result.sharedProbeDetected=true;
        Assert::IsTrue(IsSubtitleProofFailureCaptureCandidate(source,key,result));
        auto changed=result;changed.sharedProbeDetected=false;
        Assert::IsFalse(IsSubtitleProofFailureCaptureCandidate(source,key,changed));
        changed=result;changed.sharedProbeAttempted=false;
        Assert::IsFalse(IsSubtitleProofFailureCaptureCandidate(source,key,changed));
        changed=result;changed.sharedProbeWorkLimit=true;
        Assert::IsFalse(IsSubtitleProofFailureCaptureCandidate(source,key,changed));
        changed=result;changed.text.workLimit=true;
        Assert::IsFalse(IsSubtitleProofFailureCaptureCandidate(source,key,changed));
        changed=result;changed.text.detected=true;
        Assert::IsFalse(IsSubtitleProofFailureCaptureCandidate(source,key,changed));
        changed=result;changed.pictureBottom=key.sharedPicture.bounds.bottom;
        Assert::IsFalse(IsSubtitleProofFailureCaptureCandidate(source,key,changed));
        changed=result;changed.identity.acceptedSequence++;
        Assert::IsFalse(IsSubtitleProofFailureCaptureCandidate(source,key,changed));
        changed=result;changed.pendingRefresh=true;
        Assert::IsFalse(IsSubtitleProofFailureCaptureCandidate(source,key,changed));
        auto unavailable=key;unavailable.sharedPicture.required=false;
        Assert::IsFalse(IsSubtitleProofFailureCaptureCandidate(source,unavailable,result));
        auto invalid=source;invalid.data=nullptr;
        Assert::IsFalse(IsSubtitleProofFailureCaptureCandidate(invalid,key,result));
        auto oversized=source;oversized.dataBytes=64u*1024u*1024u+1u;
        Assert::IsFalse(IsSubtitleProofFailureCaptureCandidate(oversized,key,result));
    }
    TEST_METHOD(FaultCaptureModeWaitsForFailureAndPreservesLegacyStartupRules) {
        Assert::IsFalse(ShouldCaptureSubtitleDiagnosticFrame(false,true,true,false,17,false,true));
        Assert::IsFalse(ShouldCaptureSubtitleDiagnosticFrame(true,false,true,false,17,false,true));
        Assert::IsFalse(ShouldCaptureSubtitleDiagnosticFrame(true,true,true,false,17,false,false));
        Assert::IsTrue(ShouldCaptureSubtitleDiagnosticFrame(true,true,true,false,17,true,true));
        Assert::IsTrue(ShouldCaptureSubtitleDiagnosticFrame(true,true,false,false,17,false,false));
        Assert::IsFalse(ShouldCaptureSubtitleDiagnosticFrame(true,true,false,false,17,true,true));
        Assert::IsFalse(ShouldCaptureSubtitleDiagnosticFrame(true,true,false,true,239,true,true));
        Assert::IsTrue(ShouldCaptureSubtitleDiagnosticFrame(true,true,false,true,240,true,false));
    }

    TEST_METHOD(CompletedWorkerResultIsAvailableToTheExactQueuedFrameRequest) {
        SubtitleMeasurementWorker worker;
        const auto key=WorkerKey(17,0xA11CE);
        std::atomic_uint calls{0};
        worker.Submit(key,[key,&calls](SubtitleMeasurementSampler&,
            const SubtitleBarTrackingReference&) {
            ++calls;auto result=key;result.analyzed=true;return result;
        });

        SubtitleBoxObservation ready;
        Assert::IsTrue(WaitForTake(worker,key,ready),
            L"A completed lookahead scan must be consumable when the same frame and analysis domain become current.");
        Assert::IsTrue(SubtitleMeasurementWorker::SameKey(key,ready));
        Assert::IsTrue(ready.analyzed);
        Assert::AreEqual(1u,calls.load());
    }

    TEST_METHOD(ColdCaptionScansAreBoundedAndNeverCrossPictureContext) {
        const auto key=[](uint64_t n) {
            auto k=WorkerKey(n,0xA11CE);
            k.sharedPicture.required=true;
            k.sharedPicture.identity=k.identity;
            k.analysisStride=2;k.cadenceSkipped=n%2==0;
            return k;
        };
        const auto start=key(101);
        SubtitleAcquisitionWindow w;
        Assert::IsFalse(w.NeedsScan(key(102)));
        w.Observe(start.identity,11,21);
        const auto next=key(102);
        Assert::IsTrue(w.NeedsScan(next));
        Assert::IsFalse(w.NeedsScan(start));
        auto k=next;k.discontinuity=true;Assert::IsFalse(w.NeedsScan(k));
        k=next;k.analysisStride=1;Assert::IsFalse(w.NeedsScan(k));
        k=next;k.identity.sourceFrameNumber=start.identity.sourceFrameNumber;Assert::IsFalse(w.NeedsScan(k));
        k=next;k.identity.captureTimestamp=start.identity.captureTimestamp;Assert::IsFalse(w.NeedsScan(k));
        k=next;++k.identity.transportGeneration;Assert::IsFalse(w.NeedsScan(k));
        k=next;++k.identity.sourceFormatGeneration;Assert::IsFalse(w.NeedsScan(k));
        k=next;++k.identity.viewportGeneration;Assert::IsFalse(w.NeedsScan(k));
        k=next;++k.identity.rendererGeneration;Assert::IsFalse(w.NeedsScan(k));
        k=next;++k.identity.analysisDomainKey;Assert::IsFalse(w.NeedsScan(k));
        k=next;++k.policyGeneration;Assert::IsFalse(w.NeedsScan(k));
        k=next;++k.continuityGeneration;Assert::IsFalse(w.NeedsScan(k));
        k=next;k.sharedPicture.inspectionCandidate.valid=true;Assert::IsFalse(w.NeedsScan(k));
        k=next;k.sharedPicture.bounds={0,48,640,312,640,360};Assert::IsFalse(w.NeedsScan(k));
        unsigned extra=0;
        for(uint64_t n=102;n<=125;++n) {
            if(n%2)w.Observe(key(n).identity,11,21);
            if(w.NeedsScan(key(n)))++extra;
        }
        Assert::AreEqual(6u,extra);
        Assert::IsFalse(w.NeedsScan(key(126)));
        w.Observe(key(127).identity,11,21);
        Assert::IsTrue(w.NeedsScan(key(128)));
        w={};Assert::IsFalse(w.NeedsScan(key(128)));
    }

    TEST_METHOD(PairedColdStartNeedsFourFreshNativeProofsBeforeUsingCaptionGeometry) {
        char* path=nullptr;size_t length=0;
        _dupenv_s(&path,&length,"VP_NATIVE_TWO_LINE_REPLAY");
        const std::string root=path?path:"";std::free(path);
        if(root.empty()){Logger::WriteMessage("Set VP_NATIVE_TWO_LINE_REPLAY to the two-line capture directory.");return;}
        const double hz=60000./1001.;
        const auto cadence=SubtitleAnalysisCadence(hz,false);
        for(bool enable:{false,true}) {
            SubtitleMeasurementSampler sampler;
            ActivePictureTransitionModel model;
            SubtitleAcquisitionWindow window;
            ActivePictureBounds accepted{};
            int published=0,extra=0;
            // 489..496 are contiguous. The earlier capture is missing source 487.
            for(int frame=4;frame<=11;++frame) {
                std::vector<uint8_t> bytes;AnalysisLumaSource source;SubtitleBoxObservation k;
                LoadCapturedSource(root+"/analysis-20261215-215046-41360-7",frame,bytes,source,k);
                const auto& id=k.identity;
                Assert::AreEqual(uint64_t(485+frame),id.acceptedSequence);
                source.generation=id.transportGeneration;
                k.sharedPicture.bounds=accepted;
                k.analysisStride=cadence.stride;k.cadenceSkipped=!cadence.FullScan(id.acceptedSequence);
                SubtitleBoxLookahead::BindNativeGeometryHint(k);
                if(window.NeedsScan(k)){k.cadenceSkipped=false;++extra;}
                auto evidence=ExtractActivePictureEvidence(source);
                bool current=false;
                if(!k.cadenceSkipped || accepted.rasterWidth) {
                    const auto m=sampler.Measure(source,k,{},hz,evidence,true);
                    if(accepted.rasterWidth) {
                        Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(m));
                        Assert::AreEqual(accepted.top,m.pictureTop);Assert::AreEqual(accepted.bottom,m.pictureBottom);
                        continue;
                    }
                    current=m.subtitleArProof.IsCurrentFor(source,id,k.policyGeneration,k.continuityGeneration,k.scriptHint);
                    Assert::IsTrue(current);
                    evidence=SelectSubtitleAssistedPictureEvidence(source,evidence,id,m.subtitleArProof,
                        k.policyGeneration,k.continuityGeneration,k.scriptHint,true);
                }
                const auto d=model.Observe(MakeActivePictureObservation(evidence,id.acceptedSequence,hz));
                if(d.publish) {
                    Assert::IsTrue(enable && d.stable && current);
                    Assert::AreEqual(int(ActivePictureTransitionModel::INITIAL_CONFIRMATIONS),frame-3);
                    accepted=d.bounds;window={};++published;
                    Assert::AreEqual(254,accepted.top);Assert::AreEqual(1906,accepted.bottom);
                } else if(enable && current)window.Observe(id,k.policyGeneration,k.continuityGeneration);
            }
            Assert::AreEqual(enable?1:0,published);
            Assert::AreEqual(enable?2:0,extra);
        }
    }

    TEST_METHOD(DeferredConversionRequiresTheRequestedSourceAndUnchangedContext) {
        SubtitleConversionRequest request;
        const auto id=Identity(19);
        const auto matches=[&](const ActivePictureFrameIdentity& source) {
            return request.Matches(source,id.viewportGeneration,11,21);
        };
        Assert::IsFalse(matches(id));
        request.identity=id;request.policy=11;request.continuity=21;
        Assert::IsTrue(matches(id));
        Assert::IsFalse(matches(Identity(20)));
        auto changed=id;++changed.sourceFormatGeneration;
        Assert::IsFalse(matches(changed));
        changed=id;++changed.transportGeneration;
        Assert::IsFalse(matches(changed));
        changed=id;++changed.rendererGeneration;
        Assert::IsFalse(matches(changed));
        changed=id;++changed.captureTimestamp;
        Assert::IsFalse(matches(changed));
        Assert::IsFalse(request.Matches(id,id.viewportGeneration+1,11,21));
        Assert::IsFalse(request.Matches(id,id.viewportGeneration,12,21));
        Assert::IsFalse(request.Matches(id,id.viewportGeneration,11,22));
    }

    TEST_METHOD(ConversionCannotStartAWorkerOrDisplacePendingMeasurements) {
        using Admission=SubtitleMeasurementWorker::Admission;
        std::atomic<bool> started{false},release{false};
        SubtitleMeasurementWorker worker;
        const auto submit=[&](uint64_t n, Admission admission) {
            const auto key=WorkerKey(n,0xA11CE);
            worker.Submit(key,[&,key](SubtitleMeasurementSampler&,const SubtitleBarTrackingReference&) {
                if (key.identity.acceptedSequence==10) {
                    started=true;
                    const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(2);
                    while (!release && std::chrono::steady_clock::now()<end)
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                auto result=key;result.analyzed=true;return result;
            },admission);
        };
        submit(11,Admission::SpareCapacity);
        Assert::IsTrue(worker.TakeDiagnostics().submitted==0);
        submit(10,Admission::Normal);
        const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(2);
        while (!started && std::chrono::steady_clock::now()<end)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        Assert::IsTrue(started.load());
        // Let conversion submit to an existing worker, then offer the same
        // source through the normal path. Only one scan should be queued.
        submit(12,Admission::SpareCapacity);
        Assert::IsTrue(worker.TakeDiagnostics().pending==1);
        submit(12,Admission::Normal);
        auto full=worker.TakeDiagnostics();
        Assert::IsTrue(full.deduplicated==1);
        for (size_t i=1;i<64;++i) {
            submit(12+i,Admission::Normal);
            const auto current=worker.TakeDiagnostics();
            if (current.pending==full.pending) break;
            full=current;
        }
        // A normal submission of 11 would evict the farthest future here.
        submit(11,Admission::SpareCapacity);
        const auto after=worker.TakeDiagnostics();
        release=true;
        Assert::IsTrue(full.pending>1 && full.pending<64);
        Assert::IsTrue(after.pending==full.pending && after.submitted==0);
    }

    TEST_METHOD(RepeatedExactReadsKeepOneImmutableReadyResultAndDeduplicateSubmission) {
        SubtitleMeasurementWorker worker;
        const auto key=WorkerKey(19,0xA11CE);
        std::atomic_uint calls{0};
        const auto work=[&calls,key](SubtitleMeasurementSampler&,
            const SubtitleBarTrackingReference&) {
            ++calls;auto result=key;result.analyzed=true;
            result.text.cue=37;return result;
        };
        worker.Submit(key,work);
        SubtitleBoxObservation first;
        Assert::IsTrue(WaitForRead(worker,key,first));
        Assert::AreEqual(static_cast<uint64_t>(37),first.text.cue);
        first.text.cue=999;
        first.identity.acceptedSequence=999;
        worker.Submit(key,work); // Priming must not rescan a retained ready key.
        SubtitleBoxObservation second;
        Assert::IsTrue(worker.TryRead(key,second));
        Assert::AreEqual(static_cast<uint64_t>(37),second.text.cue);
        Assert::AreEqual(static_cast<uint64_t>(19),second.identity.acceptedSequence);
        Assert::AreEqual(1u,calls.load());
        const auto diagnostics=worker.TakeDiagnostics();
        Assert::AreEqual(static_cast<uint64_t>(1),diagnostics.submitted);
        Assert::AreEqual(static_cast<uint64_t>(1),diagnostics.fullScans);
        Assert::AreEqual(static_cast<uint64_t>(1),diagnostics.deduplicated);
        Assert::AreEqual(static_cast<uint64_t>(2),diagnostics.exactReads);
        Assert::AreEqual(static_cast<size_t>(1),diagnostics.ready);
    }

    TEST_METHOD(NonDestructiveReadRefusesWrongFrameDomainAndPolicy) {
        SubtitleMeasurementWorker worker;
        const auto key=WorkerKey(29,0xA11CE);
        worker.Submit(key,[key](SubtitleMeasurementSampler&,
            const SubtitleBarTrackingReference&) {
            auto result=key;result.analyzed=true;return result;
        });
        SubtitleBoxObservation ready;
        Assert::IsTrue(WaitForRead(worker,key,ready));
        auto wrong=key;wrong.identity.acceptedSequence++;
        Assert::IsFalse(worker.TryRead(wrong,ready));
        wrong=key;wrong.identity.analysisDomainKey++;
        Assert::IsFalse(worker.TryRead(wrong,ready));
        wrong=key;wrong.policyGeneration++;
        Assert::IsFalse(worker.TryRead(wrong,ready));
        Assert::IsTrue(worker.TryRead(key,ready));
        Assert::IsTrue(worker.TryTake(key,ready));
        Assert::IsFalse(worker.TryRead(key,ready));
    }
    TEST_METHOD(DifferentAnalysisDomainsCannotConsumeOrCoalesceEachOthersJobs) {
        SubtitleMeasurementWorker worker;
        const auto queuedKey=WorkerKey(23,0x4E4154495645ull);
        auto currentKey=queuedKey;currentKey.identity.analysisDomainKey=0x50303130ull;
        Assert::IsFalse(SubtitleMeasurementWorker::SameKey(queuedKey,currentKey),
            L"The analysis domain is part of an exact-frame measurement identity.");

        std::atomic_uint calls{0};
        const auto work=[&calls](const SubtitleBoxObservation& key) {
            return [key,&calls](SubtitleMeasurementSampler&,
                const SubtitleBarTrackingReference&) {
                ++calls;auto result=key;result.analyzed=true;return result;
            };
        };
        worker.Submit(queuedKey,work(queuedKey));
        SubtitleBoxObservation ready;
        Assert::IsFalse(worker.TryTake(currentKey,ready),
            L"A request using another analysis interpretation must not accept queued pixels.");
        worker.Submit(currentKey,work(currentKey));

        Assert::IsTrue(WaitForTake(worker,queuedKey,ready));
        Assert::IsTrue(WaitForTake(worker,currentKey,ready));
        Assert::AreEqual(2u,calls.load(),
            L"A persistent interpretation mismatch submits two independent scans for one transport frame.");
        const auto diagnostics=worker.TakeDiagnostics();
        Assert::IsTrue(diagnostics.requestMisses>=1,
            L"The mismatched lookup must be recorded as a miss.");
    }

    TEST_METHOD(StaleSharedPictureAuthorityCannotSatisfyTheCurrentFrameRequest) {
        SubtitleMeasurementWorker worker;
        auto staleKey=WorkerKey(31,0xD0A1A);
        staleKey.sharedPicture.required=true;staleKey.sharedPicture.identity=staleKey.identity;
        staleKey.sharedPicture.bounds={0,0,640,360,640,360};
        auto currentKey=staleKey;
        currentKey.sharedPicture.bounds={0,45,640,315,640,360};
        Assert::IsTrue(SameAnalysisFrameIdentity(staleKey.identity,currentKey.identity),
            L"Only the retained picture authority changed across this simulated transition.");
        Assert::IsFalse(SubtitleMeasurementWorker::SameKey(staleKey,currentKey));

        std::atomic_uint calls{0};
        const auto work=[&calls](const SubtitleBoxObservation& key) {
            return [key,&calls](SubtitleMeasurementSampler&,
                const SubtitleBarTrackingReference&) {
                ++calls;auto result=key;result.analyzed=true;return result;
            };
        };
        worker.Submit(staleKey,work(staleKey));
        SubtitleBoxObservation ready;
        Assert::IsFalse(worker.TryTake(currentKey,ready),
            L"A full-raster scan cannot be rebound to a new authority when it supplied no independent bar proof.");
        worker.Submit(currentKey,work(currentKey));

        Assert::IsTrue(WaitForTake(worker,staleKey,ready));
        Assert::IsTrue(WaitForTake(worker,currentKey,ready));
        Assert::AreEqual(2u,calls.load(),
            L"Changing only the shared-picture snapshot makes the old frame scan unavailable and queues another.");
        const auto diagnostics=worker.TakeDiagnostics();
        Assert::IsTrue(diagnostics.requestMisses>=1,
            L"The stale-authority lookup must be recorded as a miss.");
    }

    TEST_METHOD(UnavailablePictureSnapshotsCoalesceOneActiveExactFrameScan) {
        SubtitleMeasurementWorker worker;
        auto oldKey=WorkerKey(41,0xD0A1A);
        oldKey.width=160;oldKey.height=90;
        oldKey.sharedPicture.required=true;
        oldKey.sharedPicture.identity=oldKey.identity;
        ++oldKey.sharedPicture.identity.viewportGeneration;
        oldKey.sharedPicture.bounds={0,0,160,90,160,90};
        auto currentKey=oldKey;
        ++currentKey.sharedPicture.identity.rendererGeneration;
        currentKey.sharedPicture.bounds={};
        Assert::IsFalse(oldKey.sharedPicture.AvailableFor(oldKey.identity,160,90));
        Assert::IsFalse(currentKey.sharedPicture.AvailableFor(currentKey.identity,160,90));
        Assert::IsFalse(oldKey.sharedPicture.Matches(currentKey.sharedPicture));

        std::vector<uint16_t> pixels(160*90*3/2,uint16_t(512<<6));
        std::fill(pixels.begin(),pixels.begin()+160*90,uint16_t(300<<6));
        std::atomic_bool entered{false},release{false};
        std::atomic_uint calls{0};
        const auto work=[&](const SubtitleBoxObservation& key) {
            return [&,key](SubtitleMeasurementSampler& sampler,
                const SubtitleBarTrackingReference& prior) {
                ++calls;entered.store(true,std::memory_order_release);
                while(!release.load(std::memory_order_acquire))
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                return sampler.Measure(Source(pixels),key,prior,24.0);
            };
        };
        worker.Submit(oldKey,work(oldKey));
        const auto enteredDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(2);
        while(!entered.load(std::memory_order_acquire) &&
            std::chrono::steady_clock::now()<enteredDeadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        const bool enteredOnTime=entered.load(std::memory_order_acquire);
        if(enteredOnTime)worker.Submit(currentKey,work(currentKey));
        release.store(true,std::memory_order_release);
        Assert::IsTrue(enteredOnTime,L"The first exact-frame scan must be active before the authority changes.");

        SubtitleBoxObservation ready;
        Assert::IsTrue(WaitForTake(worker,currentKey,ready),
            L"The completed raw-current-frame result remains consumable while both presentation snapshots are unavailable.");
        Assert::IsTrue(ready.pictureAuthorityUnavailableForMeasurement);
        Assert::IsFalse(ready.text.detected);
        Assert::AreEqual(1u,calls.load(),
            L"Changing only between unavailable authorities must not enqueue a duplicate active scan.");
        const auto diagnostics=worker.TakeDiagnostics();
        Assert::AreEqual<uint64_t>(1,diagnostics.fullScans);
    }

    TEST_METHOD(WorkerTrackingMatchesInlineDecisionsOnBothParitiesAndCueChanges) {
        using Fixture=CurrentExtractionFixture;
        auto f=std::make_unique<Fixture>();
        auto tracker=std::make_unique<SubtitleBoxPresentation>();
        auto control=std::make_unique<SubtitleBoxPresentation>();
        auto worker=std::make_unique<SubtitleMeasurementWorker>();
        bool previousEligible=false;
        for(uint64_t n=101;n<=110;++n) {
            auto k=f->frame.Key(n);
            k.analysisStride=2;k.cadenceSkipped=n%2==0;
            k.identity.captureTimestamp=n*166833;k.sharedPicture.identity=k.identity;
            SubtitleBoxLookahead::BindNativeGeometryHint(k);
            f->frame.Fill(64,900,160,980,uint16_t(200+n));
            if(n==105)f->frame.Fill(900,1824,936,1920,568);
            if(n==107)f->frame.Fill(900,1600,2940,2040,12);
            const auto src=f->frame.Source();
            worker->Submit(k,[k,src](SubtitleMeasurementSampler& sampler,const SubtitleBarTrackingReference&) {
                return sampler.Measure(src,k,{},59.94);
            });
            SubtitleBoxObservation now;
            // Once the prior full scan has no supported glyphs, the bounded
            // queue deliberately admits no intervening verification job.
            if(k.cadenceSkipped && !previousEligible) {
                Assert::IsTrue(n>104 && !worker->TryRead(k,now));
                continue;
            }
            Assert::IsTrue(WaitForRead(*worker,k,now),std::to_wstring(n).c_str());
            previousEligible=SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(now);
            auto preview=Fixture::Preview(now);
            const auto result=tracker->Consume(preview,250,1000./59.94);
            preview.current.preparedTracking.reset();
            const auto baseline=control->Consume(preview,250,1000./59.94);
            Assert::IsTrue(result.detected==baseline.detected && result.cue==baseline.cue &&
                result.held==baseline.held && result.lineCount==baseline.lineCount &&
                Fixture::SameRect(result.bounds,baseline.bounds) &&
                tracker->TemplateDecisionFlags()==control->TemplateDecisionFlags());
            Assert::IsFalse(control->UsedWorkerTracking());
            if(n<=104)Assert::IsTrue(result.detected);
            if(n>101 && n<=104)Assert::IsTrue(tracker->UsedWorkerTracking());
            if(n>=107)Assert::IsFalse(result.detected);
            worker->PublishTrackingReference(*tracker);
        }
    }

    TEST_METHOD(WorkerTrackingRejectsReboundMasksGeometryAndStaleEpochs) {
        auto f=std::make_unique<CurrentExtractionFixture>();
        auto seed=std::make_shared<SubtitleBoxObservation>(f->Measure(101));
        auto now=f->Measure(102);
        if(SubtitleBoxLookahead::HasCanonicalContinuity(*seed))
            seed->ink=seed->continuityEvidence->comparison;
        PreparedSubtitleTracking::Prepare(seed,now);
        const auto& proof=now.preparedTracking;
        Assert::IsTrue(proof && proof->Matches(*seed,proof->current));
        auto changed=proof->current;
        ++changed.identity.captureTimestamp;
        Assert::IsFalse(proof->Matches(*seed,changed));
        changed=proof->current;++changed.policyGeneration;
        Assert::IsFalse(proof->Matches(*seed,changed));
        changed=proof->current;++changed.continuityGeneration;
        Assert::IsFalse(proof->Matches(*seed,changed));
        changed=proof->current;++changed.identity.sourceFormatGeneration;
        Assert::IsFalse(proof->Matches(*seed,changed));
        changed=proof->current;++changed.text.lineBounds[0].left;
        Assert::IsFalse(proof->Matches(*seed,changed));
        changed=proof->current;changed.ink=seed->ink;
        Assert::IsFalse(proof->Matches(*seed,changed));
        changed=*seed;++changed.pictureBottom;
        Assert::IsFalse(proof->Matches(changed,proof->current));
        changed=*seed;changed.ink=proof->current.ink;
        Assert::IsFalse(proof->Matches(changed,proof->current));
        auto later=f->Measure(103);
        ++later.continuityGeneration;
        PreparedSubtitleTracking::Prepare(seed,later);
        Assert::IsFalse(bool(later.preparedTracking));
    }

    TEST_METHOD(FullScanCanSpanAnInputTickWithoutLosingItsCurrentPixelCheck) {
        const auto cadence=SubtitleAnalysisCadence(60000./1001.,false);
        auto fixture=std::make_unique<CurrentExtractionFixture>();
        const auto key=[&](uint64_t n) {
            auto k=fixture->frame.Key(n);
            k.analysisStride=cadence.stride;
            k.cadenceSkipped=!cadence.FullScan(n);
            k.identity.captureTimestamp=n*166833;
            k.sharedPicture.identity=k.identity;
            SubtitleBoxLookahead::BindNativeGeometryHint(k);
            return k;
        };
        const auto first=key(101),second=key(102);
        const auto pixels=fixture->frame.Source();
        std::atomic<bool> started{false},release{false};
        SubtitleMeasurementWorker worker;
        worker.BeginSourceWindow(key(99).identity);
        worker.Submit(first,[&](SubtitleMeasurementSampler& sampler,const SubtitleBarTrackingReference&) {
            started=true;
            const auto timeout=std::chrono::steady_clock::now()+std::chrono::seconds(2);
            while(!release && std::chrono::steady_clock::now()<timeout)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return sampler.Measure(pixels,first,{},60000./1001.);
        });
        const auto timeout=std::chrono::steady_clock::now()+std::chrono::seconds(2);
        while(!started && std::chrono::steady_clock::now()<timeout)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        // One HDMI tick passes while the full scan is busy. Advance the
        // existing source window without waiting or admitting a stale result.
        std::this_thread::sleep_for(std::chrono::milliseconds(18));
        worker.BeginSourceWindow(key(100).identity);
        worker.Submit(second,[&](SubtitleMeasurementSampler& sampler,const SubtitleBarTrackingReference&) {
            return sampler.Measure(pixels,second,{},60000./1001.);
        });
        SubtitleBoxObservation a,b;
        const bool pending=!worker.TryRead(first,a) && !worker.TryRead(second,b);
        release=true;
        Assert::IsTrue(started && pending);
        Assert::IsTrue(WaitForRead(worker,first,a) && WaitForRead(worker,second,b));
        Assert::IsTrue(a.text.detected && b.text.detected && b.interveningGlyphs && a.ink!=b.ink);
        Assert::IsTrue(SameAnalysisFrameIdentity(first.identity,a.identity));
        Assert::IsTrue(SameAnalysisFrameIdentity(second.identity,b.identity));
        auto changed=first;changed.analysisStride=1;
        Assert::IsFalse(worker.TryRead(changed,a));
    }

    TEST_METHOD(SourceWindowExpiresOnlyPendingOldFramesWithoutWaitingForActiveWork) {
        SubtitleMeasurementWorker worker;
        auto active=WorkerKey(1,0xA11CE);
        std::atomic_bool entered{false},release{false};
        worker.Submit(active,[&](SubtitleMeasurementSampler&,
            const SubtitleBarTrackingReference&) {
            entered.store(true,std::memory_order_release);
            while(!release.load(std::memory_order_acquire))
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            auto result=active;result.analyzed=true;return result;
        });
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(2);
        while(!entered.load(std::memory_order_acquire) &&
            std::chrono::steady_clock::now()<deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        const bool started=entered.load(std::memory_order_acquire);
        if(started) {
            const auto work=[](SubtitleBoxObservation key) {
                return [key](SubtitleMeasurementSampler&,
                    const SubtitleBarTrackingReference&) {
                    auto result=key;result.analyzed=true;return result;
                };
            };
            const auto expired=WorkerKey(2,0xA11CE);
            auto oldTransport=WorkerKey(20,0xA11CE);
            oldTransport.identity.transportGeneration=0;
            const auto current=WorkerKey(3,0xA11CE);
            worker.Submit(expired,work(expired));
            worker.Submit(oldTransport,work(oldTransport));
            worker.Submit(current,work(current));
            worker.BeginSourceWindow(current.identity);
            worker.Submit(expired,work(expired));
            release.store(true,std::memory_order_release);
            SubtitleBoxObservation result;
            Assert::IsTrue(WaitForRead(worker,current,result));
            Assert::IsFalse(worker.TryRead(expired,result));
            Assert::IsFalse(worker.TryRead(oldTransport,result));
            const auto diagnostics=worker.TakeDiagnostics();
            Assert::AreEqual(static_cast<uint64_t>(3),diagnostics.expired);
        } else release.store(true,std::memory_order_release);
        Assert::IsTrue(started,L"The blocked active scan must start before pending pruning.");
    }

    TEST_METHOD(FullPendingQueueKeepsCurrentAndNearestSources) {
        SubtitleMeasurementWorker worker;
        const auto active=WorkerKey(50,0xA11CE);
        std::atomic_bool entered{false},release{false};
        std::mutex executionMutex;
        std::vector<uint64_t> execution;
        worker.Submit(active,[&](SubtitleMeasurementSampler&,
            const SubtitleBarTrackingReference&) {
            entered.store(true,std::memory_order_release);
            while(!release.load(std::memory_order_acquire))
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            {std::lock_guard<std::mutex> guard(executionMutex);execution.push_back(active.identity.acceptedSequence);}
            auto result=active;result.analyzed=true;return result;
        });
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(2);
        while(!entered.load(std::memory_order_acquire) &&
            std::chrono::steady_clock::now()<deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        const bool started=entered.load(std::memory_order_acquire);
        if(started) {
            const auto current=WorkerKey(51,0xA11CE);
            worker.BeginSourceWindow(current.identity);
            const auto work=[&](SubtitleBoxObservation key) {
                return [&,key](SubtitleMeasurementSampler&,
                    const SubtitleBarTrackingReference&) {
                    {std::lock_guard<std::mutex> guard(executionMutex);
                        execution.push_back(key.identity.acceptedSequence);}
                    auto result=key;result.analyzed=true;return result;
                };
            };
            for(uint64_t sequence=52;sequence<=59;++sequence) {
                const auto future=WorkerKey(sequence,0xA11CE);
                worker.Submit(future,work(future));
            }
            const auto farther=WorkerKey(60,0xA11CE);
            worker.Submit(farther,work(farther));
            worker.Submit(current,work(current));
            release.store(true,std::memory_order_release);
            SubtitleBoxObservation result;
            Assert::IsTrue(WaitForRead(worker,current,result));
            {std::lock_guard<std::mutex> guard(executionMutex);
                Assert::IsTrue(execution.size()>=2);
                Assert::AreEqual(static_cast<uint64_t>(50),execution[0]);
                Assert::AreEqual(static_cast<uint64_t>(51),execution[1],
                    L"The current source must execute immediately after the active scan.");}
            Assert::IsFalse(worker.TryRead(WorkerKey(59,0xA11CE),result));
            Assert::IsFalse(worker.TryRead(farther,result));
            const auto diagnostics=worker.TakeDiagnostics();
            Assert::AreEqual(static_cast<uint64_t>(2),diagnostics.dropped);
            Assert::AreEqual(static_cast<uint64_t>(10),diagnostics.submitted);
        } else release.store(true,std::memory_order_release);
        Assert::IsTrue(started,L"The blocked active scan must start before filling pending capacity.");
    }
    TEST_METHOD(NewTransportCurrentRequestSupersedesOldFullPendingQueueWithoutPriming) {
        SubtitleMeasurementWorker worker;
        const auto active=WorkerKey(1,0xA11CE);
        std::atomic_bool entered{false},release{false};
        worker.Submit(active,[&](SubtitleMeasurementSampler&,
            const SubtitleBarTrackingReference&) {
            entered.store(true,std::memory_order_release);
            while(!release.load(std::memory_order_acquire))
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            auto result=active;result.analyzed=true;return result;
        });
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(2);
        while(!entered.load(std::memory_order_acquire) &&
            std::chrono::steady_clock::now()<deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        const bool started=entered.load(std::memory_order_acquire);
        if(started) {
            const auto work=[](SubtitleBoxObservation key) {
                return [key](SubtitleMeasurementSampler&,
                    const SubtitleBarTrackingReference&) {
                    auto result=key;result.analyzed=true;return result;
                };
            };
            for(uint64_t sequence=2;sequence<=9;++sequence) {
                const auto old=WorkerKey(sequence,0xA11CE);
                worker.Submit(old,work(old));
            }
            auto fresh=WorkerKey(1,0xA11CE);
            fresh.identity.transportGeneration=2;
            worker.Submit(fresh,work(fresh));
            release.store(true,std::memory_order_release);
            SubtitleBoxObservation result;
            Assert::IsTrue(WaitForRead(worker,fresh,result));
            Assert::IsFalse(worker.TryRead(WorkerKey(9,0xA11CE),result));
            const auto diagnostics=worker.TakeDiagnostics();
            Assert::AreEqual(static_cast<uint64_t>(1),diagnostics.dropped);
            Assert::AreEqual(static_cast<uint64_t>(10),diagnostics.submitted);
        } else release.store(true,std::memory_order_release);
        Assert::IsTrue(started);
    }
    TEST_METHOD(BacklogRetirementPreservesExactSharedLocalGlyphsForReconstructionOnly) {
        using F=CurrentExtractionFixture;
        for(bool upper:{true,false}) {
            auto f=std::make_unique<F>(upper,2);
            auto previous=f->Measure(442);
            auto scan=f->Measure(444);
            Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(scan));
            Assert::IsTrue(upper?scan.glyphLocalTop:scan.glyphLocalBottom);
            const auto before=scan.continuityGeneration;
            // The already accepted native planes were published at 440. The
            // worker measured 444 before 443 was retired from the queue.
            scan.sharedPicture.identity=f->frame.Key(440).identity;
            scan.subtitleArProof.accepted=true;
            scan.text.cleanupEstimate=scan.text.bounds;
            auto key=f->frame.Key(444);
            key.sharedPicture=scan.sharedPicture;
            std::atomic_uint scans{0};
            auto worker=std::make_unique<SubtitleMeasurementWorker>();
            worker->Submit(key,[scan,&scans](SubtitleMeasurementSampler&,const SubtitleBarTrackingReference&){
                ++scans;
                return scan;
            });
            SubtitleBoxObservation ready;
            Assert::IsTrue(WaitForRead(*worker,key,ready));
            auto tracker=std::make_unique<SubtitleBoxPresentation>();
            Assert::IsTrue(tracker->Consume(F::Preview(previous),250,1000./24).detected);
            const auto prior=tracker->AcceptedTemplateIdentity();
            Assert::IsTrue(prior.acceptedSequence==442 && tracker->AcceptedTemplateContinuity()==before);
            auto current=key;
            current.sharedPicture.identity=prior;
            ++current.continuityGeneration;
            auto read=[&](const SubtitleBoxObservation& request) {
                return worker->TryRead(request,ready,true,nullptr,nullptr,1,before);
            };
            Assert::IsFalse(worker->TryRead(current,ready,true));
            Assert::IsFalse(worker->TryRead(current,ready,false,nullptr,nullptr,1,before));
            Assert::IsFalse(worker->TryRead(current,ready,true,nullptr,nullptr,0,before));
            Assert::IsFalse(worker->TryRead(current,ready,true,nullptr,nullptr,1,before-1));
            auto wrong=current; ++wrong.continuityGeneration; Assert::IsFalse(read(wrong));
            wrong=current; ++wrong.identity.sourceFrameNumber; Assert::IsFalse(read(wrong));
            wrong=current; ++wrong.identity.captureTimestamp; Assert::IsFalse(read(wrong));
            wrong=current; ++wrong.identity.analysisDomainKey; Assert::IsFalse(read(wrong));
            wrong=current; ++wrong.analysisStride; Assert::IsFalse(read(wrong));
            wrong=current; ++wrong.policyGeneration; Assert::IsFalse(read(wrong));
            wrong=current; ++wrong.sharedPicture.bounds.top; Assert::IsFalse(read(wrong));
            wrong=current; wrong.discontinuity=true; Assert::IsFalse(read(wrong));
            Assert::IsTrue(read(current));
            Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(ready));
            Assert::IsTrue(ready.ink==scan.ink && ready.identity.acceptedSequence==444);
            Assert::IsFalse(ready.subtitleArProof.accepted || ready.barAuthority ||
                ready.workerContinuation || ready.workerBacking || ready.preparedTracking ||
                ready.continuityEvidence || ready.text.held || ready.text.cleanupEstimate.Valid());
            auto preview=F::Preview(ready);
            const auto text=tracker->Consume(preview,250,1000./24,&prior,true);
            Assert::IsTrue(text.detected && !text.held);
            SubtitleCutPastePresentation cutter;
            SubtitleLayoutAnchor anchor;
            Assert::IsTrue(F::Compose(cutter,anchor,text,preview).valid);
            Assert::IsTrue(worker->TryRead(key,ready));
            Assert::IsTrue(ready.continuityGeneration==before && ready.subtitleArProof.accepted);
            Assert::IsTrue(scans.load()==1);
        }
    }
    TEST_METHOD(BacklogRetirementRejectsUnavailableOrUnverifiedSharedGlyphs) {
        auto f=std::make_unique<CurrentExtractionFixture>(true,2);
        const auto original=f->Measure(444);
        const auto key=f->frame.Key(444);
        auto current=key;
        ++current.continuityGeneration;
        auto reject=[&](const SubtitleBoxObservation& scan) {
            auto worker=std::make_unique<SubtitleMeasurementWorker>();
            worker->Submit(key,[scan](SubtitleMeasurementSampler&,const SubtitleBarTrackingReference&){
                return scan;
            });
            SubtitleBoxObservation ready;
            Assert::IsTrue(WaitForRead(*worker,key,ready));
            Assert::IsFalse(worker->TryRead(current,ready,true,nullptr,nullptr,1,key.continuityGeneration));
        };
        auto scan=original;scan.text.detected=false;reject(scan);
        scan=original;scan.text.held=true;reject(scan);
        scan=original;scan.text.workLimit=true;reject(scan);
        scan=original;scan.pendingRefresh=true;reject(scan);
        scan=original;scan.analysisRefresh=true;reject(scan);
        scan=original;scan.barTrackingAuthority=true;reject(scan);
        scan=original;++scan.glyphSupportIdentity.acceptedSequence;reject(scan);
        scan=original;++scan.glyphSupportContinuity;reject(scan);
        scan=original;scan.ink.reset();reject(scan);
    }
    TEST_METHOD(BacklogTokenReusesOnlyCompletedExactCurrentGlyphAndNativeBars) {
        SubtitleMeasurementWorker worker;
        auto oldKey=WorkerKey(51,0xA11CE);
        oldKey.continuityGeneration=21;
        std::atomic_uint scans{0};
        worker.Submit(oldKey,[oldKey,&scans](SubtitleMeasurementSampler&,
            const SubtitleBarTrackingReference&) {
            ++scans;
            auto scan=oldKey;
            scan.analyzed=scan.independentBarAnalysis=scan.barAuthority=true;
            scan.pictureTop=30;scan.pictureBottom=330;
            scan.barEvidence.available=true;
            scan.barEvidence.top=30;scan.barEvidence.bottom=330;
            scan.text.detected=true;scan.text.lineCount=1;
            scan.text.bounds=scan.text.lineBounds[0]={200,300,400,325};
            auto ink=std::make_shared<SubtitleInkSnapshot>();
            ink->width=2;ink->height=2;ink->step=4;
            ink->sourceRows={300,304};
            ink->rawInk={1};ink->ownedInk={1};
            scan.ink=ink;
            scan.subtitleArProof.accepted=true; // Old AR continuity must be discarded.
            return scan;
        });
        SubtitleBoxObservation first;
        Assert::IsTrue(WaitForRead(worker,oldKey,first));
        auto current=oldKey;current.continuityGeneration=22;
        SubtitleBoxObservation ready;
        Assert::IsFalse(worker.TryRead(current,ready),
            L"A continuity mismatch alone does not authorize re-association.");
        Assert::IsTrue(worker.TryRead(current,ready,true),
            L"An explicit backlog-only token may reuse the immutable exact-frame scan.");
        Assert::IsTrue(ready.continuityGeneration==22);
        Assert::IsTrue(ready.text.detected);
        Assert::IsFalse(ready.subtitleArProof.accepted);
        Assert::IsTrue(SubtitleBoxLookahead::CanReuseMeasurement(ready,current.identity,
            current.width,current.height,current.policyGeneration,current.continuityGeneration,
            false,{},current.scriptHint));
        Assert::AreEqual(1u,scans.load());
        auto wrong=current;wrong.identity.analysisDomainKey++;
        Assert::IsFalse(worker.TryRead(wrong,ready,true));
        wrong=current;wrong.identity.acceptedSequence++;
        Assert::IsFalse(worker.TryRead(wrong,ready,true));
        wrong=current;wrong.policyGeneration++;
        Assert::IsFalse(worker.TryRead(wrong,ready,true));
        wrong=current;wrong.discontinuity=true;
        Assert::IsFalse(worker.TryRead(wrong,ready,true));
    }
    TEST_METHOD(BacklogRebindRejectsTrackedChangedOrIncompleteGlyphEvidence) {
        SubtitleBoxObservation scan=WorkerKey(61,0xA11CE);
        scan.analyzed=scan.independentBarAnalysis=scan.barAuthority=true;
        scan.pictureTop=30;scan.pictureBottom=330;
        scan.barEvidence.available=true;scan.barEvidence.top=30;scan.barEvidence.bottom=330;
        scan.text.detected=true;scan.text.lineCount=1;
        scan.ink=std::make_shared<SubtitleInkSnapshot>();
        const auto accepted=scan;
        auto unusedPredecessor=accepted;
        unusedPredecessor.hasBarTrackingReference=true;
        Assert::IsTrue(SubtitleBoxLookahead::RebindCompletedIndependentScanAfterBacklog(
            unusedPredecessor,22,true),
            L"An offered predecessor is harmless when neither edge used it.");
        Assert::IsFalse(SubtitleBoxLookahead::RebindCompletedIndependentScanAfterBacklog(
            scan,22,false));
        for(int scenario=0;scenario<7;++scenario) {
            scan=accepted;
            if(scenario==0)scan.text.detected=false;
            if(scenario==1)scan.text.held=true;
            if(scenario==2)scan.text.workLimit=true;
            if(scenario==3)scan.barTrackingAuthority=true;
            if(scenario==4)scan.barEvidence.bottomRevalidatedAtReference=true;
            if(scenario==5)scan.barEvidence.captionBackedBottom=true;
            if(scenario==6)scan.ink.reset();
            Assert::IsFalse(SubtitleBoxLookahead::RebindCompletedIndependentScanAfterBacklog(
                scan,22,true));
        }
    }
    struct PendingStackTrial {
        SubtitlePendingMeasurementGuard guard;
        SubtitleBoxPreview preview;
        AnalysisLumaSource source;
    };
    static DWORD WINAPI RunPendingStackTrial(void* context) {
        // RenderLoop and RenderLocked already own much of the 1 MiB stack.
        // Keep fixtures on the calling thread and exercise accepted and rejected seeds.
        auto& trial=*static_cast<PendingStackTrial*>(context);
        __try {
            for (int iteration=0;iteration<20;++iteration) {
                const bool oversized=(iteration%2)==0;
                auto& current=trial.preview.current.text;
                current.lineBounds[0]=oversized ? SubtitleBoxRect{0,0,1280,720} : SubtitleBoxRect{40,40,120,70};
                trial.preview.text=current;
                const bool accepted=trial.guard.RememberAccepted(trial.preview,current,trial.source,16.68,250);
                if (accepted==oversized) return 1;
                if (oversized && strcmp(trial.guard.DecisionReason(),"seed-sample-unavailable")!=0) return 2;
            }
            trial.guard.Reset();
            return 0;
        } __except(GetExceptionCode()==EXCEPTION_STACK_OVERFLOW ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
            _resetstkoflw();
            return 3;
        }
    }
    TEST_METHOD(PendingSeedRejectionFitsRemainingRenderStackAndAcceptsNextCue) {
        auto trial=std::make_unique<PendingStackTrial>();
        std::vector<uint16_t> pixels(1280*720*3/2,512<<6);
        auto& s=trial->source;
        s.width=1280;s.height=720;s.rowBytes=s.chromaRowBytes=2560;
        s.format=AnalysisLumaFormat::P010;s.generation=1;
        s.data=reinterpret_cast<const uint8_t*>(pixels.data());s.dataBytes=pixels.size()*sizeof(uint16_t);
        auto& p=trial->preview;p.available=true;
        auto& k=p.current;k.width=s.width;k.height=s.height;k.barAuthority=k.analyzed=true;
        k.text.detected=true;k.text.lineCount=1;k.text.cue=1;
        HANDLE thread=CreateThread(nullptr,128*1024,RunPendingStackTrial,trial.get(),STACK_SIZE_PARAM_IS_A_RESERVATION,nullptr);
        Assert::IsNotNull(thread);
        const DWORD wait=WaitForSingleObject(thread,INFINITE);
        DWORD code=STILL_ACTIVE;
        const bool read=GetExitCodeThread(thread,&code)!=0;
        CloseHandle(thread);
        Assert::IsTrue(wait==WAIT_OBJECT_0 && read && code==0,L"Pending rejection must leave enough render stack for the next valid cue.");
    }
    TEST_METHOD(AcceptedCompleteExtractionSeedsCurrentPixelPendingFallback) {
        auto pixels=PixelsWithCurrentBars();SubtitlePendingMeasurementGuard guard;auto ready=Ready(1);
        const auto bars=ExtractSubtitleBarEvidence(Source(pixels));
        Assert::IsTrue(bars.available);Assert::AreEqual(12,bars.top);Assert::AreEqual(78,bars.bottom);
        Assert::IsTrue(guard.RememberAccepted(ready,ready.text,Source(pixels),40,250));
        auto pending=Pending(2);
        Assert::IsTrue(guard.Resolve(pending,Source(pixels),40,250));
        Assert::IsTrue(pending.current.pendingRefresh);
        Assert::AreEqual(3,pending.current.text.lineCount);
        for(int line=0;line<3;++line)
            Assert::AreEqual(ready.text.lineBounds[line].top,pending.current.text.lineBounds[line].top);
    }
    TEST_METHOD(CompletedThreeLineBacklogScanSeedsNextPendingOnlyWithTrackerCertificate) {
        auto pixels=PixelsWithCurrentBars();SubtitleBoxPresentation tracker;SubtitleBoxResult accepted;
        const auto preview=ReassociateThreeLineCue(tracker,pixels,accepted);
        SubtitlePendingMeasurementGuard guard;
        Assert::IsFalse(guard.RememberAccepted(preview,accepted,Source(pixels),40,250));
        auto missing=PendingAfterReassociation(6);
        Assert::IsFalse(guard.Resolve(missing,Source(pixels),40,250),L"Reproduces the old no-accepted-seed loss.");
        Assert::IsTrue(guard.RememberAccepted(preview,accepted,Source(pixels),40,250,
            &tracker.AcceptedCueSeedCertificate()));
        Assert::AreEqual("accepted-existing-cue-certified",guard.DecisionReason());
        auto pending=PendingAfterReassociation(6);
        Assert::IsTrue(guard.Resolve(pending,Source(pixels),40,250));
        const auto retained=tracker.Consume(pending,250,40);
        Assert::IsTrue(retained.detected);Assert::AreEqual(3,retained.lineCount);
        Assert::AreEqual(accepted.cue,retained.cue);
        for(int line=0;line<3;++line)
            Assert::AreEqual(accepted.lineBounds[line].top,retained.lineBounds[line].top);
    }
    TEST_METHOD(UnresolvedFreshThreeLineCueCannotMintPendingSeedCertificate) {
        auto pixels=PixelsWithCurrentBars();auto current=CompleteThreeLineScan(1,pixels);
        const auto preview=SubtitleBoxLookahead::Resolve(&current,1,11,21);
        SubtitleBoxPresentation tracker;const auto accepted=tracker.Consume(preview);
        Assert::IsFalse(accepted.detected);
        SubtitlePendingMeasurementGuard guard;
        Assert::IsFalse(guard.RememberAccepted(preview,current.text,Source(pixels),40,250,
            &tracker.AcceptedCueSeedCertificate()));
        const SubtitleAcceptedCueSeedCertificate empty;
        Assert::IsFalse(guard.RememberAccepted(preview,current.text,Source(pixels),40,250,&empty));
    }
    TEST_METHOD(CertifiedSeedRejectsPartialRawChangedInkContextAndHeldRenewal) {
        for(int defect=0;defect<23;++defect) {
            auto pixels=PixelsWithCurrentBars();SubtitleBoxPresentation tracker;SubtitleBoxResult accepted;
            auto preview=ReassociateThreeLineCue(tracker,pixels,accepted);
            const auto certificate=tracker.AcceptedCueSeedCertificate();
            if(defect==0)preview.current.text.lineCount=2;
            if(defect==1)preview.current.text.capturePanel.top=60;
            if(defect==2)preview.current.identity.acceptedSequence++;
            if(defect==3)preview.current.identity.transportGeneration++;
            if(defect==4)preview.current.identity.sourceFormatGeneration++;
            if(defect==5)preview.current.identity.analysisDomainKey++;
            if(defect==6)preview.current.identity.viewportGeneration++;
            if(defect==7)preview.current.identity.rendererGeneration++;
            if(defect==8)preview.policyGeneration++;
            if(defect==9)preview.continuityGeneration++;
            if(defect==10)preview.current.pendingRefresh=true;
            if(defect==11)preview.current.analysisRefresh=true;
            if(defect==12)preview.current.discontinuity=true;
            if(defect==13)preview.current.independentBarAnalysis=false;
            if(defect==14)preview.current.text.workLimit=true;
            if(defect==15)accepted.held=true;
            if(defect==16)accepted.revised=true;
            if(defect==17)accepted.lineBounds[0].top++;
            if(defect==18)preview.current.pictureBottom++;
            if(defect==19)preview.current.barEvidence.bottomRevalidatedAtReference=true;
            if(defect==20)preview.current.barEvidence.captionBackedBottom=true;
            if(defect==21)preview.current.scriptHint=SubtitleScriptHint::Arabic;
            if(defect==22) {
                auto changed=std::make_shared<SubtitleInkSnapshot>(*preview.current.ink);
                changed->rawInk.assign(changed->rawInk.size(),0);preview.current.ink=changed;
            }
            SubtitlePendingMeasurementGuard guard;
            Assert::IsFalse(guard.RememberAccepted(preview,accepted,Source(pixels),40,250,&certificate));
            auto pending=PendingAfterReassociation(6);Assert::IsFalse(guard.Resolve(pending,Source(pixels),40,250));
        }
    }
    TEST_METHOD(CertifiedSeedCannotHoldRemovedLineCueEndOrLostPhysicalBar) {
        for(int change=0;change<5;++change) {
            auto pixels=PixelsWithCurrentBars();SubtitleBoxPresentation tracker;SubtitleBoxResult accepted;
            const auto preview=ReassociateThreeLineCue(tracker,pixels,accepted);
            SubtitlePendingMeasurementGuard guard;
            Assert::IsTrue(guard.RememberAccepted(preview,accepted,Source(pixels),40,250,
                &tracker.AcceptedCueSeedCertificate()));
            if(change<3)for(int y=50+12*change;y<56+12*change;++y)for(int x=50;x<110;++x)
                pixels[y*160+x]=uint16_t((y<78?300:64)<<6);
            if(change==3)std::fill(pixels.begin(),pixels.begin()+160*90,uint16_t(64<<6));
            if(change==4)for(int y=0;y<90;++y)for(int x=0;x<160;++x)
                if(y<12 || y>=78)pixels[y*160+x]=uint16_t(300<<6);
            auto pending=PendingAfterReassociation(6);
            Assert::IsFalse(guard.Resolve(pending,Source(pixels),40,250));
            Assert::IsFalse(pending.available);
        }
    }
    TEST_METHOD(ExportedCertificateCannotRenewPendingBudgetOrSurviveRepeatedConsume) {
        auto pixels=PixelsWithCurrentBars();SubtitleBoxPresentation tracker;SubtitleBoxResult accepted;
        const auto preview=ReassociateThreeLineCue(tracker,pixels,accepted);
        const auto certificate=tracker.AcceptedCueSeedCertificate();SubtitlePendingMeasurementGuard guard;
        Assert::IsTrue(guard.RememberAccepted(preview,accepted,Source(pixels),40,250,&certificate));
        tracker.Consume(preview,250,40);
        Assert::IsFalse(tracker.AcceptedCueSeedCertificate().Matches(preview,accepted));
        Assert::IsFalse(guard.RememberAccepted(preview,accepted,Source(pixels),40,250,
            &tracker.AcceptedCueSeedCertificate()),L"A repeated presentation must neither clear nor renew its seed.");
        for(uint64_t sequence=6;sequence<=11;++sequence) {
            auto pending=PendingAfterReassociation(sequence);
            Assert::IsTrue(guard.Resolve(pending,Source(pixels),40,250));
            Assert::IsFalse(guard.RememberAccepted(preview,accepted,Source(pixels),40,250,&certificate));
        }
        auto expired=PendingAfterReassociation(12);Assert::IsFalse(guard.Resolve(expired,Source(pixels),40,250));
        Assert::IsFalse(guard.RememberAccepted(preview,accepted,Source(pixels),40,250,&certificate));
        tracker.Consume(preview,250,40);
        Assert::IsFalse(tracker.AcceptedCueSeedCertificate().Matches(preview,accepted));
    }
    TEST_METHOD(PartialDetectionPruningAndNarrowCaptureCannotSeedSmallerFallback) {
        for(int scenario=0;scenario<4;++scenario) {
            auto pixels=PixelsWithCurrentBars();SubtitlePendingMeasurementGuard guard;auto initial=Ready(1);
            Assert::IsTrue(guard.RememberAccepted(initial,initial.text,Source(pixels),40,250));
            auto partial=Ready(2);const auto accepted=partial.text;
            if(scenario==0)partial.current.text.lineCount=2;
            if(scenario==1)partial.text.lineCount=2;
            if(scenario==2)partial.current.text.capturePanel.top=60;
            if(scenario==3)partial.text.capturePanel.top=60;
            Assert::IsFalse(guard.RememberAccepted(partial,accepted,Source(pixels),40,250));
            auto pending=Pending(3);
            Assert::IsFalse(guard.Resolve(pending,Source(pixels),40,250));
            Assert::IsFalse(pending.available);
        }
    }
    TEST_METHOD(PendingSeedNeverPromotesUnacceptedDetectorRows) {
        auto pixels=PixelsWithCurrentBars();SubtitlePendingMeasurementGuard guard;auto ready=Ready(1);
        auto accepted=ready.text;accepted.lineCount=2;
        accepted.lineBounds[2]={};accepted.lineCapturePanels[2]={};accepted.linePanels[2]={};
        Assert::IsTrue(guard.RememberAccepted(ready,accepted,Source(pixels),40,250));
        auto pending=Pending(2);
        Assert::IsTrue(guard.Resolve(pending,Source(pixels),40,250));
        Assert::AreEqual(2,pending.current.text.lineCount);
        Assert::IsFalse(pending.current.text.lineBounds[2].Valid());
    }
    TEST_METHOD(PendingFallbackRejectsChangedAnalysisDomainWithIdenticalPixels) {
        auto pixels=PixelsWithCurrentBars();SubtitlePendingMeasurementGuard guard;auto ready=Ready(1);
        ready.current.identity.analysisDomainKey=11;
        ready.current.sharedPicture.required=false;
        Assert::IsTrue(guard.RememberAccepted(ready,ready.text,Source(pixels),40,250));
        auto pending=Pending(2);
        pending.current.identity.analysisDomainKey=12;
        pending.current.sharedPicture.required=false;
        Assert::IsFalse(guard.Resolve(pending,Source(pixels),40,250));
        Assert::AreEqual("pending-context-changed",guard.DecisionReason());
        Assert::AreEqual(static_cast<uint32_t>(SubtitlePendingMeasurementGuard::ContextDomain),
            guard.DecisionDiagnostics().contextMismatch);
        Assert::IsFalse(pending.available);
    }

    TEST_METHOD(PendingQueueBridgeRequiresCurrentNativePixelsAndClearsNonSubtitleAuthority) {
        auto pixels=PixelsWithCurrentBars();SubtitlePendingMeasurementGuard guard;auto ready=Ready(1);
        ready.current.subtitleArProof.accepted=true;
        ready.current.subtitleArDarkness.global.nearBlack=true;
        ready.futureAvailable=true;ready.followingCount=1;
        ready.following[0]=ready.current;ready.matchingFrames=3;
        ready.currentLinesConfirmed=true;ready.newScanFrames=2;ready.newScanMs=17;
        Assert::IsTrue(guard.RememberAccepted(ready,ready.text,Source(pixels),40,250));
        auto pending=Pending(3);pending.current.continuityGeneration=22;pending.continuityGeneration=22;
        const auto token=ready.current.identity;
        Assert::IsTrue(ResolvePendingQueue(guard,pending,Source(pixels),40,250,&token,true,0));
        Assert::IsTrue(pending.available && pending.current.pendingRefresh);
        Assert::IsTrue(SameAnalysisFrameIdentity(Identity(3),pending.current.identity));
        Assert::AreEqual(uint64_t(22),pending.continuityGeneration);
        Assert::AreEqual(uint64_t(22),pending.current.continuityGeneration);
        Assert::AreEqual(ready.text.cue,pending.text.cue);
        Assert::AreEqual(3,pending.text.lineCount);
        Assert::IsTrue(guard.DecisionDiagnostics().glyphSamplesChecked>0);
        Assert::IsTrue(guard.DecisionDiagnostics().barsAvailable);
        Assert::IsFalse(pending.current.subtitleArProof.accepted);
        Assert::IsFalse(pending.current.subtitleArDarkness.global.nearBlack);
        Assert::IsFalse(pending.current.barTrackingAuthority);
        Assert::IsFalse(pending.current.currentAnchorUsesTrackedEdge);
        Assert::IsFalse(pending.futureAvailable || pending.currentLinesConfirmed);
        Assert::AreEqual(0u,pending.followingCount);
        Assert::AreEqual(uint64_t(0),pending.following[0].identity.acceptedSequence);
        Assert::AreEqual(1u,pending.matchingFrames);
        Assert::AreEqual(0u,pending.newScanFrames);
        Assert::AreEqual(0.0,pending.newScanMs);
    }
    TEST_METHOD(PendingQueueBridgeNeverRelaxesOtherContextOrTokenRequirements) {
        for(int scenario=0;scenario<22;++scenario) {
            auto pixels=PixelsWithCurrentBars();SubtitlePendingMeasurementGuard guard;auto ready=Ready(1);
            Assert::IsTrue(guard.RememberAccepted(ready,ready.text,Source(pixels),40,250));
            auto pending=Pending(3);pending.current.continuityGeneration=22;pending.continuityGeneration=22;
            auto token=ready.current.identity;const ActivePictureFrameIdentity* tokenPointer=&token;
            bool queueOnly=true;auto source=Source(pixels);
            switch(scenario) {
            case 0: pending.current.discontinuity=true;break;
            case 1: ++pending.current.identity.transportGeneration;break;
            case 2: ++pending.current.identity.sourceFormatGeneration;break;
            case 3: ++pending.current.identity.analysisDomainKey;break;
            case 4: ++pending.current.identity.viewportGeneration;break;
            case 5: ++pending.current.identity.rendererGeneration;break;
            case 6: ++pending.current.policyGeneration;++pending.policyGeneration;break;
            case 7: ++pending.current.nearBarDistance;break;
            case 8: pending.current.scriptHint=SubtitleScriptHint::Arabic;break;
            case 9: --pending.current.width;break;
            case 10: source.data=nullptr;break;
            case 11: queueOnly=false;break;
            case 12: tokenPointer=nullptr;break;
            case 13: --token.acceptedSequence;break;
            case 14: ++token.analysisDomainKey;break;
            case 15: ++pending.policyGeneration;break;
            case 16: ++pending.continuityGeneration;break;
            case 17: pending.current.continuityGeneration=pending.continuityGeneration=20;break;
            case 18: pending.current.continuityGeneration=pending.continuityGeneration=0;break;
            case 19: ++pending.current.optimizationMode;break;
            case 20: pending.current.identity.captureTimestamp=token.captureTimestamp;break;
            case 21: ++pending.current.identity.sourceFrameNumber;break;
            }
            Assert::IsFalse(ResolvePendingQueue(guard,pending,source,40,250,tokenPointer,queueOnly,0));
            Assert::IsFalse(pending.available);
            Assert::IsTrue(guard.DecisionDiagnostics().glyphSamplesChecked==0);
        }
    }
    TEST_METHOD(PendingQueueBridgeStillRejectsChangedGlyphChromaAndPhysicalBars) {
        for(int scenario=0;scenario<3;++scenario) {
            auto pixels=PixelsWithCurrentBars();SubtitlePendingMeasurementGuard guard;auto ready=Ready(1);
            ready.current.sharedPicture.required=false;
            Assert::IsTrue(guard.RememberAccepted(ready,ready.text,Source(pixels),40,250));
            if(scenario==0)pixels[50*160+50]=uint16_t(1000<<6);
            if(scenario==1)pixels[160*90+25*160+50]=uint16_t(700<<6);
            if(scenario==2)for(int y=0;y<12;++y)for(int x=0;x<160;++x)
                pixels[y*160+x]=uint16_t(300<<6);
            auto pending=Pending(3);pending.current.sharedPicture.required=false;
            pending.current.continuityGeneration=pending.continuityGeneration=22;
            const auto token=ready.current.identity;
            Assert::IsFalse(ResolvePendingQueue(guard,pending,Source(pixels),40,250,&token,true,0));
            Assert::IsFalse(pending.available);
            Assert::IsTrue(guard.DecisionDiagnostics().glyphSamplesChecked>0,
                L"Queue reassociation must reach current native proof, not bypass it.");
            Assert::AreEqual(scenario==2?"current-bars-changed":"current-pixels-changed",guard.DecisionReason());
        }
    }
    TEST_METHOD(PendingQueueBridgeRequiresSeedAndStrictlyForwardSource) {
        for(int scenario=0;scenario<3;++scenario) {
            auto pixels=PixelsWithCurrentBars();SubtitlePendingMeasurementGuard guard;auto ready=Ready(1);
            if(scenario!=0)Assert::IsTrue(guard.RememberAccepted(ready,ready.text,Source(pixels),40,250));
            auto pending=Pending(scenario==0?3:scenario==1?1:0);
            pending.current.continuityGeneration=pending.continuityGeneration=22;
            const auto token=ready.current.identity;
            Assert::IsFalse(ResolvePendingQueue(guard,pending,Source(pixels),40,250,&token,true,0));
            Assert::IsFalse(pending.available);
            Assert::AreEqual(scenario==0?"no-accepted-seed":"non-forward-source",guard.DecisionReason());
        }
    }
    TEST_METHOD(PendingQueueBridgeTokenMustNameLastValidatedPendingFrameNotOriginalSeed) {
        auto pixels=PixelsWithCurrentBars();SubtitlePendingMeasurementGuard guard;auto ready=Ready(1);
        Assert::IsTrue(guard.RememberAccepted(ready,ready.text,Source(pixels),40,250));
        const auto original=ready.current.identity;
        auto first=Pending(3);first.current.continuityGeneration=first.continuityGeneration=22;
        Assert::IsTrue(ResolvePendingQueue(guard,first,Source(pixels),40,250,&original,true,0));
        auto next=Pending(5);next.current.continuityGeneration=next.continuityGeneration=23;
        Assert::IsFalse(ResolvePendingQueue(guard,next,Source(pixels),40,250,&original,true,0));
        Assert::IsFalse(next.available);
        Assert::IsTrue(guard.DecisionDiagnostics().glyphSamplesChecked==0);
    }
    TEST_METHOD(PendingQueueBridgePreservesEntireLeaseAcrossSuccessiveRetirements) {
        auto pixels=PixelsWithCurrentBars();SubtitlePendingMeasurementGuard guard;auto ready=Ready(1);
        Assert::IsTrue(guard.RememberAccepted(ready,ready.text,Source(pixels),50,250));
        auto token=ready.current.identity;
        auto first=Pending(3);first.current.continuityGeneration=first.continuityGeneration=22;
        Assert::IsTrue(ResolvePendingQueue(guard,first,Source(pixels),50,250,&token,true,0)); // 100ms
        // Re-presenting recovered output cannot reseed or refresh its lease.
        Assert::IsFalse(ResolvePendingQueue(guard,first,Source(pixels),50,250,&token,true,0));
        auto middle=Pending(4);middle.current.continuityGeneration=middle.continuityGeneration=22;
        Assert::IsTrue(ResolvePendingQueue(guard,middle,Source(pixels),50,250,nullptr,false,0)); // 150ms
        token=middle.current.identity;
        auto last=Pending(6);last.current.continuityGeneration=last.continuityGeneration=23;
        Assert::IsTrue(ResolvePendingQueue(guard,last,Source(pixels),50,250,&token,true,0)); // 250ms
        Assert::AreEqual(uint64_t(23),last.current.continuityGeneration);
        auto expired=Pending(7);expired.current.continuityGeneration=expired.continuityGeneration=23;
        Assert::IsFalse(ResolvePendingQueue(guard,expired,Source(pixels),50,250,nullptr,false,0));
        Assert::AreEqual("pending-budget-expired",guard.DecisionReason());
        token=last.current.identity;
        auto after=Pending(9);after.current.continuityGeneration=after.continuityGeneration=24;
        Assert::IsFalse(ResolvePendingQueue(guard,after,Source(pixels),50,250,&token,true,0));
        Assert::AreEqual("no-accepted-seed",guard.DecisionReason());
    }
    TEST_METHOD(PendingGuardReportsQueueContinuityWithoutRelaxingIt) {
        auto pixels=PixelsWithCurrentBars();SubtitlePendingMeasurementGuard guard;auto ready=Ready(1);
        Assert::IsTrue(guard.RememberAccepted(ready,ready.text,Source(pixels),40,250));
        auto pending=Pending(2);
        ++pending.current.continuityGeneration;
        Assert::IsFalse(guard.Resolve(pending,Source(pixels),40,250));
        Assert::AreEqual("pending-context-changed",guard.DecisionReason());
        Assert::AreEqual(static_cast<uint32_t>(SubtitlePendingMeasurementGuard::ContextContinuity),
            guard.DecisionDiagnostics().contextMismatch);
        Assert::IsTrue(guard.DecisionDiagnostics().glyphSamplesChecked==0);
        Assert::IsFalse(pending.available);
    }
    TEST_METHOD(PendingGuardReportsExactChangedGlyphPixel) {
        auto pixels=PixelsWithCurrentBars();SubtitlePendingMeasurementGuard guard;auto ready=Ready(1);
        Assert::IsTrue(guard.RememberAccepted(ready,ready.text,Source(pixels),40,250));
        pixels[50*160+50]=uint16_t(1000<<6);
        auto pending=Pending(2);
        Assert::IsFalse(guard.Resolve(pending,Source(pixels),40,250));
        Assert::AreEqual("current-pixels-changed",guard.DecisionReason());
        const auto& detail=guard.DecisionDiagnostics();
        Assert::IsTrue(detail.glyphSamplesChecked>0);
        Assert::AreEqual(50,detail.glyphMismatchX);
        Assert::AreEqual(50,detail.glyphMismatchY);
        Assert::IsFalse(pending.available);
    }
    TEST_METHOD(PendingGuardReportsCurrentBarFailureWithoutCaptionAuthority) {
        auto pixels=PixelsWithCurrentBars();SubtitlePendingMeasurementGuard guard;auto ready=Ready(1);
        ready.current.sharedPicture.required=false;
        Assert::IsTrue(guard.RememberAccepted(ready,ready.text,Source(pixels),40,250));
        // Fill the former top bar with picture-level pixels. Glyphs are unchanged,
        // so rejection must come from the current native bar proof.
        for(int y=0;y<12;++y)for(int x=0;x<160;++x)
            pixels[y*160+x]=uint16_t(300<<6);
        auto pending=Pending(2);pending.current.sharedPicture.required=false;
        Assert::IsFalse(guard.Resolve(pending,Source(pixels),40,250));
        Assert::AreEqual("current-bars-changed",guard.DecisionReason());
        const auto& detail=guard.DecisionDiagnostics();
        Assert::IsTrue(detail.glyphSamplesChecked>0);
        Assert::AreEqual(12,detail.expectedTop);
        Assert::AreEqual(78,detail.expectedBottom);
        Assert::IsTrue(!detail.barsAvailable || detail.measuredTop!=detail.expectedTop);
        Assert::IsFalse(pending.available);
    }
    TEST_METHOD(AcceptedSeedStillRejectsChangedCurrentPixels) {
        auto pixels=PixelsWithCurrentBars();SubtitlePendingMeasurementGuard guard;auto ready=Ready(1);
        Assert::IsTrue(guard.RememberAccepted(ready,ready.text,Source(pixels),40,250));
        pixels[50*160+50]=uint16_t(1000<<6);
        auto pending=Pending(2);
        Assert::IsFalse(guard.Resolve(pending,Source(pixels),40,250));
        Assert::IsFalse(pending.available);
    }
};
}
