#include "pch.h"

#include <ActivePictureTransitionModel.h>
#include "CppUnitTest.h"

using namespace Microsoft::VisualStudio::CppUnitTestFramework;

namespace VideoProcessorTest
{
	namespace
	{
		ActivePictureBounds ScopeBounds()
		{
			return { 0, 264, 3840, 1896, 3840, 2160,
				3840.0 / 1632.0,
				ActivePictureBounds::BarAxes::TOP_BOTTOM };
		}

		ActivePictureBounds ImaxBounds()
		{
			return { 0, 48, 3840, 2112, 3840, 2160,
				3840.0 / 2064.0,
				ActivePictureBounds::BarAxes::TOP_BOTTOM };
		}

		ActivePictureBounds FourByThreeBounds()
		{
			return { 480, 0, 3360, 2160, 3840, 2160,
				4.0 / 3.0,
				ActivePictureBounds::BarAxes::LEFT_RIGHT };
		}

		ActivePictureBounds LoggedScopeBounds()
		{
			return { 0, 276, 3840, 1884, 3840, 2160,
				3840.0 / 1608.0,
				ActivePictureBounds::BarAxes::TOP_BOTTOM };
		}

		ActivePictureBounds LoggedWindowboxBounds()
		{
			return { 492, 276, 3348, 1884, 3840, 2160,
				2856.0 / 1608.0,
				ActivePictureBounds::BarAxes::BOTH };
		}

		ActivePictureTransitionDecision Observe(
			ActivePictureTransitionModel& model,
			const ActivePictureBounds& bounds,
			uint64_t frameNumber,
			ActivePictureClassification classification =
				ActivePictureClassification::BAR_CROP_TRUSTED,
			double framesPerSecond = 60.0)
		{
			return model.Observe({
				bounds, frameNumber, true, classification, framesPerSecond });
		}

        void ExpectOrdinaryTrustedCut(ActivePictureTransitionModel& model,
            const ActivePictureBounds& target, uint64_t& frame, double rate)
        {
            const auto trusted = ActivePictureClassification::BAR_CROP_TRUSTED;
            const auto first = Observe(model, target, frame++, trusted, rate);
            Assert::IsFalse(first.publish || model.OscillationRequiresFullRasterPresentation());
            const auto confirmed = Observe(model, target, frame++, trusted, rate);
            Assert::IsTrue(confirmed.publish && confirmed.bounds.SameRectangleAndAxes(target));
            Assert::IsFalse(model.OscillationRequiresFullRasterPresentation());
        }

		uint64_t Establish(
			ActivePictureTransitionModel& model,
			const ActivePictureBounds& bounds,
			uint64_t interval = 1)
		{
			uint64_t frame = 1;
			for (uint8_t count = 0;
				count < ActivePictureTransitionModel::INITIAL_CONFIRMATIONS;
				++count, frame += interval)
				Observe(model, bounds, frame);
			return frame;
		}
	}

