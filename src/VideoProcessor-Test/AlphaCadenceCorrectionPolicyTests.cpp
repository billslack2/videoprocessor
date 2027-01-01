#include "pch.h"
#include "CppUnitTest.h"

#include <vprenderer/AlphaCadenceCorrectionPolicy.h>

using namespace Microsoft::VisualStudio::CppUnitTestFramework;

namespace Tests
{
	TEST_CLASS(AlphaCadenceCorrectionPolicyTests)
	{
	public:
		static AlphaCadenceCorrectionInput Input(double captureRate)
		{
			AlphaCadenceCorrectionInput input;
			input.enabled = true;
			input.generation = 1;
			input.presentationEvidence = AlphaPresentationEvidence::Stable;
			input.captureRateHz = captureRate;
			input.displayRateHz = 60.0;
			input.desiredQueueDepth = 4;
			input.queueDepth = 5;
			input.presentationDebt = 1;
			return input;
		}

		static AlphaCadenceCorrectionDecision Advance(
			AlphaCadenceCorrectionPolicy& policy,
			AlphaCadenceCorrectionInput input,
			uint32_t frames)
		{
			AlphaCadenceCorrectionDecision decision;
			for (uint32_t frame = 0; frame < frames; ++frame)
				decision = policy.Evaluate(input);
			return decision;
		}

		static AlphaCadenceCorrectionDecision AdvanceUntilDue(
			AlphaCadenceCorrectionPolicy& policy,
			AlphaCadenceCorrectionInput input,
			uint32_t maximumFrames = 20000)
		{
			for (uint32_t frame = 0; frame < maximumFrames; ++frame)
			{
				const auto decision = policy.Evaluate(input);
				if (decision.due)
					return decision;
			}
			Assert::Fail(L"Cadence correction did not become due");
			return {};
		}

		static int Reason(AlphaCadenceBlockReason reason)
		{
			return static_cast<int>(reason);
		}

		TEST_METHOD(InvalidPresentationEvidenceAlwaysFailsClosed)
		{
			AlphaCadenceCorrectionPolicy policy;
			AlphaCadenceCorrectionInput input = Input(60.012);
			input.presentationEvidence = AlphaPresentationEvidence::Disjoint;
			input.safeSceneBoundary = true;
			input.sceneEventId = 1;

			const auto decision = Advance(policy, input, 10000);
			Assert::AreEqual(static_cast<int>(AlphaCadenceAction::None),
				static_cast<int>(decision.action));
			Assert::IsFalse(decision.planned);
			Assert::AreEqual(
				Reason(AlphaCadenceBlockReason::PresentationEvidenceUnavailable),
				Reason(decision.blockReason));
		}

		TEST_METHOD(IncompatibleRatesCannotPlanOrAct)
		{
			AlphaCadenceCorrectionPolicy policy;
			AlphaCadenceCorrectionInput input = Input(61.0);
			input.safeSceneBoundary = true;
			input.sceneEventId = 1;

			const auto decision = Advance(policy, input, 10000);
			Assert::IsFalse(decision.ratesCompatible);
			Assert::AreEqual(static_cast<int>(AlphaCadenceAction::None),
				static_cast<int>(decision.action));
		}

		TEST_METHOD(Capture23976To60HzMonitorNeverBecomesPpmOrQueueCorrection)
		{
			AlphaCadenceCorrectionPolicy policy;
			AlphaCadenceCorrectionInput input = Input(24000.0 / 1001.0);
			input.safeSceneBoundary = true;
			input.sceneEventId = 1;
			input.queueDepth = 8;
			input.desiredQueueDepth = 8;

			const auto decision = Advance(policy, input, 10000);
			Assert::IsFalse(decision.ratesCompatible);
			Assert::IsFalse(decision.predictionValid);
			Assert::IsFalse(decision.planned);
			Assert::AreEqual(static_cast<int>(AlphaCadenceAction::None),
				static_cast<int>(decision.action));
			Assert::AreEqual(Reason(AlphaCadenceBlockReason::RateMismatchTooLarge),
				Reason(decision.blockReason));
		}

		TEST_METHOD(PublishesLongRangePredictionBeforePlanningWindow)
		{
			AlphaCadenceCorrectionPolicy policy;
			const auto decision = Advance(policy, Input(60.012), 601);

			Assert::IsTrue(decision.predictionValid);
			Assert::IsFalse(decision.planned);
			Assert::AreEqual(
				static_cast<int>(AlphaCadenceTimingStatus::Forecasting),
				static_cast<int>(decision.timingStatus));
			Assert::AreEqual(static_cast<int>(AlphaCadenceAction::Drop),
				static_cast<int>(decision.predictedAction));
			Assert::IsTrue(decision.secondsUntilCorrection > 70.0);
			Assert::IsTrue(decision.secondsUntilCorrection < 80.0);
			Assert::IsTrue(decision.secondsUntilPlan > 50.0);
			Assert::IsTrue(decision.secondsUntilPlan < 60.0);
			Assert::IsTrue(decision.secondsUntilPlan <
				decision.secondsUntilCorrection);
		}

		TEST_METHOD(ReportsMatchedWhenStableRatesNeedNoCorrection)
		{
			AlphaCadenceCorrectionPolicy policy;
			const auto decision = Advance(policy, Input(60.0), 601);

			Assert::IsTrue(decision.ratesCompatible);
			Assert::IsFalse(decision.predictionValid);
			Assert::AreEqual(
				static_cast<int>(AlphaCadenceTimingStatus::Matched),
				static_cast<int>(decision.timingStatus));
		}

		TEST_METHOD(NearZeroNoiseCannotReversePredictionDirection)
		{
			AlphaCadenceCorrectionPolicy policy;
			AlphaCadenceCorrectionInput input = Input(60.0 * (1.0 + 5e-6));
			auto decision = Advance(policy, input, 601);
			Assert::AreEqual(static_cast<int>(AlphaCadenceAction::Drop),
				static_cast<int>(decision.predictedAction));

			for (uint32_t frame = 0; frame < 1200; ++frame)
			{
				const double ppm = frame % 2 == 0 ? -20.0 : 20.0;
				input.captureRateHz = 60.0 * (1.0 + ppm / 1000000.0);
				decision = policy.Evaluate(input);
				Assert::IsFalse(
					decision.predictedAction == AlphaCadenceAction::Repeat);
			}
		}

		TEST_METHOD(DropRequiresPhaseQueueDebtAndSceneAgreement)
		{
			AlphaCadenceCorrectionPolicy policy;
			AlphaCadenceCorrectionInput input = Input(60.012);
			Advance(policy, input, 5120);
			input.safeSceneBoundary = true;
			input.sceneEventId = 7;
			const auto decision = policy.Evaluate(input);

			Assert::AreEqual(static_cast<int>(AlphaCadenceAction::Drop),
				static_cast<int>(decision.action));
			Assert::AreEqual(static_cast<uint64_t>(7), decision.sceneEventId);
			Assert::IsTrue(decision.verificationPending);
		}

		TEST_METHOD(RepeatRequiresLowQueueAndNoPresentationDebt)
		{
			AlphaCadenceCorrectionPolicy policy;
			AlphaCadenceCorrectionInput input = Input(59.988);
			input.queueDepth = 3;
			input.presentationDebt = 0;
			Advance(policy, input, 5120);
			input.safeSceneBoundary = true;
			input.sceneEventId = 9;
			const auto decision = policy.Evaluate(input);

			Assert::AreEqual(static_cast<int>(AlphaCadenceAction::Repeat),
				static_cast<int>(decision.action));
		}

		TEST_METHOD(QueueDirectionDisagreementBlocksAction)
		{
			AlphaCadenceCorrectionPolicy policy;
			AlphaCadenceCorrectionInput input = Input(60.012);
			input.queueDepth = 3;
			Advance(policy, input, 5200);
			input.safeSceneBoundary = true;
			input.sceneEventId = 3;

			const auto decision = policy.Evaluate(input);
			Assert::AreEqual(static_cast<int>(AlphaCadenceAction::None),
				static_cast<int>(decision.action));
			Assert::AreEqual(
				Reason(AlphaCadenceBlockReason::DropQueueNotAboveDesired),
				Reason(decision.blockReason));
		}

		TEST_METHOD(DueForecastPublishesSignedOverdueTime)
		{
			AlphaCadenceCorrectionPolicy policy;
			AlphaCadenceCorrectionInput input = Input(59.988);
			input.queueDepth = input.desiredQueueDepth;
			input.presentationDebt = 0;

			const auto due = AdvanceUntilDue(policy, input);
			Assert::IsTrue(due.predictionValid);
			Assert::IsTrue(due.due);
			Assert::IsTrue(due.secondsUntilCorrection <= 0.0);
			Assert::AreEqual(
				Reason(AlphaCadenceBlockReason::RepeatQueueNotBelowDesired),
				Reason(due.blockReason));

			const auto overdue = Advance(policy, input, 60);
			Assert::IsTrue(overdue.due);
			Assert::IsTrue(overdue.secondsUntilCorrection < 0.0);
		}

		TEST_METHOD(DueRepeatDistinguishesQueueAndDebtBlockers)
		{
			AlphaCadenceCorrectionPolicy queuePolicy;
			AlphaCadenceCorrectionInput queueInput = Input(59.988);
			queueInput.queueDepth = queueInput.desiredQueueDepth;
			queueInput.presentationDebt = 0;
			const auto queueBlocked =
				AdvanceUntilDue(queuePolicy, queueInput);
			Assert::AreEqual(
				Reason(AlphaCadenceBlockReason::RepeatQueueNotBelowDesired),
				Reason(queueBlocked.blockReason));

			AlphaCadenceCorrectionPolicy debtPolicy;
			AlphaCadenceCorrectionInput debtInput = Input(59.988);
			debtInput.queueDepth = debtInput.desiredQueueDepth - 1;
			debtInput.presentationDebt = 1;
			const auto debtBlocked = AdvanceUntilDue(debtPolicy, debtInput);
			Assert::AreEqual(
				Reason(AlphaCadenceBlockReason::RepeatPresentationDebtPresent),
				Reason(debtBlocked.blockReason));
			Assert::AreEqual(
				debtInput.queueDepth,
				debtBlocked.diagnostic.queueDepth);
			Assert::AreEqual(
				debtInput.desiredQueueDepth,
				debtBlocked.diagnostic.desiredQueueDepth);
			Assert::AreEqual(
				debtInput.presentationDebt,
				debtBlocked.diagnostic.presentationDebt);
			Assert::IsTrue(
				debtBlocked.diagnostic.fallbackMature);
			Assert::IsTrue(
				debtBlocked.diagnostic.fallbackEligible);
		}

		TEST_METHOD(DueDropDistinguishesQueueDebtAndFallbackAgeBlockers)
		{
			AlphaCadenceCorrectionPolicy queuePolicy;
			AlphaCadenceCorrectionInput queueInput = Input(60.012);
			queueInput.queueDepth = queueInput.desiredQueueDepth - 1;
			const auto queueBlocked =
				AdvanceUntilDue(queuePolicy, queueInput);
			Assert::AreEqual(
				Reason(AlphaCadenceBlockReason::DropQueueNotAboveDesired),
				Reason(queueBlocked.blockReason));

			AlphaCadenceCorrectionPolicy debtPolicy;
			AlphaCadenceCorrectionInput debtInput = Input(60.012);
			debtInput.presentationDebt = 0;
			const auto debtBlocked = AdvanceUntilDue(debtPolicy, debtInput);
			Assert::AreEqual(
				Reason(AlphaCadenceBlockReason::DropPresentationDebtMissing),
				Reason(debtBlocked.blockReason));

			AlphaCadenceCorrectionPolicy fallbackPolicy;
			AlphaCadenceCorrectionInput fallbackInput = Input(60.012);
			fallbackInput.oldestQueuedAgeMs = 0.0;
			const auto fallbackBlocked =
				AdvanceUntilDue(fallbackPolicy, fallbackInput);
			Assert::AreEqual(
				Reason(AlphaCadenceBlockReason::DropFallbackQueueTooYoung),
				Reason(fallbackBlocked.blockReason));
		}

		TEST_METHOD(DueRepeatUsesBoundedNoSceneFallback)
		{
			AlphaCadenceCorrectionPolicy policy;
			AlphaCadenceCorrectionInput input = Input(59.988);
			input.queueDepth = input.desiredQueueDepth - 1;
			input.presentationDebt = 0;

			const auto decision = AdvanceUntilDue(policy, input);
			Assert::AreEqual(static_cast<int>(AlphaCadenceAction::Repeat),
				static_cast<int>(decision.action));
			Assert::IsTrue(decision.deadlineFallback);
			Assert::AreEqual(Reason(AlphaCadenceBlockReason::None),
				Reason(decision.blockReason));
		}

		TEST_METHOD(GenerationReplacementClearsPendingAction)
		{
			AlphaCadenceCorrectionPolicy policy;
			AlphaCadenceCorrectionInput input = Input(60.012);
			Advance(policy, input, 5120);
			input.safeSceneBoundary = true;
			input.sceneEventId = 1;
			Assert::AreEqual(static_cast<int>(AlphaCadenceAction::Drop),
				static_cast<int>(policy.Evaluate(input).action));

			input.generation = 2;
			const auto decision = policy.Evaluate(input);
			Assert::IsFalse(decision.verificationPending);
			Assert::AreEqual(0.0, decision.phaseFrames);
		}

		TEST_METHOD(VerificationRequiresDebtToChangeByExactlyOne)
		{
			AlphaCadenceCorrectionPolicy policy;
			AlphaCadenceCorrectionInput input = Input(60.012);
			Advance(policy, input, 5120);
			input.safeSceneBoundary = true;
			input.sceneEventId = 1;
			input.lastPresentId = 10;
			Assert::AreEqual(static_cast<int>(AlphaCadenceAction::Drop),
				static_cast<int>(policy.Evaluate(input).action));

			input.safeSceneBoundary = false;
			input.lastPresentId = 11;
			input.presentationDebt = 1;
			const auto ambiguous = policy.Evaluate(input);
			Assert::IsTrue(ambiguous.verificationCompleted);
			Assert::AreEqual(
				static_cast<int>(AlphaCadenceAction::Drop),
				static_cast<int>(ambiguous.verificationAction));
			Assert::IsFalse(ambiguous.lastVerificationSucceeded);
			Assert::AreEqual(static_cast<int>(AlphaCadenceAction::None),
				static_cast<int>(ambiguous.action));
		}

		TEST_METHOD(OneSurplusSourceDropsAtFreshScene)
		{
			AlphaCadenceCorrectionPolicy policy;
			AlphaCadenceCorrectionInput input = Input(60.012);
			input.queueDepth = input.desiredQueueDepth;
			input.presentationDebt = 1;
			const auto due = AdvanceUntilDue(policy, input);
			Assert::AreNotEqual(
				Reason(AlphaCadenceBlockReason::DropQueueNotAboveDesired),
				Reason(due.blockReason));

			input.safeSceneBoundary = true;
			input.sceneEventId = 5;
			const auto decision = policy.Evaluate(input);
			Assert::AreEqual(static_cast<int>(AlphaCadenceAction::Drop),
				static_cast<int>(decision.action));
			Assert::AreEqual(static_cast<uint64_t>(5), decision.sceneEventId);
		}

		TEST_METHOD(HeldSurplusBringsSlowForecastDue)
		{
			AlphaCadenceCorrectionPolicy policy;
			AlphaCadenceCorrectionInput input = Input(60.0 * (1.0 + 14.6e-6));
			input.queueDepth = input.desiredQueueDepth;

			const auto due = AdvanceUntilDue(policy, input, 720);
			Assert::AreEqual(static_cast<int>(AlphaCadenceAction::Drop),
				static_cast<int>(due.predictedAction));
			Assert::IsTrue(due.phaseFrames >= 1.0);
		}

		TEST_METHOD(RestingQueueAtZeroPpmNeverBecomesDue)
		{
			AlphaCadenceCorrectionPolicy policy;
			AlphaCadenceCorrectionInput input = Input(60.0);
			input.queueDepth = input.desiredQueueDepth - 1;
			input.safeSceneBoundary = true;

			for (uint32_t frame = 0; frame < 10000; ++frame)
			{
				input.sceneEventId = frame + 1;
				const auto decision = policy.Evaluate(input);
				Assert::IsFalse(decision.due);
				Assert::AreEqual(static_cast<int>(AlphaCadenceAction::None),
					static_cast<int>(decision.action));
			}
		}

		TEST_METHOD(SurplusLeftAfterResetBecomesDueAgain)
		{
			AlphaCadenceCorrectionPolicy policy;
			AlphaCadenceCorrectionInput input = Input(60.0 * (1.0 + 14.6e-6));
			input.queueDepth = input.desiredQueueDepth;
			AdvanceUntilDue(policy, input, 720);
			input.safeSceneBoundary = true;
			input.sceneEventId = 1;
			Assert::AreEqual(static_cast<int>(AlphaCadenceAction::Drop),
				static_cast<int>(policy.Evaluate(input).action));

			input.generation = 2;
			input.safeSceneBoundary = false;
			input.sceneEventId = 0;
			const auto due = AdvanceUntilDue(policy, input, 120 + 600 + 120);
			Assert::AreEqual(
				Reason(AlphaCadenceBlockReason::DropFallbackQueueTooYoung),
				Reason(due.blockReason));

			input.safeSceneBoundary = true;
			input.sceneEventId = 2;
			Assert::AreEqual(static_cast<int>(AlphaCadenceAction::Drop),
				static_cast<int>(policy.Evaluate(input).action));
		}

		TEST_METHOD(IncompatibleRatesDiscardSurplusConfirmation)
		{
			AlphaCadenceCorrectionPolicy policy;
			AlphaCadenceCorrectionInput input =
				Input(60.0 * (1.0 + 14.6e-6));
			input.queueDepth = input.desiredQueueDepth;
			Advance(policy, input, 718); // 600 rate samples, then 118 surplus samples.

			// A valid but grossly incompatible mode invalidates the partial
			// surplus confirmation immediately, without using the invalid-rate
			// input gate that also resets the rate filter.
			input.captureRateHz = 240.0;
			const auto incompatible = policy.Evaluate(input);
			Assert::IsFalse(incompatible.ratesCompatible);
			Assert::AreEqual(
				Reason(AlphaCadenceBlockReason::RateMismatchTooLarge),
				Reason(incompatible.blockReason));

			input.captureRateHz = 60.0 * (1.0 + 14.6e-6);
			input.safeSceneBoundary = false;
			input.sceneEventId = 0;
			bool recovered = false;
			for (uint32_t frame = 0; frame < 5000; ++frame)
			{
				const auto decision = policy.Evaluate(input);
				if (decision.ratesCompatible)
				{
					recovered = true;
					break;
				}
			}
			Assert::IsTrue(recovered,
				L"Compatible cadence rates did not recover after the mode change");

			// The first compatible evaluation counted as stable sample one.
			// Complete the 120-sample stabilization, then present a fresh cut
			// while the queue still has exactly one surplus source.
			Advance(policy, input, 119);
			input.safeSceneBoundary = true;
			input.sceneEventId = 7;
			const auto recoveredCut = policy.Evaluate(input);
			Assert::AreEqual(static_cast<int>(AlphaCadenceAction::None),
				static_cast<int>(recoveredCut.action));
			Assert::IsFalse(recoveredCut.due);
			Assert::IsTrue(recoveredCut.phaseFrames < 1.0);
		}

		TEST_METHOD(UnavailableEvidenceDiscardsSurplusConfirmation)
		{
			AlphaCadenceCorrectionPolicy policy;
			AlphaCadenceCorrectionInput input =
				Input(60.0 * (1.0 + 14.6e-6));
			input.queueDepth = input.desiredQueueDepth;
			Advance(policy, input, 718); // 600 rate samples, then 118 surplus samples.

			input.presentationEvidence = AlphaPresentationEvidence::Unavailable;
			const auto unavailable = policy.Evaluate(input);
			Assert::AreEqual(
				Reason(AlphaCadenceBlockReason::PresentationEvidenceUnavailable),
				Reason(unavailable.blockReason));

			input.presentationEvidence = AlphaPresentationEvidence::Stable;
			input.safeSceneBoundary = true;
			input.sceneEventId = 8;
			for (uint32_t frame = 0; frame < 600; ++frame)
			{
				const auto decision = policy.Evaluate(input);
				if (frame == 599)
				{
					Assert::IsTrue(decision.ratesCompatible);
					Assert::AreEqual(static_cast<int>(AlphaCadenceAction::None),
						static_cast<int>(decision.action));
					Assert::IsFalse(decision.due);
					Assert::IsTrue(decision.phaseFrames < 1.0);
				}
			}
		}

		TEST_METHOD(QueueSurplusConfirmationRestartsAfterQueueDip)
		{
			AlphaCadenceCorrectionPolicy policy;
			AlphaCadenceCorrectionInput input =
				Input(60.0 * (1.0 + 14.6e-6));
			input.queueDepth = input.desiredQueueDepth;
			Advance(policy, input, 718); // 600 rate samples, then 118 surplus samples.

			input.queueDepth = input.desiredQueueDepth - 1;
			input.safeSceneBoundary = true;
			input.sceneEventId = 1;
			const auto atRest = policy.Evaluate(input);
			Assert::AreEqual(static_cast<int>(AlphaCadenceAction::None),
				static_cast<int>(atRest.action));
			Assert::IsFalse(atRest.due);

			input.queueDepth = input.desiredQueueDepth;
			input.sceneEventId = 2;
			const auto firstNewSurplus = policy.Evaluate(input);
			Assert::AreEqual(static_cast<int>(AlphaCadenceAction::None),
				static_cast<int>(firstNewSurplus.action));
			Assert::IsFalse(firstNewSurplus.due);
			Assert::IsTrue(firstNewSurplus.phaseFrames < 1.0);
		}

		TEST_METHOD(CooldownAndFreshSceneGateTheNextCorrection)
		{
			AlphaCadenceCorrectionPolicy policy;
			AlphaCadenceCorrectionInput input = Input(60.009);
			input.queueDepth = input.desiredQueueDepth - 1;
			input.presentationDebt = 1;

			const auto due = AdvanceUntilDue(policy, input);
			Assert::IsTrue(due.due);
			input.queueDepth = input.desiredQueueDepth;
			input.safeSceneBoundary = true;
			input.sceneEventId = 7;
			const auto firstDrop = policy.Evaluate(input);
			Assert::AreEqual(static_cast<int>(AlphaCadenceAction::Drop),
				static_cast<int>(firstDrop.action));

			// Reflect one new present with the expected one-unit debt reduction.
			input.queueDepth = input.desiredQueueDepth - 1;
			input.safeSceneBoundary = false;
			input.lastPresentId = 1;
			input.presentationDebt = 0;
			const auto verified = policy.Evaluate(input);
			Assert::IsTrue(verified.verificationCompleted);
			Assert::IsTrue(verified.lastVerificationSucceeded);
			Assert::AreEqual(
				Reason(AlphaCadenceBlockReason::Cooldown),
				Reason(verified.blockReason));
			Assert::AreEqual(static_cast<int>(AlphaCadenceAction::None),
				static_cast<int>(verified.action));
			for (uint32_t frame = 0; frame < 119; ++frame)
			{
				const auto cooldown = policy.Evaluate(input);
				Assert::AreEqual(
					Reason(AlphaCadenceBlockReason::Cooldown),
					Reason(cooldown.blockReason));
				Assert::AreEqual(static_cast<int>(AlphaCadenceAction::None),
					static_cast<int>(cooldown.action));
			}

			input.presentationDebt = 1;
			// Let real phase drift reach the next due point at a resting queue.
			const auto nextDue = AdvanceUntilDue(policy, input);
			Assert::AreEqual(
				Reason(AlphaCadenceBlockReason::DropQueueNotAboveDesired),
				Reason(nextDue.blockReason));
			input.queueDepth = input.desiredQueueDepth;
			input.safeSceneBoundary = true;
			input.sceneEventId = 7;
			const auto repeatedScene = policy.Evaluate(input);
			Assert::AreEqual(static_cast<int>(AlphaCadenceAction::None),
				static_cast<int>(repeatedScene.action));
			Assert::AreEqual(
				Reason(AlphaCadenceBlockReason::DropFallbackQueueTooYoung),
				Reason(repeatedScene.blockReason));

			input.sceneEventId = 8;
			const auto freshScene = policy.Evaluate(input);
			Assert::AreEqual(static_cast<int>(AlphaCadenceAction::Drop),
				static_cast<int>(freshScene.action));
		}
	};
}

