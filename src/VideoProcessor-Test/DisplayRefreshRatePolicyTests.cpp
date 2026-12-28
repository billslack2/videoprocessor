#include "pch.h"
#include "CppUnitTest.h"

#include <DisplayRefreshRatePolicy.h>
#include <DisplayModeTarget.h>

#include <limits>
#include <algorithm>

using namespace Microsoft::VisualStudio::CppUnitTestFramework;

namespace Tests
{
	TEST_CLASS(DisplayRefreshRatePolicyTests)
	{
	public:
        TEST_METHOD(FilmFiPreferDoubleRequiresTheRightRateFamilyBeforeAuto)
        {
            using F=FilmFiRefreshMode;
            using R=DisplayRefreshRational;
            const R fractional{24000,1001},ntsc{60000,1001},doubled{48000,1001};
            const std::vector<R> all{{24,1},{48,1},{50,1},{60,1},ntsc,doubled};
            for(const auto input:FilmFiInputs) {
                const auto ranked=RankDisplayRefreshModesForInput(input,false,all,F::PreferDouble);
                Assert::IsTrue(!ranked.empty() && ranked.front().doubledRate);
                Assert::IsTrue(DisplayRefreshRatesExactlyEqual(ranked.front().selected,
                    {input.numerator*2,input.denominator}));
                Assert::IsTrue(std::count_if(ranked.begin(),ranked.end(),[&](const auto& candidate) {
                    return DisplayRefreshRatesExactlyEqual(candidate.selected,ranked[0].selected);
                })==1);
            }
            auto first=[](R input,const std::vector<R>& available) {
                return RankDisplayRefreshModesForInput(input,false,available,F::PreferDouble).at(0).selected;
            };
            Assert::IsTrue(DisplayRefreshRatesExactlyEqual(first(fractional,{{48,1},ntsc}),ntsc));
            Assert::IsTrue(DisplayRefreshRatesExactlyEqual(first({24,1},{doubled,{60,1}}),{60,1}));
            Assert::IsTrue(DisplayRefreshRatesExactlyEqual(first({23976,1000},all),doubled));
            Assert::IsTrue(DisplayRefreshRatesExactlyEqual(first({24,1},{{60,1},{48001,1000}}),{48001,1000}));
            Assert::IsTrue(DisplayRefreshRatesExactlyEqual(first(fractional,{fractional}),fractional));
            Assert::IsTrue(DisplayRefreshRatesExactlyEqual(first({60,1},all),{60,1}));
            Assert::IsTrue(DisplayRefreshRatesExactlyEqual(first({24,1},all),{48,1}));
            for(const char* preference:{"prefer_2x","advanced"})
                Assert::IsTrue(FilmFiSportsRefreshMode(ntsc,false,preference)==F::Off);
        }

        TEST_METHOD(FilmFiAdvancedRespectsRastersAvailabilityOrderAndAuto)
        {
            const DisplayOutputMode primary{1920,1080,{48,1}},backup{3840,2160,{50,1}},
                uhd{3840,2160,{48,1}},automatic{3840,2160,{60,1}};
            FilmFiRefreshRequest request=FilmFiRefreshMode::Advanced;
            request.preferred=primary;
            request.fallback=backup;
            const std::vector<DisplayOutputMode> all{automatic,uhd,backup,primary};
            const auto ranked=RankDisplayOutputModesForInput({24,1},false,all,all,request);
            Assert::IsTrue(ranked.size()==4 && DisplayOutputModesExactlyEqual(ranked[0].mode,primary) &&
                DisplayOutputModesExactlyEqual(ranked[1].mode,backup) &&
                DisplayOutputModesExactlyEqual(ranked[2].mode,automatic));
            const auto native=RankNativeDisplayModes({24,1},false,{60,1},3840,2160,all,request);
            Assert::IsTrue(native.size()==3 && DisplayOutputModesExactlyEqual(native[0].mode,backup));
            const auto absent=RankDisplayOutputModesForInput({24,1},false,all,{automatic,backup},request);
            Assert::IsTrue(absent.size()==2 && DisplayOutputModesExactlyEqual(absent[0].mode,backup));
            const auto restricted=RankDisplayOutputModesForInput({24,1},false,{uhd,automatic},all,request);
            Assert::IsTrue(restricted.size()==2 && DisplayOutputModesExactlyEqual(restricted[0].mode,automatic));
            const auto desktop=RankDisplayRefreshModesForInput({24,1},false,{{60,1},{50,1},{48,1}},request);
            Assert::IsTrue(desktop.size()==3 && desktop[0].selected.numerator==48 &&
                desktop[1].selected.numerator==50 && desktop[2].selected.numerator==60);
            request.fallback=primary;
            Assert::IsTrue(RankDisplayOutputModesForInput({24,1},false,all,all,request).size()==4);
            Assert::IsTrue(RankDisplayRefreshModesForInput({30,1},true,{{60,1},{48,1}},request).front().selected.numerator==60);
        }

        TEST_METHOD(FilmFiBestMatchesBroadcastAndIntegerInputsBeforeNormalFallback)
        {
            using F=FilmFiRefreshMode;
            using R=DisplayRefreshRational;
            const R film{24000,1001},ntsc{60000,1001},sixty{60,1};
            const std::vector<R> modes{{24,1},film,sixty,{50,1},{48,1},ntsc};
            auto first=[&](R input,bool fields=false,F mode=F::Best) {
                const auto ranked=RankDisplayRefreshModesForInput(input,fields,modes,mode);
                Assert::IsFalse(ranked.empty());
                return ranked.front().selected;
            };
            Assert::IsTrue(DisplayRefreshRatesExactlyEqual(first(film),ntsc));
            Assert::IsTrue(DisplayRefreshRatesExactlyEqual(first({23976,1000}),ntsc));
            Assert::IsTrue(DisplayRefreshRatesExactlyEqual(first({24,1}),sixty));
            Assert::IsTrue(DisplayRefreshRatesExactlyEqual(first({25,1}),{50,1}));
            Assert::IsTrue(DisplayRefreshRatesExactlyEqual(first({30000,1001}),ntsc));
            Assert::IsTrue(DisplayRefreshRatesExactlyEqual(first({30,1}),sixty));
            Assert::IsTrue(DisplayRefreshRatesExactlyEqual(first({50,1}),{50,1}));
            Assert::IsTrue(DisplayRefreshRatesExactlyEqual(first({24,1},true),{48,1}));
            Assert::IsTrue(DisplayRefreshRatesExactlyEqual(first(film,false,F::Off),film));
            Assert::IsTrue(DisplayRefreshRatesExactlyEqual(first(ntsc),ntsc));
            Assert::IsTrue(RankDisplayRefreshModesForInput({0,0},false,modes,F::Best).empty());
            const auto limited=RankDisplayRefreshModesForInput(film,false,{film,{48,1},{75,1}},F::Best);
            Assert::IsTrue(limited.size()==2 && limited.front().selected.numerator==48 &&
                DisplayRefreshRatesExactlyEqual(limited.back().selected,film));
            const auto one=RankDisplayRefreshModesForInput(film,false,{film,{75,1},{120,1}},F::Best);
            Assert::IsTrue(one.size()==1 && DisplayRefreshRatesExactlyEqual(one.front().selected,film));
        }

        TEST_METHOD(FilmFiSportsMatchesNativeTimingWithoutRetargetingOtherSignals)
        {
            using F=FilmFiRefreshMode;
            using R=DisplayRefreshRational;
            const R ntsc{60000,1001},sixty{60,1},wire{59941,1000};
            const std::vector<DisplayOutputMode> modes{
                {3840,2160,sixty},{3840,2160,wire},{3840,2160,{24,1}},{3840,2160,{50,1}}};
            for (auto input : {ntsc,sixty,wire}) {
                const auto best=FilmFiSportsRefreshMode(input,false,"best");
                Assert::IsTrue(best==F::Off);
                const auto ranked=RankNativeDisplayModes(input,false,{24,1},3840,2160,modes,best);
                const R target=input.numerator==60?sixty:wire;
                Assert::IsTrue(!ranked.empty() &&
                    DisplayRefreshRatesExactlyEqual(ranked.front().mode.refreshRate,target));
                Assert::IsTrue(FilmFiSportsRefreshMode(input,false,"59.94")==F::Fixed5994);
                Assert::IsTrue(FilmFiSportsRefreshMode(input,false,"60")==F::Fixed60);
                Assert::IsTrue(FilmFiSportsRefreshMode(input,true,"60")==F::Off);
            }
            for (auto input : std::vector<R>{{},{60,0},{24000,1001},{24,1},{25,1},{30000,1001},
                    {30,1},{50,1},{120,1}}) {
                for (auto choice : {"best","59.94","60"})
                    Assert::IsTrue(FilmFiSportsRefreshMode(input,false,choice)==F::Off);
            }
            const auto film=RankNativeDisplayModes({24,1},false,ntsc,3840,2160,modes,
                FilmFiSportsRefreshMode({24,1},false,"60"));
            Assert::IsTrue(!film.empty() && film.front().mode.refreshRate.numerator==24);
        }

        TEST_METHOD(FilmFiBestUsesOnlyAvailableTimingAtTheSelectedRaster)
        {
            using F=FilmFiRefreshMode;
            const DisplayRefreshRational film{24000,1001},ntsc{60000,1001};
            const std::vector<DisplayOutputMode> inventory{
                {3840,2160,{24,1}},{3840,2160,{50,1}},{3840,2160,{60,1}},
                {3840,2160,{23976,1000}},{3840,2160,{59941,1000}},{3840,2160,film},
                {1920,1080,ntsc}};
            const auto native=RankNativeDisplayModes(film,false,film,3840,2160,inventory,F::Best);
            Assert::IsTrue(!native.empty() && native.front().mode.width==3840 &&
                native.front().mode.refreshRate.numerator==59941);
            const auto advanced=RankDisplayOutputModesForInput(film,false,
                {inventory[5],inventory[2],{3840,2160,ntsc}},inventory,F::Best);
            Assert::IsTrue(advanced.size()==2 && advanced[0].mode.refreshRate.numerator==60);
            const auto only=RankDisplayOutputModesForInput(film,false,{inventory[0]},inventory,F::Best);
            Assert::IsTrue(only.size()==1 && only[0].mode.refreshRate.numerator==24);
        }

        TEST_METHOD(FilmFiFixedIsStableAcrossInputsAndNeverSubstitutesTheOtherFamily)
        {
            using F=FilmFiRefreshMode;
            using R=DisplayRefreshRational;
            const R ntsc{60000,1001},sixty{60,1};
            for(const auto input:std::vector<R>{{24000,1001},{24,1},{25,1},{30000,1001},{50,1},ntsc,sixty}) {
                for(bool fields:{false,true}) {
                    for(auto mode:{F::Fixed5994,F::Fixed60}) {
                        const auto rate=mode==F::Fixed5994?ntsc:sixty;
                        const auto wrong=mode==F::Fixed5994?sixty:ntsc;
                        const auto choices=RankDisplayRefreshModesForInput(input,fields,
                            {{50,1},ntsc,sixty,{24,1},{48,1}},mode);
                        Assert::IsTrue(choices.size()==1 && DisplayRefreshRatesExactlyEqual(choices[0].selected,rate));
                        Assert::IsTrue(RankDisplayRefreshModesForInput(input,fields,{wrong},mode).empty());
                        Assert::IsTrue(RankNativeDisplayModes(input,fields,wrong,3840,2160,
                            {{3840,2160,wrong},{1920,1080,rate}},mode).empty());
                        Assert::IsTrue(RankDisplayOutputModesForInput(input,fields,{{3840,2160,wrong}},
                            {{3840,2160,wrong},{3840,2160,rate}},mode).empty());
                    }
                }
            }
            const auto rounded=RankDisplayRefreshModesForInput(sixty,false,{{59941,1000},sixty},F::Fixed5994);
            Assert::IsTrue(rounded.size()==1 && rounded.front().selected.numerator==59941);
        }

        TEST_METHOD(FilmFiFixedHandoffComparesWireToWireAcrossRoundedPathRates)
        {
            const DisplayRefreshRational film{24000,1001}, menu{60000,1001}, wire{59941,1000};
            const auto mode=FilmFiRefreshMode::Fixed5994;
            Assert::IsTrue(SameRefreshSession(film,menu,wire,FixedHandoffSignalRate(menu,wire),true,mode));
            Assert::IsFalse(SameRefreshSession(film,menu,wire,FixedHandoffSignalRate(wire,menu),true,mode));
            Assert::IsFalse(SameRefreshSession(film,menu,wire,FixedHandoffSignalRate({60,1},wire),true,mode));
            Assert::IsFalse(SameRefreshSession(film,menu,wire,FixedHandoffSignalRate({},wire),true,mode));
        }

        TEST_METHOD(FilmFiFixedHandoffRequiresMatchingActualRateAndSamePhysicalOutput)
        {
            using F=FilmFiRefreshMode;
            const DisplayRefreshRational film{24000,1001},menu{60000,1001},observed{59941,1000};
            Assert::IsTrue(SameRefreshSession(film,menu,observed,observed,true,F::Fixed5994));
            Assert::IsFalse(SameRefreshSession(film,menu,observed,observed,false,F::Fixed5994));
            Assert::IsFalse(SameRefreshSession(film,menu,observed,menu,true,F::Fixed5994));
            Assert::IsFalse(SameRefreshSession(film,menu,observed,observed,true,F::Fixed60));
            Assert::IsFalse(SameRefreshSession(film,menu,observed,observed,true,F::Best));
            Assert::IsFalse(SameRefreshSession(film,{},observed,observed,true,F::Fixed5994));
        }

        TEST_METHOD(NativeOutputUsesTheBoundDisplayPreferenceAtTvAndFilmRates)
        {
            const std::vector<DisplayOutputMode> modes{
                {7680,4320,{60,1}}, {4096,2160,{24000,1001}}, {2560,1440,{75,1}},
                {3840,2160,{60,1}}, {3840,2160,{59941,1000}}, {3840,2160,{24000,1001}},
                {2560,1440,{59951,1000}}};
            const DisplayRefreshRational current{59941,1000};
            for (auto rate : {DisplayRefreshRational{60000,1001}, DisplayRefreshRational{24000,1001}})
            {
                const auto choices = RankNativeDisplayModes(rate, false, current, 3840, 2160, modes);
                Assert::IsTrue(!choices.empty());
                for (const auto& choice : choices)
                    Assert::IsTrue(choice.mode.width == 3840 && choice.mode.height == 2160);
                Assert::IsTrue(DisplayRefreshRatesEquivalentForRestore(choices.front().mode.refreshRate, rate));
            }
            const auto lg = RankNativeDisplayModes({24000,1001}, false, {59951,1000}, 2560, 1440, modes);
            Assert::IsTrue(lg.size()==1 && lg.front().mode.width==2560 &&
                lg.front().mode.refreshRate.numerator==59951);
            Assert::IsTrue(RankNativeDisplayModes(current,false,current,0,0,modes).empty());
            Assert::IsTrue(RankNativeDisplayModes(current,false,current,1920,1080,modes).empty());
            Assert::IsTrue(RankNativeDisplayModes({24000,1001},false,current,3840,2160,
                {{3840,2160,{75,1}}}).empty());
        }

        TEST_METHOD(NativeOutputRequiresMatchingDesktopAndWireEvenWhenRefreshAlreadyMatches)
        {
            const DisplayOutputModeState scaled{2560,1440,3840,2160,{59941,1000},DisplayOutputScan::Progressive,true};
            const DisplayOutputModeState nativeMode{3840,2160,3840,2160,{60000,1001},DisplayOutputScan::Progressive,true};
            Assert::IsTrue(DisplayOutputModePrefersGdi(scaled, nativeMode));
            Assert::IsFalse(DisplayOutputModePrefersGdi(nativeMode, scaled));
            Assert::IsFalse(DisplayOutputModeMatches(nativeMode, scaled));
            Assert::IsFalse(DisplayOutputModeMatches(scaled, nativeMode));
            DisplayOutputModeVerifier verifier(nativeMode);
            Assert::IsFalse(verifier.Observe(true, scaled));
            Assert::IsFalse(verifier.Observe(true, nativeMode));
            Assert::IsTrue(verifier.Observe(true, nativeMode));
        }

        TEST_METHOD(KeepOnlyDedicatedAutomaticRefreshWithRestoreOwnership)
        {
            using Mode = RefreshRateSwitchMode;
            Assert::IsTrue(MayKeepDedicatedRefresh(Mode::Always, false, true, true));
            Assert::IsFalse(MayKeepDedicatedRefresh(Mode::Never, false, true, true));
            Assert::IsFalse(MayKeepDedicatedRefresh(Mode::FullscreenOnly, false, true, true));
            Assert::IsFalse(MayKeepDedicatedRefresh(Mode::Always, true, true, true));
            Assert::IsFalse(MayKeepDedicatedRefresh(Mode::Always, false, false, true));
            Assert::IsFalse(MayKeepDedicatedRefresh(Mode::Always, false, true, false));
        }

        TEST_METHOD(ShutdownOrLostContinuityAlwaysRestoresRefresh)
        {
            Assert::IsTrue(IsTemporaryDisplayHandoff(true,true,true,true,false));
            Assert::IsFalse(IsTemporaryDisplayHandoff(true,true,true,true,true));
            Assert::IsFalse(IsTemporaryDisplayHandoff(false,true,true,true,false));
            Assert::IsFalse(IsTemporaryDisplayHandoff(true,false,true,true,false));
            Assert::IsFalse(IsTemporaryDisplayHandoff(true,true,false,true,false));
            Assert::IsFalse(IsTemporaryDisplayHandoff(true,true,true,false,false));
        }

        TEST_METHOD(RefreshHandoffKeepsExactSourceAndVerifiedPhysicalOutput)
        {
            const DisplayRefreshRational film{24000,1001}, actual{23976,1000}, desktop{59941,1000};
            Assert::IsTrue(SameRefreshSession(film,{48000,2002},actual,{2997,125},true));
            Assert::IsFalse(SameRefreshSession(film,{24,1},actual,actual,true));
            Assert::IsFalse(SameRefreshSession(film,film,actual,desktop,true));
            Assert::IsFalse(SameRefreshSession(film,film,actual,actual,false));
            Assert::IsFalse(SameRefreshSession(film,film,{}, {},true));
        }

		static DisplayRefreshRateInput StableInput(
			double candidateRateHz,
			double nominalRateHz)
		{
			DisplayRefreshRateInput input;
			input.candidateRateHz = candidateRateHz;
			input.rawWaitRateHz = candidateRateHz;
			input.nominalRateHz = nominalRateHz;
			input.minimumWaitIntervalMs = 1000.0 / nominalRateHz * 0.98;
			input.maximumWaitIntervalMs = 1000.0 / nominalRateHz * 2.05;
			input.compensatedIntervals = 1800;
			input.rawWaitIntervals = 1798;
			input.startupObservationSeconds = 2.0;
			input.readinessObservationSeconds = 10.0;
			input.fresh = true;
			input.stable = true;
			return input;
		}

		static int Decision(DisplayRefreshRateDecision value)
		{
			return static_cast<int>(value);
		}

		static int Reason(DisplayRefreshRateReason value)
		{
			return static_cast<int>(value);
		}

		TEST_METHOD(AcceptsClean23976WithoutSnappingPrecision)
		{
			const auto result =
				EvaluateDisplayRefreshRate(StableInput(23.976431, 23.976));

			Assert::AreEqual(Decision(DisplayRefreshRateDecision::Accepted),
				Decision(result.decision));
			Assert::AreEqual(23.976431, result.selectedRateHz, 0.0000001);
		}

		TEST_METHOD(AcceptsClean5994And60Families)
		{
			const auto fractional =
				EvaluateDisplayRefreshRate(StableInput(59.940539, 59.941));
			const auto integer =
				EvaluateDisplayRefreshRate(StableInput(60.000137, 60.0));

			Assert::AreEqual(Decision(DisplayRefreshRateDecision::Accepted),
				Decision(fractional.decision));
			Assert::AreEqual(Decision(DisplayRefreshRateDecision::Accepted),
				Decision(integer.decision));
		}

		TEST_METHOD(AcceptsExplainedSchedulerGapsWithoutSnapping)
		{
			auto input = StableInput(59.94091, 59.941);
			input.rawWaitRateHz = 57.942955;
			input.minimumWaitIntervalMs = 16.584;
			input.maximumWaitIntervalMs = 49.559;
			input.compensatedIntervals = 1275;
			input.rawWaitIntervals = 1232;

			const auto result = EvaluateDisplayRefreshRate(input);

			Assert::AreEqual(Decision(DisplayRefreshRateDecision::Accepted),
				Decision(result.decision));
			Assert::AreEqual(59.94091, result.selectedRateHz, 0.0000001);
		}

		TEST_METHOD(StartupWithoutSamplesWarmsInsteadOfSelectingZero)
		{
			DisplayRefreshRateInput input;
			input.nominalRateHz = 23.976;

			const auto result = EvaluateDisplayRefreshRate(input);

			Assert::AreEqual(Decision(DisplayRefreshRateDecision::Warming),
				Decision(result.decision));
			Assert::AreEqual(0.0, result.selectedRateHz);
		}

		TEST_METHOD(UnstableCandidateRemainsInWarmup)
		{
			auto input = StableInput(59.9405, 59.941);
			input.stable = false;

			const auto result = EvaluateDisplayRefreshRate(input);

			Assert::AreEqual(Decision(DisplayRefreshRateDecision::Warming),
				Decision(result.decision));
			Assert::AreEqual(Reason(DisplayRefreshRateReason::Stabilizing),
				Reason(result.reason));
			Assert::IsTrue(result.readinessValidated);
			Assert::IsTrue(result.startupValidated);
			Assert::AreEqual(59.9405, result.startupRateHz, 0.0000001);
			Assert::AreEqual(59.9405, result.readinessRateHz, 0.0000001);
		}

		TEST_METHOD(RejectedCandidateCannotBecomeAnOutputReadinessSignal)
		{
			auto input = StableInput(59.9405, 23.976);
			input.rawWaitRateHz = 59.9405;
			input.stable = false;

			const auto result = EvaluateDisplayRefreshRate(input);

			Assert::AreEqual(Decision(DisplayRefreshRateDecision::Quarantined),
				Decision(result.decision));
			Assert::IsFalse(result.readinessValidated);
			Assert::AreEqual(0.0, result.readinessRateHz);
		}

		TEST_METHOD(ShortObservationCannotBecomeAnOutputReadinessSignal)
		{
			auto input = StableInput(59.9405, 59.941);
			input.stable = false;
			input.readinessObservationSeconds = 9.999;

			const auto result = EvaluateDisplayRefreshRate(input);

			Assert::AreEqual(Decision(DisplayRefreshRateDecision::Warming),
				Decision(result.decision));
			Assert::IsFalse(result.readinessValidated);
			Assert::AreEqual(0.0, result.readinessRateHz);
		}

		TEST_METHOD(IncidentStyleDoubleRateIsQuarantinedAndRecalculated)
		{
			auto input = StableInput(47.947828, 23.976);
			input.rawWaitRateHz = 23.928594;
			input.minimumWaitIntervalMs = 23.374;
			input.maximumWaitIntervalMs = 81.932;
			input.compensatedIntervals = 567;
			input.rawWaitIntervals = 283;
			input.stable = false;

			const auto result = EvaluateDisplayRefreshRate(input);

			Assert::AreEqual(Decision(DisplayRefreshRateDecision::Quarantined),
				Decision(result.decision));
			Assert::AreEqual(Reason(DisplayRefreshRateReason::HarmonicMismatch),
				Reason(result.reason));
			Assert::IsTrue(result.shouldRecalculate);
			Assert::AreEqual(0.0, result.selectedRateHz);
		}

		TEST_METHOD(NumericalStabilityCannotBlessHarmonicCandidate)
		{
			auto input = StableInput(47.952291, 23.976);
			input.rawWaitRateHz = 23.971201;
			input.minimumWaitIntervalMs = 23.374;
			input.maximumWaitIntervalMs = 81.932;
			input.compensatedIntervals = 4881;
			input.rawWaitIntervals = 2440;

			const auto result = EvaluateDisplayRefreshRate(input);

			Assert::AreEqual(Decision(DisplayRefreshRateDecision::Quarantined),
				Decision(result.decision));
			Assert::AreEqual(Reason(DisplayRefreshRateReason::HarmonicMismatch),
				Reason(result.reason));
		}

		TEST_METHOD(StaleAndNonFiniteCandidatesFailClosed)
		{
			auto stale = StableInput(59.94, 59.941);
			stale.fresh = false;
			auto invalid = stale;
			invalid.fresh = true;
			invalid.candidateRateHz =
				std::numeric_limits<double>::quiet_NaN();

			const auto staleResult = EvaluateDisplayRefreshRate(stale);
			const auto invalidResult = EvaluateDisplayRefreshRate(invalid);

			Assert::AreEqual(Decision(DisplayRefreshRateDecision::Unavailable),
				Decision(staleResult.decision));
			Assert::AreEqual(Decision(DisplayRefreshRateDecision::Quarantined),
				Decision(invalidResult.decision));
		}

		TEST_METHOD(RealRefreshChangeRejectsOldRateThenAcceptsNewRate)
		{
			auto oldInput = StableInput(59.9405, 23.976);
			oldInput.rawWaitRateHz = 59.9405;
			const auto oldResult = EvaluateDisplayRefreshRate(oldInput);
			const auto newResult =
				EvaluateDisplayRefreshRate(StableInput(23.9763, 23.976));

			Assert::AreEqual(Decision(DisplayRefreshRateDecision::Quarantined),
				Decision(oldResult.decision));
			Assert::IsTrue(oldResult.shouldRecalculate);
			Assert::AreEqual(Decision(DisplayRefreshRateDecision::Accepted),
				Decision(newResult.decision));
		}

		TEST_METHOD(ExactRationalComparisonAcceptsEquivalentFractionsOnly)
		{
			Assert::IsTrue(DisplayRefreshRatesExactlyEqual(
				{ 60000, 1001 }, { 120000, 2002 }));
			Assert::IsFalse(DisplayRefreshRatesExactlyEqual(
				{ 60000, 1001 }, { 59940, 1000 }));
			Assert::IsFalse(DisplayRefreshRatesExactlyEqual(
				{ 60000, 0 }, { 60000, 1001 }));
		}

		TEST_METHOD(ModeSelectorPrefersEquivalentExactRational)
		{
			const DisplayRefreshModeSelection selection =
				SelectDisplayRefreshMode({ 24000, 1001 },
					{ { 24, 1 }, { 120000, 5005 }, { 60000, 1000 } });

			Assert::AreEqual(
				static_cast<int>(DisplayRefreshModeSelectionPath::ExactOrClose),
				static_cast<int>(selection.path));
			Assert::AreEqual(120000u, selection.selected.numerator);
			Assert::AreEqual(5005u, selection.selected.denominator);
			Assert::AreEqual(0.0, selection.differenceHz, 0.0000001);
		}

		TEST_METHOD(ModeSelectorUsesClosestInRangeFallback)
		{
			const DisplayRefreshModeSelection selection =
				SelectDisplayRefreshMode({ 24000, 1001 },
					{ { 24, 1 }, { 60, 1 }, { 50, 1 } });

			Assert::AreEqual(
				static_cast<int>(DisplayRefreshModeSelectionPath::ClosestInRange),
				static_cast<int>(selection.path));
			Assert::AreEqual(24u, selection.selected.numerator);
			Assert::AreEqual(1u, selection.selected.denominator);
		}

		TEST_METHOD(ModeSelectorRejectsUnrelatedFallbackFamilies)
		{
			const DisplayRefreshModeSelection selection =
				SelectDisplayRefreshMode({ 24000, 1001 },
					{ { 50, 1 }, { 60, 1 } });

			Assert::AreEqual(
				static_cast<int>(DisplayRefreshModeSelectionPath::None),
				static_cast<int>(selection.path));
		}

		TEST_METHOD(ModeSelectorTiesPreferHigherRefresh)
		{
			const DisplayRefreshModeSelection selection =
				SelectDisplayRefreshMode({ 60, 1 },
					{ { 5999, 100 }, { 6001, 100 } });

			Assert::AreEqual(
				static_cast<int>(DisplayRefreshModeSelectionPath::ExactOrClose),
				static_cast<int>(selection.path));
			Assert::AreEqual(6001u, selection.selected.numerator);
		}

		TEST_METHOD(Progressive25And30PreferNativeBeforeDoubledFallback)
		{
			for (uint32_t rate : {25U,30U})
			{
				const auto modes=RankDisplayRefreshModesForInput({rate,1},false,{{rate*2,1},{rate,1}});
				Assert::AreEqual(size_t(2),modes.size());
				Assert::AreEqual(rate,modes[0].selected.numerator);
				Assert::IsFalse(modes[0].doubledRate);
				Assert::AreEqual(rate*2,modes[1].selected.numerator);
				Assert::IsTrue(modes[1].doubledRate);
			}
		}

		TEST_METHOD(LowRefreshProjectorCanSelectOnlyNativeMode)
		{
			for (uint32_t rate : {25U,30U})
			{
				const auto modes=RankDisplayRefreshModesForInput({rate,1},false,{{24,1},{rate,1}});
				Assert::AreEqual(size_t(1),modes.size());
				Assert::AreEqual(rate,modes[0].selected.numerator);
			}
		}

		TEST_METHOD(UnavailableNativeModeStillUsesDoubledMode)
		{
			for (uint32_t rate : {25U,30U})
			{
				const auto modes=RankDisplayRefreshModesForInput({rate,1},false,{{rate*2,1}});
				Assert::AreEqual(size_t(1),modes.size());
				Assert::AreEqual(rate*2,modes[0].selected.numerator);
				Assert::IsTrue(modes[0].doubledRate);
			}
		}

		TEST_METHOD(FractionalNativeAndFallbackPreserveExactRationals)
		{
			const auto modes=RankDisplayRefreshModesForInput({30000,1001},false,
				{{60,1},{60000,1001},{30,1},{30000,1001},{60000,2002}});
			Assert::AreEqual(size_t(4),modes.size());
			Assert::IsTrue(DisplayRefreshRatesExactlyEqual({30000,1001},modes[0].selected));
			Assert::IsFalse(modes[0].doubledRate);
			Assert::IsFalse(modes[1].doubledRate);
			Assert::IsTrue(DisplayRefreshRatesExactlyEqual({60000,1001},modes[2].selected));
			Assert::IsTrue(modes[2].doubledRate);
			Assert::IsTrue(modes[3].doubledRate);
		}

		TEST_METHOD(InterlacedKeepsFieldRateWithoutHalfRateFallback)
		{
			for (const DisplayRefreshRational input : {DisplayRefreshRational{25,1},{30000,1001},{30,1}})
			{
				const DisplayRefreshRational doubled{input.numerator*2,input.denominator};
				const auto modes=RankDisplayRefreshModesForInput(input,true,{input,doubled});
				Assert::AreEqual(size_t(1),modes.size());
				Assert::IsTrue(DisplayRefreshRatesExactlyEqual(doubled,modes[0].selected));
				Assert::IsTrue(modes[0].doubledRate);
				Assert::IsTrue(RankDisplayRefreshModesForInput(input,true,{input}).empty());
			}
		}

		TEST_METHOD(OtherProgressiveRatesAndUnsupportedFamiliesRemainUnchanged)
		{
			for (const DisplayRefreshRational input : {DisplayRefreshRational{24000,1001},{24,1},{50,1},{60000,1001},{60,1}})
			{
				const auto modes=RankDisplayRefreshModesForInput(input,false,{input,{input.numerator*2,input.denominator}});
				Assert::AreEqual(size_t(1),modes.size());
				Assert::IsFalse(modes[0].doubledRate);
			}
			Assert::IsTrue(RankDisplayRefreshModesForInput({25,1},false,{{24,1},{60,1}}).empty());
			Assert::IsTrue(RankDisplayRefreshModesForInput({30,1},false,{}).empty());
			Assert::IsTrue(RankDisplayRefreshModesForInput({0,1},false,{{60,1}}).empty());
			Assert::IsTrue(RankDisplayRefreshModesForInput({30,0},false,{{60,1}}).empty());
			Assert::IsTrue(RankDisplayRefreshModesForInput({UINT32_MAX,1},true,{{60,1}}).empty());
		}

		// Synthetic CCD snapshots. Target 30 is the re-enumerated Epson,
		// target 20 is a desktop monitor, and target 40 has no usable identity.
		static LONG WINAPI QueryTestDisplay(DISPLAYCONFIG_DEVICE_INFO_HEADER* header)
		{
			if (header->type == DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME)
			{
				auto& name = *reinterpret_cast<DISPLAYCONFIG_TARGET_DEVICE_NAME*>(header);
				if (header->id != 10 && header->id != 20 && header->id != 30) return ERROR_NOT_FOUND;
				wcscpy_s(name.monitorDevicePath, header->id == 20 ? L"desktop-monitor" : L"epson-projector");
				return ERROR_SUCCESS;
			}
			if (header->type == DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME)
			{
				auto& name = *reinterpret_cast<DISPLAYCONFIG_SOURCE_DEVICE_NAME*>(header);
				swprintf_s(name.viewGdiDeviceName, L"DISPLAY%u", header->id);
				return ERROR_SUCCESS;
			}
			return ERROR_NOT_SUPPORTED;
		}

		static DISPLAYCONFIG_PATH_INFO ActivePath(UINT32 source, UINT32 target, UINT32 rate)
		{
			DISPLAYCONFIG_PATH_INFO path{};
			path.sourceInfo.id = source;
			path.targetInfo.id = target;
			path.targetInfo.refreshRate = {rate, 1000};
			return path;
		}

		TEST_METHOD(RestoreFollowsReturningProjectorAndVerifiesItsRateAfterGdiRenumbering)
		{
			auto original = ActivePath(1, 10, 24000);
			const DisplayRefreshRational originalRate{original.targetInfo.refreshRate.Numerator, 1000};
			DisplayModeTarget target;
			Assert::IsTrue(target.Bind(&original, 1, 0, QueryTestDisplay));
			auto desktop = ActivePath(1, 20, 59951);
			size_t index = 99;
			std::wstring source;
			Assert::IsFalse(target.Find(&desktop, 1, index, &source, QueryTestDisplay));
			Assert::AreEqual(size_t(99), index);
			DISPLAYCONFIG_PATH_INFO returned[] = {desktop, ActivePath(3, 30, 59941)};
			Assert::IsTrue(target.Find(returned, 2, index, &source, QueryTestDisplay));
			Assert::AreEqual(size_t(1), index);
			Assert::AreEqual(L"DISPLAY3", source.c_str());
			returned[index].targetInfo.refreshRate = {24000, 1000};
			Assert::AreEqual(UINT32(59951), returned[0].targetInfo.refreshRate.Numerator);
			DisplayRefreshRestoreVerifier verifier(originalRate);
			const auto observe = [&] {
				DISPLAYCONFIG_RATIONAL rate{};
				const bool found = target.Find(returned, 2, index, nullptr, QueryTestDisplay);
				if (found) rate = returned[index].targetInfo.refreshRate;
				return verifier.Observe(found, {rate.Numerator, rate.Denominator});
			};
			Assert::IsFalse(observe());
			// A different panel at exactly 24 Hz cannot complete verification.
			returned[0].targetInfo.refreshRate = {24000, 1000};
			returned[1].targetInfo.id = 40;
			Assert::IsFalse(observe());
			returned[1].targetInfo.id = 30;
			Assert::IsFalse(observe());
			Assert::IsTrue(observe());
		}

		TEST_METHOD(ModeChangeDeclinesUnidentifiedAndAmbiguousTargets)
		{
			DISPLAYCONFIG_PATH_INFO paths[] = {ActivePath(1, 10, 24000), ActivePath(1, 20, 59951)};
			DisplayModeTarget target;
			Assert::IsFalse(target.Bind(paths, 2, 0, QueryTestDisplay));
			Assert::IsTrue(target.Bind(paths, 1, 0, QueryTestDisplay));
			size_t index = 99;
			Assert::IsFalse(target.Find(paths, 2, index, nullptr, QueryTestDisplay));
			paths[1] = ActivePath(3, 30, 24000);
			Assert::IsFalse(target.Find(paths, 2, index, nullptr, QueryTestDisplay));
			paths[1] = ActivePath(1, 20, 24000);
			Assert::IsFalse(target.Bind(paths + 1, 1, 0, QueryTestDisplay));
			auto unknown = ActivePath(1, 40, 24000);
			Assert::IsFalse(target.Bind(&unknown, 1, 0, QueryTestDisplay));
		}

		TEST_METHOD(RestoreEquivalenceAllowsTightDriverRoundingOnly)
		{
			Assert::IsTrue(DisplayRefreshRatesEquivalentForRestore(
				{ 60000, 1001 }, { 59951, 1000 }));
			Assert::IsFalse(DisplayRefreshRatesEquivalentForRestore(
				{ 60000, 1001 }, { 60000, 1000 }));
			Assert::IsFalse(DisplayRefreshRatesEquivalentForRestore(
				{ 60000, 0 }, { 59951, 1000 }));
		}

		TEST_METHOD(RestoreVerificationRequiresConsecutiveEquivalentObservations)
		{
			DisplayRefreshRestoreVerifier verifier({ 60000, 1001 });
			Assert::IsFalse(verifier.Observe(true, { 59951, 1000 }));
			Assert::IsFalse(verifier.Observe(false, {}));
			Assert::AreEqual(0u, verifier.ConsecutiveMatches());
			Assert::IsFalse(verifier.Observe(true, { 120000, 2002 }));
			Assert::IsTrue(verifier.Observe(true, { 59951, 1000 }));
		}

		TEST_METHOD(RefreshSwitchOwnershipExcludesEmbeddedPreview)
		{
			Assert::IsTrue(
				ShouldSwitchRefreshRateForPresentationTarget(false));
			Assert::IsFalse(
				ShouldSwitchRefreshRateForPresentationTarget(true));
		}

		TEST_METHOD(RefreshSwitchModeControlsEmbeddedPresentation)
		{
			Assert::IsFalse(ShouldSwitchRefreshRateForPresentationTarget(false,
				RefreshRateSwitchMode::Never));
			Assert::IsFalse(ShouldSwitchRefreshRateForPresentationTarget(true,
				RefreshRateSwitchMode::FullscreenOnly));
			Assert::IsTrue(ShouldSwitchRefreshRateForPresentationTarget(false,
				RefreshRateSwitchMode::FullscreenOnly));
			Assert::IsTrue(ShouldSwitchRefreshRateForPresentationTarget(true,
				RefreshRateSwitchMode::Always));
		}
		TEST_METHOD(OutputModesReduceDecimalsAndPreserveFractionalFamilies)
		{
			DisplayOutputMode mode;
			std::string error;
			Assert::IsTrue(ParseDisplayOutputMode("3840x2160p23.976", mode, error));
			Assert::AreEqual(3840u, mode.width);
			Assert::IsTrue(DisplayRefreshRatesExactlyEqual({24000,1001}, mode.refreshRate));
			Assert::IsTrue(ParseDisplayOutputMode("1920x1080p59.5", mode, error));
			Assert::AreEqual(119u, mode.refreshRate.numerator);
			Assert::AreEqual(2u, mode.refreshRate.denominator);
			Assert::IsTrue(ParseDisplayOutputMode("1280x720p60000/1001", mode, error));
			Assert::IsTrue(DisplayRefreshRatesExactlyEqual({60000,1001}, mode.refreshRate));
		}

		TEST_METHOD(OutputModesRejectInvalidAndEquivalentDuplicateEntries)
		{
			DisplayOutputMode mode;
			std::string error;
			for (const char* text : {"3840x2160i60", "0x1080p60", "1920x1080p60/0", "1920x1080p59.5000"})
				Assert::IsFalse(ParseDisplayOutputMode(text, mode, error));
			std::vector<DisplayOutputMode> modes;
			Assert::IsFalse(ParseDisplayOutputModeList(
				"1920x1080p59.94,1920x1080p60000/1001", modes, error));
			Assert::IsTrue(ParseDisplayOutputModeList(
				"3840x2160p23.976,1920x1080p60", modes, error));
			Assert::AreEqual(size_t(2), modes.size());
		}

		TEST_METHOD(OutputModesKeepConfiguredResolutionOrder)
		{
			const std::vector<DisplayOutputMode> configured = {
				{1920,1080,{24,1}}, {3840,2160,{24,1}}};
			const auto ranked = RankDisplayOutputModesForInput({24,1}, false,
				configured, {configured[1], configured[0]});
			Assert::AreEqual(size_t(2), ranked.size());
			Assert::AreEqual(1920u, ranked[0].mode.width);
			Assert::AreEqual(3840u, ranked[1].mode.width);
		}

		TEST_METHOD(OutputModesSkipUnavailableAndRequireExactInventoryMatches)
		{
			const std::vector<DisplayOutputMode> configured = {
				{3840,2160,{24,1}}, {1920,1080,{24,1}}};
			const auto ranked = RankDisplayOutputModesForInput({24,1}, false,
				configured, {configured[1]});
			Assert::AreEqual(size_t(1), ranked.size());
			Assert::AreEqual(1920u, ranked[0].mode.width);
			Assert::IsTrue(RankDisplayOutputModesForInput({24000,1001}, false,
				{{3840,2160,{24000,1001}}}, {{3840,2160,{24,1}}}).empty());
		}

		TEST_METHOD(OutputModesPreferNativeCadenceAndDoubleInterlacedInput)
		{
			const std::vector<DisplayOutputMode> configured = {
				{3840,2160,{60,1}}, {1920,1080,{30,1}}};
			const auto progressive = RankDisplayOutputModesForInput({30,1}, false,
				configured, configured);
			Assert::AreEqual(size_t(2), progressive.size());
			Assert::AreEqual(1920u, progressive[0].mode.width);
			Assert::IsFalse(progressive[0].doubledRate);
			const auto interlaced = RankDisplayOutputModesForInput({30,1}, true,
				configured, configured);
			Assert::AreEqual(size_t(2), interlaced.size());
			Assert::AreEqual(3840u, interlaced[0].mode.width);
			Assert::IsTrue(interlaced[0].doubledRate);
		}

        TEST_METHOD(TesterProfileRanksExactHalfBeforeArbitraryFallbacks)
        {
            std::vector<DisplayOutputMode> modes;
            std::string error;
            Assert::IsTrue(ParseDisplayOutputModeList(
                "1080p50 1080p59.94 1080p60 2160p30 2160p29.97 2160p25 2160p24 2160p23.976", modes, error));
            const auto ranked = RankDisplayOutputModesForInput({60000,1001}, false, modes, modes);
            const size_t order[] = {1,2,4,0,3,5,6,7};
            Assert::AreEqual(size_t(8), ranked.size());
            for (size_t i=0;i<8;++i) Assert::IsTrue(DisplayOutputModesExactlyEqual(modes[order[i]], ranked[i].mode));
            Assert::IsTrue(ranked[2].exactCadenceRatio);
            Assert::IsFalse(ranked[2].configuredFallback);
            Assert::IsTrue(ranked[3].configuredFallback);
        }
        TEST_METHOD(CadenceRatiosPreferMultiplesAndSmallFactorsWithStableRasterTies)
        {
            const std::vector<DisplayOutputMode> modes = {
                {3840,2160,{24,1}}, {1920,1080,{96,1}}, {3840,2160,{48,1}},
                {1920,1080,{48,1}}, {3840,2160,{120,1}}};
            const auto ranked = RankDisplayOutputModesForInput({24,1},false,modes,modes);
            const size_t order[] = {0,2,3,1,4};
            Assert::AreEqual(size_t(5),ranked.size());
            for(size_t i=0;i<5;++i) Assert::IsTrue(DisplayOutputModesExactlyEqual(modes[order[i]],ranked[i].mode));
        }
        TEST_METHOD(UnavailableExactHalfCannotDisplaceAvailableFallback)
        {
            const std::vector<DisplayOutputMode> modes = {{3840,2160,{30,1}}, {3840,2160,{30000,1001}}};
            const auto ranked=RankDisplayOutputModesForInput({60000,1001},false,modes,{modes[0]});
            Assert::AreEqual(size_t(1),ranked.size());
            Assert::IsTrue(ranked[0].configuredFallback);
        }
        TEST_METHOD(InterlacedRatioRankingUsesFieldCadence)
        {
            const std::vector<DisplayOutputMode> modes={{3840,2160,{30,1}}, {1920,1080,{30000,1001}}};
            const auto ranked=RankDisplayOutputModesForInput({30000,1001},true,modes,modes);
            Assert::IsTrue(DisplayOutputModesExactlyEqual(modes[1],ranked[0].mode));
            Assert::IsTrue(ranked[0].exactCadenceRatio);
        }
        TEST_METHOD(FixedOutputWorksForUnrelatedCadenceAndInvalidInputStaysEmpty)
        {
            const std::vector<DisplayOutputMode> modes={{2560,1440,{60,1}}};
            const auto ranked=RankDisplayOutputModesForInput({24,1},false,modes,modes);
            Assert::AreEqual(size_t(1),ranked.size());
            Assert::IsTrue(ranked[0].configuredFallback);
            Assert::IsTrue(RankDisplayOutputModesForInput({0,1},false,modes,modes).empty());
            Assert::IsTrue(RankDisplayOutputModesForInput({24,0},false,modes,modes).empty());
        }
        TEST_METHOD(FullModeRoutingUsesGdiForSourceOrSignalRasterChanges)
        {
            const DisplayOutputModeState full{3840,2160,3840,2160,{24,1},DisplayOutputScan::Progressive,true};
            auto desired=full; desired.sourceWidth=desired.targetWidth=1920; desired.sourceHeight=desired.targetHeight=1080;
            Assert::IsTrue(DisplayOutputModePrefersGdi(full,desired));
            Assert::IsTrue(DisplayOutputModePrefersGdi(desired,full));
            auto scaled=desired; scaled.targetWidth=3840; scaled.targetHeight=2160;
            Assert::IsTrue(DisplayOutputModePrefersGdi(scaled,desired));
            Assert::IsFalse(DisplayOutputModePrefersGdi(full,scaled));
            desired=full; desired.refreshRate={60000,1001};
            Assert::IsFalse(DisplayOutputModeChangesRaster(full,desired));
            Assert::IsFalse(DisplayOutputModePrefersGdi(full,desired));
        }
        TEST_METHOD(FullModeVerificationRejectsGpuScaledWireAndWrongDesktop)
        {
            const DisplayOutputModeState expected{1920,1080,1920,1080,{60000,1001},DisplayOutputScan::Progressive,true};
            auto actual=expected; actual.targetWidth=3840; actual.targetHeight=2160;
            Assert::IsFalse(DisplayOutputModeMatches(expected,actual));
            actual=expected; actual.sourceWidth=3840; actual.sourceHeight=2160;
            Assert::IsFalse(DisplayOutputModeMatches(expected,actual));
            actual=expected; actual.targetKnown=false;
            Assert::IsFalse(DisplayOutputModeMatches(expected,actual));
        }
        TEST_METHOD(FullModeVerificationRejectsWrongRateAndScanButAcceptsDriverRounding)
        {
            const DisplayOutputModeState expected{1920,1080,1920,1080,{60000,1001},DisplayOutputScan::Progressive,true};
            auto actual=expected; actual.refreshRate={59940,1000};
            Assert::IsTrue(DisplayOutputModeMatches(expected,actual));
            actual.refreshRate={60,1}; Assert::IsFalse(DisplayOutputModeMatches(expected,actual));
            actual=expected; actual.scan=DisplayOutputScan::InterlacedUpper;
            Assert::IsFalse(DisplayOutputModeMatches(expected,actual));
            auto original=actual;
            Assert::IsTrue(DisplayOutputModeMatches(original,actual));
            actual.scan=DisplayOutputScan::InterlacedLower;
            Assert::IsFalse(DisplayOutputModeMatches(original,actual));
            actual=expected; actual.refreshRate={0,1};
            Assert::IsFalse(DisplayOutputModeMatches(expected,actual));
            actual=expected; actual.refreshRate={60,0};
            Assert::IsFalse(DisplayOutputModeMatches(expected,actual));
        }
        TEST_METHOD(FullModeVerifierRequiresConsecutiveCompleteObservations)
        {
            const DisplayOutputModeState expected{1920,1080,1920,1080,{60000,1001},DisplayOutputScan::Progressive,true};
            DisplayOutputModeVerifier verifier(expected);
            Assert::IsFalse(verifier.Observe(true,expected));
            Assert::IsFalse(verifier.Observe(false,expected));
            Assert::IsFalse(verifier.Observe(true,expected));
            auto wrong=expected; wrong.targetWidth=3840;
            Assert::IsFalse(verifier.Observe(true,wrong));
            Assert::IsFalse(verifier.Observe(true,expected));
            Assert::IsTrue(verifier.Observe(true,expected));
        }
	};
}
