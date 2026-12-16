#include "pch.h"
#include "CppUnitTest.h"
#include <vprenderer/AlphaSourceCropPolicy.h>
#include <ActivePictureTransitionModel.h>
#include <SubtitlePreviewMode.h>
#include <NlsGeometryPolicy.h>

using namespace Microsoft::VisualStudio::CppUnitTestFramework;
using namespace AlphaSourceCrop;

namespace Tests
{
    namespace
    {
        ActivePictureBounds IncidentScope()
        {
            return {0,278,3840,1880,3840,2160,3840.0/1602.0,
                ActivePictureBounds::BarAxes::TOP_BOTTOM};
        }
        ActivePictureBounds VisibleBounds(int top,int bottom)
        {
            return {0,top,3840,bottom,3840,2160,3840.0/(bottom-top),
                ActivePictureBounds::BarAxes::NONE};
        }
        void AssertBounds(const ActivePictureBounds& expected,const ActivePictureBounds& actual)
        {
            Assert::AreEqual(expected.left,actual.left);
            Assert::AreEqual(expected.top,actual.top);
            Assert::AreEqual(expected.right,actual.right);
            Assert::AreEqual(expected.bottom,actual.bottom);
            Assert::AreEqual(expected.rasterWidth,actual.rasterWidth);
            Assert::AreEqual(expected.rasterHeight,actual.rasterHeight);
        }
        PresentationRecoveryInput UnknownIncident(uint64_t sequence=9426,bool nearBlack=false)
        {
            PresentationRecoveryInput input;
            auto& crop=input.crop;
            crop.automaticCropEnabled=crop.sharedGeometryAvailable=true;
            crop.geometry=IncidentScope();
            crop.classification=ActivePictureClassification::BAR_CROP_TRUSTED;
            crop.authorityOrigin=ActivePictureAuthorityOrigin::NATIVE;
            crop.geometrySourceGeneration=crop.frameSourceGeneration=2;
            crop.frameSourceSequence=sequence;crop.framePresentationEpoch=9;
            crop.rasterWidth=3840;crop.rasterHeight=2160;
            crop.latestObservationIsProvisional=true;
            crop.latestObservationClassification=ActivePictureClassification::PROVISIONAL;
            crop.frameLocalPresentationRetentionEvaluated=true;
            crop.currentVisibleBoundsAvailable=true;
            crop.currentVisibleBase=crop.geometry;
            crop.currentVisibleBounds=VisibleBounds(0,2160);
            crop.currentVisibleSourceGeneration=2;crop.currentVisibleSourceSequence=sequence;
            crop.verticalTranslationBase=crop.geometry;
            crop.verticalTranslationSourceGeneration=2;
            crop.nearBlackEpisodeRetainCrop=nearBlack;
            input.previousAdmission.available=true;
            input.previousAdmission.trustedCrop=crop.geometry;
            input.previousAdmission.authorityOrigin=ActivePictureAuthorityOrigin::NATIVE;
            input.previousAdmission.sourceGeneration=2;input.previousAdmission.presentationEpoch=9;
            input.submittedScopeAnchor.available=true;
            input.submittedScopeAnchor.crop=crop.geometry;
            input.submittedScopeAnchor.sourceGeneration=2;
            input.submittedScopeAnchor.presentationEpoch=9;
            input.submittedScopeAnchor.lastSubmittedSourceSequence=sequence-1;
            input.submittedScopeAnchor.lastSubmittedPresentationSourceSequence=sequence-1;
            input.measurementCurrent=input.retentionEvaluated=input.nearBlackEvaluated=true;
            input.observationAvailable=true;
            input.observationClassification=ActivePictureClassification::PROVISIONAL;
            input.observation={1138,280,3594,2160,3840,2160,2456.0/1880.0,
                ActivePictureBounds::BarAxes::NONE};
            input.retentionBounds=crop.geometry;input.retentionSourceGeneration=2;
            input.retentionSourceSequence=sequence;
            input.globalNearBlack=nearBlack;input.presentationEpoch=9;input.framesPerSecond=23.976;
            input.candidate.sourceBounds=VisibleBounds(0,2160);
            input.candidate.reason="unresolved observation has no independent presentation owner";
            return input;
        }
        ConfirmedFitOwnershipInput CaptionOwner(const PresentationRecoveryInput& input,
            const ActivePictureBounds& approved,const ActivePictureBounds& evidence)
        {
            ConfirmedFitOwnershipInput owner;
            owner.origin=ConfirmedFitOwnershipOrigin::CURRENT_CAPTION;
            owner.current=owner.confirmed=true;
            owner.nativeBase=input.crop.geometry;owner.approvedBounds=approved;
            owner.evidenceBounds=evidence;
            owner.sourceGeneration=input.crop.frameSourceGeneration;
            owner.sourceSequence=input.crop.frameSourceSequence;
            owner.presentationEpoch=input.presentationEpoch;
            return owner;
        }
        void SetFitCandidate(PresentationRecoveryInput& input,const ActivePictureBounds& bounds)
        {
            input.crop.outwardPresentationActive=input.crop.outwardExpansionAvailable=true;
            input.crop.outwardExpansion=bounds;
            input.crop.outwardExpansionSourceGeneration=input.crop.frameSourceGeneration;
            auto owner=input.crop;
            owner.nearBlackEpisodeRetainCrop=owner.nearBlackEpisodeFullRaster=false;
            input.candidate=Evaluate(owner);
            Assert::IsTrue(input.candidate.applyCrop && input.candidate.owner==DecisionOwner::OUTWARD_FIT);
            AssertBounds(bounds,input.candidate.sourceBounds);
        }
        SubmittedNativeScopeAnchor Submit(const PresentationRecoveryInput& input,
            const Decision& selected,CropPresentationAdmissionState& admission,
            const AspectLimitFillDecision* fill=nullptr,bool submitted=true)
        {
            auto admitted=AdmitCropPresentation(admission,input.crop,selected,input.presentationEpoch);
            Assert::IsFalse(admitted.blocked);
            admission=admitted.state;
            if(fill && fill->applied)
            {
                admission.optionalFillApplied=true;
                admission.optionalFillRetained=fill->retainedSubmittedFill;
                admission.optionalFillSourceBounds=fill->sourceBounds;
                admission.optionalFillSourceSequence=input.crop.frameSourceSequence;
                admission.optionalFillScreenAspect=2.35;
            }
            SubmittedNativeScopeAnchorUpdateInput update;
            update.previous=input.submittedScopeAnchor;update.selectedAdmission=admission;
            update.nativeCropAvailable=admission.available;update.nativeCrop=admission.trustedCrop;
            update.submittedBounds=fill && fill->applied?fill->sourceBounds:selected.sourceBounds;
            update.authorityOrigin=input.crop.authorityOrigin;update.selectedOwner=selected.owner;
            update.sourceGeneration=input.crop.frameSourceGeneration;
            update.sourceSequence=input.crop.frameSourceSequence;
            update.presentationEpoch=input.presentationEpoch;update.frameSubmitted=submitted;
            return CommitSubmittedNativeScopeAnchor(update);
        }
        FinalAspectLimitFillInput ScreenFill(const PresentationRecoveryInput& input,
            const UncertainPicturePresentationDecision& resolved)
        {
            FinalAspectLimitFillInput fill;
            fill.crop=input.crop;fill.presentation=resolved.presentation;
            fill.evidence=input;fill.uncertainPicture=resolved;
            fill.configuredScreenActive=true;fill.configured.screenAspect=2.35;
            fill.configured.cropNarrowerContentToFillScreen=fill.configured.narrowerLimitConfigured=true;
            fill.configured.narrowerAspectLimit=2.32;
            fill.configured.cropWiderContentToFillScreen=fill.configured.widerLimitConfigured=true;
            fill.configured.widerAspectLimit=2.42;
            fill.currentConfirmedPresentationConflict=false;
            return fill;
        }
        NearBlackPresentationEpisodeState RetainedEpisode(const PresentationRecoveryInput& input)
        {
            NearBlackPresentationEpisodeState episode;
            episode.mode=NearBlackPresentationMode::RETAIN_CROP;
            episode.sourceGeneration=input.crop.frameSourceGeneration;
            episode.presentationEpoch=input.presentationEpoch;
            episode.startedSourceSequence=input.crop.frameSourceSequence-6;
            episode.entryTrustedCropAvailable=true;
            episode.entryTrustedCrop=input.crop.geometry;
            episode.entryTrustedCropOrigin=ActivePictureAuthorityOrigin::NATIVE;
            return episode;
        }
        Decision ResolveIncident(PresentationRecoveryInput input)
        {
            auto candidate=input.candidate;
            if(input.crop.nearBlackEpisodeRetainCrop)
                candidate=EvaluateNearBlackBoundedPresentation(RetainedEpisode(input),input).presentation;
            return ResolveUncertainPicturePresentation(input,candidate).presentation;
        }
        void MakeNativeCurrent(PresentationRecoveryInput& input,const ActivePictureBounds& bounds)
        {
            auto& crop=input.crop;
            crop.geometry=bounds;crop.latestObservationSupportsCrop=true;
            crop.latestObservationIsProvisional=crop.latestObservationIsUnavailable=false;
            crop.latestObservationClassification=ActivePictureClassification::BAR_CROP_TRUSTED;
            crop.currentVisibleBase=bounds;crop.currentVisibleBounds=bounds;
            input.retentionBounds=bounds;input.observation=bounds;
            input.observationClassification=ActivePictureClassification::BAR_CROP_TRUSTED;
        }
    }