#include <vprenderer/StartupFlipRecovery.h>
#include <vprenderer/SceneCutCorrection.h>
#include <algorithm>
#include <limits>
namespace Tests {
TEST_CLASS(SceneCutCorrectionTests)
{
    struct Feed {
        SceneCutCorrection policy;
        SceneCutCorrection::Sample s{};
        SceneCutCorrection::Context ctx{7,1,4,123,4000000,true,true};
        AlphaCadenceCorrectionInput i{};
        int64_t frameTicks = 16683;
        void SetRate(double hz) {
            i.displayRateHz = i.captureRateHz = hz;
            frameTicks = std::llround(s.frequency / hz);
            s.frame.leadMs = 2.75 * 1000.0 / hz;
        }
        bool Recheck() {
            return policy.Recheck(s, ctx.now, i.captureRateHz, i.displayRateHz);
        }
        Feed() {
            s.frequency=1000000;
            s.counts.cutoff=1; s.counts.displayed=300; s.counts.intervals=299; s.counts.fresh=true;
            s.frame.generation=7; s.frame.chain=123; s.frame.epoch=1; s.frame.revision=1;
            s.frame.mode=3; s.frame.viewport=4; s.frame.leadMs=44;
            i.enabled=true; i.generation=7; i.detectorGeneration=1; i.presentationGeneration=1;
            i.presentationEvidence=AlphaPresentationEvidence::Stable;
            i.queueDepth=i.desiredQueueDepth=4;
            i.displayRateHz=59.94098; i.captureRateHz=59.94108;
            i.sourceSequence=500;
        }
        void Forecast(double phase) {
            s.frame.progress.tracked=s.frame.progress.paired=true;
            s.window={10000,0,ctx.now-200000,116,phase};
        }
        AlphaCadenceCorrectionDecision Step(double ms,bool cut=false,bool sample=true) {
            ++i.sourceSequence; ++i.lastPresentId;
            ctx.now+=frameTicks;
            if(sample) {
                s.frame.source=i.sourceSequence-6; s.frame.screen=ctx.now-60000;
                if (ctx.motionFrames) s.frame.swapEnd=s.frame.screen-std::llround(s.frame.leadMs*1000);
                if (s.window.id) s.window.screen=s.frame.screen;
                s.frame.totalMs=ms;
                ++s.counts.displayed;
                ++s.counts.intervals;
            }
            i.safeSceneBoundary=cut;
            if(cut) ++i.sceneEventId;
            return policy.Evaluate(i,s,ctx);
        }
        void Hold(int n,double ms,bool cut=false) {
            for(int j=0;j<n;++j) Assert::IsTrue(Step(ms,cut).action==AlphaCadenceAction::None);
        }
        void Motion(unsigned frames=2) {
            ctx.motionFrames=frames;
            ctx.monitor=9; ctx.format=17;
            i.desiredQueueDepth=6;
            i.queueDepth=5;
            i.oldestQueuedAgeMs=67;
            s.frame.leadMs=25;
            s.frame.progress.tracked=s.frame.progress.paired=true;
        }
        void Learn() {
            Hold(20,116);
            Assert::IsTrue(std::abs(policy.Baseline()-116)<0.001);
        }
    };
public:
    TEST_METHOD(MatchedMotionLearnsDisplayedTotalOnceAndReacquiresAfterSwitch)
    {
        Feed f;
        f.Learn();
        f.Motion();
        f.Hold(12,116,true); // old reports in flight
        Assert::AreEqual(0.,f.policy.Baseline());
        f.Hold(155,152,true);
        Assert::AreEqual(152.,f.policy.Baseline(),0.001);
        const auto d=f.Step(152,true);
        Assert::IsTrue(d.ratesCompatible && !d.due && d.phaseFrames==0.);
        int64_t cutoff=0;
        Assert::AreEqual(152.,f.policy.ReferenceForDisplay(7,1,1,4,123,9,f.i.displayRateHz,cutoff),0.001);
        f.Motion(3);
        f.Hold(8,152,true);
        Assert::AreEqual(0.,f.policy.Baseline());
        f.Hold(150,168.7,true);
        Assert::AreEqual(168.7,f.policy.Baseline(),0.001);
        f.ctx.motionFrames=0;
        f.i.queueDepth=f.i.desiredQueueDepth;
        f.Hold(15,119);
        Assert::AreEqual(119.,f.policy.Baseline(),0.001);
    }
    TEST_METHOD(MatchedMotionNeedsIndependentPairedEvidenceAndRealExcessAtStartup)
    {
        for (int preferred : {0,119,169}) {
            Feed f;
            f.Motion();
            f.ctx.expectedMs=preferred;
            f.s.frame.progress.tracked=false;
            f.Hold(155,152,true);
            f.s.frame.progress.tracked=true;
            f.s.frame.mode=4;
            f.Hold(155,152,true);
            Assert::AreEqual(0.,f.policy.Baseline());
            f.s.frame.mode=3;
            f.i.queueDepth=6;
            f.Hold(330,169,true); // queue age still too young
            Assert::AreEqual(0.,f.policy.Baseline());
            f.i.oldestQueuedAgeMs=84;
            f.Hold(130,169);
            Assert::AreEqual(169.-(preferred==169 ? 0. : 1000./f.i.displayRateHz),f.policy.Baseline(),0.001);
        }
    }
    TEST_METHOD(MatchedMotionSeparatesExtraPresentFromTheIntentionalTwoFrameDelay)
    {
        for (bool recovered : {false,true}) {
            Feed f;
            f.Motion();
            f.s.frame.leadMs=44.591;
            // Settled Native 60 Ultra measurements, normal post-dequeue stock.
            f.Hold(255,170.528);
            Assert::AreEqual(170.528-1000./f.i.displayRateHz,f.policy.Baseline(),0.001);
            f.Hold(4,170.528);
            f.Step(170.528,true);
            f.Hold(1,170.528);
            Assert::IsTrue(f.Step(170.528).action==AlphaCadenceAction::Drop);
            if (recovered) f.s.frame.leadMs=26.745;
            Assert::AreEqual(!recovered,f.Recheck());
        }
        Feed normal;
        normal.Motion();
        normal.s.frame.leadMs=26.745;
        normal.Hold(155,152.385);
        Assert::AreEqual(152.385,normal.policy.Baseline(),0.001);
        normal.Hold(4,170.528);
        normal.Step(170.528,true);
        normal.Hold(1,170.528);
        Assert::IsTrue(normal.Step(170.528).blockReason==AlphaCadenceBlockReason::DropPresentationDebtMissing);
    }
    TEST_METHOD(MatchedMotionUsesExactCutPacketAndVerifiesDisplayedStepInBothDirections)
    {
        for (unsigned frames : {2U,3U}) for(int sign : {-1,1}) {
            Feed f;
            f.Motion(frames);
            const double period=1000./f.i.displayRateHz;
            const double base=119.+frames*period;
            f.Hold(155,base);
            const auto action=sign>0 ? AlphaCadenceAction::Drop : AlphaCadenceAction::Repeat;
            if (sign>0) f.i.queueDepth=6;
            const auto age=base+sign*period;
            f.Hold(4,age);
            f.ctx.eventFramesBack=1;
            auto detected=f.Step(age,true);
            Assert::IsTrue(detected.due && !detected.diagnostic.sceneEventFresh &&
                detected.action==AlphaCadenceAction::None);
            const auto cut=f.i.sourceSequence-1;
            f.ctx.eventFramesBack=0;
            f.Hold(frames-2,age);
            const auto decision=f.Step(age);
            Assert::IsTrue(decision.action==action && decision.diagnostic.sceneEventFresh &&
                decision.diagnostic.sourceSequence==cut && f.Recheck());
            Assert::AreEqual(cut,f.policy.Adjustment().source);
            f.i.queueDepth=5;
            f.Hold(6-frames,age);
            auto& p=f.s.frame.progress;
            p.serial=1; p.screen=f.s.frame.screen+f.frameTicks; p.refreshes=1;
            p.plannedRepeat=sign<0;
            p.priorSource=sign>0 ? cut-1 : cut;
            p.source=sign>0 ? cut+1 : cut;
            const auto checked=f.Step(base);
            Assert::IsTrue(checked.verificationCompleted && checked.lastVerificationSucceeded);
        }
    }
    TEST_METHOD(MatchedMotionCannotSpendMissedOrStaleCuts)
    {
        Feed f;
        f.Motion();
        f.Hold(155,152);
        f.i.queueDepth=6;
        f.Hold(4,169);
        f.Step(169,true);
        f.Hold(1,169);
        f.ctx.dropPrepared=false;
        Assert::IsTrue(f.Step(169).blockReason==AlphaCadenceBlockReason::SceneUploadMissed);
        f.ctx.dropPrepared=true;
        f.Hold(4,169);
        f.Step(169,true);
        ++f.ctx.revision;
        f.Hold(4,169);
        Assert::AreEqual(0.,f.policy.Baseline());
        f.i.captureRateHz=24.;
        Assert::IsFalse(f.Step(169,true).ratesCompatible);
    }
    TEST_METHOD(PhaseWindowRequiresThreeFreshMeasurementsAndOneNewCutInBothDirections)
    {
        for (const double hz : {59.95055,24000.0/1001}) for(int sign : {-1,1}) {
            Feed f;
            f.SetRate(hz);
            f.Learn();
            const double period=1000/hz;
            const double age=116+sign*0.56*period;
            const auto action=sign>0 ? AlphaCadenceAction::Drop : AlphaCadenceAction::Repeat;
            f.Forecast(sign*0.56);
            Assert::IsTrue(f.Step(age,true).action==AlphaCadenceAction::None);
            Assert::IsTrue(f.Step(age,true,false).action==AlphaCadenceAction::None);
            Assert::IsTrue(f.Step(age,true).action==AlphaCadenceAction::None);
            Assert::IsTrue(f.Step(age).due);
            const auto decision=f.Step(age,true);
            Assert::IsTrue(decision.action==action && f.Recheck());
            // No second action while the first one is still travelling.
            const auto requested=f.i.sourceSequence;
            f.s.window={};
            f.Hold(6,age,true);
            auto& p=f.s.frame.progress;
            p.serial=1; p.screen=f.s.frame.screen+f.frameTicks; p.refreshes=1;
            p.plannedRepeat=sign<0;
            p.priorSource=sign>0 ? requested-1 : requested;
            p.source=sign>0 ? requested+1 : requested;
            Assert::IsTrue(f.Step(age-sign*period,true).lastVerificationSucceeded);
            f.Hold(340,age-sign*period,true);
            Assert::IsTrue(f.policy.Baseline()==116);
        }
    }
    TEST_METHOD(PhaseWindowPreparesButDoesNotSpendTheHalfFrameOrAnUnreadyCut)
    {
        for(int sign : {-1,1}) {
            Feed f;
            f.Learn();
            const double period=1000/f.i.displayRateHz;
            f.Forecast(sign*0.52);
            f.s.window.entry=f.ctx.now+600000;
            f.Hold(4,116+sign*0.52*period,true);
            Assert::IsTrue(f.policy.PreparingDrop()==(sign>0));
            f.s.window.entry=f.ctx.now-100000;
            f.s.window.projectedFrames=sign*0.53;
            f.Hold(6,116+sign*0.52*period,true); // forecast alone is insufficient
            f.s.window.projectedFrames=sign*0.56;
            const double age=116+sign*0.56*period;
            f.Hold(3,age);
            f.ctx.dropPrepared=f.ctx.repeatPrepared=false;
            const auto missed=f.Step(age,true);
            Assert::IsTrue(missed.action==AlphaCadenceAction::None &&
                missed.blockReason==AlphaCadenceBlockReason::SceneUploadMissed);
            f.ctx.dropPrepared=f.ctx.repeatPrepared=true;
            f.ctx.spaceForRepeat=false;
            f.s.frame.leadMs=period;
            f.Hold(2,age,true);
            f.ctx.spaceForRepeat=true;
            f.s.frame.leadMs=2*period;
            f.Hold(2,age);
            Assert::IsTrue(static_cast<int>(f.Step(age,true).action)==-sign && f.Recheck());
        }
    }
    TEST_METHOD(PhaseWindowFallsBackAtOrdinaryThresholdWithoutReusingVotes)
    {
        for(int fault=0;fault<8;++fault) {
            Feed f;
            f.Learn();
            const double period=1000/f.i.displayRateHz;
            const double age=116-0.57*period;
            f.Forecast(-0.57);
            f.Hold(2,age);
            if(fault==0) f.s.window={};
            if(fault==1) f.s.window.targetMs+=0.1;
            if(fault==2) f.s.window.projectedFrames=0.57;
            if(fault==3) f.s.window.projectedFrames=-0.60;
            if(fault==4) f.s.window.entry=f.ctx.now+1000000;
            if(fault==5) f.ctx.startupActive=true;
            if(fault==6) f.s.frame.progress.paired=false;
            if(fault==7) ++f.s.window.id;
            Assert::IsTrue(f.Step(age,true).action==AlphaCadenceAction::None);
            f.s.frame.progress.paired=true;
            f.s.window={};
            f.ctx.startupActive=false;
            f.Hold(5,age,true);
            f.Hold(3,116-0.66*period);
            Assert::IsTrue(f.Step(116-0.66*period,true).action==AlphaCadenceAction::Repeat && f.Recheck());
        }
    }
    TEST_METHOD(PhaseWindowCancelsOnRecoveredDelayLostEvidenceOrNaturalStepBeforeSubmission)
    {
        for(int sign : {-1,1}) for(int fault=0;fault<8;++fault) {
            Feed f;
            f.Learn();
            f.Forecast(sign*0.53);
            const double period=1000/f.i.displayRateHz;
            const double age=116+sign*0.53*period;
            f.Hold(4,age);
            Assert::IsTrue(static_cast<int>(f.Step(age,true).action)==-sign);
            if(fault==0) f.s.window={};
            if(fault==1) ++f.s.window.id;
            if(fault==2) ++f.s.frame.progress.serial;
            if(fault==3) ++f.s.counts.held;
            if(fault==4) f.s.frame.totalMs=116+sign*0.52*period;
            if(fault==5) ++f.s.window.screen;
            if(fault==6) f.s.window.projectedFrames*=-1;
            if(fault==7) ++f.s.counts.gaps;
            Assert::IsFalse(f.Recheck());
            Assert::IsFalse(f.policy.RepeatQueued());
            f.Hold(6,age,true);
        }
    }
    TEST_METHOD(DeferredStartupAdvanceSeedsOnlyTheSameMeasuredEpisode)
    {
        using Check=StartupFlipRecovery::SettledQueue;
        for (int change=0;change<10;++change) {
            Check check;
            StartupFlipRecovery::Submission i{{7,1,1,4,123,44,6},2000,27000000,1000000,59.941,59.941,6,3,true};
            Feed a;
            auto& c=a.s.counts;
            auto& f=a.s.frame;
            f.source=1980; f.screen=i.now-250000; f.reserve=6;
            f.phaseSince=f.stableSince=f.offTargetSince=2000000;
            f.totalMs=159.844; f.callbackToScreenMs=155.778; f.callbackToDequeueMs=106.538;
            Assert::IsTrue(check.Observe(1,i,f,c,0)==Check::Result::Advance);
            Assert::IsTrue(check.ReportRequest());
            Assert::IsFalse(check.ReportRequest());
            i.source+=120; f.source+=120; i.now+=2000000; f.screen+=2000000;
            Assert::IsTrue(check.Observe(1,i,f,c,0)==Check::Result::Limit);
            if (change!=1) { ++f.source; f.screen+=16683; ++c.displayed; }
            if (change==2) ++c.gaps;
            if (change==3) ++f.offTargetSince;
            if (change==4) ++i.output.viewport;
            if (change==5) f.callbackToDequeueMs=118;
            if (change==6) f.leadMs=30;
            if (change==7) f.heldAt=f.screen;
            if (change==8) i.now+=1000000;
            const bool late=check.LateReference(change==9?2:1,i.output,i.displayHz,i.now,i.frequency,f,c,0);
            Assert::IsTrue(late==(change==0));
        }
    }
    TEST_METHOD(DeferredStartupDelayNeedsANewPreparedCut)
    {
        Feed a;
        a.ctx.monitor=44; a.ctx.format=9; a.ctx.liveStart=1;
        a.ctx.settledLate=true;
        a.i.queueDepth=a.i.desiredQueueDepth=a.s.frame.reserve=6;
        Assert::IsTrue(a.Step(159.844,true).action==AlphaCadenceAction::None);
        Assert::IsTrue(std::abs(a.policy.Baseline()-143.161)<0.01);
        a.ctx.settledLate=false;
        a.Hold(190,159.844);
        a.ctx.dropPrepared=false;
        Assert::IsTrue(a.Step(159.844,true).action==AlphaCadenceAction::None);
        a.ctx.dropPrepared=true;
        Assert::IsTrue(a.Step(159.844).action==AlphaCadenceAction::None);
        Assert::IsTrue(a.Step(159.844,true).action==AlphaCadenceAction::Drop);
    }
    TEST_METHOD(OsdReferenceIsTheCurrentSceneBaselineAndRejectsOutputChanges)
    {
        Feed f;
        f.ctx.monitor = 44;
        f.Learn();
        int64_t cutoff = 0;
        const auto read = [&](int change) {
            return f.policy.ReferenceForDisplay(7+(change==1), 1+(change==2), 1+(change==3),
                4+(change==4), 123+(change==5), 44+(change==6), change==7 ? 24 : f.i.displayRateHz, cutoff);
        };
        Assert::AreEqual(116.0, read(0), 1e-6);
        Assert::AreEqual(f.s.counts.cutoff, cutoff);
        for (int change=1;change<=7;++change) Assert::AreEqual(0.0, read(change));
        f.s.frame.mode=4;
        f.Step(116);
        Assert::AreEqual(0.0,read(0));
        f.policy.Reset();
        Assert::AreEqual(0.0,read(0));
    }
    TEST_METHOD(EpsonStableDelayLearnsAcrossShortLeadJitterButNeverCountsExcludedFrames) {
        Feed f;
        StartupFlipRecovery startup;
        f.SetRate(24000.0/1001);
        f.i.queueDepth=f.i.desiredQueueDepth=3;
        const auto observe=[&](double lead,double age) {
            f.s.frame.leadMs=lead;
            f.s.frame.totalMs=age;
            f.ctx.allowLearning=startup.AllowsLearning(0,f.s.frame,f.i.displayRateHz,3);
            Assert::IsTrue(f.Step(age,true).action==AlphaCadenceAction::None);
        };
        observe(94.275,232.157);
        Assert::IsTrue(f.policy.Learning()==1);
        observe(93.213,274.160); // actual change in delay
        Assert::IsTrue(f.policy.Learning()==0);
        observe(94.275,232.157);
        for(int n=0;n<30;++n) observe(92.642,232.164);
        Assert::IsTrue(!f.policy.Baseline() && !f.policy.Learning());
        // Epson report sequence at 23.976 Hz, straddling 93.844 ms.
        unsigned accepted=0;
        for(double lead:{92.642,94.275,94.471,94.312,93.213,94.546,93.984,94.439,
                         93.118,94.620,93.442,94.645,94.172,92.624,93.263,95.105}) {
            observe(lead,232.19);
            if (lead>93.844) ++accepted;
            Assert::IsTrue(f.policy.Learning()==accepted);
            Assert::IsTrue((f.policy.Baseline()>0)==(accepted==10));
        }
        Assert::IsTrue(std::abs(f.policy.Baseline()-232.19)<0.001);
        f.Hold(120,232.19,true);
    }
    TEST_METHOD(EpsonMissedCutAndViewportRefreshDoNotLoseTwoFrameRecovery) {
        for (bool ready:{false,true}) {
            Feed f;
            f.SetRate(24000.0/1001);
            f.ctx.monitor=11; f.ctx.format=2; f.ctx.liveStart=f.s.counts.cutoff;
            f.i.queueDepth=f.i.desiredQueueDepth=3;
            f.i.sourceSequence=36200;
            f.Hold(20,268.114);
            f.ctx.allowLearning=false;
            f.s.frame.mode=4; f.Hold(2,354.321);
            f.s.frame.mode=3; f.s.frame.leadMs=161.092;
            f.Hold(113,354.277);
            f.ctx.dropPrepared=ready;
            Assert::IsTrue(f.Step(354.260,true).action==(ready ? AlphaCadenceAction::Drop : AlphaCadenceAction::None));
            Assert::IsTrue(f.i.sourceSequence==36336);
            if (ready) Assert::IsTrue(f.Recheck());
            f.ctx.dropPrepared=true;
            f.Hold(2,354.260);
            ++f.ctx.viewport; ++f.ctx.revision;
            f.Hold(1,354.260,true); // Request is applied before scene evaluation.
            // The render thread publishes another revision later in this draw.
            Assert::IsFalse(f.policy.PublishViewport(f.ctx.revision+1,f.ctx.viewport,f.i.sourceSequence));
            Assert::IsFalse(f.policy.PublishViewport(f.ctx.revision,f.ctx.viewport+1,f.i.sourceSequence));
            Assert::IsFalse(f.policy.PublishViewport(f.ctx.revision,f.ctx.viewport,f.i.sourceSequence+1));
            Assert::IsTrue(f.policy.PublishViewport(f.ctx.revision,f.ctx.viewport,f.i.sourceSequence));
            ++f.ctx.revision;
            Assert::IsFalse(f.policy.PublishViewport(f.ctx.revision,f.ctx.viewport,f.i.sourceSequence));
            f.Hold(8,354.260,true); // Old view's reports cannot vote or verify.
            Assert::IsTrue(f.policy.Confirmed()==0 && std::abs(f.policy.Baseline()-268.114)<0.01);
            ++f.s.frame.viewport; f.s.frame.revision=f.ctx.revision;
            double age=354.260;
            if (ready) {
                age-=1001.0/24;
                Assert::IsTrue(f.Step(age).lastVerificationSucceeded);
            }
            for (int n=ready ? 1 : 0; n<2; ++n) {
                const uint64_t cut=n && !ready ? 37069 : 36694;
                f.Hold(int(cut-f.i.sourceSequence-1),age);
                Assert::IsTrue(f.Step(age,true).action==AlphaCadenceAction::Drop && f.Recheck());
                f.Hold(6,age,true);
                age-=1001.0/24;
                Assert::IsTrue(f.Step(age).lastVerificationSucceeded);
            }
            f.Hold(400,270.85,true);
        }
    }
    TEST_METHOD(EpsonViewportPublicationCannotExcuseAnotherRevision) {
        Feed f; f.ctx.monitor=11; f.ctx.format=2;
        f.Learn(); f.ctx.allowLearning=false;
        ++f.ctx.viewport; ++f.ctx.revision;
        f.Hold(1,149);
        Assert::IsTrue(f.policy.PublishViewport(f.ctx.revision,f.ctx.viewport,f.i.sourceSequence));
        ++f.ctx.revision;
        f.Hold(1,149);
        Assert::IsTrue(f.policy.Baseline()>0);
        ++f.ctx.revision;
        f.Hold(1,149);
        Assert::IsTrue(!f.policy.Baseline());
    }
    TEST_METHOD(EpsonViewChangeCannotCarryDelayAcrossSourceOrOutputReset) {
        for (int fault=0;fault<9;++fault) {
            Feed f; f.ctx.monitor=11; f.ctx.format=2; f.ctx.liveStart=f.s.counts.cutoff;
            f.Learn(); f.Hold(4,149);
            f.ctx.allowLearning=false;
            ++f.ctx.viewport; ++f.ctx.revision;
            switch(fault) {
            case 0: ++f.ctx.monitor; break;
            case 1: ++f.ctx.format; break;
            case 2: ++f.i.presentationGeneration; break;
            case 3: ++f.ctx.generation; break;
            case 4: ++f.ctx.chain; break;
            case 5: ++f.ctx.liveStart; break;
            case 6: ++f.i.sourceSequence; break;
            case 7: ++f.i.generation; break;
            case 8: f.SetRate(24); break;
            }
            f.Hold(1,149,true);
            Assert::IsTrue(!f.policy.Baseline() && !f.policy.PreparingDrop());
        }
    }
    TEST_METHOD(LargeMeasuredDriftNeedsDistinctVerifiedCutsInEitherDirection) {
        for(int sign:{-1,1}) {
            Feed f; f.SetRate(60000.0/1001); f.ctx.monitor=11; f.ctx.format=2;
            const double period=1001.0/60;
            f.Hold(20,160);
            double age=160+sign*4*period;
            f.Hold(8,age,true); // No direct timing.
            const auto step=[&](bool cut) {
                f.s.frame.swapEnd=f.ctx.now+f.frameTicks-60000-std::llround(f.s.frame.leadMs*1000.0);
                return f.Step(age,cut);
            };
            for(int n=0;n<4;++n) {
                for(int j=0;j<340;++j) Assert::IsTrue(step(false).action==AlphaCadenceAction::None);
                Assert::IsTrue(static_cast<int>(step(true).action)==-sign && f.Recheck());
                f.Hold(6,age,true);
                age-=sign*period;
                Assert::IsTrue(step(false).lastVerificationSucceeded);
            }
            f.Hold(500,160,true);
        }
    }
    TEST_METHOD(StartupHoldRetainsVerifiedDelayAndSpendsOnlyOneFreshPreparedCut) {
        for (double base : {230.476,232.611}) {
            Feed f;
            f.SetRate(24000.0/1001);
            f.i.queueDepth=f.i.desiredQueueDepth=3;
            f.ctx.monitor=44; f.ctx.format=1;
            f.ctx.startupActive=true;
            f.ctx.allowLearning=false;
            f.s.frame.reserve=3;
            f.s.frame.leadMs=85.789;
            f.Hold(16,base,true);
            ++f.s.counts.held;
            f.s.frame.leadMs=126.723;
            f.s.frame.preHoldMs=base;
            f.s.frame.heldAt=f.s.frame.screen+f.frameTicks;
            const double late=base+1001.0/24;
            f.Hold(30,late,true);
            Assert::IsTrue(!f.policy.Baseline());
            f.ctx.startupActive=false;
            // One affected run passed startup classification, the other
            // stayed inconclusive. Both have independent hold evidence.
            f.ctx.allowLearning=base<231;
            f.Hold(1,late,true);
            Assert::AreEqual(base,f.policy.Baseline(),0.001);
            f.Hold(110,late);
            f.ctx.dropPrepared=false;
            f.Hold(1,late,true);
            f.ctx.dropPrepared=true;
            f.Hold(1,late);
            f.i.queueDepth=2;
            f.Hold(1,late,true);
            f.i.queueDepth=3;
            auto change=f.Step(late,true);
            Assert::IsTrue(change.action==AlphaCadenceAction::Drop &&
                change.diagnostic.sceneAuthorized && f.Recheck());
            f.s.frame.preHoldMs=0; f.s.frame.heldAt=0;
            f.Hold(6,late,true);
            const auto verified=f.Step(base);
            Assert::IsTrue(verified.verificationCompleted && verified.lastVerificationSucceeded);
            f.Hold(150,base,true);
        }
    }

    TEST_METHOD(VerifiedLateRefillUsesOnlyItsOwnEpisodeAtAPreparedCut) {
        for(int condition=0; condition<5; ++condition) {
            Feed f;
            f.SetRate(24000.0/1001);
            f.ctx.startupActive=true;
            f.ctx.allowLearning=false;
            f.ctx.monitor=12; f.ctx.format=1;
            f.i.queueDepth=f.i.desiredQueueDepth=f.s.frame.reserve=3;
            f.s.frame.leadMs=127.114;
            f.s.frame.callbackToScreenMs=261.337;
            f.s.frame.callbackToDequeueMs=125.555;
            const double late=267.033;
            f.Hold(12,late);
            f.ctx.lateRefillSince=f.s.frame.offTargetSince=f.s.frame.phaseSince=f.s.frame.screen;
            f.Hold(60,late,true);
            Assert::IsFalse(bool(f.policy.Baseline()));
            f.ctx.startupActive=false;
            if(condition==1) ++f.ctx.lateRefillSince;
            if(condition==2) ++f.ctx.monitor;
            if(condition==3) f.ctx.expectedMs=254;
            if(condition==4) f.s.frame.callbackToDequeueMs=137;
            f.Hold(1,late,true);
            if(condition) {
                Assert::IsFalse(bool(f.policy.Baseline()));
                continue;
            }
            Assert::AreEqual(late-1001./24,f.policy.Baseline(),.001);
            f.Hold(100,late);
            f.ctx.dropPrepared=false;
            f.Hold(1,late,true);
            f.ctx.dropPrepared=true;
            auto a=f.Step(late,true);
            Assert::IsTrue(a.action==AlphaCadenceAction::Drop && f.Recheck());
            f.Hold(6,late,true);
            Assert::IsTrue(f.Step(late-1001./24).lastVerificationSucceeded);
            f.Hold(50,late-1001./24,true);
        }
    }

    TEST_METHOD(HoldCannotRestoreAnUnrelatedOrUnconfirmedBaseline) {
        for (int kind=0;kind<9;++kind) {
            Feed f;
            f.SetRate(24000.0/1001);
            f.i.queueDepth=f.i.desiredQueueDepth=3;
            f.ctx.monitor=44; f.ctx.format=1;
            f.ctx.allowLearning=false;
            f.s.frame.reserve=3;
            f.Hold(16,230.476);
            ++f.s.counts.held;
            f.s.frame.preHoldMs=230.476;
            f.s.frame.heldAt=f.s.frame.screen+f.frameTicks;
            switch (kind) {
            case 0: f.s.counts.held=0; break;
            case 1: ++f.ctx.monitor; break;
            case 2: ++f.ctx.format; break;
            case 3: ++f.s.frame.reserve; break;
            case 4: f.s.frame.heldAt=f.s.counts.cutoff; break;
            case 5: f.s.frame.preHoldMs+=8; break;
            case 6: f.i.queueDepth=2; break;
            case 7: ++f.i.sourceSequence; break;
            case 8: break; // too brief
            }
            f.Hold(kind==8 ? 9 : 90,272.201,true);
            Assert::IsTrue(!f.policy.Baseline());
        }
    }

    TEST_METHOD(UnverifiedStartupDelayDoesNotSeedSceneCorrections) {
        Feed f;
        f.SetRate(24000.0/1001);
        f.ctx.allowLearning=false;
        f.Hold(32,346.4,true);
        Assert::IsTrue(f.policy.Baseline()==0);
        f.ctx.allowLearning=true;
        f.Hold(20,305.45);
        Assert::IsTrue(std::abs(f.policy.Baseline()-305.45)<0.001);
    }
    TEST_METHOD(VerifiedLatePhaseLearnsRealDelayAndCorrectsBothDirectionsAtFreshCuts) {
        for (int sign : {-1,1}) {
            Feed f;
            StartupFlipRecovery startup;
            f.SetRate(24000.0/1001);
            const double base=335.278, period=1001.0/24;
            auto& seen=f.s.frame;
            seen.reserve=4; seen.stableSince=1; seen.leadMs=120.289;
            seen.callbackToDequeueMs=168.5; seen.callbackToScreenMs=329.8;
            seen.totalMs=base;
            seen.screen=f.ctx.now-60000;
            f.ctx.allowLearning=startup.AllowsLearning(0,seen,f.i.displayRateHz,4);
            f.Hold(20,base);
            Assert::AreEqual(base,f.policy.Baseline(),0.001);
            f.ctx.allowLearning=false; // established target survives real drift
            const double drifted=base+sign*0.80*period;
            f.Hold(10,drifted);
            const auto change=f.Step(drifted,true);
            Assert::IsTrue(static_cast<int>(change.action)==-sign &&
                change.diagnostic.sceneAuthorized && f.Recheck());
            f.Hold(6,drifted);
            const auto verified=f.Step(drifted-sign*period);
            Assert::IsTrue(verified.verificationCompleted && verified.lastVerificationSucceeded);
        }
    }
    TEST_METHOD(MatchedProgressiveRatesUseTheirOwnPeriodForBothCutDirections) {
        for (const double hz : {24000.0/1001, 24.0, 25.0, 30000.0/1001, 30.0,
                48000.0/1001, 48.0, 50.0, 60000.0/1001, 60.0, 72.0, 100.0,
                120000.0/1001, 120.0, 144.0, 240.0}) {
            for (int sign : {-1, 1}) {
                Feed f;
                f.SetRate(hz);
                const double period = 1000.0 / hz;
                const double base = 7 * period;
                f.Hold(15, base, true);
                const auto ready = f.Step(base);
                Assert::IsTrue(ready.ratesCompatible && ready.timingStatus == AlphaCadenceTimingStatus::Matched);
                f.Hold(12, base + sign * 0.64 * period, true);
                const double age = base + sign * 0.80 * period;
                f.Hold(2, age, true);
                f.Hold(8, age);
                const auto action = f.Step(age, true);
                Assert::IsTrue(static_cast<int>(action.action) == -sign &&
                    action.diagnostic.sceneAuthorized && !action.deadlineFallback && f.Recheck());
                const double after = age - sign * period;
                // Wait through the simulated observer lag before verification.
                f.Hold((std::max)(6, static_cast<int>(60000 / f.frameTicks)), age);
                const auto result = f.Step(after);
                Assert::IsTrue(result.verificationCompleted && result.lastVerificationSucceeded);
                f.Hold(60, after, true);
            }
        }
    }
    TEST_METHOD(EpsonFilmRateLearnsWithMeasuredClockNoiseAndNoDrift) {
        Feed f;
        f.SetRate(23.976397);
        f.i.captureRateHz = 23.976418;
        for (int n = 0; n < 1800; ++n) {
            f.i.displayRateHz = (n & 1) ? 23.976419 : 23.976397;
            const auto d = f.Step(274.20 + 0.03 * (n % 3), n % 21 == 0, n % 3 == 0);
            Assert::IsTrue(d.action == AlphaCadenceAction::None && d.ratesCompatible);
            if (n > 32) Assert::IsTrue(d.timingStatus == AlphaCadenceTimingStatus::Matched);
        }
        f.Hold(4, 310);
        ++f.s.counts.discarded;
        f.Hold(4, 310, true);
        f.Hold(125, 274.2, true);
    }
    TEST_METHOD(CorrectionRelearnsAfterAnInactiveIntervalAtTheSameRate) {
        Feed f; f.Learn();
        f.Hold(5,129);
        Assert::IsTrue(f.policy.PreparingDrop());
        f.i.enabled=false;
        const auto blocked=f.Step(129,true);
        Assert::IsTrue(blocked.action==AlphaCadenceAction::None &&
            !f.policy.Baseline() && !f.policy.PreparingDrop());
        f.i.enabled=true;
        const auto resumed=f.Step(129,true);
        Assert::IsTrue(resumed.timingStatus==AlphaCadenceTimingStatus::Measuring &&
            resumed.action==AlphaCadenceAction::None);
        f.Hold(20,129,true);
        Assert::IsTrue(f.policy.Baseline()==129 &&
            f.Step(129).timingStatus==AlphaCadenceTimingStatus::Matched);
    }
    TEST_METHOD(RateChangesDiscardDelayAndPendingActionsEvenOnTheSameChain) {
        for (int sign : {-1, 1}) {
            Feed f;
            f.SetRate(24);
            f.Hold(20, 290);
            f.Hold(4, 290 + sign * 36);
            Assert::IsTrue(static_cast<int>(f.Step(290 + sign * 36, true).action) == -sign);
            f.SetRate(24000.0 / 1001);
            Assert::IsFalse(f.Recheck());
            Assert::IsTrue(!f.policy.Baseline() && !f.policy.RepeatQueued() && !f.policy.PreparingDrop());
            f.Hold(20, 275);
            f.SetRate(50);
            auto d = f.Step(140, true);
            Assert::IsTrue(d.timingStatus == AlphaCadenceTimingStatus::Measuring &&
                d.action == AlphaCadenceAction::None && !f.policy.Baseline());
            f.Hold(30, 140, true);
            Assert::IsTrue(std::abs(f.policy.Baseline() - 140) < 0.001);
        }
    }
    TEST_METHOD(UnmatchedFractionalAndInvalidRatesCannotArmSceneCorrection) {
        for (double display : {24000.0/1001, 25.0, 48.0, 60.0, 24.0 * 1.000201,
                0.0, -24.0, std::numeric_limits<double>::quiet_NaN(),
                std::numeric_limits<double>::infinity()}) {
            Feed f;
            f.SetRate(24);
            f.Hold(15, 290);
            f.i.displayRateHz = display;
            const auto d = f.Step(330, true);
            Assert::IsTrue(!d.ratesCompatible && !f.policy.Baseline() &&
                d.timingStatus == AlphaCadenceTimingStatus::Incompatible);
            f.Hold(12, 330, true);
            f.i.displayRateHz = 24;
            f.i.captureRateHz = display;
            f.Hold(14, 280, true);
            Assert::IsTrue(!f.policy.Baseline());
        }
        for (double hz : {0.0, 1.0, 501.0}) {
            Feed f;
            f.i.captureRateHz = f.i.displayRateHz = hz;
            f.Hold(20, 110, true);
            Assert::IsTrue(!f.policy.Baseline());
        }
    }
    TEST_METHOD(SceneCutNeedsTheCorrectPreparedPayloadAndNeverReplaysAMissedCut) {
        for (int direction:{1,-1}) {
            Feed f; f.Learn();
            const double ms=116-direction*13;
            f.Hold(3,ms);
            Assert::IsTrue(f.policy.PreparingDrop()==(direction<0));
            f.ctx.dropPrepared=direction>0;
            f.ctx.repeatPrepared=direction<0;
            auto d=f.Step(ms,true);
            Assert::IsTrue(d.due && d.diagnostic.sceneEventFresh && !d.verificationPending &&
                d.blockReason==AlphaCadenceBlockReason::SceneUploadMissed &&
                d.action==AlphaCadenceAction::None && !f.policy.RepeatQueued());
            d=f.Step(ms);
            Assert::IsTrue(d.due && !d.diagnostic.sceneEventFresh &&
                d.blockReason==AlphaCadenceBlockReason::SceneUploadMissed && d.action==AlphaCadenceAction::None);
            f.ctx.dropPrepared=direction<0;
            f.ctx.repeatPrepared=direction>0;
            --f.i.sceneEventId;
            Assert::IsTrue(f.Step(ms,true).action==AlphaCadenceAction::None);
            f.Hold(5,ms);
            Assert::IsTrue(int(f.Step(ms,true).action)==direction);
            Assert::IsFalse(f.policy.PreparingDrop());
            Assert::IsTrue(f.Recheck());
            f.policy.Reset();
            Assert::IsFalse(f.policy.PreparingDrop());
        }
    }

    TEST_METHOD(ScanoutNaturalRecoveryCancelsArmedCorrectionAtTheCut) {
        for(int direction : {-1,1}) {
            Feed f;
            auto& p=f.s.frame.progress;
            p.tracked=p.paired=true;
            f.Learn();
            f.Hold(20,116-direction*16.683);
            ++p.serial;
            p.screen=f.s.frame.screen+16683;
            if(direction<0) ++p.skipped; else ++p.held;
            // The observer can report the source step before the new delay.
            Assert::IsTrue(f.Step(116-direction*16.683,true).action==AlphaCadenceAction::None);
            f.Hold(380,116,true);
            Assert::AreEqual(116.0,f.policy.Baseline(),1e-6);
            Assert::IsTrue(f.policy.Adjustment().state==SceneAdjustment::None);
        }
    }
    TEST_METHOD(ScanoutRequiresTheRequestedSourceAndOneMatchingTransition) {
        for(int direction : {-1,1}) for(int fault=0;fault<6;++fault) {
            Feed f;
            auto& p=f.s.frame.progress;
            p.tracked=p.paired=true;
            f.Learn();
            const double delay=116-direction*16.683;
            f.Hold(20,delay);
            auto d=f.Step(delay,true);
            Assert::IsTrue(static_cast<int>(d.action)==direction);
            if (fault==5) { ++p.serial; Assert::IsFalse(f.Recheck()); continue; }
            Assert::IsTrue(f.Recheck());
            const auto requested=f.i.sourceSequence;
            f.Hold(6,delay);
            p.serial=fault==1 ? 2 : 1;
            p.priorSource=direction<0 ? requested-1 : requested;
            p.source=direction<0 ? requested+1 : requested;
            p.plannedRepeat=direction>0;
            p.refreshes=fault==2 ? 2 : 1;
            p.screen=f.s.frame.screen+16683;
            if(fault==3) ++p.priorSource;
            if(fault==4) p.paired=false;
            d=f.Step(116);
            Assert::IsTrue(d.verificationCompleted && d.lastVerificationSucceeded==(fault==0));
            Assert::IsTrue(f.policy.Adjustment().state==(fault==0 ?
                SceneAdjustment::Verified : SceneAdjustment::Unconfirmed));
            f.Hold(380,116,true);
        }
    }
    TEST_METHOD(TwoFrameLatePlateauUsesFirstTwoPreparedCutsWithSeparateVerification) {
        Feed f;
        f.i.queueDepth=f.i.desiredQueueDepth=f.s.frame.reserve=6;
        f.i.sourceSequence=87373-40;
        f.i.sceneEventId=159;
        f.Hold(20,144.948);
        f.Hold(20,178.738);
        Assert::IsTrue(f.policy.PreparingDrop());
        auto d=f.Step(178.738,true); // cut 160
        Assert::IsTrue(d.action==AlphaCadenceAction::Drop && f.Recheck());
        f.Hold(6,178.738);
        Assert::IsTrue(f.Step(162.063).lastVerificationSucceeded);
        f.Hold(336,162.063);
        Assert::IsTrue(f.i.sourceSequence==87717 && f.policy.PreparingDrop());
        d=f.Step(162.077,true); // cut 161, 344 sources later
        Assert::IsTrue(d.action==AlphaCadenceAction::Drop && f.Recheck());
        f.Hold(6,162.077);
        d=f.Step(145.385);
        Assert::IsTrue(d.lastVerificationSucceeded && std::abs(d.phaseFrames)<0.03);
        f.Hold(360,145.385,true);
    }

    TEST_METHOD(WindowsDropDuringUploadDeferralStopsPreparationWithoutAnotherStep) {
        Feed f; f.Learn();
        f.Hold(5,133);
        Assert::IsTrue(f.policy.PreparingDrop());
        f.ctx.dropPrepared=false;
        Assert::IsTrue(f.Step(133,true).action==AlphaCadenceAction::None);
        ++f.s.counts.discarded;
        f.ctx.dropPrepared=true;
        f.Hold(5,133,true);
        Assert::IsFalse(f.policy.PreparingDrop());
        f.Hold(300,116,true);
        Assert::IsFalse(f.policy.PreparingDrop());
    }

    TEST_METHOD(FourProtectedSourcesAndCloselyMatchedClocksNeverAuthorizeByDepth) {
        Feed f; f.Learn(); f.Hold(36000,116,true);
        f.i.queueDepth=5; f.Hold(1200,116,true);
        f.i.queueDepth=4; f.Hold(1200,125,true);
    }
    TEST_METHOD(BothDirectionsNeedThreeNewSamplesAndANewCut) {
        for(int sign:{1,-1}) {
            Feed f; f.Learn();
            const double aged=116+sign*12;
            f.Hold(2,aged,true);
            for(int j=0;j<12;++j) Assert::IsTrue(f.Step(aged,true,false).action==AlphaCadenceAction::None);
            f.Hold(20,aged);
            auto a=f.Step(aged,true);
            Assert::IsTrue(static_cast<int>(a.action)==-sign && !a.deadlineFallback && a.diagnostic.sceneAuthorized);
            f.Hold(6,aged,true);
            auto v=f.Step(aged-sign*16.68,true);
            Assert::IsTrue(v.verificationCompleted && v.lastVerificationSucceeded);
            f.Hold(900,aged-sign*16.68,true);
            f.Hold(5,aged);
            Assert::IsTrue(static_cast<int>(f.Step(aged,true).action)==-sign);
        }
    }
    TEST_METHOD(VerificationFailureLocksOutFurtherActions) {
        Feed f; f.Learn(); f.Hold(4,129);
        Assert::IsTrue(f.Step(129,true).action==AlphaCadenceAction::Drop);
        f.Hold(1500,129,true);
        ++f.ctx.generation; ++f.i.generation; ++f.s.frame.generation;
        f.Hold(30,129,true); Assert::IsTrue(f.policy.Baseline()==129);
    }
    TEST_METHOD(ReserveContinuityCapacityAndPresentationLeadAreRequired) {
        Feed f; f.Learn();
        f.ctx.readyNext=false; f.Hold(160,130,true);
        f.ctx.readyNext=true; f.i.queueDepth=3; f.Hold(60,130,true);
        f.i.queueDepth=4; f.s.frame.leadMs=16; f.Hold(90,130,true);
        f.s.frame.leadMs=44; f.ctx.spaceForRepeat=false; f.Hold(60,102,true);
        f.ctx.spaceForRepeat=true; f.i.queueDepth=5; f.Hold(60,102,true);
        f.i.queueDepth=4; f.Hold(90,180,true);
    }
    TEST_METHOD(RepeatOrDropIsRecheckedAgainstTheLatestObserverReportBeforeConsumption) {
        for (int sign:{-1,1}) for (int fault=0;fault<=9;++fault) {
            Feed f; f.Learn();
            double ms=116+sign*12;
            f.Hold(5,ms);
            Assert::IsTrue(static_cast<int>(f.Step(ms,true).action)==-sign);
            Assert::IsTrue(f.policy.RepeatQueued()==(sign<0));
            switch(fault) {
            case 1: ++f.s.counts.held; break;
            case 2: ++f.s.counts.discarded; break;
            case 3: ++f.s.counts.gaps; break;
            case 4: f.s.frame.totalMs=116; break;
            case 5: f.s.counts.fresh=false; break;
            case 6: ++f.s.frame.revision; break;
            case 7: ++f.s.counts.cutoff; break;
            case 8: f.s.frame.screen-=600000; break;
            case 9: ++f.s.counts.repeated; break;
            }
            Assert::IsTrue(f.Recheck()==(fault==0));
            if (fault==0) {
                f.Hold(6,ms);
                Assert::IsTrue(f.Step(ms-sign*16.68).lastVerificationSucceeded);
            }
            if (fault==1 || fault==2) {
                f.Hold(100,ms,true);
                f.Hold(260,116,true);
                f.Hold(8,ms);
                Assert::IsTrue(static_cast<int>(f.Step(ms,true).action)==-sign);
            }
        }
    }
    TEST_METHOD(MismatchedOutputDoesNotCorrectByTimerOrAtEveryCut) {
        Feed f;
        for (const double hz : {59.8,60.0,50.0,120.0}) {
            f.i.displayRateHz=hz;
            f.Hold(400,116,true);
            f.Hold(400,98,true);
            Assert::IsTrue(!f.policy.Baseline());
        }
    }
    TEST_METHOD(WindowsAlreadyCorrectedAndUnavailableEvidenceCannotDoubleCorrect) {
        Feed f; f.Learn(); f.Hold(20,129);
        ++f.s.counts.discarded; f.Hold(20,129,true); f.Hold(240,112,true);
        f.Hold(5,102); ++f.s.counts.held; f.Hold(20,102,true); f.Hold(240,119,true);
        f.s.counts.fresh=false; f.Hold(40,129,true); f.s.counts.fresh=true;
        f.s.frame.epoch=3; f.Hold(30,129,true);
        f.s.frame.epoch=1; f.s.frame.chain=999; f.Hold(30,129,true);
        f.s.frame.chain=123; f.s.frame.viewport=11; f.Hold(30,129,true);
        f.s.frame.viewport=4; f.s.frame.revision=22; f.Hold(30,129,true);
        f.s.frame.revision=1; f.i.enabled=false; f.Hold(50,129,true);
        f.i.enabled=true; f.i.captureRateHz=24; f.Hold(200,129,true);
        f.i.captureRateHz=59.95; f.i.displayRateHz=60; f.Hold(200,129,true);
    }
    TEST_METHOD(EpsonBacklogKeepsDelayAcrossSixTrimsAndCorrectsOnceAtAFreshCut) {
        // 21:22:10..16. Three composition excursions, seven retired sources.
        // The final age and steady reference are the observed VP values.
        Feed f;
        f.i.sourceSequence=59300;
        f.Hold(20,129.018);
        f.Hold(80,129.805);
        struct Gap { uint64_t submitted, retained; };
        for (const auto& gap : {Gap{59436,59438},Gap{59552,59555},Gap{59596,59598},
                              Gap{59598,59600},Gap{59603,59605},Gap{59813,59815}}) {
            while (f.i.sourceSequence<gap.submitted) {
                const auto observed=f.i.sourceSequence+1-6;
                const bool composed=(observed>=59426 && observed<59431) ||
                    (observed>=59572 && observed<59579) || (observed>=59772 && observed<59813);
                f.s.frame.mode=composed ? 4 : 3;
                const double ms = observed<59426 ? 129.806 : observed<59431 ? 137.264 :
                    observed<59494 ? 146.514 : observed<59572 ? 129.810 : observed<59579 ? 136.868 :
                    observed<59642 ? 163.184 : observed<59772 ? 146.522 : 153.030;
                f.Hold(1,ms,true);
            }
            f.policy.AfterRecovery(gap.submitted,size_t(gap.retained-gap.submitted-1),gap.retained);
            f.i.sourceSequence=gap.retained-1;
            Assert::IsTrue(std::abs(f.policy.Baseline()-129.018)<0.001 && !f.policy.PreparingDrop());
        }
        f.s.frame.mode=3;
        ++f.s.counts.gaps;
        // Late observer publications must not use old data to start the timer.
        for(int n=0;n<60;++n) Assert::IsTrue(f.Step(163.169,true,false).action==AlphaCadenceAction::None);
        f.Hold(170,146.522,true);
        Assert::IsFalse(f.policy.PreparingDrop());
        f.Hold(30,146.522);
        Assert::IsTrue(f.policy.PreparingDrop());
        --f.i.sceneEventId; // the previous cut cannot be reused
        Assert::IsTrue(f.Step(146.522,true).action==AlphaCadenceAction::None);
        auto d=f.Step(146.522,true);
        Assert::IsTrue(d.action==AlphaCadenceAction::Drop && d.diagnostic.sceneAuthorized && f.Recheck());
        f.Hold(6,146.522,true);
        Assert::IsTrue(f.Step(129.839).lastVerificationSucceeded);
        f.Hold(1200,129.839,true);
    }
    TEST_METHOD(RecoveryRequiresNewEvidenceAndNeverRepeatsAWindowsCorrection) {
        for (const int sign : {-1,1}) {
            Feed f; f.Learn();
            const double age=116+sign*16.68;
            f.Hold(5,age);
            f.policy.AfterRecovery(f.i.sourceSequence,1,f.i.sourceSequence+2);
            ++f.i.sourceSequence;
            f.Hold(160,age,true);
            ++f.s.counts.held;
            f.Hold(120,age,true);
            f.Hold(340,116,true);
            Assert::IsTrue(f.policy.Baseline()==116 && !f.policy.PreparingDrop());
            f.Hold(6,age);
            Assert::IsTrue(int(f.Step(age,true).action)==-sign);
            ++f.s.counts.discarded;
            Assert::IsFalse(f.Recheck());
            f.Hold(480,116,true);
        }
    }
    TEST_METHOD(RecoveryRejectsChangedContextIncompleteGapAndUnverifiedAction) {
        for (int fault=0; fault<=13; ++fault) {
            Feed f; f.Learn();
            const auto before=f.i.sourceSequence;
            f.policy.AfterRecovery(before,1,before+2);
            ++f.i.sourceSequence;
            switch(fault) {
            case 0: ++f.i.sourceSequence; break;
            case 1: ++f.ctx.monitor; break;
            case 2: ++f.ctx.format; break;
            case 3: ++f.ctx.generation; ++f.s.frame.generation; break;
            case 4: ++f.ctx.chain; ++f.s.frame.chain; break;
            case 5: ++f.ctx.viewport; ++f.s.frame.viewport; break;
            case 6: ++f.ctx.revision; ++f.s.frame.revision; break;
            case 7: ++f.i.presentationGeneration; ++f.s.frame.epoch; break;
            case 8: ++f.i.desiredQueueDepth; ++f.i.queueDepth; break;
            case 9: f.ctx.liveStart=++f.s.counts.cutoff; break;
            case 10: f.SetRate(24); break;
            case 11: f.i.presentationEvidence=AlphaPresentationEvidence::Unavailable; break;
            case 12: ++f.i.generation; break;
            case 13: f.i.enabled=false; break;
            }
            f.Hold(1,133,true);
            Assert::IsTrue(!f.policy.Baseline() && !f.policy.PreparingDrop());
        }
        Feed f; f.Learn();
        f.policy.AfterRecovery(f.i.sourceSequence,1,f.i.sourceSequence+3);
        Assert::IsTrue(!f.policy.Baseline());
        f.Learn();
        f.Hold(6,133);
        Assert::IsTrue(f.Step(133,true).action==AlphaCadenceAction::Drop);
        f.policy.AfterRecovery(f.i.sourceSequence,1,f.i.sourceSequence+2);
        ++f.i.sourceSequence;
        f.Hold(600,133,true);
        Assert::IsFalse(f.policy.PreparingDrop());
    }
    TEST_METHOD(EpsonFilmGapUsesDistinctPreparedCutsAndVerifiesBothDisplayedSteps) {
        // HDMI replay of the 263.5 -> 347 ms shell interruption. Cover both
        // an already learned reference and an interruption during acquisition.
        for (const bool learned : {true,false}) {
            Feed f;
            StartupFlipRecovery startup;
            f.SetRate(23.976491);
            f.ctx.monitor=11; f.ctx.format=2;
            auto& seen=f.s.frame;
            auto& progress=seen.progress;
            progress.tracked=progress.paired=true;
            const double period=1000./f.i.displayRateHz;
            const double high=347.046, low=high-2*period;
            seen.reserve=4;
            seen.stableSince=seen.phaseSince=f.ctx.now-1000000;
            seen.screen=f.ctx.now-60000;
            seen.leadMs=90.209;
            seen.totalMs=seen.stableTotalMs=263.525;
            seen.callbackToScreenMs=259.60; seen.callbackToDequeueMs=167.320;
            f.ctx.allowLearning=startup.AllowsLearning(0,seen,f.i.displayRateHz,4);
            Assert::IsTrue(f.ctx.allowLearning);
            f.Hold(learned ? 24 : 5,263.525);
            Assert::AreEqual(learned ? 263.525 : 0., f.policy.Baseline(),0.001);
            ++f.s.counts.gaps;
            seen.offTargetSince=seen.phaseSince=seen.stableSince=f.ctx.now;
            seen.leadMs=173.580;
            seen.totalMs=seen.stableTotalMs=high;
            seen.callbackToScreenMs=343.120; seen.callbackToDequeueMs=167.305;
            seen.needsReprime=true;
            f.ctx.allowLearning=startup.AllowsLearning(0,seen,f.i.displayRateHz,4);
            Assert::IsFalse(f.ctx.allowLearning);
            f.Hold(6,high,true); // no cut at the interruption
            f.Hold(86,high);
            Assert::AreEqual(learned ? 263.525 : low,f.policy.Baseline(),0.002);
            f.ctx.dropPrepared=false;
            f.Hold(1,high,true);
            f.ctx.dropPrepared=true;
            f.Hold(5,high);
            for(int n=0;n<2;++n) {
                const double before=high-n*period;
                Assert::IsTrue(f.policy.PreparingDrop());
                const auto step=f.Step(before,true);
                Assert::IsTrue(step.action==AlphaCadenceAction::Drop && f.Recheck());
                const uint64_t cut=f.i.sourceSequence;
                f.Hold(6,before,true); // reports in flight cannot authorize another step
                ++progress.serial;
                progress.screen=f.ctx.now-20000;
                progress.priorSource=cut-1;
                progress.source=cut+1; progress.refreshes=1;
                seen.leadMs-=period;
                seen.callbackToScreenMs-=period;
                const auto done=f.Step(before-period,true);
                Assert::IsTrue(done.verificationCompleted && done.lastVerificationSucceeded);
                f.Hold(130,before-period);
            }
            f.Hold(60,low,true);
            Assert::IsFalse(f.policy.PreparingDrop());
        }
    }

    TEST_METHOD(OneLateFilmRefreshInsideTheLegacyLeadBandRequiresAProvenStep) {
        for (int fault=0;fault<4;++fault) {
            Feed f;
            f.SetRate(23.976491);
            f.ctx.monitor=11; f.ctx.format=2;
            auto& seen=f.s.frame;
            seen.reserve=4;
            seen.progress.tracked=seen.progress.paired=true;
            const double late=305.983, low=late-1000./f.i.displayRateHz;
            f.Hold(5,fault==1 ? low+10 : low);
            if(fault!=2) ++f.s.counts.gaps;
            if(fault==3) f.ctx.expectedMs=300; // already within preferred band
            seen.offTargetSince=seen.phaseSince=seen.stableSince=f.ctx.now;
            seen.leadMs=132.616;
            seen.totalMs=seen.stableTotalMs=late;
            seen.callbackToScreenMs=302.029; seen.callbackToDequeueMs=167.366;
            StartupFlipRecovery startup;
            f.ctx.allowLearning=startup.AllowsLearning(0,seen,f.i.displayRateHz,4);
            Assert::IsTrue(f.ctx.allowLearning);
            f.Hold(100,late);
            Assert::AreEqual(fault ? late : low,f.policy.Baseline(),0.002);
            const auto step=f.Step(late,true);
            Assert::IsTrue(step.action==(fault ? AlphaCadenceAction::None : AlphaCadenceAction::Drop));
        }
    }

    TEST_METHOD(FilmInterruptionCannotSeedFromAnUnpairedOrUnstablePlateau) {
        for (int fault=0;fault<15;++fault) {
            Feed f;
            f.SetRate(24000./1001);
            f.ctx.monitor=11; f.ctx.format=2; f.ctx.allowLearning=false;
            auto& seen=f.s.frame;
            seen.reserve=4; seen.leadMs=174.320;
            seen.offTargetSince=seen.phaseSince=seen.stableSince=f.ctx.now;
            seen.stableTotalMs=347.728;
            seen.callbackToScreenMs=343.737; seen.callbackToDequeueMs=167.366;
            seen.progress.tracked=seen.progress.paired=true;
            f.s.counts.gaps=4;
            switch(fault) {
            case 0: f.s.counts.gaps=0; break;
            case 1: seen.callbackToScreenMs=0; break;
            case 2: seen.callbackToDequeueMs+=41.7; break;
            case 3: f.ctx.startupActive=true; break;
            case 4: --f.i.queueDepth; break;
            case 5: seen.progress.paired=false; break;
            case 6: seen.uncertainPhase=true; break;
            case 7: seen.stableTotalMs-=41.7; break;
            case 8: seen.heldAt=f.ctx.now; break;
            case 9: seen.phaseSince=0; break;
            case 10: ++seen.viewport; break;
            case 11: f.ctx.monitor=0; break;
            case 12: seen.leadMs=195; break;
            case 13: f.SetRate(25); break;
            case 14: seen.offTargetSince=0; break;
            }
            f.Hold(120,347.728,true);
            Assert::AreEqual(0.,f.policy.Baseline());
        }
    }

    TEST_METHOD(InterruptedOutputNeedsPairedLateEvidenceBeforePreparedDrop) {
        for (int fault=0;fault<5;++fault) {
            Feed f; f.ctx.monitor=11; f.ctx.format=2; f.ctx.allowLearning=false;
            f.i.queueDepth=f.i.desiredQueueDepth=f.s.frame.reserve=6;
            f.s.frame.leadMs=56.564;
            f.s.frame.phaseSince=f.s.frame.offTargetSince=f.ctx.now;
            f.s.frame.callbackToScreenMs=158.637;
            f.s.frame.callbackToDequeueMs=100.565;
            f.s.counts.gaps=3;
            if(fault==1) f.s.frame.callbackToScreenMs=0;
            if(fault==2) f.s.frame.callbackToDequeueMs-=16.683;
            if(fault==3) f.s.counts.gaps=0;
            if(fault==4) f.ctx.startupActive=true;
            f.Hold(175,162.560,true);
            Assert::AreEqual(0.0,f.policy.Baseline());
            f.Hold(45,162.560);
            if(fault) {Assert::AreEqual(0.0,f.policy.Baseline()); continue;}
            Assert::AreEqual(145.877,f.policy.Baseline(),0.002);
            Assert::IsTrue(f.Step(162.560,true).action==AlphaCadenceAction::Drop && f.Recheck());
        }
    }

    TEST_METHOD(ShortDirectOutputAfterModeSwitchNeedsOneFreshPreparedRepeat) {
        for (int fault=0;fault<7;++fault) {
            Feed f; f.ctx.monitor=11; f.ctx.format=2; f.ctx.allowLearning=false;
            f.i.queueDepth=f.i.desiredQueueDepth=6;
            f.s.frame.leadMs=22.637;
            f.s.frame.earlyReserve=6;
            f.s.frame.phaseSince=f.s.frame.earlySince=f.ctx.now;
            switch(fault) {
            case 1: f.ctx.startupActive=true; break;
            case 2: ++f.s.frame.earlyReserve; break;
            case 3: --f.i.queueDepth; break;
            case 4: f.s.frame.earlySince=0; break;
            case 5: f.s.frame.leadMs=38; break;
            case 6: f.ctx.lateRefillSince=1; break;
            }
            f.Hold(175,129.007,true);
            Assert::AreEqual(0.0,f.policy.Baseline());
            f.Hold(45,129.007);
            if (fault) {Assert::AreEqual(0.0,f.policy.Baseline()); continue;}
            Assert::AreEqual(145.690,f.policy.Baseline(),0.002);
            f.ctx.repeatPrepared=false;
            f.Hold(1,129.007,true);
            f.ctx.repeatPrepared=true;
            f.Hold(5,129.007);
            Assert::IsTrue(f.Step(129.007,true).action==AlphaCadenceAction::Repeat && f.Recheck());
            f.Hold(6,129.007);
            f.s.frame.leadMs+=16.683;
            Assert::IsTrue(f.Step(145.690).lastVerificationSucceeded);
            f.Hold(360,145.690,true);
        }
    }

    TEST_METHOD(ObserverOnlyGapRearmsBothDirectionsAfterFreshDirectProgress) {
        for (int direction : {-1,1}) for (int fault=0;fault<=6;++fault) {
            Feed f; f.ctx.monitor=11; f.ctx.format=2; f.Learn();
            const double age=116-direction*16.68;
            f.Hold(6,age);
            f.s.counts.fresh=false;
            f.Hold(12,age,true);
            f.s.counts.fresh=true;
            ++f.s.counts.gaps;
            if (fault==1) ++f.s.counts.held;
            if (fault==2) ++f.s.counts.discarded;
            if (fault==3) ++f.s.counts.repeated;
            if (fault==4) f.ctx.startupActive=true;
            f.Hold(1,age,true);
            if (fault!=5) f.s.frame.phaseSince=f.s.frame.screen;
            f.Hold(45,age,true);
            if (fault==6) f.s.frame.phaseSince=f.s.frame.screen;
            f.Hold(25,age);
            const auto d=f.Step(age,true);
            if (fault) Assert::IsTrue(d.action==AlphaCadenceAction::None);
            else {
                Assert::IsTrue(int(d.action)==direction && d.diagnostic.sceneAuthorized && f.Recheck());
                f.Hold(6,age);
                Assert::IsTrue(f.Step(116).lastVerificationSucceeded);
            }
        }
    }

    TEST_METHOD(InterruptedSceneStepNeedsNewIndependentEvidenceAndNewCut) {
        for (const bool drop : {false,true}) {
            Feed f; f.Learn();
            const double age=drop ? 168.93 : 95.0;
            const auto action=drop ? AlphaCadenceAction::Drop : AlphaCadenceAction::Repeat;
            f.Hold(6,age);
            Assert::IsTrue(f.Step(age,true).action==action);
            f.s.counts.gaps+=19;
            const auto lost=f.Step(age,true);
            Assert::IsTrue(lost.verificationCompleted && !lost.lastVerificationSucceeded &&
                !lost.lastVerificationValid && lost.verificationAction==action);
            Assert::IsFalse(f.policy.RepeatQueued());
            f.Hold(300,age,true); // no per-refresh proof
            f.s.frame.phaseSince=f.s.frame.screen;
            f.Hold(120,age,true);
            ++f.s.counts.gaps; // restart qualification
            f.Hold(120,age,true);
            ++f.s.counts.held;
            f.Hold(120,age,true);
            f.Hold(1,age+8,true);
            f.Hold(170,age,true);
            f.Hold(60,age);
            Assert::IsTrue(std::abs(f.policy.Baseline()-116)<0.001);
            --f.i.sceneEventId;
            Assert::IsTrue(f.Step(age,true).action==AlphaCadenceAction::None);
            Assert::IsTrue(f.Step(age,true).action==action);
            ++f.s.counts.gaps;
            f.Hold(480,age,true); // no chain of ambiguous attempts
            f.Hold(240,116,true); // independently return to the resting band
            f.Hold(6,age);
            Assert::IsTrue(f.Step(age,true).action==action);
        }
    }
    TEST_METHOD(RecoveredTimingNeverReplaysACompletedStep) {
        Feed f; f.Learn();
        f.Hold(6,133);
        Assert::IsTrue(f.Step(133,true).action==AlphaCadenceAction::Drop);
        ++f.s.counts.gaps;
        f.s.frame.phaseSince=f.s.frame.screen;
        f.Hold(440,116,true);
        f.Hold(6,102);
        Assert::IsTrue(f.Step(102,true).action==AlphaCadenceAction::Repeat);
        f.Hold(6,102);
        Assert::IsTrue(f.Step(118.683).lastVerificationSucceeded);
    }
    TEST_METHOD(StatsClearPreservesTargetButCancelsEvidenceWithoutArmingStartup) {
        Feed f; f.Learn();
        f.Hold(6,133);
        f.s.counts.cutoff=f.ctx.now-50000;
        f.Hold(160,133,true);
        Assert::IsTrue(f.policy.Baseline()==116 && !f.policy.PreparingDrop());
        f.Hold(80,133);
        Assert::IsTrue(f.Step(133,true).action==AlphaCadenceAction::Drop);
    }
    TEST_METHOD(ShortCompositionDetourDoesNotTurnExtraRefreshIntoANewReference) {
        Feed f; f.Learn(); f.Hold(80,118.48);
        ++f.s.counts.gaps; f.s.frame.mode=4; f.Hold(80,123.06,true);
        ++f.s.counts.gaps; f.s.frame.mode=3; f.Hold(160,135.29,true);
        f.Hold(70,135.29);
        Assert::IsTrue(f.Step(135.29,true).action==AlphaCadenceAction::Drop);
        f.Hold(6,135.29);
        Assert::IsTrue(f.Step(118.60).lastVerificationSucceeded);
        f.Hold(600,118.60,true);
    }
    TEST_METHOD(StartupAtFiveDoesNotStallLearningOrSpendTheFourFrameReserve) {
        Feed f;
        f.i.queueDepth=5; f.i.oldestQueuedAgeMs=56;
        f.Hold(180,150.17,true);
        Assert::IsTrue(!f.policy.Baseline());
        f.i.oldestQueuedAgeMs=78;
        f.Hold(100,150.18,true);
        Assert::IsTrue(!f.policy.Baseline());
        f.Hold(90,150.19);
        Assert::IsTrue(std::abs(f.policy.Baseline()-133.5)<0.1);
        Assert::IsTrue(f.Step(150.2,true).action==AlphaCadenceAction::Drop);
        f.Hold(6,150.2);
        f.i.queueDepth=4; f.i.oldestQueuedAgeMs=59;
        Assert::IsTrue(f.Step(133.52).lastVerificationSucceeded);
        f.Hold(1500,133.6,true);
    }
    TEST_METHOD(LgLongShotStillAllowsTheFirstFreshCutAfterCrossingOneAndAQuarterFrames) {
        Feed f;
        f.i.displayRateHz=59.95055;
        f.i.captureRateHz=59.94103;
        f.Hold(20,122.402);
        // LG 17:47:16..17:48:42. The last cut was too early. The next one
        // followed a continuous shot through -1.25 frames at source 27300.
        f.Hold(1,115.1,true);
        for (int n=1;n<=5120;++n)
            Assert::IsTrue(f.Step(115.1-(115.1-101.579)*n/5120.0).action==AlphaCadenceAction::None);
        f.Hold(85,101.4);
        const auto cut=f.Step(101.35,true);
        Assert::IsTrue(cut.phaseFrames < -1.25 && cut.action==AlphaCadenceAction::Repeat &&
            !cut.deadlineFallback && cut.diagnostic.sceneAuthorized);
        f.Hold(6,101.35,true);
        Assert::IsTrue(f.Step(118.03).lastVerificationSucceeded);
        f.Hold(640,118.03,true);
    }
    TEST_METHOD(RepeatCatchupRequiresANewVerifiedCutPerStepAndHonoursNaturalHolds) {
        Feed f; f.Hold(20,122.402);
        f.Hold(30,76.2);
        ++f.s.counts.held;
        f.Hold(160,92.88,true);
        f.Hold(80,92.88);
        f.ctx.spaceForRepeat=false;
        f.Hold(5,92.88,true);
        f.ctx.spaceForRepeat=true;
        f.i.queueDepth=5;
        f.Hold(5,92.88,true);
        f.i.queueDepth=4;
        Assert::IsTrue(f.Step(92.88,true).action==AlphaCadenceAction::Repeat);
        f.Hold(6,92.88,true);
        Assert::IsTrue(f.Step(109.56).lastVerificationSucceeded);
        f.Hold(280,109.56,true);
        f.Hold(50,109.56);
        --f.i.sceneEventId; // reuse the last cut after the cooldown
        f.Hold(1,109.56,true);
        Assert::IsTrue(f.Step(109.56,true).action==AlphaCadenceAction::Repeat);
        f.Hold(6,109.56,true);
        Assert::IsTrue(f.Step(126.24).lastVerificationSucceeded);
        f.Hold(400,126.24,true);
    }
    TEST_METHOD(ImplausibleDriftAndUnverifiedRepeatsDoNotAuthorizeMoreSteps) {
        Feed f; f.Learn();
        f.Hold(400,56,true);
        f.Hold(400,176,true);
        f.Hold(2,78,true);
        Assert::IsTrue(f.Step(78,true).action==AlphaCadenceAction::Repeat);
        f.Hold(480,78,true);
        f.Hold(480,104,true);
    }
    TEST_METHOD(AccumulatedWholeFramesRequireDistinctCutsAndAPositiveVerificationForEach) {
        Feed f; f.Learn();
        f.Hold(180,118.478);
        f.s.frame.mode=4; ++f.s.counts.gaps; f.Hold(80,123.059,true);
        f.s.frame.mode=3; ++f.s.counts.gaps; f.Hold(280,135.286);
        f.s.frame.mode=4; ++f.s.counts.gaps; ++f.s.counts.held; f.Hold(45,149.058,true);
        f.s.frame.mode=3; ++f.s.counts.gaps; f.Hold(240,152.467);
        f.s.frame.mode=4; ++f.s.counts.gaps; ++f.s.counts.held; f.Hold(290,165.017,true);
        f.s.frame.mode=3; ++f.s.counts.gaps; f.Hold(260,169.34);
        double age=169.34;
        for(int step=0; step<3; ++step) {
            Assert::IsTrue(f.Step(age,true).action==AlphaCadenceAction::Drop);
            f.Hold(6,age,true);
            age-=16.683;
            Assert::IsTrue(f.Step(age).lastVerificationSucceeded);
            f.Hold(290,age,true);
            f.Hold(24,age);
        }
        f.Hold(2000,age,true);
    }
    TEST_METHOD(BatchedReportsDoNotRebaseDriftOrAllowAnOldCut) {
        Feed f; f.Learn(); f.Hold(4,129);
        // Stop publishing for four seconds while sources keep advancing.
        for(int n=0;n<240;++n) {
            auto a=f.Step(129,n>=30,false);
            Assert::IsTrue(a.action==AlphaCadenceAction::None);
        }
        Assert::IsTrue(std::abs(f.policy.Baseline()-116)<0.01);
        f.Hold(160,129,true);
        f.Hold(90,129);
        Assert::IsTrue(std::abs(f.policy.Baseline()-116)<0.01);
        Assert::IsTrue(f.Step(129,true).action==AlphaCadenceAction::Drop);
        f.Hold(6,129);
        Assert::IsTrue(f.Step(112.32).lastVerificationSucceeded);
        f.Hold(600,112.32,true);
    }
    TEST_METHOD(DriftCanAccumulateOverAnHourWithIntermittentReports) {
        Feed f; f.Learn();
        for (int n=0;n<216000;++n) {
            // One 16.68 ms period of clock error per hour. A new
            // observation every eight sources and a cut every two seconds.
            const double age=116+16.68*n/216000.0;
            auto d=f.Step(age,n%120==0,n%8==0);
            if (d.action != AlphaCadenceAction::None) {
                Assert::IsTrue(d.action==AlphaCadenceAction::Drop && n>=140400 && n<=140640);
                f.Hold(6,age);
                Assert::IsTrue(f.Step(age-16.68).lastVerificationSucceeded);
                f.Hold(900,age-16.68,true);
                return;
            }
        }
        Assert::Fail(L"No correction at a cut after measured drift.");
    }
    TEST_METHOD(PersistentModeChangeOrNewLiveStartRelearns) {
        Feed f; f.Learn();
        f.s.frame.mode=4; f.Hold(600,133,true);
        Assert::IsTrue(f.policy.Baseline()==133);
        f.ctx.liveStart=f.s.counts.cutoff=f.ctx.now;
        f.Hold(200,116,true);
        Assert::IsTrue(f.policy.Baseline()==116);
    }
};
}
