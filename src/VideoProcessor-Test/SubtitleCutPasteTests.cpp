#include "pch.h"
#include "CppUnitTest.h"
#include <SubtitleCutPaste.h>
#include "SubtitleCurrentExtractionFixture.h"
#include "SubtitleTerminalCrossingFixture.h"
#include <SubtitleTemporalFill.h>
#include <SubtitleCutPasteShader.h>
#include <SubtitleBackingLip.h>
#include <SubtitleBackingPresentation.h>
#include <SubtitleEstimatedCleanup.h>
#include <libplacebo/d3d11.h>
#include <vprenderer/VpPrecompiledPrograms.h>
#include <vprenderer/VpSha256.h>
#include <libplacebo/gpu.h>
#include <cstdint>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>
#include <utility>
#include <chrono>
#include <memory>
#include <SubtitlePreviewMode.h>
#include <climits>
#include <limits>
#include <ConfigFile.h>
#include <RendererProfileConfig.h>
#include <RendererConfigView.h>
#include <fstream>
#include <string>
using namespace Microsoft::VisualStudio::CppUnitTestFramework;

namespace Tests {
TEST_CLASS(SubtitleCutPasteTests) {
    TEST_METHOD(CurrentNativeFringeNeedsOwnedCoreAndSparseBackingNoiseStaysUnowned) {
        constexpr int x=1884,y=1868; // just outside a substantial glyph's right edge
        for(int variant=0;variant<11;++variant) {
            TerminalCrossingFixture f;
            f.Fill(1200,1630,2700,1790,12);
            if(variant<3) {
                // The grid sees a dim tip. Between taps the stroke joins an
                // already owned current core without crossing black pixels.
                f.Fill(x-8,y+1,x-2,y+4,568);
                f.Fill(x-5,y,x+1,y+1,128);
                if(variant==1)f.Fill(x-2,y,x,y+1,12);
                if(variant==2)for(int yy=y;yy<y+4;++yy)f.SetUV(x-2,yy,670,440);
            } else {
                f.SetY(x,y,48);
                if(variant==4)f.Fill(x,y,x+3,y+1,48); // exceeds the native collar
                if(variant==5)f.SetY(x+8,y,48); // two independent impulses
                if(variant==6)f.SetUV(x,y,560,480);
                if(variant==7)f.SetY(x,y,128); // isolated grey UI
                if(variant==8)f.SetY(x,y,568); // a bright punctuation core
                if(variant==9)f.Fill(x,y,x+2,y+1,63); // excess energy
                if(variant==10)f.Fill(0,1650,3840,1950,12); // real blank
            }
            auto key=f.Key(500+variant);key.sharedPicture.bounds.bottom=1902;
            SubtitleMeasurementSampler worker;
            const auto current=worker.Measure(f.Source(),key,{},23.976);
            const bool fringe=std::strcmp(current.glyphLocalProofReason,"current-stroke-fringe-backing")==0;
            const bool noise=std::strcmp(current.glyphLocalProofReason,"current-card-noise-backing")==0;
            Assert::AreEqual(variant==0,fringe);
            Assert::AreEqual(variant==3,noise);
            if(fringe || noise) {
                Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(current));
                Assert::IsFalse(current.ink->Get(x/4,y/4,true));
                Assert::AreEqual(1902,current.pictureBottom);
                size_t samples=0;
                Assert::IsFalse(ConnectedCurrentGlyphFringe(f.Source(),current.text,*current.ink,x,y,samples,24));
                Assert::IsFalse(IsolatedCurrentBackingNoise(f.Source(),current.text,*current.ink,x,y,samples,24));
                if(noise) {
                    size_t inspected=0;
                    Assert::IsFalse(IsolatedCurrentBackingNoise(f.Source(),current.text,*current.ink,x+1,y,inspected,25));
                    Assert::AreEqual(size_t(25),inspected); // nearby noise cannot nominate a dark center
                }
                Assert::AreEqual(size_t(0),samples);
            } else if(variant!=8) {
                Assert::IsFalse(current.text.detected);
            } else if(current.text.detected) {
                // A different independent detector can own true punctuation,
                // but the low-energy backing allowance never accounts for it.
                Assert::IsTrue(current.ink->Get(x/4,y/4,true));
            }
        }
    }
    TEST_METHOD(AcquiresOnlyCurrentOpaqueBackedInteriorDashOnMovingSource) {
        constexpr int mark=979+16*54;
        for(int variant=0;variant<9;++variant) {
            TerminalCrossingFixture f;
            f.Fill(1200,1630,2700,1790,12); // single row crossing the physical picture
            f.Fill(mark-2,1820,mark+43,1929,12);
            f.Fill(mark+4,1866,mark+28,1876,568);
            if(variant==1)f.Fill(mark+2,1861,mark+28,1865,350); // broken enclosure
            if(variant==2)f.Fill(mark-56,1820,mark-10,1930,12); // missing left letter
            if(variant==3)f.Fill(mark+52,1820,mark+96,1930,12); // missing right letter
            if(variant==4)for(int y=1866;y<1876;++y)for(int x=mark+4;x<mark+28;x+=2)
                f.SetUV(x,y,670,450);
            if(variant==5)f.Fill(mark+14,1871,mark+15,1872,12); // native gap between grid taps
            if(variant==6)f.Fill(mark+4,1866,mark+28,1876,12); // genuine punctuation removal
            if(variant==7)f.Fill(0,1650,3840,1950,12); // cue end
            if(variant==8)f.Fill(mark+6,1861,mark+7,1862,568); // separate off-grid bright mark
            SubtitleMeasurementSampler sampler;
            auto key=f.Key(200+variant);key.sharedPicture.bounds.bottom=1902;
            f.Fill(0,300,940,1610,200+variant);
            auto current=sampler.Measure(f.Source(),key,{},23.976);
            const bool corrected=std::strcmp(current.glyphLocalProofReason,"current-infix-dash-backing")==0;
            Assert::AreEqual(variant==0,corrected);
            if(variant==6) {
                Assert::IsTrue(current.text.detected);
                Assert::IsFalse(current.ink->Get((mark+8)/4,1868/4,true));
            } else if(variant!=0) {
                Assert::IsFalse(current.text.detected);
            } else {
                Assert::IsTrue(current.text.detected && current.glyphLocalBottom && !current.sharedNativePhysicalSupport);
                Assert::AreEqual(1902,current.pictureBottom);
                SubtitleBoxDetector detector;
                detector.SetScriptHint(key.scriptHint);detector.SetNearBarDistance(key.nearBarDistance);
                auto before=SubtitleBoxLookahead::Measure(detector,f.Source(),{},key.identity,false,{},
                    key.policyGeneration,key.continuityGeneration,key.sharedPicture);
                Assert::IsFalse(before.text.detected);
                Assert::AreEqual("unowned-local-pixel-not-dark",before.glyphLocalProofReason);
                size_t samples=0;
                Assert::IsFalse(bool(CurrentInfixDashInk(f.Source(),before.text,*before.ink,
                    before.glyphLocalMismatchX,before.glyphLocalMismatchY,samples,1)));
                Assert::AreEqual(size_t(0),samples);
                Assert::AreEqual(before.barEvidence.top,current.barEvidence.top);
                Assert::AreEqual(before.barEvidence.bottom,current.barEvidence.bottom);
                Assert::IsTrue(current.ink->Get((mark+8)/4,1868/4,true));
                // Changing scene on the next two native sources must keep the
                // marked strokes, stable destination and fully current glyph evidence.
                std::array<SubtitleBoxObservation,3> frames;frames[0]=current;
                for(int i=1;i<3;++i) {
                    f.Fill(10*i,400,620,780,201+i);
                    auto next=f.Key(key.identity.acceptedSequence+i);next.sharedPicture.bounds.bottom=1902;
                    frames[i]=sampler.Measure(f.Source(),next,{},23.976);
                    Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(frames[i]));
                    Assert::IsTrue(frames[i].ink!=frames[i-1].ink);
                }
                SubtitleBoxPresentation tracker;SubtitleCutPastePresentation cutter;
                SubtitleBoxRect destination;
                for(int i=0;i<3;++i) {
                    auto preview=SubtitleBoxLookahead::Resolve(&frames[i],3-i,11,21);
                    const auto text=tracker.Consume(preview,250,1000.0/24.0);
                    Assert::IsTrue(text.detected);
                    for(int repeat=0;repeat<2+(i&1);++repeat) {
                        auto move=cutter.Consume(text,preview);
                        move=FitSubtitleToVisiblePicture(move,{0,276,3840,1902},0);
                        Assert::IsTrue(move.valid);
                        Assert::IsTrue(SubtitleCueContinuation::Contains(frames[i].glyphLocalVerifiedBounds,move.pictureCapture));
                        Assert::IsTrue(SubtitleCueContinuation::Contains(frames[i].glyphLocalVerifiedBounds,move.generatedCleanup));
                        if(destination.Valid())Assert::IsTrue(SubtitleCueContinuation::SameRect(destination,move.destination));
                        destination=move.destination;
                    }
                }
            }
        }
    }
    TEST_METHOD(CrossingLineKeepsLetterboxHyphenOnFullAndInterveningSources) {
        constexpr int mark=979+16*54;
        for(int bottom:{1852,1868}) { // dash entirely below the picture, then straddling its edge
            TerminalCrossingFixture f;
            f.Fill(1200,1630,2700,1790,12);
            f.Fill(mark-2,1820,mark+43,1929,12);
            f.Fill(mark+4,1866,mark+28,1876,568);
            f.Fill(0,300,940,1610,200);
            SubtitleMeasurementSampler sampler;
            SubtitleBoxPresentation tracker;
            SubtitleCutPastePresentation cutter;
            SubtitleLayoutAnchor anchor;
            SubtitleBoxRect destination;
            for(int i=0;i<6;++i) {
                auto key=f.Key(201+i);
                key.identity.captureTimestamp=(201+i)*166833;
                key.sharedPicture.identity=key.identity;
                key.sharedPicture.bounds.bottom=bottom;
                key.analysisStride=2;key.cadenceSkipped=i%2!=0;
                f.Fill(100,400,620,780,201+i);
                auto o=sampler.Measure(f.Source(),key,{},60000./1001.);
                Assert::IsTrue(o.text.detected && o.ink && o.ink->Get((mark+8)/4,1868/4,true));
                Assert::IsTrue(SameAnalysisFrameIdentity(key.identity,o.identity));
                Assert::AreEqual(bottom,o.pictureBottom);
                Assert::IsTrue(o.text.capturePanel.bottom<1876);
                if(!i) {
                    Assert::AreEqual("current-infix-dash-backing",o.glyphLocalProofReason);
                    SubtitleBoxDetector detector;
                    detector.SetScriptHint(key.scriptHint);detector.SetNearBarDistance(key.nearBarDistance);
                    auto before=SubtitleBoxLookahead::Measure(detector,f.Source(),{},key.identity,false,{},
                        key.policyGeneration,key.continuityGeneration,key.sharedPicture);
                    Assert::IsFalse(before.text.detected);
                    Assert::IsTrue(CurrentExtractionFixture::SameRect(o.text.capturePanel,before.text.capturePanel));
                    Assert::AreEqual(before.barEvidence.bottom,o.barEvidence.bottom);
                    const auto rejects=[&](SubtitleBoxResult text,SubtitleBoxRect picture) {
                        size_t samples=0;
                        Assert::IsFalse(bool(CurrentInfixDashInk(f.Source(),text,*before.ink,
                            before.glyphLocalMismatchX,before.glyphLocalMismatchY,samples,3162,picture)));
                    };
                    const SubtitleBoxRect picture{0,276,3840,bottom};
                    rejects(before.text,{});
                    auto detached=before.text;detached.lineCapturePanels[0].bottom=bottom-1;
                    rejects(detached,picture);
                    auto narrow=before.text;narrow.lineCapturePanels[0].right=mark+12;
                    rejects(narrow,picture);
                    auto clipped=before.text;clipped.anchor.bottom=bottom;
                    rejects(clipped,picture);
                    size_t exhausted=3162;
                    Assert::IsFalse(bool(CurrentInfixDashInk(f.Source(),before.text,*before.ink,
                        before.glyphLocalMismatchX,before.glyphLocalMismatchY,exhausted,3162,picture)));
                    Assert::AreEqual(size_t(3162),exhausted);
                    // A stale nomination cannot authorize a removed or recolored mark.
                    f.Fill(mark+4,1866,mark+28,1876,12);
                    rejects(before.text,picture);
                    f.Fill(mark+4,1866,mark+28,1876,568);
                    f.SetUV(mark+14,1871,670,450);
                    rejects(before.text,picture);
                    f.SetUV(mark+14,1871,512,512);
                    f.SetY(mark+14,1871,12); // unseen hole between coarse grid samples
                    rejects(before.text,picture);
                    f.SetY(mark+14,1871,568);
                }
                auto preview=SubtitleBoxLookahead::Resolve(&o,1,11,21);
                auto text=tracker.Consume(preview,250,1001./60.);
                auto g=CurrentExtractionFixture::Compose(cutter,anchor,text,preview);
                Assert::IsTrue(g.valid && g.content.top<=1824 && g.content.bottom>=1924);
                Assert::IsTrue(g.destination.bottom<=bottom-10);
                if(i)Assert::IsTrue(CurrentExtractionFixture::SameRect(destination,g.destination));
                destination=g.destination;
            }
        }
    }
    TEST_METHOD(TopLetterboxHyphenStaysBoundToItsCrossingLine) {
        constexpr int mark=979+16*54;
        TerminalCrossingFixture f;
        f.Fill(1200,1630,2700,1790,12);
        f.Fill(mark-2,1820,mark+43,1929,12);
        f.Fill(mark+4,1866,mark+28,1876,568);
        // Mirror the current luma plane. This fixture's chroma is neutral.
        constexpr int width=TerminalCrossingFixture::Width,height=TerminalCrossingFixture::Height;
        for(int y=0;y<height/2;++y)
            std::swap_ranges(f.words.begin()+y*width,f.words.begin()+(y+1)*width,
                f.words.begin()+(height-1-y)*width);
        for(int top:{height-1852,height-1868}) {
            SubtitleMeasurementSampler sampler;
            auto key=f.Key(390);
            key.sharedPicture.bounds.top=top;
            auto o=sampler.Measure(f.Source(),key,{},24.);
            Assert::IsTrue(o.text.detected && o.ink && o.ink->Get((mark+8)/4,(height-1872)/4,true));
            Assert::AreEqual("current-infix-dash-backing",o.glyphLocalProofReason);
            Assert::AreEqual(top,o.pictureTop);
            Assert::IsTrue(o.text.capturePanel.top>height-1876);
            Assert::IsTrue(SameAnalysisFrameIdentity(key.identity,o.identity));
        }
    }
    TEST_METHOD(TwoRowContractionKeepsAnchoredLayoutOverFourSourcesAndTenOutputs) {
        // Match the Federation incident's four source packets and 3:2 repeats.
        // The real detector provides each source's glyphs. Only its one-cell
        // envelope contraction is injected, since OBS omits native bar rows.
        TerminalCrossingFixture frame;
        frame.Fill(0,276,3840,1650,130);
        frame.Fill(0,1650,940,1884,130);
        frame.Fill(2890,1650,3840,1884,130);
        SubtitleMeasurementSampler sampler;
        std::array<SubtitleBoxObservation,3> start;
        for(size_t i=0;i<start.size();++i)
            start[i]=sampler.Measure(frame.Source(),frame.Key(98+i),{},24);
        auto preview=SubtitleBoxLookahead::Resolve(start.data(),3,11,21);
        SubtitleBoxPresentation tracker;
        SubtitleCutPastePresentation cutter;
        SubtitleLayoutAnchor anchor;
        auto accepted=tracker.Consume(preview,250,1000.0/24);
        const auto initial=CurrentExtractionFixture::Compose(cutter,anchor,accepted,preview);
        Assert::IsTrue(initial.valid && accepted.lineCount==2);
        SubtitleCueSeed::Seed seed;
        Assert::IsTrue(SubtitleCueSeed::ExtractAccepted(preview,accepted,seed));
        SubtitleDisplayedRecovery verification;
        verification.Learn(seed);
        for(int i=1;i<3;++i) {
            preview=SubtitleBoxLookahead::Resolve(&start[i],3-i,11,21);
            auto text=tracker.Consume(preview,250,1000.0/24);
            Assert::IsTrue(CurrentExtractionFixture::Compose(cutter,anchor,text,preview).valid);
        }
        const int repeats[]={3,2,3,2};
        for(int i=0;i<5;++i) {
            frame.Fill(190,800,490,950,150+i);
            if(i==4)frame.Fill(976,1824,1020,1924,12); // remove a real acquired glyph
            auto current=sampler.Measure(frame.Source(),frame.Key(101+i),{},24);
            const int line=current.text.lineBounds[0].left<current.text.lineBounds[1].left?0:1;
            const int step=current.ink->step;
            current.text.lineBounds[line].left+=step;
            current.text.bounds.left+=step;
            const auto proof=ProveCurrentSubtitleGlyphBacking(frame.Source(),current.text,current.ink.get());
            if(proof.accepted) {
                current.glyphLocalVerifiedBounds=proof.verifiedBounds;
                current.sharedNativePhysicalSupport=false;
                current.glyphLocalBottom=true;
            }
            const bool recovered=verification.Apply(frame.Source(),current,24);
            if(i==4) {
                Assert::IsFalse(recovered,L"Removed native glyphs must release the held drawing plan");
                break;
            }
            Assert::IsTrue(recovered,L"Verify the four contracted packets independently");
            Assert::IsTrue(SameAnalysisFrameIdentity(current.glyphSupportIdentity,current.identity));
            Assert::IsTrue(current.ink!=seed.ink);
            AttachCanonicalSubtitleContinuityInk(current,frame.Source());
            preview=CurrentExtractionFixture::Preview(current);
            for(int j=0;j<repeats[i];++j) {
                const auto text=tracker.Consume(preview,250,1000.0/(j?60:24));
                const auto geometry=CurrentExtractionFixture::Compose(cutter,anchor,text,preview);
                Assert::IsTrue(geometry.valid);
                Assert::AreEqual(accepted.cue,text.cue);
                Assert::IsTrue(CurrentExtractionFixture::SameRect(initial.destination,geometry.destination));
                Assert::AreEqual(initial.glyphTranslateX,geometry.glyphTranslateX);
                Assert::AreEqual(initial.glyphTranslateY,geometry.glyphTranslateY);
                Assert::AreEqual(initial.glyphScale,geometry.glyphScale);
            }
        }
    }
    TEST_METHOD(CurrentComponentCaptureSupportsAdjacentMasksWithoutBridgingGaps) {
        SubtitleBoxObservation o;o.width=640;o.height=360;o.text.lineCount=2;
        o.glyphLocalBottom=true;o.glyphLocalVerifiedBounds={190,290,330,340};
        o.text.lineBounds[0]={200,300,320,318};o.text.lineBounds[1]={200,318,320,336};
        Assert::IsTrue(SubtitleBoxLookahead::CurrentGlyphCaptureContains(o,{210,312,310,324}));
        o.text.lineBounds[1].top=320;
        Assert::IsFalse(SubtitleBoxLookahead::CurrentGlyphCaptureContains(o,{210,312,310,324}));
        o.text.lineBounds[1].top=318;o.glyphLocalVerifiedBounds.right=300;
        Assert::IsFalse(SubtitleBoxLookahead::CurrentGlyphCaptureContains(o,{210,312,310,324}));
        o.glyphLocalVerifiedBounds.right=330;o.text.lineCount=3;
        o.text.lineBounds[0]={200,300,320,312};o.text.lineBounds[1]={200,312,320,324};
        o.text.lineBounds[2]={200,324,320,336};
        Assert::IsTrue(SubtitleBoxLookahead::CurrentGlyphCaptureContains(o,{210,306,310,330}));
        o.text.lineBounds[1].right=280;
        Assert::IsFalse(SubtitleBoxLookahead::CurrentGlyphCaptureContains(o,{210,306,310,330}));

    }

    TEST_METHOD(CurrentOwnedExtractionKeepsKnownPlanAcrossChangingMarginsAndRepeatedOutputs) {
        using F=CurrentExtractionFixture;
        unsigned checked=0;
        for(bool top:{false,true})for(int lines:{1,2,3})for(int edge:{0,1,2,3}) {
            F f(top,lines);std::vector<SubtitleBoxObservation> frames;
            for(int margin:{8,8,8,0,1,0,4,0,8,0,0,0})
                frames.push_back(f.Measure(100+frames.size(),edge,margin));
            SubtitleBoxPresentation tracker;SubtitleCutPastePresentation cutter;SubtitleLayoutAnchor anchor;
            SubtitleDonorGeometryTracker donors;SubtitleCutPasteGeometry initial;
            for(size_t i=0;i+2<frames.size();++i) {
                const auto& o=frames[i];
                auto p=SubtitleBoxLookahead::Resolve(&frames[i],3,o.policyGeneration,o.continuityGeneration);
                // Exercise a complete already-nominated cue. Companion discovery
                // and future row pruning are independently regressed elsewhere.
                p.text=o.text;p.currentLinesConfirmed=true;p.matchingFrames=3;
                Assert::IsTrue(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(o));
                const auto accepted=tracker.Consume(p,250,1000.0/24);
                if(i>0)Assert::IsTrue(tracker.CurrentExtractionRefreshed(),L"each complete new source must take the current extraction path");
                auto g=F::Compose(cutter,anchor,accepted,p);
                Assert::IsTrue(g.valid,L"A complete unchanged current cue must stay composed as blank margins vary");
                Assert::AreEqual(lines,accepted.lineCount);
                const auto currentCapture=SubtitleGlyphCaptureBounds(o.text,o.width,o.height);
                Assert::IsTrue(F::SameRect(currentCapture,g.content),L"Extraction must use current lines, never the retained envelope");
                const auto currentLines=SubtitleGlyphCaptureLines(o.text,o.width,o.height);
                for(int row=0;row<lines;++row)Assert::IsTrue(F::SameRect(currentLines[row],g.glyphLines[row]));
                if(o.glyphLocalTop || o.glyphLocalBottom) {
                    Assert::IsTrue(F::Contains(o.glyphLocalVerifiedBounds,g.pictureCapture));
                    auto fresh=o.glyphLocalVerifiedBounds;
                    const auto& complete=o.text.provenSourcePanel;
                    if(complete.Valid())fresh={(std::min)(fresh.left,complete.left),(std::min)(fresh.top,complete.top),
                        (std::max)(fresh.right,complete.right),(std::max)(fresh.bottom,complete.bottom)};
                    if(g.generatedCleanup.Valid())Assert::IsTrue(F::Contains(fresh,g.generatedCleanup),
                        L"cleanup uses only this frame's glyph proof and complete finite-card proof");
                } else if(g.generatedCleanup.Valid()) {
                    auto fresh=o.glyphLocalVerifiedBounds;
                    for(const auto& panel:{o.text.sourcePanel,o.text.provenSourcePanel})if(panel.Valid())
                        fresh={(std::min)(fresh.left,panel.left),(std::min)(fresh.top,panel.top),
                            (std::max)(fresh.right,panel.right),(std::max)(fresh.bottom,panel.bottom)};
                    Assert::IsTrue(F::Contains(fresh,g.generatedCleanup),L"physical cleanup stays within current backing fields");
                }
                const SubtitleBoxRect movie{0,o.pictureTop,o.width,o.pictureBottom};
                Assert::IsTrue(donors.Apply(g,movie,accepted,o));
                Assert::IsTrue(F::SameRect(movie,g.acceptedMovie));
                if(i==0)initial=g;
                Assert::IsTrue(F::SameRect(initial.destination,g.destination));
                Assert::AreEqual(initial.glyphScale,g.glyphScale);
                Assert::AreEqual(initial.glyphTranslateX,g.glyphTranslateX);
                Assert::AreEqual(initial.glyphTranslateY,g.glyphTranslateY);
                Assert::AreEqual(initial.roundedCorners,g.roundedCorners);
                for(int repeat=0;repeat<2;++repeat) {
                    const auto repeated=tracker.Consume(p,250,1000.0/60);
                    Assert::IsFalse(tracker.CurrentExtractionRefreshed(),L"same source repeats do not repeat the extraction decision");
                    const auto again=F::Compose(cutter,anchor,repeated,p);
                    Assert::IsTrue(again.valid && F::SameRect(g.destination,again.destination));
                    Assert::IsTrue(F::SameRect(currentCapture,again.content));
                    Assert::AreEqual(g.glyphTranslateX,again.glyphTranslateX);
                    Assert::AreEqual(g.glyphTranslateY,again.glyphTranslateY);
                }
                ++checked;
            }
        }
        Assert::AreEqual(240u,checked);
        Logger::WriteMessage("current-extraction-matrix=240; rows=1-3; edges=4; bars=2; repeated-outputs=480");
    }
    TEST_METHOD(CurrentExtractionRejectsMissingProofWithoutBorrowingOldPixels) {
        using F=CurrentExtractionFixture;
        for(bool top:{false,true})for(int fault=0;fault<6;++fault) {
            F f(top);SubtitleBoxPresentation tracker;SubtitleCutPastePresentation cutter;SubtitleLayoutAnchor anchor;
            auto first=f.Measure(100,1,8);auto p=F::Preview(first);
            const auto acquired=tracker.Consume(p);Assert::IsTrue(F::Compose(cutter,anchor,acquired,p).valid);
            auto current=f.Measure(101,1,0);const auto movie=current.sharedPicture.bounds;
            switch(fault) {
            case 0:--current.glyphSupportIdentity.acceptedSequence;break;
            case 1:current.pendingRefresh=true;break;
            case 2:current.analysisRefresh=true;break;
            case 3:current.text.detected=false;break;
            case 4:current.text.workLimit=true;break;
            case 5:{auto ink=std::make_shared<SubtitleInkSnapshot>(*current.ink);ink->rawEvidenceComplete=false;current.ink=ink;break;}
            }
            p=F::Preview(current);const auto rejected=tracker.Consume(p);
            const auto g=F::Compose(cutter,anchor,rejected,p);
            Assert::IsFalse(g.valid);Assert::IsFalse(g.pictureCapture.Valid());Assert::IsFalse(g.generatedCleanup.Valid());
            Assert::AreEqual(movie.top,current.sharedPicture.bounds.top);Assert::AreEqual(movie.bottom,current.sharedPicture.bounds.bottom);
            Assert::AreEqual(uint64_t(101),current.identity.acceptedSequence);
        }
    }
    TEST_METHOD(CurrentExtractionCannotClipAcquiredOwnedComponentsDespiteMatchingRawInk) {
        using F=CurrentExtractionFixture;
        for(bool top:{false,true}) {
            F f(top);SubtitleBoxPresentation tracker;SubtitleCutPastePresentation cutter;SubtitleLayoutAnchor anchor;
            auto o=f.Measure(100,1,8);auto p=F::Preview(o);
            auto t=tracker.Consume(p);Assert::IsTrue(F::Compose(cutter,anchor,t,p).valid);
            o=f.Measure(101,1,0);p=F::Preview(o);t=tracker.Consume(p);
            Assert::IsTrue(F::Compose(cutter,anchor,t,p).valid);
            o=f.Measure(102,1,0);
            int last=0;for(int row=1;row<o.text.lineCount;++row)
                if(o.text.lineBounds[row].right>o.text.lineBounds[last].right)last=row;
            o.text.lineBounds[last].right-=2*SubtitleBoxDetector::SamplingStep(o.width,o.height);
            // This is only a proposed narrower extraction. Its authority must
            // come from a real fresh proof, never from its own rectangle.
            bool omittedOwnedSample=false;
            const auto proposedCapture=SubtitleGlyphCaptureBounds(o.text,o.width,o.height);
            for(int row=0;row<o.ink->height;++row)for(int x=0;x<o.ink->width;++x) {
                const int sx=x*o.ink->step,sy=o.ink->sourceRows[size_t(row)];
                if(o.ink->Get(x,row,true) && sx>=proposedCapture.right) {
                    omittedOwnedSample=true;
                    Assert::IsFalse(SubtitleBoxLookahead::CurrentGlyphCaptureContains(o,{sx,sy,sx+1,sy+1}));
                }
            }
            Assert::IsTrue(omittedOwnedSample,L"the negative must actually omit an owned sample");
            const auto proof=ProveCurrentSubtitleGlyphBacking(f.frame.Source(),o.text,o.ink.get());
            if(proof.accepted)o.glyphLocalVerifiedBounds=proof.verifiedBounds;
            else {o.text.detected=false;o.glyphLocalVerifiedBounds={};}
            p=F::Preview(o);t=tracker.Consume(p);
            if(proof.accepted)Assert::IsFalse(tracker.InkDiagnostics().currentCaptureContainsReferenceInk,
                L"known components outside a genuinely re-proved smaller ROI still cannot be clipped");
            Assert::IsFalse(tracker.CurrentExtractionRefreshed());
            Assert::IsFalse(F::Compose(cutter,anchor,t,p).valid);
        }
    }

    TEST_METHOD(AcceptedMovieDonorsRemainStableWhenSubtitlePlanesAndMaskShrink) {
        SubtitleDonorGeometryTracker tracker;
        SubtitleBoxObservation o;o.width=640;o.height=360;o.identity={1,10,10,1000,2,3,4,5};
        o.policyGeneration=6;o.continuityGeneration=7;
        SubtitleBoxResult text;text.detected=true;text.cue=8;
        SubtitleCutPasteGeometry g;g.valid=true;g.pictureTop=55;g.pictureBottom=305;
        g.source={180,250,460,350};g.content={200,270,440,340};g.glyphLines[0]=g.content;
        g.destination={180,220,460,315};g.generatedCleanup={180,250,460,315};
        const SubtitleBoxRect movie{8,45,632,315};g.acceptedMovie=movie;
        Assert::IsTrue(tracker.Apply(g,g.acceptedMovie,text,o));const auto stable=g.donorExclusion;
        auto next=g;next.pictureTop=75;next.pictureBottom=290;
        next.source={190,260,450,350};next.content={205,275,435,340};next.glyphLines[0]=next.content;
        next.generatedCleanup={200,270,440,290};next.generatedCleanupExclusion={};
        ++o.identity.acceptedSequence;
        Assert::IsTrue(tracker.Apply(next,movie,text,o));
        Assert::AreEqual(stable.left,next.donorExclusion.left);Assert::AreEqual(stable.top,next.donorExclusion.top);
        Assert::AreEqual(stable.right,next.donorExclusion.right);Assert::AreEqual(stable.bottom,next.donorExclusion.bottom);
        Assert::AreEqual(45,next.acceptedMovie.top);Assert::AreEqual(315,next.acceptedMovie.bottom);
        Assert::AreEqual(75,next.pictureTop);Assert::AreEqual(290,next.pictureBottom);
        Assert::AreEqual(200,next.generatedCleanup.left);Assert::AreEqual(270,next.generatedCleanup.top);
        Assert::AreEqual(220,next.destination.top);
        for(int delta:{-20,-4,-3,3,4,20}) {
            next.pictureTop=55+delta;next.pictureBottom=305-delta;++o.identity.acceptedSequence;
            Assert::IsTrue(tracker.Apply(next,movie,text,o));
            Assert::AreEqual(stable.top,next.donorExclusion.top);Assert::AreEqual(45,next.acceptedMovie.top);
        }
    }
    TEST_METHOD(AcceptedMovieDonorsGrowSafelyAndStaleCueCannotRewriteHistory) {
        SubtitleDonorGeometryTracker tracker;SubtitleBoxObservation o;o.width=640;o.height=360;
        o.identity={1,10,10,1000,2,3,4,5};o.policyGeneration=6;o.continuityGeneration=7;
        SubtitleBoxResult text;text.detected=true;text.cue=8;
        SubtitleCutPasteGeometry g;g.valid=true;g.source=g.content=g.generatedCleanup={180,250,460,315};
        const SubtitleBoxRect movie{8,45,632,315};Assert::IsTrue(tracker.Apply(g,movie,text,o));
        auto grown=g;grown.generatedCleanup={170,240,470,315};++o.identity.acceptedSequence;
        Assert::IsTrue(tracker.Apply(grown,movie,text,o));
        Assert::AreEqual(170,grown.donorExclusion.left);Assert::AreEqual(240,grown.donorExclusion.top);
        auto stale=g;stale.generatedCleanup={20,60,620,315};o.identity.acceptedSequence=9;
        Assert::IsTrue(tracker.Apply(stale,movie,text,o));
        auto next=g;o.identity.acceptedSequence=12;Assert::IsTrue(tracker.Apply(next,movie,text,o));
        Assert::AreEqual(170,next.donorExclusion.left);Assert::AreEqual(240,next.donorExclusion.top);
        ++o.continuityGeneration;++o.identity.acceptedSequence;
        Assert::IsTrue(tracker.Apply(next,movie,text,o));Assert::AreEqual(180,next.donorExclusion.left);
        Assert::AreEqual(250,next.donorExclusion.top);
        next.generatedCleanup={170,240,470,315};++o.identity.acceptedSequence;
        Assert::IsTrue(tracker.Apply(next,movie,text,o));
        next.generatedCleanup={200,270,440,300};next.source=next.content=next.generatedCleanup;
        ++text.cue;++o.identity.acceptedSequence;
        Assert::IsTrue(tracker.Apply(next,movie,text,o));Assert::AreEqual(200,next.donorExclusion.left);
        const SubtitleBoxRect changedMovie{16,60,624,300};++o.identity.acceptedSequence;
        Assert::IsTrue(tracker.Apply(next,changedMovie,text,o));
        Assert::AreEqual(60,next.acceptedMovie.top);Assert::AreEqual(300,next.acceptedMovie.bottom);
        Assert::AreEqual(270,next.donorExclusion.top);
        Assert::IsFalse(tracker.Apply(next,{},text,o));Assert::IsFalse(next.acceptedMovie.Valid());
    }
    TEST_METHOD(WhollyBarCueRetainsExplicitMovieDonorsWithoutMovieErasure) {
        SubtitleDonorGeometryTracker tracker;SubtitleBoxObservation o;o.width=640;o.height=360;
        o.identity={1,10,10,1000,2,3,4,5};SubtitleBoxResult text;text.detected=true;text.cue=8;
        SubtitleCutPasteGeometry g;g.valid=true;g.pictureTop=45;g.pictureBottom=315;
        g.source=g.content={180,320,460,350};g.glyphLines[0]=g.content;g.destination={180,280,460,310};
        Assert::IsTrue(tracker.Apply(g,{8,45,632,315},text,o));
        Assert::IsTrue(g.acceptedMovie.Valid());Assert::IsFalse(g.donorExclusion.Valid());
        Assert::IsFalse(g.generatedCleanup.Valid());Assert::AreEqual(320,g.content.top);
        Assert::AreEqual(280,g.destination.top);
    }
    TEST_METHOD(CurrentPaddingEstimateChangesOnlyCleanupAndDonorExclusion) {
        SubtitleBoxObservation o;o.width=640;o.height=360;o.pictureTop=45;o.pictureBottom=315;
        o.analyzed=true;o.text.detected=true;o.identity.transportGeneration=7;o.identity.acceptedSequence=100;
        o.text.cleanupEstimate={180,270,460,315};o.text.cleanupEstimateSamples=64;
        o.text.cleanupEstimateSource=100;o.text.cleanupEstimateGeneration=7;
        o.text.cleanupEstimateContext={{7,100,0,0,0,0,0,0,0,0}};
        auto g=ComputeSubtitleCutPaste({200,300,440,330},640,360,45,315,{},4);
        Assert::IsTrue(g.valid);g.generatedCleanup={190,280,450,315};
        const auto before=g;
        Assert::IsTrue(ApplyCurrentSubtitleEstimatedCleanup(g,o,o.identity));
        Assert::AreEqual(180,g.generatedCleanup.left);Assert::AreEqual(270,g.generatedCleanup.top);
        Assert::AreEqual(460,g.generatedCleanupExclusion.right);
        Assert::AreEqual(before.destination.left,g.destination.left);
        Assert::AreEqual(before.destination.top,g.destination.top);
        Assert::AreEqual(before.destination.right,g.destination.right);
        Assert::AreEqual(before.destination.bottom,g.destination.bottom);
        Assert::AreEqual(before.content.left,g.content.left);Assert::AreEqual(before.content.top,g.content.top);
        Assert::AreEqual(before.pictureCapture.left,g.pictureCapture.left);
        Assert::AreEqual(before.cleanupLimit.left,g.cleanupLimit.left);
        Assert::AreEqual(before.glyphScale,g.glyphScale);
        auto stale=o;++stale.identity.acceptedSequence;auto rejected=before;
        Assert::IsFalse(ApplyCurrentSubtitleEstimatedCleanup(rejected,stale,stale.identity));
        Assert::AreEqual(before.generatedCleanup.left,rejected.generatedCleanup.left);
        auto changedFormat=o;++changedFormat.identity.sourceFormatGeneration;
        Assert::IsFalse(ApplyCurrentSubtitleEstimatedCleanup(rejected,changedFormat,changedFormat.identity));
        auto changedPolicy=o;++changedPolicy.policyGeneration;
        Assert::IsFalse(ApplyCurrentSubtitleEstimatedCleanup(rejected,changedPolicy,changedPolicy.identity));
        auto pending=o;pending.pendingRefresh=true;
        Assert::IsFalse(ApplyCurrentSubtitleEstimatedCleanup(rejected,pending,pending.identity));
    }
    TEST_METHOD(TallBackingEnvelopeContainsContourWithoutChangingMovieOrGlyphGeometry) {
        SubtitleBoxObservation o;o.width=640;o.height=360;o.pictureTop=45;o.pictureBottom=315;
        o.analyzed=true;o.text.detected=true;o.identity.transportGeneration=7;o.identity.acceptedSequence=100;
        o.text.cleanupEstimate={170,100,470,315};o.text.cleanupEstimateSamples=64;
        o.text.cleanupEstimateSource=100;o.text.cleanupEstimateGeneration=7;
        o.text.cleanupEstimateContext={{7,100,0,0,0,0,0,0,0,0}};
        auto g=ComputeSubtitleCutPaste({200,300,440,330},640,360,45,315,{},4);
        g.generatedCleanup={190,305,450,307};g.generatedCleanupExclusion={160,305,480,307};
        g.generatedCleanupRows[0]={190,305,450,306};g.generatedCleanupRows[1]={180,306,460,307};
        g.generatedCleanupRowCount=2;const auto before=g;
        Assert::IsTrue(ApplyCurrentSubtitleEstimatedCleanup(g,o,o.identity));
        Assert::AreEqual(0u,g.generatedCleanupRowCount);
        Assert::AreEqual(170,g.generatedCleanup.left);Assert::AreEqual(100,g.generatedCleanup.top);
        Assert::AreEqual(470,g.generatedCleanup.right);Assert::AreEqual(315,g.generatedCleanup.bottom);
        Assert::AreEqual(160,g.generatedCleanupExclusion.left);Assert::AreEqual(480,g.generatedCleanupExclusion.right);
        const auto same=[](const SubtitleBoxRect& a,const SubtitleBoxRect& b) {
            return a.left==b.left && a.top==b.top && a.right==b.right && a.bottom==b.bottom;
        };
        Assert::IsTrue(same(before.source,g.source) && same(before.destination,g.destination) &&
            same(before.content,g.content) && same(before.pictureCapture,g.pictureCapture) &&
            same(before.placementLimits,g.placementLimits) && same(before.acceptedMovie,g.acceptedMovie));
        Assert::AreEqual(before.glyphScale,g.glyphScale);
        Assert::AreEqual(before.pictureTop,g.pictureTop);Assert::AreEqual(before.pictureBottom,g.pictureBottom);
        auto partial=before;o.text.cleanupEstimate={185,100,455,315};
        std::array<unsigned char,sizeof(partial)> bytes{};std::memcpy(bytes.data(),&partial,sizeof(partial));
        Assert::IsFalse(ApplyCurrentSubtitleEstimatedCleanup(partial,o,o.identity));
        Assert::IsTrue(std::memcmp(bytes.data(),&partial,sizeof(partial))==0);
    }
    TEST_METHOD(CurrentPaddingEstimatePreservesNonuniformContourContract) {
        SubtitleBoxObservation o;o.width=640;o.height=360;o.pictureTop=45;o.pictureBottom=315;
        o.analyzed=true;o.text.detected=true;o.identity.transportGeneration=7;o.identity.acceptedSequence=100;
        o.text.cleanupEstimate={185,306,455,307};o.text.cleanupEstimateSamples=64;
        o.text.cleanupEstimateSource=100;o.text.cleanupEstimateGeneration=7;
        o.text.cleanupEstimateContext={{7,100,0,0,0,0,0,0,0,0}};
        auto g=ComputeSubtitleCutPaste({200,300,440,330},640,360,45,315,{},4);
        g.generatedCleanup={190,305,450,307};g.generatedCleanupExclusion={180,305,460,307};
        g.generatedCleanupRows[0]={190,305,450,306};g.generatedCleanupRows[1]={180,306,460,307};
        g.generatedCleanupRowCount=2;
        Assert::IsTrue(ApplyCurrentSubtitleEstimatedCleanup(g,o,o.identity));
        Assert::AreEqual(190,g.generatedCleanup.left);Assert::AreEqual(450,g.generatedCleanup.right);
        Assert::AreEqual(180,g.generatedCleanupExclusion.left);Assert::AreEqual(460,g.generatedCleanupExclusion.right);
        for(unsigned i=0;i<g.generatedCleanupRowCount;++i) {
            Assert::IsTrue(g.generatedCleanupRows[i].left<=g.generatedCleanup.left);
            Assert::IsTrue(g.generatedCleanupRows[i].right>=g.generatedCleanup.right);
        }
        const auto before=g;o.text.cleanupEstimate={185,100,455,307};
        Assert::IsFalse(ApplyCurrentSubtitleEstimatedCleanup(g,o,o.identity));
        Assert::AreEqual(before.generatedCleanup.top,g.generatedCleanup.top);
        Assert::AreEqual(before.generatedCleanupRowCount,g.generatedCleanupRowCount);
    }
    TEST_METHOD(CurrentPaddingEstimateUnionsContourRowsAndExclusion) {
        SubtitleBoxObservation o;o.width=640;o.height=360;o.pictureTop=45;o.pictureBottom=315;
        o.analyzed=true;o.text.detected=true;o.identity.transportGeneration=7;o.identity.acceptedSequence=100;
        o.text.cleanupEstimate={180,300,460,315};o.text.cleanupEstimateSamples=64;
        o.text.cleanupEstimateSource=100;o.text.cleanupEstimateGeneration=7;
        o.text.cleanupEstimateContext={{7,100,0,0,0,0,0,0,0,0}};
        auto g=ComputeSubtitleCutPaste({200,300,440,330},640,360,45,315,{},4);
        g.generatedCleanup={190,305,450,315};g.generatedCleanupExclusion=g.generatedCleanup;
        g.generatedCleanupRowCount=10;
        for(int i=0;i<10;++i)g.generatedCleanupRows[i]={190,305+i,450,306+i};
        Assert::IsTrue(ApplyCurrentSubtitleEstimatedCleanup(g,o,o.identity));
        Assert::AreEqual(15u,g.generatedCleanupRowCount);
        Assert::AreEqual(180,g.generatedCleanupRows[0].left);
        Assert::AreEqual(460,g.generatedCleanupRows[14].right);
        Assert::AreEqual(300,g.generatedCleanupExclusion.top);
    }

    TEST_METHOD(BackgroundGuardCapsDarkSceneAndPreservesText) {
        SubtitleBoxResult text;text.detected=true;text.lineCount=1;
        text.bounds=text.lineBounds[0]={200,308,440,328};
        SubtitleBoxRect panel{70,200,455,315};
        auto original=panel;
        Assert::IsFalse(GuardSubtitleBackgroundPanel(panel,text,640,360,45,315,20,{false}));
        Assert::AreEqual(original.left,panel.left);
        SubtitleBackgroundGuardPolicy policy;policy.enabled=true;
        Assert::IsTrue(GuardSubtitleBackgroundPanel(panel,text,640,360,45,315,20,policy));
        Assert::AreEqual(193,panel.left);Assert::AreEqual(447,panel.right);
        Assert::AreEqual(304,panel.top);Assert::AreEqual(315,panel.bottom);
        Assert::AreEqual(200,text.lineBounds[0].left);
        Assert::AreEqual(328,text.lineBounds[0].bottom);
    }
    TEST_METHOD(BackgroundGuardAcceptsNormalOffCenterAndMultilineCards) {
        SubtitleBackgroundGuardPolicy policy;policy.enabled=true;
        SubtitleBoxResult text;text.lineCount=2;
        text.bounds={75,275,285,325};
        text.lineBounds[0]={75,275,285,295};text.lineBounds[1]={100,305,260,325};
        SubtitleBoxRect panel{67,270,293,315};
        Assert::IsFalse(GuardSubtitleBackgroundPanel(panel,text,640,360,45,315,20,policy));
        panel={0,190,320,315};
        Assert::IsTrue(GuardSubtitleBackgroundPanel(panel,text,640,360,45,315,20,policy));
        Assert::IsTrue(panel.left<=75 && panel.right>=285 && panel.top<=275);
        text.lineBounds[0]={75,100,285,120};text.lineBounds[1]={100,130,260,150};
        text.bounds={75,100,285,150};panel={0,45,320,315};
        Assert::IsFalse(GuardSubtitleBackgroundPanel(panel,text,640,360,45,315,20,policy));
    }
    TEST_METHOD(BackgroundGuardScalesAndMirrorsAtTopBar) {
        SubtitleBackgroundGuardPolicy policy;policy.enabled=true;
        for(int scale:{1,2}) {
            SubtitleBoxResult text;text.lineCount=1;
            text.bounds=text.lineBounds[0]={600*scale,924*scale,1320*scale,984*scale};
            SubtitleBoxRect panel{210*scale,600*scale,1365*scale,945*scale};
            Assert::IsTrue(GuardSubtitleBackgroundPanel(panel,text,1920*scale,1080*scale,135*scale,945*scale,60*scale,policy));
            Assert::AreEqual(580*scale,panel.left);Assert::AreEqual(912*scale,panel.top);
            text.bounds=text.lineBounds[0]={600*scale,96*scale,1320*scale,156*scale};
            panel={210*scale,135*scale,1365*scale,480*scale};
            Assert::IsTrue(GuardSubtitleBackgroundPanel(panel,text,1920*scale,1080*scale,135*scale,945*scale,60*scale,policy));
            Assert::AreEqual(135*scale,panel.top);Assert::AreEqual(168*scale,panel.bottom);
        }
    }
    TEST_METHOD(BackgroundGuardRejectsUnevenMarginsAndRetainsCueFallback) {
        SubtitleBackgroundGuardPolicy policy;policy.enabled=true;
        SubtitleBoxResult text;text.detected=true;text.cue=99;text.lineCount=1;
        text.bounds=text.lineBounds[0]={200,308,440,328};
        text.sourcePanel=text.capturePanel=text.provenSourcePanel={165,302,445,315};
        text.capturePanelMeasured=true;
        auto panel=text.sourcePanel;
        Assert::IsTrue(GuardSubtitleBackgroundPanel(panel,text,640,360,45,315,20,policy));
        auto p=Preview();p.current.text=text;
        SubtitleCutPastePresentation presentation;presentation.SetBackgroundGuard(policy);
        auto first=presentation.Consume(text,p,{0,0,0});
        Assert::IsTrue(first.valid);Assert::AreEqual(193,first.generatedCleanup.left);
        text.sourcePanel=text.capturePanel=text.provenSourcePanel={70,200,455,315};
        p.current.text=text;++p.current.identity.acceptedSequence;
        auto second=presentation.Consume(text,p,{0,0,0});
        Assert::IsTrue(second.valid);Assert::AreEqual(193,second.generatedCleanup.left);
        Assert::AreEqual(304,second.generatedCleanup.top);
        Assert::AreEqual(198,second.glyphLines[0].left);
        presentation.SetBackgroundGuard({false});
        auto disabled=presentation.Consume(text,p,{0,0,0});
        Assert::IsTrue(disabled.valid);Assert::AreEqual(70,disabled.generatedCleanup.left);
    }
    TEST_METHOD(BackgroundGuardPaddingFollowsTextRatherThanRasterResolution) {
        // Same source text on differently sized rasters has identical padding.
        for(int rasterHeight:{1080,2160}) {
            SubtitleBoxResult text;text.lineCount=1;
            text.bounds=text.lineBounds[0]={600,924,1320,984};
            SubtitleBoxRect panel{210,600,1365,945};
            Assert::IsTrue(GuardSubtitleBackgroundPanel(panel,text,1920,rasterHeight,135,945,60,{}));
            Assert::AreEqual(580,panel.left);Assert::AreEqual(912,panel.top);
        }
        // Larger text on the SAME raster receives proportionately larger padding.
        SubtitleBoxResult text;text.lineCount=1;
        text.bounds=text.lineBounds[0]={600,924,1320,1044};
        SubtitleBoxRect panel{210,600,1400,945};
        Assert::IsTrue(GuardSubtitleBackgroundPanel(panel,text,1920,1080,135,945,60,{}));
        Assert::AreEqual(560,panel.left);Assert::AreEqual(900,panel.top);
    }
    TEST_METHOD(BackgroundGuardConfigValidation) {
        std::string reason;
        Assert::IsTrue(RendererProfileConfig::ValidateProfileSetting("subtitles","background_sanity_guard","true",reason));
        Assert::IsFalse(RendererProfileConfig::ValidateProfileSetting("subtitles","background_sanity_guard","maybe",reason));
        for(const char* key:{"background_fallback_top_pixels","background_fallback_side_pixels"}) {
            Assert::IsTrue(RendererProfileConfig::ValidateProfileSetting("subtitles",key,"0",reason));
            Assert::IsTrue(RendererProfileConfig::ValidateProfileSetting("subtitles",key,"200",reason));
            Assert::IsFalse(RendererProfileConfig::ValidateProfileSetting("subtitles",key,"201",reason));
            Assert::IsFalse(RendererProfileConfig::ValidateProfileSetting("subtitles",key,"-1",reason));
        }
    }

    static SubtitleBoxPreview Preview() {
        SubtitleBoxPreview p;p.available=true;p.policyGeneration=7;p.continuityGeneration=8;
        p.current.analyzed=p.current.barAuthority=true;
        p.current.width=640;p.current.height=360;p.current.pictureTop=45;p.current.pictureBottom=315;
        p.current.identity={1,1,1,1000,2,3,4};return p;
    }
    static SubtitleBoxRect MirrorSubtitleRect(SubtitleBoxRect r) {
        return {r.left,360-r.bottom,r.right,360-r.top};
    }
    static void ConfigureProofFrame(SubtitleBoxPreview& p,const SubtitleBoxResult& text,
        bool top,bool local,uint64_t sequence,const SubtitleBoxRect& localBounds={},
        int measuredPlane=-1,int selectedPlane=-1) {
        p.available=true;p.policyGeneration=7;p.continuityGeneration=8;
        p.current.identity.acceptedSequence=sequence;
        p.current.analyzed=p.current.barAuthority=true;
        p.current.width=640;p.current.height=360;
        const int measured=measuredPlane>=0?measuredPlane:(top?45:315);
        const int selected=selectedPlane>=0?selectedPlane:(top?45:315);
        p.current.pictureTop=top?measured:45;p.current.pictureBottom=top?315:measured;
        p.current.nearBarDistance=20;
        p.current.policyGeneration=p.policyGeneration;p.current.continuityGeneration=p.continuityGeneration;
        p.current.text=text;
        p.current.sharedPicture.required=true;
        p.current.sharedPicture.bounds=top?
            ActivePictureBounds{0,selected,640,315,640,360,0.0,ActivePictureBounds::BarAxes::TOP_BOTTOM}:
            ActivePictureBounds{0,45,640,selected,640,360,0.0,ActivePictureBounds::BarAxes::TOP_BOTTOM};
        p.current.sharedPicture.identity=p.current.identity;
        p.current.barEvidence.available=true;
        p.current.barEvidence.top=local&&top?0:(top?measured:45);
        p.current.barEvidence.bottom=local&&!top?360:(top?315:measured);
        p.current.barEvidence.captionBackedTop=local&&top;
        p.current.barEvidence.captionBackedBottom=local&&!top;
        p.current.glyphLocalTop=local&&top;
        p.current.glyphLocalBottom=local&&!top;
        p.current.glyphLocalVerifiedBounds=local?localBounds:SubtitleBoxRect{};
    }
    static SubtitleCutPasteGeometry TemporalContour(bool top=false,int order=0) {
        SubtitleCutPasteGeometry g;g.valid=true;g.pictureTop=16;g.pictureBottom=48;
        const auto mirror=[&](SubtitleBoxRect r) {
            return top?SubtitleBoxRect{r.left,64-r.bottom,r.right,64-r.top}:r;
        };
        g.generatedCleanup=mirror({14,42,50,48});g.generatedCleanupExclusion=mirror({12,42,52,48});
        g.generatedCleanupRowCount=6;
        for(unsigned i=0;i<6;++i) {
            const int inset=(std::max)(0,2-int(i));
            g.generatedCleanupRows[i]=mirror({12+inset,42+int(i),52-inset,43+int(i)});
        }
        if(order==1)std::reverse(g.generatedCleanupRows.begin(),g.generatedCleanupRows.begin()+6);
        if(order==2)std::rotate(g.generatedCleanupRows.begin(),g.generatedCleanupRows.begin()+2,g.generatedCleanupRows.begin()+6);
        return g;
    }
    static SubtitleBoxResult Text() {
        SubtitleBoxResult r;r.detected=true;r.cue=1;r.bounds={200,295,400,330};return r;
    }
public:
    TEST_METHOD(TemporalCleanRunRequiresConsecutiveCertifiedSourceFrames) {
        unsigned count=0;
        for(int i=0;i<7;++i)count=SubtitleTemporalFill::AdvanceCleanRun(count,true,false,true);
        Assert::AreEqual(7u,count);
        count=SubtitleTemporalFill::AdvanceCleanRun(count,true,false,false);
        Assert::AreEqual(0u,count,L"Unknown current or future source must break the clean run.");
        count=SubtitleTemporalFill::AdvanceCleanRun(count,true,false,true);
        Assert::AreEqual(1u,count);
        for(int i=0;i<30;++i)count=SubtitleTemporalFill::AdvanceCleanRun(count,true,false,true);
        Assert::AreEqual(8u,count,L"Saturate once the donor capture threshold is met.");
        Assert::AreEqual(0u,SubtitleTemporalFill::AdvanceCleanRun(count,false,false,true));
    }
    TEST_METHOD(TemporalCleanRunIgnoresRepeatedDisplayButHonorsDisableAndDiscontinuity) {
        for(bool clean:{false,true}) {
            Assert::AreEqual(7u,SubtitleTemporalFill::AdvanceCleanRun(7,true,true,clean));
            Assert::AreEqual(0u,SubtitleTemporalFill::AdvanceCleanRun(7,false,true,clean),
                L"A disabled or discontinuous source clears the run even on repeat.");
        }
        auto count=SubtitleTemporalFill::AdvanceCleanRun(7,true,true,true);
        count=SubtitleTemporalFill::AdvanceCleanRun(count,true,false,true);
        Assert::AreEqual(8u,count,L"Only a new certified source reaches the threshold.");
    }
    TEST_METHOD(TemporalContourRestoresEveryShoulderAndPreservesLiveCornersInAnyRowOrder) {
        for(bool top:{false,true})for(int order:{0,1,2}) {
            const auto g=TemporalContour(top,order);
            const auto inside=[](const SubtitleBoxRect& r,int x,int y) {
                return x>=r.left && x<r.right && y>=r.top && y<r.bottom;
            };
            std::array<int,64*64> pixels{};pixels.fill(100);
            for(const auto& row:g.generatedCleanupRows)if(row.Valid())
                for(int x=row.left;x<row.right;++x)pixels[size_t(row.top)*64+x]=0;
            std::vector<SubtitleBoxRect> emitted;
            Assert::IsTrue(SubtitleTemporalFill::ForEachCleanupRect(g,[&](const SubtitleBoxRect& r) {
                emitted.push_back(r);
                for(int y=r.top;y<r.bottom;++y)for(int x=r.left;x<r.right;++x)pixels[size_t(y)*64+x]=61;
            }));
            Assert::AreEqual(size_t(3),emitted.size(),L"Four adjacent equal spans must become one blit, with two separate rounded rows.");
            unsigned shoulderPixels=0,liveCorners=0;
            for(int y=0;y<64;++y)for(int x=0;x<64;++x) {
                bool body=false;
                for(unsigned i=0;i<g.generatedCleanupRowCount;++i)body|=inside(g.generatedCleanupRows[i],x,y);
                Assert::AreEqual(body?61:100,pixels[size_t(y)*64+x]);
                shoulderPixels+=body&&!inside(g.generatedCleanup,x,y);
                liveCorners+=!body&&inside(g.generatedCleanupExclusion,x,y);
            }
            Assert::IsTrue(shoulderPixels>0 && liveCorners>0);
        }
    }
    TEST_METHOD(TemporalContourValidatesTheEntireMaskBeforeAnyCallbackAndNeverFallsBack) {
        for(int fault=0;fault<12;++fault) {
            auto g=TemporalContour();
            if(fault==0)g.generatedCleanupRowCount=129;
            if(fault==1)g.generatedCleanupRows[5]=g.generatedCleanupRows[4];
            if(fault==2)g.generatedCleanupRows[5]={12,49,52,50};
            if(fault==3)--g.generatedCleanupRows[5].left;
            if(fault==4)--g.generatedCleanupRows[5].top;
            if(fault==5)g.generatedCleanupRows[5].left=g.generatedCleanup.left+1;
            if(fault==6)g.generatedCleanupExclusion=g.generatedCleanup;
            if(fault==7)g.generatedCleanupExclusion.top=15;
            if(fault==8)g.generatedCleanupRows[5].right=65537;
            if(fault==9)++g.generatedCleanup.top;
            if(fault==10)g.generatedCleanup={};
            if(fault==11)g.valid=false;
            unsigned callbacks=0;
            Assert::IsFalse(SubtitleTemporalFill::ForEachCleanupRect(g,[&](const SubtitleBoxRect&){++callbacks;}));
            Assert::AreEqual(0u,callbacks,L"Even a malformed final row must prevent every blit; no legacy-rectangle fallback is allowed.");
        }
    }
    TEST_METHOD(TemporalCleanupKeepsLegacyRectangleAndCoalescesTheMaximumRowCount) {
        auto g=TemporalContour();g.generatedCleanupRowCount=0;
        unsigned callbacks=0;SubtitleBoxRect emitted;
        Assert::IsTrue(SubtitleTemporalFill::ForEachCleanupRect(g,[&](const SubtitleBoxRect& r){++callbacks;emitted=r;}));
        Assert::AreEqual(1u,callbacks);
        Assert::IsTrue(SubtitleBoxLookahead::SameLine(g.generatedCleanup,emitted,0));
        Assert::IsTrue(emitted.left>g.generatedCleanupExclusion.left,
            L"Without a row mask, the donor bounding box cannot enlarge legacy cleanup.");
        g.pictureBottom=160;g.generatedCleanup=g.generatedCleanupExclusion={12,16,52,144};
        g.generatedCleanupRowCount=128;
        for(unsigned i=0;i<128;++i)g.generatedCleanupRows[127-i]={12,16+int(i),52,17+int(i)};
        callbacks=0;
        Assert::IsTrue(SubtitleTemporalFill::ForEachCleanupRect(g,[&](const SubtitleBoxRect& r){++callbacks;emitted=r;}));
        Assert::AreEqual(1u,callbacks);
        Assert::IsTrue(SubtitleBoxLookahead::SameLine(g.generatedCleanup,emitted,0));
    }
    TEST_METHOD(TemporalDonorMatchExcludesFullMeasuredBackingButStillChecksSurroundingScene) {
        constexpr int width=640,height=360;
        std::vector<uint16_t> pixels(size_t(width)*height*2,uint16_t(512<<6));
        std::fill(pixels.begin(),pixels.begin()+size_t(width)*height,uint16_t(300<<6));
        AnalysisLumaSource source;source.width=width;source.height=height;source.generation=2;
        source.data=reinterpret_cast<const uint8_t*>(pixels.data());source.dataBytes=pixels.size()*2;
        source.rowBytes=source.chromaRowBytes=width*2;source.format=AnalysisLumaFormat::P210;
        SubtitleTemporalFill::Signature donor{};Assert::IsTrue(SubtitleTemporalFill::Capture(source,donor));
        SubtitleCutPasteGeometry g;g.valid=true;g.pictureTop=45;g.pictureBottom=315;
        g.generatedCleanup={300,270,340,310};g.generatedCleanupExclusion={180,270,460,310};
        g.generatedCleanupRowCount=40;
        for(unsigned i=0;i<40;++i)g.generatedCleanupRows[i]={180,270+int(i),460,271+int(i)};
        for(int y=270;y<310;++y)for(int x=180;x<460;++x)pixels[size_t(y)*width+x]=0;
        Assert::IsFalse(SubtitleTemporalFill::Matches(source,donor,g.generatedCleanup,g.pictureTop,g.pictureBottom),
            L"The old common-rectangle exclusion incorrectly treats source backing shoulders as changed scene.");
        Assert::IsTrue(SubtitleTemporalFill::Matches(source,donor,g),
            L"Matching excludes the full measured source backing; only row masks control restoration.");
        pixels[size_t(250)*width+10]=uint16_t(700<<6);
        Assert::IsFalse(SubtitleTemporalFill::Matches(source,donor,g),L"A changed sampled pixel outside backing must still reject the donor.");
        pixels[size_t(250)*width+10]=uint16_t(300<<6);
        auto malformed=g;malformed.generatedCleanupRows[39]=malformed.generatedCleanupRows[38];
        Assert::IsFalse(SubtitleTemporalFill::Matches(source,donor,malformed));
        malformed=g;malformed.generatedCleanupExclusion={};
        Assert::IsFalse(SubtitleTemporalFill::Matches(source,donor,malformed),
            L"A narrow fallback rectangle does not cover a wider row mask.");
        g.generatedCleanup=g.generatedCleanupExclusion;g.generatedCleanupExclusion={};g.generatedCleanupRowCount=0;
        Assert::IsTrue(SubtitleTemporalFill::Matches(source,donor,g),L"Legacy rectangular callers retain their original matching behavior.");
    }
    TEST_METHOD(VaryingBackingMeasurementsCannotBreatheAnUnchangedCaption) {
        // Sequence modeled on the reported UHD playback: its glyphs matched 100%,
        // but changing blank margins repeatedly grew the display to 1719 px.
        const std::array<SubtitleBoxRect,8> measured{{
            {1174,1702,2670,1906},{1174,1702,2678,1906},
            {1174,1702,2682,1906},{1174,1702,2714,1906},
            {1174,1702,2746,1906},{1174,1702,2766,1906},
            {1174,1702,2778,1906},{1174,1702,2670,1906}}};
        for(bool top:{false,true})for(bool floating:{false,true})for(int reduction:{0,30,75}) {
            auto p=Preview();p.current.width=3840;p.current.height=2160;
            p.current.pictureTop=254;p.current.pictureBottom=1906;
            auto text=Text();text.bounds={1226,1742,2610,2002};text.lineCount=2;
            text.lineBounds[0]={1230,1892,2600,1992};text.lineBounds[1]={1302,1748,2540,1848};
            auto mirror=[](SubtitleBoxRect r) {return SubtitleBoxRect{r.left,2160-r.bottom,r.right,2160-r.top};};
            if(top) {text.bounds=mirror(text.bounds);for(int i=0;i<2;++i)text.lineBounds[i]=mirror(text.lineBounds[i]);}
            text.capturePanelMeasured=true;
            SubtitleCutPastePresentation presentation;SubtitleLayoutAnchor anchor;
            const SubtitleBoxPadding padding{73,60,25};
            SubtitleCutPasteGeometry first;
            for(size_t frame=0;frame<measured.size();++frame) {
                text.sourcePanel=top?mirror(measured[frame]):measured[frame];
                text.capturePanel=text.sourcePanel;
                p.current.identity.acceptedSequence=frame+1;p.current.text=text;
                auto g=presentation.Consume(text,p,padding,15);
                Assert::AreEqual(text.capturePanel.right,g.pictureCapture.right,L"current extraction stays fresh");
                g=ApplySubtitleTextReduction(FitSubtitleToVisiblePicture(g,{0,254,3840,1906},15),reduction,padding,true,floating);
                g=anchor.Consume(g,text,p,padding,15,floating);
                Assert::IsTrue(g.valid);
                if(frame==0)first=g;
                Assert::IsTrue(SubtitleBoxLookahead::SameLine(first.destination,g.destination,0),L"blank-edge jitter must not resize the card");
                Assert::IsTrue(SubtitleBoxLookahead::SameLine(first.generatedCleanup,g.generatedCleanup,0));
                Assert::AreEqual(first.glyphTranslateX,g.glyphTranslateX);Assert::AreEqual(first.glyphTranslateY,g.glyphTranslateY);
            }
            Assert::AreEqual(uint64_t(6),presentation.HeldBackingMeasurements());
        }
    }
    TEST_METHOD(StableFootprintStillAllowsConfirmedPunctuationAndPictureLineRecovery) {
        for(bool top:{false,true})for(int direction:{0,1,2}) {
            auto p=Preview();auto text=Text();text.lineCount=1;text.lineBounds[0]=text.bounds;
            text.sourcePanel={190,280,410,315};text.capturePanel=text.sourcePanel;text.capturePanelMeasured=true;
            auto mirror=[](SubtitleBoxRect r) {return SubtitleBoxRect{r.left,360-r.bottom,r.right,360-r.top};};
            if(top) {text.bounds=mirror(text.bounds);text.lineBounds[0]=text.bounds;text.sourcePanel=mirror(text.sourcePanel);text.capturePanel=text.sourcePanel;}
            SubtitleCutPastePresentation presentation;SubtitleLayoutAnchor anchor;
            const SubtitleBoxPadding padding{12,18,10};
            auto compose=[&]() {
                p.current.text=text;++p.current.identity.acceptedSequence;
                auto g=presentation.Consume(text,p,padding,15);
                g=ApplySubtitleTextReduction(FitSubtitleToVisiblePicture(g,{0,45,640,315},15),75,padding,true,true);
                return anchor.Consume(g,text,p,padding,15,true);
            };
            const auto first=compose();Assert::IsTrue(first.valid);
            // Corresponds to the tracker's current-plus-queued glyph correction.
            text.revised=true;
            if(direction==0) {text.bounds.left=170;text.sourcePanel.left=160;}
            if(direction==1) {text.bounds.right=435;text.sourcePanel.right=445;}
            if(direction==2) {
                if(top) {text.bounds.bottom=90;text.sourcePanel.bottom=100;}
                else {text.bounds.top=270;text.sourcePanel.top=260;}
            }
            text.lineBounds[0]=text.bounds;text.capturePanel=text.sourcePanel;
            const auto corrected=compose();Assert::IsTrue(corrected.valid);
            Assert::IsTrue(corrected.generatedCleanup.left<=text.sourcePanel.left && corrected.generatedCleanup.right>=text.sourcePanel.right &&
                corrected.generatedCleanup.top<=text.sourcePanel.top && corrected.generatedCleanup.bottom>=text.sourcePanel.bottom);
            const float glyphLeft=corrected.glyphScale*corrected.content.left+corrected.glyphTranslateX;
            const float glyphRight=corrected.glyphScale*corrected.content.right+corrected.glyphTranslateX;
            const float glyphTop=corrected.glyphScale*corrected.content.top+corrected.glyphTranslateY;
            const float glyphBottom=corrected.glyphScale*corrected.content.bottom+corrected.glyphTranslateY;
            Assert::IsTrue(corrected.destination.left<=glyphLeft && corrected.destination.right>=glyphRight &&
                corrected.destination.top<=glyphTop && corrected.destination.bottom>=glyphBottom,
                L"the display envelope contains the current glyphs independently of cleanup authority");
            Assert::IsTrue(corrected.extendToBar,L"recovered picture-side backing must meet the physical bar");
            text.revised=false;text.sourcePanel={};text.capturePanel={};
            const auto weak=compose();Assert::IsTrue(weak.valid && !weak.pictureCapture.Valid());
            Assert::IsTrue(SubtitleBoxLookahead::SameLine(corrected.generatedCleanup,weak.generatedCleanup,0));
            Assert::IsTrue(SubtitleBoxLookahead::SameLine(corrected.destination,weak.destination,0));
        }
    }
    TEST_METHOD(BarOnlyCueCannotBorrowFreshSceneMarginsButConfirmedIntrusionCanGrow) {
        auto p=Preview();auto text=Text();text.bounds={200,322,400,340};text.lineCount=1;text.lineBounds[0]=text.bounds;
        text.capturePanelMeasured=true;
        SubtitleCutPastePresentation presentation;
        const auto first=presentation.Consume(text,p,10,15);Assert::IsTrue(first.valid && !first.generatedCleanup.Valid());
        text.sourcePanel=text.capturePanel={180,280,420,315};
        const auto ambiguous=presentation.Consume(text,p,10,15);
        Assert::IsFalse(ambiguous.generatedCleanup.Valid(),L"a black scene patch without added caption ink cannot authorize picture removal");
        Assert::IsTrue(ambiguous.pictureCapture.Valid(),L"current capture authority remains independent");
        text.revised=true;text.bounds.top=text.lineBounds[0].top=290;
        const auto corrected=presentation.Consume(text,p,10,15);
        Assert::IsTrue(corrected.generatedCleanup.Valid() && corrected.pictureIntrusion);
    }
    TEST_METHOD(BackingFootprintReleasesOnCueAndContextChanges) {
        for(int change=0;change<5;++change) {
            auto p=Preview();auto text=Text();text.sourcePanel={180,270,420,315};
            SubtitleCutPastePresentation presentation;presentation.Consume(text,p,10);
            text.sourcePanel={190,285,410,315};
            if(change==0)++text.cue;
            if(change==1)++p.policyGeneration;
            if(change==2)++p.continuityGeneration;
            if(change==3)++p.current.identity.sourceFormatGeneration;
            if(change==4)p.current.discontinuity=true;
            const auto fresh=presentation.Consume(text,p,10);
            Assert::IsTrue(fresh.valid && SubtitleBoxLookahead::SameLine(text.sourcePanel,fresh.generatedCleanup,0));
        }
    }
    TEST_METHOD(FinalAnchorKeepsTextFixedWhenCurrentMeasurementsVary) {
        for(bool top:{false,true})for(bool floating:{false,true})for(int reduction:{0,25,75}) {
            auto p=Preview();auto text=Text();text.lineCount=1;text.lineBounds[0]=text.bounds;
            SubtitleLayoutAnchor anchor;SubtitleCutPastePresentation presentation;
            const SubtitleBoxPadding padding{12,18,10};
            SubtitleCutPasteGeometry first;
            for(int frame=0;frame<40;++frame) {
                const int extra=frame<30?frame*2:0;
                text.sourcePanel=text.capturePanel={190,290,410+extra,315};text.capturePanelMeasured=true;
                text.bounds=text.lineBounds[0]=top?SubtitleBoxRect{200,30,400,65}:SubtitleBoxRect{200,295,400,330};
                if(top)text.sourcePanel=text.capturePanel={190,45,410+extra,70};
                p.current.identity.acceptedSequence=frame+1;p.current.text=text;
                auto fresh=presentation.Consume(text,p,padding,15);
                fresh=ApplySubtitleTextReduction(FitSubtitleToVisiblePicture(fresh,{0,45,640,315},15),
                    reduction,padding,true,floating);
                const auto result=anchor.Consume(fresh,text,p,padding,15,floating);
                Assert::IsTrue(result.valid,(L"top="+std::to_wstring(top)+L" floating="+std::to_wstring(floating)+L" reduction="+std::to_wstring(reduction)+L" frame="+std::to_wstring(frame)).c_str());
                if(frame==0)first=result;
                Assert::AreEqual(first.glyphTranslateX,result.glyphTranslateX);
                Assert::AreEqual(first.glyphTranslateY,result.glyphTranslateY);
                Assert::AreEqual(first.glyphScale,result.glyphScale);
                Assert::AreEqual(fresh.source.right,result.source.right,L"capture must not freeze with placement");
                Assert::AreEqual(fresh.pictureCapture.right,result.pictureCapture.right);
                Assert::AreEqual(fresh.generatedCleanup.right,result.generatedCleanup.right);
                Assert::IsTrue(SubtitleBoxLookahead::SameLine(first.destination,result.destination,0),
                    L"same glyphs keep a glyph-sized display envelope as backing measurements vary");
                Assert::IsTrue(result.generatedCleanup.Valid() &&
                    result.generatedCleanup.right==fresh.generatedCleanup.right,
                    L"cleanup remains authorized by the current measured card independently of display placement");
            }
        }
    }
    TEST_METHOD(FinalAnchorIgnoresUnconfirmedLayoutJitterButReleasesOnExplicitChanges) {
        auto p=Preview();auto text=Text();SubtitleLayoutAnchor anchor;
        auto first=ComputeSubtitleCutPaste(text.bounds,640,360,45,315,12,15);
        first=ApplySubtitleTextReduction(FitSubtitleToVisiblePicture(first,{0,45,640,315},15),25);
        const auto acquired=anchor.Consume(first,text,p,{},15);
        auto candidate=first;candidate.destination.right+=40;candidate.glyphTranslateX+=20;
        candidate.generatedCleanup={};
        auto held=anchor.Consume(candidate,text,p,{},15);
        Assert::AreEqual(acquired.glyphTranslateX,held.glyphTranslateX);
        Assert::AreEqual(acquired.destination.right,held.destination.right);
        for(int change=0;change<7;++change) {
            SubtitleLayoutAnchor freshAnchor;freshAnchor.Consume(first,text,p,{},15);
            auto changedText=text;auto changedPreview=p;auto next=candidate;int offset=15;bool floating=false;
            if(change==0)changedText.revised=true;
            if(change==1)++changedText.cue;
            if(change==2)++changedPreview.policyGeneration;
            if(change==3)next.placementLimits.left+=10;
            if(change==4)++offset;
            if(change==5)next.glyphScale=0.5f;
            if(change==6)floating=true;
            auto accepted=freshAnchor.Consume(next,changedText,changedPreview,{},offset,floating);
            Assert::AreEqual(next.glyphTranslateX,accepted.glyphTranslateX);
        }
    }
    TEST_METHOD(FinalAnchorBackgroundIntrusionDoesNotRecenterFloatingText) {
        auto p=Preview();auto text=Text();text.bounds={200,320,400,340};
        SubtitleLayoutAnchor anchor;SubtitleBoxRect empty;
        auto first=ComputeSubtitleCutPaste(text.bounds,640,360,45,315,12,15,&empty);
        first=ApplySubtitleTextReduction(FitSubtitleToVisiblePicture(first,{0,45,640,315},15),25,{},true,true);
        const auto acquired=anchor.Consume(first,text,p,{},15,true);
        Assert::IsFalse(acquired.extendToBar);
        auto candidate=first;candidate.generatedCleanup={190,300,440,315};candidate.extendToBar=true;
        candidate.glyphTranslateX+=20;
        const auto held=anchor.Consume(candidate,text,p,{},15,true);
        Assert::AreEqual(acquired.extendToBar,held.extendToBar);
        Assert::AreEqual(acquired.glyphTranslateX,held.glyphTranslateX);
        Assert::IsTrue(SubtitleBoxLookahead::SameLine(acquired.destination,held.destination,0),
            L"fresh cleanup cannot resize the acquired same-cue display box");
        Assert::AreEqual(440,held.generatedCleanup.right,
            L"intrusion proof still grants the exact wider cleanup footprint");
    }
    TEST_METHOD(MeasuredCardOverlayCoversLoggedThreeLineCleanupAtEveryReduction) {
        // Paused UHD regression: cleanup=1229,1495-2614,1884, but the
        // displayed panel was only 1394,1503-2442,1870 after 25% reduction.
        for(bool top:{false,true})for(int percent:{0,25,50,75})for(bool rounded:{false,true}) {
            const auto mirror=[](SubtitleBoxRect r){return SubtitleBoxRect{r.left,2160-r.bottom,r.right,2160-r.top};};
            const SubtitleBoxRect card=top?mirror({1229,1495,2614,1884}):SubtitleBoxRect{1229,1495,2614,1884};
            const SubtitleBoxRect ink=top?mirror({1250,1520,2580,1950}):SubtitleBoxRect{1250,1520,2580,1950};
            const SubtitleBoxRect visible=top?mirror({0,268,3840,1892}):SubtitleBoxRect{0,268,3840,1892};
            auto base=ComputeSubtitleCutPaste(ink,3840,2160,276,1884,{20,30,20},22,&card,0,&card);
            base=FitSubtitleToVisiblePicture(base,visible,22);Assert::IsTrue(base.valid);
            auto fallback=base;fallback.cleanupLimit=card;
            const auto localProof=ApplySubtitleTextReduction(fallback,percent,{20,30,20},rounded,true);
            const auto out=ApplySubtitleTextReduction(base,percent,{20,30,20},rounded,true);
            const int margin=rounded?12:2;
            Assert::IsTrue(out.valid && out.extendToBar);
            Assert::IsTrue(out.destination.left<=card.left-margin && out.destination.right>=card.right+margin);
            Assert::IsTrue(top?out.destination.bottom>=card.bottom+margin:out.destination.top<=card.top-margin);
            Assert::AreEqual(localProof.glyphTranslateX,out.glyphTranslateX);
            const float centerY=out.glyphScale*(ink.top+ink.bottom)+2*out.glyphTranslateY;
            Assert::IsTrue(std::abs(centerY-out.destination.top-out.destination.bottom)<0.01f,
                L"text centers in final coverage after reserving the edge strip");
            Assert::IsTrue(SubtitleBoxLookahead::SameLine(base.generatedCleanup,out.generatedCleanup,0));
            Assert::IsTrue(SubtitleBoxLookahead::SameLine(base.pictureCapture,out.pictureCapture,0));
            Assert::IsTrue(SubtitleBoxLookahead::SameLine(localProof.destination,out.destination,0),
                L"local pixel proof cannot shrink the new backing below known original coverage");
            Assert::IsTrue(SubtitleBoxLookahead::SameLine(base.pictureCapture,localProof.pictureCapture,0));
            Assert::IsTrue(SubtitleBoxLookahead::SameLine(card,localProof.cleanupLimit,0),
                L"display coverage must not enlarge local cleanup proof");
        }
    }
    TEST_METHOD(FinalBackgroundCentersTextAfterReservingConfiguredEdgePixels) {
        // The old layout centered before card coverage: this fixture left 36.25
        // pixels above the glyphs and 18.25 below after reserving a 15px strip.
        for(bool top:{false,true})for(bool floating:{false,true})for(bool rounded:{false,true})
        for(int reduction:{0,25,50,75})for(int gap:{0,15,35})for(int lines:{1,2,3}) {
            auto p=Preview();auto text=Text();
            text.bounds={200,300-(lines-1)*20,440,335};
            text.lineCount=lines;
            for(int i=0;i<lines;++i)text.lineBounds[i]={200,315-i*20,440,335-i*20};
            text.sourcePanel=text.capturePanel={180,220,460,315};text.capturePanelMeasured=true;
            if(top) {
                text.bounds=MirrorSubtitleRect(text.bounds);
                text.sourcePanel=text.capturePanel=MirrorSubtitleRect(text.sourcePanel);
                for(int i=0;i<lines;++i)text.lineBounds[i]=MirrorSubtitleRect(text.lineBounds[i]);
            }
            p.current.text=text;
            const SubtitleBoxPadding pad{12,18,10};
            SubtitleCutPastePresentation presentation;SubtitleLayoutAnchor anchor;
            const SubtitleBoxRect visible{20,47,620,313};
            const auto native=presentation.Consume(text,p,pad,gap);
            const auto fitted=FitSubtitleToVisiblePicture(native,visible,gap);
            auto g=ApplySubtitleTextReduction(fitted,reduction,pad,rounded,floating);
            g=anchor.Consume(g,text,p,pad,gap,floating);
            Assert::IsTrue(g.valid && g.extendToBar);
            Assert::AreEqual(gap,top?g.destination.top-visible.top:visible.bottom-g.destination.bottom);
            const auto ink=g.layoutContent.Valid()?g.layoutContent:g.content;
            const float y0=g.glyphScale*ink.top+g.glyphTranslateY;
            const float y1=g.glyphScale*ink.bottom+g.glyphTranslateY;
            Assert::IsTrue(std::abs((y0-g.destination.top)-(g.destination.bottom-y1))<0.01f,
                L"final owned background excluding configured edge pixels has equal vertical free space");
            Assert::IsTrue(SubtitleBoxLookahead::SameLine(fitted.source,g.source,0));
            Assert::IsTrue(SubtitleBoxLookahead::SameLine(fitted.generatedCleanup,g.generatedCleanup,0));
            Assert::IsTrue(SubtitleBoxLookahead::SameLine(fitted.pictureCapture,g.pictureCapture,0));
            const auto again=CoverMeasuredSubtitleBacking(g);
            Assert::AreEqual(g.glyphTranslateY,again.glyphTranslateY,L"covering twice cannot accumulate a vertical shift");
            ++p.current.identity.acceptedSequence;
            const auto held=anchor.Consume(g,text,p,pad,gap,floating);
            Assert::AreEqual(g.glyphTranslateY,held.glyphTranslateY);
        }
    }
    TEST_METHOD(FreshBackingCoverageAndGuardChangesNeverRepositionSameCueGlyphs) {
        for(bool top:{false,true}) {
            auto p=Preview();auto text=Text();text.lineCount=1;text.lineBounds[0]=text.bounds;
            auto g=ComputeSubtitleCutPaste(text.bounds,640,360,45,315,10,15);
            if(top) {
                text.bounds=text.lineBounds[0]=MirrorSubtitleRect(text.bounds);
                g=ComputeSubtitleCutPaste(text.bounds,640,360,45,315,10,15);
            }
            g.layoutCoverage={};g.generatedCleanup={};
            g=ApplySubtitleTextReduction(g,50,10,true,false);
            SubtitleLayoutAnchor anchor;
            const auto first=anchor.Consume(g,text,p,10,15,false);
            auto fresh=g;fresh.layoutCoverage=fresh.generatedCleanup=top?SubtitleBoxRect{160,45,460,90}:SubtitleBoxRect{160,270,460,315};
            fresh.glyphTranslateX+=5;fresh.glyphTranslateY+=3;
            fresh.backgroundGuarded=true;fresh.source.left-=3;fresh.pictureCapture=text.bounds;
            const auto covered=anchor.Consume(fresh,text,p,10,15,false);
            Assert::AreEqual(first.glyphTranslateX,covered.glyphTranslateX);
            Assert::AreEqual(first.glyphTranslateY,covered.glyphTranslateY);
            Assert::IsTrue(SubtitleBoxLookahead::SameLine(fresh.source,covered.source,0));
            Assert::IsTrue(SubtitleBoxLookahead::SameLine(fresh.pictureCapture,covered.pictureCapture,0));
            Assert::IsTrue(SubtitleBoxLookahead::SameLine(fresh.generatedCleanup,covered.generatedCleanup,0));
            Assert::IsTrue(SubtitleBoxLookahead::SameLine(first.destination,covered.destination,0));
            Assert::AreEqual(first.roundedCorners,covered.roundedCorners);
            Assert::AreEqual(first.extendToBar,covered.extendToBar);
            auto local=fresh;local.backgroundGuarded=false;local.source.left-=2;
            local.cleanupLimit=local.generatedCleanup;
            local.layoutCoverage={0,45,640,315};
            const auto held=anchor.Consume(local,text,p,10,15,false);
            Assert::IsTrue(SubtitleBoxLookahead::SameLine(covered.destination,held.destination,0),
                L"unknown outer boundaries must neither grow nor shrink the established panel");
            Assert::AreEqual(covered.glyphTranslateY,held.glyphTranslateY);
        }
    }
    TEST_METHOD(CoverageMarginProtectsMaximumRadiusAtViewportSides) {
        for(bool top:{false,true})for(bool right:{false,true}) {
            SubtitleCutPasteGeometry g;g.valid=true;g.fromTopBar=top;
            g.pictureTop=100;g.pictureBottom=2060;g.placementLimits={0,100,1920,2060};
            g.destination=top?SubtitleBoxRect{300,130,700,420}:SubtitleBoxRect{300,1740,700,2030};
            g.layoutCoverage=top?SubtitleBoxRect{0,100,1000,460}:SubtitleBoxRect{0,1700,1000,2060};
            if(right) {
                g.layoutCoverage={920,g.layoutCoverage.top,1920,g.layoutCoverage.bottom};
                g.destination={1220,g.destination.top,1620,g.destination.bottom};
            }
            const auto out=CoverMeasuredSubtitleBacking(g);
            const float radius=(std::min)(28.0f,0.18f*(std::min)(
                out.destination.right-out.destination.left,out.destination.bottom-out.destination.top));
            Assert::AreEqual(28.0f,radius,L"exercise the maximum native shader corner radius");
            // Exact opaque-mask condition at the outermost visible card corner;
            // use the continuous edge (stricter than the first pixel center).
            const float sideDistance=right?out.destination.right+6.0f-g.layoutCoverage.right:
                g.layoutCoverage.left-(out.destination.left-6.0f);
            const float verticalDistance=top?out.destination.bottom-g.layoutCoverage.bottom:
                g.layoutCoverage.top-out.destination.top;
            const float dx=(std::max)(0.0f,radius-sideDistance);
            const float dy=(std::max)(0.0f,radius-verticalDistance);
            Assert::IsTrue(std::sqrt(dx*dx+dy*dy)-radius<=-0.75f,
                L"selected-viewport clipping must not expose repaired card through rounded antialiasing");
        }
    }
    TEST_METHOD(MeasuredCoverageClipsOnlyDisplayAtVisibleViewport) {
        auto g=ComputeSubtitleCutPaste({200,300,440,335},640,360,45,315,10,0);
        g=FitSubtitleToVisiblePicture(g,{220,70,620,290});
        g.layoutCoverage=g.generatedCleanup={180,260,640,315};
        const auto out=ApplySubtitleTextReduction(g,75,10,true,false);
        Assert::IsTrue(out.valid && out.destination.left==220 && out.destination.right==620);
        Assert::AreEqual(248,out.destination.top);
        Assert::IsTrue(SubtitleBoxLookahead::SameLine(g.generatedCleanup,out.generatedCleanup,0),
            L"covering only the visible portion cannot rewrite source cleanup authority");
    }
    TEST_METHOD(TextReductionKeepsSourceAuthorityAndPaddingAtEitherEdge) {
        const SubtitleBoxPadding padding{12,18,10};
        auto sameRect=[](const SubtitleBoxRect& a,const SubtitleBoxRect& b) {
            return a.left==b.left && a.top==b.top && a.right==b.right && a.bottom==b.bottom;
        };
        for(bool top:{false,true})for(int kind:{0,1,2})for(int gap:{0,15}) {
            SubtitleBoxRect content=kind==0?SubtitleBoxRect{200,320,440,340}:
                kind==1?SubtitleBoxRect{200,300,440,330}:SubtitleBoxRect{200,287,440,305};
            SubtitleBoxRect card=kind==0?SubtitleBoxRect{}:
                kind==1?SubtitleBoxRect{190,292,450,315}:SubtitleBoxRect{190,282,450,309};
            if(top) {
                content={content.left,360-content.bottom,content.right,360-content.top};
                if(card.Valid())card={card.left,360-card.bottom,card.right,360-card.top};
            }
            auto base=ComputeSubtitleCutPaste(content,640,360,45,315,padding,gap,&card,20,&card,true);
            base.glyphLines[0]=content;
            base=FitSubtitleToVisiblePicture(base,{20,47,620,313},gap);
            Assert::IsTrue(base.valid);
            for(int percent:{0,25,50,75}) {
                const auto scaled=ApplySubtitleTextReduction(base,percent,padding);
                Assert::IsTrue(scaled.valid);Assert::AreEqual(float(100-percent)/100.0f,scaled.glyphScale);
                Assert::IsTrue(sameRect(base.source,scaled.source) && sameRect(base.content,scaled.content) &&
                    sameRect(base.pictureCapture,scaled.pictureCapture) && sameRect(base.generatedCleanup,scaled.generatedCleanup) &&
                    sameRect(base.glyphLines[0],scaled.glyphLines[0]),
                    L"display reduction cannot alter capture or original-card cleanup");
                Assert::AreEqual(base.pictureTop,scaled.pictureTop);Assert::AreEqual(base.pictureBottom,scaled.pictureBottom);
                const float left=scaled.glyphScale*content.left+scaled.glyphTranslateX;
                const float right=scaled.glyphScale*content.right+scaled.glyphTranslateX;
                const float above=scaled.glyphScale*content.top+scaled.glyphTranslateY;
                const float below=scaled.glyphScale*content.bottom+scaled.glyphTranslateY;
                Assert::IsTrue(left>=scaled.destination.left && right<=scaled.destination.right &&
                    above>=scaled.destination.top && below<=scaled.destination.bottom);
                Assert::IsTrue(above-scaled.destination.top>=padding.top-0.01f &&
                    scaled.destination.bottom-below>=padding.bottom-0.01f,
                    L"absolute headroom and bar-facing padding survive text reduction");
                Assert::IsTrue(scaled.destination.left>=20 && scaled.destination.right<=620 &&
                    scaled.destination.top>=47 && scaled.destination.bottom<=313);
                if(card.Valid()) {
                    const auto& cleanup=scaled.generatedCleanup;
                    Assert::IsTrue(cleanup.Valid() && scaled.extendToBar,
                        L"original picture cleanup remains independently authorized after glyph reduction");
                }
                Assert::IsTrue(sameRect(base.generatedCleanup,scaled.generatedCleanup),
                    L"glyph-size changes preserve the exact source cleanup authority");
                if(!card.Valid()) {
                    Assert::IsTrue(std::abs((left+right)-(scaled.destination.left+scaled.destination.right))<0.01f &&
                        std::abs((above+below)-(scaled.destination.top+scaled.destination.bottom))<0.01f,
                        L"bar-only glyphs remain centered inside the padded box");
                } else {
                    Assert::IsTrue(scaled.destination.left<=card.left-12 && scaled.destination.right>=card.right+12,
                        L"reduced glyphs must not shrink the overlay inside the accepted native card");
                    Assert::IsTrue(top?scaled.destination.bottom>=card.bottom+12:scaled.destination.top<=card.top-12,
                        L"picture-facing overlay covers the original cleanup with a margin");
                }
            }
        }
    }
    TEST_METHOD(TextReductionUsesFrozenEnvelopeRatherThanFreshInkExtrema) {
        const SubtitleBoxRect card{180,280,460,315};
        auto base=ComputeSubtitleCutPaste({200,300,440,335},640,360,45,315,{20,20,10},15,&card,0,&card);
        const auto a=ApplySubtitleTextReduction(base,75,{20,20,10});
        auto corrected=base;corrected.content.left-=2;corrected.content.top-=1;
        corrected.glyphLines[0]=corrected.content;
        const auto b=ApplySubtitleTextReduction(corrected,75,{20,20,10});
        Assert::AreEqual(a.glyphTranslateX,b.glyphTranslateX);Assert::AreEqual(a.glyphTranslateY,b.glyphTranslateY);
        Assert::IsTrue(SubtitleBoxLookahead::SameLine(a.destination,b.destination,0));
        Assert::AreEqual(0.25f,ApplySubtitleTextReduction(base,100,{20,20,10}).glyphScale);
        Assert::AreEqual(1.0f,ApplySubtitleTextReduction(base,-1,{20,20,10}).glyphScale);
        const auto cropped=FitSubtitleToVisiblePicture(base,{220,70,620,290},15);
        const auto reduced=ApplySubtitleTextReduction(cropped,75,{20,20,10});
        Assert::IsTrue(reduced.valid);Assert::IsTrue(reduced.destination.left>=220 && reduced.destination.bottom<=290);
        Assert::AreEqual(cropped.generatedCleanup.left,reduced.generatedCleanup.left,
            L"viewport clipping constrains display only, never source cleanup");
    }
    TEST_METHOD(FloatingShapeMirrorsBothBarsAndPreservesOffsetAtEveryScale) {
        for(bool top:{false,true})for(bool rounded:{false,true})for(bool floating:{false,true})
        for(int reduction:{0,25,50,75})for(int gap:{0,15,35}) {
            const SubtitleBoxRect ink=top?SubtitleBoxRect{200,12,430,34}:SubtitleBoxRect{200,326,430,348};
            const SubtitleBoxRect empty{};
            auto g=ComputeSubtitleCutPaste(ink,640,360,45,315,{12,18,7},gap,&empty,0,&empty);
            g=FitSubtitleToVisiblePicture(g,{0,45,640,315},gap);
            g=ApplySubtitleTextReduction(g,reduction,{12,18,7},rounded,floating);
            Assert::IsTrue(g.valid && g.centeredGlyphMapping);
            Assert::AreEqual(rounded,g.roundedCorners);Assert::AreEqual(!floating,g.extendToBar);
            Assert::AreEqual(gap,top?g.destination.top-45:315-g.destination.bottom);
            const float cy=(ink.top+ink.bottom)*g.glyphScale+2*g.glyphTranslateY;
            Assert::IsTrue(std::abs(cy-g.destination.top-g.destination.bottom)<0.01f);
        }
    }
    TEST_METHOD(PictureIntrusionDisablesFloatUntilCueChanges) {
        auto p=Preview();auto text=Text();text.sourcePanel={190,287,410,315};
        SubtitleCutPastePresentation presentation;
        auto crossing=presentation.Consume(text,p,{10,10,10},15);
        Assert::IsTrue(crossing.valid && crossing.pictureIntrusion);
        text.bounds={200,322,400,340};text.sourcePanel={};
        auto weaker=presentation.Consume(text,p,{10,10,10},15);
        Assert::IsTrue(weaker.valid && weaker.pictureIntrusion);
        auto placed=ApplySubtitleTextReduction(weaker,75,{10,10,10},true,true);
        Assert::IsTrue(placed.valid && placed.extendToBar);
        ++text.cue;
        auto fresh=presentation.Consume(text,p,{10,10,10},15);
        placed=ApplySubtitleTextReduction(fresh,75,{10,10,10},true,true);
        Assert::IsTrue(placed.valid && !placed.extendToBar);
    }
    TEST_METHOD(CenteredBoxDoesNotBreatheWhenCardMeasurementShrinks) {
        auto p=Preview();auto text=Text();text.bounds={200,310,400,330};text.sourcePanel={185,275,415,315};
        SubtitleCutPastePresentation presentation;
        auto first=presentation.Consume(text,p,{10,12,6},15);
        auto a=ApplySubtitleTextReduction(first,75,{10,12,6},true,true);
        text.sourcePanel={195,290,405,315};
        auto second=presentation.Consume(text,p,{10,12,6},15);
        auto b=ApplySubtitleTextReduction(second,75,{10,12,6},true,true);
        Assert::IsTrue(a.valid && b.valid);
        Assert::AreEqual(a.glyphTranslateX,b.glyphTranslateX);Assert::AreEqual(a.glyphTranslateY,b.glyphTranslateY);
        Assert::AreEqual(a.destination.top,b.destination.top);Assert::AreEqual(a.destination.bottom,b.destination.bottom);
        Assert::AreEqual(275,second.generatedCleanup.top,L"an unchanged opaque cue retains its acquired cleanup footprint");
    }
    TEST_METHOD(FreshCrossingInkOverridesFloatEvenWithFrozenBarOnlyDisplay) {
        auto p=Preview();auto text=Text();text.bounds={200,323,400,340};text.sourcePanel={};
        const auto frozen=text.bounds;SubtitleCutPastePresentation presentation;
        auto first=presentation.Consume(text,p,{10,10,10},15,&frozen);
        Assert::IsFalse(first.pictureIntrusion);
        text.lineCount=1;text.lineBounds[0]={200,311,400,340};
        auto next=presentation.Consume(text,p,{10,10,10},15,&frozen);
        const auto g=ApplySubtitleTextReduction(next,0,{10,10,10},true,true);
        Assert::IsTrue(g.valid && g.pictureIntrusion && g.extendToBar);
        Assert::IsFalse(g.generatedCleanup.Valid(),L"display extension does not grant cleanup authority");
    }
    TEST_METHOD(CenteredLargeCueKeepsLargestFittingSymmetricMargins) {
        SubtitleCutPasteGeometry g;g.valid=true;g.source={50,50,250,311};g.content={60,90,240,290};
        g.layoutContent=g.content;g.destination={50,45,250,306};g.placementLimits={0,45,640,315};
        g.pictureTop=45;g.pictureBottom=315;
        const auto out=ApplySubtitleTextReduction(g,0,{10,40,21},false,true);
        Assert::IsTrue(out.valid);
        Assert::AreEqual(45,out.destination.top);Assert::AreEqual(306,out.destination.bottom);
        const float t=90+out.glyphTranslateY,b=290+out.glyphTranslateY;
        Assert::IsTrue(std::abs((t-out.destination.top)-(out.destination.bottom-b))<0.01f);
    }
    TEST_METHOD(DetectedHiddenBlackCardEligibilityReachesPlacementWithoutGrowingCapture) {
        constexpr int width=640,height=360;
        for(bool top:{false,true}) {
            std::vector<uint16_t> pixels(width*height*3/2,uint16_t(512<<6));
            for(int y=0;y<height;++y)for(int x=0;x<width;++x)pixels[y*width+x]=uint16_t(64<<6);
            auto fill=[&](int l,int t,int r,int b,int value) {
                for(int y=t;y<b;++y)for(int x=l;x<r;++x)pixels[y*width+x]=uint16_t(value<<6);
            };
            // Opaque caption whose backing edge is invisible on black scenery.
            for(int n=0;n<21;++n) {
                const int x=180+n*13;fill(x,272,x+8,286,510);fill(x+2,274,x+6,284,64);
            }
            if(top)for(int y=0;y<height/2;++y)for(int x=0;x<width;++x)
                std::swap(pixels[y*width+x],pixels[(height-1-y)*width+x]);
            AnalysisLumaSource source;source.data=reinterpret_cast<const uint8_t*>(pixels.data());
            source.dataBytes=pixels.size()*2;source.width=width;source.height=height;
            source.rowBytes=source.chromaRowBytes=width*2;source.format=AnalysisLumaFormat::P010;source.generation=1;
            SubtitleBoxDetector detector;detector.SetNearBarDistance(20);
            auto text=detector.Analyze(source,45,315,1,1);
            Assert::IsTrue(text.detected && text.nearBarEligibilityMeasured && text.nearBarEligible);
            Assert::IsTrue(text.diagnosticNearBarGapInferred);
            auto preview=Preview();preview.current.nearBarDistance=20;preview.current.text=text;
            SubtitleCutPastePresentation placement;
            const auto geometry=placement.Consume(text,preview,SubtitleBoxPadding(4),5);
            Assert::IsTrue(geometry.valid,L"accepted inferred backing must not be rejected again by cleanup geometry");
            Assert::AreEqual(top,geometry.fromTopBar);
            Assert::IsTrue(SubtitleBoxLookahead::SameLine(text.capturePanel,geometry.pictureCapture,0),
                L"placement authority must not enlarge extraction authority");
            Assert::IsTrue(SubtitleBoxLookahead::SameLine(text.sourcePanel,geometry.generatedCleanup,0),
                L"inferred proximity must not expand cleanup through connected scenery");
            ++preview.current.identity.acceptedSequence;text.nearBarEligible=false;
            Assert::IsFalse(placement.Consume(text,preview,SubtitleBoxPadding(40),5).valid,
                L"display padding and cached geometry cannot override a detector rejection");
        }
    }
    TEST_METHOD(NativeCardBoundaryProofPreservesCachedPlacementAcrossSampledEdgeJitter) {
        auto p=Preview();auto t=Text();
        t.sourcePanel={190,290,410,315};t.capturePanel={194,294,406,317};t.capturePanelMeasured=true;
        SubtitleCutPastePresentation placement;
        const auto first=placement.Consume(t,p,SubtitleBoxPadding(10));
        Assert::IsTrue(first.valid);Assert::AreEqual(317,first.pictureCapture.bottom);
        ++p.current.identity.acceptedSequence;p.current.pictureBottom=316;
        const auto second=placement.Consume(t,p,SubtitleBoxPadding(10));
        Assert::AreEqual(first.destination.bottom,second.destination.bottom,
            L"unchanged native proof must not defeat frozen placement when a sampled edge jitters");
        Assert::AreEqual(first.pictureBottom,second.pictureBottom);
        Assert::AreEqual(317,second.pictureCapture.bottom);
        ++p.current.identity.acceptedSequence;t.capturePanel.bottom=318;
        const auto changed=placement.Consume(t,p,SubtitleBoxPadding(10));
        Assert::AreEqual(318,changed.pictureCapture.bottom,
            L"new native boundary proof must still invalidate the cached capture geometry");
    }
    TEST_METHOD(MeasuredCardInteriorDoesNotInheritCleanupFringeAndInvalidatesCache) {
        auto p=Preview();auto t=Text();
        t.sourcePanel={180,270,420,315};t.capturePanel={190,280,410,310};t.capturePanelMeasured=true;
        t.lineCount=1;t.lineBounds[0]={200,295,400,330};
        SubtitleCutPastePresentation placement;
        const auto first=placement.Consume(t,p,SubtitleBoxPadding(20));
        Assert::IsTrue(first.valid);Assert::AreEqual(180,first.generatedCleanup.left);
        Assert::AreEqual(190,first.pictureCapture.left);Assert::AreEqual(310,first.pictureCapture.bottom);
        ++p.current.identity.acceptedSequence;t.capturePanel.right=405;
        const auto changed=placement.Consume(t,p,SubtitleBoxPadding(20));
        Assert::AreEqual(405,changed.pictureCapture.right,L"interior-only changes must invalidate geometry");
        ++p.current.identity.acceptedSequence;t.capturePanel={};
        const auto empty=placement.Consume(t,p,SubtitleBoxPadding(20));
        Assert::IsFalse(empty.pictureCapture.Valid(),L"an explicitly empty interior cannot fall back to cleanup fringe");
        Assert::IsTrue(empty.generatedCleanup.Valid());
    }
    TEST_METHOD(PhysicalEdgeReconciliationDoesNotPromotePictureSliversToBarGlyphs) {
        const SubtitleBoxRect card{190,280,410,315};
        const auto bottom=ComputeSubtitleCutPaste({200,295,400,330},640,360,45,315,10,0,&card,0,&card);
        const auto fitted=FitSubtitleToVisiblePicture(bottom,{0,43,640,318},5);
        Assert::IsTrue(fitted.valid);Assert::AreEqual(318,fitted.pictureBottom);Assert::AreEqual(43,fitted.pictureTop);
        Assert::AreEqual(315,fitted.pictureCapture.bottom,L"edge agreement is not new black-card authority");
        Assert::AreEqual(313,fitted.destination.bottom);
        Assert::AreEqual(315,bottom.pictureBottom,L"the detector geometry is not modified");
        const SubtitleBoxRect topCard{190,45,410,80};
        const auto top=ComputeSubtitleCutPaste({200,20,400,60},640,360,45,315,10,0,&topCard,0,&topCard);
        const auto mirrored=FitSubtitleToVisiblePicture(top,{0,42,640,315},5);
        Assert::IsTrue(mirrored.valid);Assert::AreEqual(42,mirrored.pictureTop);
        Assert::AreEqual(45,mirrored.pictureCapture.top);Assert::AreEqual(47,mirrored.destination.top);
        const auto cropped=FitSubtitleToVisiblePicture(bottom,{0,70,640,290},5);
        Assert::IsTrue(cropped.valid);Assert::AreEqual(315,cropped.pictureBottom);
        Assert::AreEqual(45,cropped.pictureTop,L"a real crop only changes destination placement");
    }
    TEST_METHOD(AttachedCleanupFollowsPhysicalEdgeWithoutExpandingGlyphCapture) {
        for(int delta=-3;delta<=3;++delta) {
            const SubtitleBoxRect card{190,280,410,315};
            const auto base=ComputeSubtitleCutPaste({200,295,400,330},640,360,45,315,10,0,&card,0,&card);
            const auto fitted=FitSubtitleToVisiblePicture(base,{0,45,640,315+delta},5);
            Assert::IsTrue(fitted.valid);
            Assert::AreEqual(315+delta,fitted.generatedCleanup.bottom);
            Assert::AreEqual(315,fitted.pictureCapture.bottom);
            const SubtitleBoxRect topCard{190,45,410,80};
            const auto top=ComputeSubtitleCutPaste({200,20,400,60},640,360,45,315,10,0,&topCard,0,&topCard);
            const auto mirrored=FitSubtitleToVisiblePicture(top,{0,45+delta,640,315},5);
            Assert::AreEqual(45+delta,mirrored.generatedCleanup.top);
            Assert::AreEqual(45,mirrored.pictureCapture.top);
        }
        const SubtitleBoxRect finite{190,280,410,310};
        const auto base=ComputeSubtitleCutPaste({200,295,400,330},640,360,45,315,10,0,&finite,0,&finite);
        Assert::AreEqual(310,FitSubtitleToVisiblePicture(base,{0,45,640,318},5).generatedCleanup.bottom,
            L"a finite card's deliberate gap must not become edge-attached");
        Assert::AreEqual(315,FitSubtitleToVisiblePicture(
            ComputeSubtitleCutPaste({200,295,400,330},640,360,45,315,10),{0,70,640,290},5).generatedCleanup.bottom,
            L"a real viewport crop must not change source cleanup");
    }
    TEST_METHOD(CurrentCaptureBeyondFrozenDisplayPaddingGrowsOnceWithoutClipping) {
        auto p=Preview();auto t=Text();t.bounds={196,294,404,336};
        t.lineCount=1;t.lineBounds[0]={200,300,400,330};p.current.text=t;
        SubtitlePaddingGuard guard;SubtitleCutPastePresentation placement;
        const auto pad=guard.Consume(t,p,SubtitleBoxPadding(0),SubtitlePaddingPolicy{true});
        auto display=guard.DisplayBounds();const auto first=placement.Consume(t,p,pad,0,&display);
        Assert::IsTrue(first.valid);
        ++p.current.identity.acceptedSequence;t.lineBounds[0].right=450;p.current.text=t;
        const auto samePad=guard.Consume(t,p,SubtitleBoxPadding(0),SubtitlePaddingPolicy{true});
        display=guard.DisplayBounds();const auto grown=placement.Consume(t,p,samePad,0,&display);
        Assert::IsTrue(grown.valid);Assert::IsTrue(grown.source.right>=grown.content.right);
        Assert::IsTrue(grown.glyphLines[0].right>=450);
        Assert::AreEqual(first.source.left-first.destination.left,grown.source.left-grown.destination.left,
            L"horizontal expansion must not shift the existing glyphs");
        Assert::AreEqual(first.source.top-first.destination.top,grown.source.top-grown.destination.top);
        ++p.current.identity.acceptedSequence;t.lineBounds[0].right=400;
        const auto retained=placement.Consume(t,p,samePad,0,&display);
        Assert::IsTrue(SubtitleBoxLookahead::SameLine(grown.destination,retained.destination,0),
            L"a corrected current capture cannot make the panel shrink on the next measurement");
    }
    TEST_METHOD(MinimumHeadroomUsesFrozenGlyphTopWithoutExpandingCapture) {
        auto p=Preview();auto t=Text();t.lineCount=1;t.lineBounds[0]=t.bounds;p.current.text=t;
        SubtitlePaddingPolicy policy{true};policy.minimumHeadroomPixels=30;
        SubtitlePaddingGuard guard;SubtitleCutPastePresentation presentation;
        const auto pad=guard.Consume(t,p,SubtitleBoxPadding(0),policy);
        auto display=guard.DisplayBounds();
        auto g=presentation.Consume(t,p,pad,0,&display);
        Assert::IsTrue(g.valid);Assert::IsTrue(g.content.top-g.source.top>=30);
        const auto originalContent=g.content;const auto originalTop=g.destination.top;
        ++p.current.identity.acceptedSequence;t.lineBounds[0].top+=2;t.bounds.top+=2;
        const auto nextPad=guard.Consume(t,p,SubtitleBoxPadding(0),policy);display=guard.DisplayBounds();
        const auto next=presentation.Consume(t,p,nextPad,0,&display);
        Assert::AreEqual(originalTop,next.destination.top,L"measurement jitter must not shrink the displayed panel");
        Assert::IsTrue(next.content.top>=originalContent.top,L"headroom is not extra glyph capture");
        std::string reason;
        Assert::IsTrue(RendererProfileConfig::ValidateProfileSetting("subtitles","minimum_headroom_pixels","200",reason));
        Assert::IsFalse(RendererProfileConfig::ValidateProfileSetting("subtitles","minimum_headroom_pixels","201",reason));
    }
    TEST_METHOD(SwitchingPaddingModeReleasesPreviousDisplayEnvelopeImmediately) {
        auto p=Preview();auto t=Text();t.bounds={180,285,420,335};
        t.lineCount=1;t.lineBounds[0]={200,295,400,330};p.current.text=t;
        SubtitleCutPastePresentation presentation;
        const auto fixed=presentation.Consume(t,p,SubtitleBoxPadding(0));
        const auto glyphs=SubtitleGlyphCaptureBounds(t,640,360);
        const auto relative=presentation.Consume(t,p,SubtitleBoxPadding(0),0,&glyphs);
        Assert::IsTrue(relative.valid);Assert::IsTrue(relative.source.left>fixed.source.left);
        Assert::AreEqual(glyphs.left,relative.source.left);
        const auto back=presentation.Consume(t,p,SubtitleBoxPadding(0));
        Assert::AreEqual(fixed.source.left,back.source.left);
    }
    TEST_METHOD(ConfirmedDetachedExtensionCanExpandDisplayBeforeRegrouping) {
        auto p=Preview();auto t=Text();t.lineCount=1;t.lineBounds[0]=t.bounds;p.current.text=t;
        SubtitlePaddingGuard guard;guard.Consume(t,p,{70,40,21},SubtitlePaddingPolicy{true});
        ++p.current.identity.acceptedSequence;t.bounds.right+=20;t.revised=true;
        guard.Consume(t,p,{70,40,21},SubtitlePaddingPolicy{true});
        Assert::AreEqual(t.bounds.right,guard.DisplayBounds().right);
    }
    TEST_METHOD(GlyphPaddingScalesWithLineHeightNotMultilineHeight) {
        for(int scale:{1,2,4}) for(int rows:{1,2,3}) {
            auto p=Preview();auto t=Text();t.bounds={100,60,500,300};t.lineCount=rows;
            for(int i=0;i<rows;++i)t.lineBounds[i]={120,60+i*90,460,60+i*90+20*scale};
            p.current.text=t;SubtitlePaddingGuard guard;
            const auto padding=guard.Consume(t,p,{70,40,21},SubtitlePaddingPolicy{true});
            Assert::AreEqual(20*scale,guard.GlyphHeight());
            Assert::AreEqual(15*scale,padding.sides);
            Assert::AreEqual(7*scale,padding.top);Assert::AreEqual(5*scale,padding.bottom);
        }
    }
    TEST_METHOD(DetachedMarksStayInDisplayBoundsWithoutDefiningFontScale) {
        auto p=Preview();auto t=Text();t.bounds={100,280,500,335};t.lineCount=3;
        t.lineBounds[0]={120,285,480,325};
        t.lineBounds[1]={105,330,115,334};t.lineBounds[2]={488,280,494,285};
        p.current.text=t;SubtitlePaddingGuard guard;
        const auto padding=guard.Consume(t,p,{70,40,21},SubtitlePaddingPolicy{true});
        Assert::AreEqual(40,guard.GlyphHeight());Assert::AreEqual(30,padding.sides);
        Assert::IsTrue(guard.DisplayBounds().left<=105 && guard.DisplayBounds().right>=494);
        Assert::IsTrue(guard.DisplayBounds().top<=280 && guard.DisplayBounds().bottom>=334);
    }
    TEST_METHOD(GlyphPaddingFreezesBoundsThroughNoisyHeightsAndHeldFrames) {
        auto p=Preview();auto t=Text();t.bounds={190,290,410,336};t.lineCount=1;
        t.lineBounds[0]={200,295,400,330};p.current.text=t;
        SubtitlePaddingGuard guard;SubtitleCutPastePresentation presentation;
        const auto initial=guard.Consume(t,p,{70,40,21},SubtitlePaddingPolicy{true});
        auto bounds=guard.DisplayBounds();
        const auto first=presentation.Consume(t,p,initial,0,&bounds);Assert::IsTrue(first.valid);
        for(int frame=0;frame<40;++frame) {
            ++p.current.identity.acceptedSequence;
            t.lineBounds[0]={200+frame%3,295+frame%2,400-frame%2,330-frame%3};
            t.held=frame%4==0;p.current.text=t;
            const auto padding=guard.Consume(t,p,{70,40,21},SubtitlePaddingPolicy{true});
            Assert::IsTrue(initial==padding);bounds=guard.DisplayBounds();
            const auto next=presentation.Consume(t,p,padding,0,&bounds);
            Assert::AreEqual(first.destination.left,next.destination.left);
            Assert::AreEqual(first.destination.top,next.destination.top);
            Assert::AreEqual(first.destination.right,next.destination.right);
            Assert::AreEqual(first.destination.bottom,next.destination.bottom);
        }
    }
    TEST_METHOD(ConfirmedTextExpansionGrowsBoxButKeepsAcquiredPadding) {
        auto p=Preview();auto t=Text();t.bounds={200,300,400,330};t.lineCount=1;t.lineBounds[0]=t.bounds;
        p.current.text=t;SubtitlePaddingGuard guard;
        const auto first=guard.Consume(t,p,{70,40,21},SubtitlePaddingPolicy{true});
        const auto old=guard.DisplayBounds();
        ++p.current.identity.acceptedSequence;t.bounds={150,245,450,330};t.lineCount=2;
        t.lineBounds[1]={150,245,450,290};t.revised=true;p.current.text=t;
        Assert::IsTrue(first==guard.Consume(t,p,{70,40,21},SubtitlePaddingPolicy{true}));
        const auto expanded=guard.DisplayBounds();
        Assert::IsTrue(expanded.top<old.top && expanded.left<old.left && expanded.right>old.right);
        t.revised=false;t.lineCount=1;t.lineBounds[0]={210,305,390,325};++p.current.identity.acceptedSequence;
        guard.Consume(t,p,{70,40,21},SubtitlePaddingPolicy{true});
        Assert::AreEqual(expanded.top,guard.DisplayBounds().top);
        Assert::AreEqual(expanded.right,guard.DisplayBounds().right);
        ++t.cue;++p.current.identity.acceptedSequence;p.current.text=t;
        const auto newCue=guard.Consume(t,p,{70,40,21},SubtitlePaddingPolicy{true});
        Assert::AreEqual(20,guard.GlyphHeight());Assert::AreEqual(15,newCue.sides);
        Assert::IsTrue(guard.DisplayBounds().top>expanded.top);
    }
    TEST_METHOD(GlyphMetricUsesQueuedSameCueAndRejectsFutureReplacement) {
        auto p=Preview();auto t=Text();t.bounds={200,295,400,335};t.lineCount=1;
        t.lineBounds[0]={200,300,400,330};t.lineSignatures[0].fill(80);p.current.text=t;
        p.followingCount=3;
        for(int i=0;i<3;++i) {p.following[i]=p.current;p.following[i].identity.acceptedSequence+=i+1;
            p.following[i].text.lineBounds[0].bottom=332;}
        SubtitlePaddingGuard guard;guard.Consume(t,p,{70,40,21},SubtitlePaddingPolicy{true});
        Assert::AreEqual(32,guard.GlyphHeight());
        guard.Reset();p.following[0].text.lineBounds[0]={20,180,600,280};
        guard.Consume(t,p,{70,40,21},SubtitlePaddingPolicy{true});
        Assert::AreEqual(30,guard.GlyphHeight());
        // Missing line metrics uses fixed fallback once; it must not jump when measurements return.
        guard.Reset();t.lineCount=0;p.current.text=t;p.followingCount=0;
        const auto fallback=guard.Consume(t,p,{70,40,21},SubtitlePaddingPolicy{true});
        Assert::IsTrue(fallback==SubtitleBoxPadding(70,40,21));
        t.lineCount=1;++p.current.identity.acceptedSequence;
        Assert::IsTrue(fallback==guard.Consume(t,p,{70,40,21},SubtitlePaddingPolicy{true}));
    }
    TEST_METHOD(GlyphPolicyChangesAndDiscontinuitiesResetTheFrozenMetrics) {
        auto p=Preview();auto t=Text();t.lineCount=1;t.lineBounds[0]={200,300,400,330};p.current.text=t;
        SubtitlePaddingGuard guard;SubtitlePaddingPolicy policy{true};
        guard.Consume(t,p,{70,40,21},policy);
        policy.sidesPercent=100;
        Assert::AreEqual(30,guard.Consume(t,p,{70,40,21},policy).sides);
        policy.glyphRelative=false;
        Assert::IsTrue(guard.Consume(t,p,{70,40,21},policy)==SubtitleBoxPadding(70,40,21));
        policy.glyphRelative=true;t.lineBounds[0].top=290;p.current.text=t;p.current.discontinuity=true;
        Assert::AreEqual(40,SubtitleTypicalLineHeight(t));
        guard.Consume(t,p,{70,40,21},policy);Assert::AreEqual(40,guard.GlyphHeight());
        p.available=false;guard.Consume(t,p,{70,40,21},policy);
        Assert::IsFalse(guard.DisplayBounds().Valid());
    }
    TEST_METHOD(GlyphPaddingDoesNotExpandCaptureOrCleanupAndStaysBounded) {
        auto p=Preview();auto t=Text();t.lineCount=1;t.lineBounds[0]={210,300,390,327};
        t.sourcePanel={190,288,410,315};p.current.text=t;
        SubtitlePaddingGuard guard;SubtitlePaddingPolicy policy{true};policy.sidesPercent=200;
        const auto padding=guard.Consume(t,p,{70,40,21},policy);const auto display=guard.DisplayBounds();
        SubtitleCutPastePresentation presentation;const auto g=presentation.Consume(t,p,padding,0,&display);
        Assert::IsTrue(g.valid);Assert::AreEqual(190,g.generatedCleanup.left);
        Assert::AreEqual(410,g.pictureCapture.right);
        Assert::AreEqual(327,g.content.bottom);Assert::IsTrue(g.source.left<g.content.left);
        const auto capped=SubtitleRelativePadding(INT_MAX,policy);
        Assert::AreEqual(500,capped.sides);
        policy.sidesPercent=policy.topPercent=policy.bottomPercent=0;
        Assert::IsTrue(SubtitleRelativePadding(80,policy)==SubtitleBoxPadding(0));
    }
    TEST_METHOD(GlyphPaddingConfigurationAcceptsBothModesAndBoundsPercentages) {
        using namespace RendererProfileConfig;
        for(const auto mode:{"glyph","fixed"}) {
            Assert::IsTrue(ValidateBaseSetting("subtitle_box_padding_mode",mode));
            Assert::IsTrue(ValidateCanonicalDisplaySetting("subtitle_box_padding_mode",mode));
        }
        Assert::IsFalse(ValidateBaseSetting("subtitle_box_padding_mode","automatic"));
        for(const auto key:{"subtitle_box_padding_sides_percent","subtitle_box_padding_top_percent","subtitle_box_padding_bottom_percent"}) {
            for(const auto good:{"0","35","75","200"}) {
                std::string reason;Assert::IsTrue(ValidateProfileSetting("display",key,good,reason));
                Assert::IsTrue(ValidateCanonicalDisplaySetting(key,good));
            }
            for(const auto bad:{"-1","201","nan","0.5","50px"})Assert::IsFalse(ValidateBaseSetting(key,bad));
        }
    }
    TEST_METHOD(GlyphCaptureExcludesCleanupFringeWithoutChangingPanelPlacement) {
        auto p=Preview();p.current.nearBarDistance=20;
        auto t=Text();t.bounds={190,270,450,315};t.sourcePanel={185,268,455,315};
        t.lineCount=2;t.lineBounds[0]={200,275,430,289};t.lineBounds[1]={193,296,442,307};
        SubtitleCutPastePresentation presentation;
        const auto g=presentation.Consume(t,p,SubtitleBoxPadding(20));
        Assert::IsTrue(g.valid);
        Assert::AreEqual(191,g.content.left);Assert::AreEqual(307,g.content.bottom);
        Assert::AreEqual(315,g.generatedCleanup.bottom);
        Assert::AreEqual(335,g.source.bottom);
        const auto wide=presentation.Consume(t,p,SubtitleBoxPadding(40));
        Assert::AreEqual(g.content.bottom,wide.content.bottom);
        Assert::AreEqual(g.content.left,wide.content.left);
    }
    TEST_METHOD(RelocationOverridesClassicHandlingThroughoutHotkeyCycle) {
        SubtitlePreviewState state;
        for(int repeat=0;repeat<3;++repeat) {
            Assert::IsFalse(SubtitlePreviewOverridesClassicHandling(state.Current()));
            Assert::IsTrue(SubtitlePreviewOverridesClassicHandling(state.Cycle()));
            Assert::IsTrue(SubtitlePreviewOverridesClassicHandling(state.Cycle()));
            Assert::IsFalse(SubtitlePreviewOverridesClassicHandling(state.Cycle()));
        }
        state.Cycle();state.ResetForSourceChange();
        Assert::IsFalse(SubtitlePreviewOverridesClassicHandling(state.Current()));
    }
    TEST_METHOD(GlyphLinesExcludeTrailingSamplingCellAndKeepDetachedPunctuation) {
        for(int width:{640,1920,2560,3840}) {
            SubtitleBoxResult text;text.bounds={90,90,600,280};text.lineCount=2;
            text.lineBounds[0]={100,100,580,150};text.lineBounds[1]={120,200,550,250};
            const auto lines=SubtitleGlyphCaptureLines(text,width,width*9/16);
            const int step=SubtitleBoxDetector::SamplingStep(width,width*9/16);
            Assert::AreEqual(100-step-1,lines[0].left);
            Assert::AreEqual(150,lines[0].bottom);Assert::AreEqual(250,lines[1].bottom);
            Assert::AreEqual(582,lines[0].right);
        }
    }
    TEST_METHOD(NearBarBackingCoversGapWithoutEnlargingGlyphCapture) {
        const SubtitleBoxRect panel{190,270,450,310};
        const auto g=ComputeSubtitleCutPaste({200,280,440,303},640,360,45,315,5,0,&panel,20);
        Assert::IsTrue(g.valid);Assert::AreEqual(315,g.generatedCleanup.bottom);
        Assert::AreEqual(310,g.pictureCapture.bottom);Assert::AreEqual(303,g.content.bottom);
        const SubtitleBoxRect upper{190,50,450,90};
        const auto top=ComputeSubtitleCutPaste({200,55,440,85},640,360,45,315,5,0,&upper,20);
        Assert::IsTrue(top.valid);Assert::AreEqual(45,top.generatedCleanup.top);
        Assert::AreEqual(50,top.pictureCapture.top);
    }
    TEST_METHOD(NearBarPlacementDoesNotPullGlyphsTowardEitherBar) {
        for(bool top:{false,true}) {
            const SubtitleBoxRect text=top?SubtitleBoxRect{200,55,440,75}:SubtitleBoxRect{200,280,440,300};
            const auto g=ComputeSubtitleCutPaste(text,640,360,45,315,SubtitleBoxPadding(5),0,&text,20);
            Assert::IsTrue(g.valid);
            Assert::AreEqual(g.source.top,g.destination.top);
            const auto fitted=FitSubtitleToVisiblePicture(g,{0,45,640,315},0);
            Assert::AreEqual(fitted.source.top,fitted.destination.top);
            Assert::AreEqual(top?45:315,top?fitted.destination.top:fitted.destination.bottom);
            Assert::AreEqual(text.top,g.content.top);
            Assert::AreEqual(text.bottom,g.content.bottom);
        }
        // Logged 4K near-bar caption used to be pulled down 21 source pixels.
        const SubtitleBoxRect text{1446,1970,2386,2050},panel{1410,1948,2418,2080};
        const auto g=ComputeSubtitleCutPaste(text,3840,2160,68,2092,{70,40,21},0,&panel,20);
        Assert::IsTrue(g.valid);
        Assert::AreEqual(0,g.destination.top-g.source.top);
        Assert::AreEqual(2092,g.destination.bottom);
    }
    TEST_METHOD(DisplayWidthCoversMeasuredBackingWithoutExpandingGlyphOwnership) {
        const SubtitleBoxRect text{200,295,400,330},panel{160,280,440,315};
        const auto g=ComputeSubtitleCutPaste(text,640,360,45,315,{5,5,5},0,&panel);
        Assert::IsTrue(g.valid);
        Assert::AreEqual(160,g.source.left);Assert::AreEqual(440,g.source.right);
        Assert::AreEqual(160,g.destination.left);Assert::AreEqual(440,g.destination.right);
        Assert::AreEqual(200,g.content.left);Assert::AreEqual(400,g.content.right);
    }
    TEST_METHOD(SameCueKeepsCleanupFootprintWhileCaptureUsesCurrentPanel) {
        auto p=Preview();auto r=Text();SubtitleCutPastePresentation state;
        r.sourcePanel={160,280,440,315};
        const auto initial=state.Consume(r,p,{5,5,5});
        r.sourcePanel={180,282,420,315};++p.current.identity.acceptedSequence;
        const auto narrower=state.Consume(r,p,{5,5,5});
        Assert::AreEqual(initial.destination.left,narrower.destination.left);
        Assert::AreEqual(initial.destination.right,narrower.destination.right);
        Assert::AreEqual(160,narrower.generatedCleanup.left);
        Assert::AreEqual(420,narrower.pictureCapture.right);
        Assert::AreEqual(initial.destination.top,narrower.destination.top);
        ++r.cue;++p.current.identity.acceptedSequence;
        const auto replacement=state.Consume(r,p,{5,5,5});
        Assert::AreEqual(180,replacement.destination.left);
        Assert::AreEqual(420,replacement.destination.right);
    }
    TEST_METHOD(NearBarPlacementSupportsEitherEdgeAndKeepsPhysicalBarBoundary) {
        for(bool top:{false,true}) {
            const SubtitleBoxRect text=top?SubtitleBoxRect{200,55,440,75}:SubtitleBoxRect{200,280,440,300};
            const auto moved=ComputeSubtitleCutPaste(text,640,360,45,315,SubtitleBoxPadding(10),0,&text,20);
            Assert::IsTrue(moved.valid);Assert::AreEqual(top,moved.fromTopBar);
            Assert::AreEqual(45,moved.pictureTop);Assert::AreEqual(315,moved.pictureBottom);
            Assert::IsFalse(ComputeSubtitleCutPaste(text,640,360,45,315,SubtitleBoxPadding(10),0,&text,0).valid);
        }
    }
    TEST_METHOD(SubtitlePreviewCycleAndResyncRestoreNormalConfiguration)
    {
        SubtitlePreviewState state;
        Assert::AreEqual(0,static_cast<int>(state.Current()));
        for(int repetition=0;repetition<2;++repetition) {
            Assert::AreEqual(3,static_cast<int>(state.Cycle()));
            Assert::AreEqual(2,static_cast<int>(state.Cycle()));
            Assert::AreEqual(0,static_cast<int>(state.Cycle()));
        }
        state.Cycle();state.ResetForSourceChange();
        Assert::AreEqual(0,static_cast<int>(state.Current()));
        Assert::AreEqual(3,static_cast<int>(state.Cycle()));
        state.Cycle();state.ResetForSourceChange();
        Assert::AreEqual(0,static_cast<int>(state.Current()));
    }
    TEST_METHOD(AllSubtitleModesKeepConfiguredMovieFraming) {
        Assert::IsFalse(SubtitlePreviewRequiresFullRaster(SubtitlePreviewMode::None));
        Assert::IsFalse(SubtitlePreviewRequiresFullRaster(SubtitlePreviewMode::BlackBackground));
        Assert::IsFalse(SubtitlePreviewRequiresFullRaster(SubtitlePreviewMode::GeneratedGrayBackground));
        Assert::IsFalse(SubtitlePreviewRequiresFullRaster(SubtitlePreviewMode::GreenBox));
    }
    TEST_METHOD(SubtitlePlacementFollowsChangingVisiblePictureWithoutChangingCapture) {
        const auto bottom=ComputeSubtitleCutPaste({200,295,400,330},640,360,45,315,10);
        for(const auto visible:{SubtitleBoxRect{0,45,640,315},SubtitleBoxRect{0,70,640,290}}) {
            const auto fitted=FitSubtitleToVisiblePicture(bottom,visible,5);
            Assert::IsTrue(fitted.valid);Assert::AreEqual(visible.bottom-5,fitted.destination.bottom);
            Assert::AreEqual(bottom.source.top,fitted.source.top);
            Assert::AreEqual(bottom.source.bottom,fitted.source.bottom);
            Assert::AreEqual(bottom.generatedCleanup.bottom,fitted.generatedCleanup.bottom);
        }
        const auto top=ComputeSubtitleCutPaste({200,20,400,60},640,360,45,315,10);
        const auto fitted=FitSubtitleToVisiblePicture(top,{0,70,640,290},5);
        Assert::IsTrue(fitted.valid);Assert::AreEqual(75,fitted.destination.top);
        Assert::IsFalse(FitSubtitleToVisiblePicture(bottom,{0,100,640,120},5).valid);
        Assert::IsFalse(FitSubtitleToVisiblePicture(bottom,{250,45,350,315}).valid);
    }
    TEST_METHOD(SubtitlePreviewRequiresControlShiftT)
    {
        for(bool control:{false,true}) for(bool shift:{false,true}) for(bool alt:{false,true}) {
            Assert::AreEqual(control && shift && !alt,IsSubtitlePreviewShortcut('T',control,shift,alt));
            Assert::IsFalse(IsSubtitlePreviewShortcut('R',control,shift,alt));
        }
    }

    TEST_METHOD(ConfiguredSubtitleShortcutReplacesDefaultAndSupportsDisable) {
        Assert::IsTrue(IsSubtitlePreviewShortcut('Y',true,false,true,'Y',true,false,true));
        Assert::IsFalse(IsSubtitlePreviewShortcut('T',true,true,false,'Y',true,false,true));
        Assert::IsFalse(IsSubtitlePreviewShortcut('Y',true,true,true,'Y',true,false,true));
        Assert::IsFalse(IsSubtitlePreviewShortcut('T',true,true,false,0));
    }
    TEST_METHOD(ContentChangeInvalidatesCacheEvenWhenPaddingClipsToSameSource) {
        auto p=Preview();auto r=Text();SubtitleCutPastePresentation state;
        r.bounds={2,295,638,330};
        const auto first=state.Consume(r,p);Assert::IsTrue(first.valid);
        r.bounds.left=4;r.bounds.right=636;
        const auto next=state.Consume(r,p);Assert::IsTrue(next.valid);
        Assert::AreEqual(first.source.left,next.source.left);
        Assert::AreEqual(first.source.right,next.source.right);
        Assert::AreEqual(4,next.content.left);Assert::AreEqual(636,next.content.right);
        Assert::AreEqual(295,next.content.top);Assert::AreEqual(330,next.content.bottom);
    }
    TEST_METHOD(IndependentPaddingAndInsetChangesInvalidateCachedPlacement) {
        auto p=Preview();auto r=Text();SubtitleCutPastePresentation state;
        const auto initial=state.Consume(r,p);Assert::IsTrue(initial.valid);
        const auto wider=state.Consume(r,p,SubtitleBoxPadding(80,40,21),0);
        Assert::AreEqual(120,wider.source.left);Assert::AreEqual(480,wider.source.right);
        Assert::AreEqual(initial.destination.top,wider.destination.top);
        const auto taller=state.Consume(r,p,SubtitleBoxPadding(80,60,21),0);
        Assert::AreEqual(wider.destination.top-20,taller.destination.top);
        const auto bottom=state.Consume(r,p,SubtitleBoxPadding(80,60,31),0);
        Assert::AreEqual(360,bottom.source.bottom);
        Assert::AreEqual(taller.source.bottom+9,bottom.source.bottom);
        const auto inset=state.Consume(r,p,SubtitleBoxPadding(80,60,31),10);
        Assert::AreEqual(bottom.destination.bottom-10,inset.destination.bottom);
        Assert::AreEqual(200,r.bounds.left);Assert::AreEqual(295,r.bounds.top);
    }
    TEST_METHOD(AsymmetricPaddingClampsWithoutOverflowAndRejectsNegativeComponents) {
        auto r=ExpandSubtitleBox({2,3,638,359},640,360,SubtitleBoxPadding(INT_MAX,INT_MAX,0));
        Assert::AreEqual(0,r.left);Assert::AreEqual(0,r.top);
        Assert::AreEqual(640,r.right);Assert::AreEqual(359,r.bottom);
        for (const auto padding : {SubtitleBoxPadding(-1,0,0),SubtitleBoxPadding(0,-1,0),SubtitleBoxPadding(0,0,-1)}) {
            Assert::IsFalse(ExpandSubtitleBox({20,30,100,80},640,360,padding).Valid());
            Assert::IsFalse(ComputeSubtitleCutPaste({200,295,400,330},640,360,45,315,padding).valid);
        }
    }
    TEST_METHOD(LegacyGeometryIsPreservedButIgnored) {
        for(const char* key:{"subtitle_box_padding_sides","subtitle_box_padding_top","subtitle_box_padding_bottom","subtitle_move_inset"}) {
            for(const char* value:{"0","30","60","500","-1","501","2.5","many"}) {
                char directory[MAX_PATH]{},path[MAX_PATH]{};
                Assert::IsTrue(GetTempPathA(MAX_PATH,directory)!=0);
                Assert::IsTrue(GetTempFileNameA(directory,"vpp",0,path)!=0);
                {std::ofstream file(path);file<<"[vprenderer]\n"<<key<<": "<<value<<"\n";}
                ConfigFile config;Assert::IsTrue(config.Load(path));DeleteFileA(path);
                RendererProfileConfig::Model model;std::string error,actual;
                const bool expected=std::string(value)=="0" || std::string(value)=="30" ||
                    std::string(value)=="60" || std::string(value)=="500";
                Assert::IsTrue(RendererProfileConfig::Read(config,model,error));
                Assert::IsTrue(model.profiles.at("display.base").settings.count(key)==0);
                if(expected) {
                    Assert::IsTrue(RendererConfigView(config).TryGetDisplayString(key,actual));
                    Assert::AreEqual(std::string(value),actual);
                }
            }
        }
    }
    TEST_METHOD(PlacementFreezesBarFringeButResetsForNewCueOrContext) {
        auto p=Preview();auto r=Text();SubtitleCutPastePresentation state;
        const auto first=state.Consume(r,p);Assert::IsTrue(first.valid);
        p.current.pictureBottom=316;++p.current.identity.acceptedSequence;
        const auto stable=state.Consume(r,p);
        Assert::AreEqual(first.destination.bottom,stable.destination.bottom);
        Assert::AreEqual(315,stable.pictureBottom);
        ++r.cue;const auto next=state.Consume(r,p);
        Assert::AreEqual(316,next.destination.bottom);Assert::AreEqual(316,next.pictureBottom);
        p.current.pictureBottom=315;++p.current.identity.viewportGeneration;
        Assert::AreEqual(315,state.Consume(r,p).destination.bottom);
        p.current.pictureBottom=316;++p.policyGeneration;
        Assert::AreEqual(316,state.Consume(r,p).destination.bottom);
        p.current.pictureBottom=315;++p.continuityGeneration;
        Assert::AreEqual(315,state.Consume(r,p).destination.bottom);
    }
    TEST_METHOD(PlacementNeverSurvivesLostCueOrFreshBarAuthority) {
        auto p=Preview();auto r=Text();SubtitleCutPastePresentation state;
        Assert::IsTrue(state.Consume(r,p).valid);
        p.current.barAuthority=false;Assert::IsFalse(state.Consume(r,p).valid);
        p.current.barAuthority=true;p.current.pictureBottom=316;
        Assert::AreEqual(316,state.Consume(r,p).destination.bottom);
        r.detected=false;Assert::IsFalse(state.Consume(r,p).valid);
        r.detected=true;p.current.pictureBottom=315;
        Assert::AreEqual(315,state.Consume(r,p).destination.bottom);
        p.current.discontinuity=true;p.current.pictureBottom=316;
        Assert::AreEqual(316,state.Consume(r,p).destination.bottom);
    }
    TEST_METHOD(DefaultPaddingIncludesWideBlackPanelAndDetachedPunctuation) {
        const auto r=ExpandSubtitleBox({200,295,400,330},640,360);
        Assert::AreEqual(140,r.left);Assert::AreEqual(255,r.top);
        Assert::AreEqual(460,r.right);Assert::AreEqual(351,r.bottom);
    }
    TEST_METHOD(PaddingStopsBeforeNearbyUnclaimedGlyphRows) {
        SubtitleInkSnapshot ink;ink.width=32;ink.height=40;ink.step=2;
        ink.sourceRows.resize(ink.height);
        for(int y=0;y<ink.height;++y)ink.sourceRows[static_cast<size_t>(y)]=y*ink.step;
        ink.rawInk.assign((static_cast<size_t>(ink.width)*ink.height+63)/64,0);
        for(int y=15;y<=20;++y)for(int x=10;x<=25;++x) {
            const size_t pixel=static_cast<size_t>(y)*ink.width+x;
            ink.rawInk[pixel/64]|=uint64_t{1}<<(pixel%64);
        }
        const SubtitleBoxRect detected{20,60,60,80};
        const auto safe=LimitSubtitlePaddingAtGlyphInk(detected,100,100,
            SubtitleBoxPadding(30,40,21),&ink);
        Assert::AreEqual(18,safe.top,
            L"top padding should stop after the neighboring text row, leaving a sampling-step gap");
        Assert::AreEqual(30,safe.sides);Assert::AreEqual(21,safe.bottom);
        const auto expanded=ExpandSubtitleBox(detected,100,100,safe);
        Assert::IsTrue(expanded.top>=42,
            L"the padded border must not overlap the neighboring glyph row ending at source row 40");

        const auto clear=LimitSubtitlePaddingAtGlyphInk(detected,100,100,
            SubtitleBoxPadding(30,40,21),nullptr);
        Assert::AreEqual(40,clear.top,
            L"configured padding remains unchanged when current ink provides no collision evidence");
    }
    TEST_METHOD(PaddingGuardKeepsItsSafeMarginAcrossBriefInkLoss) {
        auto p=Preview();auto r=Text();r.bounds={20,60,60,80};
        p.current.text=r;p.current.text.detected=true;
        auto ink=std::make_shared<SubtitleInkSnapshot>();
        ink->width=32;ink->height=40;ink->step=2;ink->sourceRows.resize(ink->height);
        for(int y=0;y<ink->height;++y)ink->sourceRows[static_cast<size_t>(y)]=y*ink->step;
        ink->rawInk.assign((static_cast<size_t>(ink->width)*ink->height+63)/64,0);
        for(int y=15;y<=20;++y)for(int x=10;x<=25;++x) {
            const size_t pixel=static_cast<size_t>(y)*ink->width+x;
            ink->rawInk[pixel/64]|=uint64_t{1}<<(pixel%64);
        }
        p.current.ink=ink;
        SubtitlePaddingGuard guard;const SubtitleBoxPadding requested(30,40,21);
        const auto acquired=guard.Consume(r,p,requested);
        Assert::AreEqual(18,acquired.top);

        r.detected=false;r.held=true;p.current.text.detected=false;p.current.ink.reset();
        p.current.barAuthority=false;
        const auto held=guard.Consume(r,p,requested);
        Assert::AreEqual(acquired.top,held.top,
            L"a short detector miss must not restore the full padding and flash over nearby glyphs");

        r.detected=true;r.held=false;++r.cue;
        const auto nextCue=guard.Consume(r,p,requested);
        Assert::AreEqual(requested.top,nextCue.top,
            L"a new cue starts with the configured margin and its own current-ink evidence");
    }
    TEST_METHOD(PaddingGuardUsesLookaheadOnceAndCannotShrinkDuringSameCue) {
        auto p=Preview();auto r=Text();r.bounds={20,60,60,80};r.lineCount=1;
        r.lineBounds[0]=r.bounds;r.lineSignatures[0].fill(80);p.current.text=r;
        auto ink=std::make_shared<SubtitleInkSnapshot>();
        ink->width=50;ink->height=50;ink->step=2;ink->sourceRows.resize(50);
        for(int y=0;y<50;++y)ink->sourceRows[y]=y*2;
        ink->rawInk.resize((2500+63)/64);
        p.current.ink=ink;
        auto nearby=std::make_shared<SubtitleInkSnapshot>(*ink);
        for(int x=10;x<25;++x) {const size_t bit=20*50+x;nearby->rawInk[bit/64]|=uint64_t{1}<<(bit%64);}
        p.followingCount=1;p.following[0]=p.current;
        ++p.following[0].identity.acceptedSequence;p.following[0].ink=nearby;
        SubtitlePaddingGuard guard;const SubtitleBoxPadding requested(30,40,21);
        const auto first=guard.Consume(r,p,requested);Assert::AreEqual(18,first.top);
        // Moving scenery gets closer after acquisition; the visible margin must not shrink.
        auto closer=std::make_shared<SubtitleInkSnapshot>(*ink);
        for(int x=10;x<25;++x) {const size_t bit=27*50+x;closer->rawInk[bit/64]|=uint64_t{1}<<(bit%64);}
        p.current.ink=closer;++p.current.identity.acceptedSequence;p.followingCount=0;
        Assert::AreEqual(first.top,guard.Consume(r,p,requested).top);
        p.current.ink=ink;++p.current.identity.acceptedSequence;
        Assert::AreEqual(first.top,guard.Consume(r,p,requested).top);
        ++r.cue;p.current.text=r;
        Assert::AreEqual(requested.top,guard.Consume(r,p,requested).top);
        // An unrelated upcoming subtitle cannot limit the new cue's margin.
        guard.Reset();p.followingCount=1;p.following[0]=p.current;
        ++p.following[0].identity.acceptedSequence;p.following[0].ink=closer;
        p.following[0].text.lineBounds[0]={80,60,120,80};
        Assert::AreEqual(requested.top,guard.Consume(r,p,requested).top);
        // Explicit setting changes recalculate immediately using current evidence.
        p.followingCount=0;p.current.ink=closer;
        Assert::AreEqual(4,guard.Consume(r,p,SubtitleBoxPadding(30,41,21)).top);
    }
    TEST_METHOD(PictureCaptureDoesNotBorrowGlyphEnvelopeOrDisplayPadding) {
        const SubtitleBoxRect glyphs{20,40,44,57},card{22,42,42,56},empty{};
        for(int padding:{0,12}) {
            const auto g=ComputeSubtitleCutPaste(glyphs,64,64,8,56,SubtitleBoxPadding(padding),0,&card);
            Assert::IsTrue(g.valid);Assert::AreEqual(22,g.pictureCapture.left);
            Assert::AreEqual(42,g.pictureCapture.top);Assert::AreEqual(42,g.pictureCapture.right);
            Assert::AreEqual(56,g.pictureCapture.bottom);
            Assert::AreEqual(card.left,g.generatedCleanup.left);
            Assert::AreEqual(card.top,g.generatedCleanup.top);
            Assert::AreEqual(card.right,g.generatedCleanup.right);
            Assert::AreEqual(card.bottom,g.generatedCleanup.bottom);
        }
        const auto noCard=ComputeSubtitleCutPaste(glyphs,64,64,8,56,0,0,&empty);
        Assert::IsFalse(noCard.pictureCapture.Valid());
        Assert::IsFalse(noCard.generatedCleanup.Valid(),
            L"glyph fringe crossing into picture cannot authorize cleanup without a measured card");
    }
    TEST_METHOD(PaddingClipsEveryRasterEdgeWithoutOverflow) {
        const auto r=ExpandSubtitleBox({2,3,638,359},640,360);
        Assert::AreEqual(0,r.left);Assert::AreEqual(0,r.top);
        Assert::AreEqual(640,r.right);Assert::AreEqual(360,r.bottom);
        const auto huge=ExpandSubtitleBox({1,1,639,359},640,360,INT_MAX);
        Assert::AreEqual(0,huge.left);Assert::AreEqual(640,huge.right);
        Assert::AreEqual(0,huge.top);Assert::AreEqual(360,huge.bottom);
        Assert::IsFalse(ExpandSubtitleBox({700,20,710,30},640,360).Valid());
    }
    TEST_METHOD(MovePreservesSizeAndReachesTheActivePictureBoundary) {
        const auto g=ComputeSubtitleCutPaste({200,295,400,330},640,360,45,315);
        Assert::IsTrue(g.valid);
        Assert::AreEqual(315,g.destination.bottom);Assert::AreEqual(219,g.destination.top);
        Assert::AreEqual(g.source.left,g.destination.left);
        Assert::AreEqual(g.source.right,g.destination.right);
        Assert::AreEqual(g.source.bottom-g.source.top,g.destination.bottom-g.destination.top);
    }
    TEST_METHOD(MeasuredSourceCardCleanupIsIndependentOfDisplayPadding) {
        const SubtitleBoxRect glyphs{200,295,400,330};
        const SubtitleBoxRect card{175,278,428,315};
        for(const int margin:{0,5,30}) {
            const auto g=ComputeSubtitleCutPaste(glyphs,640,360,45,315,
                SubtitleBoxPadding(margin),0,&card);
            Assert::IsTrue(g.valid);
            Assert::AreEqual(card.left,g.generatedCleanup.left);
            Assert::AreEqual(card.top,g.generatedCleanup.top);
            Assert::AreEqual(card.right,g.generatedCleanup.right);
            Assert::AreEqual(315,g.generatedCleanup.bottom);
            Assert::AreEqual(glyphs.left,g.content.left);
            Assert::AreEqual(glyphs.bottom,g.content.bottom);
        }
        const SubtitleBoxRect noCard{};
        const auto barOnly=ComputeSubtitleCutPaste({200,320,400,335},640,360,45,315,
            SubtitleBoxPadding(60),0,&noCard);
        Assert::IsTrue(barOnly.valid);
        Assert::IsFalse(barOnly.generatedCleanup.Valid(),
            L"display padding alone must not authorize erasing picture content");
    }
    TEST_METHOD(ConfirmedGlyphCorrectionCanExpandTheCleanupFootprint) {
        auto p=Preview();auto r=Text();SubtitleCutPastePresentation state;
        r.sourcePanel={180,275,420,315};
        const auto first=state.Consume(r,p,SubtitleBoxPadding(0));
        Assert::IsTrue(first.valid);
        r.sourcePanel={170,270,430,315};r.revised=true;
        const auto changed=state.Consume(r,p,SubtitleBoxPadding(0));
        Assert::AreEqual(170,changed.generatedCleanup.left);
        Assert::AreEqual(270,changed.generatedCleanup.top);
        Assert::AreEqual(430,changed.generatedCleanup.right);
        Assert::AreEqual(first.destination.top,changed.destination.top,
            L"refining the source card must not move the displayed glyphs");
        r.sourcePanel={};r.revised=false;
        const auto absent=state.Consume(r,p,SubtitleBoxPadding(0));
        Assert::AreEqual(170,absent.generatedCleanup.left,
            L"weaker card measurement cannot expose an accepted opaque backing again");
        Assert::IsFalse(absent.pictureCapture.Valid(),L"held cleanup must never grant stale extraction authority");
        ++r.cue;
        const auto replaced=state.Consume(r,p,SubtitleBoxPadding(0));
        Assert::IsFalse(replaced.generatedCleanup.Valid(),L"a new cue never inherits the previous footprint");
    }
    TEST_METHOD(WholeCuePlacementCleansBothOriginalPictureLineAndMovesBothLines) {
        // The upper subtitle line is already over the picture; the lower line
        // crosses into the letterbox and anchors the cue. Use their union as
        // the source so the generated panel cannot cover an un-moved upper line.
        const SubtitleBoxRect upper{150,280,490,300};
        const SubtitleBoxRect lower{212,320,390,335};
        const SubtitleBoxRect cue{150,280,490,335};
        const auto g=ComputeSubtitleCutPaste(cue,640,360,45,315,
            SubtitleBoxPadding(20,10,5));
        Assert::IsTrue(g.valid);
        Assert::IsTrue(g.content.left<=upper.left && g.content.top<=upper.top &&
            g.content.right>=upper.right && g.content.bottom>=upper.bottom);
        Assert::IsTrue(g.content.left<=lower.left && g.content.top<=lower.top &&
            g.content.right>=lower.right && g.content.bottom>=lower.bottom);
        Assert::IsTrue(g.generatedCleanup.left<=upper.left &&
            g.generatedCleanup.top<=upper.top && g.generatedCleanup.right>=upper.right &&
            g.generatedCleanup.bottom==315,
            L"generated cleanup must erase the original picture-side line but stop at the bar seam");
        const int verticalShift=g.destination.top-g.source.top;
        const auto movedUpper=MapSubtitleCutPastePixel(g,upper.left+20,
            upper.top+verticalShift);
        const auto movedLower=MapSubtitleCutPastePixel(g,lower.left+20,
            lower.top+verticalShift);
        Assert::AreEqual(upper.left+20,movedUpper.x);
        Assert::AreEqual(upper.top,movedUpper.y);
        Assert::AreEqual(lower.left+20,movedLower.x);
        Assert::AreEqual(lower.top,movedLower.y);
    }
    TEST_METHOD(DestinationWinsOverlapAndUncoveredSourceClears) {
        const auto g=ComputeSubtitleCutPaste({200,295,400,330},640,360,45,315);
        const auto overlap=MapSubtitleCutPastePixel(g,210,290);
        Assert::IsFalse(overlap.clear);Assert::AreEqual(210,overlap.x);Assert::AreEqual(326,overlap.y);
        const auto deeperOverlap=MapSubtitleCutPastePixel(g,210,300);
        Assert::IsFalse(deeperOverlap.clear);Assert::AreEqual(336,deeperOverlap.y);
        Assert::IsTrue(MapSubtitleCutPastePixel(g,210,330).clear);
        Assert::IsTrue(MapSubtitleCutPastePixel(g,210,350).clear);
        const auto outside=MapSubtitleCutPastePixel(g,210,351);
        Assert::IsFalse(outside.clear);Assert::AreEqual(351,outside.y);
        Assert::IsFalse(MapSubtitleCutPastePixel(g,g.source.right,300).clear);
    }
    TEST_METHOD(RejectsMissingBarInvalidPictureAndOppositeBarCue) {
        Assert::IsFalse(ComputeSubtitleCutPaste({200,295,400,330},640,360,0,360).valid);
        Assert::IsFalse(ComputeSubtitleCutPaste({200,200,400,230},640,360,45,315).valid);
        Assert::IsFalse(ComputeSubtitleCutPaste({200,20,400,340},640,360,45,315).valid);
        Assert::IsFalse(ComputeSubtitleCutPaste({200,295,400,330},640,360,315,45).valid);
        Assert::IsFalse(ComputeSubtitleCutPaste({200,295,400,330},640,360,-1,315).valid);
        Assert::IsFalse(ComputeSubtitleCutPaste({200,295,400,330},640,360,45,361).valid);
        Assert::IsFalse(ComputeSubtitleCutPaste({},640,360,45,315).valid);
        Assert::IsFalse(ComputeSubtitleCutPaste({200,295,400,330},0,360,45,315).valid);
    }
    TEST_METHOD(TopBarMovesEntirePaddedCueDownIntoPicture) {
        for(const auto bounds:{SubtitleBoxRect{200,15,400,35},SubtitleBoxRect{200,25,400,65}}) {
            const SubtitleBoxRect card{180,20,420,75};
            const auto g=ComputeSubtitleCutPaste(bounds,640,360,45,315,
                SubtitleBoxPadding(20,10,15),8,&card);
            Assert::IsTrue(g.valid);
            Assert::AreEqual(53,g.destination.top);
            Assert::AreEqual(g.source.bottom-g.source.top,g.destination.bottom-g.destination.top);
            Assert::IsTrue(g.destination.bottom<=315);
            Assert::AreEqual(45,g.generatedCleanup.top);
            Assert::AreEqual(75,g.generatedCleanup.bottom);
            const int shiftedY=bounds.top+g.destination.top-g.source.top;
            const auto mapped=MapSubtitleCutPastePixel(g,250,shiftedY);
            Assert::AreEqual(bounds.top,mapped.y);Assert::IsFalse(mapped.clear);
            Assert::IsTrue(MapSubtitleCutPastePixel(g,250,bounds.top).clear);
        }
        Assert::IsFalse(ComputeSubtitleCutPaste({200,0,400,100},640,360,45,105,40,5).valid);
    }
    TEST_METHOD(NearBarConfigurationValidatesSourcePixelRange) {
        for(const char* value:{"0","20","100","200","-1","201","2.5","many"}) {
            char directory[MAX_PATH]{},path[MAX_PATH]{};
            Assert::IsTrue(GetTempPathA(MAX_PATH,directory)!=0);
            Assert::IsTrue(GetTempFileNameA(directory,"vpp",0,path)!=0);
            {std::ofstream file(path);file<<"[vprenderer.subtitles]\nsubtitle_near_bar_px: "<<value<<"\n";}
            ConfigFile config;Assert::IsTrue(config.Load(path));DeleteFileA(path);
            RendererProfileConfig::Model model;std::string error,actual;
            const bool expected=std::string(value)=="0" || std::string(value)=="20" ||
                std::string(value)=="100" || std::string(value)=="200";
            Assert::AreEqual(expected,RendererProfileConfig::Read(config,model,error));
            if(expected) {
                Assert::IsTrue(config.TryGetString("vprenderer.subtitles","subtitle_near_bar_px",actual));
                Assert::AreEqual(std::string(value),actual);
            }
        }
    }
    TEST_METHOD(HoldConfigurationValidatesMillisecondsInSubtitleProfiles) {
        for(const char* value:{"0","250","500","1000","-1","1001","2.5","many"}) {
            char directory[MAX_PATH]{},path[MAX_PATH]{};
            Assert::IsTrue(GetTempPathA(MAX_PATH,directory)!=0);
            Assert::IsTrue(GetTempFileNameA(directory,"vpp",0,path)!=0);
            {std::ofstream file(path);file<<"[vprenderer.subtitles]\nsubtitle_hold_ms: "<<value<<"\n";}
            ConfigFile config;Assert::IsTrue(config.Load(path));DeleteFileA(path);
            RendererProfileConfig::Model model;std::string error,actual;
            const bool expected=std::string(value)=="0" || std::string(value)=="250" ||
                std::string(value)=="500" || std::string(value)=="1000";
            Assert::AreEqual(expected,RendererProfileConfig::Read(config,model,error));
            if(expected) {
                Assert::IsTrue(config.TryGetString("vprenderer.subtitles","subtitle_hold_ms",actual));
                Assert::AreEqual(std::string(value),actual);
            }
        }
    }
    TEST_METHOD(RejectsTooTallCueAndInvalidInsetsRatherThanClippingText) {
        Assert::IsFalse(ComputeSubtitleCutPaste({200,250,400,350},640,360,230,315).valid);
        Assert::IsFalse(ComputeSubtitleCutPaste({200,295,400,330},640,360,45,315,-1).valid);
        Assert::IsFalse(ComputeSubtitleCutPaste({200,295,400,330},640,360,45,315,10,-1).valid);
        Assert::IsFalse(ComputeSubtitleCutPaste({200,295,400,330},640,360,45,315,10,INT_MAX).valid);
        const auto original=MapSubtitleCutPastePixel({},210,320);
        Assert::IsFalse(original.clear);Assert::AreEqual(210,original.x);Assert::AreEqual(320,original.y);
    }
    TEST_METHOD(LayerBoundsFollowSelectedDisplayPlaneWithPhysicalFallback) {
        SubtitleCutPasteGeometry bottom;
        bottom.valid=true;bottom.destination={100,250,300,300};
        bottom.pictureTop=40;bottom.pictureBottom=280;bottom.extendToBar=true;bottom.fromTopBar=false;
        bottom.displayPictureLeft=0;bottom.displayPictureRight=640;
        bottom.displayPictureTop=40;bottom.displayPictureBottom=320;
        const auto selectedBottom=ComputeSubtitleLayerBounds(bottom,640,360);
        Assert::AreEqual(92,selectedBottom.x0);Assert::AreEqual(308,selectedBottom.x1);
        Assert::AreEqual(248,selectedBottom.y0);
        Assert::AreEqual(322,selectedBottom.y1,
            L"bottom layer includes the selected display plane even when it is over two pixels beyond source bounds");

        SubtitleCutPasteGeometry top=bottom;
        top.destination={100,60,300,110};top.pictureTop=80;top.pictureBottom=320;
        top.displayPictureTop=40;top.displayPictureBottom=320;top.fromTopBar=true;
        const auto selectedTop=ComputeSubtitleLayerBounds(top,640,360);
        Assert::AreEqual(92,selectedTop.x0);Assert::AreEqual(308,selectedTop.x1);
        Assert::AreEqual(38,selectedTop.y0,
            L"top layer mirrors selected-plane expansion beyond the measured source edge");
        Assert::AreEqual(112,selectedTop.y1);

        bottom.displayPictureLeft=bottom.displayPictureTop=0;
        bottom.displayPictureRight=bottom.displayPictureBottom=0;
        const auto physicalBottom=ComputeSubtitleLayerBounds(bottom,640,360);
        Assert::AreEqual(302,physicalBottom.y1,
            L"an absent selected display rectangle falls back to the physical source edge");
        top.displayPictureLeft=top.displayPictureTop=0;
        top.displayPictureRight=top.displayPictureBottom=0;
        const auto physicalTop=ComputeSubtitleLayerBounds(top,640,360);
        Assert::AreEqual(58,physicalTop.y0,
            L"top fallback uses the physical source edge when no display rectangle is available");
    }
    TEST_METHOD(GlyphLocalCleanupAndCaptureStayWithinFreshSupportOnBothBars) {
        const auto contains=[](const SubtitleBoxRect& outer,const SubtitleBoxRect& inner) {
            return outer.Valid() && inner.Valid() && inner.left>=outer.left && inner.top>=outer.top &&
                inner.right<=outer.right && inner.bottom<=outer.bottom;
        };
        const auto mirror=[](SubtitleBoxRect r) {
            return SubtitleBoxRect{r.left,360-r.bottom,r.right,360-r.top};
        };
        for(bool top:{false,true}) {
            auto p=Preview();p.current.nearBarDistance=20;
            auto text=Text();text.sourcePanel={150,265,450,340};
            if(top) {text.bounds=mirror(text.bounds);text.sourcePanel=mirror(text.sourcePanel);}
            SubtitleCutPastePresentation placement;
            const auto earlier=placement.Consume(text,p,SubtitleBoxPadding(5));
            Assert::IsTrue(earlier.valid && earlier.generatedCleanup.Valid(),
                L"establish a broad prior card before fresh local proof");

            const SubtitleBoxRect local=top?SubtitleBoxRect{180,50,420,70}:
                SubtitleBoxRect{180,290,420,310};
            text.bounds=top?SubtitleBoxRect{210,55,390,65}:
                SubtitleBoxRect{210,295,390,305};
            text.lineCount=1;text.lineBounds[0]=text.bounds;
            text.sourcePanel=top?SubtitleBoxRect{150,20,450,95}:
                SubtitleBoxRect{150,265,450,340};
            text.capturePanel=text.sourcePanel;text.capturePanelMeasured=true;
            text.nearBarEligibilityMeasured=true;text.nearBarEligible=true;
            p.current.text.detected=true;p.current.glyphLocalVerifiedBounds=local;
            p.current.glyphLocalTop=top;p.current.glyphLocalBottom=!top;
            const auto fresh=placement.Consume(text,p,SubtitleBoxPadding(5));
            Assert::IsTrue(fresh.valid,L"fresh local glyphs should remain presentable");
            Assert::IsTrue(contains(local,fresh.content),L"glyph capture must fit current support");
            Assert::IsTrue(contains(local,fresh.pictureCapture),L"picture capture must fit current support");
            Assert::IsTrue(contains(local,fresh.generatedCleanup),L"cleanup cannot extend to the retained bar edge or old card");
            Assert::IsTrue(contains(local,fresh.layoutCoverage),L"reduced layout cannot reuse pre-clamp card coverage");
            Assert::IsTrue(fresh.generatedCleanup.left>earlier.generatedCleanup.left &&
                fresh.generatedCleanup.right<earlier.generatedCleanup.right,
                L"fresh local support must not borrow the previous broad card");
        }
    }
    TEST_METHOD(GlyphLocalCleanupCapSurvivesPhysicalEdgeReconciliation) {
        for(bool top:{false,true}) {
            const SubtitleBoxRect glyphs=top?SubtitleBoxRect{200,55,400,65}:
                SubtitleBoxRect{200,295,400,305};
            const SubtitleBoxRect local=top?SubtitleBoxRect{180,45,420,70}:
                SubtitleBoxRect{180,290,420,315};
            auto geometry=ComputeSubtitleCutPaste(glyphs,640,360,45,315,
                SubtitleBoxPadding(5),0,&local,20,&local,true);
            Assert::IsTrue(geometry.valid && geometry.generatedCleanup.Valid());
            geometry.cleanupLimit=local;
            LimitSubtitleCleanupToLocalProof(geometry);
            const SubtitleBoxRect visible=top?SubtitleBoxRect{0,43,640,315}:
                SubtitleBoxRect{0,45,640,317};
            const auto fitted=FitSubtitleToVisiblePicture(geometry,visible);
            Assert::IsTrue(fitted.valid);
            Assert::AreEqual(local.top,fitted.generatedCleanup.top);
            Assert::AreEqual(local.bottom,fitted.generatedCleanup.bottom);
            Assert::AreEqual(local.top,fitted.layoutCoverage.top);
            Assert::AreEqual(local.bottom,fitted.layoutCoverage.bottom);
            Assert::AreEqual(local.top,fitted.pictureCapture.top);
            Assert::AreEqual(local.bottom,fitted.pictureCapture.bottom);
            Assert::IsTrue(fitted.generatedCleanup.top>=local.top &&
                fitted.generatedCleanup.bottom<=local.bottom,
                L"physical edge reconciliation cannot extend erasure beyond local proof");
        }
    }
    TEST_METHOD(ProofModeTransitionsKeepSameGlyphStableAndRefreshEachCueCapture) {
        const auto sameRect=[](const SubtitleBoxRect& a,const SubtitleBoxRect& b) {
            return a.left==b.left && a.top==b.top && a.right==b.right && a.bottom==b.bottom;
        };
        for(bool top:{false,true}) {
            auto p=Preview();auto text=Text();
            if(top)text.bounds=MirrorSubtitleRect(text.bounds);
            text.lineCount=1;text.lineBounds[0]=text.bounds;text.lineSignatures[0].fill(0x41);
            text.signature.fill(0x41);text.anchorSignature.fill(0x41);
            text.nearBarEligibilityMeasured=true;text.nearBarEligible=true;
            const SubtitleBoxRect panel=top?SubtitleBoxRect{170,45,430,85}:SubtitleBoxRect{170,275,430,315};
            const SubtitleBoxRect capture=top?SubtitleBoxRect{180,45,420,78}:SubtitleBoxRect{180,282,420,315};
            const SubtitleBoxRect local=top?SubtitleBoxRect{185,20,415,80}:SubtitleBoxRect{185,280,415,340};
            text.sourcePanel=panel;text.capturePanel=capture;text.capturePanelMeasured=true;
            SubtitleCutPastePresentation presentation;SubtitleLayoutAnchor anchor;
            const SubtitleBoxPadding padding{10,12,8};
            auto compose=[&]() {
                auto g=presentation.Consume(text,p,padding,0);
                Assert::IsTrue(g.valid,(L"current proof mode invalid top="+std::to_wstring(top)+
                    L" sequence="+std::to_wstring(p.current.identity.acceptedSequence)).c_str());
                const SubtitleBoxRect visible=top?SubtitleBoxRect{0,p.current.sharedPicture.bounds.top,640,315}:
                    SubtitleBoxRect{0,45,640,p.current.sharedPicture.bounds.bottom};
                g=FitSubtitleToVisiblePicture(g,visible,0);
                g=ApplySubtitleTextReduction(g,25,padding,true,false);
                return anchor.Consume(g,text,p,padding,0,false);
            };
            ConfigureProofFrame(p,text,top,false,1,{},top?45:315,top?43:317);
            const auto physical=compose();Assert::IsTrue(physical.generatedCleanup.Valid());
            const auto selectedPlane=top?physical.pictureTop:physical.pictureBottom;
            const float transformX=physical.glyphTranslateX,transformY=physical.glyphTranslateY;

            text.sourcePanel=panel;text.capturePanel=capture;text.capturePanelMeasured=false;
            ConfigureProofFrame(p,text,top,true,2,local,top?43:317,top?43:317);
            const auto localFrame=compose();
            Assert::AreEqual(selectedPlane,top?localFrame.pictureTop:localFrame.pictureBottom);
            Assert::AreEqual(top?0:45,p.current.barEvidence.top);
            Assert::AreEqual(top?315:360,p.current.barEvidence.bottom);
            Assert::IsFalse(p.current.independentBarAnalysis);
            Assert::IsFalse(p.current.subtitleArProof.accepted);
            Assert::IsTrue(sameRect(physical.destination,localFrame.destination),
                L"full/local proof changes must not move the unchanged glyphs");
            Assert::AreEqual(transformX,localFrame.glyphTranslateX);
            Assert::AreEqual(transformY,localFrame.glyphTranslateY);
            Assert::IsFalse(sameRect(physical.generatedCleanup,localFrame.generatedCleanup),
                L"cleanup follows current local support rather than the old complete card");
            Assert::IsTrue(localFrame.generatedCleanup.left>=local.left &&
                localFrame.generatedCleanup.right<=local.right &&
                localFrame.generatedCleanup.top>=local.top && localFrame.generatedCleanup.bottom<=local.bottom);
            Assert::IsTrue(localFrame.pictureCapture.left>=local.left &&
                localFrame.pictureCapture.right<=local.right &&
                localFrame.pictureCapture.top>=local.top && localFrame.pictureCapture.bottom<=local.bottom);

            const SubtitleBoxRect recovered=top?SubtitleBoxRect{50,43,590,85}:SubtitleBoxRect{50,275,590,317};
            text.sourcePanel=recovered;text.capturePanel=recovered;text.capturePanelMeasured=true;
            ConfigureProofFrame(p,text,top,false,3,{},top?45:315,top?43:317);
            const auto physicalAgain=compose();
            Assert::IsTrue(physicalAgain.generatedCleanup.left>=170 && physicalAgain.generatedCleanup.right<=430,
                L"same-glyph full recovery cleanup is limited to current support intersected with prior full card");
            Assert::IsTrue(physicalAgain.pictureCapture.left>=recovered.left && physicalAgain.pictureCapture.right<=recovered.right,
                L"recovered picture capture remains current even when cleanup is capped");
            Assert::IsTrue(physicalAgain.pictureCapture.left>=170 && physicalAgain.pictureCapture.right<=430,
                L"current capture is restricted to current support intersected with the retained safe footprint");

            ++text.cue;text.capturePanelMeasured=true;text.capturePanel=capture;
            text.sourcePanel=panel;
            ConfigureProofFrame(p,text,top,false,4,{},top?45:315,top?43:317);
            const auto cueIdChurn=compose();
            Assert::IsTrue(sameRect(localFrame.destination,cueIdChurn.destination),
                L"cue-id churn with identical glyph signature retains placement");
            Assert::AreEqual(localFrame.glyphTranslateX,cueIdChurn.glyphTranslateX);
            Assert::AreEqual(localFrame.glyphTranslateY,cueIdChurn.glyphTranslateY);

            ++text.cue;text.bounds=top?MirrorSubtitleRect({250,295,300,330}):SubtitleBoxRect{250,295,300,330};
            text.lineBounds[0]=text.bounds;text.lineSignatures[0].fill(0x59);
            text.signature.fill(0x59);text.anchorSignature.fill(0x59);
            text.capturePanelMeasured=false;text.capturePanel=capture;
            const SubtitleBoxRect youLocal=top?SubtitleBoxRect{232,20,318,75}:SubtitleBoxRect{232,285,318,340};
            ConfigureProofFrame(p,text,top,true,5,youLocal,top?43:317,top?43:317);
            const auto newCue=compose();
            Assert::IsTrue(newCue.destination.right-newCue.destination.left<
                cueIdChurn.destination.right-cueIdChurn.destination.left,
                L"a true glyph change gets its own output box");
            Assert::IsTrue(newCue.glyphTranslateX!=cueIdChurn.glyphTranslateX ||
                newCue.destination.left!=cueIdChurn.destination.left,
                L"a changed cue must not inherit the prior glyph pivot");
            Assert::IsTrue(newCue.pictureCapture.left>=youLocal.left &&
                newCue.pictureCapture.right<=youLocal.right &&
                newCue.generatedCleanup.left>=youLocal.left &&
                newCue.generatedCleanup.right<=youLocal.right &&
                newCue.generatedCleanup.top>=youLocal.top && newCue.generatedCleanup.bottom<=youLocal.bottom);

            const SubtitleBoxRect freshRecovery=top?SubtitleBoxRect{238,45,312,72}:SubtitleBoxRect{238,293,312,315};
            text.sourcePanel=freshRecovery;text.capturePanel=freshRecovery;text.capturePanelMeasured=true;
            ConfigureProofFrame(p,text,top,false,6,{},top?43:317,top?43:317);
            const auto newCueFull=compose();
            Assert::AreEqual(selectedPlane,top?newCueFull.pictureTop:newCueFull.pictureBottom);
            Assert::AreEqual(freshRecovery.left,newCueFull.generatedCleanup.left,
                L"a genuinely new glyph signature does not inherit the previous cue cleanup cap");
            ConfigureProofFrame(p,text,top,false,7,{},top?45:315,top?43:317);
            const auto jittered=compose();
            Assert::IsTrue(sameRect(newCueFull.destination,jittered.destination),
                L"physical measurement jitter does not alter stable selected AR geometry");
            text.sourcePanel=text.capturePanel=top?SubtitleBoxRect{238,39,312,72}:
                SubtitleBoxRect{238,293,312,321};
            text.capturePanelMeasured=true;
            ConfigureProofFrame(p,text,top,false,8,{},top?39:321,top?39:321);
            const auto moved=compose();
            Assert::AreEqual(top?39:321,top?moved.pictureTop:moved.pictureBottom);
            Assert::IsTrue(moved.generatedCleanup.Valid() &&
                moved.generatedCleanup.left<=text.sourcePanel.left && moved.generatedCleanup.right>=text.sourcePanel.right &&
                moved.generatedCleanup.top<=text.sourcePanel.top && moved.generatedCleanup.bottom>=text.sourcePanel.bottom,
                L"fresh physical proof reacquires its current cleanup panel after a real plane change");
            const bool destinationStillFits=moved.destination.top>=moved.pictureTop &&
                moved.destination.bottom<=moved.pictureBottom;
            if(destinationStillFits)
                Assert::IsTrue(sameRect(moved.destination,jittered.destination),
                    L"a small selected-plane move keeps stable output placement while it still fits");
            else
                Assert::IsTrue(moved.destination.top!=jittered.destination.top ||
                    moved.destination.bottom!=jittered.destination.bottom,
                    L"a selected-plane move redocks only when stable placement no longer fits");
            text.sourcePanel=text.capturePanel=freshRecovery;
            text.capturePanelMeasured=true;
            ConfigureProofFrame(p,text,top,false,9,{},top?45:315,top?37:323);
            const auto farPhysical=compose();
            ConfigureProofFrame(p,text,top,true,10,top?SubtitleBoxRect{185,20,415,80}:
                SubtitleBoxRect{185,280,415,340},top?37:323,top?37:323);
            const auto farLocal=compose();
            Assert::AreEqual(top?37:323,top?farLocal.pictureTop:farLocal.pictureBottom);
            Assert::IsTrue(sameRect(farPhysical.destination,farLocal.destination),
                L"full-to-local proof preserves the selected plane even when physical measurement differs by eight rows");
        }
    }
    TEST_METHOD(DisplayPaddingAndContextResetStaySeparateFromCurrentCleanup) {
        const auto sameRect=[](const SubtitleBoxRect& a,const SubtitleBoxRect& b) {
            return a.left==b.left && a.top==b.top && a.right==b.right && a.bottom==b.bottom;
        };
        for(bool top:{false,true}) {
            auto p=Preview();auto text=Text();
            if(top)text.bounds=MirrorSubtitleRect(text.bounds);
            text.lineCount=1;text.lineBounds[0]=text.bounds;text.lineSignatures[0].fill(0x31);
            text.signature.fill(0x31);text.anchorSignature.fill(0x31);
            text.nearBarEligibilityMeasured=true;text.nearBarEligible=true;text.capturePanelMeasured=false;
            const SubtitleBoxRect compact=top?SubtitleBoxRect{185,20,415,80}:SubtitleBoxRect{185,280,415,340};
            SubtitleCutPastePresentation presentation;SubtitleLayoutAnchor anchor;
            auto compose=[&](const SubtitleBoxPadding& padding) {
                auto g=presentation.Consume(text,p,padding,0);Assert::IsTrue(g.valid);
                const SubtitleBoxRect visible=top?SubtitleBoxRect{0,p.current.sharedPicture.bounds.top,640,315}:
                    SubtitleBoxRect{0,45,640,p.current.sharedPicture.bounds.bottom};
                g=FitSubtitleToVisiblePicture(g,visible,0);
                g=ApplySubtitleTextReduction(g,20,padding,true,false);
                return anchor.Consume(g,text,p,padding,0,false);
            };
            ConfigureProofFrame(p,text,top,true,1,compact);
            const SubtitleBoxPadding base{5,6,4};
            const auto first=compose(base);
            const SubtitleBoxRect expanded=top?SubtitleBoxRect{170,15,430,85}:SubtitleBoxRect{170,275,430,345};
            ConfigureProofFrame(p,text,top,true,2,expanded);
            const auto backingGrowth=compose(base);
            Assert::IsTrue(sameRect(first.destination,backingGrowth.destination),
                L"cleanup growth cannot resize or move the output box");
            Assert::AreEqual(first.glyphTranslateX,backingGrowth.glyphTranslateX);
            Assert::AreEqual(first.glyphTranslateY,backingGrowth.glyphTranslateY);
            Assert::IsFalse(sameRect(first.generatedCleanup,backingGrowth.generatedCleanup));
            const SubtitleBoxPadding larger{18,16,12};
            const auto padded=compose(larger);
            Assert::IsTrue(padded.destination.right-padded.destination.left>
                backingGrowth.destination.right-backingGrowth.destination.left ||
                padded.destination.bottom-padded.destination.top>
                backingGrowth.destination.bottom-backingGrowth.destination.top,
                L"display padding changes the output envelope independently");
            Assert::IsTrue(sameRect(backingGrowth.generatedCleanup,padded.generatedCleanup));
            Assert::IsTrue(sameRect(backingGrowth.pictureCapture,padded.pictureCapture));

            ++p.policyGeneration;++p.continuityGeneration;
            p.current.policyGeneration=p.policyGeneration;p.current.continuityGeneration=p.continuityGeneration;
            p.current.pictureTop=top?60:45;p.current.pictureBottom=top?315:300;
            p.current.sharedPicture.bounds={0,p.current.pictureTop,640,p.current.pictureBottom,640,360};
            ++p.current.identity.acceptedSequence;
            p.current.sharedPicture.identity=p.current.identity;
            const auto reset=compose(larger);
            Assert::IsTrue(reset.valid);
            Assert::AreEqual(top?60:300,top?reset.pictureTop:reset.pictureBottom);
            Assert::IsTrue(reset.glyphTranslateY!=padded.glyphTranslateY ||
                !sameRect(reset.destination,padded.destination),
                L"context and selected-plane changes discard the old anchor");
        }
    }
    TEST_METHOD(GlyphLocalRejectsAcceptedOldGlyphsOutsideCurrentSupport) {
        for(bool top:{false,true}) {
            auto p=Preview();p.current.nearBarDistance=20;
            p.current.glyphLocalVerifiedBounds=top?SubtitleBoxRect{180,50,420,70}:
                SubtitleBoxRect{180,290,420,310};
            p.current.glyphLocalTop=top;p.current.glyphLocalBottom=!top;
            p.current.text.detected=true;
            auto text=Text();text.bounds=top?SubtitleBoxRect{200,20,400,40}:
                SubtitleBoxRect{200,320,400,340};
            text.lineCount=1;text.lineBounds[0]=text.bounds;
            text.nearBarEligibilityMeasured=true;text.nearBarEligible=true;
            SubtitleCutPastePresentation placement;
            const auto stale=placement.Consume(text,p,SubtitleBoxPadding(5));
            Assert::IsFalse(stale.valid,L"a prior accepted cue cannot project glyphs outside current local proof");
        }
    }
    TEST_METHOD(SharedNativeGeometryWithoutCurrentGlyphSupportCannotComposeHeldTemplate) {
        auto preview=Preview();
        preview.current.barAuthority=false;preview.current.barTrackingAuthority=false;
        preview.current.barEvidence={};
        preview.current.pictureTop=45;preview.current.pictureBottom=315;
        preview.current.sharedPicture.required=true;
        preview.current.sharedPicture.identity=preview.current.identity;
        preview.current.sharedPicture.bounds={0,45,640,315,640,360};
        preview.current.sharedNativeGeometry=true;
        preview.current.text.detected=false;
        preview.current.ink=std::make_shared<SubtitleInkSnapshot>(); // stale raw worker payload
        preview.current.glyphLocalVerifiedBounds={180,290,420,330};
        preview.current.glyphLocalBottom=true;
        preview.current.glyphSupportIdentity=preview.current.identity;
        preview.current.glyphSupportPolicy=preview.policyGeneration;
        preview.current.glyphSupportContinuity=preview.continuityGeneration;
        preview.current.glyphSupportTop=45;preview.current.glyphSupportBottom=315;
        Assert::IsFalse(SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(preview.current));

        auto stale=Text();stale.held=true;
        SubtitleCutPastePresentation compositor;
        const auto geometry=compositor.Consume(stale,preview);
        Assert::IsFalse(geometry.valid,
            L"a cached template and its old ink cannot satisfy this source's missing current-glyph proof");
        Assert::IsTrue(SubtitleBoxLookahead::HasSharedNativeGeometry(preview.current),
            L"the negative glyph result retains the shared AR rectangle");
    }
    TEST_METHOD(GeneratedBackingAndLateCleanupShareFrozenFootprint) {
        const auto sameRect=[](const SubtitleBoxRect& a,const SubtitleBoxRect& b) {
            return a.left==b.left && a.top==b.top && a.right==b.right && a.bottom==b.bottom;
        };
        const auto contains=[](const SubtitleBoxRect& outer,const SubtitleBoxRect& inner) {
            return outer.Valid() && inner.Valid() && outer.left<=inner.left && outer.top<=inner.top &&
                outer.right>=inner.right && outer.bottom>=inner.bottom;
        };
        const auto intersection=[](const SubtitleBoxRect& a,const SubtitleBoxRect& b) {
            SubtitleBoxRect r{(std::max)(a.left,b.left),(std::max)(a.top,b.top),
                (std::min)(a.right,b.right),(std::min)(a.bottom,b.bottom)};
            return r.Valid()?r:SubtitleBoxRect{};
        };
        for(bool top:{false,true}) {
            SubtitleCutPasteGeometry base{};base.valid=true;
            base.acceptedMovie={0,16,64,48};base.placementLimits={12,16,52,48};
            base.pictureTop=16;base.pictureBottom=48;
            base.displayPictureLeft=0;base.displayPictureRight=64;
            base.displayPictureTop=16;base.displayPictureBottom=48;
            base.destination=top?SubtitleBoxRect{20,24,44,48}:SubtitleBoxRect{20,16,44,40};
            base.fromTopBar=top;base.roundedCorners=true;base.extendToBar=false;
            const SubtitleBoxRect originalCard=top?SubtitleBoxRect{14,30,50,46}:SubtitleBoxRect{14,18,50,34};
            base.source=base.pictureCapture=originalCard;
            base.content=top?SubtitleBoxRect{22,33,42,41}:SubtitleBoxRect{22,23,42,31};
            base.glyphLines[0]=base.layoutContent=base.content;
            base.layoutCoverage=base.generatedCleanup=originalCard;
            const auto initialDestination=base.destination;
            base=CoverMeasuredSubtitleBacking(base);
            const auto frozenDestination=base.destination;
            const auto backing=SubtitleGeneratedBackingBounds(base);
            Assert::IsTrue(!sameRect(initialDestination,frozenDestination),
                L"first acquisition enlarges the generated backing to cover the original measured card");
            Assert::IsTrue(contains(backing,originalCard),L"the generated backing covers the original larger source card");
            Assert::IsTrue(originalCard.right-originalCard.left>base.content.right-base.content.left &&
                originalCard.bottom-originalCard.top>base.content.bottom-base.content.top,
                L"the fixture keeps the accepted card larger than the glyph envelope");

            SubtitleCutPasteGeometry acquired=base;
            acquired.generatedCleanup=originalCard;
            acquired.generatedCleanupExclusion=originalCard;
            ConstrainSubtitleCleanupToBacking(acquired);
            Assert::IsTrue(contains(backing,acquired.generatedCleanup));
            Assert::IsTrue(sameRect(originalCard,acquired.generatedCleanup),
                L"fresh cleanup retains the exact accepted original-card footprint");

            for(float scale:{1.0f,0.5f,0.25f}) {
                auto g=acquired;g.glyphScale=scale;g.centeredGlyphMapping=true;
                g.glyphTranslateX=(g.destination.left+g.destination.right)*0.5f-
                    scale*(g.content.left+g.content.right)*0.5f;
                g.glyphTranslateY=(g.destination.top+g.destination.bottom)*0.5f-
                    scale*(g.content.top+g.content.bottom)*0.5f;
                Assert::IsTrue(sameRect(frozenDestination,g.destination),
                    L"same-cue text reduction never resizes the fixed output box");
                Assert::IsTrue(sameRect(backing,SubtitleGeneratedBackingBounds(g)));
                Assert::IsTrue(sameRect(originalCard,g.generatedCleanup),
                    L"glyph scaling leaves the source backing and cleanup unchanged");

                // A later broad padding estimate is current cleanup evidence,
                // but cannot enlarge this cue's already acquired backing.
                const SubtitleBoxRect estimate=top?SubtitleBoxRect{8,18,56,48}:
                    SubtitleBoxRect{8,16,56,46};
                g.generatedCleanup=estimate;g.generatedCleanupExclusion=estimate;
                Assert::IsTrue(ConstrainSubtitleCleanupToBacking(g),
                    L"late cleanup is clipped to the fixed generated backing");
                const auto bounded=intersection(intersection(estimate,backing),base.placementLimits);
                Assert::IsTrue(sameRect(bounded,g.generatedCleanup));
                Assert::IsTrue(contains(backing,g.generatedCleanup));
                Assert::IsTrue(contains(backing,g.generatedCleanupExclusion));
                Assert::AreEqual(0u,g.generatedCleanupRowCount);

                // Row-contour case: common cleanup must exactly span the row
                // range, as required by the production binding validator.
                auto contour=acquired;
                const int firstRow=originalCard.top+1;
                contour.generatedCleanup={8,firstRow,56,firstRow+2};
                contour.generatedCleanupExclusion=estimate;
                contour.generatedCleanupRows[0]={8,firstRow,56,firstRow+1};
                contour.generatedCleanupRows[1]={8,firstRow+1,56,firstRow+2};
                contour.generatedCleanupRowCount=2;
                Assert::IsTrue(ConstrainSubtitleCleanupToBacking(contour));
                Assert::AreEqual(2u,contour.generatedCleanupRowCount);
                Assert::AreEqual(firstRow,contour.generatedCleanup.top);
                Assert::AreEqual(firstRow+2,contour.generatedCleanup.bottom);
                Assert::IsTrue(contains(backing,contour.generatedCleanupExclusion));
                for(unsigned row=0;row<contour.generatedCleanupRowCount;++row) {
                    Assert::IsTrue(contains(backing,contour.generatedCleanupRows[row]));
                    Assert::IsTrue(contour.generatedCleanupRows[row].left>=contour.generatedCleanup.left &&
                        contour.generatedCleanupRows[row].right<=contour.generatedCleanup.right);
                }
                Assert::IsTrue(sameRect(frozenDestination,g.destination));
                Assert::IsTrue(sameRect(base.pictureCapture,g.pictureCapture),
                    L"late padding and cleanup do not grant new source capture authority");
                Assert::IsTrue(sameRect(base.acceptedMovie,g.acceptedMovie),
                    L"the measured movie rectangle remains independent of backing cleanup");
            }
        }
    }
};
namespace {
// Opt-in package validation. Each fixture still owns its device, hook,
// renderer and pixels. Only libplacebo program bytes live across devices.
struct SubtitleProgramTestCache {
    VpShaderCache::StartupObjects snapshot;
    pl_cache cache=nullptr;
    bool enabled=false;
    void Start() {
        char flag[2]{};
        enabled=GetEnvironmentVariableA("VP_TEST_PACKAGED_PROGRAMS",flag,2)==1 && flag[0]=='1';
        if(!enabled)return;
        pl_cache_params params{};
        VpShaderCache::Configure(params);
        params.priv=&snapshot;
        params.get=[](void* self,uint64_t key) {
            return static_cast<VpShaderCache::StartupObjects*>(self)->Lookup(key);
        };
        cache=pl_cache_create(&params);
        Assert::IsTrue(cache!=nullptr);
        const auto status=VpProgramBundle::Install(cache,snapshot,VpDigest::Sha256Hex);
        Logger::WriteMessage((std::string("Subtitle program bundle: ")+status).c_str());
        Assert::IsTrue(std::strcmp(status,"ready")==0,L"Required shader package failed runtime or program validation");
    }
    void Stop() {
        const auto hits=snapshot.ProgramHits();
        if(cache)pl_cache_destroy(&cache);
        snapshot.Clear();
        if(enabled) {
            Logger::WriteMessage(("Subtitle program hits="+std::to_string(hits)).c_str());
            Assert::IsTrue(hits>0,L"Expected a shipped program hit during the shader suite");
        }
    }
};
SubtitleProgramTestCache subtitlePrograms;

struct SubtitleShaderGpuFixture {
    SubtitlePreparationRenderer preparation;
    pl_d3d11 device=nullptr;
    pl_renderer renderer=nullptr;
    const pl_hook* hook=nullptr;
    pl_tex inputTexture=nullptr,chromaTexture=nullptr,allTexture=nullptr,cleanTexture=nullptr,layerTexture=nullptr;
    pl_tex allOutput=nullptr,splitOutput=nullptr;
    pl_frame input{};
    SubtitleShaderGpuFixture(pl_color_transfer transfer=PL_COLOR_TRC_LINEAR,int yuvFormat=0,bool software=false) {
        pl_d3d11_params d{};d.allow_software=true;d.force_software=software;
        device=pl_d3d11_create(nullptr,&d);
        Assert::IsTrue(device!=nullptr,L"Subtitle shader D3D11 fixture unavailable");
        if(subtitlePrograms.cache)pl_gpu_set_cache(device->gpu,subtitlePrograms.cache);
        renderer=pl_renderer_create(nullptr,device->gpu);
        Assert::IsTrue(renderer!=nullptr);
        hook=CreateSubtitleCutPasteHook(device->gpu);
        Assert::IsTrue(hook!=nullptr,L"Subtitle shader could not be parsed");
        pl_tex_params p{};p.w=p.h=64;p.format=pl_find_named_fmt(device->gpu,"rgba8");
        Assert::IsTrue(p.format!=nullptr);
        p.sampleable=true;p.renderable=true;p.blit_src=true;p.blit_dst=true;
        p.host_readable=true;p.host_writable=true;
        inputTexture=pl_tex_create(device->gpu,&p);
        Assert::IsTrue(inputTexture!=nullptr);
        p.format=pl_find_fmt(device->gpu,PL_FMT_FLOAT,4,16,0,
            static_cast<pl_fmt_caps>(PL_FMT_CAP_RENDERABLE|PL_FMT_CAP_BLENDABLE));
        Assert::IsTrue(p.format!=nullptr,L"Linear float target format unavailable");
        p.sampleable=false;p.blit_src=false;p.blit_dst=false;p.host_writable=false;
        allOutput=pl_tex_create(device->gpu,&p);
        splitOutput=pl_tex_create(device->gpu,&p);
        Assert::IsTrue(allOutput&&splitOutput);
        input.num_planes=1;input.planes[0].texture=inputTexture;input.planes[0].components=4;
        for(int c=0;c<4;++c)input.planes[0].component_mapping[c]=c;
        input.repr=pl_color_repr_rgb;input.repr.alpha=PL_ALPHA_NONE;
        input.color=pl_color_space_srgb;input.color.transfer=PL_COLOR_TRC_LINEAR;
        input.crop={0,0,64,64};
        std::vector<uint8_t> pixels(64*64*4,255);
        for(int y=0;y<64;++y)for(int x=0;x<64;++x) {
            const size_t i=(y*64+x)*4;
            const bool card=x>=20&&x<44&&y>=48&&y<60;
            const bool glyph=x>=26&&x<38&&y>=51&&y<57;
            const uint8_t value=glyph?250:card?100:40;
            pixels[i]=pixels[i+1]=pixels[i+2]=value;
        }
        pl_tex_transfer_params upload{};upload.tex=inputTexture;upload.ptr=pixels.data();
        Assert::IsTrue(pl_tex_upload(device->gpu,&upload));
        input.color.transfer=transfer;
        if(transfer==PL_COLOR_TRC_PQ || transfer==PL_COLOR_TRC_HLG) {
            input.color.primaries=PL_COLOR_PRIM_BT_2020;
            input.color.hdr.min_luma=0.005f;
            input.color.hdr.max_luma=1000.0f;
        }
        if(yuvFormat)UseYuv(yuvFormat==2);
    }
    ~SubtitleShaderGpuFixture() {
        if(!device)return;
        pl_tex_destroy(device->gpu,&inputTexture);
        pl_tex_destroy(device->gpu,&chromaTexture);
        pl_tex_destroy(device->gpu,&allTexture);
        pl_tex_destroy(device->gpu,&cleanTexture);
        pl_tex_destroy(device->gpu,&layerTexture);
        pl_tex_destroy(device->gpu,&allOutput);
        pl_tex_destroy(device->gpu,&splitOutput);
        pl_mpv_user_shader_destroy(&hook);
        preparation.Reset();
        pl_renderer_destroy(&renderer);pl_d3d11_destroy(&device);
    }
    void UseYuv(bool tenBit) {
        const int lumaStride=tenBit?2:1;
        const int chromaStride=tenBit?4:2;
        std::vector<uint8_t> y(64*64*lumaStride),uv(32*32*chromaStride);
        if(tenBit) {
            auto* luma=reinterpret_cast<uint16_t*>(y.data());
            auto* chroma=reinterpret_cast<uint16_t*>(uv.data());
            for(int row=0;row<64;++row)for(int col=0;col<64;++col) {
                const bool card=col>=20&&col<44&&row>=48&&row<60;
                const bool glyph=col>=26&&col<38&&row>=51&&row<57;
                const int value=glyph?250:card?100:40;
                luma[row*64+col]=uint16_t((64+value*876/255)<<6);
            }
            for(int i=0;i<32*32*2;++i)chroma[i]=uint16_t(512<<6);
        } else {
            for(int row=0;row<64;++row)for(int col=0;col<64;++col) {
                const bool card=col>=20&&col<44&&row>=48&&row<60;
                const bool glyph=col>=26&&col<38&&row>=51&&row<57;
                const int value=glyph?250:card?100:40;
                y[row*64+col]=uint8_t(16+value*219/255);
            }
            std::fill(uv.begin(),uv.end(),uint8_t(128));
        }
        pl_tex_params p{};p.w=p.h=64;p.sampleable=true;
        p.format=pl_find_fmt(device->gpu,PL_FMT_UNORM,1,tenBit?16:8,tenBit?16:8,PL_FMT_CAP_SAMPLEABLE);
        Assert::IsTrue(p.format!=nullptr,L"YUV luma format unavailable");
        p.initial_data=y.data();
        pl_tex luma=pl_tex_create(device->gpu,&p);
        Assert::IsTrue(luma!=nullptr);
        p.w=p.h=32;p.format=pl_find_fmt(device->gpu,PL_FMT_UNORM,2,tenBit?16:8,tenBit?16:8,PL_FMT_CAP_SAMPLEABLE);
        Assert::IsTrue(p.format!=nullptr,L"YUV chroma format unavailable");
        p.initial_data=uv.data();
        chromaTexture=pl_tex_create(device->gpu,&p);
        Assert::IsTrue(chromaTexture!=nullptr);
        pl_tex_destroy(device->gpu,&inputTexture);inputTexture=luma;
        input.num_planes=2;input.planes[0].texture=inputTexture;input.planes[0].components=1;
        input.planes[0].component_mapping[0]=0;
        input.planes[1].texture=chromaTexture;input.planes[1].components=2;
        input.planes[1].component_mapping[0]=1;input.planes[1].component_mapping[1]=2;
        input.repr.sys=input.color.primaries==PL_COLOR_PRIM_BT_2020?
            PL_COLOR_SYSTEM_BT_2020_NC:PL_COLOR_SYSTEM_BT_709;
        input.repr.levels=PL_COLOR_LEVELS_LIMITED;
        input.repr.alpha=PL_ALPHA_NONE;
        if(tenBit) {
            input.repr.bits.sample_depth=16;input.repr.bits.color_depth=10;
            input.repr.bits.bit_shift=6;
        }
    }
    bool BindFixtureHook(const pl_hook* shader,SubtitleCutPasteGeometry geometry,int mode,
        pl_color_transfer transfer,const SubtitleGeneratedGrayStyle& style={},int fill=0,
        SubtitleCompositionPhase phase=SubtitleCompositionPhase::All) {
        // Every fixture declares its movie rectangle independently of subtitle
        // planes. Never infer a production domain from raw caption geometry.
        if(geometry.valid && (mode==3 || mode==5) && !geometry.donorExclusion.Valid()) {
            SubtitleBoxObservation current;current.width=input.planes[0].texture->params.w;
            current.height=input.planes[0].texture->params.h;
            SubtitleBoxResult text;text.detected=true;text.cue=1;
            SubtitleDonorGeometryTracker tracker;
            if(!tracker.Apply(geometry,geometry.acceptedMovie,text,current))return false;
        }
        return BindSubtitleCutPasteHook(shader,geometry,mode,transfer,style,fill,phase);
    }
    static SubtitleCutPasteGeometry Geometry(bool overlap=false,bool narrow=false) {
        SubtitleCutPasteGeometry g;
        g.valid=true;g.source={20,48,44,60};g.content={24,50,40,58};
        g.destination=narrow?SubtitleBoxRect{24,32,40,44}:
            overlap?SubtitleBoxRect{20,43,44,55}:SubtitleBoxRect{20,32,44,44};
        if(narrow) {
            g.centeredGlyphMapping=true;g.glyphScale=0.5f;
            g.glyphTranslateX=16.0f;g.glyphTranslateY=11.0f;
        }
        g.generatedCleanup=g.source;
        g.pictureCapture=g.source;g.glyphLines[0]=g.content;
        g.pictureTop=8;g.pictureBottom=62;g.acceptedMovie={0,8,64,62};
        g.roundedCorners=true;g.extendToBar=false;
        return g;
    }
    static std::array<float,4> Pixel(const std::vector<float>& pixels,int x,int y) {
        const size_t i=(y*64+x)*4;
        return {pixels[i],pixels[i+1],pixels[i+2],pixels[i+3]};
    }
    static float FloatChannel(const uint8_t* bytes,int hostBits) {
        if(hostBits==32) {
            float value=0;std::memcpy(&value,bytes,sizeof(value));return value;
        }
        uint16_t half=0;std::memcpy(&half,bytes,sizeof(half));
        const int exponent=(half>>10)&31,significand=half&1023;
        const float magnitude=exponent==31?
            (significand?std::numeric_limits<float>::quiet_NaN():std::numeric_limits<float>::infinity()):
            exponent?std::ldexp(1.0f+significand/1024.0f,exponent-15):
            std::ldexp(float(significand),-24);
        return (half&0x8000)?-magnitude:magnitude;
    }
    std::vector<float> ReadLinear(pl_tex texture) {
        const pl_fmt format=texture->params.format;
        Assert::IsTrue(format->num_components==4 &&
            (format->host_bits[0]==16 || format->host_bits[0]==32),
            L"Unexpected float target host format");
        std::vector<uint8_t> bytes(64*64*format->texel_size);
        pl_tex_transfer_params transfer{};transfer.tex=texture;transfer.ptr=bytes.data();
        Assert::IsTrue(pl_tex_download(device->gpu,&transfer));
        std::vector<float> pixels(64*64*4);
        const size_t channelBytes=format->host_bits[0]/8;
        for(size_t pixel=0;pixel<64*64;++pixel)
            for(int channel=0;channel<4;++channel)
                pixels[pixel*4+channel]=FloatChannel(
                    bytes.data()+pixel*format->texel_size+channel*channelBytes,
                    format->host_bits[channel]);
        return pixels;
    }
    void VerifyPreparationPreservesHdrHistory() {
        auto target=input;target.planes[0].texture=allOutput;
        target.color=pl_color_space_srgb;target.color.transfer=PL_COLOR_TRC_LINEAR;
        auto peak=pl_peak_detect_high_quality_params;peak.allow_delayed=false;
        auto params=pl_render_fast_params;params.dither_params=nullptr;
        params.peak_detect_params=&peak;
        for(int i=0;i<8;++i)Assert::IsTrue(pl_render_image(renderer,&input,&target,&params));
        pl_gpu_finish(device->gpu);
        pl_hdr_metadata before{};
        Assert::IsTrue(pl_renderer_get_hdr_metadata(renderer,&before),L"HDR fixture must establish peak history");
        for(int mode:{1,3,5}) {
            auto geometry=Geometry();
            Assert::IsTrue(BindFixtureHook(hook,geometry,mode,input.color.transfer));
            pl_frame composed{};
            Assert::IsTrue(ComposeSubtitleBeforeCrop(preparation,device->gpu,input,hook,&allTexture,composed));
            pl_hdr_metadata after{};
            Assert::IsTrue(pl_renderer_get_hdr_metadata(renderer,&after),
                L"preparing a new subtitle packet must not reset output peak history");
            Assert::IsTrue(std::abs(before.max_pq_y-after.max_pq_y)<0.000001f);
            // A 24 Hz packet can supply three 60 Hz display ticks. Each repeat
            // must begin with the same persistent detector, without preparation.
            for(int repeat=0;repeat<3;++repeat)
                Assert::IsTrue(pl_render_image(renderer,&composed,&target,&params));
            pl_gpu_finish(device->gpu);
            Assert::IsTrue(pl_renderer_get_hdr_metadata(renderer,&before));
        }
        auto noPeak=params;noPeak.peak_detect_params=nullptr;
        Assert::IsTrue(pl_render_image(renderer,&input,&target,&noPeak));
        pl_hdr_metadata reset{};
        Assert::IsFalse(pl_renderer_get_hdr_metadata(renderer,&reset),
            L"control: a no-peak pass on the shared renderer reproduces the old reset");
    }
    std::vector<float> ReadExtractedLayer() {
        pl_tex_params storage{};storage.w=storage.h=64;storage.format=layerTexture->params.format;
        storage.blit_dst=true;storage.host_readable=true;
        pl_tex staging=pl_tex_create(device->gpu,&storage);Assert::IsNotNull(staging);
        pl_tex_blit_params copy{};copy.src=layerTexture;copy.dst=staging;
        pl_tex_blit(device->gpu,&copy);
        const auto extracted=ReadLinear(staging);pl_tex_destroy(device->gpu,&staging);
        return extracted;
    }
    void VerifyTransparentLayerDoesNotCopyPicture(bool reduced,int mode) {
        auto g=Geometry();g.pictureTop=8;g.pictureBottom=48;g.acceptedMovie={0,8,64,48};
        g.source={20,48,44,60};g.content={24,50,40,58};
        g.glyphLines[0]=g.content;g.pictureCapture={};g.generatedCleanup={};
        g.destination={12,24,52,38};g.extendToBar=false;
        g.centeredGlyphMapping=reduced;g.glyphScale=reduced?0.7f:1.0f;
        g.glyphTranslateX=11.3f;g.glyphTranslateY=-9.6f;
        std::vector<uint8_t> pixels(64*64*4,255);
        for(int y=0;y<64;++y)for(int x=0;x<64;++x) {
            const size_t i=(y*64+x)*4;
            pixels[i]=uint8_t(70+x);pixels[i+1]=uint8_t(60+y);pixels[i+2]=120;
            if(y<8 || y>=48)pixels[i]=pixels[i+1]=pixels[i+2]=0;
            if(x>=26 && x<38 && y>=52 && y<56)pixels[i]=pixels[i+1]=pixels[i+2]=230;
        }
        pl_tex_transfer_params upload{};upload.tex=inputTexture;upload.ptr=pixels.data();
        Assert::IsTrue(pl_tex_upload(device->gpu,&upload));
        SubtitleGeneratedGrayStyle style;
        style.opacity=0.0f;style.blurPixels=0.0f;style.borderOpacity=0.0f;
        style.maxLuminance=1.0f;
        Assert::IsTrue(BindFixtureHook(hook,g,mode,input.color.transfer,
            style,0,SubtitleCompositionPhase::LayerOnly));
        pl_frame layer{};
        Assert::IsTrue(ComposeSubtitleLayerBeforeCrop(preparation,device->gpu,input,hook,&layerTexture,layer));
        const auto extracted=ReadExtractedLayer();
        int visible=0;
        for(int y=0;y<64;++y)for(int x=0;x<64;++x) {
            const float alpha=Pixel(extracted,x,y)[3];
            if(alpha>0.01f)++visible;
            // No native glyph can map into this gutter on any of the four
            // destination edges. A transparent layer must contain no picture.
            if(x<=14 || x>=50 || y<=24 || y>=36)
                Assert::IsTrue(alpha<0.001f,L"transparent panel gutters must not paste an opaque picture tile");
        }
        Assert::IsTrue(visible>0,L"transparent extraction must retain glyphs");
        auto target=input;target.planes[0].texture=allOutput;
        target.color.transfer=PL_COLOR_TRC_LINEAR;
        auto params=pl_render_fast_params;params.dither_params=nullptr;
        Assert::IsTrue(pl_render_image(renderer,&input,&target,&params));
        const auto original=ReadLinear(allOutput);
        pl_overlay overlay{};pl_overlay_part part{};
        overlay.tex=layerTexture;overlay.mode=PL_OVERLAY_NORMAL;
        overlay.coords=PL_OVERLAY_COORDS_DST_FRAME;overlay.repr=layer.repr;overlay.color=layer.color;
        part.src={0,0,64,64};part.dst={0,0,64,64};overlay.parts=&part;overlay.num_parts=1;
        target.planes[0].texture=splitOutput;target.overlays=&overlay;target.num_overlays=1;
        Assert::IsTrue(pl_render_image(renderer,&input,&target,&params));
        const auto composed=ReadLinear(splitOutput);
        for(int y=0;y<64;++y)for(int x=0;x<64;++x)
            if(y==8 || y==47 || x==0 || x==63 ||
                (x>=11 && x<=52 && y>=23 && y<=38 &&
                 (x<=14 || x>=50 || y<=24 || y>=36)))
                for(int c=0;c<3;++c)
                    Assert::IsTrue(std::abs(Pixel(original,x,y)[c]-Pixel(composed,x,y)[c])<0.0001f,
                        L"transparent subtitle edges must preserve the actual picture pixels");
    }
    void VerifyAttachedPanelSamplingGuard(bool top,bool rounded) {
        auto geometry=Geometry();
        geometry.fromTopBar=top;geometry.roundedCorners=rounded;geometry.extendToBar=true;
        geometry.pictureTop=16;geometry.pictureBottom=48;geometry.acceptedMovie={0,16,64,48};
        geometry.source=geometry.content=top?SubtitleBoxRect{20,4,44,14}:SubtitleBoxRect{20,50,44,60};
        geometry.destination=top?SubtitleBoxRect{20,20,44,30}:SubtitleBoxRect{20,34,44,44};
        geometry.glyphLines[0]=geometry.content;
        pl_frame layer{};
        Assert::IsTrue(BindFixtureHook(hook,geometry,3,input.color.transfer,
            {},0,SubtitleCompositionPhase::LayerOnly));
        Assert::IsTrue(ComposeSubtitleLayerBeforeCrop(preparation,device->gpu,input,hook,&layerTexture,layer));
        // Sample the layer at fractional positions straddling the viewport/bar
        // boundary. A transparent neighboring texel makes a one-pixel bright
        // line when the layer is filtered onto a non-integer output placement.
        pl_tex_params params{};params.w=params.h=64;params.format=layerTexture->params.format;
        params.blit_dst=true;params.host_readable=true;
        pl_tex staging=pl_tex_create(device->gpu,&params);Assert::IsNotNull(staging);
        pl_tex_blit_params copy{};copy.src=layerTexture;copy.dst=staging;pl_tex_blit(device->gpu,&copy);
        const auto pixels=ReadLinear(staging);pl_tex_destroy(device->gpu,&staging);
        const int edge=top?16:48;
        for(float fraction:{0.1f,0.5f,0.9f}) {
            const float coverage=Pixel(pixels,32,edge-1)[3]*(1-fraction)+Pixel(pixels,32,edge)[3]*fraction;
            Assert::IsTrue(coverage>0.999f,L"fractional bar-edge sampling must remain opaque");
        }
        const auto bounds=ComputeSubtitleLayerBounds(geometry,64,64);
        Assert::IsTrue(bounds.y0<=edge-2 && bounds.y1>=edge+2);
        Assert::IsTrue(Pixel(pixels,32,top?12:51)[3]<0.001f,
            L"sampling guard must remain bounded near the bar edge");
        geometry.extendToBar=false;
        Assert::IsTrue(BindFixtureHook(hook,geometry,3,input.color.transfer,
            {},0,SubtitleCompositionPhase::LayerOnly));
        Assert::IsTrue(ComposeSubtitleLayerBeforeCrop(preparation,device->gpu,input,hook,&layerTexture,layer));
        staging=pl_tex_create(device->gpu,&params);copy.src=layerTexture;copy.dst=staging;pl_tex_blit(device->gpu,&copy);
        const auto floating=ReadLinear(staging);pl_tex_destroy(device->gpu,&staging);
        Assert::IsTrue(Pixel(floating,32,top?15:48)[3]<0.001f,L"floating panels must keep their gap");
    }
    void VerifyViewportClippedCoverage(int mode,bool top,bool rounded) {
        auto geometry=Geometry(false,true);
        geometry.fromTopBar=top;geometry.roundedCorners=rounded;
        geometry.pictureTop=8;geometry.pictureBottom=56;geometry.acceptedMovie={0,8,64,56};
        geometry.source=geometry.content=geometry.generatedCleanup=geometry.pictureCapture=
            top?SubtitleBoxRect{20,4,44,16}:SubtitleBoxRect{20,48,44,60};
        geometry.glyphLines[0]=geometry.content;
        geometry.placementLimits=top?SubtitleBoxRect{0,2,64,16}:SubtitleBoxRect{0,48,64,62};
        geometry.destination=top?SubtitleBoxRect{24,4,40,16}:SubtitleBoxRect{24,48,40,60};
        geometry.displayPictureLeft=0;geometry.displayPictureRight=64;
        geometry.displayPictureTop=geometry.placementLimits.top;
        geometry.displayPictureBottom=geometry.placementLimits.bottom;
        geometry.layoutCoverage=geometry.generatedCleanup;
        geometry=CoverMeasuredSubtitleBacking(geometry);
        Assert::AreEqual(top?geometry.placementLimits.bottom:geometry.placementLimits.top,
            top?geometry.destination.bottom:geometry.destination.top,
            L"fixture must clip the picture-facing rounded edge");
        pl_frame layer{};
        Assert::IsTrue(BindFixtureHook(hook,geometry,mode,input.color.transfer,
            {},false,SubtitleCompositionPhase::LayerOnly));
        Assert::IsTrue(ComposeSubtitleLayerBeforeCrop(preparation,device->gpu,input,hook,&layerTexture,layer));
        pl_tex_params params{};params.w=params.h=64;params.format=layerTexture->params.format;
        params.blit_dst=true;params.host_readable=true;
        pl_tex staging=pl_tex_create(device->gpu,&params);Assert::IsNotNull(staging);
        pl_tex_blit_params copy{};copy.src=layerTexture;copy.dst=staging;
        pl_tex_blit(device->gpu,&copy);
        const auto pixels=ReadLinear(staging);
        pl_tex_destroy(device->gpu,&staging);
        for(int y=geometry.generatedCleanup.top;y<geometry.generatedCleanup.bottom;++y)
            for(int x=geometry.generatedCleanup.left;x<geometry.generatedCleanup.right;++x)
                Assert::IsTrue(Pixel(pixels,x,y)[3]>0.999f,
                    L"viewport-clipped panel edge must cover all repaired pixels including antialiasing");
        Assert::IsTrue(Pixel(pixels,3,32)[3]<0.001f,L"squaring cannot paint outside the bounded panel");
    }
    void VerifyPreparedBarContentErasure(int mode,bool top) {
        auto geometry=Geometry();
        geometry.fromTopBar=top;geometry.pictureTop=16;geometry.pictureBottom=48;geometry.acceptedMovie={0,16,64,48};
        geometry.source=top?SubtitleBoxRect{20,4,44,18}:SubtitleBoxRect{20,46,44,60};
        geometry.content=top?SubtitleBoxRect{24,6,40,16}:SubtitleBoxRect{24,48,40,58};
        geometry.glyphLines[0]=geometry.content;
        geometry.generatedCleanup=geometry.pictureCapture=top?
            SubtitleBoxRect{20,16,44,18}:SubtitleBoxRect{20,46,44,48};
        geometry.destination={20,24,44,38};
        geometry.extendToBar=false;
        std::vector<uint8_t> pixels(64*64*4,255);
        for(int y=0;y<64;++y)for(int x=0;x<64;++x) {
            const size_t i=(y*64+x)*4;
            pixels[i]=pixels[i+1]=pixels[i+2]=40;
            if(x>=geometry.content.left && x<geometry.content.right &&
               y>=geometry.content.top && y<geometry.content.bottom) {
                // Thin, antialiased, bright and colored native detail all lie
                // in the exact prepared erasure, independently of worker seeds.
                pixels[i]=uint8_t((x+y)%3==0?250:100);
                pixels[i+1]=uint8_t((x+y)%3==1?180:100);
                pixels[i+2]=uint8_t((x+y)%3==2?220:100);
            }
        }
        const int outsideY=top?10:53;
        const size_t outside=(outsideY*64+22)*4;
        pixels[outside]=240;pixels[outside+1]=120;pixels[outside+2]=80;
        pl_tex_transfer_params upload{};upload.tex=inputTexture;upload.ptr=pixels.data();
        Assert::IsTrue(pl_tex_upload(device->gpu,&upload));
        pl_frame clean{};
        Assert::IsTrue(BindFixtureHook(hook,geometry,mode,input.color.transfer,
            {},false,SubtitleCompositionPhase::CleanupOnly));
        Assert::IsTrue(ComposeSubtitleBeforeCrop(preparation,device->gpu,input,hook,&cleanTexture,clean));
        pl_frame beforeTarget{};beforeTarget.num_planes=1;
        beforeTarget.planes[0].texture=allOutput;beforeTarget.planes[0].components=4;
        for(int c=0;c<4;++c)beforeTarget.planes[0].component_mapping[c]=c;
        beforeTarget.repr=pl_color_repr_rgb;beforeTarget.repr.alpha=PL_ALPHA_NONE;
        beforeTarget.color=input.color;beforeTarget.color.transfer=PL_COLOR_TRC_LINEAR;
        beforeTarget.crop={0,0,64,64};
        auto afterTarget=beforeTarget;afterTarget.planes[0].texture=splitOutput;
        auto params=pl_render_fast_params;params.dither_params=nullptr;
        Assert::IsTrue(pl_render_image(renderer,&input,&beforeTarget,&params));
        Assert::IsTrue(pl_render_image(renderer,&clean,&afterTarget,&params));
        const auto before=ReadLinear(allOutput),after=ReadLinear(splitOutput);
        for(int y=geometry.content.top;y<geometry.content.bottom;++y)
            for(int x=geometry.content.left;x<geometry.content.right;++x)
                for(int c=0;c<3;++c)
                    Assert::IsTrue(Pixel(after,x,y)[c]<0.001f,
                        L"every native pixel in certified bar content must actually be erased by CleanupOnly");
        for(int c=0;c<3;++c) {
            Assert::IsTrue(std::abs(Pixel(before,22,outsideY)[c]-Pixel(after,22,outsideY)[c])<0.005f,
                L"source padding outside exact content cannot be treated as erased bar pixels");
            Assert::IsTrue(std::abs(Pixel(before,3,32)[c]-Pixel(after,3,32)[c])<0.005f,
                L"prepared cleanup must preserve unrelated picture");
        }
    }
    void VerifySharedNativeStrictSourceSupport(bool top,int mode) {
        auto geometry=Geometry();
        geometry.source=top?SubtitleBoxRect{16,8,48,24}:SubtitleBoxRect{16,40,48,56};
        geometry.content=top?SubtitleBoxRect{24,12,40,21}:SubtitleBoxRect{24,43,40,52};
        const SubtitleBoxRect support=top?SubtitleBoxRect{22,9,42,24}:SubtitleBoxRect{22,40,42,55};
        geometry.pictureCapture=support;
        geometry.generatedCleanup={support.left,(std::max)(support.top,geometry.pictureTop),
            support.right,(std::min)(support.bottom,geometry.pictureBottom)};
        geometry.generatedCleanupExclusion=geometry.generatedCleanup;
        geometry.glyphLines[0]=geometry.content;
        geometry.destination=top?SubtitleBoxRect{24,28,40,37}:SubtitleBoxRect{24,27,40,36};
        geometry.pictureTop=16;geometry.pictureBottom=48;geometry.acceptedMovie={0,16,64,48};
        geometry.fromTopBar=top;geometry.extendToBar=false;
        geometry.sourceSupportRequired=true;
        // Acquire the panel through the production coverage rule. A detached
        // glyph destination cannot grant an independent cleanup footprint.
        const auto relocatedGlyph=geometry.destination;
        const auto originalCapture=geometry.pictureCapture;
        const auto originalCleanup=geometry.generatedCleanup;
        geometry.placementLimits=geometry.acceptedMovie;
        geometry=CoverMeasuredSubtitleBacking(geometry);
        Assert::IsTrue(SubtitleBoxLookahead::SameLine(originalCapture,geometry.pictureCapture,0));
        Assert::IsTrue(SubtitleBoxLookahead::SameLine(originalCleanup,geometry.generatedCleanup,0));
        const auto backing=SubtitleGeneratedBackingBounds(geometry);
        Assert::IsTrue(backing.left<=support.left && backing.right>=support.right &&
            backing.top<=(std::max)(geometry.generatedCleanup.top,geometry.acceptedMovie.top) &&
            backing.bottom>=(std::min)(geometry.generatedCleanup.bottom,geometry.acceptedMovie.bottom));
        // Keep source padding broad for cleanup checks while mapping the copied
        // glyph body directly into its destination rectangle.
        geometry.centeredGlyphMapping=true;geometry.glyphScale=1.0f;
        geometry.glyphTranslateX=0.0f;geometry.glyphTranslateY=top?16.0f:-16.0f;

        std::vector<uint8_t> pixels(64*64*4,255);
        for(int y=0;y<64;++y)for(int x=0;x<64;++x) {
            const size_t i=size_t(y*64+x)*4;
            const bool outsideRetainedPlane=top?y<16:y>=48;
            pixels[i]=uint8_t(outsideRetainedPlane?170:55+x);
            pixels[i+1]=uint8_t(outsideRetainedPlane?115:65+y);
            pixels[i+2]=uint8_t(outsideRetainedPlane?45:90);
            pixels[i+3]=255;
            if(x>=support.left && x<support.right && y>=support.top && y<support.bottom)
                pixels[i]=pixels[i+1]=pixels[i+2]=24; // fresh black donor margin
            if(x>=geometry.content.left && x<geometry.content.right &&
                y>=geometry.content.top && y<geometry.content.bottom)
                pixels[i]=pixels[i+1]=pixels[i+2]=245;
        }
        pl_tex_transfer_params upload{};upload.tex=inputTexture;upload.ptr=pixels.data();
        Assert::IsTrue(pl_tex_upload(device->gpu,&upload));

        pl_frame beforeTarget{};beforeTarget.num_planes=1;
        beforeTarget.planes[0].texture=allOutput;beforeTarget.planes[0].components=4;
        for(int c=0;c<4;++c)beforeTarget.planes[0].component_mapping[c]=c;
        beforeTarget.repr=pl_color_repr_rgb;beforeTarget.repr.alpha=PL_ALPHA_NONE;
        beforeTarget.color=input.color;beforeTarget.color.transfer=PL_COLOR_TRC_LINEAR;
        beforeTarget.crop={0,0,64,64};
        auto afterTarget=beforeTarget;afterTarget.planes[0].texture=splitOutput;
        auto params=pl_render_fast_params;params.dither_params=nullptr;
        Assert::IsTrue(pl_render_image(renderer,&input,&beforeTarget,&params));
        SubtitleGeneratedGrayStyle style;style.blurPixels=mode==5?3.0f:0.0f;
        Assert::IsTrue(BindFixtureHook(hook,geometry,mode,input.color.transfer,
            style,0,SubtitleCompositionPhase::CleanupOnly));
        pl_frame clean{};
        Assert::IsTrue(ComposeSubtitleBeforeCrop(preparation,device->gpu,input,hook,&cleanTexture,clean));
        Assert::IsTrue(pl_render_image(renderer,&clean,&afterTarget,&params));
        const auto before=ReadLinear(allOutput),after=ReadLinear(splitOutput);
        unsigned cleanedInside=0,cleanedOutside=0,preservedOutsideCapture=0;
        for(int y=0;y<64;++y)for(int x=0;x<64;++x) {
            const bool inGlyph=x>=geometry.content.left && x<geometry.content.right &&
                y>=geometry.content.top && y<geometry.content.bottom;
            const bool inSupport=x>=support.left && x<support.right &&
                y>=support.top && y<support.bottom;
            if(inGlyph) {
                Assert::IsTrue(Pixel(before,x,y)[0]>0.9f && Pixel(before,x,y)[1]>0.9f &&
                    Pixel(before,x,y)[2]>0.9f,L"the source cue is live on both sides of the retained plane");
                Assert::IsTrue(Pixel(after,x,y)[0]<0.9f || Pixel(after,x,y)[1]<0.9f ||
                    Pixel(after,x,y)[2]<0.9f,
                    L"strict-source cleanup must erase the proved original glyph, including its bar-side samples");
                if(top?(y<geometry.pictureTop):(y>=geometry.pictureBottom))++cleanedOutside;
                else ++cleanedInside;
            } else if(!inSupport && x>=geometry.source.left && x<geometry.source.right &&
                y>=geometry.source.top && y<geometry.source.bottom) {
                ++preservedOutsideCapture;
                for(int c=0;c<3;++c)
                    Assert::IsTrue(std::abs(Pixel(before,x,y)[c]-Pixel(after,x,y)[c])<0.005f,
                        L"pixels outside the verified capture, including live picture beyond retained AR, stay current");
            }
        }
        Assert::IsTrue(cleanedInside>0 && cleanedOutside>0 && preservedOutsideCapture>0);

        SubtitleGeneratedGrayStyle transparent;
        transparent.opacity=0.0f;transparent.blurPixels=0.0f;
        transparent.borderOpacity=0.0f;transparent.maxLuminance=1.0f;
        Assert::IsTrue(BindFixtureHook(hook,geometry,1,input.color.transfer,
            transparent,0,SubtitleCompositionPhase::LayerOnly));
        pl_frame layer{};
        Assert::IsTrue(ComposeSubtitleLayerBeforeCrop(preparation,device->gpu,input,hook,&layerTexture,layer));
        pl_tex_params stagingParams{};stagingParams.w=stagingParams.h=64;
        stagingParams.format=layerTexture->params.format;stagingParams.blit_dst=true;
        stagingParams.host_readable=true;
        pl_tex staging=pl_tex_create(device->gpu,&stagingParams);Assert::IsNotNull(staging);
        pl_tex_blit_params copy{};copy.src=layerTexture;copy.dst=staging;
        pl_tex_blit(device->gpu,&copy);
        const auto layerPixels=ReadLinear(staging);pl_tex_destroy(device->gpu,&staging);
        for(int y=0;y<64;++y)for(int x=0;x<64;++x) {
            const bool movedGlyph=x>=relocatedGlyph.left && x<relocatedGlyph.right &&
                y>=relocatedGlyph.top && y<relocatedGlyph.bottom;
            if(movedGlyph)
                Assert::IsTrue(Pixel(layerPixels,x,y)[3]>0.99f,
                    L"the same strict-source contract preserves the current glyph in its relocated layer");
            else
                Assert::IsTrue(Pixel(layerPixels,x,y)[3]<0.001f,
                    L"expanded backing padding and unrelated picture cannot become glyph layer pixels");
        }
    }
    void VerifyPendingSharedGlyphOnlyPreservesUnownedPixels(bool top,int mode) {
        auto geometry=Geometry();
        const SubtitleBoxRect line0=top?SubtitleBoxRect{24,3,40,7}:SubtitleBoxRect{24,51,40,55};
        const SubtitleBoxRect line1=top?SubtitleBoxRect{24,9,40,13}:SubtitleBoxRect{24,57,40,61};
        geometry.source=top?SubtitleBoxRect{16,1,48,15}:SubtitleBoxRect{16,49,48,63};
        geometry.content={24,line0.top,40,line1.bottom};
        geometry.pictureCapture=geometry.content;
        geometry.glyphLines[0]=line0;geometry.glyphLines[1]=line1;geometry.glyphLines[2]={};
        geometry.generatedCleanup={};geometry.generatedCleanupExclusion={};
        geometry.generatedCleanupRowCount=0;
        geometry.pictureTop=16;geometry.pictureBottom=48;geometry.acceptedMovie={0,16,64,48};
        geometry.fromTopBar=top;geometry.extendToBar=false;
        geometry.destination=top?SubtitleBoxRect{24,24,40,34}:SubtitleBoxRect{24,26,40,36};
        geometry.centeredGlyphMapping=true;geometry.glyphScale=1.0f;
        geometry.glyphTranslateX=0.0f;
        geometry.glyphTranslateY=float(geometry.destination.top-geometry.content.top);
        geometry.sourceSupportRequired=true;geometry.pendingGlyphsOnly=true;

        std::vector<uint8_t> pixels(64*64*4,255);
        for(int y=0;y<64;++y)for(int x=0;x<64;++x) {
            const size_t i=size_t(y*64+x)*4;
            pixels[i]=uint8_t(80+(x*3+y)%130);
            pixels[i+1]=uint8_t(90+(y*5+x)%120);
            pixels[i+2]=uint8_t(70+(x+y*2)%140);
            pixels[i+3]=255;
        }
        for(int y=geometry.content.top;y<geometry.content.bottom;++y)
            for(int x=geometry.content.left;x<geometry.content.right;++x) {
                const size_t i=size_t(y*64+x)*4;
                pixels[i]=pixels[i+1]=pixels[i+2]=18; // black current bar backing
            }
        for(const auto& line:{line0,line1})
            for(int y=line.top;y<line.bottom;++y)for(int x=28;x<36;++x) {
                const size_t i=size_t(y*64+x)*4;
                pixels[i]=pixels[i+1]=pixels[i+2]=245; // current source glyph
            }
        const int gapY=top?8:56;
        const size_t gap=size_t(gapY*64+32)*4;
        pixels[gap]=245;pixels[gap+1]=55;pixels[gap+2]=205; // bright but unowned interline pixel
        const int paddingY=top?4:52;
        const size_t padding=size_t(paddingY*64+20)*4;
        pixels[padding]=245;pixels[padding+1]=175;pixels[padding+2]=65; // outside current capture support
        const size_t live=size_t((top?16:47)*64+32)*4;
        pixels[live]=238;pixels[live+1]=205;pixels[live+2]=45; // adjacent live picture

        pl_tex_transfer_params upload{};upload.tex=inputTexture;upload.ptr=pixels.data();
        Assert::IsTrue(pl_tex_upload(device->gpu,&upload));
        pl_frame beforeTarget{};beforeTarget.num_planes=1;
        beforeTarget.planes[0].texture=allOutput;beforeTarget.planes[0].components=4;
        for(int c=0;c<4;++c)beforeTarget.planes[0].component_mapping[c]=c;
        beforeTarget.repr=pl_color_repr_rgb;beforeTarget.repr.alpha=PL_ALPHA_NONE;
        beforeTarget.color=input.color;beforeTarget.color.transfer=PL_COLOR_TRC_LINEAR;
        beforeTarget.crop={0,0,64,64};
        auto afterTarget=beforeTarget;afterTarget.planes[0].texture=splitOutput;
        auto params=pl_render_fast_params;params.dither_params=nullptr;
        Assert::IsTrue(pl_render_image(renderer,&input,&beforeTarget,&params));
        SubtitleGeneratedGrayStyle style;style.blurPixels=mode==5?3.0f:0.0f;
        Assert::IsTrue(BindFixtureHook(hook,geometry,mode,input.color.transfer,
            style,0,SubtitleCompositionPhase::CleanupOnly));
        pl_frame clean{};
        Assert::IsTrue(ComposeSubtitleBeforeCrop(preparation,device->gpu,input,hook,&cleanTexture,clean));
        Assert::IsTrue(pl_render_image(renderer,&clean,&afterTarget,&params));
        const auto before=ReadLinear(allOutput),after=ReadLinear(splitOutput);
        for(const auto& line:{line0,line1}) {
            const auto original=Pixel(before,31,line.top+1);
            const auto cleaned=Pixel(after,31,line.top+1);
            Assert::IsTrue(original[0]>0.9f && original[1]>0.9f && original[2]>0.9f);
            Assert::IsTrue(cleaned[0]<original[0]-0.05f || cleaned[1]<original[1]-0.05f ||
                cleaned[2]<original[2]-0.05f,
                L"pending cleanup erases each currently supported bar-side glyph line");
        }
        for(int c=0;c<3;++c) {
            Assert::IsTrue(std::abs(Pixel(before,32,gapY)[c]-Pixel(after,32,gapY)[c])<0.005f,
                L"the bright interline pixel is outside both pending glyph lines and stays current");
            Assert::IsTrue(std::abs(Pixel(before,20,paddingY)[c]-Pixel(after,20,paddingY)[c])<0.005f,
                L"source padding outside the exact current capture remains untouched");
            Assert::IsTrue(std::abs(Pixel(before,32,top?16:47)[c]-Pixel(after,32,top?16:47)[c])<0.005f,
                L"the adjacent live picture remains untouched");
        }
    }
    void VerifyKnownDrawBoxLocalMirror() {
        std::vector<uint8_t> pixels(64*64*4,255);
        for(int y=0;y<64;++y)for(int x=0;x<64;++x) {
            const size_t i=size_t(y*64+x)*4;
            pixels[i]=uint8_t(y*3);pixels[i+1]=uint8_t(((x/4+y/4)%2)?192:64);pixels[i+2]=uint8_t(30+x);
        }
        pl_tex_transfer_params upload{};upload.tex=inputTexture;upload.ptr=pixels.data();
        Assert::IsTrue(pl_tex_upload(device->gpu,&upload));
        auto g=Geometry();g.acceptedMovie={8,8,56,56};g.destination={8,36,56,52};
        g.source=g.content={20,44,44,60};g.glyphLines[0]=g.content;g.pictureCapture={};
        g.generatedCleanup={8,36,56,56};g.generatedCleanupExclusion={};g.donorExclusion={};
        g.pictureTop=0;g.pictureBottom=64;g.fromTopBar=false;g.extendToBar=true;
        SubtitleGeneratedGrayStyle style;style.opacity=0;style.blurPixels=0;style.maxLuminance=1;
        const auto render=[&](const SubtitleCutPasteGeometry& geometry,int mode) {
            Assert::IsTrue(BindSubtitleCutPasteHook(hook,geometry,5,input.color.transfer,style,mode,SubtitleCompositionPhase::CleanupOnly));
            pl_frame clean{};Assert::IsTrue(ComposeSubtitleBeforeCrop(preparation,device->gpu,input,hook,&cleanTexture,clean));
            auto target=input;target.planes[0].texture=allOutput;auto params=pl_render_fast_params;params.dither_params=nullptr;
            Assert::IsTrue(pl_render_image(renderer,&clean,&target,&params));
            return Pixel(ReadLinear(allOutput),32,44);
        };
        std::array<float,4> mirror{};
        for(int mode:{0,1,2,3}) {
            const auto known=render(g,mode);if(mode==0)mirror=known;
            auto noisy=g;noisy.source={2,28,62,63};noisy.content={12,40,52,54};noisy.glyphLines[0]=noisy.content;
            noisy.pictureCapture=noisy.content;noisy.sourceSupportRequired=true;
            noisy.generatedCleanup={12,38,52,55};noisy.generatedCleanupExclusion={1,20,63,63};
            noisy.donorExclusion={0,0,64,64};noisy.pictureTop=3;noisy.pictureBottom=61;
            const auto unchanged=render(noisy,mode);
            for(int c=0;c<3;++c)Assert::IsTrue(std::abs(known[c]-unchanged[c])<0.004f,
                L"fixed accepted movie and known draw box must ignore changing masks, glyph bounds and donor estimates");
        }
        // RC6-family bottom mirror: knownTop36 => safeEdge34; at y44.5,
        // sourceY=2*34-44.5-1=22.5, exactly native row22 (not a global band).
        Assert::IsTrue(std::abs(mirror[0]-66.0f/255.0f)<0.008f);
        Assert::IsTrue(std::abs(mirror[1]-192.0f/255.0f)<0.008f);
        auto moved=g;moved.destination.top=32;const auto local=render(moved,0);
        // Moving the known top to32 gives safe30 and native row14.
        Assert::IsTrue(std::abs(local[0]-42.0f/255.0f)<0.008f);
        Assert::IsTrue(std::abs(local[0]-mirror[0])>0.05f);
    }
    void VerifyAcceptedMoviePoisonAndStableDonors() {
        const SubtitleBoxRect movie{7,8,55,56};
        for(bool top:{false,true})for(int fill:{0,1,2,3})for(float blur:{0.0f,4.0f}) {
            std::vector<uint8_t> pixels(64*64*4,255);
            const auto upload=[&](int scene) {
                for(int y=0;y<64;++y)for(int x=0;x<64;++x)for(int c=0;c<3;++c) {
                    const bool inside=x>=7 && x<55 && y>=8 && y<56;
                    pixels[size_t(y*64+x)*4+c]=uint8_t(!inside?(scene==1?255:0):
                        scene==2?(c==1?230:20):40+(x*3+y*5+c*17)%120);
                }
                pl_tex_transfer_params t{};t.tex=inputTexture;t.ptr=pixels.data();Assert::IsTrue(pl_tex_upload(device->gpu,&t));
            };
            const auto mirror=[&](SubtitleBoxRect r){return top?SubtitleBoxRect{r.left,64-r.bottom,r.right,64-r.top}:r;};
            auto g=Geometry();g.acceptedMovie=movie;g.pictureTop=8;g.pictureBottom=56;
            g.source=mirror({16,46,48,62});g.content=g.glyphLines[0]=mirror({24,48,40,54});
            g.destination=mirror({18,44,46,54});g.generatedCleanup=mirror({16,46,48,56});
            g.donorExclusion=g.generatedCleanup;g.generatedCleanupExclusion=g.generatedCleanup;g.donorFromTop=top;g.fromTopBar=top;
            SubtitleGeneratedGrayStyle style;style.blurPixels=blur;style.opacity=0;
            const auto draw=[&](const SubtitleCutPasteGeometry& geometry,int sampleX=32,int sampleY=-1) {
                Assert::IsTrue(BindSubtitleCutPasteHook(hook,geometry,5,input.color.transfer,style,fill,SubtitleCompositionPhase::CleanupOnly));
                pl_frame clean{};Assert::IsTrue(ComposeSubtitleBeforeCrop(preparation,device->gpu,input,hook,&cleanTexture,clean));
                auto target=input;target.planes[0].texture=allOutput;auto params=pl_render_fast_params;params.dither_params=nullptr;
                Assert::IsTrue(pl_render_image(renderer,&clean,&target,&params));
                return Pixel(ReadLinear(allOutput),sampleX,sampleY<0?(top?13:50):sampleY);
            };
            upload(0);const auto reference=draw(g);
            for(int variant=0;variant<6;++variant) {
                auto changed=g;
                changed.donorExclusion=variant==0?SubtitleBoxRect{}:mirror(variant%2?SubtitleBoxRect{10,38,54,56}:SubtitleBoxRect{24,48,40,54});
                if(variant==5)changed.donorExclusion={0,0,64,64};
                changed.generatedCleanup=mirror(variant%2?SubtitleBoxRect{12,44,52,56}:SubtitleBoxRect{24,48,40,54});
                changed.generatedCleanupExclusion=changed.generatedCleanup;
                changed.source=mirror({10,40,54,63});changed.content=changed.glyphLines[0]=mirror({26,48,38,54});
                changed.pictureCapture=changed.content; // Known drawn destination stays fixed.
                changed.pictureTop=3;changed.pictureBottom=61;
                for(int x:{28,32,36})for(int y:{49,50,51}) {
                    const int sy=top?63-y:y;const auto expected=draw(g,x,sy),result=draw(changed,x,sy);
                    for(int c=0;c<3;++c)Assert::IsTrue(std::abs(expected[c]-result[c])<0.004f,
                        L"Same movie and known drawn box must produce identical background despite source/mask estimate changes");
                }
            }
            upload(1);const auto poison=draw(g);
            for(int c=0;c<3;++c)Assert::IsTrue(std::abs(reference[c]-poison[c])<0.004f,L"Outside accepted movie pixels cannot supply background");
            upload(2);const auto current=draw(g);float difference=0;
            for(int c=0;c<3;++c)difference=(std::max)(difference,std::abs(reference[c]-current[c]));
            Assert::IsTrue(difference>0.03f,L"Mapping must use current movie pixels, never cached picture");
            upload(0);auto ar=g;ar.acceptedMovie=top?SubtitleBoxRect{4,8,60,28}:SubtitleBoxRect{4,36,60,56};const auto moved=draw(ar);difference=0;
            for(int c=0;c<3;++c)difference=(std::max)(difference,std::abs(reference[c]-moved[c]));
            Assert::IsTrue(difference>0.002f,L"An accepted movie boundary crossing the local donor must clamp its sampled point");
            auto missing=g;missing.acceptedMovie={};Assert::IsFalse(BindSubtitleCutPasteHook(hook,missing,5,input.color.transfer,style,fill));
        }
    }
    void VerifySurroundMovingTextureDoesNotAmplifySmallFrameChanges() {
        auto g=Geometry();g.source=g.content=g.generatedCleanup={16,24,48,56};
        g.glyphLines[0]={};g.pictureCapture={};g.destination={20,8,44,20};
        g.pictureTop=4;g.pictureBottom=64;g.acceptedMovie={0,4,64,64};
        Assert::IsTrue(BindFixtureHook(hook,g,3,input.color.transfer,{},3,SubtitleCompositionPhase::CleanupOnly));
        std::vector<uint8_t> previousInput;
        std::vector<float> previousOutput,firstOutput;
        float worstGain=0.0f,worstExcess=0.0f;
        for(int frame=0;frame<9;++frame) {
            // Slowly translating texture plus one-code-value sensor/compression
            // noise. Sampling must not turn these tiny changes into large jumps.
            const float phase=frame==8?0.0f:frame*0.035f;
            std::vector<uint8_t> pixels(64*64*4,255);
            for(int y=0;y<64;++y)for(int x=0;x<64;++x)for(int c=0;c<3;++c) {
                const float a=0.43f*(x+phase)+0.17f*y+c*0.7f;
                const float b=0.19f*(x+phase)-0.31f*y+c*0.2f;
                const int noise=frame==0 || frame==8?0:((x*13+y*7+c+frame)%3)-1;
                const int value=int(100+38*std::sin(a)+27*std::cos(b))+noise;
                pixels[(y*64+x)*4+c]=uint8_t(value);
                if(x>=16 && x<48 && y>=24 && y<56)pixels[(y*64+x)*4+c]=255;
            }
            pl_tex_transfer_params up{};up.tex=inputTexture;up.ptr=pixels.data();
            Assert::IsTrue(pl_tex_upload(device->gpu,&up));
            pl_frame clean{};
            Assert::IsTrue(ComposeSubtitleBeforeCrop(preparation,device->gpu,input,hook,&cleanTexture,clean));
            auto target=input;target.planes[0].texture=allOutput;
            auto params=pl_render_fast_params;params.dither_params=nullptr;
            Assert::IsTrue(pl_render_image(renderer,&clean,&target,&params));
            const auto output=ReadLinear(allOutput);
            if(frame==0)firstOutput=output;
            if(frame>0 && frame<8) {
                float inputChange=0.0f,outputChange=0.0f;
                for(size_t i=0;i<pixels.size();++i)
                    inputChange=(std::max)(inputChange,std::abs(int(pixels[i])-int(previousInput[i]))/255.0f);
                for(int y=24;y<56;++y)for(int x=16;x<48;++x)for(int c=0;c<3;++c)
                    outputChange=(std::max)(outputChange,std::abs(Pixel(output,x,y)[c]-Pixel(previousOutput,x,y)[c]));
                worstGain=(std::max)(worstGain,outputChange/(std::max)(inputChange,0.000001f));
                worstExcess=(std::max)(worstExcess,outputChange-inputChange);
            }
            if(frame==8)for(size_t i=0;i<output.size();++i)
                Assert::IsTrue(std::abs(output[i]-firstOutput[i])<0.001f,L"Returning to the original scene must not retain reconstruction history");
            previousInput=std::move(pixels);previousOutput=output;
        }
        Logger::WriteMessage((std::string("moving texture worst temporal gain=")+std::to_string(worstGain)+
            " excess="+std::to_string(worstExcess)).c_str());
        Assert::IsTrue(worstExcess<0.003f,L"Small moving-frame changes must not be amplified into reconstruction shimmer");
    }
    void MeasureSurroundCostAt4K() {
        pl_tex_destroy(device->gpu,&inputTexture);
        pl_tex_params storage{};storage.w=3840;storage.h=2160;
        storage.format=pl_find_named_fmt(device->gpu,"rgba8");storage.sampleable=true;storage.host_writable=true;
        std::vector<uint8_t> pixels(size_t(storage.w)*storage.h*4,100);
        storage.initial_data=pixels.data();inputTexture=pl_tex_create(device->gpu,&storage);
        Assert::IsTrue(inputTexture!=nullptr);input.planes[0].texture=inputTexture;input.crop={0,0,3840,2160};
        auto g=Geometry();g.source=g.content=g.generatedCleanup={1100,1750,2700,1880};
        g.glyphLines[0]={};g.pictureCapture={};g.destination={1100,1450,2700,1580};
        g.pictureTop=280;g.pictureBottom=1880;g.acceptedMovie={0,280,3840,1880};
        SubtitleGeneratedGrayStyle style;style.blurPixels=0;
        for(int fill:{0,2,3}) {
            Assert::IsTrue(BindFixtureHook(hook,g,5,input.color.transfer,style,fill,SubtitleCompositionPhase::CleanupOnly));
            pl_frame clean{};
            for(int i=0;i<3;++i)Assert::IsTrue(ComposeSubtitleBeforeCrop(preparation,device->gpu,input,hook,&cleanTexture,clean));
            pl_gpu_finish(device->gpu);
            const auto start=std::chrono::steady_clock::now();
            for(int i=0;i<20;++i)Assert::IsTrue(ComposeSubtitleBeforeCrop(preparation,device->gpu,input,hook,&cleanTexture,clean));
            pl_gpu_finish(device->gpu);
            const double ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count()/20.0;
            Logger::WriteMessage((std::string("4K warmed full preparation fill=")+std::to_string(fill)+" mean_wall_ms="+std::to_string(ms)).c_str());
        }
    }
    void VerifyStableColorSeamReconstruction(bool top) {
        auto g=Geometry();
        const auto flip=[&](SubtitleBoxRect r) {return top?SubtitleBoxRect{r.left,64-r.bottom,r.right,64-r.top}:r;};
        g.source=g.content=g.generatedCleanup=flip({8,38,56,56});
        // Keep both measured seam rows inside the opaque panel core. CleanupOnly leaves its AA edge to LayerOnly.
        g.glyphLines[0]={};g.pictureCapture={};g.destination=g.generatedCleanup;
        --g.destination.top;++g.destination.bottom;
        g.pictureTop=top?8:0;g.pictureBottom=top?64:56;g.acceptedMovie={0,top?8:0,64,top?64:56};g.fromTopBar=top;
        // A sloping color ramp stands in for a skin/clothing contour. The
        // undamaged frame supplies independent ground truth for the removed area.
        std::vector<uint8_t> pixels(64*64*4,255),truth=pixels;
        for(int y=0;y<64;++y)for(int x=0;x<64;++x) {
            const int row=top?63-y:y;
            const float contour=(std::max)(0.0f,(std::min)(1.0f,0.5f+(x-32.0f-0.5f*(row-38))/48.0f));
            const size_t n=(y*64+x)*4;
            truth[n]=uint8_t(30+150*contour);truth[n+1]=uint8_t(35+85*contour);truth[n+2]=uint8_t(45+30*contour);
            for(int c=0;c<3;++c)pixels[n+c]=truth[n+c];
            if(x>=g.source.left && x<g.source.right && y>=g.source.top && y<g.source.bottom)
                pixels[n]=pixels[n+1]=pixels[n+2]=255; // subtitle poison
            if(y<g.pictureTop || y>=g.pictureBottom)
                pixels[n]=255,pixels[n+1]=0,pixels[n+2]=255; // excluded bar poison
        }
        pl_tex_transfer_params up{};up.tex=inputTexture;up.ptr=pixels.data();
        Assert::IsTrue(pl_tex_upload(device->gpu,&up));
        const auto render=[&](int fill) {
            Assert::IsTrue(BindFixtureHook(hook,g,3,input.color.transfer,{},fill,SubtitleCompositionPhase::CleanupOnly));
            pl_frame clean{};
            Assert::IsTrue(ComposeSubtitleBeforeCrop(preparation,device->gpu,input,hook,&cleanTexture,clean));
            auto target=input;target.planes[0].texture=allOutput;
            auto params=pl_render_fast_params;params.dither_params=nullptr;
            Assert::IsTrue(pl_render_image(renderer,&clean,&target,&params));
            return ReadLinear(allOutput);
        };
        const auto mirror=render(0),surround=render(3);
        double mirrorError=0,surroundError=0,seamError=0;int samples=0,seamSamples=0;
        for(int y=g.source.top;y<g.source.bottom;++y)for(int x=g.source.left;x<g.source.right;++x) {
            const int depth=top?g.source.bottom-1-y:y-g.source.top;
            for(int c=0;c<3;++c) {
                const float expected=truth[(y*64+x)*4+c]/255.0f;
                const float error=std::abs(Pixel(surround,x,y)[c]-expected);
                surroundError+=error;mirrorError+=std::abs(Pixel(mirror,x,y)[c]-expected);++samples;
                if(depth<2 && x>12 && x<52) {seamError+=error;++seamSamples;}
                Assert::IsTrue(std::isfinite(Pixel(surround,x,y)[c]));
            }
        }
        Logger::WriteMessage((std::string("contour top=")+std::to_string(top)+" mirror_mae="+
            std::to_string(mirrorError/samples)+" surround_mae="+std::to_string(surroundError/samples)+
            " seam_mae="+std::to_string(seamError/seamSamples)).c_str());
        Assert::IsTrue(seamError/seamSamples<0.025,L"Unblurred boundary should continue local color with little visible jump");
        // The rejected adaptive contour fit scored better on this still ramp
        // but amplified moving texture/noise by 16x. Require a clean seam and
        // improvement over basic reflection here; temporal non-amplification is
        // the separate acceptance contract for the fixed spatial blend.
        Assert::IsTrue(surroundError<mirrorError,L"Fixed surround blending should improve the ramp over basic reflection");
        // Clean pixels are never feathered with original subtitle pixels.
        for(int y=g.pictureTop;y<g.pictureBottom;++y)for(int x=0;x<64;++x)
            if(x<g.source.left || x>=g.source.right || y<g.source.top || y>=g.source.bottom)
                for(int c=0;c<3;++c)Assert::IsTrue(std::abs(Pixel(surround,x,y)[c]-truth[(y*64+x)*4+c]/255.0f)<0.005f);
    }
    void VerifySurroundDonors(bool barAttached,int spatialFill=2) {
        auto g=Geometry();g.source=g.content=g.generatedCleanup={16,24,48,56};
        // Keep all four colored donor probes inside the opaque panel core, including when a bar borders the panel.
        g.glyphLines[0]={};g.pictureCapture={};g.destination=g.generatedCleanup;
        --g.destination.top;++g.destination.bottom;
        g.pictureTop=4;g.pictureBottom=barAttached?56:64;g.acceptedMovie={0,4,64,barAttached?56:64};
        std::vector<uint8_t> pixels(64*64*4,255);
        for(int y=0;y<64;++y)for(int x=0;x<64;++x) {
            const size_t i=(y*64+x)*4;
            const bool left=x<16,right=x>=48,above=y<24,below=y>=56;
            pixels[i]=right?200:below?180:0;
            pixels[i+1]=above?180:below?180:0;
            pixels[i+2]=left?200:0;
            if(y<g.pictureTop || y>=g.pictureBottom) {
                // Deliberately bright poison in excluded bars: must not become a donor.
                pixels[i]=pixels[i+1]=pixels[i+2]=255;
            }
        }
        pl_tex_transfer_params up{};up.tex=inputTexture;up.ptr=pixels.data();
        Assert::IsTrue(pl_tex_upload(device->gpu,&up));
        const auto signature=hook->signature;
        auto render=[&](int fill) {
            const auto started=std::chrono::steady_clock::now();
            Assert::IsTrue(BindFixtureHook(hook,g,3,input.color.transfer,{},fill,SubtitleCompositionPhase::CleanupOnly));
            Assert::AreEqual(signature,hook->signature,L"Dynamic fill selection must retain parsed shader identity");
            pl_frame clean{};
            Assert::IsTrue(ComposeSubtitleBeforeCrop(preparation,device->gpu,input,hook,&cleanTexture,clean));
            pl_frame target{};target.num_planes=1;target.planes[0].texture=allOutput;target.planes[0].components=4;
            for(int c=0;c<4;++c)target.planes[0].component_mapping[c]=c;
            target.repr=pl_color_repr_rgb;target.repr.alpha=PL_ALPHA_NONE;target.color=input.color;target.crop={0,0,64,64};
            auto params=pl_render_fast_params;params.dither_params=nullptr;
            Assert::IsTrue(pl_render_image(renderer,&clean,&target,&params));
            auto pixels=ReadLinear(allOutput);
            const auto ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-started).count();
            Logger::WriteMessage((std::string("spatial render mode=")+std::to_string(fill)+" wall_ms="+std::to_string(ms)).c_str());
            return pixels;
        };
        const auto mirrored=render(0),blended=render(spatialFill),again=render(spatialFill);
        const auto left=Pixel(blended,16,40),right=Pixel(blended,47,40),top=Pixel(blended,32,24);
        Assert::IsTrue(left[2]>left[0]+0.1f && left[2]>left[1]+0.1f,L"left clean edge must contribute blue");
        Assert::IsTrue(right[0]>right[1]+0.1f && right[0]>right[2]+0.1f,L"right clean edge must contribute red");
        Assert::IsTrue(top[1]>top[0]+0.1f && top[1]>top[2]+0.1f,L"upper clean edge must contribute green");
        const auto bottom=Pixel(blended,32,55);
        if(!barAttached)Assert::IsTrue(bottom[0]>0.4f && bottom[1]>0.4f && bottom[2]<0.1f,L"fourth edge must contribute when real picture is available");
        else Assert::IsTrue(bottom[0]<0.6f && bottom[1]<0.6f && bottom[2]<0.6f,L"bar poison cannot enter reconstruction");
        for(size_t n=0;n<blended.size();++n)Assert::IsTrue(std::isfinite(blended[n]) && std::abs(blended[n]-again[n])<0.001f);
        for(int y=4;y<g.pictureBottom;++y)for(int x=0;x<64;++x)
            if(x<16 || x>=48 || y<24 || y>=56)for(int c=0;c<3;++c)
                Assert::IsTrue(std::abs(Pixel(blended,x,y)[c]-float(pixels[(y*64+x)*4+c])/255)<0.005f,L"spatial fill must not change unrelated picture");
    }
    void VerifyRoundedNativeLipContour(int mode,bool top,bool floating) {
        const auto mirror=[&](SubtitleBoxRect r) {
            return top?SubtitleBoxRect{r.left,64-r.bottom,r.right,64-r.top}:r;
        };
        std::vector<uint8_t> pixels(64*64*4,255);
        const auto contains=[](const SubtitleBoxRect& r,int x,int y) {
            return r.Valid() && x>=r.left && x<r.right && y>=r.top && y<r.bottom;
        };
        const auto glyph=mirror({26,50,38,58});
        std::array<SubtitleBoxRect,6> nativeRows{};
        for(int n=0;n<6;++n) {
            const int inset=(std::max)(0,2-n);
            nativeRows[n]=mirror({12+inset,42+n,52-inset,43+n});
        }
        for(int y=0;y<64;++y)for(int x=0;x<64;++x) {
            bool backing=false;for(const auto& row:nativeRows)backing|=contains(row,x,y);
            const uint8_t value=contains(glyph,x,y)?250:backing?0:y>=16&&y<48?100:0;
            const auto index=size_t(y*64+x)*4;
            pixels[index]=pixels[index+1]=pixels[index+2]=value;
        }
        pl_tex_transfer_params upload{};upload.tex=inputTexture;upload.ptr=pixels.data();
        Assert::IsTrue(pl_tex_upload(device->gpu,&upload));
        AnalysisLumaSource source;source.width=source.height=64;source.generation=2;
        source.data=pixels.data();source.dataBytes=pixels.size();source.rowBytes=64*4;
        source.format=AnalysisLumaFormat::NativeRgb;source.encoding=VideoFrameEncoding::BGRA_8BIT;
        source.colorspace=ColorSpace::REC_709;
        auto preview=std::make_unique<SubtitleBoxPreview>();
        preview->available=true;preview->policyGeneration=7;preview->continuityGeneration=8;
        auto& current=preview->current;
        current.identity={2,2,2,83416,2,3,4};current.identity.analysisDomainKey=9;
        current.width=current.height=64;current.pictureTop=16;current.pictureBottom=48;
        current.analyzed=current.barAuthority=true;current.policyGeneration=7;current.continuityGeneration=8;
        current.barEvidence.available=true;current.barEvidence.top=16;current.barEvidence.bottom=48;
        current.barEvidence.topDepth=current.barEvidence.bottomDepth=16;
        current.barEvidence.topSupport=current.barEvidence.bottomSupport=88;
        current.barEvidence.topBoundarySupport=current.barEvidence.bottomBoundarySupport=32;
        current.barEvidence.topBlackFraction=current.barEvidence.bottomBlackFraction=1;
        current.barEvidence.topFloor=current.barEvidence.bottomFloor=0;
        auto& accepted=current.text;accepted.detected=true;accepted.cue=18;accepted.observations=8;
        accepted.nearBarEligibilityMeasured=accepted.nearBarEligible=true;
        accepted.lineCount=1;accepted.bounds=accepted.anchor=accepted.lineBounds[0]=glyph;
        accepted.signature.fill(0x55);accepted.anchorSignature.fill(0x55);accepted.lineSignatures[0].fill(0x55);
        accepted.capturePanelMeasured=true;
        auto ink=std::make_shared<SubtitleInkSnapshot>();
        ink->width=ink->height=64;ink->step=1;ink->rawEvidenceComplete=ink->paletteValid=true;
        ink->inkFloor=600;ink->rawInk.assign(64,0);ink->ownedInk.assign(64,0);
        for(int y=0;y<64;++y) {
            ink->sourceRows.push_back(y);
            for(int x=0;x<64;++x)if(contains(glyph,x,y)) {
                const size_t bit=size_t(y)*64+x;
                ink->rawInk[bit/64]|=uint64_t{1}<<(bit%64);
                ink->ownedInk[bit/64]|=uint64_t{1}<<(bit%64);
            }
        }
        current.ink=ink;
        const SubtitleBoxPadding padding{2,2,2};const SubtitleBoxRect emptyPanel{};
        auto geometry=ComputeSubtitleCutPaste(glyph,64,64,16,48,padding,4,&emptyPanel,20,&emptyPanel,true);
        geometry=FitSubtitleToVisiblePicture(geometry,{0,16,64,48},4);
        geometry=ApplySubtitleTextReduction(geometry,50,padding,true,floating);
        geometry=PreserveExtendedSubtitleBackingWidth(geometry,padding,!floating);
        Assert::IsTrue(geometry.valid && geometry.extendToBar==!floating);
        const auto proof=ProveCurrentSubtitleBackingLip(source,*preview,accepted,current.identity,7,8,65536,nullptr,&geometry);
        Logger::WriteMessage(proof.reason);
        Assert::IsTrue(proof.valid && proof.roundingRows>0 && proof.cornerPixels>0,
            L"The native sampler must prove a real rounded contour, not a manufactured rectangular certificate.");
        Assert::AreEqual(6u,proof.cleanupRowCount);
        geometry=ApplyCurrentSubtitleBackingLip(geometry,proof,current.identity,7,8);
        SubtitleLayoutAnchor anchor;
        geometry=anchor.Consume(geometry,accepted,*preview,padding,4,floating);
        ConstrainSubtitleCleanupToBacking(geometry);
        Assert::AreEqual(proof.cleanupRowCount,geometry.generatedCleanupRowCount);
        Assert::IsTrue(geometry.generatedCleanup.left>proof.measured.left &&
            geometry.generatedCleanup.right<proof.measured.right,
            L"The legacy common rectangle stays narrower than the independently proved body shoulders.");
        const auto signature=hook->signature;
        SubtitleGeneratedGrayStyle style;style.blurPixels=mode==5?3.0f:0.0f;
        pl_frame all{},clean{},layer{};
        Assert::IsTrue(BindFixtureHook(hook,geometry,mode,input.color.transfer,style,0,SubtitleCompositionPhase::All));
        Assert::IsTrue(ComposeSubtitleBeforeCrop(preparation,device->gpu,input,hook,&allTexture,all));
        Assert::IsTrue(BindFixtureHook(hook,geometry,mode,input.color.transfer,style,0,SubtitleCompositionPhase::CleanupOnly));
        Assert::IsTrue(ComposeSubtitleBeforeCrop(preparation,device->gpu,input,hook,&cleanTexture,clean));
        Assert::IsTrue(BindFixtureHook(hook,geometry,mode,input.color.transfer,style,0,SubtitleCompositionPhase::LayerOnly));
        Assert::IsTrue(ComposeSubtitleLayerBeforeCrop(preparation,device->gpu,input,hook,&layerTexture,layer));
        Assert::AreEqual(signature,hook->signature,L"Current row masks never change the parsed shader identity.");
        const auto target=[&](pl_tex texture) {
            pl_frame result{};result.num_planes=1;result.planes[0].texture=texture;result.planes[0].components=4;
            for(int c=0;c<4;++c)result.planes[0].component_mapping[c]=c;
            result.repr=pl_color_repr_rgb;result.repr.alpha=PL_ALPHA_NONE;
            result.color=input.color;result.color.transfer=PL_COLOR_TRC_LINEAR;result.crop={0,0,64,64};return result;
        };
        auto allTarget=target(allOutput),splitTarget=target(splitOutput);
        auto params=pl_render_fast_params;params.dither_params=nullptr;
        Assert::IsTrue(pl_render_image(renderer,&input,&allTarget,&params));
        Assert::IsTrue(pl_render_image(renderer,&clean,&splitTarget,&params));
        const auto before=ReadLinear(allOutput),after=ReadLinear(splitOutput);
        unsigned repairedShoulders=0,preservedCorners=0;
        for(int y=16;y<48;++y)for(int x=0;x<64;++x) {
            bool inBody=false;for(const auto& row:nativeRows)inBody|=contains(row,x,y);
            for(int c=0;c<3;++c) {
                if(inBody)Assert::IsTrue(Pixel(after,x,y)[c]>0.03f,
                    L"Every current proved black body pixel, including curved shoulders outside the common rectangle, must be repaired.");
                else Assert::IsTrue(std::abs(Pixel(before,x,y)[c]-Pixel(after,x,y)[c])<0.005f,
                    L"The measured bounding box must never erase a live rounded corner or unrelated native picture.");
            }
            repairedShoulders+=inBody&&!contains(proof.cleanup,x,y);
            preservedCorners+=!inBody&&contains(proof.measured,x,y);
        }
        Assert::IsTrue(repairedShoulders>0 && preservedCorners>0);
        pl_overlay overlay{};pl_overlay_part part{};
        overlay.tex=layerTexture;overlay.mode=PL_OVERLAY_NORMAL;overlay.coords=PL_OVERLAY_COORDS_DST_FRAME;
        overlay.repr=layer.repr;overlay.color=layer.color;part.src={0,0,64,64};part.dst={0,0,64,64};
        overlay.parts=&part;overlay.num_parts=1;splitTarget.overlays=&overlay;splitTarget.num_overlays=1;
        Assert::IsTrue(pl_render_image(renderer,&all,&allTarget,&params));
        Assert::IsTrue(pl_render_image(renderer,&clean,&splitTarget,&params));
        const auto direct=ReadLinear(allOutput),split=ReadLinear(splitOutput);
        for(int y=0;y<64;++y)for(int x=0;x<64;++x)for(int c=0;c<3;++c) {
            const float difference=std::abs(Pixel(direct,x,y)[c]-Pixel(split,x,y)[c]);
            if(difference>0.008f) {
                pl_tex_params stagingParams{};stagingParams.w=stagingParams.h=64;
                stagingParams.format=layerTexture->params.format;
                stagingParams.blit_dst=true;stagingParams.host_readable=true;
                pl_tex staging=pl_tex_create(device->gpu,&stagingParams);Assert::IsNotNull(staging);
                pl_tex_blit_params layerCopy{};layerCopy.src=layerTexture;layerCopy.dst=staging;
                pl_tex_blit(device->gpu,&layerCopy);
                const auto layerPixels=ReadLinear(staging);pl_tex_destroy(device->gpu,&staging);
                const auto layerPixel=Pixel(layerPixels,x,y);
                const std::wstring detail=L"rounded contour split mismatch mode="+std::to_wstring(mode)+
                    L" top="+std::to_wstring(top)+L" float="+std::to_wstring(floating)+
                    L" x="+std::to_wstring(x)+L" y="+std::to_wstring(y)+L" channel="+std::to_wstring(c)+
                    L" all="+std::to_wstring(Pixel(direct,x,y)[c])+L" split="+std::to_wstring(Pixel(split,x,y)[c])+
                    L" clean="+std::to_wstring(Pixel(after,x,y)[c])+L" difference="+std::to_wstring(difference)+
                    L" raw_layer_rgba="+std::to_wstring(layerPixel[0])+L","+std::to_wstring(layerPixel[1])+
                    L","+std::to_wstring(layerPixel[2])+L","+std::to_wstring(layerPixel[3])+
                    L" destination="+std::to_wstring(geometry.destination.left)+L","+std::to_wstring(geometry.destination.top)+
                    L"-"+std::to_wstring(geometry.destination.right)+L","+std::to_wstring(geometry.destination.bottom);
                Logger::WriteMessage(detail.c_str());Assert::IsTrue(false,detail.c_str());
            }
        }
        // Exercise the exact temporal row-blit helper on real GPU textures.
        // Immediate copies use native source coordinates; retained packet
        // donors use offsets into the conservative measured envelope.
        struct DonorSurfaces {
            pl_gpu gpu=nullptr;pl_tex full=nullptr,packet=nullptr;
            ~DonorSurfaces() {pl_tex_destroy(gpu,&full);pl_tex_destroy(gpu,&packet);}
        } donor;
        donor.gpu=device->gpu;
        auto donorParams=cleanTexture->params;
        donorParams.w=donorParams.h=64;donorParams.initial_data=nullptr;donorParams.user_data=nullptr;
        donorParams.import_handle=donorParams.export_handle=static_cast<pl_handle_type>(0);
        donorParams.sampleable=donorParams.renderable=donorParams.blit_src=donorParams.blit_dst=true;
        donor.full=pl_tex_create(device->gpu,&donorParams);Assert::IsNotNull(donor.full);
        const float donorColor[4]={0.16f,0.55f,0.85f,1.0f};
        pl_tex_clear(device->gpu,donor.full,donorColor);
        const auto& retained=geometry.generatedCleanupExclusion;
        donorParams.w=retained.right-retained.left;donorParams.h=retained.bottom-retained.top;
        donor.packet=pl_tex_create(device->gpu,&donorParams);Assert::IsNotNull(donor.packet);
        pl_tex_blit_params retain{};retain.src=donor.full;retain.dst=donor.packet;
        retain.src_rc={retained.left,retained.top,0,retained.right,retained.bottom,1};
        retain.dst_rc={0,0,0,donorParams.w,donorParams.h,1};retain.sample_mode=PL_TEX_SAMPLE_NEAREST;
        pl_tex_blit(device->gpu,&retain);
        auto donorFrame=clean;donorFrame.planes[0].texture=donor.full;
        Assert::IsTrue(pl_render_image(renderer,&donorFrame,&allTarget,&params));
        const auto expectedDonor=ReadLinear(allOutput);
        for(bool packetOffsets:{false,true}) {
            Assert::IsTrue(BindFixtureHook(hook,geometry,mode,input.color.transfer,style,0,SubtitleCompositionPhase::CleanupOnly));
            Assert::IsTrue(ComposeSubtitleBeforeCrop(preparation,device->gpu,input,hook,&cleanTexture,clean,true));
            auto temporalTarget=target(splitOutput);
            Assert::IsTrue(pl_render_image(renderer,&clean,&temporalTarget,&params));
            const auto beforeDonor=ReadLinear(splitOutput);
            unsigned blits=0;
            Assert::IsTrue(SubtitleTemporalFill::ForEachCleanupRect(geometry,[&](const SubtitleBoxRect& rect) {
                ++blits;pl_tex_blit_params copy{};
                copy.src=packetOffsets?donor.packet:donor.full;copy.dst=cleanTexture;
                const int dx=packetOffsets?retained.left:0,dy=packetOffsets?retained.top:0;
                copy.src_rc={rect.left-dx,rect.top-dy,0,rect.right-dx,rect.bottom-dy,1};
                copy.dst_rc={rect.left,rect.top,0,rect.right,rect.bottom,1};
                copy.sample_mode=PL_TEX_SAMPLE_NEAREST;pl_tex_blit(device->gpu,&copy);
            }));
            Assert::IsTrue(blits>0);
            Assert::IsTrue(pl_render_image(renderer,&clean,&temporalTarget,&params));
            const auto temporal=ReadLinear(splitOutput);
            for(int y=0;y<64;++y)for(int x=0;x<64;++x) {
                bool inMask=false;
                for(unsigned row=0;row<geometry.generatedCleanupRowCount;++row)
                    inMask|=contains(geometry.generatedCleanupRows[row],x,y);
                for(int c=0;c<3;++c) {
                    const float expected=inMask?Pixel(expectedDonor,x,y)[c]:Pixel(beforeDonor,x,y)[c];
                    Assert::IsTrue(std::abs(Pixel(temporal,x,y)[c]-expected)<0.005f,
                        L"Temporal donor blits must cover every current shoulder/core span and preserve all live corners and unrelated pixels in both coordinate domains.");
                }
            }
        }
        auto malformed=geometry;malformed.generatedCleanupRowCount=129;
        Assert::IsFalse(BindFixtureHook(hook,malformed,mode,input.color.transfer,style));
        malformed=geometry;malformed.generatedCleanupRows[1]=malformed.generatedCleanupRows[0];
        Assert::IsFalse(BindFixtureHook(hook,malformed,mode,input.color.transfer,style));
        malformed=geometry;malformed.generatedCleanupExclusion=geometry.generatedCleanup;
        Assert::IsFalse(BindFixtureHook(hook,malformed,mode,input.color.transfer,style),
            L"A narrow legacy rectangle cannot masquerade as the exclusion envelope of a wider current contour.");
        auto stale=current.identity;++stale.acceptedSequence;
        auto noCurrentMask=ApplyCurrentSubtitleBackingLip(SubtitleCutPasteGeometry{},proof,stale,7,8);
        noCurrentMask.valid=true;
        Assert::IsFalse(BindFixtureHook(hook,noCurrentMask,mode,input.color.transfer,style,0,SubtitleCompositionPhase::CleanupOnly),
            L"Missing accepted movie and known destination cannot authorize optional reconstruction.");
        Assert::AreEqual(signature,hook->signature,L"Disabling a current contour clears dynamic authority without a new shader.");
    }
    void VerifyFreshBackingLipCleanupAndOriginalWidth(int mode,bool top,int reduction,int spatialFill=0,bool transparent=false,bool floating=false,bool brightPicturePadding=false) {
        const auto mirror=[&](SubtitleBoxRect r) {
            return top?SubtitleBoxRect{r.left,64-r.bottom,r.right,64-r.top}:r;
        };
        SubtitleCutPasteGeometry base;
        base.valid=true;base.source=mirror({22,brightPicturePadding?44:50,42,58});base.content=mirror({26,51,38,57});
        base.glyphLines[0]=base.content;base.layoutContent=base.content;
        base.destination=mirror({20,32,44,44});base.pictureTop=16;base.pictureBottom=48;base.acceptedMovie={0,16,64,48};
        base.displayPictureLeft=0;base.displayPictureRight=64;base.displayPictureTop=16;base.displayPictureBottom=48;
        base.placementLimits={0,16,64,48};base.fromTopBar=top;
        base.roundedCorners=false;base.extendToBar=!floating;
        // The centered glyph mapping follows the glyph envelope rather than
        // the source rectangle. Give this fixture enough vertical padding so
        // its transformed destination actually samples the bright picture
        // rows inside the padded source rectangle.
        const SubtitleBoxPadding padding=brightPicturePadding?
            SubtitleBoxPadding{6,8,8}:SubtitleBoxPadding{6,2,2};
        SubtitleGeneratedGrayStyle style;
        if(transparent) {
            style.opacity=0;style.blurPixels=0;style.borderOpacity=0;style.maxLuminance=1;
            style.textColor={1.0f,1.0f,0.0f};
        }
        base=ApplySubtitleTextReduction(base,reduction,padding,false,floating);
        SubtitleBoxPreview preview;preview.available=true;preview.policyGeneration=7;preview.continuityGeneration=8;
        preview.current.identity={2,2,2,83416,2,3,4};preview.current.width=preview.current.height=64;
        preview.current.pictureTop=16;preview.current.pictureBottom=48;preview.current.analyzed=preview.current.barAuthority=true;
        auto& text=preview.current.text;text.detected=true;text.cue=15;text.observations=20;
        text.lineCount=1;text.bounds=text.anchor=text.lineBounds[0]=base.content;
        text.signature.fill(0x55);text.anchorSignature.fill(0x55);text.lineSignatures[0].fill(0x55);
        SubtitleLayoutAnchor finalAnchor;
        Assert::IsTrue(base.valid && !base.pictureCapture.Valid() && !base.pictureIntrusion && !base.generatedCleanup.Valid());
        const auto original=base;
        base=PreserveExtendedSubtitleBackingWidth(base,padding,!floating);
        if(!floating)Assert::AreEqual(24,base.destination.right-base.destination.left,
            L"Explicit extension keeps the original twelve-pixel glyph envelope plus both native paddings, at every reduction.");
        Assert::AreEqual(original.glyphScale,base.glyphScale);Assert::AreEqual(original.glyphTranslateX,base.glyphTranslateX);
        Assert::AreEqual(original.glyphTranslateY,base.glyphTranslateY);
        // Geometry-to-shader integration isolates a trusted finite proof here;
        // the separate native proof suite validates the detector, pixels and budgets.
        CurrentSubtitleBackingLipProof proof;proof.valid=true;proof.identity=preview.current.identity;
        proof.policyGeneration=7;proof.continuityGeneration=8;proof.width=proof.height=64;
        proof.pictureTop=16;proof.pictureBottom=48;proof.fromTopBar=top;
        proof.measured=proof.cleanup=proof.blackInterior=mirror({20,45,44,48});
        proof.bodyRowCount=proof.cleanupRowCount=3;
        for(unsigned row=0;row<3;++row) {
            const int y=top?proof.measured.top+int(row):proof.measured.bottom-1-int(row);
            proof.bodyRows[row]=proof.cleanupRows[row]={20,y,44,y+1};
        }
        auto geometry=ApplyCurrentSubtitleBackingLip(base,proof,preview.current.identity,7,8);
        geometry=finalAnchor.Consume(geometry,text,preview,padding,4,floating);
        ConstrainSubtitleCleanupToBacking(geometry);
        Assert::IsTrue(geometry.generatedCleanup.Valid() && !geometry.pictureCapture.Valid() && !geometry.pictureIntrusion);
        Assert::AreEqual(base.source.left,geometry.source.left);Assert::AreEqual(base.source.right,geometry.source.right);
        Assert::AreEqual(base.content.left,geometry.content.left);Assert::AreEqual(base.content.right,geometry.content.right);
        for(int i=0;i<3;++i) {
            Assert::AreEqual(base.glyphLines[i].top,geometry.glyphLines[i].top);
            Assert::AreEqual(base.glyphLines[i].bottom,geometry.glyphLines[i].bottom);
        }
        std::vector<uint8_t> pixels(64*64*4,255);
        auto upload=[&](bool lip) {
            for(int y=0;y<64;++y)for(int x=0;x<64;++x) {
                const auto inside=[&](SubtitleBoxRect r) {return x>=r.left && x<r.right && y>=r.top && y<r.bottom;};
                const bool glyph=inside(geometry.content);
                const bool brightPadding=brightPicturePadding && inside(base.source) && y>=16 && y<48;
                const uint8_t value=glyph?250:lip&&inside(proof.measured)?0:brightPadding?250:y>=16&&y<48?80:0;
                const size_t i=(y*64+x)*4;pixels[i]=pixels[i+1]=pixels[i+2]=value;
            }
            pl_tex_transfer_params transfer{};transfer.tex=inputTexture;transfer.ptr=pixels.data();
            Assert::IsTrue(pl_tex_upload(device->gpu,&transfer));
        };
        const auto target=[&](pl_tex texture) {
            pl_frame output{};output.num_planes=1;output.planes[0].texture=texture;output.planes[0].components=4;
            for(int c=0;c<4;++c)output.planes[0].component_mapping[c]=c;
            output.repr=pl_color_repr_rgb;output.repr.alpha=PL_ALPHA_NONE;
            output.color=input.color;output.color.transfer=PL_COLOR_TRC_LINEAR;output.crop={0,0,64,64};return output;
        };
        auto params=pl_render_fast_params;params.dither_params=nullptr;
        auto beforeTarget=target(allOutput),afterTarget=target(splitOutput);
        upload(true);pl_frame clean{};
        Assert::IsTrue(BindFixtureHook(hook,geometry,mode,input.color.transfer,style,spatialFill,SubtitleCompositionPhase::CleanupOnly));
        Assert::IsTrue(ComposeSubtitleBeforeCrop(preparation,device->gpu,input,hook,&cleanTexture,clean));
        Assert::IsTrue(pl_render_image(renderer,&input,&beforeTarget,&params));
        Assert::IsTrue(pl_render_image(renderer,&clean,&afterTarget,&params));
        const auto before=ReadLinear(allOutput),after=ReadLinear(splitOutput);
        for(int y=16;y<48;++y)for(int x=0;x<64;++x)for(int c=0;c<3;++c) {
            const auto& lip=proof.measured;const bool inside=x>=lip.left&&x<lip.right&&y>=lip.top&&y<lip.bottom;
            if(inside) {
                const float value=Pixel(after,x,y)[c];
                // Both modes reconstruct the vacated native picture. Black mode owns only the relocated backdrop color.
                const bool repaired=value>0.02f;
                if(!repaired) {
                    const auto message=std::wstring(L"lip cleanup mode=")+std::to_wstring(mode)+L" fill="+std::to_wstring(spatialFill)+L" top="+std::to_wstring(top)+
                        L" reduction="+std::to_wstring(reduction)+L" x="+std::to_wstring(x)+L" y="+std::to_wstring(y)+
                        L" channel="+std::to_wstring(c)+L" value="+std::to_wstring(value)+
                        L" before="+std::to_wstring(Pixel(before,x,y)[c]);
                    Logger::WriteMessage(message.c_str());Assert::IsTrue(repaired,message.c_str());
                }
            }
            else Assert::IsTrue(std::abs(Pixel(before,x,y)[c]-Pixel(after,x,y)[c])<0.005f,
                L"Fresh lip proof cannot modify unrelated native picture pixels.");
        }
        for(int y=geometry.content.top;y<geometry.content.bottom;++y)
            for(int x=geometry.content.left;x<geometry.content.right;++x)
                Assert::IsTrue(Pixel(after,x,y)[0]<0.001f,L"Original bar glyph erasure remains the unchanged exact content path.");
        pl_frame layer{};
        Assert::IsTrue(BindFixtureHook(hook,geometry,mode,input.color.transfer,style,spatialFill,SubtitleCompositionPhase::LayerOnly));
        Assert::IsTrue(ComposeSubtitleLayerBeforeCrop(preparation,device->gpu,input,hook,&layerTexture,layer));
        pl_tex_params stagingParams{};stagingParams.w=stagingParams.h=64;stagingParams.format=layerTexture->params.format;
        stagingParams.blit_dst=true;stagingParams.host_readable=true;
        pl_tex staging=pl_tex_create(device->gpu,&stagingParams);Assert::IsNotNull(staging);
        pl_tex_blit_params copy{};copy.src=layerTexture;copy.dst=staging;pl_tex_blit(device->gpu,&copy);
        const auto layerPixels=ReadLinear(staging);pl_tex_destroy(device->gpu,&staging);
        const int centerY=(geometry.destination.top+geometry.destination.bottom)/2;
        if(transparent) {
            if(brightPicturePadding && reduction==0) {
                unsigned sampledBrightPicturePadding=0;
                for(int y=geometry.destination.top;y<geometry.destination.bottom;++y)
                    for(int x=geometry.destination.left;x<geometry.destination.right;++x) {
                        const float sourceX=(float(x)+0.5f-geometry.glyphTranslateX)/geometry.glyphScale;
                        const float sourceY=(float(y)+0.5f-geometry.glyphTranslateY)/geometry.glyphScale;
                        const auto& line=geometry.glyphLines[0];
                        const auto contains=[](const SubtitleBoxRect& r,float px,float py) {
                            return r.Valid() && px>=r.left && px<r.right && py>=r.top && py<r.bottom;
                        };
                        const bool insideSourcePadding=sourceX>=base.source.left && sourceX<base.source.right &&
                            sourceY>=base.source.top && sourceY<base.source.bottom &&
                            !(sourceX>=line.left && sourceX<line.right && sourceY>=line.top && sourceY<line.bottom);
                        const bool brightInputPixel=insideSourcePadding && sourceY>=16.0f && sourceY<48.0f &&
                            !contains(proof.measured,sourceX,sourceY);
                        if(brightInputPixel) {
                            ++sampledBrightPicturePadding;
                            Assert::IsTrue(Pixel(layerPixels,x,y)[3]<0.001f,
                                L"Bright live picture inside source padding must not become relocated glyphs");
                        }
                    }
                Assert::IsTrue(sampledBrightPicturePadding>0,
                    L"The shader-equivalent transform must sample bright picture pixels in source padding");
            }
            for(int y=geometry.destination.top;y<geometry.destination.bottom;++y) {
                Assert::IsTrue(Pixel(layerPixels,geometry.destination.left+1,y)[3]<0.001f);
                Assert::IsTrue(Pixel(layerPixels,geometry.destination.right-1,y)[3]<0.001f);
            }
            // Direct composition must repair the old cap just as CleanupOnly
            // does, while the new yellow glyph layer leaves its gutters clear.
            Assert::IsTrue(BindFixtureHook(hook,geometry,mode,input.color.transfer,style,spatialFill,SubtitleCompositionPhase::All));
            pl_frame all{};
            Assert::IsTrue(ComposeSubtitleBeforeCrop(preparation,device->gpu,input,hook,&allTexture,all));
            Assert::IsTrue(pl_render_image(renderer,&all,&beforeTarget,&params));
            const auto full=ReadLinear(allOutput);
            for(int y=proof.measured.top;y<proof.measured.bottom;++y)
                for(int x=proof.measured.left;x<proof.measured.right;++x)for(int c=0;c<3;++c)
                    Assert::IsTrue(std::abs(Pixel(full,x,y)[c]-Pixel(after,x,y)[c])<0.005f,
                        L"Transparent direct composition must preserve the independently repaired source backing");
        } else for(int x=geometry.destination.left+1;x<geometry.destination.right-1;++x)
            Assert::IsTrue(Pixel(layerPixels,x,centerY)[3]>0.999f,L"Reduced text must retain the original-size opaque backing span.");
        Assert::IsTrue(Pixel(layerPixels,3,32)[3]<0.001f);
        if(mode==3)for(int c=0;c<3;++c) {
            // The layer stores source-transfer RGB, while style colors are linear.
            const float linear=style.color[c];
            const float expected=linear<=0.0031308f?12.92f*linear:1.055f*std::pow(linear,1.0f/2.4f)-0.055f;
            Assert::IsTrue(std::abs(Pixel(layerPixels,geometry.destination.left+1,centerY)[c]-expected)<0.001f,
                L"Black mode reconstructs the old lip while the relocated backdrop keeps its configured color.");
        }
        if(transparent && floating && !top && !reduction && !brightPicturePadding) {
            // Acquiring the float before a lip is proved fixes a smaller display box.
            SubtitleLayoutAnchor early;
            const auto first=early.Consume(base,text,preview,padding,4,floating);
            auto later=preview;
            ++later.current.identity.acceptedSequence;++later.current.identity.sourceFrameNumber;
            later.current.identity.captureTimestamp+=41708;
            auto laterProof=proof;laterProof.identity=later.current.identity;
            auto late=ApplyCurrentSubtitleBackingLip(base,laterProof,later.current.identity,7,8);
            Assert::IsTrue(late.generatedCleanup.Valid());
            late=early.Consume(late,text,later,padding,4,floating);
            Assert::AreEqual(first.destination.bottom,late.destination.bottom);
            Assert::IsTrue(ConstrainSubtitleCleanupToBacking(late) && !late.generatedCleanup.Valid());
            Assert::IsTrue(BindFixtureHook(hook,late,mode,input.color.transfer,style,spatialFill,SubtitleCompositionPhase::CleanupOnly));
            Assert::IsTrue(ComposeSubtitleBeforeCrop(preparation,device->gpu,input,hook,&cleanTexture,clean));
            Assert::IsTrue(pl_render_image(renderer,&clean,&afterTarget,&params));
            const auto latePixels=ReadLinear(splitOutput);
            for(int y=proof.measured.top;y<proof.measured.bottom;++y)for(int x=proof.measured.left;x<proof.measured.right;++x)
                for(int c=0;c<3;++c)Assert::IsTrue(std::abs(Pixel(latePixels,x,y)[c]-Pixel(before,x,y)[c])<0.005f,
                    L"Late proof outside the acquired floating backing must preserve the native picture.");
        }
        auto nextIdentity=preview.current.identity;++nextIdentity.acceptedSequence;++nextIdentity.sourceFrameNumber;
        nextIdentity.captureTimestamp+=41708;upload(false);
        const auto noLip=ApplyCurrentSubtitleBackingLip(base,proof,nextIdentity,7,8);
        Assert::IsFalse(noLip.generatedCleanup.Valid());
        Assert::IsTrue(BindFixtureHook(hook,noLip,mode,input.color.transfer,style,spatialFill,SubtitleCompositionPhase::CleanupOnly));
        Assert::IsTrue(ComposeSubtitleBeforeCrop(preparation,device->gpu,input,hook,&cleanTexture,clean));
        Assert::IsTrue(pl_render_image(renderer,&input,&beforeTarget,&params));
        Assert::IsTrue(pl_render_image(renderer,&clean,&afterTarget,&params));
        const auto freshBefore=ReadLinear(allOutput),freshAfter=ReadLinear(splitOutput);
        for(int y=proof.measured.top;y<proof.measured.bottom;++y)for(int x=proof.measured.left;x<proof.measured.right;++x)
            for(int c=0;c<3;++c)Assert::IsTrue(std::abs(Pixel(freshBefore,x,y)[c]-Pixel(freshAfter,x,y)[c])<0.005f,
                L"A next source with no lip cannot reuse the old source cleanup or erase its current picture.");
    }

    void VerifyBlurBackdropExcludesCurrentSourceGlyphs(bool top,bool pending,int edge,bool crossing,bool disputed=false) {
        const auto mirror=[&](SubtitleBoxRect r) {
            return top ? SubtitleBoxRect{r.left,64-r.bottom,r.right,64-r.top}:r;
        };
        SubtitleCutPasteGeometry g{};g.valid=true;g.sourceSupportRequired=true;
        g.pendingGlyphsOnly=pending;g.pictureTop=16;g.pictureBottom=48;g.acceptedMovie={0,16,64,48};
        const auto sourceRect=[&](SubtitleBoxRect r) {
            if(crossing){r.top-=5;r.bottom-=5;}
            return mirror(r);
        };
        g.source=sourceRect(edge==1?SubtitleBoxRect{0,50,20,62}:edge==2?
            SubtitleBoxRect{44,50,64,62}:edge==3?SubtitleBoxRect{0,50,64,62}:SubtitleBoxRect{18,50,46,62});
        const auto glyph=sourceRect(edge==1?SubtitleBoxRect{0,52,14,58}:edge==2?
            SubtitleBoxRect{50,52,64,58}:edge==3?SubtitleBoxRect{0,52,64,58}:SubtitleBoxRect{24,52,40,58});
        // Tight capture deliberately puts strokes at the old side-donor positions.
        g.content=g.pictureCapture=g.glyphLines[0]=glyph;
        if(disputed) {
            g.sourceSupportRequired=false;
            // On the permissive path a connected stroke at the physical edge
            // remains eligible beyond the worker's measured card.
            g.pictureCapture=mirror({glyph.left,40,glyph.right,46});
        }
        if(crossing)g.generatedCleanup={glyph.left,(std::max)(16,glyph.top),glyph.right,(std::min)(48,glyph.bottom)};
        g.destination=mirror({16,32,48,48});g.glyphScale=1;
        g.glyphTranslateX=0.25f;g.glyphTranslateY=top?16.0f:-16.0f;
        g.centeredGlyphMapping=true;g.fromTopBar=top;g.roundedCorners=true;g.extendToBar=true;
        SubtitleGeneratedGrayStyle style;style.blurPixels=30;style.opacity=0.65f;
        style.maxLuminance=0.25f;style.textColor={0.0f,0.0f,0.0f};
        Assert::AreEqual(2.0f,ComputeSubtitleGaussianRegion(g,5,style.blurPixels).step);
        const auto render=[&](bool withGlyph,uint8_t pictureValue=80) {
            std::vector<uint8_t> pixels(64*64*4,255);
            for(int y=0;y<64;++y)for(int x=0;x<64;++x) {
                const bool ink=x>=glyph.left && x<glyph.right && y>=glyph.top && y<glyph.bottom;
                const uint8_t value=withGlyph && ink?250:y>=16 && y<48?pictureValue:0;
                const size_t i=(y*64+x)*4;pixels[i]=pixels[i+1]=pixels[i+2]=value;
            }
            pl_tex_transfer_params upload{};upload.tex=inputTexture;upload.ptr=pixels.data();
            Assert::IsTrue(pl_tex_upload(device->gpu,&upload));
            Assert::IsTrue(BindFixtureHook(hook,g,5,input.color.transfer,style,3,SubtitleCompositionPhase::LayerOnly));
            pl_frame layer{};
            Assert::IsTrue(ComposeSubtitleLayerBeforeCrop(preparation,device->gpu,input,hook,&layerTexture,layer));
            return ReadPreparedRaster(layer);
        };
        const auto withGlyph=render(true),withoutGlyph=render(false);
        const bool checkMovie=!top && !pending && edge==1 && crossing;
        const auto changedMovie=checkMovie?render(false,125):std::vector<float>{};
        unsigned checked=0;float worst=0,movieDifference=0;
        const float glyphTop=float(glyph.top)+g.glyphTranslateY;
        const float glyphBottom=float(glyph.bottom)+g.glyphTranslateY;
        for(int y=g.destination.top+2;y<g.destination.bottom-2;++y)
            for(int x=g.destination.left+2;x<g.destination.right-2;++x) {
                // Tinting glyphs black does not remove their alpha. Compare only
                // backdrop pixels, outside the translated glyph/filter footprint.
                if(y+0.5f>glyphTop-2 && y+0.5f<glyphBottom+2)continue;
                const auto a=Pixel(withGlyph,x,y),b=Pixel(withoutGlyph,x,y);
                if(a[3]<0.5f || b[3]<0.5f)continue;
                for(int c=0;c<3;++c)worst=(std::max)(worst,std::abs(a[c]-b[c]));
                if(checkMovie)movieDifference=(std::max)(movieDifference,
                    std::abs(Pixel(changedMovie,x,y)[0]-b[0]));
                ++checked;
            }
        Assert::IsTrue(checked>0,L"Backdrop control must inspect visible non-glyph pixels");
        const auto message=std::wstring(L"Source glyph leaked into blur: top=")+std::to_wstring(top)+
            L" pending="+std::to_wstring(pending)+L" edge="+std::to_wstring(edge)+L" crossing="+std::to_wstring(crossing)+L" difference="+std::to_wstring(worst);
        Assert::IsTrue(worst<0.0006f,message.c_str());
        if(checkMovie)Assert::IsTrue(movieDifference>0.005f,
            L"Blurred backing must respond to the current movie around the same glyph");
    }

    static float GeneratedBackingPanelDistance(const SubtitleCutPasteGeometry& g,float x,float y) {
        const float radius=g.roundedCorners?std::min(28.0f,
            std::min(float(g.destination.right-g.destination.left),
                float(g.destination.bottom-g.destination.top))*0.18f):0.0f;
        const float panelLeft=float(g.destination.left)-6.0f;
        const float panelRight=float(g.destination.right)+6.0f;
        float panelTop=float(g.destination.top),panelBottom=float(g.destination.bottom);
        const bool fromTop=g.fromTopBar,attached=g.extendToBar;
        const int displayTop=g.displayPictureBottom>g.displayPictureTop?g.displayPictureTop:g.pictureTop;
        const int displayBottom=g.displayPictureBottom>g.displayPictureTop?g.displayPictureBottom:g.pictureBottom;
        if(attached&&fromTop)panelTop=float((std::min)(g.destination.top,displayTop)-2);
        if(attached&&!fromTop)panelBottom=float((std::max)(g.destination.bottom,displayBottom)+2);
        const bool clippedTop=!fromTop&&g.destination.top<=displayTop;
        const bool clippedBottom=fromTop&&g.destination.bottom>=displayBottom;
        const float squareExtension=(std::max)(2.0f*radius,2.0f);
        const float loY=panelTop-(((attached&&fromTop)||clippedTop)?squareExtension:0.0f);
        const float hiY=panelBottom+(((attached&&!fromTop)||clippedBottom)?squareExtension:0.0f);
        const float halfX=(panelRight-panelLeft)*0.5f,halfY=(hiY-loY)*0.5f;
        const float centerX=(panelLeft+panelRight)*0.5f,centerY=(loY+hiY)*0.5f;
        const float qx=std::abs(x-centerX)-(halfX-radius);
        const float qy=std::abs(y-centerY)-(halfY-radius);
        return std::sqrt((std::max)(qx,0.0f)*(std::max)(qx,0.0f)+
            (std::max)(qy,0.0f)*(std::max)(qy,0.0f))+
            (std::min)((std::max)(qx,qy),0.0f)-radius;
    }

    std::vector<uint8_t> GeneratedBackingSource(bool top,int frame) const {
        const auto mirror=[&](SubtitleBoxRect r) {
            return top?r:SubtitleBoxRect{r.left,64-r.bottom,r.right,64-r.top};
        };
        const auto card=mirror({18,28,46,46}),glyph=mirror({22,33,42,41});
        std::vector<uint8_t> pixels(64*64*4,255);
        for(int y=0;y<64;++y)for(int x=0;x<64;++x) {
            const size_t i=size_t(y*64+x)*4;
            if(y<16||y>=48)pixels[i]=pixels[i+1]=pixels[i+2]=12;
            else {
                pixels[i]=uint8_t(58+(x*3+y*2+frame*19)%145);
                pixels[i+1]=uint8_t(52+(x+y*5+frame*23)%151);
                pixels[i+2]=uint8_t(48+(x*2+y*3+frame*13)%157);
            }
            if(x>=card.left&&x<card.right&&y>=card.top&&y<card.bottom)
                pixels[i]=pixels[i+1]=pixels[i+2]=2;
            if(x>=glyph.left&&x<glyph.right&&y>=glyph.top&&y<glyph.bottom)
                pixels[i]=pixels[i+1]=pixels[i+2]=245;
            pixels[i+3]=255;
        }
        return pixels;
    }

    void VerifyGeneratedBackingCleanupUsesExactRoundedPanel(bool top,
        SubtitleCompositionPhase phase) {
        const auto mirror=[&](SubtitleBoxRect r) {
            return top?r:SubtitleBoxRect{r.left,64-r.bottom,r.right,64-r.top};
        };
        const SubtitleBoxRect originalCard=mirror({18,28,46,46});
        const SubtitleBoxRect content=mirror({22,33,42,41});
        SubtitleCutPasteGeometry g{};g.valid=true;g.acceptedMovie={0,16,64,48};
        g.pictureTop=16;g.pictureBottom=48;g.placementLimits=g.acceptedMovie;
        g.displayPictureLeft=0;g.displayPictureRight=64;
        g.displayPictureTop=16;g.displayPictureBottom=48;
        g.destination=top?SubtitleBoxRect{16,24,48,48}:SubtitleBoxRect{16,16,48,40};
        g.source=originalCard;g.content=content;g.pictureCapture=originalCard;g.glyphLines[0]=content;
        g.fromTopBar=top;g.roundedCorners=true;g.extendToBar=false;
        g.centeredGlyphMapping=true;g.glyphScale=0.5f;
        g.glyphTranslateX=(g.destination.left+g.destination.right)*0.5f-
            g.glyphScale*(content.left+content.right)*0.5f;
        g.glyphTranslateY=(g.destination.top+g.destination.bottom)*0.5f-
            g.glyphScale*(content.top+content.bottom)*0.5f;
        // Deliberately broader than both the measured source card and the new
        // panel. The pixel writer must intersect it with the rounded silhouette.
        g.generatedCleanup=top?SubtitleBoxRect{8,18,56,48}:SubtitleBoxRect{8,16,56,46};
        g.generatedCleanupExclusion=g.generatedCleanup;
        g.donorExclusion=originalCard; // Keep this a write-mask test, not donor admission.
        const auto backing=SubtitleGeneratedBackingBounds(g);
        Assert::IsTrue(backing.Valid());
        Assert::IsTrue(backing.left<=originalCard.left&&backing.right>=originalCard.right&&
            backing.top<=originalCard.top&&backing.bottom>=originalCard.bottom,
            L"the reduced text remains covered at the original source-card position");

        SubtitleGeneratedGrayStyle style;style.blurPixels=30.0f;style.opacity=0.65f;
        style.maxLuminance=1.0f;style.borderOpacity=0.0f;style.borderWidth=0.0f;
        const auto render=[&](int sourceIndex) {
            auto pixels=GeneratedBackingSource(top,sourceIndex);
            pl_tex_transfer_params upload{};upload.tex=inputTexture;upload.ptr=pixels.data();
            Assert::IsTrue(pl_tex_upload(device->gpu,&upload),L"generated backing source upload failed");
            const auto current=ReadPreparedRaster(input);
            Assert::IsTrue(BindFixtureHook(hook,g,5,input.color.transfer,style,3,phase),
                L"generated backing hook bind failed");
            pl_frame composed{};
            if(phase==SubtitleCompositionPhase::LayerOnly)
                Assert::IsTrue(ComposeSubtitleLayerBeforeCrop(preparation,device->gpu,input,hook,&layerTexture,composed));
            else
                Assert::IsTrue(ComposeSubtitleBeforeCrop(preparation,device->gpu,input,hook,
                    phase==SubtitleCompositionPhase::All?&allTexture:&cleanTexture,composed));
            return std::make_pair(current,ReadPreparedRaster(composed));
        };
        const auto first=render(0),second=render(1);
        unsigned untouched=0,roundedCorners=0;
        for(int y=16;y<48;++y)for(int x=0;x<64;++x) {
            const float px=float(x)+0.5f,py=float(y)+0.5f;
            const bool inBounds=px>=backing.left&&px<backing.right&&py>=backing.top&&py<backing.bottom;
            const float distance=GeneratedBackingPanelDistance(g,px,py);
            const bool inMask=inBounds&&distance<0.75f;
            if(!inMask) {
                for(const auto* result:{&first,&second}) {
                    const auto before=Pixel(result->first,x,y),after=Pixel(result->second,x,y);
                    if(phase==SubtitleCompositionPhase::LayerOnly)
                        Assert::IsTrue(after[3]<0.001f,
                            L"the generated layer has zero alpha outside the exact rounded mask");
                    else for(int c=0;c<3;++c)
                        Assert::IsTrue(std::abs(before[c]-after[c])<0.005f,
                            L"blur and broad cleanup estimates cannot modify pixels outside the panel mask");
                }
                if(inBounds&&distance>=0.75f)++roundedCorners;
                ++untouched;
            }
        }
        Assert::IsTrue(untouched>0&&roundedCorners>0,
            L"the fixture must check live pixels beyond the panel and in rounded corners");
        if(phase!=SubtitleCompositionPhase::LayerOnly) {
            const int backingY=top?38:25;
            const auto repaired=Pixel(first.second,32,backingY);
            Assert::IsTrue(repaired[0]>0.02f&&repaired[1]>0.02f&&repaired[2]>0.02f,
                L"cleanup must repair the current black source backing inside the rounded panel");
            const auto next=Pixel(second.second,32,backingY);
            Assert::IsTrue(std::abs(repaired[0]-next[0])+std::abs(repaired[1]-next[1])+std::abs(repaired[2]-next[2])>0.002f,
                L"the same cue must use changed current-source pixels without changing its box");
        }
    }

    std::vector<float> ReadPreparedRaster(pl_frame composed) {
        composed.crop={0,0,64,64};composed.rotation=PL_ROTATION_0;
        pl_frame target{};target.num_planes=1;target.planes[0].texture=allOutput;
        target.planes[0].components=4;
        for(int c=0;c<4;++c)target.planes[0].component_mapping[c]=c;
        target.repr=pl_color_repr_rgb;target.repr.alpha=PL_ALPHA_INDEPENDENT;
        target.color=input.color;target.color.transfer=PL_COLOR_TRC_LINEAR;
        target.crop={0,0,64,64};
        auto params=pl_render_fast_params;params.dither_params=nullptr;
        params.background=PL_CLEAR_SKIP;params.background_transparency=1.0f;
        Assert::IsTrue(pl_render_image(renderer,&composed,&target,&params),L"Prepared raster readback failed");
        return ReadLinear(allOutput);
    }
    void VerifyOpaquePreparationCoverage() {
        const auto original=input;
        input.repr.alpha=PL_ALPHA_NONE;
        input.crop={4,8,60,56};input.rotation=PL_ROTATION_90;
        auto geometry=Geometry();geometry.valid=false;
        for(int phase=0;phase<3;++phase) {
            const auto* selectedHook=phase==2?nullptr:hook;
            Assert::IsTrue(BindFixtureHook(hook,geometry,3,input.color.transfer,{},
                0,phase==1?SubtitleCompositionPhase::CleanupOnly:SubtitleCompositionPhase::All),
                L"Opaque coverage hook binding failed");
            std::vector<float> opaque;
            for(int alpha:{255,0,127}) {
                std::vector<uint8_t> pixels(64*64*4);
                for(int y=0;y<64;++y)for(int x=0;x<64;++x) {
                    const size_t i=(y*64+x)*4;
                    pixels[i]=uint8_t(40+x);pixels[i+1]=uint8_t(50+y);
                    pixels[i+2]=uint8_t(60+(x+y)/2);pixels[i+3]=uint8_t(alpha);
                }
                pl_tex_transfer_params upload{};upload.tex=inputTexture;upload.ptr=pixels.data();
                Assert::IsTrue(pl_tex_upload(device->gpu,&upload),L"Opaque coverage upload failed");
                if(alpha!=255 || phase!=0) {
                    const float poison[]={17.0f,-11.0f,31.0f,0.25f};
                    Assert::IsTrue(allTexture->params.blit_dst,L"Destination poison requires the production temporal-copy surface option");
                    pl_tex_clear(device->gpu,allTexture,poison);
                }
                pl_frame composed{};
                Assert::IsTrue(RenderSubtitleFullRaster(preparation,device->gpu,input,selectedHook,
                    &allTexture,composed,false,true),L"Opaque HLG preparation failed");
                Assert::IsTrue(composed.repr.alpha==PL_ALPHA_NONE && composed.rotation==input.rotation &&
                    composed.crop.x0==input.crop.x0 && composed.crop.y0==input.crop.y0 &&
                    composed.crop.x1==input.crop.x1 && composed.crop.y1==input.crop.y1,
                    L"Full-raster preparation must restore opaque source crop/rotation");
                Assert::IsTrue(composed.color.transfer==input.color.transfer &&
                    composed.color.primaries==input.color.primaries &&
                    composed.color.hdr.min_luma==input.color.hdr.min_luma &&
                    composed.color.hdr.max_luma==input.color.hdr.max_luma,
                    L"Preparation must retain source transfer and HDR metadata");
                const auto output=ReadPreparedRaster(composed);
                for(int y=0;y<64;++y)for(int x=0;x<64;++x) {
                    const auto p=Pixel(output,x,y);
                    for(float value:p)Assert::IsTrue(std::isfinite(value),L"Preparation produced a non-finite pixel");
                    Assert::IsTrue(p[0]>0.0001f && p[1]>0.0001f && p[2]>0.0001f &&
                        std::abs(p[3]-1.0f)<0.001f,L"All native pixels, including outside the selected crop, must be written opaque");
                }
                if(alpha==255)opaque=output;
                else for(size_t i=0;i<output.size();++i)
                    Assert::IsTrue(std::abs(output[i]-opaque[i])<0.001f,
                        L"Opaque source metadata must ignore stored alpha and overwrite poisoned destination pixels");
            }
        }
        input=original;
    }
    std::vector<float> ReadPreparedEncoded(const pl_frame& composed) {
        const auto texture=composed.planes[0].texture;
        Assert::IsTrue(texture && texture->params.blit_src,L"Encoded readback requires the production copy-source surface option");
        pl_tex_params storage{};storage.w=texture->params.w;storage.h=texture->params.h;
        storage.format=texture->params.format;storage.blit_dst=true;storage.host_readable=true;
        auto staging=pl_tex_create(device->gpu,&storage);
        Assert::IsNotNull(staging,L"Encoded preparation readback allocation failed");
        pl_tex_blit_params copy{};copy.src=texture;copy.dst=staging;
        pl_tex_blit(device->gpu,&copy);
        const auto pixels=ReadLinear(staging);pl_tex_destroy(device->gpu,&staging);
        return pixels;
    }
    void VerifyRealSourceAlphaRemainsComposited() {
        const auto original=input;auto geometry=Geometry();geometry.valid=false;
        Assert::IsTrue(BindFixtureHook(hook,geometry,3,input.color.transfer),
            L"Real-alpha control hook binding failed");
        for(auto alphaMode:{PL_ALPHA_INDEPENDENT,PL_ALPHA_PREMULTIPLIED}) {
            input.repr.alpha=alphaMode;
            std::vector<float> opaque;
            for(int alpha:{255,127,0}) {
                const uint8_t color=uint8_t(alphaMode==PL_ALPHA_PREMULTIPLIED?160*alpha/255:160);
                std::vector<uint8_t> pixels(64*64*4);
                for(size_t i=0;i<pixels.size();i+=4) {
                    pixels[i]=pixels[i+1]=pixels[i+2]=color;pixels[i+3]=uint8_t(alpha);
                }
                pl_tex_transfer_params upload{};upload.tex=inputTexture;upload.ptr=pixels.data();
                Assert::IsTrue(pl_tex_upload(device->gpu,&upload),L"Real-alpha control upload failed");
                pl_frame composed{};
                Assert::IsTrue(RenderSubtitleFullRaster(preparation,device->gpu,input,hook,&allTexture,composed,true,false),
                    L"Real source alpha must retain the original opaque-background composition");
                Assert::IsTrue(composed.repr.alpha==PL_ALPHA_NONE,L"Opaque preparation target metadata changed");
                // Compare native encoded pixels against a separate no-hook render
                // with the original opaque-background policy and same metadata.
                const auto output=ReadPreparedEncoded(composed);
                pl_frame reference{};reference.num_planes=1;
                reference.planes[0].texture=allOutput;reference.planes[0].components=4;
                for(int c=0;c<4;++c)reference.planes[0].component_mapping[c]=c;
                reference.repr=pl_color_repr_rgb;reference.repr.alpha=PL_ALPHA_NONE;
                reference.color=input.color;reference.crop={0,0,64,64};
                auto params=pl_render_fast_params;params.dither_params=nullptr;
                Assert::IsTrue(pl_render_image(renderer,&input,&reference,&params),
                    L"Independent original alpha-background reference failed");
                const auto expected=ReadLinear(allOutput);
                if(alpha==255)opaque=output;
                for(size_t i=0;i<output.size();i+=4) {
                    for(int c=0;c<4;++c)Assert::IsTrue(std::isfinite(output[i+c]));
                    Assert::IsTrue(std::abs(output[i+3]-1.0f)<0.001f,L"Real-alpha input must still flatten to an opaque target");
                    for(int c=0;c<3;++c) {
                        Assert::IsTrue(std::abs(output[i+c]-expected[i+c])<0.001f,
                            L"Real alpha must match the original background policy, including HLG encoded black");
                        if(alpha==127)Assert::IsTrue(output[i+c]>0.001f && output[i+c]<opaque[i+c]-0.001f,
                            L"Partial source alpha cannot be ignored by the opaque-HLG workaround");
                    }
                }
            }
        }
        input=original;
    }

    void Run(int backgroundMode,bool overlap=false,bool narrow=false,bool cover=false,int spatialFill=0) {
        auto geometry=Geometry(overlap,narrow);
        if(cover) {
            geometry.placementLimits={0,8,64,62};
            geometry.layoutCoverage=geometry.generatedCleanup;
            geometry=CoverMeasuredSubtitleBacking(geometry);
        }
        SubtitleGeneratedGrayStyle style;
        style.blurPixels=backgroundMode==5?4.0f:0.0f;
        style.borderWidth=2.0f;style.borderOpacity=0.65f;
        pl_frame all{},clean{},layer{};
        Assert::IsTrue(BindFixtureHook(hook,geometry,backgroundMode,input.color.transfer,
            style,spatialFill,SubtitleCompositionPhase::All),L"All-phase hook binding failed");
        Assert::IsTrue(ComposeSubtitleBeforeCrop(preparation,device->gpu,input,hook,&allTexture,all),L"All-phase composition failed");
        Assert::IsTrue(BindFixtureHook(hook,geometry,backgroundMode,input.color.transfer,
            style,spatialFill,SubtitleCompositionPhase::CleanupOnly),L"Cleanup-phase hook binding failed");
        Assert::IsTrue(ComposeSubtitleBeforeCrop(preparation,device->gpu,input,hook,&cleanTexture,clean),L"Cleanup-phase composition failed");
        Assert::IsTrue(BindFixtureHook(hook,geometry,backgroundMode,input.color.transfer,
            style,spatialFill,SubtitleCompositionPhase::LayerOnly),L"Layer-phase hook binding failed");
        Assert::IsTrue(ComposeSubtitleLayerBeforeCrop(preparation,device->gpu,input,hook,&layerTexture,layer),L"Layer-phase composition failed");
        Assert::IsTrue(layer.repr.alpha==PL_ALPHA_INDEPENDENT,L"Layer alpha metadata was lost");
        pl_tex_params stagingParams{};stagingParams.w=stagingParams.h=64;
        stagingParams.format=layerTexture->params.format;
        stagingParams.blit_dst=true;stagingParams.host_readable=true;
        pl_tex staging=pl_tex_create(device->gpu,&stagingParams);
        Assert::IsTrue(staging!=nullptr,L"Layer readback staging allocation failed");
        pl_tex_blit_params copy{};copy.src=layerTexture;copy.dst=staging;
        pl_tex_blit(device->gpu,&copy);
        const pl_fmt layerFormat=staging->params.format;
        Assert::IsTrue(layerFormat->num_components==4 &&
            layerFormat->sample_order[3]==3 &&
            (layerFormat->host_bits[3]==16 || layerFormat->host_bits[3]==32),
            L"Unexpected RGBA float host format");
        std::vector<uint8_t> layerBytes(64*64*layerFormat->texel_size);
        pl_tex_transfer_params readLayer{};readLayer.tex=staging;readLayer.ptr=layerBytes.data();
        const bool downloaded=pl_tex_download(device->gpu,&readLayer);
        pl_tex_destroy(device->gpu,&staging);
        Assert::IsTrue(downloaded,L"Layer readback failed");
        const auto alphaAt=[&](size_t pixel) {
            const uint8_t* const channel=layerBytes.data()+pixel*layerFormat->texel_size+
                3*(layerFormat->host_bits[3]/8);
            if(layerFormat->host_bits[3]==32) {
                float value=0;std::memcpy(&value,channel,sizeof(value));return value;
            }
            uint16_t half=0;std::memcpy(&half,channel,sizeof(half));
            const int exponent=(half>>10)&31,significand=half&1023;
            return exponent?std::ldexp(1.0f+significand/1024.0f,exponent-15):
                std::ldexp(float(significand),-24);
        };
        if(cover) {
            for(int y=geometry.generatedCleanup.top;y<geometry.generatedCleanup.bottom;++y)
                for(int x=geometry.generatedCleanup.left;x<geometry.generatedCleanup.right;++x)
                    Assert::IsTrue(alphaAt(y*64+x)>0.999f,
                        L"every repaired card pixel, including rounded corners and bar edge, must have overlay coverage");
        }
        const float outsideAlpha=alphaAt(3*64+3);
        const int interiorX=(geometry.destination.left+geometry.destination.right)/2;
        const int interiorY=(geometry.destination.top+geometry.destination.bottom)/2;
        const float insideAlpha=alphaAt(interiorY*64+interiorX);
        int alphaCount=0,minAlphaX=64,minAlphaY=64,maxAlphaX=-1,maxAlphaY=-1;
        int partialAlphaX=-1,partialAlphaY=-1;
        float maxAlpha=0.0f;
        for(int row=0;row<64;++row)for(int col=0;col<64;++col) {
            const float a=alphaAt(row*64+col);
            if(a>0.001f) {
                ++alphaCount;minAlphaX=std::min(minAlphaX,col);minAlphaY=std::min(minAlphaY,row);
                maxAlphaX=std::max(maxAlphaX,col);maxAlphaY=std::max(maxAlphaY,row);
                maxAlpha=std::max(maxAlpha,a);
            }
        }
        Assert::IsTrue(outsideAlpha<0.001f,L"Layer is opaque outside its destination");
        Assert::IsTrue(insideAlpha>0.5f,(std::wstring(L"Layer lost its interior alpha; inside=")+std::to_wstring(insideAlpha)+L" count="+std::to_wstring(alphaCount)+L" max="+std::to_wstring(maxAlpha)+L" bbox="+std::to_wstring(minAlphaX)+L","+std::to_wstring(minAlphaY)+L".."+std::to_wstring(maxAlphaX)+L","+std::to_wstring(maxAlphaY)+L" mode="+std::to_wstring(backgroundMode)+L" transfer="+std::to_wstring(int(input.color.transfer))+L" overlap="+std::to_wstring(overlap)+L" texel="+std::to_wstring(layerFormat->texel_size)+L" host="+std::to_wstring(layerFormat->host_bits[3])).c_str());
        bool partialAlpha=false;
        for(size_t pixel=0;pixel<64*64;++pixel) {
            const float alpha=alphaAt(pixel);
            if(alpha>0.001f && alpha<0.999f && partialAlphaX<0) {
                partialAlphaX=int(pixel%64);partialAlphaY=int(pixel/64);
            }
            partialAlpha|=alpha>0.001f && alpha<0.999f;
        }
        Assert::IsTrue(partialAlpha,L"Rounded panel/border has no partially transparent edge");
        pl_frame allTarget{};allTarget.num_planes=1;
        allTarget.planes[0].texture=allOutput;allTarget.planes[0].components=4;
        for(int c=0;c<4;++c)allTarget.planes[0].component_mapping[c]=c;
        allTarget.repr=pl_color_repr_rgb;allTarget.repr.alpha=PL_ALPHA_NONE;
        allTarget.color=input.color;allTarget.color.transfer=PL_COLOR_TRC_LINEAR;
        allTarget.crop={0,0,64,64};
        pl_frame splitTarget=allTarget;splitTarget.planes[0].texture=splitOutput;
        pl_overlay overlay{};pl_overlay_part part{};
        overlay.tex=layerTexture;overlay.mode=PL_OVERLAY_NORMAL;
        overlay.coords=PL_OVERLAY_COORDS_DST_FRAME;
        overlay.repr=layer.repr;overlay.color=layer.color;
        part.src={0,0,64,64};part.dst={0,0,64,64};
        overlay.parts=&part;overlay.num_parts=1;
        splitTarget.overlays=&overlay;splitTarget.num_overlays=1;
        auto params=pl_render_fast_params;params.dither_params=nullptr;
        pl_frame cleanTarget=splitTarget;cleanTarget.overlays=nullptr;cleanTarget.num_overlays=0;
        // Use the same source-transfer floating surface as cleanup. Direct
        // input-to-linear readback omits this conversion, visible at bright HDR values.
        pl_tex referenceTexture=nullptr;pl_frame reference{};
        Assert::IsTrue(RenderSubtitleFullRaster(preparation,device->gpu,input,nullptr,
            &referenceTexture,reference,false,false),L"Unmodified source preparation failed");
        Assert::IsTrue(pl_render_image(renderer,&reference,&allTarget,&params));
        Assert::IsTrue(pl_render_image(renderer,&clean,&cleanTarget,&params));
        const auto originalSource=ReadLinear(allOutput),cleanedSource=ReadLinear(splitOutput);
        pl_tex_destroy(device->gpu,&referenceTexture);
        const auto outsideBefore=Pixel(originalSource,3,3),outsideAfter=Pixel(cleanedSource,3,3);
        for(int c=0;c<3;++c)
            Assert::IsTrue(std::abs(outsideBefore[c]-outsideAfter[c])<=0.005f,
                L"Cleanup changed pixels outside the subtitle footprint");
        const auto glyphBefore=Pixel(originalSource,30,53),glyphAfter=Pixel(cleanedSource,30,53);
        // The source glyph at (30,53) lies in the movie. Only the overlap
        // and measured-cover fixtures place generated backing over this pixel.
        if(overlap || cover) {
            Assert::IsTrue(glyphBefore[0]-glyphAfter[0]>0.03f,
                L"Cleanup failed to remove the original glyph under the generated backing");
        } else {
            for(int c=0;c<3;++c)
                Assert::IsTrue(std::abs(glyphBefore[c]-glyphAfter[c])<=0.005f,
                    (std::wstring(L"Cleanup changed the original glyph outside the generated backing; before=")+
                        std::to_wstring(glyphBefore[c])+L" after="+std::to_wstring(glyphAfter[c])+
                        L" mode="+std::to_wstring(backgroundMode)+L" transfer="+
                        std::to_wstring(int(input.color.transfer))).c_str());
        }
        // A fractional FP16 alpha over a very bright PQ source can move the
        // result visibly more than one FP16 unit of the dark output. Measure
        // the layer itself in the same linear output domain for the edge oracle.
        std::vector<float> layerColors;
        if(overlap && input.color.transfer==PL_COLOR_TRC_PQ) {
            auto opaqueLayer=layer;opaqueLayer.repr.alpha=PL_ALPHA_NONE;
            Assert::IsTrue(pl_render_image(renderer,&opaqueLayer,&allTarget,&params));
            layerColors=ReadLinear(allOutput);
        }
        Assert::IsTrue(pl_render_image(renderer,&all,&allTarget,&params));
        Assert::IsTrue(pl_render_image(renderer,&clean,&splitTarget,&params));
        const auto original=ReadLinear(allOutput),split=ReadLinear(splitOutput);
        float worst=0.0f,worstAllowed=0.0f;
        int worstX=0,worstY=0,worstChannel=0;
        for(int y=0;y<64;++y)for(int x=0;x<64;++x) {
            const auto a=Pixel(original,x,y),b=Pixel(split,x,y);
            // The straight lower panel edge maps below all source ink in
            // this overlap fixture. At a pixel center its signed distance is
            // -0.5, so smoothstep(-0.75,0.75,d) gives coverage 25/27.
            float alphaDelta=0;
            if(!layerColors.empty() && y==geometry.destination.bottom-1 &&
                x>=geometry.destination.left && x<geometry.destination.right) {
                constexpr float coverage=25.0f/27.0f;
                const float ideal=1.0f-(1.0f-coverage)*(1.0f-coverage*style.borderOpacity);
                alphaDelta=alphaAt(y*64+x)-ideal;
                Assert::IsTrue(std::abs(alphaDelta)<=1.0f/2048.0f,
                    L"Stored straight-edge alpha must agree with analytic coverage within one FP16 unit");
            }
            for(int c=0;c<3;++c) {
                const size_t i=(size_t(y)*64+x)*4+c;
                const float quantization=alphaDelta?alphaDelta*(layerColors[i]-cleanedSource[i]):0.0f;
                const float difference=std::abs((a[c]+quantization)-b[c]);
                const float allowed=(std::max)(0.008f,
                    0.005f*(std::max)(std::abs(a[c]),std::abs(b[c])));
                if(difference/allowed>worst/(std::max)(worstAllowed,0.000001f)) {
                    worst=difference;worstAllowed=allowed;
                    worstX=x;worstY=y;worstChannel=c;
                }
            }
        }
        const std::wstring mismatch=L"Split composition mismatch at ("+
            std::to_wstring(worstX)+L","+std::to_wstring(worstY)+L") channel "+
            std::to_wstring(worstChannel)+L" difference "+std::to_wstring(worst)+
            L" allowed "+std::to_wstring(worstAllowed)+L" All "+
            std::to_wstring(Pixel(original,worstX,worstY)[worstChannel])+L" split "+
            std::to_wstring(Pixel(split,worstX,worstY)[worstChannel])+L" clean "+
            std::to_wstring(Pixel(cleanedSource,worstX,worstY)[worstChannel])+L" stored alpha "+
            std::to_wstring(alphaAt(worstY*64+worstX))+L" mode "+std::to_wstring(backgroundMode)+
            L" transfer "+std::to_wstring(int(input.color.transfer))+L" planes "+std::to_wstring(input.num_planes);
        Assert::IsTrue(worst<=worstAllowed,mismatch.c_str());
        if(partialAlphaX>=0) {
            const auto cornerAll=Pixel(original,partialAlphaX,partialAlphaY);
            const auto cornerSplit=Pixel(split,partialAlphaX,partialAlphaY);
            for(int c=0;c<3;++c)
                Assert::IsTrue(std::abs(cornerAll[c]-cornerSplit[c])<=0.008f,
                    L"rounded partial-alpha pixels compose as CleanupOnly plus LayerOnly");
        }
        if(backgroundMode==3 && narrow) {
            const auto cardBefore=Pixel(originalSource,21,53);
            const auto cardAfter=Pixel(cleanedSource,21,53);
            if(cover) {
                const auto donor=Pixel(cleanedSource,10,53);
                Assert::IsTrue(cardAfter[0]>0.005f && std::abs(cardAfter[0]-donor[0])<0.02f,
                    L"Measured backing must repair the covered card using the current nonblack donor");
            } else {
                for(int c=0;c<3;++c)
                    Assert::IsTrue(std::abs(cardBefore[c]-cardAfter[c])<=0.005f,
                        L"Narrow backing changed the original card beyond its visible footprint");
            }
            const auto blackPanel=Pixel(original,25,40);
            const auto preservedGlyph=Pixel(original,30,38);
            Assert::IsTrue(blackPanel[0]<0.01f && blackPanel[1]<0.01f && blackPanel[2]<0.01f,
                L"Black mode keeps the displayed panel black");
            Assert::IsTrue(preservedGlyph[0]>0.5f,
                L"Black mode preserves the relocated glyph over the repaired source");
        }
        if(backgroundMode==3 && !overlap && !narrow) {
            auto disabled=geometry;disabled.valid=false;
            Assert::IsTrue(BindFixtureHook(hook,disabled,backgroundMode,
                input.color.transfer,style,spatialFill,SubtitleCompositionPhase::LayerOnly));
            pl_frame emptyLayer{};
            Assert::IsTrue(ComposeSubtitleLayerBeforeCrop(preparation,device->gpu,input,
                hook,&layerTexture,emptyLayer));
            pl_tex_params stagingParams{};stagingParams.w=stagingParams.h=64;
            stagingParams.format=layerTexture->params.format;
            stagingParams.blit_dst=true;stagingParams.host_readable=true;
            pl_tex staging=pl_tex_create(device->gpu,&stagingParams);
            Assert::IsTrue(staging!=nullptr);
            pl_tex_blit_params copy{};copy.src=layerTexture;copy.dst=staging;
            pl_tex_blit(device->gpu,&copy);
            const pl_fmt format=staging->params.format;
            std::vector<uint8_t> bytes(64*64*format->texel_size);
            pl_tex_transfer_params read{};read.tex=staging;read.ptr=bytes.data();
            const bool downloaded=pl_tex_download(device->gpu,&read);
            pl_tex_destroy(device->gpu,&staging);
            Assert::IsTrue(downloaded);
            for(size_t pixel=0;pixel<64*64;++pixel) {
                const float alpha=FloatChannel(bytes.data()+pixel*format->texel_size+
                    3*(format->host_bits[3]/8),format->host_bits[3]);
                Assert::IsTrue(alpha<0.001f,L"Disabled layer left opaque pixels");
            }
        }
    }
};
}
TEST_CLASS(SubtitleCutPasteShaderTests) {
public:
    TEST_CLASS_INITIALIZE(PrepareTestPrograms) { subtitlePrograms.Start(); }
    TEST_CLASS_CLEANUP(ReleaseTestPrograms) { subtitlePrograms.Stop(); }
    TEST_METHOD(HalfFloatReadbackPreservesSignedAndNonFiniteValues) {
        const auto read=[](uint16_t bits) {
            return SubtitleShaderGpuFixture::FloatChannel(reinterpret_cast<const uint8_t*>(&bits),16);
        };
        Assert::AreEqual(0.0f,read(0x0000));Assert::IsFalse(std::signbit(read(0x0000)));
        Assert::AreEqual(0.0f,read(0x8000));Assert::IsTrue(std::signbit(read(0x8000)));
        Assert::AreEqual(std::ldexp(1.0f,-24),read(0x0001));
        Assert::AreEqual(-std::ldexp(1.0f,-24),read(0x8001));
        Assert::AreEqual(1.5f,read(0x3e00));Assert::AreEqual(-1.5f,read(0xbe00));
        Assert::IsTrue(std::isinf(read(0x7c00)) && !std::signbit(read(0x7c00)));
        Assert::IsTrue(std::isinf(read(0xfc00)) && std::signbit(read(0xfc00)));
        Assert::IsTrue(std::isnan(read(0x7e00)) && std::isnan(read(0xfe00)));
    }
    TEST_METHOD(OpaqueHlgPreparationWritesEveryPixelAndPreservesSourceMetadata) {
        SubtitleShaderGpuFixture gpu(PL_COLOR_TRC_HLG);
        gpu.VerifyOpaquePreparationCoverage();
    }
    TEST_METHOD(RealSourceAlphaRetainsOpaqueBackgroundComposition) {
        for(auto transfer:{PL_COLOR_TRC_SRGB,PL_COLOR_TRC_HLG}) {
            SubtitleShaderGpuFixture gpu(transfer);
            // A supported low-peak HLG target has finite encoded black even on
            // API377, so real-alpha behavior can be tested independently of its
            // separate high-peak black-background encoding defect.
            if(transfer==PL_COLOR_TRC_HLG)gpu.input.color.hdr.max_luma=203.0f;
            gpu.VerifyRealSourceAlphaRemainsComposited();
        }
    }
    TEST_METHOD(TransparentYellowRepairsSourceBackingWithoutRestoringAnOpaqueDestination) {
        SubtitleShaderGpuFixture gpu(PL_COLOR_TRC_SRGB);
        for(bool top:{false,true})for(int reduction:{0,50,75})for(int fill:{0,1,2,3})
            gpu.VerifyFreshBackingLipCleanupAndOriginalWidth(5,top,reduction,fill,true);
    }
    TEST_METHOD(TransparentYellowFloatRepairsBackingAndLeavesDestinationClear) {
        SubtitleShaderGpuFixture gpu(PL_COLOR_TRC_SRGB);
        for(bool top:{false,true})for(int reduction:{0,25,75})
            gpu.VerifyFreshBackingLipCleanupAndOriginalWidth(5,top,reduction,3,true,true);
    }
    TEST_METHOD(TransparentYellowFloatRejectsBrightPictureInsideSourcePadding) {
        SubtitleShaderGpuFixture gpu(PL_COLOR_TRC_SRGB);
        for(bool top:{false,true})
            gpu.VerifyFreshBackingLipCleanupAndOriginalWidth(5,top,0,3,true,true,true);
    }
    TEST_METHOD(SubtitlePreparationCannotResetHdrHistoryBetweenRepeatedOutputs) {
        SubtitleShaderGpuFixture gpu(PL_COLOR_TRC_PQ);
        gpu.VerifyPreparationPreservesHdrHistory();
    }
    TEST_METHOD(CurrentBarInkCopiesCommaAndTrailingDotsIntoTransparentLayer) {
        SubtitleShaderGpuFixture gpu(PL_COLOR_TRC_LINEAR,0,true);
        auto g=gpu.Geometry();
        g.pictureBottom=48;g.acceptedMovie.bottom=48;
        g.pictureCapture={};g.generatedCleanup={};
        g.content=g.glyphLines[0]={22,50,43,58};
        std::vector<uint8_t> pixels(64*64*4,0);
        for(int y=0;y<64;++y)for(int x=0;x<64;++x) {
            const bool letter=x>=22 && x<=25 && y>=50 && y<=55;
            const bool comma=(x==28 && y>=54 && y<=56) || (x==27 && y==57);
            const bool dots=(x==34 || x==38 || x==42) && y==55;
            const bool noise=x==47 && y==55;
            const size_t i=size_t(y*64+x)*4;
            pixels[i]=pixels[i+1]=pixels[i+2]=(letter || comma || dots || noise)?245:0;
            pixels[i+3]=255;
        }
        pl_tex_transfer_params upload{};upload.tex=gpu.inputTexture;upload.ptr=pixels.data();
        Assert::IsTrue(pl_tex_upload(gpu.device->gpu,&upload));
        SubtitleGeneratedGrayStyle style;
        style.opacity=0;style.blurPixels=0;style.borderOpacity=0;style.maxLuminance=1.0f;
        Assert::IsTrue(gpu.BindFixtureHook(gpu.hook,g,5,gpu.input.color.transfer,
            style,0,SubtitleCompositionPhase::LayerOnly));
        pl_frame layer{};
        Assert::IsTrue(ComposeSubtitleLayerBeforeCrop(gpu.preparation,gpu.device->gpu,
            gpu.input,gpu.hook,&gpu.layerTexture,layer));
        const auto output=gpu.ReadExtractedLayer();
        // This geometry maps the source line up 16 pixels with unit scale.
        for(int x:{24,28,34,38,42})
            Assert::IsTrue(gpu.Pixel(output,x,39)[3]>0.1f,L"Detached current ink disappeared in extraction");
        Assert::IsTrue(gpu.Pixel(output,27,41)[3]>0.1f,L"Comma descender was clipped");
        Assert::IsTrue(gpu.Pixel(output,47,39)[3]<0.01f,L"Out-of-line noise was copied");
    }
    TEST_METHOD(TransparentLayersPreservePictureAtEveryPanelEdge) {
        for(auto transfer:{PL_COLOR_TRC_SRGB,PL_COLOR_TRC_PQ,PL_COLOR_TRC_HLG}) {
            SubtitleShaderGpuFixture gpu(transfer);
            for(int mode:{1,5})for(bool reduced:{false,true})
                gpu.VerifyTransparentLayerDoesNotCopyPicture(reduced,mode);
        }
    }
    TEST_METHOD(SourceProcessingSnapshotOwnsDebandValues) {
        pl_render_params settings=pl_render_fast_params;
        pl_deband_params deband=pl_deband_default_params;
        deband.iterations=3;deband.threshold=7.0f;
        settings.plane_upscaler=&pl_filter_bicubic;
        settings.plane_downscaler=&pl_filter_bilinear;
        settings.antiringing_strength=0.25f;
        settings.deband_params=&deband;
        const auto snapshot=CaptureSubtitleSourceProcessingOptions(settings);
        deband.iterations=1;deband.threshold=2.0f;
        settings.plane_upscaler=nullptr;settings.deband_params=nullptr;
        Assert::IsTrue(snapshot.planeUpscaler==&pl_filter_bicubic);
        Assert::IsTrue(snapshot.planeDownscaler==&pl_filter_bilinear);
        Assert::IsTrue(snapshot.antiringingStrength==0.25f);
        Assert::IsTrue(snapshot.debandEnabled);
        Assert::AreEqual(3,snapshot.debandParams.iterations);
        Assert::IsTrue(snapshot.debandParams.threshold==7.0f);
    }
    TEST_METHOD(SurroundFillDoesNotAmplifyMovingTextureOrNoise) {
        SubtitleShaderGpuFixture gpu;
        gpu.VerifySurroundMovingTextureDoesNotAmplifySmallFrameChanges();
    }
    TEST_METHOD(SurroundFill4KPreparationCost) {
        SubtitleShaderGpuFixture gpu;
        gpu.MeasureSurroundCostAt4K();
    }
    TEST_METHOD(SurroundFillKeepsSoftColorSeamsWithoutBlurAtBothBars) {
        SubtitleShaderGpuFixture gpu;
        gpu.VerifyStableColorSeamReconstruction(false);gpu.VerifyStableColorSeamReconstruction(true);
    }
    TEST_METHOD(SurroundFillUsesEveryAvailableEdgeAndRejectsBarDonors) {
        SubtitleShaderGpuFixture gpu;
        for(int fill:{2,3}) {gpu.VerifySurroundDonors(false,fill);gpu.VerifySurroundDonors(true,fill);}
    }
    TEST_METHOD(SurroundFillPreservesNativeCleanupGlyphScaleAndLayerAtBothBars) {
        SubtitleShaderGpuFixture rgb(PL_COLOR_TRC_SRGB);
        for(int mode:{3,5})for(bool top:{false,true})for(int reduction:{0,75})
            for(int fill:{2,3})rgb.VerifyFreshBackingLipCleanupAndOriginalWidth(mode,top,reduction,fill);
    }
    TEST_METHOD(SurroundFillPreservesSplitCompositionAndTransferFunctions) {
        for(auto transfer:{PL_COLOR_TRC_LINEAR,PL_COLOR_TRC_SRGB,PL_COLOR_TRC_PQ,PL_COLOR_TRC_HLG}) {
            SubtitleShaderGpuFixture rgb(transfer);
            for(int mode:{3,5})for(int fill:{2,3})rgb.Run(mode,false,false,false,fill);
        }
    }
    TEST_METHOD(RoundedNativeBackingContourCleansShouldersAndPreservesLiveCornersInFloatAndExtend) {
        SubtitleShaderGpuFixture gpu(PL_COLOR_TRC_SRGB);
        for(int mode:{3,5})for(bool top:{false,true})for(bool floating:{false,true})
            gpu.VerifyRoundedNativeLipContour(mode,top,floating);
    }
    TEST_METHOD(FreshBarOnlyBackingLipAndOriginalWidthUseActualGpuCleanupAndLayer) {
        SubtitleShaderGpuFixture rgb(PL_COLOR_TRC_SRGB);
        for(int mode:{3,5})for(bool top:{false,true})for(int reduction:{0,50,75})
            rgb.VerifyFreshBackingLipCleanupAndOriginalWidth(mode,top,reduction);
    }
    TEST_METHOD(PreparedBarErasureMatchesExactBlackAndReconstructionGpuFootprint) {
        SubtitleShaderGpuFixture rgb(PL_COLOR_TRC_SRGB);
        for(int mode:{3,5})for(bool top:{false,true})
            rgb.VerifyPreparedBarContentErasure(mode,top);
    }
    TEST_METHOD(ReconstructionBlurBackdropNeverUsesCurrentSourceGlyphsAtEitherBar) {
        SubtitleShaderGpuFixture gpu(PL_COLOR_TRC_SRGB);
        for(bool top:{false,true})for(bool pending:{false,true})for(int edge:{0,1,2,3})for(bool crossing:{false,true})
            if(!pending || !crossing)gpu.VerifyBlurBackdropExcludesCurrentSourceGlyphs(top,pending,edge,crossing);
        for(bool top:{false,true})gpu.VerifyBlurBackdropExcludesCurrentSourceGlyphs(top,false,1,true,true);
    }
    TEST_METHOD(BlurredBackingCleanupMatchesTheFixedRoundedPanelAtBothBars) {
        SubtitleShaderGpuFixture gpu(PL_COLOR_TRC_SRGB);
        for(bool top:{false,true})for(auto phase:{SubtitleCompositionPhase::All,
            SubtitleCompositionPhase::CleanupOnly,SubtitleCompositionPhase::LayerOnly})
            gpu.VerifyGeneratedBackingCleanupUsesExactRoundedPanel(top,phase);
    }
    TEST_METHOD(SharedNativeStrictSourceSupportCleansOnlyCurrentPixelsAndCopiesGlyphAtBothBars) {
        SubtitleShaderGpuFixture rgb(PL_COLOR_TRC_SRGB);
        for(int mode:{3,5})for(bool top:{false,true})
            rgb.VerifySharedNativeStrictSourceSupport(top,mode);
    }
    TEST_METHOD(PendingSharedGlyphOnlyGpuCleanupPreservesBrightInterlineAndPaddingPixels) {
        SubtitleShaderGpuFixture rgb(PL_COLOR_TRC_SRGB);
        for(int mode:{3,5})for(bool top:{false,true})
            rgb.VerifyPendingSharedGlyphOnlyPreservesUnownedPixels(top,mode);
    }
    TEST_METHOD(AttachedBlackPanelHasNoFractionalSamplingSeamAtEitherBar) {
        SubtitleShaderGpuFixture gpu;
        for(bool top:{false,true})for(bool rounded:{false,true})
            gpu.VerifyAttachedPanelSamplingGuard(top,rounded);
    }
    TEST_METHOD(ViewportClippedBackingHasOpaqueGpuEdgesAtBothBars) {
        SubtitleShaderGpuFixture rgb(PL_COLOR_TRC_SRGB);
        for(int mode:{3,5})for(bool top:{false,true})for(bool rounded:{false,true})
            rgb.VerifyViewportClippedCoverage(mode,top,rounded);
    }
    TEST_METHOD(MeasuredBackingIsCoveredByActualBlackAndReconstructionGpuLayers) {
        SubtitleShaderGpuFixture rgb(PL_COLOR_TRC_SRGB);
        rgb.Run(3,false,true,true);rgb.Run(5,false,true,true);
    }
    TEST_METHOD(KnownDrawBoxLocalMirrorUsesExpectedNearbyStripe) {
        SubtitleShaderGpuFixture gpu;gpu.VerifyKnownDrawBoxLocalMirror();
    }
    TEST_METHOD(AcceptedMovieDonorsRejectPoisonAndRemainStableAcrossMaskShrink) {
        SubtitleShaderGpuFixture gpu;gpu.VerifyAcceptedMoviePoisonAndStableDonors();
    }
    TEST_METHOD(BlackAndReconstructionLayersPreserveAlphaAndComposition) {
        for(const auto transfer:{PL_COLOR_TRC_LINEAR,PL_COLOR_TRC_SRGB,PL_COLOR_TRC_PQ,PL_COLOR_TRC_HLG}) {
            SubtitleShaderGpuFixture rgb(transfer);
            rgb.Run(3);rgb.Run(5);
            if(transfer==PL_COLOR_TRC_LINEAR) {
                rgb.Run(3,true);rgb.Run(5,true);
                rgb.Run(3,false,true);rgb.Run(5,false,true);
            }
        }
        SubtitleShaderGpuFixture nv12(PL_COLOR_TRC_SRGB,1);
        nv12.Run(3);nv12.Run(5);
        SubtitleShaderGpuFixture p010(PL_COLOR_TRC_PQ,2);
        p010.Run(3);p010.Run(5);
    }
    TEST_METHOD(P010PqSplitCompositionAtAnOverlappingBrightGlyph) {
        SubtitleShaderGpuFixture p010(PL_COLOR_TRC_PQ,2);
        p010.Run(3,true);p010.Run(5,true);
    }
};
}
