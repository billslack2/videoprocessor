#include "pch.h"
#include "CppUnitTest.h"
#include <vprenderer/TemporalCueEvidence.h>
#include <vprenderer/TemporalRenderer.h>
#include <limits>
#include <SubtitleMeasurementWorker.h>
#include <memory>

using namespace Microsoft::VisualStudio::CppUnitTestFramework;

namespace Tests {
TEST_CLASS(TemporalCueEvidenceTests) {
    using Evidence=TemporalRenderer::CueMixEvidence;
    using Status=Evidence::Status;
    using Relation=TemporalRenderer::CueMixRelation;

    struct Source {
        SourcePreparationContext context;
        SubtitleBoxPreview preview;
        SubtitleBoxResult accepted;
        SubtitleCutPasteGeometry placement;
        bool absent=false,composed=true,complete=true;

        explicit Source(uint64_t sequence=40) {
            context.identity={2,sequence,100+sequence,sequence*41708,3,4,5,6};
            context.viewportEpoch=4;
            context.policyGeneration=7;
            context.continuityGeneration=8;
            context.processingEpoch=9;
            context.resetEpoch=10;
            context.sceneGeneration=11;
            context.outputContract=12;
            context.subtitleMode=3;
            preview.available=true;
            preview.policyGeneration=context.policyGeneration;
            preview.continuityGeneration=context.continuityGeneration;
            auto& current=preview.current;
            current.identity=context.identity;
            current.policyGeneration=context.policyGeneration;
            current.continuityGeneration=context.continuityGeneration;
            current.width=640;
            current.height=360;
            current.pictureTop=45;
            current.pictureBottom=315;
            current.analyzed=true;
            current.barAuthority=true;
            auto ink=std::make_shared<SubtitleInkSnapshot>();
            ink->paletteValid=true;
            ink->rawEvidenceComplete=true;
            current.ink=ink;
            auto& raw=current.text;
            raw.detected=true;
            raw.lineCount=1;
            raw.lineBounds[0]={220,306,400,327};
            raw.lineSignatures[0][128]=255;
            raw.bounds=raw.lineBounds[0];
            accepted=raw;
            accepted.cue=15;
            placement.valid=true;
            placement.source={215,300,405,330};
            placement.destination={215,275,405,305};
            placement.content=raw.lineBounds[0];
            placement.glyphLines[0]={218,304,402,327};
            placement.pictureTop=45;
            placement.pictureBottom=315;
        }

        void ConfirmAbsent() {
            absent=true;
            composed=false;
            accepted={};
            preview.current.text={};
            preview.current.text.diagnosticReason="no-bright-ink";
            preview.current.text.topSearchComplete=true;
            preview.current.text.bottomSearchComplete=true;
        }

        void AddLine() {
            auto& raw=preview.current.text;
            raw.lineCount=2;
            raw.lineBounds[1]={240,284,380,305};
            raw.lineSignatures[1][256]=255;
            accepted.lineCount=2;
            accepted.lineBounds[1]=raw.lineBounds[1];
            accepted.lineSignatures[1]=raw.lineSignatures[1];
            placement.glyphLines[1]={238,282,382,305};
        }

        Evidence Build() const {
            return TemporalCueEvidence::Build<Evidence>(preview,accepted,placement,context,
                absent,composed,complete);
        }
    };

public:
    TEST_METHOD(PresentMixesAcrossSeparateExactSourcesInSameContext) {
        const Source earlier(40),later(41);
        const auto a=earlier.Build(),b=later.Build();
        Assert::IsTrue(a.status==Status::Present && b.status==Status::Present);
        Assert::IsTrue(a.glyphFingerprint!=0 && a.placementFingerprint!=0);
        Assert::AreEqual(a.cue,b.cue);
        Assert::IsTrue(TemporalRenderer::CompareCueMixEvidence(a,b)==Relation::Compatible);
    }

    TEST_METHOD(IdentityAndPolicyMismatchesRejectOtherwiseIdenticalGlyphs) {
        Source source;
        for(const auto member : {&ActivePictureFrameIdentity::transportGeneration,
            &ActivePictureFrameIdentity::acceptedSequence,&ActivePictureFrameIdentity::sourceFrameNumber,
            &ActivePictureFrameIdentity::captureTimestamp,&ActivePictureFrameIdentity::sourceFormatGeneration,
            &ActivePictureFrameIdentity::viewportGeneration,&ActivePictureFrameIdentity::rendererGeneration,
            &ActivePictureFrameIdentity::analysisDomainKey}) {
            ++(source.preview.current.identity.*member);
            Assert::IsTrue(source.Build().status==Status::Unknown);
            --(source.preview.current.identity.*member);
        }
        ++source.preview.current.policyGeneration;
        Assert::IsTrue(source.Build().status==Status::Unknown);
        --source.preview.current.policyGeneration;
        ++source.preview.continuityGeneration;
        Assert::IsTrue(source.Build().status==Status::Unknown);
    }

    TEST_METHOD(ChangingCompositionContextRejectsBlendWithoutChangingGlyphs) {
        const Source earlier;
        Source later(41);
        for(const auto member : {&SourcePreparationContext::processingEpoch,
            &SourcePreparationContext::resetEpoch,&SourcePreparationContext::sceneGeneration,
            &SourcePreparationContext::outputContract}) {
            ++(later.context.*member);
            Assert::IsTrue(TemporalRenderer::CompareCueMixEvidence(earlier.Build(),later.Build())==
                Relation::Context);
            --(later.context.*member);
        }
        ++later.context.subtitleMode;
        Assert::IsTrue(TemporalRenderer::CompareCueMixEvidence(earlier.Build(),later.Build())==
            Relation::Context);
    }

    TEST_METHOD(IdenticalCueIdDoesNotAdmitNewInkLineOrLayout) {
        const Source earlier;
        Source later(41);
        auto& sample=later.preview.current.text.lineSignatures[0][129];
        sample=64;
        Assert::IsTrue(TemporalRenderer::CompareCueMixEvidence(earlier.Build(),later.Build())==
            Relation::Changed);
        sample=0;
        later.placement.glyphTranslateY=1.0f;
        Assert::IsTrue(TemporalRenderer::CompareCueMixEvidence(earlier.Build(),later.Build())==
            Relation::Changed);
        later.placement.glyphTranslateY=0.0f;
        later.AddLine();
        Assert::IsTrue(later.Build().status==Status::Present);
        Assert::IsTrue(TemporalRenderer::CompareCueMixEvidence(earlier.Build(),later.Build())==
            Relation::Changed);
    }

    TEST_METHOD(UnsignedUnownedOrIncompleteGlyphsAreUnknown) {
        Source source;
        source.preview.current.text.lineSignatures[0]={};
        Assert::IsTrue(source.Build().status==Status::Unknown);
        source.preview.current.text.lineSignatures[0][128]=255;
        ++source.accepted.lineBounds[0].left;
        Assert::IsTrue(source.Build().status==Status::Unknown);
        --source.accepted.lineBounds[0].left;
        source.accepted.held=true;
        Assert::IsTrue(source.Build().status==Status::Unknown);
        source.accepted.held=false;
        source.preview.current.pendingRefresh=true;
        Assert::IsTrue(source.Build().status==Status::Unknown);
        source.preview.current.pendingRefresh=false;
        source.complete=false;
        Assert::IsTrue(source.Build().status==Status::Unknown);
        source.complete=true;
        source.placement.glyphScale=std::numeric_limits<float>::quiet_NaN();
        Assert::IsTrue(source.Build().status==Status::Unknown);
    }

    TEST_METHOD(FilmFiUsesVerifiedCurrentDarkCaptionWithoutFitOrRepeatAuthority) {
        auto a=std::make_unique<Source>(40), b=std::make_unique<Source>(41);
        for(auto* s:{a.get(),b.get()}) {
            auto& o=s->preview.current;
            o.sharedPicture.required=true;
            o.sharedPicture.identity=o.identity;
            o.sharedPicture.bounds={0,45,640,315,640,360};
            o.sharedNativeGeometry=o.sharedProbeAttempted=o.sharedProbeDetected=true;
            o.barAuthority=false;
            o.glyphLocalBottom=true;
            o.glyphLocalVerifiedBounds=o.text.bounds;
            o.glyphSupportIdentity=o.identity;
            o.glyphSupportTop=o.pictureTop;o.glyphSupportBottom=o.pictureBottom;
            o.glyphSupportPolicy=o.policyGeneration;o.glyphSupportContinuity=o.continuityGeneration;
            s->complete=false;
            Assert::IsTrue(s->Build().status==Status::Unknown);
            const auto fit=MeasureCurrentCaptionForPresentation(o,s->accepted,o.identity,false,640,360);
            Assert::IsTrue(fit.left==fit.right);
        }
        auto film=[](const Source& s) {
            return TemporalCueEvidence::Build<Evidence>(s.preview,s.accepted,s.placement,
                s.context,false,true,false,true);
        };
        auto& o=b->preview.current;
        const auto first=film(*a);
        Assert::IsTrue(first.status==Status::Present);
        Assert::IsTrue(TemporalRenderer::CompareCueMixEvidence(first,film(*b))==Relation::Compatible);
        ++o.text.lineSignatures[0][45];
        Assert::IsTrue(TemporalRenderer::CompareCueMixEvidence(first,film(*b))==Relation::Changed);
        ++o.glyphSupportIdentity.acceptedSequence;
        Assert::IsTrue(film(*b).status==Status::Unknown);
        o.glyphSupportIdentity=o.identity;
        ++o.glyphSupportContinuity;
        Assert::IsTrue(film(*b).status==Status::Unknown);
        o.glyphSupportContinuity=o.continuityGeneration;
        o.pendingRefresh=true;Assert::IsTrue(film(*b).status==Status::Unknown);o.pendingRefresh=false;
        o.text.held=true;Assert::IsTrue(film(*b).status==Status::Unknown);o.text.held=false;
        b->accepted.held=true;Assert::IsTrue(film(*b).status==Status::Unknown);b->accepted.held=false;
        b->placement.pendingGlyphsOnly=true;
        Assert::IsTrue(film(*b).status==Status::Unknown);b->placement.pendingGlyphsOnly=false;
        o.sharedProbeWorkLimit=true;
        Assert::IsTrue(film(*b).status==Status::Unknown);o.sharedProbeWorkLimit=false;
        ++o.pictureBottom;
        Assert::IsTrue(film(*b).status==Status::Unknown);
    }

    TEST_METHOD(DarkSharedPlanesAllowOnlyBoundedCurrentRasterMixing) {
        constexpr int w=640,h=360;
        std::vector<uint16_t> image(w*h*2,512<<6);
        std::fill_n(image.begin(),w*h,uint16_t(64<<6));
        AnalysisLumaSource pixels{reinterpret_cast<const uint8_t*>(image.data()),image.size()*2,
            w,h,w*2,w*2,AnalysisLumaFormat::P210,VideoFrameEncoding::V210,ColorSpace::BT_2020,3};
        auto worker=std::make_unique<SubtitleMeasurementSampler>();
        auto s=std::make_unique<Source>();
        s->ConfirmAbsent();s->placement={};s->absent=false;s->complete=false;
        auto& ctx=s->context;
        auto sample=[&](bool inspection) {
            ++ctx.identity.acceptedSequence;++ctx.identity.sourceFrameNumber;ctx.identity.captureTimestamp+=41708;
            SubtitleBoxObservation k;
            k.identity=ctx.identity;k.width=w;k.height=h;k.measureNativeMix=true;
            k.policyGeneration=ctx.policyGeneration;k.continuityGeneration=ctx.continuityGeneration;
            k.sharedPicture.required=true;k.sharedPicture.identity=k.identity;
            if(!inspection)k.sharedPicture.bounds={0,45,w,315,w,h};
            else {
                auto& hint=k.sharedPicture.inspectionCandidate;
                hint.valid=true;hint.nativeGeometryRevision=1;hint.originIdentity=k.identity;
                hint.policyGeneration=k.policyGeneration;hint.continuityGeneration=k.continuityGeneration;
                hint.bounds={0,45,w,315,w,h};
            }
            const auto frame=worker->MeasureForPresentation(pixels,k,{},24,{},false,[](const auto&){});
            SubtitleBoxLookahead::ResolveInto(s->preview,&frame,1,k.policyGeneration,k.continuityGeneration);
            Assert::IsFalse(ConfirmedSubtitleAbsentForPresentation(frame,s->accepted,k.identity));
        };
        auto mix=[&] {
            return TemporalCueEvidence::Build<Evidence>(s->preview,s->accepted,s->placement,ctx,
                false,false,false,true);
        };
        sample(false);
        auto& o=s->preview.current;
        Assert::IsTrue(o.nativeMix.scan==SubtitleNativeMix::Scan::Complete);
        Assert::IsTrue(mix().status==Status::MixClear);
        Assert::IsTrue(s->Build().status==Status::Unknown);
        ++o.nativeMix.identity.captureTimestamp;
        Assert::IsTrue(mix().status==Status::Unknown);
        sample(true);
        Assert::IsTrue(mix().status==Status::MixClear);
        o.sharedPicture.inspectionCandidate.discardedBottomOnly=true;
        Assert::IsTrue(mix().status==Status::Unknown);
        o.sharedPicture.inspectionCandidate.discardedBottomOnly=false;
        o.text.topSearchComplete=false;Assert::IsTrue(mix().status==Status::Unknown);
        o.text.topSearchComplete=true;o.sharedProbeDetected=true;
        Assert::IsTrue(mix().status==Status::Unknown);
        o.sharedProbeDetected=false;o.nativeMix.scan=SubtitleNativeMix::Scan::WorkLimit;
        Assert::IsTrue(mix().status==Status::Unknown);
        for(int y=174;y<192;++y)std::fill_n(image.begin()+y*w+300,12,uint16_t(520<<6));
        sample(false);
        Assert::IsTrue(mix().status==Status::NativeText);
    }

    TEST_METHOD(FullHeightWorkerProtectsNativeTextWithoutGrantingAbsence) {
        constexpr int width=3840,height=2160;
        std::vector<uint16_t> image(size_t(width)*height*2,512<<6);
        AnalysisLumaSource pixels{reinterpret_cast<const uint8_t*>(image.data()),image.size()*2,
            width,height,width*2,width*2,AnalysisLumaFormat::P210,VideoFrameEncoding::V210,ColorSpace::BT_2020,3};
        auto worker=std::make_unique<SubtitleMeasurementSampler>();
        auto input=std::make_unique<Source>();
        auto& context=input->context;
        input->composed=false;input->complete=false;input->placement={};input->accepted={};
        auto scan=[&](int offset,int caption,bool request=true) {
            std::fill_n(image.begin(),width*height,uint16_t(174<<6));
            for(int y=0;y<height;++y)
                std::fill_n(image.begin()+y*width+offset,48,uint16_t(512<<6));
            if(caption==4 || caption==5) {
                // A broad dash at moderate PQ contrast. A moving highlight
                // happens to match the ink at just one distant sample.
                for(int y=1831;y<1847;++y)
                    std::fill_n(image.begin()+y*width+1500,48,uint16_t(420<<6));
                if(caption==5)image[1624*width+1520]=420<<6;
            } else if(caption) {
                // Antialiased, midtone HDR strokes. Vary the number of
                // strokes and the line, keeping the background moving.
                const int top=caption==3?155:1831;
                const int levels[]={92,206,315,376,315,206,92};
                for(int y=top;y<top+84;++y)for(int i=0;i<(caption==2?12:8);++i)
                    for(int x=0;x<28;++x)
                        image[y*width+1500+i*48+x]=uint16_t(levels[x/4]<<6);
            }
            ++context.identity.acceptedSequence;++context.identity.sourceFrameNumber;
            context.identity.captureTimestamp+=41708;
            SubtitleBoxObservation key;
            key.identity=context.identity;key.width=width;key.height=height;
            key.policyGeneration=context.policyGeneration;key.continuityGeneration=context.continuityGeneration;
            key.sharedPicture.required=true;key.sharedPicture.identity=key.identity;
            key.measureNativeMix=request;
            const auto observed=worker->MeasureForPresentation(pixels,key,{},24,{},false,[](const auto&){});
            SubtitleBoxLookahead::ResolveInto(input->preview,&observed,1,key.policyGeneration,key.continuityGeneration);
            Assert::IsFalse(ConfirmedSubtitleAbsentForPresentation(observed,input->accepted,key.identity));
            return input->Build();
        };
        const auto clear=scan(120,0),clear2=scan(240,0);
        Assert::IsTrue(clear.status==Status::MixClear && clear2.status==Status::MixClear);
        Assert::IsTrue(TemporalRenderer::CompareCueMixEvidence(clear,clear2)==Relation::Compatible);
        const auto text=scan(300,1),same=scan(500,1);
        Assert::IsTrue(text.status==Status::NativeText && same.status==Status::NativeText);
        Assert::IsTrue(TemporalRenderer::CompareCueMixEvidence(text,same)==Relation::Compatible);
        for(const auto& other : {clear,scan(510,2),scan(520,3),scan(600,0)})
            Assert::IsTrue(TemporalRenderer::CompareCueMixEvidence(text,other)==Relation::Changed);
        const auto dash=scan(610,4),sameDash=scan(620,5);
        Assert::IsTrue(dash.status==Status::NativeText);
        Assert::IsTrue(TemporalRenderer::CompareCueMixEvidence(dash,clear)==Relation::Changed);
        Assert::IsTrue(TemporalRenderer::CompareCueMixEvidence(dash,sameDash)==Relation::Compatible);
        auto& o=input->preview.current;
        o.analysisRefresh=true;Assert::IsTrue(input->Build().status==Status::Unknown);o.analysisRefresh=false;
        o.text.workLimit=true;Assert::IsTrue(input->Build().status==Status::Unknown);o.text.workLimit=false;
        o.pendingRefresh=true;Assert::IsTrue(input->Build().status==Status::Unknown);o.pendingRefresh=false;
        ++o.nativeMix.policy;Assert::IsTrue(input->Build().status==Status::Unknown);--o.nativeMix.policy;
        ++o.nativeMix.continuity;Assert::IsTrue(input->Build().status==Status::Unknown);--o.nativeMix.continuity;
        o.barAuthority=true;Assert::IsTrue(input->Build().status==Status::Unknown);o.barAuthority=false;
        o.discontinuity=true;Assert::IsTrue(input->Build().status==Status::Unknown);o.discontinuity=false;
        input->accepted.confirmationPending=true;
        Assert::IsTrue(input->Build().status==Status::Unknown);
        input->accepted.confirmationPending=false;
        ++o.nativeMix.identity.captureTimestamp;
        Assert::IsTrue(input->Build().status==Status::Unknown);
        Assert::IsTrue(scan(640,0,false).status==Status::Unknown);
        pixels.generation=999;
        Assert::IsTrue(scan(700,0).status==Status::Unknown);
    }

    TEST_METHOD(UhdReconstructionSeparatesDenseTextureFromLateTextAndIncompleteScans) {
        using Scan=SubtitleNativeMix::Scan;
        constexpr int w=3840,h=2160;
        auto worker=std::make_unique<SubtitleMeasurementSampler>();
        auto input=std::make_unique<Source>();
        std::vector<uint16_t> image(size_t(w)*h*2,512<<6);
        AnalysisLumaSource pixels{reinterpret_cast<const uint8_t*>(image.data()),image.size()*2,
            w,h,w*2,w*2,AnalysisLumaFormat::P210,VideoFrameEncoding::V210,ColorSpace::BT_2020,3};
        input->composed=false;input->complete=false;input->placement={};input->accepted={};
        auto& context=input->context;
        auto scan=[&](int phase,bool text,bool overload) {
            // 16,200 low-contrast crossings at 4K. None is ink. A single
            // caption near the last row must still be seen after all of them.
            for (int y=0;y<h;++y) for (int x=0;x<w;++x) {
                const int v=overload?(((x/4)%3)*200+80):(((x+phase+y/8)%64)<32 ? 255 : 321);
                image[size_t(y)*w+x]=uint16_t(v<<6);
            }
            if (text) for(int y=h-48;y<h-24;++y) {
                std::fill_n(image.begin()+y*w+1472,128,uint16_t(112<<6));
                std::fill_n(image.begin()+y*w+1500,48,uint16_t(500<<6));
            }
            ++context.identity.acceptedSequence;++context.identity.sourceFrameNumber;
            context.identity.captureTimestamp+=16683;
            SubtitleBoxObservation key;
            key.width=w;key.height=h;key.identity=context.identity;key.analysisStride=1;
            key.policyGeneration=context.policyGeneration;key.continuityGeneration=context.continuityGeneration;
            key.sharedPicture.required=true;key.sharedPicture.identity=key.identity;key.measureNativeMix=true;
            const auto frame=worker->MeasureForPresentation(pixels,key,{},59.94,{},false,[](const auto&){});
            SubtitleBoxLookahead::ResolveInto(input->preview,&frame,1,key.policyGeneration,key.continuityGeneration);
            Assert::IsFalse(ConfirmedSubtitleAbsentForPresentation(frame,input->accepted,key.identity));
            Assert::IsFalse(frame.barAuthority);
            return input->Build();
        };
        const auto a=scan(0,false,false),b=scan(5,false,false);
        Assert::IsTrue(a.status==Status::MixClear && b.status==Status::MixClear);
        Assert::IsTrue(TemporalRenderer::CompareCueMixEvidence(a,b)==Relation::Compatible);
        auto& native=input->preview.current.nativeMix;
        Assert::IsTrue(native.scan==Scan::Complete);
        native.scan=Scan::WorkLimit;
        Assert::IsTrue(input->Build().status==Status::Unknown);
        const auto caption=scan(10,true,false);
        Assert::IsTrue(caption.status==Status::NativeText);
        Assert::IsTrue(TemporalRenderer::CompareCueMixEvidence(b,caption)==Relation::Changed);
        Assert::IsTrue(scan(15,false,false).status==Status::MixClear);
        Assert::IsTrue(scan(20,false,true).status==Status::Unknown);
        Assert::IsTrue(native.scan==Scan::WorkLimit && !native.policy && !native.identity.acceptedSequence);
        Assert::IsTrue(scan(25,false,false).status==Status::MixClear);
    }

    TEST_METHOD(AbsenceRequiresExactCompletedEmptyScanAndUncomposedPixels) {
        const Source present;
        Source blank(41),nextBlank(42);
        blank.ConfirmAbsent();
        nextBlank.ConfirmAbsent();
        auto evidence=blank.Build();
        Assert::IsTrue(evidence.status==Status::ConfirmedAbsent);
        Assert::IsTrue(TemporalRenderer::CompareCueMixEvidence(evidence,nextBlank.Build())==
            Relation::Compatible);
        Assert::IsTrue(TemporalRenderer::CompareCueMixEvidence(evidence,present.Build())==
            Relation::Changed);
        blank.preview.current.text.bottomSearchComplete=false;
        Assert::IsTrue(blank.Build().status==Status::Unknown);
        blank.preview.current.text.bottomSearchComplete=true;
        blank.composed=true;
        Assert::IsTrue(blank.Build().status==Status::Unknown);
        blank.composed=false;
        blank.absent=false;
        Assert::IsTrue(blank.Build().status==Status::Unknown);
        blank.absent=true;
        ++blank.preview.current.identity.acceptedSequence;
        Assert::IsTrue(blank.Build().status==Status::Unknown);
    }
};
} // namespace Tests
