#include "pch.h"
#include "CppUnitTest.h"

#include <vprenderer/AlphaSourceCropPolicy.h>
#include <vprenderer/SubtitleAspectRetention.h>
#include <limits>
#include <ActivePictureTransitionModel.h>

using namespace Microsoft::VisualStudio::CppUnitTestFramework;
using namespace AlphaSourceCrop;

namespace Tests
{
TEST_CLASS(SubmittedNativeFillRetentionTests)
{
    static ActivePictureBounds NativeScope()
    {
        return {0,278,3840,1880,3840,2160,3840.0/1602.0,
            ActivePictureBounds::BarAxes::TOP_BOTTOM};
    }
    static void AssertSameBounds(const ActivePictureBounds& expected,
        const ActivePictureBounds& actual)
    {
        Assert::AreEqual(expected.left,actual.left);
        Assert::AreEqual(expected.top,actual.top);
        Assert::AreEqual(expected.right,actual.right);
        Assert::AreEqual(expected.bottom,actual.bottom);
        Assert::AreEqual(expected.rasterWidth,actual.rasterWidth);
        Assert::AreEqual(expected.rasterHeight,actual.rasterHeight);
    }
    static void AssertLoggedFill(const AspectLimitFillDecision& result)
    {
        Assert::IsTrue(result.applied);
        Assert::AreEqual(38,result.sourceBounds.left);
        Assert::AreEqual(278,result.sourceBounds.top);
        Assert::AreEqual(3802,result.sourceBounds.right);
        Assert::AreEqual(1880,result.sourceBounds.bottom);
    }
    static SubtitleCutPasteGeometry MappedGlyphs(const ActivePictureBounds& glyphs,
        int targetLeft)
    {
        SubtitleCutPasteGeometry moved;moved.valid=true;
        // The panel may cover the whole raster. Only the mapped owned glyphs
        // determine whether the intentional horizontal trim clips a caption.
        moved.source={0,glyphs.top,3840,glyphs.bottom};
        moved.destination={0,1660,3840,1660+glyphs.bottom-glyphs.top};
        moved.content={glyphs.left,glyphs.top,glyphs.right,glyphs.bottom};
        moved.glyphLines[0]=moved.content;
        moved.centeredGlyphMapping=true;moved.glyphScale=1.0f;
        moved.glyphTranslateX=float(targetLeft-glyphs.left);
        moved.glyphTranslateY=float(1660-glyphs.top);
        return moved;
    }
    struct Fixture
    {
        SubmittedNativeScopeAnchor anchor;
        CropPresentationAdmissionState admission;

        FinalAspectLimitFillInput Frame(uint64_t sequence,bool unknown=false,
            bool recovery=false) const
        {
            FinalAspectLimitFillInput input;
            auto& crop=input.crop;
            crop.automaticCropEnabled=crop.sharedGeometryAvailable=true;
            crop.classification=ActivePictureClassification::BAR_CROP_TRUSTED;
            crop.authorityOrigin=ActivePictureAuthorityOrigin::NATIVE;
            crop.geometry=NativeScope();
            crop.frameSourceGeneration=crop.geometrySourceGeneration=7;
            crop.frameSourceSequence=sequence;crop.framePresentationEpoch=13;
            crop.rasterWidth=3840;crop.rasterHeight=2160;
            crop.latestObservationSupportsCrop=!recovery;
            crop.latestObservationIsUnavailable=unknown;
            crop.latestObservationIsProvisional=recovery && !unknown;
            crop.latestObservationClassification=unknown?ActivePictureClassification::UNAVAILABLE:
                recovery?ActivePictureClassification::PROVISIONAL:ActivePictureClassification::BAR_CROP_TRUSTED;
            crop.nearBlackEpisodeRetainCrop=recovery;
            crop.frameLocalPresentationRetentionEvaluated=!unknown;
            crop.frameLocalPresentationRetentionSafe=!unknown;
            input.presentation=Evaluate(crop);
            auto& evidence=input.evidence;
            evidence.crop=crop;evidence.candidate=input.presentation;
            evidence.previousAdmission=admission;evidence.submittedScopeAnchor=anchor;
            evidence.presentationEpoch=crop.framePresentationEpoch;
            evidence.measurementCurrent=evidence.retentionEvaluated=evidence.observationAvailable=!unknown;
            evidence.excludedBandsPixelSafe=!unknown;
            evidence.retentionBounds=crop.geometry;
            evidence.retentionSourceGeneration=unknown?0:crop.frameSourceGeneration;
            evidence.retentionSourceSequence=unknown?0:sequence;
            evidence.observationClassification=crop.latestObservationClassification;
            evidence.observation=unknown?ActivePictureBounds{}:crop.geometry;
            evidence.observedTrustedCrop=unknown?ActivePictureBounds{}:crop.geometry;
            evidence.nearBlackEvaluated=recovery;evidence.globalNearBlack=recovery;
            input.configuredScreenActive=true;
            input.configured.screenAspect=2.35;
            input.configured.cropNarrowerContentToFillScreen=true;
            input.configured.narrowerLimitConfigured=true;input.configured.narrowerAspectLimit=2.32;
            input.configured.cropWiderContentToFillScreen=true;
            input.configured.widerLimitConfigured=true;input.configured.widerAspectLimit=2.42;
            input.currentConfirmedPresentationConflict=false;
            input.samplingCompetingPresentation=false;
            input.nearBlackRetainedScopeFallback=recovery;
            return input;
        }
        SubmittedNativeScopeAnchorUpdateInput Selected(const FinalAspectLimitFillInput& input,
            const AspectLimitFillDecision& fill,bool submitted=true,
            SubtitlePreviewMode mode=SubtitlePreviewMode::None,bool captionHeld=false)
        {
            const auto admitted=AdmitCropPresentation(admission,input.crop,
                input.presentation,input.crop.framePresentationEpoch);
            Assert::IsFalse(admitted.blocked);
            auto selected=admitted.state;
            selected.optionalFillApplied=CanRecordSubtitleOptionalAspectFill(input.crop,
                input.presentation,fill,mode,captionHeld,input.fixedCropAspectConfigured,
                input.nlsOwnsPresentationGeometry,input.protectedCaptionFit,
                input.recoveryBoundedPresentation || input.nearBlackRetainedScopeFallback,
                input.crop.authorityOrigin);
            selected.optionalFillRetained=selected.optionalFillApplied && fill.retainedSubmittedFill;
            selected.optionalFillSourceBounds=selected.optionalFillApplied?fill.sourceBounds:ActivePictureBounds{};
            selected.optionalFillSourceSequence=input.crop.frameSourceSequence;
            selected.optionalFillScreenAspect=input.configured.screenAspect;
            admission=selected;
            SubmittedNativeScopeAnchorUpdateInput commit;
            commit.previous=anchor;commit.selectedAdmission=selected;
            commit.nativeCropAvailable=admitted.state.available;commit.nativeCrop=admitted.state.trustedCrop;
            commit.submittedBounds=fill.applied?fill.sourceBounds:input.presentation.sourceBounds;
            commit.authorityOrigin=input.crop.authorityOrigin;commit.selectedOwner=input.presentation.owner;
            commit.sourceGeneration=input.crop.frameSourceGeneration;commit.sourceSequence=input.crop.frameSourceSequence;
            commit.presentationEpoch=input.crop.framePresentationEpoch;
            commit.fullRasterAuthority=input.crop.fullRasterPresentationAuthoritative;
            commit.frameSubmitted=submitted;
            return commit;
        }
        void Submit(const FinalAspectLimitFillInput& input,const AspectLimitFillDecision& fill,
            bool submitted=true,SubtitlePreviewMode mode=SubtitlePreviewMode::None,bool captionHeld=false)
        {
            anchor=CommitSubmittedNativeScopeAnchor(Selected(input,fill,submitted,mode,captionHeld));
        }
        void Seed()
        {
            const auto input=Frame(100);
            Assert::IsTrue(input.presentation.applyCrop);
            const auto fill=EvaluateFinalAspectLimitFill(input);AssertLoggedFill(fill);
            Assert::IsFalse(fill.retainedSubmittedFill);
            Submit(input,fill);
            Assert::IsTrue(anchor.available && anchor.submittedOptionalFillAvailable);
            AssertSameBounds(NativeScope(),anchor.crop);
            AssertSameBounds(fill.sourceBounds,anchor.submittedOptionalFill);
            Assert::AreEqual(uint64_t(100),anchor.lastSubmittedSourceSequence);
            Assert::AreEqual(uint64_t(100),anchor.submittedOptionalFillSourceSequence);
        }
    };
    static SubmittedNativeScopeAnchorUpdateInput LoggedVerticalFill()
    {
        Fixture fixture;
        auto frame = fixture.Frame(32431);
        frame.crop.geometry = {0,262,3840,1898,3840,2160,3840.0/1636.0,
            ActivePictureBounds::BarAxes::TOP_BOTTOM};
        frame.presentation = Evaluate(frame.crop);
        const auto fill = EvaluateFinalAspectLimitFill(frame);
        Assert::IsTrue(fill.applied);
        Assert::AreEqual(262,fill.sourceBounds.top);
        Assert::AreEqual(1896,fill.sourceBounds.bottom);
        return fixture.Selected(frame,fill,true,SubtitlePreviewMode::GeneratedGrayBackground);
    }
    static void AssertTraceDoesNotAlterDecision(const PresentationRecoveryInput& input,
        const Decision& proposed, const UncertainPictureTrace& trace,
        const UncertainPicturePresentationDecision& traced)
    {
        const auto normal=ResolveUncertainPicturePresentation(input,proposed);
        Assert::IsTrue(normal.retained==traced.retained);
        Assert::IsTrue(normal.expanded==traced.expanded);
        Assert::IsTrue(normal.currentPixelExtent==traced.currentPixelExtent);
        AssertSameBounds(normal.nativeCrop,traced.nativeCrop);
        Assert::IsTrue(normal.nativeCrop.trustedBarAxes==traced.nativeCrop.trustedBarAxes);
        Assert::IsTrue(normal.nativeCrop.aspectRatio==traced.nativeCrop.aspectRatio);
        const auto& a=normal.presentation;const auto& b=traced.presentation;
        AssertSameBounds(a.sourceBounds,b.sourceBounds);
        Assert::IsTrue(a.sourceBounds.trustedBarAxes==b.sourceBounds.trustedBarAxes);
        Assert::IsTrue(a.sourceBounds.aspectRatio==b.sourceBounds.aspectRatio);
        Assert::IsTrue(a.applyCrop==b.applyCrop && a.outwardExpanded==b.outwardExpanded &&
            a.verticallyTranslated==b.verticallyTranslated && a.verticalTranslationPixels==b.verticalTranslationPixels &&
            a.horizontalExpansionPixelBounded==b.horizontalExpansionPixelBounded && a.owner==b.owner &&
            a.withdrawalCause==b.withdrawalCause && a.reason==b.reason);
        const auto& x=a.confirmedFitOwnership;const auto& y=b.confirmedFitOwnership;
        Assert::IsTrue(x.available==y.available && x.origin==y.origin &&
            x.sourceGeneration==y.sourceGeneration && x.sourceSequence==y.sourceSequence &&
            x.presentationEpoch==y.presentationEpoch);
        AssertSameBounds(x.nativeBase,y.nativeBase);AssertSameBounds(x.approvedBounds,y.approvedBounds);
        Assert::IsTrue(x.nativeBase.trustedBarAxes==y.nativeBase.trustedBarAxes &&
            x.nativeBase.aspectRatio==y.nativeBase.aspectRatio &&
            x.approvedBounds.trustedBarAxes==y.approvedBounds.trustedBarAxes &&
            x.approvedBounds.aspectRatio==y.approvedBounds.aspectRatio);
        // The trace is not authority; its path identifies the evaluated branch.
        Assert::IsTrue(trace.exitPath>=0 && trace.exitPath<=3);
    }
public:
    TEST_METHOD(UncertainTraceEarlyGateDoesNotAlterPresentation)
    {
        Fixture f;f.Seed();auto frame=f.Frame(101,false,true);
        auto input=frame.evidence;input.crop.automaticCropEnabled=false;
        UncertainPictureTrace trace;
        const auto result=ResolveUncertainPicturePresentation(input,frame.presentation,&trace);
        AssertTraceDoesNotAlterDecision(input,frame.presentation,trace,result);
        Assert::AreEqual(0,trace.exitPath);Assert::IsTrue(trace.anchorCurrent);
        Assert::IsFalse(trace.committedFull);Assert::IsFalse(result.retained);
    }
    TEST_METHOD(UncertainTraceConfirmedTranslationDoesNotAlterPresentation)
    {
        Fixture f;f.Seed();auto frame=f.Frame(101,false,false);
        auto input=frame.evidence;
        input.crop.verticalTranslationActive=true;input.crop.verticalTranslationPixels=2;
        input.crop.verticalTranslationBase=input.crop.geometry;
        input.crop.verticalTranslationSourceGeneration=input.crop.frameSourceGeneration;
        Decision proposed=Evaluate(input.crop);
        Assert::IsTrue(proposed.verticallyTranslated);
        input.candidate=proposed;input.confirmedPresentationResolved=true;
        UncertainPictureTrace trace;
        const auto result=ResolveUncertainPicturePresentation(input,proposed,&trace);
        AssertTraceDoesNotAlterDecision(input,proposed,trace,result);
        Assert::AreEqual(1,trace.exitPath);Assert::IsTrue(trace.anchorCurrent);
        Assert::IsFalse(result.retained);
    }
    TEST_METHOD(UncertainTraceCroppedFastPathDoesNotAlterPresentation)
    {
        Fixture f;f.Seed();auto frame=f.Frame(101,false,false);
        auto input=frame.evidence;Decision proposed=frame.presentation;
        // Exercise the native cropped fast path, not a fabricated translation
        // label without an accepted Classic translation owner.
        input.candidate=proposed;input.confirmedPresentationResolved=false;
        UncertainPictureTrace trace;
        const auto result=ResolveUncertainPicturePresentation(input,proposed,&trace);
        AssertTraceDoesNotAlterDecision(input,proposed,trace,result);
        Assert::AreEqual(2,trace.exitPath);Assert::IsTrue(trace.anchorCurrent);
        Assert::IsFalse(trace.retainedSamplingExtent);Assert::IsFalse(trace.unconfirmedVerticalFit);
        Assert::IsFalse(result.retained);
    }
    TEST_METHOD(UncertainTraceRecordsCurrentSamplingWithoutChangingPublishedGeometry)
    {
        Fixture f;f.Seed();auto frame=f.Frame(101,false,true);
        auto input=frame.evidence;input.observation.bottom+=2;
        UncertainPictureTrace trace;
        const auto result=ResolveUncertainPicturePresentation(input,frame.presentation,&trace);
        AssertTraceDoesNotAlterDecision(input,frame.presentation,trace,result);
        Assert::AreEqual(3,trace.exitPath);Assert::IsTrue(trace.anchorCurrent);
        Assert::IsTrue(trace.currentSampling);Assert::IsTrue(trace.retainedSamplingExtent);
        Assert::IsFalse(trace.submittedEnvelope);Assert::IsTrue(result.retained);
        Assert::IsFalse(result.expanded || result.currentPixelExtent);
        AssertSameBounds(NativeScope(),result.presentation.sourceBounds);
    }
    TEST_METHOD(UncertainTraceReportsOldEnvelopeWithoutUsingItAsCurrentGeometry)
    {
        Fixture f;f.Seed();auto frame=f.Frame(101,true,true);auto input=frame.evidence;
        input.submittedScopeAnchor.submittedEnvelopeAvailable=true;
        input.submittedScopeAnchor.submittedEnvelopeSourceSequence=100;
        input.submittedScopeAnchor.submittedEnvelope=NativeScope();
        input.submittedScopeAnchor.submittedEnvelope.bottom+=2;
        Decision proposed=frame.presentation;proposed.applyCrop=true;
        proposed.sourceBounds=NativeScope();
        UncertainPictureTrace trace;
        const auto result=ResolveUncertainPicturePresentation(input,proposed,&trace);
        AssertTraceDoesNotAlterDecision(input,proposed,trace,result);
        Assert::AreEqual(3,trace.exitPath);Assert::IsTrue(trace.submittedEnvelope);
        Assert::IsTrue(trace.unresolvedInspection);Assert::IsTrue(trace.retainSubmittedEnvelope);
        Assert::IsFalse(trace.currentSampling);Assert::IsTrue(result.retained);
        Assert::IsFalse(result.expanded || result.currentPixelExtent);
        AssertSameBounds(NativeScope(),result.presentation.sourceBounds);
    }
    TEST_METHOD(LoggedTwoRowVerticalFillRecordsNativePictureContinuity)
    {
        const auto selected = LoggedVerticalFill();
        const auto anchor = CommitSubmittedNativeScopeAnchor(selected);
        Assert::IsTrue(anchor.available);
        AssertSameBounds(selected.nativeCrop,anchor.crop);
        Assert::AreEqual(selected.sourceSequence,anchor.lastSubmittedSourceSequence);
        Assert::IsFalse(anchor.submittedOptionalFillAvailable,
            L"This native continuity witness does not grant retention of a vertical picture trim.");
    }
    TEST_METHOD(VerticalFillRejectsStaleShiftedUnselectedAndFailedSubmissions)
    {
        for (int variant=0;variant<11;++variant)
        {
            auto selected = LoggedVerticalFill();
            if (variant==0) --selected.selectedAdmission.optionalFillSourceSequence;
            if (variant==1) ++selected.selectedAdmission.sourceGeneration;
            if (variant==2) ++selected.selectedAdmission.presentationEpoch;
            if (variant==3) selected.selectedAdmission.optionalFillApplied=false;
            if (variant==4) selected.frameSubmitted=false;
            if (variant==5) selected.selectedAdmission.authorityOrigin=ActivePictureAuthorityOrigin::REMEMBERED_EDGE_RETURN;
            if (variant==6) selected.selectedAdmission.optionalFillScreenAspect=std::numeric_limits<double>::quiet_NaN();
            if (variant==7) selected.selectedAdmission.trustedCrop.top+=2;
            if (variant==8) selected.selectedOwner=DecisionOwner::VERTICAL_TRANSLATION;
            if (variant==9) selected.selectedAdmission.optionalFillRetained=true;
            if (variant==10) {
                selected.submittedBounds.top+=2;selected.submittedBounds.bottom+=2;
                selected.selectedAdmission.optionalFillSourceBounds=selected.submittedBounds;
            }
            Assert::IsFalse(CommitSubmittedNativeScopeAnchor(selected).available);
        }
    }
    TEST_METHOD(VerticalFillAnchorCannotPromoteOldCaptionEnvelopeAcrossMissingObservation)
    {
        auto selected = LoggedVerticalFill();
        selected.previous = CommitSubmittedNativeScopeAnchor(selected);
        Assert::IsTrue(selected.previous.available);
        ++selected.sourceSequence;
        selected.selectedOwner=DecisionOwner::OUTWARD_FIT;
        selected.selectedAdmission.optionalFillApplied=false;
        selected.submittedBounds=selected.nativeCrop;
        selected.submittedBounds.bottom=1982;
        auto anchor=CommitSubmittedNativeScopeAnchor(selected);
        Assert::IsTrue(anchor.submittedEnvelopeAvailable);

        Fixture fixture;
        auto frame=fixture.Frame(selected.sourceSequence+1,true,true);
        auto& evidence=frame.evidence;
        evidence.crop.geometry=selected.nativeCrop;
        evidence.crop.latestObservationSupportsCrop=false;
        evidence.crop.nearBlackEpisodeRetainCrop=false;
        evidence.crop.nearBlackEpisodeFullRaster=true;
        evidence.submittedScopeAnchor=anchor;
        const auto fallback=ResolveUncertainPicturePresentation(evidence,Evaluate(evidence.crop));
        Assert::IsTrue(fallback.retained);
        Assert::AreEqual(262,fallback.presentation.sourceBounds.top);
        Assert::AreEqual(1898,fallback.presentation.sourceBounds.bottom);
        AssertSameBounds(selected.nativeCrop,fallback.nativeCrop);

        evidence.crop.fullRasterPresentationAuthoritative=true;
        Assert::IsFalse(ResolveUncertainPicturePresentation(evidence,Evaluate(evidence.crop)).retained);
        evidence.crop.fullRasterPresentationAuthoritative=false;
        ++evidence.crop.frameSourceGeneration;
        Assert::IsFalse(ResolveUncertainPicturePresentation(evidence,Evaluate(evidence.crop)).retained);
    }
    // Policy replay of the observed Nov 28 source 2791 dark-shot failure.
    // Native input for the exact trigger was not saved; this fixture reproduces
    // logged bounds/context and the real resolver -> final fill -> submit route.
    TEST_METHOD(Logged2791RawSamplingCannotChangeEstablishedAspectOrSubmittedFill)
    {
        const ActivePictureBounds native{0,274,3840,1884,3840,2160,3840.0/1610.0,
            ActivePictureBounds::BarAxes::TOP_BOTTOM};
        ActivePictureTransitionModel model;
        ActivePictureTransitionDecision accepted;
        for(uint64_t sequence=2780;sequence<=2790;++sequence)
            accepted=model.Observe({native,sequence,true,
                ActivePictureClassification::BAR_CROP_TRUSTED,23.976});
        Assert::IsTrue(accepted.stable);
        AssertSameBounds(native,accepted.stableBounds);
        Fixture fixture;
        const auto frame = [&](uint64_t sequence,bool missing,bool recovery,
            const ActivePictureBounds& acceptedNative) {
            auto input=fixture.Frame(sequence,missing,recovery);
            input.crop.geometry=acceptedNative;
            input.presentation=Evaluate(input.crop);
            input.evidence.crop=input.crop;
            input.evidence.candidate=input.presentation;
            input.evidence.retentionBounds=native;
            input.evidence.observedTrustedCrop=native;
            input.evidence.observation=missing?ActivePictureBounds{}:native;
            if(recovery && !missing) {
                input.evidence.observation.top=272;
                input.evidence.observation.bottom=sequence%2?1886:1888;
            }
            return input;
        };
        const auto seed=frame(2790,false,false,accepted.stableBounds);
        const auto selected=EvaluateFinalAspectLimitFill(seed);
        Assert::IsTrue(selected.applied);
        Assert::AreEqual(28,selected.sourceBounds.left);
        Assert::AreEqual(3810,selected.sourceBounds.right);
        fixture.Submit(seed,selected,true,SubtitlePreviewMode::GeneratedGrayBackground);
        const auto initialAnchor=fixture.anchor;
        const PresentationRect screen{0,0,2000,1125};
        const auto destination=[&](const ActivePictureBounds& b) {
            return FitCenteredAspect(double(b.right-b.left)/(b.bottom-b.top),screen).picture;
        };
        const auto expectedTarget=destination(selected.sourceBounds);
        for(uint64_t sequence=2791;sequence<=2910;++sequence) {
            // Near-black entry, measured/skipped frames, then ordinary exit.
            auto raw=native;
            raw.top=272;raw.bottom=sequence%2?1886:1888;
            raw.aspectRatio=double(raw.right-raw.left)/(raw.bottom-raw.top);
            accepted=model.Observe({raw,sequence,true,
                ActivePictureClassification::BAR_CROP_TRUSTED,23.976});
            Assert::IsTrue(accepted.stable);
            Assert::IsFalse(accepted.publish);
            AssertSameBounds(native,accepted.stableBounds);
            auto current=frame(sequence,sequence%3==0,sequence<2870,accepted.stableBounds);
            current.uncertainPicture=ResolveUncertainPicturePresentation(
                current.evidence,current.presentation);
            current.presentation=current.uncertainPicture.presentation;
            AssertSameBounds(native,current.presentation.sourceBounds);
            Assert::IsFalse(current.presentation.outwardExpanded);
            const auto fill=EvaluateFinalAspectLimitFill(current);
            Assert::IsTrue(fill.applied);
            AssertSameBounds(selected.sourceBounds,fill.sourceBounds);
            const auto actualTarget=destination(fill.sourceBounds);
            Assert::AreEqual(expectedTarget.left,actualTarget.left);
            Assert::AreEqual(expectedTarget.top,actualTarget.top);
            Assert::AreEqual(expectedTarget.right,actualTarget.right);
            Assert::AreEqual(expectedTarget.bottom,actualTarget.bottom);
            fixture.Submit(current,fill,true,SubtitlePreviewMode::GeneratedGrayBackground);
            AssertSameBounds(native,fixture.anchor.crop);
            if(sequence<2870)
                Assert::AreEqual(initialAnchor.lastSubmittedSourceSequence,
                    fixture.anchor.lastSubmittedSourceSequence,
                    L"Current optional presentation must not renew native picture authority.");
        }
    }

    TEST_METHOD(SubtitleEvidenceAndLegacyFitFlagsNeverChangeNativeFillOrDestination)
    {
        for(auto mode:{SubtitlePreviewMode::None,SubtitlePreviewMode::BlackBackground,
            SubtitlePreviewMode::GeneratedGrayBackground})
        for(auto origin:{ConfirmedFitOwnershipOrigin::CURRENT_CAPTION,
            ConfirmedFitOwnershipOrigin::CURRENT_UI_OVERLAY}) {
            Fixture fixture;fixture.Seed();
            const auto baseline=EvaluateFinalAspectLimitFill(fixture.Frame(101));
            const PresentationRect screen{0,0,2000,1125};
            const auto target=[&](const ActivePictureBounds& b) {
                return FitCenteredAspect(double(b.right-b.left)/(b.bottom-b.top),screen).picture;
            };
            const auto expectedTarget=target(baseline.sourceBounds);
            for(uint64_t sequence=102;sequence<126;++sequence) {
                auto input=fixture.Frame(sequence,sequence%3==0,sequence%2==0);
                auto& crop=input.crop;
                crop.outwardPresentationActive=crop.outwardExpansionAvailable=true;
                crop.outwardExpansion=crop.geometry;
                crop.outwardExpansion.top=120;crop.outwardExpansion.bottom=2048;
                crop.outwardExpansionSourceGeneration=crop.frameSourceGeneration;
                crop.verticalTranslationConfirmationPending=sequence%2==0;
                crop.verticalFitConfirmationPending=sequence%2!=0;
                crop.verticalInspectionPending=true;
                input.presentation=Evaluate(crop);
                input.evidence.crop=crop;
                input.evidence.candidate=input.presentation;
                input.evidence.confirmedPresentationResolved=true;
                auto& legacy=input.evidence.confirmedFitOwnership;
                legacy.available=true;legacy.origin=origin;
                legacy.nativeBase=crop.geometry;legacy.approvedBounds=crop.outwardExpansion;
                legacy.sourceGeneration=crop.frameSourceGeneration;
                legacy.sourceSequence=sequence;legacy.presentationEpoch=crop.framePresentationEpoch;
                input.presentation.confirmedFitOwnership=legacy;
                input.evidence.candidate=input.presentation;
                input.uncertainPicture=ResolveUncertainPicturePresentation(input.evidence,input.presentation);
                input.presentation=input.uncertainPicture.presentation;
                // These historical flags cannot retire the detector-approved
                // fill, even when analysis is current, late, or unavailable.
                input.protectedCaptionFit=true;
                input.currentConfirmedPresentationConflict=true;
                input.samplingCompetingPresentation=true;
                AssertSameBounds(NativeScope(),input.presentation.sourceBounds);
                Assert::IsFalse(input.presentation.outwardExpanded);
                const auto fill=EvaluateFinalAspectLimitFill(input);
                Assert::IsTrue(fill.applied);
                AssertSameBounds(baseline.sourceBounds,fill.sourceBounds);
                const auto destination=target(fill.sourceBounds);
                Assert::AreEqual(expectedTarget.left,destination.left);
                Assert::AreEqual(expectedTarget.top,destination.top);
                Assert::AreEqual(expectedTarget.right,destination.right);
                Assert::AreEqual(expectedTarget.bottom,destination.bottom);
                fixture.Submit(input,fill,true,mode,sequence%4==0);
                AssertSameBounds(NativeScope(),fixture.anchor.crop);
            }
        }
    }

    TEST_METHOD(ClassicSameSizeTranslationPreservesConfiguredFillAndPictureScale)
    {
        for(auto origin:{ActivePictureAuthorityOrigin::NATIVE,
            ActivePictureAuthorityOrigin::SPARSE_TRANSITION_EXPERIMENT,
            ActivePictureAuthorityOrigin::REMEMBERED_EDGE_RETURN}) {
        Fixture fixture;fixture.Seed();
        const auto baseline=EvaluateFinalAspectLimitFill(fixture.Frame(101));
        for(bool missing:{false,true}) {
            auto input=fixture.Frame(missing?103:102,missing,true);
            auto& crop=input.crop;crop.authorityOrigin=origin;
            crop.verticalTranslationActive=true;
            crop.verticalTranslationPixels=112;
            crop.verticalTranslationBase=crop.geometry;
            crop.verticalTranslationSourceGeneration=crop.frameSourceGeneration;
            input.presentation=Evaluate(crop);
            input.evidence.crop=crop;input.evidence.candidate=input.presentation;
            input.evidence.confirmedPresentationResolved=true;
            input.uncertainPicture=ResolveUncertainPicturePresentation(input.evidence,input.presentation);
            input.presentation=input.uncertainPicture.presentation;
            Assert::IsTrue(input.presentation.verticallyTranslated);
            const auto fill=EvaluateFinalAspectLimitFill(input);
            Assert::IsTrue(fill.applied);
            Assert::AreEqual(baseline.sourceBounds.left,fill.sourceBounds.left);
            Assert::AreEqual(baseline.sourceBounds.right,fill.sourceBounds.right);
            Assert::AreEqual(baseline.sourceBounds.top+112,fill.sourceBounds.top);
            Assert::AreEqual(baseline.sourceBounds.bottom+112,fill.sourceBounds.bottom);
            const PresentationRect screen{0,0,2000,1125};
            const auto before=FitCenteredAspect(double(baseline.sourceBounds.right-baseline.sourceBounds.left)/
                (baseline.sourceBounds.bottom-baseline.sourceBounds.top),screen).picture;
            const auto after=FitCenteredAspect(double(fill.sourceBounds.right-fill.sourceBounds.left)/
                (fill.sourceBounds.bottom-fill.sourceBounds.top),screen).picture;
            Assert::AreEqual(before.right-before.left,after.right-after.left);
            Assert::AreEqual(before.bottom-before.top,after.bottom-after.top);
        }
        }
    }



    TEST_METHOD(LoggedNativeFillSurvivesThreeMeasuredSkippedNearBlackCyclesWithoutRenewingAr)
    {
        Fixture fixture;fixture.Seed();
        for(uint64_t sequence=101;sequence<=106;++sequence)
        {
            auto input=fixture.Frame(sequence,sequence%2==0,true);
            Assert::AreEqual(int(DecisionOwner::NEAR_BLACK_EPISODE),int(input.presentation.owner));
            const auto fill=EvaluateFinalAspectLimitFill(input);AssertLoggedFill(fill);
            Assert::IsTrue(fill.retainedSubmittedFill);
            fixture.Submit(input,fill);
            Assert::IsTrue(fixture.anchor.submittedOptionalFillAvailable);
            Assert::AreEqual(uint64_t(100),fixture.anchor.lastSubmittedSourceSequence,
                L"Retaining displayed fill must never renew native picture authority.");
            Assert::AreEqual(sequence,fixture.anchor.lastSubmittedPresentationSourceSequence);
            Assert::AreEqual(sequence,fixture.anchor.submittedOptionalFillSourceSequence);
            AssertSameBounds(NativeScope(),fixture.anchor.crop);
        }
    }
    TEST_METHOD(MeasuredUncertainRetentionAndSkippedRecoveryUseTheSameSubmittedFill)
    {
        Fixture fixture;fixture.Seed();
        for(uint64_t sequence=101;sequence<=108;++sequence)
        {
            auto input=fixture.Frame(sequence,sequence%2==0,true);
            input.uncertainPicture.retained=sequence%2!=0;
            input.uncertainPicture.nativeCrop=NativeScope();input.uncertainPicture.presentation=input.presentation;
            const auto fill=EvaluateFinalAspectLimitFill(input);AssertLoggedFill(fill);
            Assert::IsTrue(fill.retainedSubmittedFill);
            fixture.Submit(input,fill);
            Assert::AreEqual(uint64_t(100),fixture.anchor.lastSubmittedSourceSequence);
        }
    }
    TEST_METHOD(RawProvisionalOccupancyAndHeldCaptionFlagsDoNotRevokeSubmittedSideFill)
    {
        Fixture fixture;fixture.Seed();
        auto input=fixture.Frame(101,false,true);
        input.samplingCompetingPresentation=true;
        input.crop.currentVisibleBoundsAvailable=true;input.crop.currentVisibleBase=NativeScope();
        input.crop.currentVisibleSourceGeneration=7;input.crop.currentVisibleSourceSequence=101;
        input.crop.currentVisibleBounds={0,0,3840,2160,3840,2160};
        input.evidence.observation=input.crop.currentVisibleBounds;
        input.evidence.crop=input.crop;
        const auto fill=EvaluateFinalAspectLimitFill(input);AssertLoggedFill(fill);
        Assert::IsTrue(fill.retainedSubmittedFill);
        AssertSameBounds(NativeScope(),input.presentation.sourceBounds);
    }
    TEST_METHOD(SubtitleConflictFlagsCannotVetoCurrentConfiguredMovieFill)
    {
        for(bool measured:{false,true})for(bool retained:{false,true}) {
            Fixture fixture;fixture.Seed();auto input=fixture.Frame(101,!measured,true);
            input.uncertainPicture.retained=retained;
            input.uncertainPicture.nativeCrop=NativeScope();input.uncertainPicture.presentation=input.presentation;
            input.currentConfirmedPresentationConflict=input.protectedCaptionFit=true;
            AssertLoggedFill(EvaluateFinalAspectLimitFill(input));
        }
    }
    TEST_METHOD(OldCaptionFullWidthEpisodeCannotDisableCurrentConfiguredFill)
    {
        Fixture fixture;fixture.Seed();
        const NearBlackSideFillEpisode episode{101,2,4,41,53,2.35,2.42,true,7,13};
        fixture.anchor.submittedOptionalFillAvailable=false;
        fixture.anchor.submittedFullWidthEpisode=episode;
        fixture.anchor.submittedFullWidthNative=NativeScope();
        fixture.anchor.submittedFullWidthReceiptSequence=101;
        for(uint64_t sequence=102;sequence<145;++sequence) {
            auto input=fixture.Frame(sequence,sequence%3==0,true);
            input.nearBlackSideFillEpisode=episode;
            input.protectedCaptionFit=input.currentConfirmedPresentationConflict=true;
            const auto fill=EvaluateFinalAspectLimitFill(input);
            AssertLoggedFill(fill);
            Assert::IsFalse(fill.nearBlackFullWidthSelection,
                L"A historical caption presentation is never a veto of current movie fill.");
        }
    }
    TEST_METHOD(ExplicitNlsGeometryOwnershipRemainsIndependentOfCaptionFlags)
    {
        for(bool caption:{false,true}) {
            Fixture fixture;fixture.Seed();auto input=fixture.Frame(101,true,true);
            input.nlsOwnsPresentationGeometry=true;
            input.protectedCaptionFit=input.currentConfirmedPresentationConflict=caption;
            const auto fill=EvaluateFinalAspectLimitFill(input);
            Assert::IsFalse(fill.applied);
            AssertSameBounds(NativeScope(),fill.sourceBounds);
        }
    }
    TEST_METHOD(CurrentScreenLimitsAndFillTogglesTakeEffectImmediately)
    {
        for(int variant=0;variant<6;++variant) {
            Fixture fixture;fixture.Seed();auto input=fixture.Frame(101,true,true);
            if(variant==0)input.configured.screenAspect=2.36;
            if(variant==1)input.configuredScreenActive=false;
            if(variant==2)input.configured.cropWiderContentToFillScreen=false;
            if(variant==3)input.configured.widerAspectLimit=2.38;
            if(variant==4)input.configured.screenAspect=16.0/9.0;
            if(variant==5)input.configured.screenAspect=0.0;
            auto currentPolicy=input.configured;
            currentPolicy.trustedContentAuthorityAccepted=input.configuredScreenActive;
            currentPolicy.sourceBounds=NativeScope();
            const auto expected=EvaluateAspectLimitFill(currentPolicy);
            const auto actual=EvaluateFinalAspectLimitFill(input);
            Assert::AreEqual(expected.applied,actual.applied);
            AssertSameBounds(expected.sourceBounds,actual.sourceBounds);
            Assert::IsFalse(actual.retainedSubmittedFill);
        }
    }
    TEST_METHOD(CurrentCoreOrMatchingAnchorReplacesStaleCertificatesWithoutBorrowingWrongGeometry)
    {
        for(int variant=0;variant<7;++variant) {
            Fixture fixture;fixture.Seed();auto input=fixture.Frame(101,true,true);
            if(variant==0)++input.crop.frameSourceGeneration;
            if(variant==1)++input.crop.framePresentationEpoch;
            if(variant==2)input.crop.geometry.top+=2;
            if(variant==3)input.crop.geometry.bottom-=2;
            if(variant==4)input.crop.rasterWidth=1920;
            if(variant==5)input.crop.geometrySourceGeneration=6;
            if(variant==6)++input.evidence.presentationEpoch;
            const bool rasterFallback=variant==0||variant==1||variant==4||variant==6;
            auto expectedBase=variant==5?NativeScope():input.crop.geometry;
            if(rasterFallback)expectedBase={0,0,input.crop.rasterWidth,2160,input.crop.rasterWidth,2160,
                double(input.crop.rasterWidth)/2160.0,ActivePictureBounds::BarAxes::NONE};
            auto currentPolicy=input.configured;
            currentPolicy.trustedContentAuthorityAccepted=!rasterFallback;
            currentPolicy.sourceBounds=expectedBase;
            const auto expected=EvaluateAspectLimitFill(currentPolicy);
            const auto actual=EvaluateFinalAspectLimitFill(input);
            Assert::AreEqual(expected.applied,actual.applied);
            AssertSameBounds(expected.sourceBounds,actual.sourceBounds);
            if(variant!=5)Assert::IsFalse(actual.retainedSubmittedFill);
        }
    }
    TEST_METHOD(ProposalAndFailedSubmissionCannotSeedAnOptionalFillWitness)
    {
        for(int variant=0;variant<3;++variant)
        {
            Fixture fixture;const auto input=fixture.Frame(100);
            auto fill=EvaluateFinalAspectLimitFill(input);AssertLoggedFill(fill);
            if(variant==0)fixture.Submit(input,fill,false);
            if(variant==1){fill.applied=false;fixture.Submit(input,fill);}
            if(variant==2)
            {
                auto commit=fixture.Selected(input,fill);
                commit.selectedAdmission.optionalFillRetained=true;
                fixture.anchor=CommitSubmittedNativeScopeAnchor(commit);
            }
            Assert::IsFalse(fixture.anchor.submittedOptionalFillAvailable);
            const auto held=EvaluateFinalAspectLimitFill(fixture.Frame(101,true,true));
            AssertLoggedFill(held);
            Assert::IsFalse(held.retainedSubmittedFill,
                L"Fresh core geometry may compute current fill, but failed proposals cannot claim a retained receipt.");
        }
    }
    TEST_METHOD(SelectedWitnessMustMatchSourceAdmissionAndActualCenteredOutput)
    {
        for(int variant=0;variant<8;++variant)
        {
            Fixture fixture;const auto input=fixture.Frame(100);
            const auto fill=EvaluateFinalAspectLimitFill(input);
            auto commit=fixture.Selected(input,fill);
            if(variant==0)commit.selectedAdmission.optionalFillApplied=false;
            if(variant==1)--commit.selectedAdmission.optionalFillSourceSequence;
            if(variant==2)++commit.selectedAdmission.sourceGeneration;
            if(variant==3)++commit.selectedAdmission.presentationEpoch;
            if(variant==4)commit.selectedAdmission.trustedCrop.top+=2;
            if(variant==5){commit.submittedBounds.left+=2;commit.selectedAdmission.optionalFillSourceBounds=commit.submittedBounds;}
            if(variant==6)commit.selectedAdmission.optionalFillScreenAspect=std::numeric_limits<double>::quiet_NaN();
            if(variant==7)commit.selectedAdmission.optionalFillRetained=true;
            const auto anchor=CommitSubmittedNativeScopeAnchor(commit);
            Assert::IsFalse(anchor.submittedOptionalFillAvailable);
        }
    }
    TEST_METHOD(FailedRetainedSubmissionDoesNotAdvanceNativeOrFillWatermarks)
    {
        Fixture fixture;fixture.Seed();const auto prior=fixture.anchor;
        const auto input=fixture.Frame(101,true,true);
        const auto fill=EvaluateFinalAspectLimitFill(input);AssertLoggedFill(fill);
        fixture.Submit(input,fill,false);
        Assert::AreEqual(prior.lastSubmittedSourceSequence,fixture.anchor.lastSubmittedSourceSequence);
        Assert::AreEqual(prior.lastSubmittedPresentationSourceSequence,fixture.anchor.lastSubmittedPresentationSourceSequence);
        Assert::AreEqual(prior.submittedOptionalFillSourceSequence,fixture.anchor.submittedOptionalFillSourceSequence);
        AssertSameBounds(prior.submittedOptionalFill,fixture.anchor.submittedOptionalFill);
        Assert::IsTrue(EvaluateFinalAspectLimitFill(fixture.Frame(102,true,true)).retainedSubmittedFill);
    }
    TEST_METHOD(SuccessfulSupersedingOutputRetiresTheFillCertificate)
    {
        for(int variant=0;variant<4;++variant)
        {
            Fixture fixture;fixture.Seed();auto input=fixture.Frame(101,false,true);
            auto selected=fixture.Selected(input,{});
            selected.selectedAdmission.optionalFillApplied=selected.selectedAdmission.optionalFillRetained=false;
            selected.submittedBounds=NativeScope();
            if(variant==1){selected.selectedOwner=DecisionOwner::OUTWARD_FIT;selected.submittedBounds.bottom=2000;}
            if(variant==2){selected.selectedOwner=DecisionOwner::VERTICAL_TRANSLATION;selected.submittedBounds.top+=40;selected.submittedBounds.bottom+=40;}
            if(variant==3){selected.fullRasterAuthority=true;selected.selectedOwner=DecisionOwner::FULL_RASTER;selected.submittedBounds={0,0,3840,2160,3840,2160};}
            fixture.anchor=CommitSubmittedNativeScopeAnchor(selected);
            Assert::IsFalse(fixture.anchor.submittedOptionalFillAvailable);
            const auto result=EvaluateFinalAspectLimitFill(fixture.Frame(102,true,true));
            Assert::IsFalse(result.retainedSubmittedFill);
        }
    }

    TEST_METHOD(NoCaptionMovedCueAndHeldUnknownSnapshotKeepTheSameNativeFill)
    {
        for(const auto mode:{SubtitlePreviewMode::None,SubtitlePreviewMode::BlackBackground,
            SubtitlePreviewMode::GeneratedGrayBackground})
        {
            Fixture fixture;fixture.Seed();
            for(uint64_t sequence=101;sequence<=106;++sequence)
            {
                const bool measured=sequence<104,confirmed=sequence!=101 && measured;
                const bool held=sequence>=104;
                const ActivePictureBounds caption={1400,1820,2440,1980,3840,2160};
                const auto relocated=MappedGlyphs(caption,1450);
                auto input=fixture.Frame(sequence,!measured,true);
                input.currentConfirmedPresentationConflict=ConfirmedSubtitleConflictsWithHorizontalFill(
                    confirmed,measured,mode,mode!=SubtitlePreviewMode::None,caption,relocated,
                    fixture.anchor.submittedOptionalFill);
                Assert::IsFalse(input.currentConfirmedPresentationConflict);
                const auto fill=EvaluateFinalAspectLimitFill(input);AssertLoggedFill(fill);
                Assert::IsTrue(fill.retainedSubmittedFill);
                fixture.Submit(input,fill,true,mode,held);
                Assert::IsTrue(fixture.anchor.submittedOptionalFillAvailable);
                Assert::AreEqual(uint64_t(100),fixture.anchor.lastSubmittedSourceSequence);
                Assert::AreEqual(sequence,fixture.anchor.submittedOptionalFillSourceSequence);
            }
        }
    }
    TEST_METHOD(OnlyFreshConfirmedDisplayedGlyphFootprintsVetoHorizontalFill)
    {
        const ActivePictureBounds nativeOutside={4,1840,400,1970,3840,2160};
        const ActivePictureBounds nativeInside={1400,1840,2440,1970,3840,2160};
        const ActivePictureBounds filled={38,278,3802,1880,3840,2160};
        auto moved=MappedGlyphs(nativeOutside,1400);
        Assert::IsTrue(ConfirmedSubtitleConflictsWithHorizontalFill(true,true,
            SubtitlePreviewMode::None,false,nativeOutside,moved,filled));
        for(const auto mode:{SubtitlePreviewMode::BlackBackground,SubtitlePreviewMode::GeneratedGrayBackground})
        {
            moved=MappedGlyphs(nativeOutside,1400);
            Assert::IsFalse(ConfirmedSubtitleConflictsWithHorizontalFill(true,true,mode,true,nativeOutside,moved,filled),
                L"A successfully erased native source card must not veto safely centered moved glyphs.");
            moved=MappedGlyphs(nativeInside,4);
            Assert::IsTrue(ConfirmedSubtitleConflictsWithHorizontalFill(true,true,mode,true,nativeInside,moved,filled));
            moved=MappedGlyphs(nativeInside,2800);
            Assert::IsTrue(ConfirmedSubtitleConflictsWithHorizontalFill(true,true,mode,true,nativeInside,moved,filled));
            moved=MappedGlyphs(nativeOutside,1400);
            Assert::IsTrue(ConfirmedSubtitleConflictsWithHorizontalFill(true,true,mode,false,nativeOutside,moved,filled));
            Assert::IsFalse(ConfirmedSubtitleConflictsWithHorizontalFill(false,true,mode,false,nativeOutside,moved,filled));
            Assert::IsFalse(ConfirmedSubtitleConflictsWithHorizontalFill(true,false,mode,false,nativeOutside,moved,filled));
        }
    }
    TEST_METHOD(BlankFullWidthPanelsDoNotVetoSafeGlyphsButMappedGlyphsOutsideTheTrimDo)
    {
        const ActivePictureBounds inside={100,1840,3740,1970,3840,2160};
        const ActivePictureBounds nearTrim={60,1840,300,1970,3840,2160};
        const ActivePictureBounds filled={38,278,3802,1880,3840,2160};
        for(const auto mode:{SubtitlePreviewMode::BlackBackground,SubtitlePreviewMode::GeneratedGrayBackground})
        {
            auto moved=MappedGlyphs(inside,100);
            Assert::AreEqual(0,moved.destination.left);Assert::AreEqual(3840,moved.destination.right);
            Assert::IsFalse(ConfirmedSubtitleConflictsWithHorizontalFill(true,true,mode,true,inside,moved,filled));
            moved.centeredGlyphMapping=false;
            Assert::IsFalse(ConfirmedSubtitleConflictsWithHorizontalFill(true,true,mode,true,inside,moved,filled));
            moved=MappedGlyphs(nearTrim,10);
            Assert::IsTrue(ConfirmedSubtitleConflictsWithHorizontalFill(true,true,mode,true,nearTrim,moved,filled));
            moved=MappedGlyphs(nearTrim,60);moved.centeredGlyphMapping=false;
            moved.destination.left=-50;moved.destination.right=3790;
            Assert::IsTrue(ConfirmedSubtitleConflictsWithHorizontalFill(true,true,mode,true,nearTrim,moved,filled));
        }
    }
    TEST_METHOD(AdvancedLogicalTranslationWithNativeActualBoundsRetainsFillButRealShiftDoesNot)
    {
        for(const auto mode:{SubtitlePreviewMode::BlackBackground,SubtitlePreviewMode::GeneratedGrayBackground})
        {
            Fixture fixture;fixture.Seed();auto input=fixture.Frame(101,true,true);
            input.presentation.owner=DecisionOwner::VERTICAL_TRANSLATION;
            input.presentation.verticallyTranslated=true;input.presentation.verticalTranslationPixels=32;
            input.crop.verticalTranslationActive=true;input.crop.verticalTranslationPixels=32;
            input.crop.verticalTranslationSourceGeneration=7;input.crop.verticalTranslationBase=NativeScope();
            const auto fill=EvaluateFinalAspectLimitFill(input);AssertLoggedFill(fill);
            Assert::IsTrue(fill.retainedSubmittedFill);
            Assert::IsTrue(CanRecordSubtitleOptionalAspectFill(input.crop,input.presentation,fill,mode,
                false,false,false,false,true,ActivePictureAuthorityOrigin::NATIVE));
            Assert::IsFalse(CanRecordSubtitleOptionalAspectFill(input.crop,input.presentation,fill,
                SubtitlePreviewMode::None,false,false,false,false,true,ActivePictureAuthorityOrigin::NATIVE));
            auto shifted=input;shifted.presentation.sourceBounds.top+=32;shifted.presentation.sourceBounds.bottom+=32;
            Assert::IsFalse(EvaluateFinalAspectLimitFill(shifted).retainedSubmittedFill);
            Assert::IsFalse(CanRecordSubtitleOptionalAspectFill(shifted.crop,shifted.presentation,fill,mode,
                false,false,false,false,true,ActivePictureAuthorityOrigin::NATIVE));
        }
    }
    TEST_METHOD(QueuedRetainedFillRevalidatesTheLiveSelectedCertificateBeforeUsingItsGeometry)
    {
        for(bool supersedingTranslation:{false,true})
        {
            Fixture live;live.Seed();
            // N was prepared using successfully submitted K. Its immutable
            // admission packet does not acquire the right to overrule N-1.
            auto preparation=live;
            const auto preparedFrame=preparation.Frame(102,true,true);
            const auto preparedFill=EvaluateFinalAspectLimitFill(preparedFrame);AssertLoggedFill(preparedFill);
            Assert::IsTrue(preparedFill.retainedSubmittedFill);
            auto queued=preparation.Selected(preparedFrame,preparedFill,false);
            const auto allowed=RevalidateRetainedNativeFillSelection(queued);
            Assert::IsFalse(allowed.deauthorized);
            AssertSameBounds(preparedFill.sourceBounds,allowed.sourceBounds);
            Assert::IsTrue(allowed.selectedAdmission.optionalFillApplied &&
                allowed.selectedAdmission.optionalFillRetained && allowed.nativeCropAvailable);
            Assert::AreEqual(uint64_t(100),live.anchor.submittedOptionalFillSourceSequence,
                L"A geometry-only dry run must not publish its candidate to live submission state.");

            auto interveningFrame=live.Frame(101,true,true);
            auto intervening=live.Selected(interveningFrame,{});
            if(supersedingTranslation)
            {
                intervening.selectedOwner=DecisionOwner::VERTICAL_TRANSLATION;
                intervening.submittedBounds.top+=40;intervening.submittedBounds.bottom+=40;
            }
            live.anchor=CommitSubmittedNativeScopeAnchor(intervening);
            Assert::IsFalse(live.anchor.submittedOptionalFillAvailable);
            const auto nativeWatermark=live.anchor.lastSubmittedSourceSequence;

            // Selection must consult the live post-N-1 anchor, not the lease
            // copy held by N's earlier analysis/admission snapshot.
            queued.previous=live.anchor;
            const auto rejected=RevalidateRetainedNativeFillSelection(queued);
            Assert::IsTrue(rejected.deauthorized);
            AssertSameBounds(NativeScope(),rejected.sourceBounds);
            Assert::IsFalse(rejected.selectedAdmission.optionalFillApplied);
            Assert::IsFalse(rejected.selectedAdmission.optionalFillRetained);
            Assert::IsFalse(rejected.nativeCropAvailable);
            queued.submittedBounds=rejected.sourceBounds;
            queued.selectedAdmission=rejected.selectedAdmission;
            queued.nativeCropAvailable=rejected.nativeCropAvailable;
            queued.frameSubmitted=true;
            const auto afterFallback=CommitSubmittedNativeScopeAnchor(queued);
            Assert::IsFalse(afterFallback.submittedOptionalFillAvailable);
            Assert::AreEqual(nativeWatermark,afterFallback.lastSubmittedSourceSequence,
                L"A stale geometry fallback cannot renew native AR merely because it displays the native rectangle.");

            auto fresh=queued;fresh.nativeCropAvailable=true;
            fresh.selectedAdmission.optionalFillRetained=false;
            fresh.selectedAdmission.optionalFillApplied=true;
            fresh.submittedBounds=preparedFill.sourceBounds;
            const auto ordinary=RevalidateRetainedNativeFillSelection(fresh);
            Assert::IsFalse(ordinary.deauthorized,
                L"The selected-lease guard leaves ordinary fresh-fill admission to its existing contract.");
            AssertSameBounds(fresh.submittedBounds,ordinary.sourceBounds);
            Assert::IsTrue(ordinary.selectedAdmission.optionalFillApplied && ordinary.nativeCropAvailable);
        }
    }




    TEST_METHOD(RetainedWitnessRecordingDoesNotPermitNewFillDuringRecoveryOrUnsafePlacement)
    {
        Fixture fixture;fixture.Seed();auto input=fixture.Frame(101,true,true);
        auto fill=EvaluateFinalAspectLimitFill(input);Assert::IsTrue(fill.retainedSubmittedFill);
        for(const auto mode:{SubtitlePreviewMode::None,SubtitlePreviewMode::BlackBackground,
            SubtitlePreviewMode::GeneratedGrayBackground})
        {
            Assert::IsTrue(CanRecordSubtitleOptionalAspectFill(input.crop,input.presentation,fill,mode,
                false,false,false,false,true,ActivePictureAuthorityOrigin::NATIVE));
            Assert::IsTrue(CanRecordSubtitleOptionalAspectFill(input.crop,input.presentation,fill,mode,
                true,false,false,false,true,ActivePictureAuthorityOrigin::NATIVE));
            auto fresh=fill;fresh.retainedSubmittedFill=false;
            Assert::IsFalse(CanRecordSubtitleOptionalAspectFill(input.crop,input.presentation,fresh,mode,
                false,false,false,false,true,ActivePictureAuthorityOrigin::NATIVE));
            Assert::IsFalse(CanRecordSubtitleOptionalAspectFill(input.crop,input.presentation,fresh,mode,
                true,false,false,false,true,ActivePictureAuthorityOrigin::NATIVE));
            Assert::IsFalse(CanRecordSubtitleOptionalAspectFill(input.crop,input.presentation,fill,mode,
                false,true,false,false,true,ActivePictureAuthorityOrigin::NATIVE));
            Assert::IsFalse(CanRecordSubtitleOptionalAspectFill(input.crop,input.presentation,fill,mode,
                false,false,true,false,true,ActivePictureAuthorityOrigin::NATIVE));
            Assert::IsFalse(CanRecordSubtitleOptionalAspectFill(input.crop,input.presentation,fill,mode,
                false,false,false,true,true,ActivePictureAuthorityOrigin::NATIVE));
            auto expanded=input.presentation;expanded.outwardExpanded=true;expanded.sourceBounds.bottom+=20;
            Assert::IsFalse(CanRecordSubtitleOptionalAspectFill(input.crop,expanded,fill,mode,
                false,false,false,false,true,ActivePictureAuthorityOrigin::NATIVE));
        }
    }
};
}