    TEST_CLASS(RetainedScopeUnknownPresentationTests)
    {
        TEST_METHOD(SubtitleMetadataCannotRetirePublishedMovieEligibilityOrAlterNlsAndFixedInputs)
        {
            for(auto origin:{ActivePictureAuthorityOrigin::NATIVE,
                ActivePictureAuthorityOrigin::SPARSE_TRANSITION_EXPERIMENT,
                ActivePictureAuthorityOrigin::REMEMBERED_EDGE_RETURN})
            for(bool automatic:{false,true}) for(unsigned flags=0;flags<64;++flags) {
                auto input=UnknownIncident();
                auto& crop=input.crop;
                crop.authorityOrigin=origin;crop.automaticCropEnabled=automatic;
                crop.presentationFailOpen=(flags&1)!=0;
                crop.nearBlackEpisodeFullRaster=(flags&2)!=0;
                crop.nearBlackEpisodeRetainCrop=(flags&4)!=0;
                crop.verticalFitConfirmationPending=(flags&8)!=0;
                crop.verticalTranslationConfirmationPending=(flags&16)!=0;
                crop.verticalInspectionPending=(flags&32)!=0;
                crop.outwardPresentationActive=crop.outwardExpansionAvailable=true;
                crop.outwardExpansion=VisibleBounds(0,2160);
                crop.outwardExpansionSourceGeneration=crop.frameSourceGeneration;
                Assert::IsTrue(HasCurrentPublishedMovieGeometry(crop,input.presentationEpoch),
                    L"Subtitle/recovery flags cannot withdraw core movie geometry from NLS.");
                const auto movie=ResolveMoviePresentation(input,input.candidate);
                const auto expected=automatic?IncidentScope():VisibleBounds(0,2160);
                AssertBounds(expected,movie.sourceBounds);
                const auto nls=ResolveNlsSourceGeometry(movie.applyCrop,
                    movie.sourceBounds.left,movie.sourceBounds.top,
                    movie.sourceBounds.right,movie.sourceBounds.bottom,3840,2160);
                Assert::IsTrue(nls.valid);
                Assert::AreEqual(double(expected.right-expected.left)/(expected.bottom-expected.top),nls.aspect,0.000001);
                UncertainPicturePresentationDecision selected;selected.presentation=movie;
                auto fill=ScreenFill(input,selected);
                fill.fixedCropAspectConfigured=true;fill.fixedCropAspect=2.20;
                fill.protectedCaptionFit=fill.currentConfirmedPresentationConflict=true;
                FixedAspectCropInput fixed;fixed.fixedAspect=2.20;fixed.sourceBounds=expected;
                const auto expectedFixed=EvaluateFixedAspectCrop(fixed);
                const auto actualFixed=EvaluateFinalAspectLimitFill(fill);
                Assert::AreEqual(expectedFixed.applied,actualFixed.applied);
                AssertBounds(expectedFixed.sourceBounds,actualFixed.sourceBounds);
            }
        }

        TEST_METHOD(SubtitleAndMovieShareCarriedScopeUntilTheCoreReplacesIt)
        {
            auto input=UnknownIncident();
            auto& crop=input.crop;
            const auto& anchor=input.submittedScopeAnchor;
            const auto check=[&](const ActivePictureBounds& expected,bool published) {
                const auto movie=SelectMovieGeometry(crop,anchor,input.presentationEpoch);
                Assert::IsTrue(movie.Available());
                Assert::AreEqual(published,movie.published);
                AssertBounds(expected,movie.bounds);
                AssertBounds(expected,ResolveMoviePresentation(input,{}).sourceBounds);
            };
            crop.latestObservationIsUnavailable=true;
            crop.latestObservationSupportsCrop=false;
            crop.verticalTranslationConfirmationPending=true;
            check(IncidentScope(),true);
            crop.sharedGeometryAvailable=false;
            input.submittedScopeAnchor.submittedEnvelopeAvailable=true;
            input.submittedScopeAnchor.submittedEnvelope=VisibleBounds(0,2160);
            check(IncidentScope(),false);
            for(int fault=0;fault<5;++fault) {
                auto invalid=crop;
                if(fault==0)++invalid.framePresentationEpoch;
                if(fault==1)++invalid.frameSourceGeneration;
                if(fault==2)invalid.frameSourceSequence=anchor.lastSubmittedSourceSequence-1;
                if(fault==3)invalid.rasterWidth/=2;
                if(fault==4)invalid.rasterHeight/=2;
                Assert::IsFalse(SelectMovieGeometry(invalid,anchor,input.presentationEpoch).Available());
            }
            crop.sharedGeometryAvailable=true;
            crop.geometry={0,140,3840,2020,3840,2160,3840./1880.,ActivePictureBounds::BarAxes::TOP_BOTTOM};
            check(crop.geometry,true);
            crop.classification=ActivePictureClassification::FULL_RASTER_TRUSTED;
            crop.geometry=VisibleBounds(0,2160);
            check(crop.geometry,true);
            input.submittedScopeAnchor={};crop.sharedGeometryAvailable=false;
            Assert::IsFalse(SelectMovieGeometry(crop,input.submittedScopeAnchor,input.presentationEpoch).Available());
        }

        TEST_METHOD(PublishedMovieEligibilityRejectsStaleOrUnpublishedContext)
        {
            for(unsigned fault=0;fault<8;++fault) {
                auto input=UnknownIncident();auto& crop=input.crop;
                if(fault==0)++input.presentationEpoch;
                if(fault==1)++crop.geometrySourceGeneration;
                if(fault==2)crop.frameSourceSequence=0;
                if(fault==3)crop.authorityOrigin=ActivePictureAuthorityOrigin::SPARSE_EXPERIMENT;
                if(fault==4)crop.classification=ActivePictureClassification::PROVISIONAL;
                if(fault==5)crop.geometry.trustedBarAxes=ActivePictureBounds::BarAxes::NONE;
                if(fault==6)--crop.geometry.rasterWidth;
                if(fault==7)crop.sharedGeometryAvailable=false;
                Assert::IsFalse(HasCurrentPublishedMovieGeometry(crop,input.presentationEpoch));
            }
        }

        TEST_METHOD(CaptionAndUiProofsCannotAcquireMovieFramingEvenWhenExactAndCurrent)
        {
            for(auto origin:{ConfirmedFitOwnershipOrigin::CURRENT_CAPTION,
                ConfirmedFitOwnershipOrigin::CURRENT_UI_OVERLAY,
                ConfirmedFitOwnershipOrigin::CURRENT_BAR_CONTENT})
            for(bool upper:{false,true})
            for(bool pending:{false,true}) {
                auto input=UnknownIncident();
                const auto approved=upper?VisibleBounds(120,1880):VisibleBounds(278,2048);
                auto owner=CaptionOwner(input,approved,approved);
                owner.origin=origin;owner.upperContent=upper;owner.lowerContent=!upper;
                owner.upperOverlayLike=owner.lowerOverlayLike=true;
                Assert::IsFalse(QualifyConfirmedFitOwnership(owner).available);
                Assert::IsFalse(QualifyCaptionFitWithinPadding(owner,32,32).available);
                // A legacy or forged exact-current capsule cannot revive the
                // removed permission, regardless of confirmation state.
                input.confirmedFitOwnership.available=true;
                input.confirmedFitOwnership.origin=origin;
                input.confirmedFitOwnership.nativeBase=input.crop.geometry;
                input.confirmedFitOwnership.approvedBounds=approved;
                input.confirmedFitOwnership.sourceGeneration=input.crop.frameSourceGeneration;
                input.confirmedFitOwnership.sourceSequence=input.crop.frameSourceSequence;
                input.confirmedFitOwnership.presentationEpoch=input.presentationEpoch;
                input.crop.verticalFitConfirmationPending=pending;
                input.candidate.sourceBounds=approved;input.candidate.applyCrop=true;
                input.candidate.owner=DecisionOwner::OUTWARD_FIT;
                input.candidate.confirmedFitOwnership=input.confirmedFitOwnership;
                input.confirmedPresentationResolved=true;
                const auto resolved=ResolveUncertainPicturePresentation(input,input.candidate);
                AssertBounds(IncidentScope(),resolved.presentation.sourceBounds);
                const auto fill=EvaluateFinalAspectLimitFill(ScreenFill(input,resolved));
                Assert::IsTrue(fill.applied);
                Assert::AreEqual(278,fill.sourceBounds.top);
                Assert::AreEqual(1880,fill.sourceBounds.bottom);
                Assert::IsTrue(fill.sourceBounds.left>0 && fill.sourceBounds.right<3840);
            }
        }
    public:
        TEST_METHOD(LoggedPartialAndFullExtentsCannotOriginateAnUnknownFallbackEnvelope)
        {
            // 9425 exposed top=0..1992; 9426 and 9455 exposed the whole raster.
            // In all three cases the same native Scope remained established.
            for(bool nearBlack:{false,true})
            for(bool pendingFit:{false,true})
            for(int extent:{0,1,2})
            for(int evidence:{0,1,2})
            {
                auto input=UnknownIncident(extent==2?9455:9425+extent,nearBlack);
                input.crop.currentVisibleBounds=extent==0?VisibleBounds(0,1992):
                    extent==1?VisibleBounds(0,2160):VisibleBounds(0,2160);
                input.crop.verticalFitConfirmationPending=pendingFit;
                if(evidence==1)
                {
                    input.crop.latestObservationIsUnavailable=true;
                    input.crop.latestObservationClassification=ActivePictureClassification::UNAVAILABLE;
                    input.observationAvailable=false;
                    input.observationClassification=ActivePictureClassification::UNAVAILABLE;
                }
                if(evidence==2)
                {
                    --input.crop.currentVisibleSourceSequence;
                    input.measurementCurrent=false;
                }
                const auto output=ResolveIncident(input);
                Assert::IsTrue(output.applyCrop,
                    L"Unknown or stale visible pixels cannot turn an established native Scope into full raster.");
                AssertBounds(IncidentScope(),output.sourceBounds);
                Assert::IsFalse(output.outwardExpanded,
                    L"A partial near-full envelope is also an AR jump, even when it is not exactly full raster.");
                const auto admitted=AdmitCropPresentation(input.previousAdmission,input.crop,output,input.presentationEpoch);
                Assert::IsFalse(admitted.blocked);
                AssertBounds(IncidentScope(),admitted.presentation.sourceBounds);
                AssertBounds(IncidentScope(),admitted.state.trustedCrop);
                Assert::IsFalse(admitted.state.outwardPresentationAvailable,
                    L"Unconfirmed visible extent may not become a persistent outward FIT owner.");
            }
        }

        TEST_METHOD(UnknownFrameCannotReuseAnOldEnvelopeAsCurrentAspectAuthority)
        {
            for(bool nearBlack:{false,true})
            {
                auto input=UnknownIncident(9455,nearBlack);
                const auto owned=VisibleBounds(278,1992);
                auto& anchor=input.submittedScopeAnchor;
                anchor.lastSubmittedSourceSequence=9453;
                anchor.lastSubmittedPresentationSourceSequence=9454;
                anchor.submittedEnvelopeAvailable=true;anchor.submittedEnvelope=owned;
                anchor.submittedEnvelopeSourceSequence=9454;
                input.previousAdmission.outwardPresentationAvailable=true;
                input.previousAdmission.outwardPresentation=owned;
                input.previousAdmission.presentationSourceSequence=9454;
                // Prior successful presentation is not current caption/UI proof.
                const auto output=ResolveUncertainPicturePresentation(input,input.candidate);
                Assert::IsTrue(output.retained && output.presentation.applyCrop);
                Assert::IsFalse(output.expanded);
                AssertBounds(IncidentScope(),output.presentation.sourceBounds);
                AssertBounds(IncidentScope(),ResolveIncident(input).sourceBounds);
                AssertBounds(IncidentScope(),output.nativeCrop);
                Assert::IsFalse(output.currentPixelExtent,
                    L"Retention of an already submitted envelope is not a new current-pixel expansion certificate.");
                Assert::AreEqual(uint64_t(9453),anchor.lastSubmittedSourceSequence,
                    L"Presentation retention cannot renew the native AR acquisition watermark.");
                Assert::AreEqual(uint64_t(9454),anchor.submittedEnvelopeSourceSequence);
            }
        }

        TEST_METHOD(PendingFitOrAConfirmationFlagCannotPromoteADifferentUnownedCandidate)
        {
            auto input=UnknownIncident();
            input.crop.verticalFitConfirmationPending=true;
            input.confirmedPresentationResolved=true;
            input.candidate.applyCrop=true;input.candidate.outwardExpanded=true;
            input.candidate.owner=DecisionOwner::OUTWARD_FIT;
            input.candidate.sourceBounds=VisibleBounds(200,1996);
            Decision different;
            different.sourceBounds=VisibleBounds(0,2160);
            different.reason="the actually admitted candidate has no matching confirmed owner";
            const auto output=ResolveUncertainPicturePresentation(input,different);
            Assert::IsTrue(output.retained && output.presentation.applyCrop);
            AssertBounds(IncidentScope(),output.presentation.sourceBounds);
        }

        TEST_METHOD(UnconfirmedVerticalFitCannotBypassScopeRetentionViaTheCroppedFastPath)
        {
            for(int extent:{0,1,2,3})
            {
                auto input=UnknownIncident();
                const auto proposed=extent==0?VisibleBounds(60,2160):
                    extent==1?VisibleBounds(0,1992):
                    extent==2?VisibleBounds(200,1996):VisibleBounds(0,2160);
                input.crop.outwardPresentationActive=input.crop.outwardExpansionAvailable=true;
                input.crop.outwardExpansion=proposed;
                input.crop.outwardExpansionSourceGeneration=input.crop.frameSourceGeneration;
                input.candidate=Evaluate(input.crop);
                Assert::IsTrue(input.candidate.applyCrop && input.candidate.owner==DecisionOwner::OUTWARD_FIT);
                Assert::IsFalse(input.confirmedPresentationResolved);
                const auto output=ResolveUncertainPicturePresentation(input,input.candidate);
                Assert::IsTrue(output.retained && output.presentation.applyCrop);
                AssertBounds(IncidentScope(),output.presentation.sourceBounds);
                Assert::IsFalse(output.presentation.outwardExpanded,
                    L"An unconfirmed label and a valid partial crop cannot promote unknown bar occupancy into a new vertical picture shape.");
            }
        }

        TEST_METHOD(RawSidePixelCertificateCannotReplacePublishedNativeGeometry)
        {
            auto input=UnknownIncident();
            const ActivePictureBounds window{100,278,3740,1880,3840,2160,3640.0/1602.0,
                ActivePictureBounds::BarAxes::BOTH};
            auto& crop=input.crop;
            crop.geometry=window;crop.currentVisibleBase=window;
            crop.currentVisibleBounds=VisibleBounds(278,1880);
            crop.barCropRefinementHorizontalConflict=true;
            crop.outwardPresentationActive=crop.outwardExpansionAvailable=true;
            crop.outwardExpansion=crop.currentVisibleBounds;
            crop.outwardExpansionSourceGeneration=crop.frameSourceGeneration;
            input.retentionBounds=window;input.previousAdmission.trustedCrop=window;
            input.submittedScopeAnchor.crop=window;
            input.candidate=Evaluate(crop);
            Assert::IsTrue(input.candidate.applyCrop && input.candidate.horizontalExpansionPixelBounded,
                L"The positive fixture uses the existing current-source horizontal pixel certificate.");
            Assert::IsTrue(input.candidate.owner==DecisionOwner::OUTWARD_FIT);
            Assert::IsFalse(input.confirmedPresentationResolved);
            const auto output=ResolveUncertainPicturePresentation(input,input.candidate);
            Assert::IsTrue(output.retained);
            Assert::IsFalse(output.expanded);
            Assert::IsTrue(output.presentation.owner==DecisionOwner::SUBMITTED_SCOPE_RETENTION);
            AssertBounds(window,output.presentation.sourceBounds);
        }


        TEST_METHOD(DenseFitResolutionWithoutAcceptedCaptionOrUiOwnershipCannotFlashFullRaster)
        {
            for(bool nearBlack:{false,true})for(bool full:{false,true})
            {
                auto input=UnknownIncident(205,nearBlack);
                SetFitCandidate(input,full?VisibleBounds(0,2160):VisibleBounds(180,2032));
                input.confirmedPresentationResolved=true; // Dense FIT reached 2/2.
                Assert::IsFalse(input.confirmedFitOwnership.available);
                AssertBounds(IncidentScope(),ResolveIncident(input).sourceBounds);
            }
        }








        TEST_METHOD(Startup205Through210CannotAlternateDenseFullFitAndSubmittedNativeFill)
        {
            auto seed=UnknownIncident(204);
            MakeNativeCurrent(seed,IncidentScope());
            seed.crop.frameLocalPresentationRetentionSafe=seed.excludedBandsPixelSafe=true;
            seed.crop.currentVisibleBoundsAvailable=false;
            seed.previousAdmission={};seed.submittedScopeAnchor={};
            seed.candidate=Evaluate(seed.crop);
            UncertainPicturePresentationDecision native;native.presentation=seed.candidate;
            const auto firstFill=EvaluateFinalAspectLimitFill(ScreenFill(seed,native));
            Assert::IsTrue(firstFill.applied && !firstFill.retainedSubmittedFill);
            CropPresentationAdmissionState admission;
            auto anchor=Submit(seed,seed.candidate,admission,&firstFill);
            Assert::IsTrue(anchor.available && anchor.submittedOptionalFillAvailable);
            Assert::AreEqual(uint64_t(204),anchor.lastSubmittedSourceSequence);
            for(uint64_t sequence=205;sequence<=210;++sequence)
            {
                auto frame=UnknownIncident(sequence);
                frame.previousAdmission=admission;frame.submittedScopeAnchor=anchor;
                if(sequence%2)
                {
                    SetFitCandidate(frame,VisibleBounds(0,2160));
                    frame.confirmedPresentationResolved=true; // Dense 2/2, no accepted cue.
                }
                else
                {
                    frame.measurementCurrent=frame.retentionEvaluated=frame.observationAvailable=false;
                    frame.crop.latestObservationIsUnavailable=true;
                    frame.crop.latestObservationClassification=ActivePictureClassification::UNAVAILABLE;
                }
                const auto resolved=ResolveUncertainPicturePresentation(frame,frame.candidate);
                Assert::IsTrue(resolved.retained && !resolved.expanded);
                AssertBounds(IncidentScope(),resolved.presentation.sourceBounds);
                const auto fill=EvaluateFinalAspectLimitFill(ScreenFill(frame,resolved));
                Assert::IsTrue(fill.applied && fill.retainedSubmittedFill);
                AssertBounds(firstFill.sourceBounds,fill.sourceBounds);
                anchor=Submit(frame,resolved.presentation,admission,&fill);
                Assert::IsFalse(anchor.submittedEnvelopeAvailable,
                    L"A raw dense FIT must never contaminate selected output continuity with a full envelope.");
                Assert::AreEqual(uint64_t(204),anchor.lastSubmittedSourceSequence);
                Assert::AreEqual(sequence,anchor.lastSubmittedPresentationSourceSequence);
                Assert::AreEqual(sequence,anchor.submittedOptionalFillSourceSequence);
            }
        }
        TEST_METHOD(CurrentConfirmedTranslationKeepsItsDimensionsAndDisplacement)
        {
            auto input=UnknownIncident();
            input.crop.verticalTranslationActive=true;
            input.crop.verticalTranslationPixels=112;
            input.candidate=Evaluate(input.crop);
            Assert::IsTrue(input.candidate.applyCrop && input.candidate.verticallyTranslated);
            Assert::IsTrue(input.candidate.owner==DecisionOwner::VERTICAL_TRANSLATION);
            input.confirmedPresentationResolved=true;
            const auto output=ResolveUncertainPicturePresentation(input,input.candidate);
            Assert::IsFalse(output.retained);
            AssertBounds(input.candidate.sourceBounds,output.presentation.sourceBounds);
            Assert::AreEqual(112,output.presentation.verticalTranslationPixels);
        }

        TEST_METHOD(LegacyTranslationFlagAloneCannotAuthorizeAnUnknownNearBlackEnvelope)
        {
            // Defensive pure-policy contract: the renderer normally suppresses
            // this flag during retained near-black episodes. The flag itself
            // must nevertheless never count as an actually accepted owner.
            for(int fault:{0,1,2,3,4})
            {
                auto input=UnknownIncident(9425,true);
                input.crop.currentVisibleBounds=VisibleBounds(0,1992);
                input.crop.verticalTranslationActive=true;
                input.crop.verticalTranslationPixels=112;
                if(fault!=0)
                {
                    input.candidate=Evaluate(input.crop);
                    Assert::IsTrue(input.candidate.owner==DecisionOwner::VERTICAL_TRANSLATION);
                    if(fault==1)input.candidate.sourceBounds=VisibleBounds(0,1992);
                    if(fault==2)++input.crop.verticalTranslationSourceGeneration;
                    if(fault==3)input.crop.verticalTranslationBase.top-=2;
                    if(fault==4)++input.candidate.sourceBounds.top;
                }
                Assert::IsFalse(input.confirmedPresentationResolved);
                const auto output=ResolveIncident(input);
                Assert::IsTrue(output.applyCrop);
                AssertBounds(IncidentScope(),output.sourceBounds);
                Assert::IsFalse(output.outwardExpanded || output.verticallyTranslated);
            }
        }

        TEST_METHOD(ActuallyAcceptedTranslationSurvivesNearBlackMeasurementGaps)
        {
            for(bool missingMeasurement:{false,true})
            {
                auto input=UnknownIncident(9455,true);
                input.crop.verticalTranslationActive=true;
                input.crop.verticalTranslationPixels=112;
                input.candidate=Evaluate(input.crop);
                Assert::IsTrue(input.candidate.applyCrop && input.candidate.verticallyTranslated);
                Assert::IsTrue(input.candidate.owner==DecisionOwner::VERTICAL_TRANSLATION);
                // No new dense confirmation: the actual same-base translation
                // already owns this source presentation through its hold.
                Assert::IsFalse(input.confirmedPresentationResolved);
                if(missingMeasurement)
                {
                    input.measurementCurrent=input.retentionEvaluated=false;
                    input.observationAvailable=false;
                    input.crop.latestObservationIsUnavailable=true;
                    input.crop.latestObservationClassification=ActivePictureClassification::UNAVAILABLE;
                }
                const auto output=ResolveIncident(input);
                AssertBounds(input.candidate.sourceBounds,output.sourceBounds);
                Assert::IsTrue(output.owner==DecisionOwner::VERTICAL_TRANSLATION);
                Assert::IsTrue(output.applyCrop && output.verticallyTranslated);
                Assert::AreEqual(112,output.verticalTranslationPixels);
            }
        }
        TEST_METHOD(RealFullRasterAuthorityAndPublishedNativeCropStillApplyImmediately)
        {
            for(bool committed:{false,true})
            {
                auto input=UnknownIncident();
                if(committed)
                {
                    input.crop.classification=ActivePictureClassification::FULL_RASTER_TRUSTED;
                    input.crop.geometry=VisibleBounds(0,2160);
                }
                else input.crop.fullRasterPresentationAuthoritative=true;
                const auto output=ResolveUncertainPicturePresentation(input,input.candidate);
                Assert::IsFalse(output.retained);
                AssertBounds(VisibleBounds(0,2160),output.presentation.sourceBounds);
                Assert::IsFalse(output.presentation.applyCrop);
            }
            auto input=UnknownIncident();
            const ActivePictureBounds expanded{0,96,3840,2064,3840,2160,3840.0/1968.0,
                ActivePictureBounds::BarAxes::TOP_BOTTOM};
            MakeNativeCurrent(input,expanded);
            input.candidate=Evaluate(input.crop);
            Assert::IsTrue(input.candidate.owner==DecisionOwner::TRUSTED_CROP);
            const auto output=ResolveUncertainPicturePresentation(input,input.candidate);
            Assert::IsFalse(output.retained);
            AssertBounds(expanded,output.presentation.sourceBounds);
            const auto admitted=AdmitCropPresentation(input.previousAdmission,input.crop,
                output.presentation,input.presentationEpoch);
            Assert::IsFalse(admitted.blocked);
            AssertBounds(expanded,admitted.presentation.sourceBounds);
        }

        TEST_METHOD(CurrentPictureHandoffAndMovingHoldAreNotConvertedToFallbackOwners)
        {
            for(bool moving:{false,true})
            {
                auto input=UnknownIncident();
                auto& crop=input.crop;
                if(moving)
                {
                    crop.movingPictureTransition=true;
                    crop.movingPictureHold.base=crop.geometry;
                    crop.movingPictureHold.sourceGeneration=crop.frameSourceGeneration;
                    crop.movingPictureHold.sourceSequence=crop.frameSourceSequence;
                    crop.movingPictureHold.presentationEpoch=input.presentationEpoch;
                }
                else
                {
                    crop.latestObservationIsProvisional=false;
                    crop.latestObservationClassification=ActivePictureClassification::BAR_CROP_TRUSTED;
                    crop.pictureTransitionHandoff.active=true;
                    crop.pictureTransitionHandoff.trustedBase=crop.geometry;
                    crop.pictureTransitionHandoff.sourceGeneration=crop.frameSourceGeneration;
                    crop.pictureTransitionHandoff.sourceSequence=crop.frameSourceSequence;
                    crop.pictureTransitionHandoff.presentationEpoch=input.presentationEpoch;
                }
                input.candidate=Evaluate(crop);
                Assert::IsTrue(input.candidate.applyCrop);
                Assert::IsTrue(input.candidate.owner==(moving?DecisionOwner::MOVING_PICTURE_HOLD:
                    DecisionOwner::PICTURE_CONFIRMATION));
                const auto output=ResolveUncertainPicturePresentation(input,input.candidate);
                Assert::IsFalse(output.retained);
                AssertBounds(input.candidate.sourceBounds,output.presentation.sourceBounds);
                Assert::IsTrue(output.presentation.owner==input.candidate.owner);
            }
        }

        TEST_METHOD(RawOneScanStepSamplingCannotOverrideEstablishedNativeGeometry)
        {
            auto input=UnknownIncident();
            input.crop.currentVisibleBoundsAvailable=false;
            input.excludedBandsPixelSafe=true;
            input.observation=VisibleBounds(274,1884);
            const auto output=ResolveUncertainPicturePresentation(input,input.candidate);
            Assert::IsTrue(output.retained);
            Assert::IsFalse(output.currentPixelExtent || output.expanded);
            AssertBounds(IncidentScope(),output.presentation.sourceBounds);
            AssertBounds(IncidentScope(),output.nativeCrop);
        }

        TEST_METHOD(NearBlackPipelineKeepsEstablishedGeometryAcrossTinyRawSamplingChanges)
        {
            for(int fault:{0,1,2,3,4,5,6})
            {
                auto input=UnknownIncident(9426,true);
                input.crop.currentVisibleBoundsAvailable=false;
                input.excludedBandsPixelSafe=true;
                input.observation=VisibleBounds(274,1884);
                // Raw measurement is diagnostic evidence, not a second
                // authority for changing an established picture aspect.
                Assert::IsFalse(input.confirmedPresentationResolved);
                if(fault==1)input.measurementCurrent=false;
                if(fault==2)--input.retentionSourceSequence;
                if(fault==3)++input.retentionSourceGeneration;
                if(fault==4)input.retentionBounds.top-=2;
                if(fault==5)input.excludedBandsPixelSafe=false;
                if(fault==6)input.observation.top=270;
                const auto output=ResolveIncident(input);
                Assert::IsTrue(output.applyCrop);
                AssertBounds(IncidentScope(),output.sourceBounds);
                Assert::IsFalse(output.outwardExpanded,
                    L"Neither exact nor stale raw edge measurements can override published native geometry.");
            }
        }
        TEST_METHOD(PublishedNativeGeometryDoesNotRequireASubmittedAnchor)
        {
            for(bool nearBlack:{false,true})for(bool missing:{false,true}) {
                auto input=UnknownIncident(9426,nearBlack);
                input.previousAdmission={};input.submittedScopeAnchor={};
                if(missing) {
                    input.measurementCurrent=input.retentionEvaluated=input.observationAvailable=false;
                    input.crop.latestObservationIsUnavailable=true;
                    input.crop.latestObservationClassification=ActivePictureClassification::UNAVAILABLE;
                }
                // Shared geometry is an already published, generation-current
                // native decision. Raw source occupancy cannot replace it.
                const auto resolved=ResolveUncertainPicturePresentation(input,input.candidate);
                Assert::IsTrue(resolved.retained && resolved.presentation.applyCrop);
                Assert::IsFalse(resolved.expanded || resolved.currentPixelExtent);
                AssertBounds(IncidentScope(),resolved.presentation.sourceBounds);
                const auto fill=EvaluateFinalAspectLimitFill(ScreenFill(input,resolved));
                Assert::IsTrue(fill.applied);
                Assert::AreEqual(38,fill.sourceBounds.left);
                Assert::AreEqual(3802,fill.sourceBounds.right);
                Assert::AreEqual(278,fill.sourceBounds.top);
                Assert::AreEqual(1880,fill.sourceBounds.bottom);
            }
        }

        TEST_METHOD(NoAnchorCannotPromoteStaleMissingOrInferredNativeAuthority)
        {
            for(int fault=0;fault<8;++fault) {
                auto input=UnknownIncident();
                input.previousAdmission={};input.submittedScopeAnchor={};
                if(fault==0)input.crop.sharedGeometryAvailable=false;
                if(fault==1)input.crop.authorityOrigin=ActivePictureAuthorityOrigin::SPARSE_EXPERIMENT;
                if(fault==2)++input.crop.geometrySourceGeneration;
                if(fault==3)input.crop.classification=ActivePictureClassification::PROVISIONAL;
                if(fault==4)input.crop.frameSourceGeneration=input.crop.geometrySourceGeneration=0;
                if(fault==5)input.crop.frameSourceSequence=0;
                if(fault==6)++input.presentationEpoch;
                if(fault==7)input.crop.geometry.bottom=input.crop.geometry.top;
                const auto resolved=ResolveUncertainPicturePresentation(input,input.candidate);
                Assert::IsFalse(resolved.retained);
                AssertBounds(input.candidate.sourceBounds,resolved.presentation.sourceBounds);
            }
        }

        TEST_METHOD(ConfirmedClassicTranslationNeedsNoNativeSubmissionAnchor)
        {
            auto input=UnknownIncident();
            input.submittedScopeAnchor={};input.previousAdmission={};
            input.crop.verticalTranslationActive=true;
            input.crop.verticalTranslationPixels=112;
            input.candidate=Evaluate(input.crop);
            Assert::IsTrue(input.candidate.applyCrop && input.candidate.verticallyTranslated);
            input.confirmedPresentationResolved=true;
            const auto resolved=ResolveUncertainPicturePresentation(input,input.candidate);
            Assert::IsFalse(resolved.retained);
            AssertBounds(input.candidate.sourceBounds,resolved.presentation.sourceBounds);
            Assert::AreEqual(IncidentScope().right-IncidentScope().left,
                resolved.presentation.sourceBounds.right-resolved.presentation.sourceBounds.left);
            Assert::AreEqual(IncidentScope().bottom-IncidentScope().top,
                resolved.presentation.sourceBounds.bottom-resolved.presentation.sourceBounds.top);
            Assert::AreEqual(112,resolved.presentation.verticalTranslationPixels);
        }

        TEST_METHOD(NewPublishedNativeOverridesAnOldSubmissionAnchorImmediately)
        {
            auto input=UnknownIncident();
            const ActivePictureBounds published{0,96,3840,2064,3840,2160,
                3840.0/1968.0,ActivePictureBounds::BarAxes::TOP_BOTTOM};
            MakeNativeCurrent(input,published);
            // Even if an earlier optional proposal still names the old crop,
            // current published geometry is authoritative for this source.
            input.candidate.sourceBounds=IncidentScope();
            input.candidate.applyCrop=true;
            input.candidate.owner=DecisionOwner::NEAR_BLACK_EPISODE;
            const auto resolved=ResolveUncertainPicturePresentation(input,input.candidate);
            AssertBounds(published,resolved.presentation.sourceBounds);
            Assert::IsTrue(resolved.presentation.applyCrop);
        }

        TEST_METHOD(SubthresholdRawFullRasterCannotArmPublishedFullAuthority)
        {
            const ActivePictureBounds nearFull{0,42,3840,2118,3840,2160,
                3840.0/2076.0,ActivePictureBounds::BarAxes::TOP_BOTTOM};
            const auto full=VisibleBounds(0,2160);
            ActivePictureTransitionModel model;
            ActivePictureTransitionDecision accepted;
            uint64_t sequence=1;
            for(;sequence<=ActivePictureTransitionModel::INITIAL_CONFIRMATIONS;++sequence)
                accepted=model.Observe({nearFull,sequence,true,
                    ActivePictureClassification::BAR_CROP_TRUSTED,23.976});
            Assert::IsTrue(accepted.stable);
            for(int sample=0;sample<120;++sample,++sequence) {
                accepted=model.Observe({full,sequence,true,
                    ActivePictureClassification::FULL_RASTER_TRUSTED,23.976});
                Assert::IsFalse(accepted.publish);
                AssertBounds(nearFull,accepted.stableBounds);
                Assert::IsFalse(HasPublishedFullRasterPresentationAuthority(
                    accepted.stable,accepted.stableBounds,accepted.authoritativeClassification,
                    accepted.stableAuthorityOrigin,2,2,3840,2160),
                    L"A raw FULL classification cannot bypass the established 5% decision.");
            }
        }

        TEST_METHOD(MaterialNativeFullPublicationArmsPresentationOnThatSameDecision)
        {
            ActivePictureTransitionModel model;
            ActivePictureTransitionDecision accepted;
            uint64_t sequence=1;
            for(;sequence<=ActivePictureTransitionModel::INITIAL_CONFIRMATIONS;++sequence)
                accepted=model.Observe({IncidentScope(),sequence,true,
                    ActivePictureClassification::BAR_CROP_TRUSTED,23.976});
            const auto full=VisibleBounds(0,2160);
            accepted=model.Observe({full,sequence++,true,
                ActivePictureClassification::FULL_RASTER_TRUSTED,23.976});
            Assert::IsFalse(accepted.publish);
            Assert::IsFalse(HasPublishedFullRasterPresentationAuthority(
                accepted.stable,accepted.stableBounds,accepted.authoritativeClassification,
                accepted.stableAuthorityOrigin,2,2,3840,2160));
            accepted=model.Observe({full,sequence,true,
                ActivePictureClassification::FULL_RASTER_TRUSTED,23.976});
            Assert::IsTrue(accepted.publish);
            // A publication carries the new bounds; stableBounds remains the
            // prior reference on that decision, exactly as in the renderer.
            const auto& published=accepted.publish?accepted.bounds:accepted.stableBounds;
            const auto origin=accepted.publish?accepted.authorityOrigin:accepted.stableAuthorityOrigin;
            AssertBounds(full,published);
            Assert::IsTrue(HasPublishedFullRasterPresentationAuthority(
                accepted.publish || accepted.stable,published,accepted.authoritativeClassification,
                origin,2,2,3840,2160),
                L"Presentation receives genuine full authority on the model's actual publication frame.");
        }

        TEST_METHOD(FirstFullAcquisitionNeedsNativeModelPublication)
        {
            ActivePictureTransitionModel model;
            bool seenPublication=false;
            for(uint64_t sequence=1;sequence<=2*ActivePictureTransitionModel::INITIAL_CONFIRMATIONS+2;++sequence) {
                const auto accepted=model.Observe({VisibleBounds(0,2160),sequence,true,
                    ActivePictureClassification::FULL_RASTER_TRUSTED,23.976});
                const auto& selected=accepted.publish?accepted.bounds:accepted.stableBounds;
                const auto origin=accepted.publish?accepted.authorityOrigin:accepted.stableAuthorityOrigin;
                const bool authorized=HasPublishedFullRasterPresentationAuthority(
                    accepted.publish || accepted.stable,selected,accepted.authoritativeClassification,
                    origin,2,2,3840,2160);
                if(accepted.publish) {
                    AssertBounds(VisibleBounds(0,2160),selected);
                    Assert::IsTrue(authorized,L"The actual initial publication arms authority on the same frame.");
                    seenPublication=true;
                }
                Assert::AreEqual(seenPublication,authorized,
                    L"Raw classification alone cannot arm full authority before publication; accepted authority persists afterward.");
            }
            Assert::IsTrue(seenPublication,L"The bounded observation sequence must actually exercise initial publication.");
        }

        TEST_METHOD(PublishedFullAuthorityRejectsStaleFormatGenerationAndInferredOrigins)
        {
            for(int fault=0;fault<12;++fault) {
                auto geometry=VisibleBounds(0,2160);
                bool available=true;
                auto classification=ActivePictureClassification::FULL_RASTER_TRUSTED;
                auto origin=ActivePictureAuthorityOrigin::NATIVE;
                uint64_t geometryGeneration=2,frameGeneration=2;
                int width=3840,height=2160;
                if(fault==0)available=false;
                if(fault==1)geometryGeneration=0;
                if(fault==2)frameGeneration=0;
                if(fault==3)++geometryGeneration;
                if(fault==4)classification=ActivePictureClassification::BAR_CROP_TRUSTED;
                if(fault==5)origin=ActivePictureAuthorityOrigin::SPARSE_EXPERIMENT;
                if(fault==6)origin=ActivePictureAuthorityOrigin::REMEMBERED_EDGE_RETURN;
                if(fault==7)geometry.right-=2;
                if(fault==8)width=1920;
                if(fault==9)height=1080;
                if(fault==10)geometry.trustedBarAxes=ActivePictureBounds::BarAxes::TOP_BOTTOM;
                if(fault==11)origin=ActivePictureAuthorityOrigin::SPARSE_TRANSITION_EXPERIMENT;
                Assert::IsFalse(HasPublishedFullRasterPresentationAuthority(
                    available,geometry,classification,origin,geometryGeneration,frameGeneration,width,height));
            }
            Assert::IsTrue(HasPublishedFullRasterPresentationAuthority(true,VisibleBounds(0,2160),
                ActivePictureClassification::FULL_RASTER_TRUSTED,ActivePictureAuthorityOrigin::NATIVE,
                2,2,3840,2160));
        }

        TEST_METHOD(SourceViewportAndOrderingChangesCannotBorrowASubmittedScopeOrEnvelope)
        {
            for(int changed:{0,1,2})
            {
                auto input=UnknownIncident();
                input.submittedScopeAnchor.submittedEnvelopeAvailable=true;
                input.submittedScopeAnchor.submittedEnvelope=VisibleBounds(278,1992);
                input.submittedScopeAnchor.submittedEnvelopeSourceSequence=input.crop.frameSourceSequence-1;
                if(changed==0)++input.crop.frameSourceGeneration;
                if(changed==1)++input.presentationEpoch;
                if(changed==2)input.submittedScopeAnchor.lastSubmittedPresentationSourceSequence=
                    input.crop.frameSourceSequence+1;
                const auto output=ResolveUncertainPicturePresentation(input,input.candidate);
                if(changed==2) {
                    Assert::IsTrue(output.retained);
                    AssertBounds(IncidentScope(),output.presentation.sourceBounds);
                } else {
                    Assert::IsFalse(output.retained);
                    AssertBounds(input.candidate.sourceBounds,output.presentation.sourceBounds);
                }
            }
        }
    };
}