	TEST_CLASS(ActivePictureTransitionModelTests)
	{
	public:
		TEST_METHOD(VerifiedThinTopPaddingReleasesInsetOnCurrentObservation)
		{
			ActivePictureTransitionModel model;
			auto frame = Establish(model, LoggedScopeBounds());
			ActivePictureBounds pad{0,10,3840,2160,3840,2160,3840.0/2150,
				ActivePictureBounds::BarAxes::TOP_BOTTOM};
			ActivePictureObservation candidate{pad,frame++,true,ActivePictureClassification::BAR_CROP_TRUSTED,60};
			candidate.axisEvidence.vertical.state = ActivePictureAxisState::TRUSTED_BARS;
			candidate.axisEvidence.currentInsetPerimeterMeasured = true;
			Assert::IsFalse(model.Observe(candidate).publish);
			candidate.bounds.measuredPerimeter = {0,10,3840,2160,3840,2160};
			candidate.bounds.top = 14;
			candidate.frameNumber = frame++;
			Assert::IsFalse(model.Observe(candidate).publish);
			candidate.bounds.top = 10;
			candidate.frameNumber = frame++;
			const auto recovered = model.Observe(candidate);
			Assert::IsTrue(recovered.publish && recovered.bounds.SameRectangleAndAxes(pad));
		}

		TEST_METHOD(EstablishedAspectRejectsScopeFamilyDriftInBothDirections)
		{
			const ActivePictureBounds wide = {0,280,3840,1880,3840,2160,
				2.4,ActivePictureBounds::BarAxes::TOP_BOTTOM};
			const ActivePictureBounds narrow = {0,264,3840,1896,3840,2160,
				3840.0/1632.0,ActivePictureBounds::BarAxes::TOP_BOTTOM};
			for (double rate : {23.976, 60.0}) for (bool outward : {false,true})
			{
				ActivePictureTransitionModel model;
				const auto base = outward ? wide : narrow;
				const auto target = outward ? narrow : wide;
				auto frame = Establish(model,base);
				for (int i=0;i<300;++i)
				{
					const auto d=Observe(model,target,frame++,ActivePictureClassification::BAR_CROP_TRUSTED,rate);
					Assert::IsFalse(d.publish);
					Assert::IsTrue(d.stableBounds.SameRectangleAndAxes(base));
				}
				ActivePictureTransitionDecision queued;
				queued.publish=queued.stable=true;queued.bounds=target;queued.stableBounds=base;
				Assert::IsFalse(model.AdoptPublishedDecision(queued,ActivePictureClassification::BAR_CROP_TRUSTED));
			}
		}

		TEST_METHOD(FivePercentBoundaryUsesEstablishedPixelsAndCannotCreep)
		{
			const ActivePictureBounds base={200,0,1800,2000,2000,2000,.8,ActivePictureBounds::BarAxes::LEFT_RIGHT};
			ActivePictureTransitionModel model;
			auto frame=Establish(model,base);
			for (int expansion : {20,30,39,40})
			{
				auto target=base;target.left-=expansion;target.right+=expansion;
				for(int i=0;i<60;++i) {
					const auto d=Observe(model,target,frame++);
					Assert::IsFalse(d.publish);
					Assert::IsTrue(d.stableBounds.SameRectangleAndAxes(base));
				}
			}
			auto material=base;material.left-=41;material.right+=41;
			Assert::IsFalse(Observe(model,material,frame++).publish);
			Assert::IsTrue(Observe(model,material,frame++).publish);
		}

		TEST_METHOD(FullRasterEvidenceCannotBypassSmallEstablishedAspectChange)
		{
			const ActivePictureBounds bars={0,30,3840,2130,3840,2160,
				3840.0/2100.0,ActivePictureBounds::BarAxes::TOP_BOTTOM};
			const ActivePictureBounds full={0,0,3840,2160,3840,2160,
				16.0/9.0,ActivePictureBounds::BarAxes::NONE};
			ActivePictureTransitionModel model;
			auto frame=Establish(model,bars);
			for(int i=0;i<120;++i) {
				const auto d=Observe(model,full,frame++,ActivePictureClassification::FULL_RASTER_TRUSTED);
				Assert::IsFalse(d.publish);
				Assert::IsTrue(d.stableBounds.SameRectangleAndAxes(bars));
			}
			ActivePictureTransitionDecision queued;
			queued.publish=queued.stable=true;queued.bounds=full;queued.stableBounds=bars;
			Assert::IsFalse(model.AdoptPublishedDecision(queued,ActivePictureClassification::FULL_RASTER_TRUSTED));
			model.Reset();
			Assert::IsTrue(Observe(model,full,1,ActivePictureClassification::FULL_RASTER_TRUSTED).publish);
		}

		TEST_METHOD(CurrentSpatialExpansionStillUsesEstablishedFivePercentGate)
		{
			ActivePictureTransitionModel model;
			const auto base=LoggedScopeBounds();
			auto frame=Establish(model,base);
			auto target=base;target.top-=40;target.bottom+=40;
			ActivePictureObservation expansion{target,frame,true,ActivePictureClassification::BAR_CROP_TRUSTED,24.0};
			expansion.axisEvidence.vertical.scanComplete=true;
			expansion.axisEvidence.vertical.state=ActivePictureAxisState::TRUSTED_BARS;
			expansion.currentSpatialExpansion.available=true;
			expansion.currentSpatialExpansion.base=base;
			expansion.currentSpatialExpansion.candidate=target;
			expansion.currentSpatialExpansion.sourceGeneration=1;
			for(int i=0;i<120;++i) {
				expansion.frameNumber=frame++;
				expansion.currentSpatialExpansion.sourceSequence=expansion.frameNumber;
				const auto d=model.Observe(expansion);
				Assert::IsFalse(d.publish);
				Assert::IsTrue(d.stableBounds.SameRectangleAndAxes(base));
			}
		}

        TEST_METHOD(OscillationKeepsFirstCutAndOutwardReturnFastAtBothRates)
        {
            for (const double rate : {24000.0/1001.0, 60000.0/1001.0}) {
                ActivePictureTransitionModel model;
                model.SetOscillationHoldMilliseconds(2000);
                const auto inner=ScopeBounds(), outer=ImaxBounds();
                auto frame=Establish(model,outer);
                const auto bars=ActivePictureClassification::BAR_CROP_TRUSTED;
                Assert::IsFalse(Observe(model,inner,frame++,bars,rate).publish);
                Assert::IsTrue(Observe(model,inner,frame++,bars,rate).publish);

                ActivePictureObservation expansion{outer,frame++,true,bars,rate};
                expansion.axisEvidence.vertical.scanComplete=true;
                expansion.axisEvidence.vertical.state=ActivePictureAxisState::TRUSTED_BARS;
                expansion.currentSpatialExpansion={};
                expansion.currentSpatialExpansion.available=true;
                expansion.currentSpatialExpansion.base=inner;
                expansion.currentSpatialExpansion.candidate=outer;
                expansion.currentSpatialExpansion.sourceGeneration=1;
                expansion.currentSpatialExpansion.sourceSequence=expansion.frameNumber;
                Assert::IsTrue(model.Observe(expansion).publish);

                for (int i=0; i<100; ++i) {
                    const auto d=Observe(model,(i%4<2)?inner:outer,frame++,bars,rate);
                    Assert::IsFalse(d.publish || d.clearTransition);
                    Assert::IsTrue(d.stable && d.stableBounds.SameRectangleAndAxes(outer));
                }
                const auto first=frame;
                const auto framesRequired=static_cast<uint64_t>(std::ceil(2.0*rate));
                for (;frame<first+framesRequired;++frame) {
                    Assert::IsFalse(Observe(model,inner,frame,bars,rate).publish);
                    Assert::IsFalse(Observe(model,inner,frame,bars,rate).publish);
                }
                const auto settled=Observe(model,inner,frame,bars,rate);
                Assert::IsTrue(settled.publish && settled.bounds.SameRectangleAndAxes(inner));
            }
        }

        TEST_METHOD(IsolatedReturnsRemainOrdinaryAcrossAQuietInterval)
        {
            const auto bars = ActivePictureClassification::BAR_CROP_TRUSTED;
            for (const double rate : {24000.0/1001.0, 60000.0/1001.0}) {
                ActivePictureTransitionModel model;
                model.SetOscillationHoldMilliseconds(2000);
                const auto inner = ScopeBounds(), outer = ImaxBounds();
                auto frame = Establish(model, inner);
                ExpectOrdinaryTrustedCut(model, outer, frame, rate);
                ExpectOrdinaryTrustedCut(model, inner, frame, rate);
                const auto quietFrames = static_cast<unsigned>(std::ceil(2.0 * rate));
                for (unsigned i = 0; i < quietFrames; ++i)
                    Assert::IsFalse(Observe(model, inner, frame++, bars, rate).publish);
                ExpectOrdinaryTrustedCut(model, outer, frame, rate);
                ExpectOrdinaryTrustedCut(model, inner, frame, rate);
            }
        }

        TEST_METHOD(AnUnconfirmedCandidateDoesNotCountAsAnOscillation)
        {
            const auto bars = ActivePictureClassification::BAR_CROP_TRUSTED;
            const auto inner = ScopeBounds(), outer = ImaxBounds();
            ActivePictureTransitionModel model;
            model.SetOscillationHoldMilliseconds(2000);
            auto frame = Establish(model, inner);
            ExpectOrdinaryTrustedCut(model, outer, frame, 24);
            Assert::IsFalse(Observe(model, inner, frame++, bars, 24).publish);
            Assert::IsFalse(Observe(model, outer, frame++, bars, 24).publish);
            ExpectOrdinaryTrustedCut(model, inner, frame, 24);
        }

        TEST_METHOD(AnIsolatedInwardReturnRequiresCurrentNativePixels)
        {
            const auto bars = ActivePictureClassification::BAR_CROP_TRUSTED;
            const auto inner = ScopeBounds(), outer = ImaxBounds();
            ActivePictureTransitionModel model;
            model.SetOscillationHoldMilliseconds(2000);
            auto frame = Establish(model, inner);
            ExpectOrdinaryTrustedCut(model, outer, frame, 24);
            for (int i = 0; i < 3; ++i) {
                const auto d = Observe(model, inner, frame++, ActivePictureClassification::PROVISIONAL, 24);
                Assert::IsFalse(d.publish || d.clearTransition);
                Assert::IsTrue(d.stable && d.stableBounds.SameRectangleAndAxes(outer));
            }
            for (int i = 0; i < ActivePictureTransitionModel::CLEAR_TRANSITION_CONFIRMATIONS; ++i) {
                const auto d = Observe(model, inner, frame++, bars, 24);
                if (d.publish) {
                    Assert::IsTrue(d.bounds.SameRectangleAndAxes(inner));
                    return;
                }
            }
            Assert::Fail(L"Trusted pixels did not confirm the isolated inward return");
        }

        TEST_METHOD(OscillationSupportBreaksOnUnknownGapsAndSceneEdits)
        {
            constexpr double rate=24.0;
            const auto bars=ActivePictureClassification::BAR_CROP_TRUSTED;
            for (int interruption=0; interruption<4; ++interruption) {
                ActivePictureTransitionModel model;
                model.SetOscillationHoldMilliseconds(2000);
                auto frame=Establish(model,ScopeBounds());
                ExpectOrdinaryTrustedCut(model, ImaxBounds(), frame, rate);
                ExpectOrdinaryTrustedCut(model, ScopeBounds(), frame, rate);
                // The next outing exposes more picture immediately. A subsequent
                // tighter return must accumulate fresh uninterrupted support.
                ExpectOrdinaryTrustedCut(model, ImaxBounds(), frame, rate);
                for (int i=0;i<40;++i)
                    Assert::IsFalse(Observe(model,ScopeBounds(),frame++,bars,rate).publish);
                if (interruption==0) model.Observe({{},frame++,false});
                if (interruption==1) frame+=24;
                if (interruption==2) model.ResetCandidateEvidence();
                if (interruption==3) {
                    Observe(model,ScopeBounds(),frame++,ActivePictureClassification::PROVISIONAL,rate);
                }
                const auto first=frame;
                for (;frame<first+48;++frame)
                    Assert::IsFalse(Observe(model,ScopeBounds(),frame,bars,rate).publish);
                Assert::IsTrue(Observe(model,ScopeBounds(),frame,bars,rate).publish);
            }
        }

        TEST_METHOD(CurrentDimRowsWithdrawOnlyAnAcceptedPairThatActuallyCutsThoseRows)
        {
            for (bool bottom : {false,true}) for (const auto& base : {ScopeBounds(),ImaxBounds(),FourByThreeBounds()}) {
                ActivePictureTransitionModel model;
                ActivePictureTransitionDecision settled;
                for (unsigned n=1;n<=8;++n) settled=Observe(model,base,n);
                Assert::IsTrue(settled.stable);
                ActivePictureBounds raster{0,0,3840,2160,3840,2160,3840.0/2160};
                ActivePictureObservation current{raster,9,true,ActivePictureClassification::PROVISIONAL,60.0};
                current.transitionDeferred=true;
                if (bottom) current.axisEvidence.dimPictureBottomDepth=110;
                else current.axisEvidence.dimPictureTopDepth=110;
                const auto decision=model.Observe(current);
                const bool excludesRows=base.top>=110;
                Assert::IsTrue(decision.withdrewInvalidMatte==excludesRows);
                Assert::IsTrue(decision.stable!=excludesRows);
                Assert::IsFalse(decision.publish);
            }
        }

        TEST_METHOD(MixedAxisOscillationWithdrawsAuthorityUntilCurrentEvidenceSettles)
        {
            const auto bars=ActivePictureClassification::BAR_CROP_TRUSTED;
            const auto pillars=FourByThreeBounds(), scope=ScopeBounds();
            for (int exitPath=0;exitPath<3;++exitPath) {
                ActivePictureTransitionModel model;
                model.SetOscillationHoldMilliseconds(1000);
                auto frame=Establish(model,pillars);
                ExpectOrdinaryTrustedCut(model, scope, frame, 24);
                ExpectOrdinaryTrustedCut(model, pillars, frame, 24);
                const auto repeat=Observe(model,scope,frame-1,bars,24);
                Assert::IsFalse(repeat.publish || repeat.clearTransition || model.OscillationRequiresFullRasterPresentation());
                for (int i=0;i<40;++i) {
                    const auto d=Observe(model,i%4<2 ? scope : pillars,frame++,bars,24);
                    Assert::IsTrue(d.clearTransition && !d.publish && !d.stable);
                    Assert::IsTrue(d.authoritativeClassification==ActivePictureClassification::UNAVAILABLE);
                    Assert::IsTrue(model.OscillationRequiresFullRasterPresentation());
                }
                if (exitPath==2) {
                    const ActivePictureBounds raster{0,0,3840,2160,3840,2160,3840.0/2160};
                    const auto d=Observe(model,raster,frame++,ActivePictureClassification::FULL_RASTER_TRUSTED,24);
                    Assert::IsTrue(d.publish && d.bounds.SameRectangleAndAxes(raster));
                    Assert::IsFalse(model.OscillationRequiresFullRasterPresentation());
                    continue;
                }
                model.Observe({{},frame++,false});
                const auto target=exitPath==0 ? pillars : scope;
                for (int i=0;i<24;++i) {
                    const auto d=Observe(model,target,frame++,bars,24);
                    Assert::IsTrue(d.clearTransition && !d.publish);
                }
                const auto d=Observe(model,target,frame++,bars,24);
                Assert::IsTrue(d.publish && d.bounds.SameRectangleAndAxes(target));
                Assert::IsFalse(d.clearTransition || model.OscillationRequiresFullRasterPresentation());
            }
        }

        TEST_METHOD(ScheduledInwardReturnCannotBorrowFutureDwellOrDuplicateSourceCredit)
        {
            ActivePictureTransitionModel model;
            model.SetOscillationHoldMilliseconds(1000);
            const auto bars=ActivePictureClassification::BAR_CROP_TRUSTED;
            auto frame=Establish(model,ScopeBounds());
            ActivePictureTransitionDecision queued;
            queued.publish=queued.stable=true;
            queued.stableBounds=ScopeBounds();queued.bounds=ImaxBounds();
            ActivePictureObservation current{queued.bounds,frame++,true,bars,24};
            ActivePicturePublicationAdmission why{};
            Assert::IsTrue(model.AdoptPublishedDecision(queued,bars,false,&why,nullptr,false,&current));
            std::swap(queued.bounds,queued.stableBounds);
            Assert::IsFalse(model.AdoptPublishedDecision(queued,bars,false,&why));
            current={queued.bounds,frame++,true,bars,24};
            Assert::IsTrue(model.AdoptPublishedDecision(queued,bars,false,&why,nullptr,false,&current));
            std::swap(queued.bounds,queued.stableBounds);
            current={queued.bounds,frame++,true,bars,24};
            Assert::IsTrue(model.AdoptPublishedDecision(queued,bars,false,&why,nullptr,false,&current));
            std::swap(queued.bounds,queued.stableBounds);
            const auto first=frame;
            for (;frame<first+24;++frame) {
                current={queued.bounds,frame,true,bars,24};
                Assert::IsFalse(model.AdoptPublishedDecision(queued,bars,false,&why,nullptr,false,&current));
                Assert::IsTrue(why==ActivePicturePublicationAdmission::OSCILLATING_FORMAT_RETAINED);
                Assert::IsFalse(model.Observe(current).publish);
            }
            current.frameNumber=frame;
            Assert::IsTrue(model.AdoptPublishedDecision(queued,bars,false,&why,nullptr,false,&current));
        }

        TEST_METHOD(DisablingAndResettingOscillationRemovePreviousCycle)
        {
            const auto bars=ActivePictureClassification::BAR_CROP_TRUSTED;
            for (int reset=0; reset<3; ++reset) {
                ActivePictureTransitionModel model;
                model.SetOscillationHoldMilliseconds(2000);
                auto frame=Establish(model,ImaxBounds());
                ExpectOrdinaryTrustedCut(model, ScopeBounds(), frame, 24);
                ExpectOrdinaryTrustedCut(model, ImaxBounds(), frame, 24);
                Assert::IsFalse(Observe(model,ScopeBounds(),frame++,bars,24).publish);
                Assert::IsFalse(Observe(model,ScopeBounds(),frame++,bars,24).publish);
                if (reset==0) model.SetOscillationHoldMilliseconds(0);
                else if (reset==1) {
                    model.Reset();
                    frame=Establish(model,ImaxBounds());
                } else {
                    // A sustained stable wide picture ends this episode. Its
                    // next isolated cut receives ordinary confirmation.
                    for (int i=0;i<=48;++i)
                        Assert::IsFalse(Observe(model,ImaxBounds(),frame++,bars,24).publish);
                }
                bool published=false;
                for (int i=0;i<2;++i)
                    published |= Observe(model,ScopeBounds(),frame++,bars,24).publish;
                Assert::IsTrue(published);
            }
        }

        TEST_METHOD(CurrentSpatialExpansionProofIsBoundToCurrentSequenceAndEstablishedBase)
        {
            ActivePictureObservation proof;
            proof.available=true;proof.classification=ActivePictureClassification::BAR_CROP_TRUSTED;
            proof.bounds=ImaxBounds();proof.frameNumber=100;
            proof.axisEvidence.vertical.scanComplete=true;
            proof.axisEvidence.vertical.state=ActivePictureAxisState::TRUSTED_BARS;
            proof.currentSpatialExpansion.available=true;
            proof.currentSpatialExpansion.base=ScopeBounds();proof.currentSpatialExpansion.candidate=proof.bounds;
            proof.currentSpatialExpansion.sourceGeneration=7;proof.currentSpatialExpansion.sourceSequence=100;
            auto rejects=[&](const ActivePictureObservation& observation) {
                ActivePictureTransitionModel model;Establish(model,ScopeBounds());
                Assert::IsFalse(model.Observe(observation).publish);
            };
            auto invalid=proof;invalid.currentSpatialExpansion.sourceSequence--;rejects(invalid);
            invalid=proof;invalid.currentSpatialExpansion.sourceGeneration=0;rejects(invalid);
            invalid=proof;invalid.currentSpatialExpansion.base.top++;rejects(invalid);
            invalid=proof;invalid.currentSpatialExpansion.candidate.bottom--;rejects(invalid);
            invalid=proof;invalid.axisEvidence.horizontal.barCandidate=true;rejects(invalid);
            invalid=proof;invalid.axisEvidence.vertical.scanComplete=false;rejects(invalid);
            invalid=proof;invalid.transitionDeferred=true;rejects(invalid);
            invalid=proof;invalid.bounds.left=2;invalid.currentSpatialExpansion.candidate=invalid.bounds;rejects(invalid);
            invalid=proof;invalid.bounds.top=268;invalid.currentSpatialExpansion.candidate=invalid.bounds;rejects(invalid);
            ActivePictureTransitionModel changed;Establish(changed,LoggedScopeBounds());
            Assert::IsFalse(changed.Observe(proof).publish);
            ActivePictureTransitionModel model;Establish(model,ScopeBounds());
            const auto accepted=model.Observe(proof);
            Assert::IsTrue(accepted.publish);
            Assert::AreEqual(48,accepted.bounds.top);
            Assert::AreEqual(1,static_cast<int>(accepted.matchingCandidates));
            Assert::IsFalse(model.Observe(proof).publish);
            auto old=proof;old.frameNumber--;old.currentSpatialExpansion.sourceSequence--;
            Assert::IsFalse(model.Observe(old).publish);
            model.Reset();Assert::IsFalse(model.Observe(proof).publish);
        }

		TEST_METHOD(WomenInBlueFourPixelNoiseDoesNotPublishAnAspectChange)
		{
			ActivePictureTransitionModel model;
			ActivePictureBounds old = { 0, 208, 3840, 1948, 3840, 2160,
				3840.0 / 1740.0, ActivePictureBounds::BarAxes::TOP_BOTTOM };
			uint64_t frame = Establish(model, old);
			auto observed = old;
			observed.bottom = 1952;
			observed.aspectRatio = 3840.0 / 1744.0;
			for (int n = 0; n < 1440; ++n)
			{
				const auto d = Observe(model, observed, frame++);
				Assert::IsFalse(d.publish);
				Assert::AreEqual(old.bottom, d.stableBounds.bottom);
				Assert::AreEqual(old.aspectRatio, d.stableBounds.aspectRatio);
			}
		}

		TEST_METHOD(MaterialMovingAllSidedInsetRetainsEstablishedFraming)
		{
			for (double rate : { 23.976, 24.0, 59.94, 60.0 })
			{
				ActivePictureTransitionModel model;
				uint64_t frame = Establish(model, ScopeBounds());
				const auto first = frame;
				const auto interval = ActivePictureTransitionModel::AnalysisIntervalFrames(rate);
				for (; frame - first <= uint64_t(std::ceil(rate * 8.0)); frame += interval)
				{
					const int move = 2 * int((frame - first) * 20.0 / rate);
					auto bounds = ScopeBounds();
					// Remain well beyond the AR deadband. Duration and movement do
					// not turn a four-sided composition into a format boundary.
					bounds.left = 160 + move; bounds.right = 3680 - move;
					bounds.top += move / 2; bounds.bottom -= move / 2;
					bounds.trustedBarAxes = ActivePictureBounds::BarAxes::BOTH;
					bounds.aspectRatio = double(bounds.right - bounds.left) / (bounds.bottom - bounds.top);
					const auto decision = Observe(model, bounds, frame,
						ActivePictureClassification::BAR_CROP_TRUSTED, rate);
					Assert::IsFalse(decision.publish);
					Assert::AreEqual(ScopeBounds().left, decision.stableBounds.left);
					Assert::AreEqual(ScopeBounds().top, decision.stableBounds.top);
				}
			}
		}

		TEST_METHOD(MovingInsetReturningWithinAspectBandDoesNotPublishAtOldTimer)
		{
			for (double rate : {23.976,24.0,59.94,60.0})
			{
				ActivePictureTransitionModel model;
				uint64_t frame = Establish(model, ScopeBounds());
				const auto first = frame;
				const auto interval = ActivePictureTransitionModel::AnalysisIntervalFrames(rate);
				for (; frame-first <= uint64_t(std::ceil(rate*5.0)); frame += interval)
				{
					const int move = 2*int((frame-first)*20.0/rate);
					auto bounds = ScopeBounds();
					bounds.left = 80+move; bounds.right = 3760-move;
					bounds.top += move/2; bounds.bottom -= move/2;
					bounds.trustedBarAxes = ActivePictureBounds::BarAxes::BOTH;
					bounds.aspectRatio = double(bounds.right-bounds.left)/(bounds.bottom-bounds.top);
					const auto d = Observe(model,bounds,frame,ActivePictureClassification::BAR_CROP_TRUSTED,rate);
					Assert::IsFalse(d.publish);
					Assert::AreEqual(ScopeBounds().left,d.stableBounds.left);
					Assert::AreEqual(ScopeBounds().top,d.stableBounds.top);
				}
			}
		}

		TEST_METHOD(ContainedInsetStaysHeldAcrossMissingEvidenceAndSceneReset)
		{
			for (int interruption = 0; interruption < 3; ++interruption)
			{
				ActivePictureTransitionModel model;
				uint64_t frame = Establish(model, ScopeBounds());
				for (int n = 0; n < 72; ++n)
					Assert::IsFalse(Observe(model, LoggedWindowboxBounds(), frame++,
						ActivePictureClassification::BAR_CROP_TRUSTED, 24).publish);
				if (interruption == 0) frame += 24;
				if (interruption == 1) model.ResetCandidateEvidence();
				if (interruption == 2) model.Observe({ {}, frame++, false });
				for (int n = 0; n < 72; ++n)
					Assert::IsFalse(Observe(model, LoggedWindowboxBounds(), frame++,
						ActivePictureClassification::BAR_CROP_TRUSTED, 24).publish);
			}
		}

		TEST_METHOD(InitiallyAcquiredWindowboxRejectsSmallAlternatingEdgeNoise)
		{
			ActivePictureTransitionModel model;
			uint64_t frame = Establish(model, LoggedWindowboxBounds());
			for (int n = 0; n < 240; ++n)
			{
				auto noisy = LoggedWindowboxBounds();
				noisy.top += n % 2 ? 12 : -12;
				noisy.bottom += n % 2 ? -12 : 12;
				noisy.aspectRatio = double(noisy.right - noisy.left) / (noisy.bottom - noisy.top);
				Assert::IsFalse(Observe(model, noisy, frame++,
					ActivePictureClassification::BAR_CROP_TRUSTED, 24).publish);
			}
		}

		TEST_METHOD(NovelCandidateCannotInheritRecentGeometryAuthority)
		{
			ActivePictureTransitionModel model;
			uint64_t frame = Establish(model, ScopeBounds());
			Observe(model, ImaxBounds(), frame++);
			Assert::IsTrue(Observe(model, ImaxBounds(), frame++).publish);
			Assert::IsFalse(Observe(model, ScopeBounds(), frame++,
				ActivePictureClassification::PROVISIONAL).publish);
			Assert::IsFalse(Observe(model, FourByThreeBounds(), frame++).publish);
			const auto d = Observe(model, FourByThreeBounds(), frame++);
			Assert::IsTrue(d.publish);
			Assert::IsFalse(d.knownTrustedGeometryReacquired);
		}

		TEST_METHOD(LookaheadPublicationBecomesTheLiveStableGeometry)
		{
			ActivePictureTransitionModel model;
			uint64_t frame = Establish(model, ScopeBounds());

			ActivePictureTransitionModel preview;
			Establish(preview, ScopeBounds());
			Observe(preview, ImaxBounds(), frame++);
			const ActivePictureTransitionDecision published =
				Observe(preview, ImaxBounds(), frame++);
			Assert::IsTrue(published.publish);
			Assert::IsTrue(model.AdoptPublishedDecision(published,
				ActivePictureClassification::BAR_CROP_TRUSTED));

			const ActivePictureTransitionDecision next =
				Observe(model, ImaxBounds(), frame);
			Assert::IsFalse(next.publish);
			Assert::IsTrue(next.stable);
			Assert::AreEqual(ImaxBounds().top, next.bounds.top);
			Assert::AreEqual(ImaxBounds().bottom, next.bounds.bottom);
		}

		TEST_METHOD(LookaheadCannotInjectProvisionalGeometry)
		{
			ActivePictureTransitionModel model;
			ActivePictureTransitionDecision decision;
			decision.publish = true;
			decision.stable = true;
			decision.bounds = ImaxBounds();
			Assert::IsFalse(model.AdoptPublishedDecision(decision,
				ActivePictureClassification::PROVISIONAL));
			Assert::IsFalse(model.Observe({}).stable);
		}

		TEST_METHOD(AnalysisCadenceIsNormalizedAcrossFrameRateFamilies)
		{
			const double rates[] = {
				23.976, 24.0, 25.0, 29.97, 30.0, 59.94, 60.0
			};
			for (const double rate : rates)
			{
				const uint64_t interval =
					ActivePictureTransitionModel::AnalysisIntervalFrames(rate);
				Assert::IsTrue(interval >= 1);
				Assert::IsTrue(
					static_cast<double>(interval) / rate <= 0.1001);
			}
		}

		TEST_METHOD(AnalysisCadenceRejectsRepeatedOrOutOfOrderSourceSequence)
		{
			ActivePictureTransitionModel model;
			Assert::IsTrue(model.ShouldAnalyze(100, 60.0));
			Assert::IsFalse(model.ShouldAnalyze(100, 60.0));
			Assert::IsFalse(model.ShouldAnalyze(99, 60.0));
			Assert::IsTrue(model.ShouldAnalyze(105, 60.0));
		}

		TEST_METHOD(ConfirmedGeometryPublishesCurrentTrustedCoordinatesOnlyAtCommit)
		{
			ActivePictureTransitionModel model;
			uint64_t frame=Establish(model,LoggedScopeBounds());
			auto first=ImaxBounds(); first.top=72; first.bottom=2088;
			first.aspectRatio=3840.0/(first.bottom-first.top);
			auto current=first; current.top=68; current.bottom=2092;
			current.aspectRatio=3840.0/(current.bottom-current.top);
			const auto pending=Observe(model,first,frame++);
			Assert::IsFalse(pending.publish);
			Assert::AreEqual(first.top,pending.bounds.top);
			const auto committed=Observe(model,current,frame++);
			Assert::IsTrue(committed.publish);
			Assert::AreEqual(current.top,committed.bounds.top);
			Assert::AreEqual(current.bottom,committed.bounds.bottom);
			Assert::AreEqual(current.aspectRatio,committed.bounds.aspectRatio);
			const auto held=Observe(model,first,frame);
			Assert::IsFalse(held.publish);
			Assert::AreEqual(current.top,held.stableBounds.top);
		}

		TEST_METHOD(InitialGeometryConfirmationPublishesCurrentPixelCertificate)
		{
			ActivePictureTransitionModel model;
			auto first=ImaxBounds(); first.top=72; first.bottom=2088;
			first.aspectRatio=3840.0/(first.bottom-first.top);
			for (uint64_t frame=1;frame<=4;++frame)
			{
				auto current=first;
				if (frame%2==0) {current.top=68;current.bottom=2092;}
				current.aspectRatio=3840.0/(current.bottom-current.top);
				const auto d=Observe(model,current,frame);
				Assert::AreEqual(frame==4,d.publish);
				Assert::AreEqual(frame==4 ? current.top : first.top,d.bounds.top);
				if (frame==4) Assert::AreEqual(current.bottom,d.bounds.bottom);
			}
		}

		TEST_METHOD(CurrentCommitCoordinatesDoNotWalkUnconfirmedCandidateAnchor)
		{
			ActivePictureTransitionModel model;
			auto current=ImaxBounds(); current.top=68; current.bottom=2092;
			for (uint64_t frame=1;frame<=4;++frame)
			{
				current.top=68+static_cast<int>(frame-1)*4;
				current.aspectRatio=3840.0/(current.bottom-current.top);
				const auto d=Observe(model,current,frame);
				Assert::IsFalse(d.publish);
				if (frame<4) Assert::AreEqual(68,d.bounds.top);
				else Assert::AreEqual(1u,static_cast<unsigned>(d.matchingCandidates));
			}
			Assert::IsFalse(Observe(model,current,5).publish);
			Assert::IsFalse(Observe(model,current,6).publish);
			Assert::IsTrue(Observe(model,current,7).publish);
		}

		TEST_METHOD(RecentTrustedCommitUsesCurrentAuthorityButPreservesProvisionalCanonicalBounds)
		{
			for (bool provisional : {false,true})
			{
				ActivePictureTransitionModel model;
				uint64_t frame=Establish(model,ImaxBounds());
				Observe(model,ScopeBounds(),frame++);
				Assert::IsTrue(Observe(model,ScopeBounds(),frame++).publish);
				auto current=ImaxBounds(); current.top+=4;current.bottom-=4;
				current.aspectRatio=3840.0/(current.bottom-current.top);
				if (provisional) current.trustedBarAxes=ActivePictureBounds::BarAxes::NONE;
				const auto classification=provisional ? ActivePictureClassification::PROVISIONAL :
					ActivePictureClassification::BAR_CROP_TRUSTED;
				Assert::IsFalse(Observe(model,current,frame++,classification).publish);
				const auto committed=Observe(model,current,frame,classification);
				Assert::IsTrue(committed.publish);
				Assert::IsTrue(committed.knownTrustedGeometryReacquired);
				Assert::AreEqual(provisional ? ImaxBounds().top : current.top,committed.bounds.top);
				Assert::AreEqual(provisional ? ImaxBounds().bottom : current.bottom,committed.bounds.bottom);
				Assert::AreEqual(static_cast<int>(ActivePictureBounds::BarAxes::TOP_BOTTOM),
					static_cast<int>(committed.bounds.trustedBarAxes));
			}
		}

		TEST_METHOD(CurrentHistoryCoordinateSubstitutionPreservesLiveDeadbandVeto)
		{
			const ActivePictureBounds base{0,280,3840,1880,3840,2160,2.4,ActivePictureBounds::BarAxes::TOP_BOTTOM};
			auto remembered=base;remembered.top+=44;remembered.bottom-=44;
			remembered.aspectRatio=3840.0/(remembered.bottom-remembered.top);
			ActivePictureTransitionModel model;
			uint64_t frame=Establish(model,remembered);
			Observe(model,base,frame++);
			Assert::IsTrue(Observe(model,base,frame++).publish);
			auto raw=base;raw.top+=38;raw.bottom-=38;
			raw.aspectRatio=3840.0/(raw.bottom-raw.top);
			// A history representative outside 5% cannot convert current measured
			// pixels inside 5% into a new published format.
			for(int i=0;i<120;++i) {
				const auto held=Observe(model,raw,frame++);
				Assert::IsFalse(held.publish);
				Assert::IsTrue(held.stableBounds.SameRectangleAndAxes(base));
			}
		}

		TEST_METHOD(InitialGeometryRequiresFourConsistentObservations)
		{
			ActivePictureTransitionModel model;
			for (uint8_t count = 1;
				count < ActivePictureTransitionModel::INITIAL_CONFIRMATIONS;
				++count)
			{
				const auto decision = Observe(model, ScopeBounds(), count);
				Assert::IsFalse(decision.publish);
				Assert::AreEqual(
					static_cast<unsigned int>(count),
					static_cast<unsigned int>(decision.matchingCandidates));
			}
			const auto decision = Observe(
				model, ScopeBounds(),
				ActivePictureTransitionModel::INITIAL_CONFIRMATIONS);
			Assert::IsTrue(decision.publish);
			Assert::IsTrue(decision.stable);
		}

		TEST_METHOD(ClearScopeImaxCutsRequireTwoTrustedObservations)
		{
			const double rates[] = {
				23.976, 24.0, 25.0, 29.97, 30.0, 59.94, 60.0
			};
			for (const double rate : rates)
			{
				const ActivePictureBounds before[] = {
					ScopeBounds(), ImaxBounds()
				};
				const ActivePictureBounds after[] = {
					ImaxBounds(), ScopeBounds()
				};
				for (int direction = 0; direction < 2; ++direction)
				{
					ActivePictureTransitionModel model;
					const uint64_t interval =
						ActivePictureTransitionModel::
							AnalysisIntervalFrames(rate);
					const uint64_t firstFrame =
						Establish(model, before[direction], interval);

					const auto probing =
						Observe(model, after[direction], firstFrame);
					Assert::IsFalse(probing.publish);
					Assert::IsTrue(probing.stable);
					Assert::IsFalse(probing.clearTransition);

					const auto stable = Observe(
						model, after[direction], firstFrame + interval);
					Assert::IsTrue(stable.publish);
					Assert::IsTrue(stable.stable);
					Assert::IsTrue(
						static_cast<double>(
							stable.decisionLatencyFrames) /
							rate <= 0.1001);
				}
			}
		}

		TEST_METHOD(ThreeSecondNestedWindowboxBlipRetainsScopeAtEveryFrameRate)
		{
			const double rates[] = {
				23.976, 24.0, 25.0, 29.97, 30.0, 59.94, 60.0
			};
			for (const double rate : rates)
			{
				ActivePictureTransitionModel model;
				uint64_t frame = Establish(model, LoggedScopeBounds());
				const uint64_t blipFrames = static_cast<uint64_t>(
					std::ceil(rate * 3.0));
				for (uint64_t count = 0; count < blipFrames;
					++count, ++frame)
				{
					const auto decision = Observe(model,
						LoggedWindowboxBounds(), frame,
						ActivePictureClassification::BAR_CROP_TRUSTED,
						rate);
					Assert::IsFalse(decision.publish);
					Assert::IsTrue(decision.stable);
					Assert::AreEqual(LoggedScopeBounds().left,
						decision.stableBounds.left);
					Assert::AreEqual(LoggedScopeBounds().right,
						decision.stableBounds.right);
				}

				const auto recovered = Observe(model,
					LoggedScopeBounds(), frame,
					ActivePictureClassification::BAR_CROP_TRUSTED,
					rate);
				Assert::IsFalse(recovered.publish);
				Assert::IsTrue(recovered.stable);

				Assert::IsFalse(Observe(model, ImaxBounds(), ++frame,
					ActivePictureClassification::BAR_CROP_TRUSTED,
					rate).publish);
				Assert::IsTrue(Observe(model, ImaxBounds(), ++frame,
					ActivePictureClassification::BAR_CROP_TRUSTED,
					rate).publish);
				const auto recurrence = Observe(model,
					LoggedWindowboxBounds(), ++frame,
					ActivePictureClassification::PROVISIONAL, rate);
				Assert::AreEqual(std::string(
					"provisional geometry lacks affirmative crop authority"),
					recurrence.reason);
			}
		}

		TEST_METHOD(PersistentAllSidedWindowboxRetainsEstablishedScope)
		{
			const double rates[] = {
				23.976, 24.0, 25.0, 29.97, 30.0, 59.94, 60.0
			};
			for (const double rate : rates)
			{
				ActivePictureTransitionModel model;
				uint64_t frame = Establish(model, LoggedScopeBounds());
				const uint64_t firstCandidate = frame;
				while (frame - firstCandidate <= static_cast<uint64_t>(
					std::ceil(rate * 8.0)))
				{
					const auto decision = Observe(model,
						LoggedWindowboxBounds(), frame++,
						ActivePictureClassification::BAR_CROP_TRUSTED,
						rate);
					Assert::IsFalse(decision.publish);
					Assert::AreEqual(LoggedScopeBounds().left,
						decision.stableBounds.left);
					Assert::AreEqual(LoggedScopeBounds().top,
						decision.stableBounds.top);
				}
			}
		}

		TEST_METHOD(ProvisionalRecentWindowboxCannotOverrideEstablishedScope)
		{
			constexpr double rate = 60.0;
			ActivePictureTransitionModel model;
			uint64_t frame = Establish(model, LoggedScopeBounds());
			for (int count = 0; count < 300; ++count, ++frame)
			{
				const auto held = Observe(model, LoggedWindowboxBounds(), frame,
					ActivePictureClassification::BAR_CROP_TRUSTED, rate);
				Assert::IsFalse(held.publish);
				Assert::AreEqual(LoggedScopeBounds().left, held.stableBounds.left);
			}

			ActivePictureBounds provisionalWindowbox =
				LoggedWindowboxBounds();
			provisionalWindowbox.trustedBarAxes =
				ActivePictureBounds::BarAxes::NONE;
			for (int count = 0; count < 180; ++count, ++frame)
			{
				const auto decision = Observe(model, provisionalWindowbox,
					frame, ActivePictureClassification::PROVISIONAL, rate);
				Assert::IsFalse(decision.publish);
				Assert::AreEqual(LoggedScopeBounds().left,
					decision.stableBounds.left);
				Assert::AreEqual(LoggedScopeBounds().right,
					decision.stableBounds.right);
				Assert::AreEqual(std::string(
					"provisional geometry lacks affirmative crop authority"),
					decision.reason);
			}
		}

		TEST_METHOD(BriefBlackFadePreservesLastStableMapping)
		{
			ActivePictureTransitionModel model;
			uint64_t frame = Establish(model, ScopeBounds());
			for (int count = 0; count < 8; ++count, ++frame)
			{
				const auto decision =
					model.Observe({ {}, frame, false });
				Assert::IsFalse(decision.publish);
				Assert::IsTrue(decision.stable);
			}
			const auto recovered = Observe(model, ScopeBounds(), frame);
			Assert::IsFalse(recovered.publish);
			Assert::IsTrue(recovered.stable);
		}

		TEST_METHOD(SubtitleLogoAndEdgeIntrusionsDoNotChangeMode)
		{
			ActivePictureTransitionModel model;
			uint64_t frame = Establish(model, ScopeBounds());
			ActivePictureBounds intrusion = ScopeBounds();
			intrusion.bottom -= 28;
			intrusion.aspectRatio =
				static_cast<double>(intrusion.right - intrusion.left) /
				(intrusion.bottom - intrusion.top);
			intrusion.trustedBarAxes = ActivePictureBounds::BarAxes::NONE;

			for (int count = 0; count < 12; ++count, ++frame)
			{
				const ActivePictureBounds bounds =
					count % 2 == 0 ? intrusion : ScopeBounds();
				const auto decision = Observe(model, bounds, frame);
				Assert::IsFalse(decision.publish);
				Assert::IsTrue(decision.stable);
			}
		}

		TEST_METHOD(PersistentLocalizedOverlayNeverBecomesProgramAspect)
		{
			ActivePictureTransitionModel model;
			uint64_t frame = Establish(model, ScopeBounds());
			ActivePictureBounds overlayEnvelope = ScopeBounds();
			overlayEnvelope.top = 80;
			overlayEnvelope.aspectRatio =
				static_cast<double>(overlayEnvelope.right - overlayEnvelope.left) /
				(overlayEnvelope.bottom - overlayEnvelope.top);
			overlayEnvelope.trustedBarAxes = ActivePictureBounds::BarAxes::NONE;

			// Duration alone cannot promote a localized/asymmetric overlay to
			// program-aspect authority. The presentation layer may fit this
			// envelope, while NLS retains the stable scope geometry.
			for (int count = 0; count < 60; ++count, ++frame)
			{
				const auto decision = Observe(model, overlayEnvelope, frame,
					ActivePictureClassification::PROVISIONAL);
				Assert::IsFalse(decision.publish);
				Assert::IsTrue(decision.stable);
				Assert::AreEqual(ScopeBounds().top,
					decision.stableBounds.top);
				Assert::AreEqual(ScopeBounds().bottom,
					decision.stableBounds.bottom);
			}

			const auto recovered = Observe(model, ScopeBounds(), frame);
			Assert::IsFalse(recovered.publish);
			Assert::IsTrue(recovered.stable);
			Assert::AreEqual(ScopeBounds().top, recovered.bounds.top);
			Assert::AreEqual(ScopeBounds().bottom, recovered.bounds.bottom);
		}

		TEST_METHOD(DarkCenterCreditsAndUnavailableFramesDoNotChangeMode)
		{
			ActivePictureTransitionModel model;
			uint64_t frame = Establish(model, ScopeBounds());
			ActivePictureBounds credits = ScopeBounds();
			credits.left += 22;
			credits.right -= 8;
			credits.aspectRatio =
				static_cast<double>(credits.right - credits.left) /
				(credits.bottom - credits.top);
			credits.trustedBarAxes = ActivePictureBounds::BarAxes::NONE;

			for (int count = 0; count < 60; ++count, ++frame)
			{
				ActivePictureTransitionDecision decision;
				if (count % 3 == 0)
					decision = model.Observe({ {}, frame, false });
				else
					decision = Observe(
						model,
						count % 3 == 1 ? credits : ScopeBounds(),
						frame);
				Assert::IsFalse(decision.publish);
				Assert::IsTrue(decision.stable);
			}
		}

		TEST_METHOD(AmbiguousSustainedTransitionNeverAcquiresCropAuthority)
		{
			ActivePictureTransitionModel model;
			uint64_t frame = Establish(model, ScopeBounds());
			ActivePictureBounds asymmetric = ImaxBounds();
			asymmetric.top += 24;
			asymmetric.aspectRatio =
				static_cast<double>(asymmetric.right - asymmetric.left) /
				(asymmetric.bottom - asymmetric.top);
			asymmetric.trustedBarAxes = ActivePictureBounds::BarAxes::NONE;

			for (uint8_t count = 1; count < 64; ++count, ++frame)
			{
				const auto decision = Observe(
					model, asymmetric, frame,
					ActivePictureClassification::PROVISIONAL);
				Assert::IsFalse(decision.publish);
				Assert::IsTrue(decision.stable);
			}
			const auto decision = Observe(
				model, asymmetric, frame,
				ActivePictureClassification::PROVISIONAL);
			Assert::IsFalse(decision.publish);
			Assert::IsTrue(decision.stable);
			Assert::AreEqual(0.0, decision.confidence, 0.000001);
		}

		TEST_METHOD(PreviouslyTrustedGeometryReacquiresOnAdjacentFrames)
		{
			ActivePictureTransitionModel model;
			uint64_t frame = Establish(model, ScopeBounds(), 2);
			Observe(model, ImaxBounds(), frame);
			const auto imax = Observe(model, ImaxBounds(), frame + 2);
			Assert::IsTrue(imax.publish);

			const uint64_t returnFrame = frame + 4;
			const auto probing = Observe(
				model, ScopeBounds(), returnFrame,
				ActivePictureClassification::PROVISIONAL);
			Assert::IsFalse(probing.publish);
			Assert::IsTrue(probing.stable);
			Assert::IsTrue(model.ShouldAnalyze(returnFrame + 1, 23.976));

			const auto reacquired = Observe(
				model, ScopeBounds(), returnFrame + 1,
				ActivePictureClassification::PROVISIONAL);
			Assert::IsTrue(reacquired.publish);
			Assert::IsTrue(reacquired.stable);
			Assert::IsTrue(reacquired.knownTrustedGeometryReacquired);
			Assert::AreEqual(static_cast<int>(
				ActivePictureClassification::BAR_CROP_TRUSTED),
				static_cast<int>(reacquired.authoritativeClassification));
			Assert::AreEqual(
				static_cast<unsigned long long>(1),
				static_cast<unsigned long long>(
					reacquired.decisionLatencyFrames));
		}

        TEST_METHOD(AbruptInwardReturnNeedsAnAdjacentProvedPairAndLargeMovementOnBothEdges)
        {
            for (int scenario = 0; scenario < 5; ++scenario) {
                auto inner = LoggedScopeBounds();
                auto outer = ImaxBounds();
                outer.top = 68;
                outer.bottom = scenario == 3 ? inner.bottom + 32 : 2092;
                outer.aspectRatio = 3840.0 / (outer.bottom - outer.top);
                ActivePictureTransitionModel model;
                auto frame = Establish(model, inner);
                ExpectOrdinaryTrustedCut(model, outer, frame, 23.976);
                ActivePictureObservation obs{inner,frame,true,ActivePictureClassification::BAR_CROP_TRUSTED,23.976};
                obs.currentAbruptInwardPair = scenario != 1;
                obs.axisEvidence.vertical.state = ActivePictureAxisState::TRUSTED_BARS;
                obs.axisEvidence.vertical.scanComplete = scenario != 2;
                obs.transitionDeferred = scenario == 4;
                const auto decision = model.Observe(obs);
                Assert::IsTrue(decision.publish == (scenario == 0));
                if (decision.publish) {
                    Assert::IsTrue(decision.knownTrustedGeometryReacquired);
                    Assert::IsTrue(decision.bounds.SameRectangleAndAxes(inner));
                    Assert::IsTrue(decision.decisionLatencyFrames == 0);
                }
            }
        }

		TEST_METHOD(RecentTrustedGeometryRecursAcrossThreeAspectModes)
		{
			// Feature content commonly alternates among a small set of real modes.
			// A short, generation-local history lets a dark/provisional return to a
			// known scope mode confirm promptly without treating novel geometry as
			// a guess.
			ActivePictureTransitionModel model;
			uint64_t frame = Establish(model, ScopeBounds(), 2);
			Assert::IsFalse(Observe(model, ImaxBounds(), frame).publish);
			frame += 2;
			Assert::IsTrue(Observe(model, ImaxBounds(), frame).publish);
			frame += 2;
			Assert::IsFalse(Observe(model, FourByThreeBounds(), frame).publish);
			frame += 2;
			Assert::IsTrue(Observe(model, FourByThreeBounds(), frame).publish);
			frame += 2;

			const auto recall = Observe(model, ScopeBounds(), frame,
				ActivePictureClassification::PROVISIONAL);
			Assert::IsFalse(recall.publish);
			Assert::IsTrue(recall.stable);
			Assert::AreEqual(std::string("recent trusted geometry candidate"),
				recall.reason);
			Assert::IsTrue(model.ShouldAnalyze(frame + 1, 23.976));

			const auto confirmed = Observe(model, ScopeBounds(), frame + 1,
				ActivePictureClassification::PROVISIONAL);
			Assert::IsTrue(confirmed.publish);
			Assert::IsTrue(confirmed.knownTrustedGeometryReacquired);
			Assert::AreEqual(static_cast<int>(
				ActivePictureClassification::BAR_CROP_TRUSTED),
				static_cast<int>(confirmed.authoritativeClassification));
			Assert::AreEqual(ScopeBounds().top, confirmed.bounds.top);
			Assert::AreEqual(ScopeBounds().bottom, confirmed.bounds.bottom);
		}

		TEST_METHOD(RecentTrustedGeometryExpiresAfterThreeNewModes)
		{
			ActivePictureTransitionModel model;
			uint64_t frame = Establish(model, ScopeBounds());
			// Use a material IMAX/full-raster pair. The shared 1.86 helper is
			// within 5% of 16:9 and cannot establish a separate mode here.
			const ActivePictureBounds imax = {0,69,3840,2091,3840,2160,
				3840.0/2022.0,ActivePictureBounds::BarAxes::TOP_BOTTOM};
			const ActivePictureBounds full = {
				0, 0, 3840, 2160, 3840, 2160, 16.0 / 9.0, ActivePictureBounds::BarAxes::NONE };
			auto switchTo = [&](const ActivePictureBounds& bounds,
				ActivePictureClassification classification =
					ActivePictureClassification::BAR_CROP_TRUSTED)
			{
				Assert::IsFalse(Observe(model, bounds, frame++, classification).publish);
				Assert::IsTrue(Observe(model, bounds, frame++, classification).publish);
			};

			switchTo(imax);
			switchTo(FourByThreeBounds());
			switchTo(full, ActivePictureClassification::FULL_RASTER_TRUSTED);
			switchTo(imax);

			// Scope is now more than three real modes old. A provisional sample
			// must stay an ordinary untrusted candidate rather than reviving a
			// stale assumption from much earlier in the feature.
			const auto stale = Observe(model, ScopeBounds(), frame,
				ActivePictureClassification::PROVISIONAL);
			Assert::IsFalse(stale.publish);
			Assert::IsTrue(stale.stable);
			Assert::AreEqual(std::string(
				"provisional geometry lacks affirmative crop authority"),
				stale.reason);
		}

		TEST_METHOD(ResetDiscardsPreviouslyTrustedGeometry)
		{
			ActivePictureTransitionModel model;
			uint64_t frame = Establish(model, ScopeBounds());
			Observe(model, ImaxBounds(), frame++);
			Assert::IsTrue(Observe(model, ImaxBounds(), frame++).publish);
			model.Reset();

			for (int count = 0; count < 8; ++count)
			{
				const auto decision = Observe(
					model, ScopeBounds(), frame++,
					ActivePictureClassification::PROVISIONAL);
				Assert::IsFalse(decision.publish);
				Assert::IsFalse(decision.stable);
			}
		}

		TEST_METHOD(WorkerRestartResetRepublishesUnchangedTrustedGeometry)
		{
			ActivePictureTransitionModel model;
			uint64_t frame = Establish(model, ScopeBounds());

			// Once stable, identical frames deliberately do not republish.
			Assert::IsFalse(
				Observe(model, ScopeBounds(), frame++).publish);

			// A replacement conversion worker must reset its retained model when
			// the output pin has cleared the externally published rectangle.
			model.Reset();
			for (uint8_t count = 1;
				count < ActivePictureTransitionModel::INITIAL_CONFIRMATIONS;
				++count)
			{
				Assert::IsFalse(
					Observe(model, ScopeBounds(), frame++).publish);
			}
			const auto republished = Observe(model, ScopeBounds(), frame);
			Assert::IsTrue(republished.publish);
			Assert::IsTrue(republished.stable);
			Assert::AreEqual(ScopeBounds().top, republished.bounds.top);
			Assert::AreEqual(ScopeBounds().bottom, republished.bounds.bottom);
		}

		TEST_METHOD(ResetBetweenAnalysisAndPublicationRejectsOldGeneration)
		{
			ActivePicturePublicationGate gate;
			const uint64_t analyzedGeneration = gate.Generation();
			int visibleAuthority = 7;

			gate.Reset([&visibleAuthority]()
			{
				visibleAuthority = 0;
			});
			const bool published = gate.TryPublish(
				analyzedGeneration, [&visibleAuthority]()
				{
					visibleAuthority = 9;
				});

			Assert::IsFalse(published);
			Assert::AreEqual(0, visibleAuthority);
			Assert::AreEqual<uint64_t>(1, gate.Generation());
		}

		TEST_METHOD(ResetClearsAnAtomicCurrentGenerationPublication)
		{
			ActivePicturePublicationGate gate;
			int visibleAuthority = 0;
			Assert::IsTrue(gate.TryPublish(gate.Generation(),
				[&visibleAuthority]()
				{
					visibleAuthority = 9;
				}));
			gate.Reset([&visibleAuthority]()
			{
				visibleAuthority = 0;
			});

			Assert::AreEqual(0, visibleAuthority);
			Assert::AreEqual<uint64_t>(1, gate.Generation());
		}

		TEST_METHOD(FullRasterIsImmediateSafeStartupAuthority)
		{
			ActivePictureTransitionModel model;
			ActivePictureBounds full = {
				0, 0, 3840, 2160, 3840, 2160, 16.0 / 9.0,
				ActivePictureBounds::BarAxes::NONE
			};
			const auto decision = Observe(
				model, full, 1,
				ActivePictureClassification::FULL_RASTER_TRUSTED);
			Assert::IsTrue(decision.publish);
			Assert::IsTrue(decision.stable);
			Assert::AreEqual(0, decision.bounds.left);
			Assert::AreEqual(3840, decision.bounds.right);
		}

		TEST_METHOD(FullRasterTransitionRetainsStableCropUntilConfirmed)
		{
			ActivePictureTransitionModel model;
			uint64_t frame = Establish(model, ScopeBounds());
			const ActivePictureBounds full = {
				0, 0, 3840, 2160, 3840, 2160, 16.0 / 9.0, ActivePictureBounds::BarAxes::NONE };
			const auto probing = Observe(model, full, frame,
				ActivePictureClassification::FULL_RASTER_TRUSTED);
			Assert::IsFalse(probing.publish);
			Assert::IsTrue(probing.stable);
			Assert::IsFalse(probing.clearTransition);
			Assert::AreEqual(ScopeBounds().top, probing.stableBounds.top);

			const auto repeated = Observe(model, full, frame,
				ActivePictureClassification::FULL_RASTER_TRUSTED);
			Assert::IsFalse(repeated.publish);
			Assert::AreEqual(1U,
				static_cast<unsigned int>(repeated.matchingCandidates));

			const auto confirmed = Observe(model, full, frame + 1,
				ActivePictureClassification::FULL_RASTER_TRUSTED);
			Assert::IsTrue(confirmed.publish);
			Assert::AreEqual(0, confirmed.bounds.top);
			Assert::AreEqual(2160, confirmed.bounds.bottom);
		}

		TEST_METHOD(AsymmetricCandidateCannotCropEitherSide)
		{
			ActivePictureTransitionModel model;
			ActivePictureBounds full = {
				0, 0, 3840, 2160, 3840, 2160, 16.0 / 9.0,
				ActivePictureBounds::BarAxes::NONE
			};
			Observe(model, full, 1,
				ActivePictureClassification::FULL_RASTER_TRUSTED);
			ActivePictureBounds asymmetric = {
				132, 0, 3724, 2160, 3840, 2160,
				3592.0 / 2160.0, ActivePictureBounds::BarAxes::NONE
			};
			for (uint64_t frame = 2; frame < 64; ++frame)
			{
				const auto decision = Observe(
					model, asymmetric, frame,
					ActivePictureClassification::BAR_CROP_TRUSTED);
				Assert::IsFalse(decision.publish);
				Assert::IsTrue(decision.stable);
				Assert::AreEqual(0, decision.stableBounds.left);
				Assert::AreEqual(3840, decision.stableBounds.right);
			}
		}

		TEST_METHOD(RecordedFalseCandidateSequenceCannotContractFullRaster)
		{
			ActivePictureTransitionModel model;
			ActivePictureBounds full = {
				0, 0, 3840, 2160, 3840, 2160, 16.0 / 9.0,
				ActivePictureBounds::BarAxes::NONE
			};
			Observe(model, full, 1,
				ActivePictureClassification::FULL_RASTER_TRUSTED);
			const int candidates[][2] = {
				{ 0, 3764 }, { 0, 3724 }, { 0, 3740 },
				{ 0, 3724 }, { 132, 3724 }
			};
			uint64_t frame = 2;
			for (int repeat = 0; repeat < 12; ++repeat)
			{
				for (const auto& candidate : candidates)
				{
					ActivePictureBounds bounds = {
						candidate[0], 0, candidate[1], 2160,
						3840, 2160,
						static_cast<double>(
							candidate[1] - candidate[0]) / 2160.0,
						ActivePictureBounds::BarAxes::NONE
					};
					const auto decision = Observe(
						model, bounds, frame++,
						ActivePictureClassification::PROVISIONAL);
					Assert::IsFalse(decision.publish);
					Assert::IsTrue(decision.stable);
					Assert::AreEqual(0, decision.stableBounds.left);
					Assert::AreEqual(3840, decision.stableBounds.right);
				}
			}
		}

		TEST_METHOD(OscillatingClearCandidatesPreserveStableGeometry)
		{
			ActivePictureTransitionModel model;
			uint64_t frame = Establish(model, ScopeBounds());
			ActivePictureBounds alternate = ImaxBounds();
			alternate.top += 80;
			alternate.bottom -= 80;
			alternate.aspectRatio =
				static_cast<double>(alternate.right - alternate.left) /
				(alternate.bottom - alternate.top);

			for (int count = 0; count < 12; ++count, ++frame)
			{
				const ActivePictureBounds bounds =
					count % 2 == 0 ? ImaxBounds() : alternate;
				const auto decision = Observe(model, bounds, frame);
				Assert::IsFalse(decision.publish);
				Assert::IsTrue(decision.stable);
			}
		}

		TEST_METHOD(FixedImaxAndFourByThreeControlsRemainStableWithNoise)
		{
			const ActivePictureBounds controls[] = {
				ImaxBounds(), FourByThreeBounds()
			};
			for (const auto& control : controls)
			{
				ActivePictureTransitionModel model;
				uint64_t frame = Establish(model, control);
				for (int count = 0; count < 240; ++count, ++frame)
				{
					ActivePictureBounds noisy = control;
					const int offset = count % 3 - 1;
					noisy.left += offset;
					noisy.right += offset;
					const auto decision = Observe(model, noisy, frame);
					Assert::IsFalse(decision.publish);
					Assert::IsTrue(decision.stable);
				}
			}
		}


		TEST_METHOD(LoggedOutwardPublicationAcceptsOneScanStepReferenceDifference)
		{
			// 22:08:15: queue retained top 280, live retained 276; both
			// independently observed the real 68..2092 picture expansion.
			for (int scale : {1, 2})
			{
				ActivePictureTransitionModel live, preview;
				auto base = LoggedScopeBounds();
				base.left /= scale; base.top /= scale;
				base.right /= scale; base.bottom /= scale;
				base.rasterWidth /= scale; base.rasterHeight /= scale;
				auto queuedBase = base;
				queuedBase.top += 4 / scale;
				queuedBase.aspectRatio = static_cast<double>(queuedBase.right) /
					(queuedBase.bottom - queuedBase.top);
				auto target = base;
				target.top = 68 / scale; target.bottom = 2092 / scale;
				target.aspectRatio = static_cast<double>(target.right) /
					(target.bottom - target.top);
				Establish(live, base);
				uint64_t frame = Establish(preview, queuedBase);
				Observe(preview, target, frame++);
				const auto queued = Observe(preview, target, frame++);
				Assert::IsTrue(queued.publish);
				ActivePicturePublicationAdmission admission;
				Assert::IsFalse(live.AdoptPublishedDecision(queued,
					ActivePictureClassification::BAR_CROP_TRUSTED, false, &admission));
				Assert::IsFalse(live.AdoptPublishedDecision(queued,
					ActivePictureClassification::BAR_CROP_TRUSTED, false, &admission, nullptr, false));
				Assert::IsTrue(live.AdoptPublishedDecision(queued,
					ActivePictureClassification::BAR_CROP_TRUSTED, false, &admission, nullptr, true));
				Assert::AreEqual(static_cast<int>(ActivePicturePublicationAdmission::ACCEPTED),
					static_cast<int>(admission));
				const auto settled = Observe(live, target, frame);
				Assert::IsFalse(settled.publish);
				Assert::AreEqual(target.top, settled.stableBounds.top);
				Assert::AreEqual(target.bottom, settled.stableBounds.bottom);
			}
		}

		TEST_METHOD(OutwardReferenceToleranceCannotHideDifferentHistoryOrInwardCrop)
		{
			for (int variant = 0; variant < 9; ++variant)
			{
				ActivePictureTransitionModel live;
				const auto base = LoggedScopeBounds();
				const uint64_t frame = Establish(live, base);
				ActivePictureTransitionDecision queued;
				queued.publish = queued.stable = true;
				queued.stableBounds = base;
				queued.stableBounds.top += 4;
				queued.bounds = base;
				queued.bounds.top = 68; queued.bounds.bottom = 2092;
				queued.bounds.aspectRatio = 3840.0 / 2024.0;
				switch (variant)
				{
				case 0: queued.stableBounds.top += 2; break; // larger than one scan step
				case 1: queued.stableBounds.bottom -= 4; break; // two edges double the height error
				case 2: queued.stableBounds.trustedBarAxes = ActivePictureBounds::BarAxes::BOTH; break;
				case 3: queued.stableBounds.rasterHeight += 2; break;
				case 4: queued.bounds.top = 500; queued.bounds.bottom = 1660; break; // inward
				case 5: queued.bounds.top = 278; break; // contains queue, clips live base
				case 6: queued.bounds.left = 2; break; // mixed outward and inward
				case 7: queued.bounds.trustedBarAxes = ActivePictureBounds::BarAxes::BOTH; break;
				case 8: queued.stableBounds.top = -2; break; // invalid reference
				}
				Assert::IsFalse(live.AdoptPublishedDecision(queued,
					ActivePictureClassification::BAR_CROP_TRUSTED, false, nullptr, nullptr, true));
				Assert::AreEqual(base.top, Observe(live, base, frame).stableBounds.top);
			}
		}

		TEST_METHOD(OutwardReferenceEquivalencePreservesAdmissionVetoes)
		{
			for (int variant = 0; variant < 4; ++variant)
			{
				ActivePictureTransitionModel live;
				const auto base = LoggedScopeBounds();
				const uint64_t frame = Establish(live, base);
				ActivePictureTransitionDecision queued;
				queued.publish = queued.stable = true;
				queued.stableBounds = base; queued.stableBounds.top += 4;
				queued.bounds = base;
				queued.bounds.top = 68; queued.bounds.bottom = 2092;
				if (variant == 1) queued.publish = false;
				if (variant == 2) queued.stable = false;
				Assert::IsFalse(live.AdoptPublishedDecision(queued,
					variant == 3 ? ActivePictureClassification::PROVISIONAL :
						ActivePictureClassification::BAR_CROP_TRUSTED, variant == 0, nullptr, nullptr, true));
				Assert::AreEqual(base.top, Observe(live, base, frame).stableBounds.top);
			}
		}

		TEST_METHOD(OutwardReferenceEquivalenceStillHonorsLiveGeometryDeadband)
		{
			ActivePictureTransitionModel live;
			const auto base = LoggedScopeBounds();
			Establish(live, base);
			ActivePictureTransitionDecision queued;
			queued.publish = queued.stable = true;
			queued.stableBounds = base; queued.stableBounds.top += 4;
			queued.bounds = base;
			queued.bounds.top -= 16; queued.bounds.bottom += 16;
			ActivePicturePublicationAdmission admission;
			Assert::IsFalse(live.AdoptPublishedDecision(queued,
				ActivePictureClassification::BAR_CROP_TRUSTED, false, &admission, nullptr, true));
			Assert::AreEqual(static_cast<int>(ActivePicturePublicationAdmission::STABLE_GEOMETRY_RETAINED),
				static_cast<int>(admission));
		}

		TEST_METHOD(GeometryTransitionInquiryPreservesDeadbandsAndAuthority)
		{
			ActivePictureTransitionModel live;
			const ActivePictureBounds base = {0,280,3840,1880,3840,2160,2.4,
				ActivePictureBounds::BarAxes::TOP_BOTTOM};
			ActivePictureObservation observed;
			observed.available = true;
			observed.classification = ActivePictureClassification::BAR_CROP_TRUSTED;
			observed.bounds = base;
			Assert::IsFalse(live.WouldAdmitGeometryChange(observed));
			Establish(live, base);
			for (int inset : {0,4,16,38})
			{
				observed.bounds = base;
				observed.bounds.top += inset; observed.bounds.bottom -= inset;
				observed.bounds.aspectRatio = 3840.0 /
					(observed.bounds.bottom - observed.bounds.top);
				Assert::IsFalse(live.WouldAdmitGeometryChange(observed));
			}
			observed.bounds = ImaxBounds();
			Assert::IsTrue(live.WouldAdmitGeometryChange(observed));
			observed.available = false;
			Assert::IsFalse(live.WouldAdmitGeometryChange(observed));
			observed.available = true;
			observed.classification = ActivePictureClassification::PROVISIONAL;
			Assert::IsFalse(live.WouldAdmitGeometryChange(observed));
			observed.classification = ActivePictureClassification::BAR_CROP_TRUSTED;
			observed.bounds.trustedBarAxes = ActivePictureBounds::BarAxes::NONE;
			Assert::IsFalse(live.WouldAdmitGeometryChange(observed));
			observed.bounds = base;
			observed.bounds.top += 100; observed.bounds.bottom -= 100;
			observed.bounds.aspectRatio = 3840.0 / 1400.0;
			Assert::IsTrue(live.WouldAdmitGeometryChange(observed));
			observed.axisEvidence.horizontal.barCandidate = true;
			Assert::IsFalse(live.WouldAdmitGeometryChange(observed));
		}

		TEST_METHOD(GeometryTransitionInquiryDoesNotAdvanceProofInEitherDirection)
		{
			for (bool outward : {true,false})
			{
				ActivePictureTransitionModel live;
				uint64_t frame = Establish(live, outward ? ScopeBounds() : ImaxBounds());
				ActivePictureObservation observed;
				observed.available = true;
				observed.classification = ActivePictureClassification::BAR_CROP_TRUSTED;
				observed.bounds = outward ? ImaxBounds() : ScopeBounds();
				observed.frameNumber = frame++;
				observed.transitionDeferred = true;
				for (int query = 0; query < 100; ++query)
					Assert::IsTrue(live.WouldAdmitGeometryChange(observed));
				observed.transitionDeferred = false;
				Assert::IsFalse(live.Observe(observed).publish);
				observed.frameNumber = frame;
				Assert::IsTrue(live.Observe(observed).publish);
				Assert::IsFalse(live.WouldAdmitGeometryChange(observed));
			}
		}

		TEST_METHOD(QueuedPublicationRequiresTheExactLiveStableReference)
		{
			ActivePictureTransitionModel live, preview;
			uint64_t frame = Establish(live, ScopeBounds());
			Establish(preview, FourByThreeBounds());
			Observe(preview, ImaxBounds(), frame++);
			const auto queued = Observe(preview, ImaxBounds(), frame++);
			Assert::IsTrue(queued.publish);
			ActivePicturePublicationAdmission admission;
			Assert::IsFalse(live.AdoptPublishedDecision(queued,
				ActivePictureClassification::BAR_CROP_TRUSTED, false, &admission));
			Assert::AreEqual(static_cast<int>(ActivePicturePublicationAdmission::STABLE_REFERENCE_MISMATCH),
				static_cast<int>(admission));
			const auto firstCurrent = Observe(live, ImaxBounds(), frame++);
			Assert::IsFalse(firstCurrent.publish);
			Assert::AreEqual(ScopeBounds().top, firstCurrent.stableBounds.top);
			Assert::IsTrue(Observe(live, ImaxBounds(), frame++).publish);
		}

		TEST_METHOD(QueuedInitialAndAxisReferencesCannotBeInvented)
		{
			ActivePictureTransitionModel preview;
			ActivePictureTransitionDecision initial;
			for (uint64_t frame = 1; frame <= 4; ++frame)
				initial = Observe(preview, ScopeBounds(), frame);
			Assert::IsTrue(initial.publish);
			ActivePictureTransitionModel empty;
			auto nonInitial = initial; nonInitial.stableBounds = ImaxBounds();
			Assert::IsFalse(empty.AdoptPublishedDecision(nonInitial, ActivePictureClassification::BAR_CROP_TRUSTED));
			Assert::IsTrue(empty.AdoptPublishedDecision(initial, ActivePictureClassification::BAR_CROP_TRUSTED));
			Assert::IsFalse(empty.AdoptPublishedDecision(initial, ActivePictureClassification::BAR_CROP_TRUSTED));
			Observe(preview, ImaxBounds(), 5);
			auto outward = Observe(preview, ImaxBounds(), 6);
			outward.stableBounds.trustedBarAxes = ActivePictureBounds::BarAxes::BOTH;
			Assert::IsFalse(empty.AdoptPublishedDecision(outward, ActivePictureClassification::BAR_CROP_TRUSTED));
			outward.stableBounds.trustedBarAxes = ScopeBounds().trustedBarAxes;
			Assert::IsTrue(empty.AdoptPublishedDecision(outward, ActivePictureClassification::BAR_CROP_TRUSTED));
		}

		TEST_METHOD(QueuedPublicationCannotBypassEitherLiveDeadband)
		{
			for (int inset : {16, 22})
			{
				ActivePictureTransitionModel live;
				const ActivePictureBounds anchor = {0,280,3840,1880,3840,2160,2.4,ActivePictureBounds::BarAxes::TOP_BOTTOM};
				uint64_t frame = Establish(live, anchor);
				auto minor = anchor; minor.top += inset; minor.bottom -= inset;
				minor.aspectRatio = 3840.0 / (minor.bottom - minor.top);
				ActivePictureTransitionDecision queued;
				queued.publish = queued.stable = true;
				queued.bounds = minor; queued.stableBounds = anchor;
				ActivePicturePublicationAdmission admission;
				Assert::IsFalse(live.AdoptPublishedDecision(queued,
					ActivePictureClassification::BAR_CROP_TRUSTED, false, &admission));
				Assert::AreEqual(static_cast<int>(inset == 16
					? ActivePicturePublicationAdmission::STABLE_GEOMETRY_RETAINED
					: ActivePicturePublicationAdmission::STABLE_ASPECT_RETAINED), static_cast<int>(admission));
				const auto held = Observe(live, minor, frame);
				Assert::IsFalse(held.publish);
				Assert::AreEqual(anchor.top, held.bounds.top);
			}
		}

		TEST_METHOD(AspectDeadbandUsesAcceptedPixelsWithoutRollingDrift)
		{
			ActivePictureTransitionModel model;
			const ActivePictureBounds anchor = {0,280,3840,1880,3840,2160,2.4,ActivePictureBounds::BarAxes::TOP_BOTTOM};
			uint64_t frame = Establish(model, anchor);
			for (int inset : {8, 16, 22, 38})
			{
				auto probeBounds = anchor; probeBounds.top += inset; probeBounds.bottom -= inset;
				// Cached aspect can lag measured pixels; it must not drive this rule.
				probeBounds.aspectRatio = 9.0;
				for (int i = 0; i < 120; ++i)
				{
					const auto held = Observe(model, probeBounds, frame++);
					Assert::IsFalse(held.publish);
					Assert::AreEqual(anchor.top, held.bounds.top);
				}
			}
			auto larger = anchor; larger.top += 40; larger.bottom -= 40;
			larger.aspectRatio = 3840.0 / (larger.bottom - larger.top);
			Assert::IsFalse(Observe(model, larger, frame++).publish);
			Assert::IsTrue(Observe(model, larger, frame++).publish);
		}

		TEST_METHOD(WomenInBlueThreePercentSameAxisChangeRetainsEstablishedFormat)
		{
			const ActivePictureBounds anchor = {0,208,3840,1952,3840,2160,
				3840.0/1744.0,ActivePictureBounds::BarAxes::TOP_BOTTOM};
			const ActivePictureBounds observed = {0,232,3840,1924,3840,2160,
				3840.0/1692.0,ActivePictureBounds::BarAxes::TOP_BOTTOM};
			ActivePictureTransitionModel model;
			uint64_t frame = Establish(model, anchor);
			for (int i = 0; i < 240; ++i)
			{
				const auto held = Observe(model, observed, frame++);
				Assert::IsFalse(held.publish);
				Assert::AreEqual(anchor.top, held.stableBounds.top);
				Assert::AreEqual(anchor.bottom, held.stableBounds.bottom);
			}
		}

		TEST_METHOD(RecentHistoryCannotBypassEstablishedAspectDeadband)
		{
			ActivePictureTransitionModel model;
			const ActivePictureBounds anchor = {0,280,3840,1880,3840,2160,2.4,ActivePictureBounds::BarAxes::TOP_BOTTOM};
			auto earlier = anchor; earlier.top += 22; earlier.bottom -= 22;
			earlier.aspectRatio = 3840.0 / (earlier.bottom - earlier.top);
			uint64_t frame = Establish(model, earlier);
			// A material intervening format makes both rectangles valid history;
			// a direct subthreshold outward return is no longer publishable.
			Observe(model, ImaxBounds(), frame++);
			Assert::IsTrue(Observe(model, ImaxBounds(), frame++).publish);
			Observe(model, anchor, frame++);
			Assert::IsTrue(Observe(model, anchor, frame++).publish);
			for (int i = 0; i < 120; ++i)
			{
				const auto held = Observe(model, earlier, frame++, ActivePictureClassification::PROVISIONAL);
				Assert::IsFalse(held.publish);
				Assert::AreEqual(anchor.top, held.stableBounds.top);
			}
		}

		TEST_METHOD(AllSidedInsetRetainsFramingButExpansionAndTranslationProceed)
		{
			const ActivePictureBounds anchor = {0,280,3840,1880,3840,2160,2.4,ActivePictureBounds::BarAxes::TOP_BOTTOM};
			const ActivePictureBounds inset = {188,468,3652,1692,3840,2160,3464.0/1224.0,ActivePictureBounds::BarAxes::BOTH};
			ActivePictureTransitionModel model;
			uint64_t frame = Establish(model, anchor);
			for (int i = 0; i < 360; ++i)
			{
				const auto held = Observe(model, inset, frame++);
				Assert::IsFalse(held.publish);
				Assert::AreEqual(anchor.left, held.bounds.left);
			}
			ActivePictureTransitionDecision queued;
			queued.publish = queued.stable = true;
			queued.bounds = inset; queued.stableBounds = anchor;
			ActivePicturePublicationAdmission admission;
			Assert::IsFalse(model.AdoptPublishedDecision(queued,
				ActivePictureClassification::BAR_CROP_TRUSTED, false, &admission));
			Assert::AreEqual(static_cast<int>(
				ActivePicturePublicationAdmission::CONTAINED_COMPOSITION_RETAINED),
				static_cast<int>(admission));
			// A fresh source may acquire this inset normally.
			model.Reset(); frame = Establish(model, inset);
			Observe(model, anchor, frame++);
			Assert::IsTrue(Observe(model, anchor, frame++).publish);
			model.Reset(); frame = Establish(model, inset);
			auto shifted = inset; shifted.left -= 160; shifted.right -= 160;
			Observe(model, shifted, frame++);
			Assert::IsTrue(Observe(model, shifted, frame++).publish);
		}

		TEST_METHOD(ContainedWindowboxRequiresCurrentMatteOnBothAxesForLiveAndQueuedPublication)
		{
			const auto base = LoggedScopeBounds();
			const auto window = LoggedWindowboxBounds();
			ActivePictureTransitionModel live, queued;
			uint64_t frame = Establish(live, base);
			Establish(queued, base);
			ActivePictureObservation measured{window, frame, true,
				ActivePictureClassification::BAR_CROP_TRUSTED, 24.0};
			auto& axes = measured.axisEvidence;
			axes.measuredMatteBounds = window;
			axes.horizontal = axes.vertical = {ActivePictureAxisState::TRUSTED_BARS,
				ActivePictureAxisReason::BAR_CONFIRMED, true, true};

			Assert::IsTrue(live.WouldAdmitGeometryChange(measured));
			Assert::IsFalse(live.Observe(measured).publish);
			Assert::IsFalse(live.Observe(measured).publish);
			auto weak = measured;
			weak.axisEvidence.measuredMatteBounds.trustedBarAxes = ActivePictureBounds::BarAxes::LEFT_RIGHT;
			weak.frameNumber = ++frame;
			Assert::IsFalse(live.WouldAdmitGeometryChange(weak));
			Assert::IsFalse(live.Observe(weak).publish);
			measured.frameNumber = ++frame;
			Assert::IsFalse(live.Observe(measured).publish);
			measured.frameNumber = ++frame;
			const auto publication = live.Observe(measured);
			Assert::IsTrue(publication.publish && publication.bounds.SameRectangleAndAxes(window));

			auto shifted = axes;
			shifted.measuredMatteBounds.left += 2;
			auto incomplete = axes;
			incomplete.vertical.scanComplete = false;
			for (const auto* invalid : {&weak.axisEvidence, &shifted, &incomplete})
				Assert::IsFalse(queued.AdoptPublishedDecision(publication, measured.classification,
					false, nullptr, invalid));
			Assert::IsTrue(queued.AdoptPublishedDecision(publication, measured.classification,
				false, nullptr, &axes));

			// A return near the remembered window must publish today's exact edges.
			Observe(live, base, ++frame);
			Assert::IsTrue(Observe(live, base, ++frame).publish);
			measured.bounds.left -= 2;
			measured.bounds.right += 2;
			measured.bounds.aspectRatio = double(measured.bounds.right - measured.bounds.left) /
				(measured.bounds.bottom - measured.bounds.top);
			axes.measuredMatteBounds = measured.bounds;
			measured.frameNumber = ++frame;
			Assert::IsFalse(live.Observe(measured).publish);
			measured.frameNumber = ++frame;
			const auto returned = live.Observe(measured);
			Assert::IsTrue(returned.publish && returned.bounds.SameRectangleAndAxes(measured.bounds));
			Assert::IsFalse(returned.knownTrustedGeometryReacquired);
		}

		TEST_METHOD(RecentNarrowPillarsNeedCurrentAuthorityToRemovePictureAtTheSides)
		{
			const ActivePictureBounds full{0, 0, 896, 504, 896, 504, 896.0 / 504,
				ActivePictureBounds::BarAxes::NONE};
			const ActivePictureBounds narrow{148, 0, 748, 504, 896, 504, 600.0 / 504,
				ActivePictureBounds::BarAxes::LEFT_RIGHT};
			ActivePictureTransitionModel model;
			uint64_t frame = Establish(model, narrow);
			Observe(model, full, frame++, ActivePictureClassification::FULL_RASTER_TRUSTED);
			Assert::IsTrue(Observe(model, full, frame++, ActivePictureClassification::FULL_RASTER_TRUSTED).publish);

			ActivePictureObservation current{narrow, frame, true, ActivePictureClassification::PROVISIONAL};
			current.bounds.trustedBarAxes = ActivePictureBounds::BarAxes::NONE;
			for (int i = 0; i < 8; ++i)
			{
				current.frameNumber = frame++;
				const auto decision = model.Observe(current);
				Assert::IsFalse(decision.publish);
				Assert::IsTrue(decision.stableBounds.SameRectangleAndAxes(full));
			}

			current.classification = ActivePictureClassification::BAR_CROP_TRUSTED;
			current.bounds = narrow;
			current.axisEvidence.horizontal = {ActivePictureAxisState::UNKNOWN,
				ActivePictureAxisReason::BAR_PICTURE_CONTINUATION, true, true};
			Assert::IsFalse(model.WouldAdmitGeometryChange(current));
			current.frameNumber = frame++;
			Assert::IsFalse(model.Observe(current).publish);
			ActivePictureTransitionDecision queued;
			queued.publish = queued.stable = true;
			queued.stableBounds = full;
			queued.bounds = narrow;
			Assert::IsFalse(model.AdoptPublishedDecision(queued, current.classification,
				false, nullptr, &current.axisEvidence));

			current.axisEvidence.horizontal = {ActivePictureAxisState::TRUSTED_BARS,
				ActivePictureAxisReason::BAR_CONFIRMED, true, true};
			Assert::IsTrue(model.WouldAdmitGeometryChange(current));
			current.frameNumber = frame++;
			Assert::IsFalse(model.Observe(current).publish);
			current.frameNumber = frame++;
			const auto returned = model.Observe(current);
			Assert::IsTrue(returned.publish && returned.bounds.SameRectangleAndAxes(narrow));
		}

		TEST_METHOD(RememberedWindowboxCannotBypassCompositionHold)
		{
			const auto inset = LoggedWindowboxBounds();
			const auto anchor = LoggedScopeBounds();
			ActivePictureTransitionModel model;
			uint64_t frame = Establish(model, inset);
			Observe(model, anchor, frame++);
			Assert::IsTrue(Observe(model, anchor, frame++).publish);
			for (bool provisional : {false,true})
			{
				auto observed = inset;
				if (provisional) observed.trustedBarAxes = ActivePictureBounds::BarAxes::NONE;
				for (int n = 0; n < 600; ++n)
				{
					const auto held = Observe(model, observed, frame++, provisional
						? ActivePictureClassification::PROVISIONAL : ActivePictureClassification::BAR_CROP_TRUSTED);
					Assert::IsFalse(held.publish || held.knownTrustedGeometryReacquired);
					Assert::AreEqual(anchor.left, held.stableBounds.left);
					Assert::AreEqual(anchor.right, held.stableBounds.right);
				}
			}
		}

		TEST_METHOD(FailedReplayAllSidedInsetNeverReplacesTrustedMovieFrame)
		{
			const ActivePictureBounds anchor = {0,232,3840,1924,3840,2160,
				3840.0/1692.0,ActivePictureBounds::BarAxes::TOP_BOTTOM};
			ActivePictureTransitionModel model;
			Establish(model, anchor);
			for (uint64_t sequence = 2174; sequence <= 2270; ++sequence)
			{
				const int step = static_cast<int>(sequence - 2174);
				ActivePictureBounds inset = {
					192 - 4 * step / 96,
					440 + 28 * step / 96,
					3648 + 4 * step / 96,
					1720 - 28 * step / 96,
					3840,2160,0.0,ActivePictureBounds::BarAxes::BOTH};
				inset.aspectRatio = static_cast<double>(inset.right - inset.left) /
					(inset.bottom - inset.top);
				const auto held = Observe(model, inset, sequence,
					ActivePictureClassification::BAR_CROP_TRUSTED, 24.0);
				Assert::IsFalse(held.publish);
				Assert::AreEqual(anchor.left, held.stableBounds.left);
				Assert::AreEqual(anchor.top, held.stableBounds.top);
				Assert::AreEqual(anchor.bottom, held.stableBounds.bottom);
			}
			const ActivePictureBounds recovered = {0,208,3840,1952,3840,2160,
				3840.0/1744.0,ActivePictureBounds::BarAxes::TOP_BOTTOM};
			Assert::IsFalse(Observe(model, recovered, 2271,
				ActivePictureClassification::BAR_CROP_TRUSTED, 24.0).publish);
			const auto published = Observe(model, recovered, 2272,
				ActivePictureClassification::BAR_CROP_TRUSTED, 24.0);
			// This measured return differs by only 2.99% from the established
			// aspect. A failed inset must not make that small change publishable.
			Assert::IsFalse(published.publish);
			Assert::IsTrue(published.stableBounds.SameRectangleAndAxes(anchor));
			for (uint64_t frame=2273;frame<2333;++frame) {
				const auto held=Observe(model,recovered,frame,
					ActivePictureClassification::BAR_CROP_TRUSTED,24.0);
				Assert::IsFalse(held.publish);
				Assert::IsTrue(held.stableBounds.SameRectangleAndAxes(anchor));
			}
			// A subsequent independent, materially different format still uses
			// normal confirmation and adopts its measured rectangle exactly.
			const auto material=ImaxBounds();
			Assert::IsFalse(Observe(model,material,2333,
				ActivePictureClassification::BAR_CROP_TRUSTED,24.0).publish);
			const auto accepted=Observe(model,material,2334,
				ActivePictureClassification::BAR_CROP_TRUSTED,24.0);
			Assert::IsTrue(accepted.publish);
			Assert::IsTrue(accepted.bounds.SameRectangleAndAxes(material));
		}

		TEST_METHOD(AspectDeadbandPreservesMaterialImaxAndFullRasterTransitions)
		{
			ActivePictureTransitionModel model;
			uint64_t frame = Establish(model, ScopeBounds());
			const ActivePictureBounds imax = {0,69,3840,2091,3840,2160,
				3840.0/2022.0,ActivePictureBounds::BarAxes::TOP_BOTTOM};
			Observe(model, imax, frame++);
			Assert::IsTrue(Observe(model, imax, frame++).publish);
			const ActivePictureBounds full = {0,0,3840,2160,3840,2160,16.0/9.0,ActivePictureBounds::BarAxes::NONE};
			Observe(model, full, frame++, ActivePictureClassification::FULL_RASTER_TRUSTED);
			Assert::IsTrue(Observe(model, full, frame++, ActivePictureClassification::FULL_RASTER_TRUSTED).publish);
			Observe(model, ScopeBounds(), frame++);
			Assert::IsTrue(Observe(model, ScopeBounds(), frame++).publish);
		}

		TEST_METHOD(TwoTwentyAndOneFortyThreeCanTransitionInBothDirections)
		{
			const ActivePictureBounds scope = {0,207,3840,1953,3840,2160,
				3840.0/1746.0,ActivePictureBounds::BarAxes::TOP_BOTTOM};
			const ActivePictureBounds tall = {376,0,3464,2160,3840,2160,
				3088.0/2160.0,ActivePictureBounds::BarAxes::LEFT_RIGHT};
			ActivePictureTransitionModel model;
			uint64_t frame = Establish(model, scope);
			Assert::IsFalse(Observe(model, tall, frame++).publish);
			const auto toTall = Observe(model, tall, frame++);
			Assert::IsTrue(toTall.publish);
			Assert::AreEqual(tall.left, toTall.bounds.left);
			Assert::IsFalse(Observe(model, scope, frame++).publish);
			const auto toScope = Observe(model, scope, frame++);
			Assert::IsTrue(toScope.publish);
			Assert::AreEqual(scope.top, toScope.bounds.top);
		}

		TEST_METHOD(TwoThirtyFiveAndOneNinetyCanTransitionInBothDirections)
		{
			const ActivePictureBounds scope = {0,263,3840,1897,3840,2160,
				3840.0/1634.0,ActivePictureBounds::BarAxes::TOP_BOTTOM};
			const ActivePictureBounds imax = {0,69,3840,2091,3840,2160,
				3840.0/2022.0,ActivePictureBounds::BarAxes::TOP_BOTTOM};
			ActivePictureTransitionModel model;
			uint64_t frame = Establish(model, scope);
			Assert::IsFalse(Observe(model, imax, frame++).publish);
			const auto toImax = Observe(model, imax, frame++);
			Assert::IsTrue(toImax.publish);
			Assert::AreEqual(imax.top, toImax.bounds.top);
			Assert::IsFalse(Observe(model, scope, frame++).publish);
			const auto toScope = Observe(model, scope, frame++);
			Assert::IsTrue(toScope.publish);
			Assert::AreEqual(scope.top, toScope.bounds.top);
		}

		TEST_METHOD(TwoTwentyAndTwoThirtyFiveTransitionBothWaysAtFivePercent)
		{
			const ActivePictureBounds wide = {0,264,3840,1896,3840,2160,
				3840.0/1632.0,ActivePictureBounds::BarAxes::TOP_BOTTOM};
			const ActivePictureBounds normal = {0,208,3840,1952,3840,2160,
				3840.0/1744.0,ActivePictureBounds::BarAxes::TOP_BOTTOM};
			for (double rate : {23.976,24.0,25.0,50.0,59.94,60.0})
			{
				ActivePictureTransitionModel model;
				uint64_t frame = Establish(model, normal);
				const auto interval = ActivePictureTransitionModel::AnalysisIntervalFrames(rate);
				for (const auto& target : {wide,normal,wide,normal})
				{
					Assert::IsFalse(Observe(model,target,frame,ActivePictureClassification::BAR_CROP_TRUSTED,rate).publish);
					frame += interval;
					const auto accepted = Observe(model,target,frame,ActivePictureClassification::BAR_CROP_TRUSTED,rate);
					Assert::IsTrue(accepted.publish);
					Assert::AreEqual(target.top,accepted.bounds.top);
					Assert::AreEqual(target.bottom,accepted.bounds.bottom);
					frame += interval;
				}
			}
		}

		TEST_METHOD(MinorTrustedGeometryChangeStaysWithinTwoPercentDeadband)
		{
			ActivePictureTransitionModel model;
			uint64_t frame = Establish(model, ScopeBounds());
			ActivePictureBounds minor = ScopeBounds();
			// 21px per edge is below 2% of 2160 and the combined 42px
			// height change remains inside the aggregate axis allowance.
			minor.top += 21;
			minor.bottom -= 21;
			minor.aspectRatio = static_cast<double>(minor.right - minor.left) /
				(minor.bottom - minor.top);

			for (int count = 0; count < 24; ++count, ++frame)
			{
				const auto decision = Observe(model, minor, frame);
				Assert::IsFalse(decision.publish);
				Assert::IsTrue(decision.stable);
				Assert::AreEqual(264, decision.bounds.top);
				Assert::AreEqual(1896, decision.bounds.bottom);
			}
		}

		TEST_METHOD(TrustedGeometryBeyondAspectDeadbandStillTransitions)
		{
			ActivePictureTransitionModel model;
			uint64_t frame = Establish(model, ScopeBounds());
			ActivePictureBounds changed = ScopeBounds();
			// 84px per edge changes aspect by more than 10% and is therefore
			// allowed to take the normal two-observation transition path.
			changed.top += 84;
			changed.bottom -= 84;
			changed.aspectRatio =
				static_cast<double>(changed.right - changed.left) /
				(changed.bottom - changed.top);

			const auto probing = Observe(model, changed, frame++);
			Assert::IsFalse(probing.publish);
			Assert::IsTrue(probing.stable);
			const auto committed = Observe(model, changed, frame);
			Assert::IsTrue(committed.publish);
			Assert::IsTrue(committed.stable);
			Assert::AreEqual(348, committed.bounds.top);
			Assert::AreEqual(1812, committed.bounds.bottom);
		}

		TEST_METHOD(DeadbandCannotBeRaisedBeyondFivePercent)
		{
			ActivePictureTransitionModel model;
			model.SetStableGeometryDeadbandPercent(99.0);
			uint64_t frame = Establish(model, ScopeBounds());
			const auto probing = Observe(model, ImaxBounds(), frame++);
			Assert::IsFalse(probing.publish);
			const auto committed = Observe(model, ImaxBounds(), frame);
			Assert::IsTrue(committed.publish);
		}

		TEST_METHOD(SceneCandidateResetPreservesStableButCannotBridgeConfirmation)
		{
			ActivePictureTransitionModel model;
			uint64_t frame = Establish(model, ScopeBounds());
			ActivePictureBounds full = {
				0, 0, 3840, 2160, 3840, 2160, 16.0 / 9.0,
				ActivePictureBounds::BarAxes::NONE };

			const auto beforeCut = Observe(model, full, frame++,
				ActivePictureClassification::FULL_RASTER_TRUSTED);
			Assert::IsFalse(beforeCut.publish);
			model.ResetCandidateEvidence();
			const auto repeatedCutFrame = Observe(model, full, frame - 1,
				ActivePictureClassification::FULL_RASTER_TRUSTED);
			Assert::IsFalse(repeatedCutFrame.publish);
			Assert::AreEqual(0U, static_cast<unsigned int>(
				repeatedCutFrame.matchingCandidates));

			const auto firstAfterCut = Observe(model, full, frame++,
				ActivePictureClassification::FULL_RASTER_TRUSTED);
			Assert::IsFalse(firstAfterCut.publish);
			Assert::IsTrue(firstAfterCut.stable);
			Assert::AreEqual(ScopeBounds().top,
				firstAfterCut.stableBounds.top);
			const auto secondAfterCut = Observe(model, full, frame,
				ActivePictureClassification::FULL_RASTER_TRUSTED);
			Assert::IsTrue(secondAfterCut.publish);
			const auto repeatedPublication = Observe(model, full, frame,
				ActivePictureClassification::FULL_RASTER_TRUSTED);
			Assert::IsFalse(repeatedPublication.publish);
			Assert::IsTrue(repeatedPublication.stable);
		}

		TEST_METHOD(BootstrapResetCannotAcquireFromPausedFrameDuplicates)
		{
			ActivePictureTransitionModel model;
			const uint64_t pausedFrame = 5000;
			const auto blocked = Observe(model, ScopeBounds(), pausedFrame,
				ActivePictureClassification::PROVISIONAL);
			Assert::IsFalse(blocked.publish);

			model.ResetCandidateEvidence();
			const auto duplicate = Observe(model, ScopeBounds(), pausedFrame,
				ActivePictureClassification::BAR_CROP_TRUSTED);
			Assert::IsFalse(duplicate.publish);
			Assert::AreEqual(0U, static_cast<unsigned int>(
				duplicate.matchingCandidates));

			ActivePictureTransitionDecision acquired;
			for (uint8_t count = 0;
				count < ActivePictureTransitionModel::INITIAL_CONFIRMATIONS;
				++count)
			{
				acquired = Observe(model, ScopeBounds(),
					pausedFrame + 1 + count);
			}
			Assert::IsTrue(acquired.publish);
			Assert::IsTrue(acquired.stable);
		}
	};
}
