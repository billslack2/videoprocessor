#include "pch.h"

#include <microsoft_directshow/MadVRShaderLoader.h>
#include <microsoft_directshow/MadVRShaderRuntimeState.h>
#include <microsoft_directshow/MadVRNlsSourceGeometry.h>
#include <microsoft_directshow/video_renderers/DirectShowViewportPlacement.h>
#include <ShortcutRepeatGuard.h>
#include <vprenderer/AlphaSourceCropPolicy.h>
#include "CppUnitTest.h"

#include <d3dcompiler.h>
#include <fstream>
#include <iterator>
#include <map>
#include <utility>

#pragma comment(lib, "d3dcompiler.lib")

using namespace Microsoft::VisualStudio::CppUnitTestFramework;

namespace VideoProcessorTest
{
	namespace
	{
		class MadVRInfoStub : public IMadVRInfo
		{
		public:
			SIZE size{1920, 1080};
			RECT crop{0, 0, 1920, 1080};
			bool failSize = false, failCrop = false;
			bool tearSize = false, tearCrop = false;
			int sizeReads = 0, cropReads = 0, unexpectedReads = 0;
			HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** out) override
			{ *out = nullptr; return E_NOINTERFACE; }
			ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
			ULONG STDMETHODCALLTYPE Release() override { return 1; }
			HRESULT STDMETHODCALLTYPE GetSize(LPCSTR field, SIZE* out) override
			{
				if (std::string(field) != "originalVideoSize")
				{ ++unexpectedReads; return E_NOTIMPL; }
				*out = size;
				if (++sizeReads % 2 == 0 && tearSize) ++out->cx;
				return failSize ? E_FAIL : S_OK;
			}
			HRESULT STDMETHODCALLTYPE GetRect(LPCSTR field, RECT* out) override
			{
				if (std::string(field) != "videoCropRect")
				{ ++unexpectedReads; return E_NOTIMPL; }
				*out = crop;
				if (++cropReads % 2 == 0 && tearCrop) ++out->top;
				return failCrop ? E_FAIL : S_OK;
			}
			HRESULT STDMETHODCALLTYPE GetBool(LPCSTR, bool*) override { return E_NOTIMPL; }
			HRESULT STDMETHODCALLTYPE GetInt(LPCSTR, int*) override { return E_NOTIMPL; }
			HRESULT STDMETHODCALLTYPE GetUlonglong(LPCSTR, ULONGLONG*) override { return E_NOTIMPL; }
			HRESULT STDMETHODCALLTYPE GetDouble(LPCSTR, double*) override { return E_NOTIMPL; }
			HRESULT STDMETHODCALLTYPE GetString(LPCSTR, LPWSTR*, int*) override { return E_NOTIMPL; }
			HRESULT STDMETHODCALLTYPE GetBin(LPCSTR, LPVOID*, int*) override { return E_NOTIMPL; }
		};

		std::string LoadNlsHlsl(bool postResize = false)
		{
			std::string path = __FILE__;
			for (int level = 0; level < 3; ++level)
			{
				const size_t separator = path.find_last_of("\\/");
				if (separator == std::string::npos)
					return {};
				path.resize(separator);
			}
			path += postResize ? "\\shaders\\NLS-post.hlsl" : "\\shaders\\NLS.hlsl";
			std::ifstream input(path, std::ios::binary);
			return std::string(std::istreambuf_iterator<char>(input),
				std::istreambuf_iterator<char>());
		}

		void ReplaceAll(std::string& source, const std::string& token,
			const std::string& value)
		{
			size_t position = 0;
			while ((position = source.find(token, position)) !=
				std::string::npos)
			{
				source.replace(position, token.size(), value);
				position += value.size();
			}
		}

		std::string ExpandNlsHlsl(int quality, bool vertical, int geometry,
			const std::map<std::string, std::string>& overrides = {}, bool postResize = false)
		{
			std::string source = LoadNlsHlsl(postResize);
			std::map<std::string, std::string> parameters = {
				{ "strength", "1.0" },
				{ "curve", "2.0" },
				{ "stretch_ratio", "1.33333333" },
				{ "warp_axis", vertical ? "1" : "0" },
				{ "active_left", "0.125" },
				{ "active_top", "0.05" },
				{ "active_right", "0.875" },
				{ "active_bottom", "0.95" },
				{ "geometry", std::to_string(geometry) },
				{ "quality", std::to_string(quality) },
				{ "safe_fit", "0" },
				{ "safe_fit_axis", "0" },
				{ "safe_fit_fraction", "1.0" },
				{ "center_protection", geometry ? "0.25" : "0.0" }
			};
			for (const auto& parameter : overrides)
				parameters[parameter.first] = parameter.second;
			for (const auto& parameter : parameters)
				ReplaceAll(source, "{{" + parameter.first + "}}",
					parameter.second);
			return source;
		}
	}

	TEST_CLASS(MadVRShaderRuntimeStateTests)
	{
	public:
		TEST_METHOD(LoggedMadVRGeometryJitterReusesInstalledNlsShader)
		{
			const MadVRActivePictureGeometry installed{3840.0/2160.0, 0, 0, 1, 1, 3, 1, true};
			for (const int top : {0, 6, 2, 0, 2, 3, 0, 4, 0, 5, 2, 0, 0, 0, 0})
			{
				auto observed = installed;
				observed.right = 3839.0/3840.0;
				observed.top = top/2160.0;
				observed.bottom = 2159.0/2160.0;
				observed.aspectRatio = 3839.0/(2159-top);
				++observed.generation;
				Assert::IsTrue(CanReuseMadVRNlsShaderGeometry(installed, observed));
			}
		}

		TEST_METHOD(NlsShaderToleranceAnchorsDriftToInstalledGeometry)
		{
			const MadVRActivePictureGeometry installed{16.0/9.0, 0, 0, 1, 1, 1, 1, true};
			for (int rows = 1; rows <= 24; ++rows)
			{
				auto observed = installed;
				observed.top = rows/2160.0;
				observed.aspectRatio = 3840.0/(2160-rows);
				Assert::AreEqual(rows <= 21, CanReuseMadVRNlsShaderGeometry(installed, observed));
			}
		}

		TEST_METHOD(NlsShaderToleranceChecksPositionSizeAndContext)
		{
			const MadVRActivePictureGeometry installed{2.35, 0, .1, 1, .9, 1, 1, true};
			auto observed = installed;
			observed.top += .02; observed.bottom += .02;
			Assert::IsFalse(CanReuseMadVRNlsShaderGeometry(installed, observed), L"Same AR cannot hide a translated crop.");
			observed = installed; observed.left += .006; observed.right -= .006;
			Assert::IsFalse(CanReuseMadVRNlsShaderGeometry(installed, observed), L"Two small edge changes can exceed the size tolerance.");
			observed = installed; observed.aspectRatio *= 1.011;
			Assert::IsFalse(CanReuseMadVRNlsShaderGeometry(installed, observed));
			observed = installed; ++observed.rendererGeneration;
			Assert::IsFalse(CanReuseMadVRNlsShaderGeometry(installed, observed));
			observed = installed; observed.stable = false;
			Assert::IsFalse(CanReuseMadVRNlsShaderGeometry(installed, observed));
			observed = installed; observed.right = std::numeric_limits<double>::quiet_NaN();
			Assert::IsFalse(CanReuseMadVRNlsShaderGeometry(installed, observed));
			observed = installed; observed.top = 0; observed.bottom = 1; observed.aspectRatio = 16.0/9.0;
			Assert::IsFalse(CanReuseMadVRNlsShaderGeometry(installed, observed), L"Real AR changes apply immediately.");
		}

		TEST_METHOD(MadVRScopeFeedbackPassesThroughMatchingTarget)
		{
			MadVRInfoStub info;
			info.crop = {0, 132, 1920, 949};
			const auto source = ReadMadVRNlsSourceGeometry(&info, 1920, 1080);
			Assert::IsTrue(source.valid);
			const auto decision = EvaluateNlsMapping(source.valid, source.aspect,
				2.35, 5.0, 0.0, NlsAspectDirection::NARROWER_ONLY, 1.4);
			Assert::AreEqual(static_cast<int>(NlsMappingMode::LINEAR_PASSTHROUGH),
				static_cast<int>(decision.mode));
			Assert::AreEqual(132, source.top);
			Assert::AreEqual(949, source.bottom);
		}

		TEST_METHOD(MadVRFullRasterIsAllowedOnlyAsExplicitSuccessfulFeedback)
		{
			MadVRInfoStub info;
			const auto source = ReadMadVRNlsSourceGeometry(&info, 1920, 1080);
			const auto decision = EvaluateNlsMapping(source.valid, source.aspect,
				2.35, 5.0, 0.0, NlsAspectDirection::NARROWER_ONLY, 1.4);
			Assert::AreEqual(static_cast<int>(NlsMappingMode::ACTIVE),
				static_cast<int>(decision.mode));
			const auto missing = ReadMadVRNlsSourceGeometry(nullptr, 1920, 1080);
			Assert::IsFalse(missing.valid);
			const auto waiting = EvaluateNlsMapping(missing.valid, missing.aspect,
				2.35, 5.0, 0.0, NlsAspectDirection::NARROWER_ONLY, 1.4);
			Assert::AreEqual(static_cast<int>(NlsMappingMode::WAITING),
				static_cast<int>(waiting.mode));
		}

		TEST_METHOD(MadVRAsymmetricAndPillarboxFeedbackPreservesSourceCoordinates)
		{
			MadVRInfoStub info;
			info.crop = {240, 0, 1680, 1080};
			auto source = ReadMadVRNlsSourceGeometry(&info, 1920, 1080);
			Assert::AreEqual(4.0 / 3.0, source.aspect, 0.000001);
			const auto limited = EvaluateNlsMapping(true, source.aspect,
				2.35, 5.0, 0.0, NlsAspectDirection::NARROWER_ONLY, 1.4);
			Assert::AreEqual(static_cast<int>(NlsMappingMode::SAFE_FIT),
				static_cast<int>(limited.mode));
			info.crop = {30, 100, 1890, 900};
			source = ReadMadVRNlsSourceGeometry(&info, 1920, 1080);
			Assert::IsTrue(source.valid);
			MadVRActivePictureGeometry geometry{source.aspect,
				source.left / 1920.0, source.top / 1080.0,
				source.right / 1920.0, source.bottom / 1080.0, 1, 1, true};
			const auto decision = EvaluateNlsMapping(true, source.aspect,
				1.85, 5.0, 0.0, NlsAspectDirection::ANY, 1.4);
			const auto plan = ResolveMadVRNlsPresentationPlan(decision, geometry);
			Assert::IsTrue(plan.customShader);
			Assert::AreEqual(30.0 / 1920.0, plan.shaderGeometry.left, 0.000001);
			Assert::AreEqual(900.0 / 1080.0, plan.shaderGeometry.bottom, 0.000001);
			Assert::AreEqual(1.85, plan.rasterAspect *
				(geometry.right - geometry.left) / (geometry.bottom - geometry.top),
				0.000001);
			const auto narrowerOnly = EvaluateNlsMapping(true, source.aspect,
				1.85, 5.0, 0.0, NlsAspectDirection::NARROWER_ONLY, 1.4);
			Assert::AreEqual(static_cast<int>(NlsMappingMode::LINEAR_PASSTHROUGH),
				static_cast<int>(narrowerOnly.mode));
		}

		TEST_METHOD(MadVRCroppedSizeFeedbackUsesInputRasterCoordinates)
		{
			MadVRInfoStub info;
			for (const RECT crop : {RECT{0, 8, 3839, 2156}, RECT{475, 0, 3364, 2159}})
			{
				info.crop = crop;
				info.size = {crop.right - crop.left, crop.bottom - crop.top};
				const auto source = ReadMadVRNlsSourceGeometry(&info, 3840, 2160);
				Assert::IsTrue(source.valid);
				Assert::AreEqual(static_cast<int>(crop.left), source.left);
				Assert::AreEqual(static_cast<int>(crop.top), source.top);
				Assert::AreEqual(static_cast<int>(crop.right), source.right);
				Assert::AreEqual(static_cast<int>(crop.bottom), source.bottom);
				const auto decision = EvaluateNlsMapping(source.valid, source.aspect,
					2.35, 5.0, 0.0, NlsAspectDirection::NARROWER_ONLY, 1.4);
				const auto expected = crop.left == 0 ? NlsMappingMode::ACTIVE : NlsMappingMode::SAFE_FIT;
				Assert::AreEqual(static_cast<int>(expected), static_cast<int>(decision.mode));
				++info.size.cy;
				Assert::IsFalse(ReadMadVRNlsSourceGeometry(&info, 3840, 2160).valid);
			}
		}

		TEST_METHOD(MadVRNativeFitAcceptsOnePixelRoundingOnlyWithMatchingSize)
		{
			MadVRInfoStub info;
			info.crop = { 0, 0, 3839, 2159 };
			info.size = { 3839, 2159 };
			Assert::IsFalse(ReadMadVRNlsSourceGeometry(&info, 3840, 2160).valid);
			const auto source = ReadMadVRNlsSourceGeometry(&info, 3840, 2160, true);
			Assert::IsTrue(source.valid);
			Assert::AreEqual(3839.0 / 2159.0, source.aspect, 0.000001);
			info.size.cx = 3838;
			Assert::IsFalse(ReadMadVRNlsSourceGeometry(&info, 3840, 2160, true).valid);
			info.crop.right = 3838;
			Assert::IsFalse(ReadMadVRNlsSourceGeometry(&info, 3840, 2160, true).valid);
		}

		TEST_METHOD(MadVRFailedAndMalformedFeedbackNeverGuessesGeometry)
		{
			MadVRInfoStub info;
			info.failSize = true;
			Assert::IsFalse(ReadMadVRNlsSourceGeometry(&info, 1920, 1080).valid);
			info.failSize = false; info.failCrop = true;
			Assert::IsFalse(ReadMadVRNlsSourceGeometry(&info, 1920, 1080).valid);
			info.failCrop = false;
			Assert::IsFalse(ReadMadVRNlsSourceGeometry(&info, 3840, 2160).valid);
			Assert::IsFalse(ReadMadVRNlsSourceGeometry(&info, 0, 1080).valid);
			for (const RECT crop : {RECT{0,0,0,0}, RECT{-1,0,1920,1080},
				RECT{0,-1,1920,1080}, RECT{0,0,1921,1080},
				RECT{0,0,1920,1081}, RECT{1920,0,0,1080}, RECT{0,900,1920,100}})
			{
				info.crop = crop;
				Assert::IsFalse(ReadMadVRNlsSourceGeometry(&info, 1920, 1080).valid);
			}
		}

		TEST_METHOD(MadVRFeedbackRejectsGeometryChangingDuringQuery)
		{
			MadVRInfoStub info;
			info.tearSize = true;
			Assert::IsFalse(ReadMadVRNlsSourceGeometry(&info, 1920, 1080).valid);
			info.tearSize = false; info.tearCrop = true;
			Assert::IsFalse(ReadMadVRNlsSourceGeometry(&info, 1920, 1080).valid);
		}

		TEST_METHOD(MadVRSourceFeedbackIsIndependentOfNlsOutputDar)
		{
			MadVRInfoStub info;
			info.crop = {0, 60, 1920, 1020};
			const auto source = ReadMadVRNlsSourceGeometry(&info, 1920, 1080);
			MadVRActivePictureGeometry geometry{source.aspect, 0.0, 60.0/1080.0,
				1.0, 1020.0/1080.0, 1, 1, true};
			for (const double target : {2.35, 2.39, 2.40, 1.85})
			{
				const auto decision = EvaluateNlsMapping(true, source.aspect,
					target, 5.0, 0.0, NlsAspectDirection::ANY, 1.4);
				ResolveMadVRNlsPresentationPlan(decision, geometry);
				const auto refreshed = ReadMadVRNlsSourceGeometry(&info, 1920, 1080);
				Assert::AreEqual(source.aspect, refreshed.aspect, 0.000001);
			}
			Assert::AreEqual(0, info.unexpectedReads);
		}

		TEST_METHOD(MadVRFeedbackGapsRetainExactNlsGeometryAndOutputContract)
		{
			MadVRInfoStub info;
			info.crop = {30, 100, 1890, 1000};
			MadVRNlsSourceGeometryState observer;
			const auto source = ReadMadVRNlsSourceGeometry(&info, 1920, 1080);
			const auto first = observer.Update(source, 1920, 1080);
			for (int frame = 0; frame < 40; ++frame)
			{
				info.failCrop = frame % 2 == 0;
				const auto generation = observer.Update(
					ReadMadVRNlsSourceGeometry(&info, 1920, 1080), 1920, 1080);
				const auto& retained = observer.Geometry();
				Assert::AreEqual(first, generation);
				Assert::IsTrue(retained.valid);
				Assert::AreEqual(info.failCrop, observer.UsingLastKnown());
				Assert::AreEqual(source.left, retained.left);
				Assert::AreEqual(source.top, retained.top);
				Assert::AreEqual(source.right, retained.right);
				Assert::AreEqual(source.bottom, retained.bottom);
				Assert::AreEqual(source.aspect, retained.aspect);
				const auto decision = EvaluateNlsMapping(retained.valid, retained.aspect,
					2.35, 5.0, 0.0, NlsAspectDirection::ANY, 1.4);
				Assert::AreEqual(static_cast<int>(NlsMappingMode::ACTIVE),
					static_cast<int>(decision.mode));
				const MadVRActivePictureGeometry geometry{retained.aspect,
					retained.left / 1920.0, retained.top / 1080.0,
					retained.right / 1920.0, retained.bottom / 1080.0,
					generation, 1, true};
				const auto plan = ResolveMadVRNlsPresentationPlan(decision, geometry);
				Assert::IsTrue(plan.customShader);
				Assert::AreEqual(2.35, plan.rasterAspect *
					(geometry.right - geometry.left) / (geometry.bottom - geometry.top),
					0.000001);
			}
		}

		TEST_METHOD(MadVRFeedbackGapsPreservePassThroughAndSafeFitModes)
		{
			for (const RECT crop : {RECT{0, 132, 1920, 949}, RECT{240, 0, 1680, 1080}})
			{
				MadVRInfoStub info;
				info.crop = crop;
				MadVRNlsSourceGeometryState observer;
				const auto source = ReadMadVRNlsSourceGeometry(&info, 1920, 1080);
				const auto first = observer.Update(source, 1920, 1080);
				const auto expected = crop.top > 0 ? NlsMappingMode::LINEAR_PASSTHROUGH : NlsMappingMode::SAFE_FIT;
				for (int frame = 0; frame < 40; ++frame)
				{
					Assert::AreEqual(first, observer.Update({}, 1920, 1080));
					const auto& retained = observer.Geometry();
					const auto decision = EvaluateNlsMapping(retained.valid, retained.aspect,
						2.35, 5.0, 0.0, NlsAspectDirection::NARROWER_ONLY, 1.4);
					Assert::AreEqual(static_cast<int>(expected), static_cast<int>(decision.mode));
					Assert::AreEqual(source.aspect, retained.aspect);
				}
			}
		}

		TEST_METHOD(MadVRFeedbackRetentionAcceptsNewBoundsImmediately)
		{
			MadVRInfoStub info;
			MadVRNlsSourceGeometryState observer;
			const auto first = observer.Update(
				ReadMadVRNlsSourceGeometry(&info, 1920, 1080), 1920, 1080);
			observer.Update({}, 1920, 1080);
			info.crop = {0,132,1920,949};
			const auto scope = observer.Update(
				ReadMadVRNlsSourceGeometry(&info, 1920, 1080), 1920, 1080);
			Assert::IsTrue(scope > first);
			Assert::IsFalse(observer.UsingLastKnown());
			Assert::AreEqual(132, observer.Geometry().top);
			Assert::AreEqual(949, observer.Geometry().bottom);
			// Same aspect but moved bounds still require a new shader rectangle.
			info.crop = {0, 140, 1920, 957};
			const auto moved = observer.Update(
				ReadMadVRNlsSourceGeometry(&info, 1920, 1080), 1920, 1080);
			Assert::IsTrue(moved > scope);
			Assert::AreEqual(140, observer.Geometry().top);
			Assert::AreEqual(957, observer.Geometry().bottom);
		}

		TEST_METHOD(MadVRFeedbackRetentionNeverGuessesAndResetsWithInputContext)
		{
			MadVRInfoStub info;
			MadVRNlsSourceGeometryState observer;
			observer.Update({}, 1920, 1080);
			Assert::IsFalse(observer.Geometry().valid);
			Assert::IsFalse(observer.UsingLastKnown());
			const auto source = ReadMadVRNlsSourceGeometry(&info, 1920, 1080);
			const auto first = observer.Update(source, 1920, 1080);
			// Failed, torn and malformed queries all retain acquired geometry.
			for (int failure = 0; failure < 4; ++failure)
			{
				info.failSize = failure == 0;
				info.tearSize = failure == 1;
				info.tearCrop = failure == 2;
				info.crop = failure == 3 ? RECT{0, 0, 0, 0} : RECT{0, 0, 1920, 1080};
				Assert::AreEqual(first, observer.Update(
					ReadMadVRNlsSourceGeometry(&info, 1920, 1080), 1920, 1080));
				Assert::IsTrue(observer.Geometry().valid);
				Assert::IsTrue(observer.UsingLastKnown());
			}
			observer.Reset(); // RendererBuild resets even for the same raster.
			Assert::IsTrue(observer.Update({}, 1920, 1080) > first);
			Assert::IsFalse(observer.Geometry().valid);
			observer.Update(source, 1920, 1080);
			observer.Update({}, 3840, 2160);
			Assert::IsFalse(observer.Geometry().valid);
			observer.Update({}, 1920, 1080);
			Assert::IsFalse(observer.Geometry().valid);
			observer.Update(source, 1920, 1080);
			observer.Update({}, 0, 0);
			Assert::IsFalse(observer.Geometry().valid);
		}

		TEST_METHOD(MadVRWaitingWithoutAcquiredGeometryClearsShaderAndOutputContract)
		{
			MadVRShaderRuntimeState state;
			const auto renderer = state.BeginRendererGeneration();
			state.SetRuleSelection("nls", "nls", MadVRNlsMappingMode::ACTIVE);
			Assert::IsTrue(state.SetActiveGeometry({16.0/9.0, 0, 0, 1, 1, 1, renderer, true}));
			Assert::IsTrue(MadVRNlsOutputContractIsPrepared(state.GetSnapshot()));
			state.SetRuleSelection("nls", "nls", MadVRNlsMappingMode::WAITING);
			const auto snapshot = state.GetSnapshot();
			Assert::IsFalse(snapshot.activeGeometry.stable);
			Assert::IsFalse(MadVRNlsOutputContractIsPrepared(snapshot));
			const auto plan = ResolveMadVRNlsPresentationPlan(snapshot.nlsDecision,
				snapshot.activeGeometry);
			Assert::IsFalse(plan.customShader);
			Assert::AreEqual(0UL, plan.aspectX);
			Assert::AreEqual(0UL, plan.aspectY);
		}

		TEST_METHOD(ConfiguredShaderRuleRetainsHistoricalAnyDirectionDefault)
		{
			const ConfiguredShaderRule rule;
			Assert::AreEqual(static_cast<int>(NlsAspectDirection::ANY),
				static_cast<int>(rule.aspectDirection));
		}

		TEST_METHOD(VpRendererNlsUsesActivePictureWithoutCreatingAViewportProfile)
		{
			const NlsSourceGeometry nls =
				ResolveNlsPresentationSourceGeometry(true, true,
					240, 0, 1680, 1080, false,
					0, 0, 1920, 1080, 1920, 1080);
			Assert::IsTrue(nls.valid);
			Assert::AreEqual(4.0 / 3.0, nls.aspect, 0.000001);
			Assert::AreEqual(240, nls.left);
			Assert::AreEqual(1680, nls.right);

			const NlsSourceGeometry nlsOff =
				ResolveNlsPresentationSourceGeometry(false, true,
					240, 0, 1680, 1080, false,
					0, 0, 1920, 1080, 1920, 1080);
			Assert::AreEqual(16.0 / 9.0, nlsOff.aspect, 0.000001);
			Assert::AreEqual(0, nlsOff.left);
			Assert::AreEqual(1920, nlsOff.right);
		}

		TEST_METHOD(VpRendererNlsPreservesAcceptedTranslatedPresentation)
		{
			const NlsSourceGeometry selected =
				ResolveNlsPresentationSourceGeometry(true, true,
					0, 284, 3840, 1884, true,
					0, 212, 3840, 1812, 3840, 2160);
			Assert::IsTrue(selected.valid);
			Assert::AreEqual(0, selected.left);
			Assert::AreEqual(212, selected.top);
			Assert::AreEqual(3840, selected.right);
			Assert::AreEqual(1812, selected.bottom);
			Assert::AreEqual(2.4, selected.aspect, 0.000001);
		}

        TEST_METHOD(VerticalOnlyCropKeepsAllColumnsForNlsDespiteRejectedSideProposal)
        {
            // The upstream certificate removes only checked vertical bars.
            // The rejected rough side proposal is deliberately kept distinct.
            const ActivePictureBounds rejected = {0,276,3388,1884,3840,2160,
                3388.0/1608.0,ActivePictureBounds::BarAxes::NONE};
            AlphaSourceCrop::Input crop;
            crop.automaticCropEnabled = crop.sharedGeometryAvailable = crop.latestObservationSupportsCrop = true;
            crop.classification = ActivePictureClassification::BAR_CROP_TRUSTED;
            crop.geometry = {0,272,3840,1888,3840,2160,3840.0/1616.0,
                ActivePictureBounds::BarAxes::TOP_BOTTOM};
            crop.rasterWidth=3840; crop.rasterHeight=2160;
            crop.geometrySourceGeneration=crop.frameSourceGeneration=7;
            const auto accepted=AlphaSourceCrop::Evaluate(crop);
            Assert::IsTrue(accepted.applyCrop);
            for(bool nlsRequested : {false,true})
            {
                const auto source=ResolveNlsPresentationSourceGeometry(nlsRequested,true,
                    rejected.left,rejected.top,rejected.right,rejected.bottom,
                    accepted.applyCrop,accepted.sourceBounds.left,accepted.sourceBounds.top,
                    accepted.sourceBounds.right,accepted.sourceBounds.bottom,3840,2160);
                Assert::IsTrue(source.valid);
                Assert::AreEqual(0,source.left); Assert::AreEqual(3840,source.right);
                Assert::AreEqual(272,source.top); Assert::AreEqual(1888,source.bottom);
                Assert::AreEqual(3840.0/1616.0,source.aspect,0.000001);
                Assert::IsTrue(source.aspect>rejected.aspectRatio);
            }
        }

        TEST_METHOD(VerticalOnlySourceDoesNotImplicitlyEnableFillOrAdoptRejectedSide)
        {
            AlphaSourceCrop::AspectLimitFillInput fill;
            fill.trustedContentAuthorityAccepted=true;
            fill.screenAspect=2.4;
            fill.sourceBounds={0,272,3840,1888,3840,2160,3840.0/1616.0,
                ActivePictureBounds::BarAxes::TOP_BOTTOM};
            const auto unchanged=AlphaSourceCrop::EvaluateAspectLimitFill(fill);
            Assert::IsFalse(unchanged.applied);
            Assert::AreEqual(0,unchanged.sourceBounds.left); Assert::AreEqual(3840,unchanged.sourceBounds.right);
            Assert::AreEqual(272,unchanged.sourceBounds.top); Assert::AreEqual(1888,unchanged.sourceBounds.bottom);
            // Explicit operator fill is allowed to remove additional picture;
            // this is separate from permission to remove proven black bars.
            fill.cropNarrowerContentToFillScreen=true;
            fill.narrowerLimitConfigured=true; fill.narrowerAspectLimit=2.35;
            const auto explicitFill=AlphaSourceCrop::EvaluateAspectLimitFill(fill);
            Assert::IsTrue(explicitFill.applied);
            Assert::AreEqual(0,explicitFill.sourceBounds.left); Assert::AreEqual(3840,explicitFill.sourceBounds.right);
            Assert::IsTrue(explicitFill.sourceBounds.top>272 && explicitFill.sourceBounds.bottom<1888);
            Assert::AreEqual(2.4,static_cast<double>(explicitFill.sourceBounds.right-explicitFill.sourceBounds.left)/
                (explicitFill.sourceBounds.bottom-explicitFill.sourceBounds.top),0.002);
        }

        TEST_METHOD(VerticalOnlyFullWidthAspectControlsConfiguredTwoPointFourOneFillLimit)
        {
            for(int top : {272,282,286})
            {
                const int bottom=2160-top;
                const double actualAspect=3840.0/(bottom-top);
                AlphaSourceCrop::AspectLimitFillInput fill;
                fill.trustedContentAuthorityAccepted=true;
                fill.cropWiderContentToFillScreen=true;
                fill.widerLimitConfigured=true; fill.widerAspectLimit=2.41;
                fill.screenAspect=2.35;
                fill.sourceBounds={0,top,3840,bottom,3840,2160,actualAspect,
                    ActivePictureBounds::BarAxes::TOP_BOTTOM};
                const auto result=AlphaSourceCrop::EvaluateAspectLimitFill(fill);
                Assert::AreEqual(actualAspect,result.contentAspect,0.000001);
                Assert::AreEqual(actualAspect<=fill.widerAspectLimit,result.applied);
                Assert::AreEqual(top,result.sourceBounds.top); Assert::AreEqual(bottom,result.sourceBounds.bottom);
                if(result.applied)
                {
                    Assert::IsTrue(result.sourceBounds.left>0);
                    Assert::IsTrue(result.sourceBounds.right>3388,
                        L"Explicit centered fill must not substitute the rejected rough right edge.");
                    Assert::IsTrue(std::abs(result.sourceBounds.left-(3840-result.sourceBounds.right))<=2,
                        L"Centered fill permits one chroma-alignment step of asymmetry.");
                }
                else
                {
                    Assert::AreEqual(0,result.sourceBounds.left); Assert::AreEqual(3840,result.sourceBounds.right);
                }
            }
        }

		TEST_METHOD(VpRendererNlsPassthroughInheritsViewportPresentation)
		{
			Assert::IsFalse(NlsOwnsPresentationGeometry(true, false, true,
				true, false, NlsMappingMode::LINEAR_PASSTHROUGH, false));
			Assert::IsTrue(NlsOwnsPresentationGeometry(true, false, true,
				false, false, NlsMappingMode::LINEAR_PASSTHROUGH, false));
			Assert::IsTrue(NlsOwnsPresentationGeometry(true, false, true,
				true, false, NlsMappingMode::ACTIVE, false));
			Assert::IsTrue(NlsOwnsPresentationGeometry(true, false, true,
				true, false, NlsMappingMode::LINEAR_PASSTHROUGH, true));
		}

		TEST_METHOD(VpRendererNlsCannotOverrideFixedViewportCrop)
		{
			Assert::IsFalse(NlsOwnsPresentationGeometry(true, false, true,
				true, true, NlsMappingMode::ACTIVE, true));
			Assert::IsFalse(NlsOwnsPresentationGeometry(true, false, true,
				false, true, NlsMappingMode::SAFE_FIT, false));
		}

		TEST_METHOD(VpRendererNlsNeverOverridesPresentationFailOpen)
		{
			Assert::IsFalse(NlsOwnsPresentationGeometry(true, true, true,
				false, false, NlsMappingMode::ACTIVE, true));
			Assert::IsFalse(NlsOwnsPresentationGeometry(true, true, true,
				false, false, NlsMappingMode::SAFE_FIT, false));
		}

		TEST_METHOD(WaitingCannotExposeNlsOutputContract)
		{
			MadVRShaderRuntimeSnapshot snapshot;
			snapshot.rendererGeneration = 4;
			snapshot.nlsMode = MadVRNlsMappingMode::WAITING;
			snapshot.activeGeometry = {
				1.90, 0.0, 0.05, 1.0, 0.95, 3, 4, true };
			Assert::IsFalse(
				MadVRNlsOutputContractIsPrepared(snapshot));

			snapshot.nlsMode = MadVRNlsMappingMode::ACTIVE;
			Assert::IsTrue(
				MadVRNlsOutputContractIsPrepared(snapshot));
			snapshot.activeGeometry.rendererGeneration = 3;
			Assert::IsFalse(
				MadVRNlsOutputContractIsPrepared(snapshot));
		}

		TEST_METHOD(ScopeContentUsesLinearPassthrough)
		{
			const MadVRNlsMappingDecision decision =
				EvaluateNlsMapping(true, 2.35, 2.35, 5.0, 1.0, false);
			Assert::AreEqual(
				static_cast<int>(MadVRNlsMappingMode::LINEAR_PASSTHROUGH),
				static_cast<int>(decision.mode));
			Assert::AreEqual(1.0, decision.stretchRatio, 0.000001);
			Assert::IsFalse(decision.verticalWarp);
		}

		TEST_METHOD(SharedRuntimeSnapshotContainsTheFinalAlphaNlsDecision)
		{
			const uint64_t rendererGeneration =
				MadVRShaderLoader::BeginRendererGeneration();
			const MadVRNlsMappingDecision decision =
				EvaluateNlsMapping(
					true, 1.90, 2.35, 5.0, 1.0, false);
			MadVRShaderLoader::SetRuntimeNlsTargetAspect(2.35);
			MadVRShaderLoader::SetRuntimeNlsDecision(decision);
			Assert::IsTrue(MadVRShaderLoader::SetRuntimeActivePictureGeometry({
				1.90, 0.0, 0.03, 1.0, 0.97,
				7, rendererGeneration, true }));
			MadVRShaderLoader::SetRuntimeShaderSelection(
				"nls_alpha", "nls_alpha", decision.mode);

			const MadVRShaderRuntimeSnapshot snapshot =
				MadVRShaderLoader::GetRuntimeShaderState();
			Assert::AreEqual(static_cast<int>(decision.mode),
				static_cast<int>(snapshot.nlsMode));
			Assert::AreEqual(static_cast<int>(decision.mode),
				static_cast<int>(snapshot.nlsDecision.mode));
			Assert::AreEqual(decision.sourceAspect,
				snapshot.nlsDecision.sourceAspect, 0.000001);
			Assert::AreEqual(decision.targetAspect,
				snapshot.nlsDecision.targetAspect, 0.000001);
			Assert::AreEqual(decision.stretchRatio,
				snapshot.nlsDecision.stretchRatio, 0.000001);
			Assert::AreEqual(decision.verticalWarp,
				snapshot.nlsDecision.verticalWarp);
			Assert::AreEqual(decision.reason.c_str(),
				snapshot.nlsDecision.reason.c_str());
		}

		TEST_METHOD(ImaxContentUsesNonlinearHorizontalMapping)
		{
			const MadVRNlsMappingDecision decision =
				EvaluateNlsMapping(true, 1.90, 2.35, 5.0, 1.0, false);
			Assert::AreEqual(
				static_cast<int>(MadVRNlsMappingMode::ACTIVE),
				static_cast<int>(decision.mode));
			Assert::IsFalse(decision.verticalWarp);
			Assert::AreEqual(2.35 / 1.90, decision.stretchRatio, 0.000001);
		}

		TEST_METHOD(ExplicitAnyDirectionCanUseNonlinearVerticalMapping)
		{
			const MadVRNlsMappingDecision decision =
				EvaluateNlsMapping(true, 2.55, 2.35, 5.0, 1.0, false);
			Assert::AreEqual(
				static_cast<int>(MadVRNlsMappingMode::ACTIVE),
				static_cast<int>(decision.mode));
			Assert::IsTrue(decision.verticalWarp);
			Assert::AreEqual(2.55 / 2.35, decision.stretchRatio, 0.000001);
		}

		TEST_METHOD(ExpansionOnlyNeverShrinksWiderContent)
		{
			const MadVRNlsMappingDecision decision =
				EvaluateNlsMapping(true, 2.0, 16.0 / 9.0,
					5.0, 1.0, true);
			Assert::AreEqual(
				static_cast<int>(MadVRNlsMappingMode::LINEAR_PASSTHROUGH),
				static_cast<int>(decision.mode));
			Assert::IsFalse(decision.verticalWarp);
			Assert::AreEqual(1.0, decision.stretchRatio, 0.000001);
			Assert::IsTrue(decision.reason.find("preserving source geometry") !=
				std::string::npos);
		}

		TEST_METHOD(Vp0131WiderOnlySelectsOnlyVerticalCorrection)
		{
			const NlsMappingDecision vertical = EvaluateNlsMapping(
				true, 2.39, 16.0 / 9.0, 5.0, 0.0,
				NlsAspectDirection::WIDER_ONLY, 1.4);
			Assert::AreEqual(static_cast<int>(NlsMappingMode::ACTIVE),
				static_cast<int>(vertical.mode));
			Assert::IsTrue(vertical.verticalWarp);

			const NlsMappingDecision narrower = EvaluateNlsMapping(
				true, 16.0 / 9.0, 2.35, 5.0, 0.0,
				NlsAspectDirection::WIDER_ONLY, 1.4);
			Assert::AreEqual(
				static_cast<int>(NlsMappingMode::LINEAR_PASSTHROUGH),
				static_cast<int>(narrower.mode));
			Assert::IsTrue(narrower.reason.find("narrower") !=
				std::string::npos);
		}

		TEST_METHOD(Vp0131PreserveImageUsesMinimumBoundedSideCrop)
		{
			NlsSourceGeometry source;
			source.left = 0;
			source.top = 0;
			source.right = 3840;
			source.bottom = 1607;
			source.aspect = 3840.0 / 1607.0;
			source.valid = true;
			const NlsPresentationCropDecision crop =
				ResolveNlsPresentationCrop(source, 16.0 / 9.0, 5.0, 0.0,
					NlsAspectDirection::WIDER_ONLY, 1.22, 6.0,
					NlsPresentationCropPreference::PRESERVE_IMAGE);
			Assert::IsTrue(crop.applied);
			Assert::IsTrue(crop.croppedLeftRight);
			Assert::AreEqual(178, crop.pixelsPerEdge);
			Assert::AreEqual(178, crop.source.left);
			Assert::AreEqual(3662, crop.source.right);
			Assert::IsTrue(crop.percentPerEdge > 4.6 &&
				crop.percentPerEdge < 4.7);
			const NlsMappingDecision mapping = EvaluateNlsMapping(true,
				crop.source.aspect, 16.0 / 9.0, 5.0, 0.0,
				NlsAspectDirection::WIDER_ONLY, 1.22);
			Assert::AreEqual(static_cast<int>(NlsMappingMode::ACTIVE),
				static_cast<int>(mapping.mode));
			Assert::IsTrue(mapping.stretchRatio <= 1.22);
		}

		TEST_METHOD(Vp0131MinimizeDistortionUsesConfiguredSideCrop)
		{
			const NlsSourceGeometry source = {
				0, 0, 3840, 1607, 3840.0 / 1607.0, true };
			const NlsPresentationCropDecision crop =
				ResolveNlsPresentationCrop(source, 16.0 / 9.0, 5.0, 0.0,
					NlsAspectDirection::WIDER_ONLY, 1.4, 6.0,
					NlsPresentationCropPreference::MINIMIZE_DISTORTION);
			Assert::IsTrue(crop.applied);
			Assert::AreEqual(230, crop.pixelsPerEdge);
			Assert::AreEqual(230, crop.source.left);
			Assert::AreEqual(3610, crop.source.right);
			const NlsMappingDecision mapping = EvaluateNlsMapping(true,
				crop.source.aspect, 16.0 / 9.0, 5.0, 0.0,
				NlsAspectDirection::WIDER_ONLY, 1.4);
			Assert::IsTrue(mapping.stretchRatio < 1.19);
		}

		TEST_METHOD(Vp0131InsufficientCropPreservesCompleteSource)
		{
			const NlsSourceGeometry source = {
				0, 0, 3840, 1607, 3840.0 / 1607.0, true };
			const NlsPresentationCropDecision crop =
				ResolveNlsPresentationCrop(source, 16.0 / 9.0, 5.0, 0.0,
					NlsAspectDirection::WIDER_ONLY, 1.22, 4.0,
					NlsPresentationCropPreference::PRESERVE_IMAGE);
			Assert::IsFalse(crop.applied);
			Assert::AreEqual(source.left, crop.source.left);
			Assert::AreEqual(source.right, crop.source.right);
			Assert::IsTrue(crop.reason.find("cannot satisfy") !=
				std::string::npos);
		}

		TEST_METHOD(Vp0131NarrowerMappingUsesSymmetricTopBottomCrop)
		{
			const NlsSourceGeometry source = {
				0, 0, 1920, 1080, 16.0 / 9.0, true };
			const NlsPresentationCropDecision crop =
				ResolveNlsPresentationCrop(source, 2.35, 5.0, 0.0,
					NlsAspectDirection::NARROWER_ONLY, 1.2, 5.0,
					NlsPresentationCropPreference::PRESERVE_IMAGE);
			Assert::IsTrue(crop.applied);
			Assert::IsFalse(crop.croppedLeftRight);
			Assert::AreEqual(50, crop.pixelsPerEdge);
			Assert::AreEqual(50, crop.source.top);
			Assert::AreEqual(1030, crop.source.bottom);
		}

		TEST_METHOD(Vp0089BalancedMapIsBoundedMonotonicAndAspectCorrect)
		{
			auto mapRadius = [](double radius, double centerScale,
				double curve, bool protectedGeometry, double centerProtection)
			{
				if (!protectedGeometry || centerProtection <= 0.0)
					return centerScale * radius -
						(centerScale - 1.0) * std::pow(radius, curve);
				if (radius <= centerProtection)
					return radius * centerScale;
				const double span = 1.0 - centerProtection;
				const double t = (radius - centerProtection) / span;
				const double t2 = t * t;
				const double t3 = t2 * t;
				const double t4 = t3 * t;
				const double t5 = t4 * t;
				const double h00 = 1.0 - 10.0 * t3 + 15.0 * t4 - 6.0 * t5;
				const double h10 = t - 6.0 * t3 + 8.0 * t4 - 3.0 * t5;
				const double h01 = 10.0 * t3 - 15.0 * t4 + 6.0 * t5;
				const double h11 = -4.0 * t3 + 7.0 * t4 - 3.0 * t5;
				const double startPosition = centerProtection * centerScale;
				const double edgeSlope = std::max(0.20,
					1.0 - 0.5 * (centerScale - 1.0) * curve);
				return h00 * startPosition + h10 * span * centerScale +
					h01 + h11 * span * edgeSlope;
			};

			for (const bool sourceWider : { false, true })
				for (const double ratio : { 1.0, 1.321875, 1.5 })
					for (const double strength : { 0.0, 0.8, 1.0 })
						for (const double balance : { 0.0, 0.25, 0.5, 1.0 })
					{
						const double requestedBalance = balance * strength;
						const double balanceLimit = ratio <= 1.000001 ? 1.0 :
							std::log(1.08) / std::log(ratio);
						const double effectiveBalance = std::min(
							requestedBalance, balanceLimit);
						const double q = sourceWider ? 1.0 / ratio : ratio;
						const double xExponent = sourceWider ?
							effectiveBalance : 1.0 - effectiveBalance;
						const double yExponent = sourceWider ?
							effectiveBalance - 1.0 : -effectiveBalance;
						const double xScale = std::pow(q, xExponent);
						const double yScale = std::pow(q, yExponent);
						Assert::AreEqual(q, xScale / yScale, 0.000001);
						Assert::IsTrue(std::pow(ratio, effectiveBalance) <=
							1.080001);
						if (!sourceWider &&
							(balance == 0.0 || strength == 0.0))
						{
							Assert::AreEqual(ratio, xScale, 0.000001);
							Assert::AreEqual(1.0, yScale, 0.000001);
						}

						for (const bool protectedGeometry : { false, true })
							for (const auto& axis : {
								std::pair<double, double>{ xScale, 0.35 },
								std::pair<double, double>{ yScale, 0.25 } })
							{
								double previous = 0.0;
								for (int sample = 0; sample <= 10000; ++sample)
								{
									const double radius = sample / 10000.0;
									const double mapped = mapRadius(radius, axis.first,
										2.0, protectedGeometry, axis.second);
									Assert::IsTrue(std::isfinite(mapped));
									Assert::IsTrue(mapped >= -0.000001 &&
										mapped <= 1.000001);
									Assert::IsTrue(mapped + 0.000001 >= previous);
									previous = mapped;
								}
								Assert::AreEqual(1.0, previous, 0.000001);
							}
					}
		}

		TEST_METHOD(UnstableOrRejectedGeometryWaits)
		{
			Assert::AreEqual(
				static_cast<int>(MadVRNlsMappingMode::WAITING),
				static_cast<int>(EvaluateNlsMapping(
					false, 0.0, 2.35, 5.0, 1.0, false).mode));
			Assert::AreEqual(
				static_cast<int>(MadVRNlsMappingMode::WAITING),
				static_cast<int>(EvaluateNlsMapping(
					true, 1.2, 2.35, 5.0, 1.3, false).mode));
		}

		TEST_METHOD(ExcessiveStretchUsesGeometryPreservingSafeFit)
		{
			const MadVRNlsMappingDecision pillarbox =
				EvaluateNlsMapping(
					true, 4.0 / 3.0, 2.35, 5.0, 1.0, false);
			Assert::AreEqual(
				static_cast<int>(MadVRNlsMappingMode::SAFE_FIT),
				static_cast<int>(pillarbox.mode));
			Assert::IsFalse(pillarbox.safeFitVertical);
			Assert::AreEqual((4.0 / 3.0) / 2.35,
				pillarbox.safeFitFraction, 0.000001);
			Assert::AreEqual(1.0, pillarbox.stretchRatio, 0.000001);

			const MadVRNlsMappingDecision letterbox =
				EvaluateNlsMapping(
					true, 4.0, 2.35, 5.0, 1.0, false);
			Assert::AreEqual(
				static_cast<int>(MadVRNlsMappingMode::SAFE_FIT),
				static_cast<int>(letterbox.mode));
			Assert::IsTrue(letterbox.safeFitVertical);
			Assert::AreEqual(2.35 / 4.0,
				letterbox.safeFitFraction, 0.000001);
		}

		TEST_METHOD(Vp0099DefaultSafetyAllowsUsefulAndRejectsExtremeMappings)
		{
			struct SafetyCase
			{
				double source;
				double target;
				NlsMappingMode mode;
			};
			const SafetyCase cases[] = {
				{ 4.0 / 3.0, 16.0 / 9.0, NlsMappingMode::ACTIVE },
				{ 16.0 / 9.0, 2.35, NlsMappingMode::ACTIVE },
				{ 4.0 / 3.0, 2.35, NlsMappingMode::SAFE_FIT },
				{ 4.0 / 3.0, 2.76, NlsMappingMode::SAFE_FIT },
				{ 16.0 / 9.0, 2.76, NlsMappingMode::SAFE_FIT },
			};
			for (const SafetyCase& testCase : cases)
			{
				const NlsMappingDecision decision = EvaluateNlsMapping(
					true, testCase.source, testCase.target,
					0.0, 0.0, false);
				Assert::AreEqual(static_cast<int>(testCase.mode),
					static_cast<int>(decision.mode));
				Assert::AreEqual(NLS_DEFAULT_MAXIMUM_STRETCH_RATIO,
					decision.maximumRatio, 0.000001);
				Assert::AreEqual(std::max(
					testCase.target / testCase.source,
					testCase.source / testCase.target),
					decision.requestedRatio, 0.000001);
			}
		}

		TEST_METHOD(Vp0099CustomSafetyLimitHasDeterministicBoundaries)
		{
			const NlsMappingDecision exact = EvaluateNlsMapping(
				true, 1.0, 1.35, 0.0, 0.0, false, 1.35);
			Assert::AreEqual(static_cast<int>(NlsMappingMode::ACTIVE),
				static_cast<int>(exact.mode));
			Assert::AreEqual(1.35, exact.stretchRatio, 0.000001);

			const NlsMappingDecision above = EvaluateNlsMapping(
				true, 1.0, 1.3501, 0.0, 0.0, false, 1.35);
			Assert::AreEqual(static_cast<int>(NlsMappingMode::SAFE_FIT),
				static_cast<int>(above.mode));

			for (double invalid : { 0.99, 1.5001,
				(std::numeric_limits<double>::quiet_NaN)() })
			{
				const NlsMappingDecision rejected = EvaluateNlsMapping(
					true, 1.0, 1.2, 0.0, 0.0, false, invalid);
				Assert::AreEqual(static_cast<int>(NlsMappingMode::WAITING),
					static_cast<int>(rejected.mode));
				Assert::IsTrue(rejected.reason.find("maximum stretch") !=
					std::string::npos);
			}
		}

		TEST_METHOD(Vp0099TargetResolutionUsesConfiguredOrExactPanelAspect)
		{
			Assert::AreEqual(2.35,
				ResolveNlsTargetAspect(true, 2.35, 16.0 / 9.0),
				0.000001);
			for (double panel : { 16.0 / 9.0, 4096.0 / 2160.0, 2.20 })
			{
				Assert::AreEqual(panel,
					ResolveNlsTargetAspect(false, 0.0, panel),
					0.000001);
			}
			Assert::AreEqual(0.0,
				ResolveNlsTargetAspect(false, 0.0, 0.0), 0.000001);
		}

		TEST_METHOD(Vp0099ProvisionalCropFallsBackToNumericRasterGeometry)
		{
			// Reproduce a changing, one-sided dark candidate from the Apple TV
			// home screen. Because no trusted crop is applied, NLS must use the
			// known 3840x2160 raster instead of waiting for crop authority.
			const NlsSourceGeometry geometry = ResolveNlsSourceGeometry(false,
				76, 0, 3840, 1968, 3840, 2160);
			Assert::IsTrue(geometry.valid);
			Assert::AreEqual(0, geometry.left);
			Assert::AreEqual(0, geometry.top);
			Assert::AreEqual(3840, geometry.right);
			Assert::AreEqual(2160, geometry.bottom);
			Assert::AreEqual(16.0 / 9.0, geometry.aspect, 0.000001);

			const NlsMappingDecision mapping = EvaluateNlsMapping(
				geometry.valid, geometry.aspect, 47.0 / 20.0,
				5.0, 1.0, false, 1.4);
			Assert::AreEqual(static_cast<int>(NlsMappingMode::ACTIVE),
				static_cast<int>(mapping.mode));
			Assert::IsFalse(mapping.verticalWarp);
			Assert::AreEqual(1.321875, mapping.stretchRatio, 0.000001);
		}

		TEST_METHOD(Vp0104MadVRFullRasterFallbackEstablishesNlsContract)
		{
			// DirectShow's detector may be reacquiring after a renderer reset. The
			// negotiated raster is still complete geometry, so madVR must be able
			// to install NLS instead of remaining in WAITING.
			const NlsSourceGeometry source = ResolveNlsSourceGeometry(false,
				0, 0, 3840, 2160, 3840, 2160);
			const MadVRNlsMappingDecision decision = EvaluateNlsMapping(
				source.valid, source.aspect, 47.0 / 20.0,
				5.0, 1.0, false, 1.4);
			Assert::AreEqual(static_cast<int>(MadVRNlsMappingMode::ACTIVE),
				static_cast<int>(decision.mode));

			const MadVRActivePictureGeometry geometry = {
				source.aspect, 0.0, 0.0, 1.0, 1.0, 10, 7, true };
			const MadVRNlsPresentationPlan plan =
				ResolveMadVRNlsPresentationPlan(decision, geometry);
			Assert::IsTrue(plan.customShader);
			Assert::AreEqual(47ul, plan.aspectX);
			Assert::AreEqual(20ul, plan.aspectY);
		}

		TEST_METHOD(ScreenAndContentMatrixUsesExpectedMappings)
		{
			struct MatrixCase
			{
				double source;
				double target;
				MadVRNlsMappingMode mode;
				bool verticalWarp;
				double stretchRatio;
			};
			const MatrixCase cases[] = {
				{ 4.0 / 3.0, 16.0 / 9.0, MadVRNlsMappingMode::ACTIVE,
					false, 4.0 / 3.0 },
				{ 16.0 / 9.0, 16.0 / 9.0,
					MadVRNlsMappingMode::LINEAR_PASSTHROUGH, false, 1.0 },
				{ 2.35, 16.0 / 9.0, MadVRNlsMappingMode::ACTIVE,
					true, 2.35 / (16.0 / 9.0) },
				{ 16.0 / 9.0, 2.35, MadVRNlsMappingMode::ACTIVE,
					false, 2.35 / (16.0 / 9.0) },
				{ 4.0 / 3.0, 2.35, MadVRNlsMappingMode::SAFE_FIT,
					false, 1.0 },
				{ 1.90, 2.35, MadVRNlsMappingMode::ACTIVE,
					false, 2.35 / 1.90 },
				{ 2.35, 2.35, MadVRNlsMappingMode::LINEAR_PASSTHROUGH,
					false, 1.0 }
			};

			for (const MatrixCase& testCase : cases)
			{
				const MadVRNlsMappingDecision decision =
					EvaluateNlsMapping(true, testCase.source,
						testCase.target, 5.0, 1.0, false);
				Assert::AreEqual(static_cast<int>(testCase.mode),
					static_cast<int>(decision.mode));
				Assert::AreEqual(testCase.verticalWarp, decision.verticalWarp);
				Assert::AreEqual(testCase.stretchRatio,
					decision.stretchRatio, 0.000001);
			}
		}

		TEST_METHOD(ScreenProfilesResolveStableOutputContracts)
		{
			unsigned long aspectX = 0;
			unsigned long aspectY = 0;
			Assert::IsTrue(ResolveMadVRNlsOutputAspect(
				16.0 / 9.0, aspectX, aspectY));
			Assert::AreEqual(16ul, aspectX);
			Assert::AreEqual(9ul, aspectY);

			Assert::IsTrue(ResolveMadVRNlsOutputAspect(
				2.35, aspectX, aspectY));
			Assert::AreEqual(47ul, aspectX);
			Assert::AreEqual(20ul, aspectY);

			Assert::IsTrue(ResolveMadVRNlsOutputAspect(
				2.0, aspectX, aspectY));
			Assert::AreEqual(2ul, aspectX);
			Assert::AreEqual(1ul, aspectY);
		}

		TEST_METHOD(EternalsLetterboxUsesCompensatedMadVRPresentation)
		{
			MadVRNlsMappingDecision decision;
			decision.mode = MadVRNlsMappingMode::ACTIVE;
			decision.sourceAspect = 3840.0 / 2024.0;
			decision.targetAspect = 2.35;
			decision.stretchRatio =
				decision.targetAspect / decision.sourceAspect;
			decision.verticalWarp = false;
			decision.reason = "active picture is narrower than the target";
			const MadVRActivePictureGeometry geometry{
				decision.sourceAspect, 0.0, 68.0 / 2160.0,
				1.0, 2092.0 / 2160.0, 7, 3, true };

			const MadVRNlsPresentationPlan plan =
				ResolveMadVRNlsPresentationPlan(decision, geometry);
			Assert::IsTrue(plan.customShader);
			Assert::AreEqual(2.35 * 2024.0 / 2160.0,
				plan.rasterAspect, 0.000001);
			Assert::AreEqual(plan.rasterAspect,
				static_cast<double>(plan.aspectX) / plan.aspectY, 0.000001);
			Assert::AreEqual(geometry.left,
				plan.shaderGeometry.left, 0.000001);
			Assert::AreEqual(geometry.top,
				plan.shaderGeometry.top, 0.000001);
			Assert::AreEqual(geometry.right,
				plan.shaderGeometry.right, 0.000001);
			Assert::AreEqual(geometry.bottom,
				plan.shaderGeometry.bottom, 0.000001);
			Assert::AreEqual(2.35,
				plan.rasterAspect *
				(geometry.right - geometry.left) /
				(geometry.bottom - geometry.top),
				0.000001);
			Assert::AreEqual(static_cast<int>(MadVRNlsMappingMode::ACTIVE),
				static_cast<int>(ConstrainMadVRNlsMappingToGeometry(
					decision, geometry).mode));
		}

		TEST_METHOD(MadVRHybridNlsSupportsBarsOnEitherAxis)
		{
			MadVRNlsMappingDecision horizontal;
			horizontal.mode = MadVRNlsMappingMode::ACTIVE;
			horizontal.sourceAspect = 1.90;
			horizontal.targetAspect = 2.35;
			horizontal.verticalWarp = false;
			horizontal.reason = "active picture is narrower than the target";

			const MadVRActivePictureGeometry fullRaster{
				1.90, 0.0, 0.0, 1.0, 1.0, 1, 1, true };
			Assert::IsTrue(ResolveMadVRNlsPresentationPlan(
				horizontal, fullRaster).customShader);
			Assert::AreEqual(47ul, ResolveMadVRNlsPresentationPlan(
				horizontal, fullRaster).aspectX);

			const MadVRActivePictureGeometry onePixelSideCrop{
				1.90, 1.0 / 3840.0, 0.03, 1.0, 0.97, 2, 1, true };
			Assert::IsTrue(ResolveMadVRNlsPresentationPlan(
				horizontal, onePixelSideCrop).customShader);

			MadVRNlsMappingDecision vertical = horizontal;
			vertical.sourceAspect = 2.60;
			vertical.targetAspect = 2.35;
			vertical.verticalWarp = true;
			const MadVRActivePictureGeometry pillarbox{
				2.60, 0.05, 0.0, 0.95, 1.0, 3, 1, true };
			Assert::IsTrue(ResolveMadVRNlsPresentationPlan(
				vertical, pillarbox).customShader);
			const MadVRActivePictureGeometry letterbox{
				2.60, 0.0, 0.03, 1.0, 0.97, 4, 1, true };
			Assert::IsTrue(ResolveMadVRNlsPresentationPlan(
				vertical, letterbox).customShader);

			const MadVRActivePictureGeometry windowbox{
				1.90, 0.05, 0.03, 0.95, 0.97, 5, 1, true };
			Assert::IsTrue(ResolveMadVRNlsPresentationPlan(
				horizontal, windowbox).customShader);
			const MadVRNlsMappingDecision constrained =
				ConstrainMadVRNlsMappingToGeometry(horizontal, windowbox);
			Assert::AreEqual(static_cast<int>(MadVRNlsMappingMode::ACTIVE),
				static_cast<int>(constrained.mode));
			Assert::AreEqual(horizontal.reason.c_str(),
				constrained.reason.c_str());
		}

		TEST_METHOD(FourByThreePillarboxCanMapToSixteenByNineInMadVR)
		{
			const MadVRNlsMappingDecision decision = EvaluateNlsMapping(
				true, 4.0 / 3.0, 16.0 / 9.0, 5.0, 1.0, false, 1.4);
			Assert::AreEqual(static_cast<int>(MadVRNlsMappingMode::ACTIVE),
				static_cast<int>(decision.mode));
			Assert::IsFalse(decision.verticalWarp);
			const MadVRActivePictureGeometry geometry{
				4.0 / 3.0, 0.125, 0.0, 0.875, 1.0, 9, 2, true };
			const MadVRNlsPresentationPlan plan =
				ResolveMadVRNlsPresentationPlan(decision, geometry);
			Assert::IsTrue(plan.customShader);
			Assert::AreEqual(geometry.left,
				plan.shaderGeometry.left, 0.000001);
			Assert::AreEqual(geometry.right,
				plan.shaderGeometry.right, 0.000001);
			Assert::AreEqual(16.0 / 9.0,
				plan.rasterAspect * 0.75, 0.000001);
		}

		TEST_METHOD(PostResizeNlsCompilesForBothAxesAndGeometries)
		{
			for (const bool vertical : { false, true })
			{
				for (const int geometry : { 0, 1 })
				{
					const auto source = ExpandNlsHlsl(2, vertical, geometry,
						{ { "stretch_ratio", "1.30593000" } }, true);
					Assert::IsFalse(source.empty());
					Assert::IsTrue(source.find("{{") == std::string::npos);
					CComPtr<ID3DBlob> bytecode, diagnostics;
					const HRESULT result = D3DCompile(source.data(), source.size(),
						"NLS-post.hlsl", nullptr, nullptr, "main", "ps_3_0",
						0, 0, &bytecode, &diagnostics);
					Assert::IsTrue(SUCCEEDED(result));
				}
			}
		}

		TEST_METHOD(LoggedMadVRCropVariantsCompileWithoutPreflightNormalization)
		{
			// Actual runtime values for the two 1080p rectangles in the NLS-2
			// activation log. Compile these sources, not identity preflight inputs.
			for (int cropped = 0; cropped <= 1; ++cropped)
			{
				const std::map<std::string, std::string> parameters = {
					{ "active_left", "0.00000000" },
					{ "active_top", "0.00000000" },
					{ "active_right", cropped ? "0.99947917" : "1.00000000" },
					{ "active_bottom", cropped ? "0.99907407" : "1.00000000" },
					{ "stretch_ratio", cropped ? "1.32133924" : "1.32187500" }
				};
				for (int quality = 0; quality <= 3; ++quality)
				{
					for (int geometry = 0; geometry <= 1; ++geometry)
					{
						const auto source = ExpandNlsHlsl(quality, false, geometry, parameters);
						Assert::IsTrue(source.find("{{") == std::string::npos);
						CComPtr<ID3DBlob> bytecode, diagnostics;
						const auto result = D3DCompile(source.data(), source.size(),
							"NLS.hlsl", nullptr, nullptr, "main", "ps_3_0", 0, 0,
							&bytecode, &diagnostics);
						if (FAILED(result) && diagnostics)
							Logger::WriteMessage(static_cast<const char*>(diagnostics->GetBufferPointer()));
						Assert::IsTrue(SUCCEEDED(result));
						Assert::IsNotNull(bytecode.p);
					}
				}
			}
		}

		TEST_METHOD(BarPreservingNlsHlslCompilesEveryRuntimeVariant)
		{
			const std::string templateSource = LoadNlsHlsl();
			Assert::IsFalse(templateSource.empty());
			Assert::IsTrue(templateSource.find(
				"if (!insideActivePicture)") != std::string::npos);
			Assert::IsTrue(templateSource.find(
				"return tex2D(s0, tex);") != std::string::npos);
			Assert::IsTrue(templateSource.find(
				"activeMinimum, activeMaximum") != std::string::npos);

			for (int quality = 0; quality <= 3; ++quality)
			{
				for (int geometry = 0; geometry <= 1; ++geometry)
				{
					for (int vertical = 0; vertical <= 1; ++vertical)
					{
						const std::string source = ExpandNlsHlsl(
							quality, vertical != 0, geometry);
						Assert::IsTrue(source.find("{{") ==
							std::string::npos);
						CComPtr<ID3DBlob> bytecode;
						CComPtr<ID3DBlob> diagnostics;
						const HRESULT result = D3DCompile(source.data(),
							source.size(), "NLS.hlsl", nullptr, nullptr,
							"main", "ps_3_0", 0, 0,
							&bytecode, &diagnostics);
						Assert::IsTrue(SUCCEEDED(result));
						Assert::IsNotNull(bytecode.p);
					}
				}
			}
		}

		TEST_METHOD(MadVRHybridNlsRejectsInvalidOrInactiveGeometry)
		{
			MadVRNlsMappingDecision decision;
			decision.mode = MadVRNlsMappingMode::ACTIVE;
			decision.sourceAspect = 1.90;
			decision.targetAspect = 2.35;
			MadVRActivePictureGeometry geometry{
				1.90, 0.0, 0.03, 1.0, 0.97, 1, 1, false };
			Assert::IsFalse(ResolveMadVRNlsPresentationPlan(
				decision, geometry).customShader);

			geometry.stable = true;
			geometry.right = 1.01;
			Assert::IsFalse(ResolveMadVRNlsPresentationPlan(
				decision, geometry).customShader);
			geometry.right = 1.0;
			geometry.bottom = geometry.top;
			Assert::IsFalse(ResolveMadVRNlsPresentationPlan(
				decision, geometry).customShader);
			geometry.bottom = 0.97;
			geometry.aspectRatio = 0.0;
			Assert::IsFalse(ResolveMadVRNlsPresentationPlan(
				decision, geometry).customShader);

			geometry = {
				1.90, 0.0, 0.03, 1.0, 0.97, 1, 1, true };
			decision.mode = MadVRNlsMappingMode::SAFE_FIT;
			const MadVRNlsPresentationPlan safeFit =
				ResolveMadVRNlsPresentationPlan(decision, geometry);
			Assert::IsFalse(safeFit.customShader);
			Assert::AreEqual(0ul, safeFit.aspectX);
			Assert::AreEqual(0ul, safeFit.aspectY);
			decision.mode = MadVRNlsMappingMode::WAITING;
			Assert::IsFalse(ResolveMadVRNlsPresentationPlan(
				decision, geometry).customShader);
		}

		TEST_METHOD(RestartOnlyWhenEffectiveScreenContractChanges)
		{
			const double nativeAspect = 16.0 / 9.0;
			Assert::IsFalse(MadVROutputAspectRequiresRestart(
				0, 0, 16, 9, nativeAspect));
			Assert::IsFalse(MadVROutputAspectRequiresRestart(
				16, 9, 0, 0, nativeAspect));
			Assert::IsTrue(MadVROutputAspectRequiresRestart(
				0, 0, 235, 100, nativeAspect));
			Assert::IsTrue(MadVROutputAspectRequiresRestart(
				235, 100, 16, 9, nativeAspect));
			Assert::IsFalse(MadVROutputAspectRequiresRestart(
				235, 100, 235, 100, nativeAspect));
		}

		TEST_METHOD(ShaderChainPlanMutatesOnlyChangedStages)
		{
			MadVRShaderChainUpdatePlan plan =
				ResolveMadVRShaderChainUpdatePlan(
					true, 11, 12, false, true, 21, 21, false);
			Assert::IsTrue(plan.preScale);
			Assert::IsFalse(plan.postScale);
			Assert::IsTrue(plan.Any());

			plan = ResolveMadVRShaderChainUpdatePlan(
				true, 12, 12, false, true, 21, 22, false);
			Assert::IsFalse(plan.preScale);
			Assert::IsTrue(plan.postScale);

			plan = ResolveMadVRShaderChainUpdatePlan(
				true, 12, 12, false, true, 22, 22, false);
			Assert::IsFalse(plan.Any());
		}

		TEST_METHOD(NewShaderChainDoesNotClearUnownedEmptyStages)
		{
			const MadVRShaderChainUpdatePlan empty =
				ResolveMadVRShaderChainUpdatePlan(
					false, 0, 1, true, false, 0, 1, true);
			Assert::IsFalse(empty.Any());

			const MadVRShaderChainUpdatePlan preOnly =
				ResolveMadVRShaderChainUpdatePlan(
					false, 0, 10, false, false, 0, 1, true);
			Assert::IsTrue(preOnly.preScale);
			Assert::IsFalse(preOnly.postScale);
		}

		TEST_METHOD(ShaderShortcutRepeatDoesNotFallThroughAfterModifierRelease)
		{
			ShortcutDebounceState state;
			Assert::IsFalse(state.ProcessPhysicalKey(
				'N', true, false, false, true));
			state.Queue(101, 1000);
			// The same physical key is still down after Shift is released. Windows
			// emits an unmodified repeat. It retains the pending modified intent and
			// postpones application until the physical key is released.
			Assert::IsTrue(state.ProcessPhysicalKey(
				'N', true, false, true, true));
			state.Touch(1100);
			uint32_t command = 0;
			Assert::IsFalse(state.TryTake(1400, 200, command));
			Assert::IsFalse(state.ProcessPhysicalKey(
				'N', false, true, false, true));
			state.Touch(1400);
			Assert::IsFalse(state.TryTake(1599, 200, command));
			Assert::IsTrue(state.TryTake(1600, 200, command));
			Assert::AreEqual(static_cast<uint32_t>(101), command);
			// A distinct press after key-up remains an intentional reset.
			Assert::IsFalse(state.ProcessPhysicalKey(
				'N', true, false, false, true));
		}

		TEST_METHOD(ShaderShortcutDebounceAppliesLastIntent)
		{
			ShortcutDebounceState state;
			state.Queue(101, 1000);
			state.Queue(102, 1100);
			uint32_t command = 0;
			Assert::IsFalse(state.TryTake(1299, 200, command));
			Assert::IsTrue(state.TryTake(1300, 200, command));
			Assert::AreEqual(static_cast<uint32_t>(102), command);
			Assert::IsFalse(state.HasPending());
		}

		TEST_METHOD(RendererReplacementRebindsExactTrustedGeometry)
		{
			MadVRShaderRuntimeState state;
			state.SetNlsTargetAspect(2.35);
			const uint64_t firstRenderer = state.BeginRendererGeneration();
			state.SetRuleSelection("nls", "nls",
				MadVRNlsMappingMode::ACTIVE);
			MadVRActivePictureGeometry geometry{
				1.90, 0.0, 0.08, 1.0, 0.92, 7, firstRenderer, true };
			Assert::IsTrue(state.SetActiveGeometry(geometry));

			Assert::IsTrue(
				state.PrepareNlsOutputContractRendererReplacement());
			const uint64_t secondRenderer = state.BeginRendererGeneration();
			const MadVRShaderRuntimeSnapshot restored = state.GetSnapshot();
			Assert::AreEqual("nls", restored.requestedRule.c_str());
			Assert::AreEqual("nls", restored.effectiveRule.c_str());
			Assert::AreEqual(
				static_cast<int>(MadVRNlsMappingMode::ACTIVE),
				static_cast<int>(restored.nlsMode));
			Assert::AreEqual(
				static_cast<int>(MadVRNlsMappingMode::ACTIVE),
				static_cast<int>(restored.lastSafeNlsMode));
			Assert::AreEqual(2.35, restored.nlsTargetAspect, 0.000001);
			Assert::IsTrue(restored.activeGeometry.stable);
			Assert::AreEqual(secondRenderer,
				restored.activeGeometry.rendererGeneration);
			Assert::AreEqual(geometry.left,
				restored.activeGeometry.left, 0.000001);

			Assert::IsFalse(state.SetActiveGeometry(geometry));
			geometry.rendererGeneration = secondRenderer;
			geometry.generation = 1;
			Assert::IsTrue(state.SetActiveGeometry(geometry));
		}

		TEST_METHOD(UnpreparedRendererReplacementRejectsOldGeometry)
		{
			MadVRShaderRuntimeState state;
			const uint64_t firstRenderer = state.BeginRendererGeneration();
			state.SetRuleSelection("nls", "nls",
				MadVRNlsMappingMode::ACTIVE);
			Assert::IsTrue(state.SetActiveGeometry({
				1.90, 0.0, 0.08, 1.0, 0.92, 7, firstRenderer, true }));

			state.BeginRendererGeneration();
			const auto snapshot = state.GetSnapshot();
			Assert::AreEqual(
				static_cast<int>(MadVRNlsMappingMode::WAITING),
				static_cast<int>(snapshot.nlsMode));
			Assert::IsFalse(snapshot.activeGeometry.stable);
		}

		TEST_METHOD(ManualOffClearsTheArmedNlsState)
		{
			MadVRShaderRuntimeState state;
			const uint64_t renderer = state.BeginRendererGeneration();
			state.SetRuleSelection("nls", "nls",
				MadVRNlsMappingMode::LINEAR_PASSTHROUGH);
			Assert::IsTrue(state.SetActiveGeometry({
				2.35, 0.0, 0.1, 1.0, 0.9, 2, renderer, true }));

			state.SetRuleSelection("nls_off", "nls_off",
				MadVRNlsMappingMode::OFF);
			const MadVRShaderRuntimeSnapshot snapshot = state.GetSnapshot();
			Assert::AreEqual("nls_off", snapshot.requestedRule.c_str());
			Assert::AreEqual(
				static_cast<int>(MadVRNlsMappingMode::OFF),
				static_cast<int>(snapshot.nlsMode));
			Assert::AreEqual(
				static_cast<int>(MadVRNlsMappingMode::OFF),
				static_cast<int>(snapshot.lastSafeNlsMode));
			Assert::IsFalse(snapshot.activeGeometry.stable);
		}

		TEST_METHOD(ShaderFilesAlwaysResolveBesideExecutable)
		{
			std::string resolved;
			std::string error;
			Assert::IsTrue(MadVRShaderLoader::ResolveShaderFilename(
				"NLS.hlsl",
				"C:\\Videoprocessor\\vp\\VideoProcessor.exe",
				resolved, error));
			Assert::AreEqual(
				"C:\\Videoprocessor\\vp\\shaders\\NLS.hlsl",
				resolved.c_str());
		}

		TEST_METHOD(RenderersAcceptOnlyTheirCompatibleShaderSource)
		{
			Assert::IsTrue(
				MadVRShaderLoader::IsShaderFilenameCompatible(
					"NLS.hlsl", ShaderRendererBackend::MADVR));
			Assert::IsFalse(
				MadVRShaderLoader::IsShaderFilenameCompatible(
					"NLS.glsl", ShaderRendererBackend::MADVR));
			Assert::IsTrue(
				MadVRShaderLoader::IsShaderFilenameCompatible(
					"NLS.glsl", ShaderRendererBackend::LIBPLACEBO));
			Assert::IsTrue(
				MadVRShaderLoader::IsShaderFilenameCompatible(
					"NLS.hook", ShaderRendererBackend::LIBPLACEBO));
			Assert::IsFalse(
				MadVRShaderLoader::IsShaderFilenameCompatible(
					"NLS.hlsl", ShaderRendererBackend::LIBPLACEBO));
			Assert::IsTrue(
				MadVRShaderLoader::IsShaderFilenameCompatible(
					"", ShaderRendererBackend::MADVR));
			Assert::IsTrue(
				MadVRShaderLoader::IsShaderFilenameCompatible(
					"", ShaderRendererBackend::LIBPLACEBO));
		}

		TEST_METHOD(ShaderFileConfigurationRejectsDirectoriesAndTraversal)
		{
			const char* invalid[] = {
				"",
				"shaders\\NLS.hlsl",
				"subdir/NLS.hlsl",
				"..\\NLS.hlsl",
				"C:\\shaders\\NLS.hlsl",
				"NLS.hlsl:alternate"
			};
			for (const char* filename : invalid)
			{
				std::string resolved;
				std::string error;
				Assert::IsFalse(MadVRShaderLoader::ResolveShaderFilename(
					filename,
					"C:\\Videoprocessor\\vp\\VideoProcessor.exe",
					resolved, error));
				Assert::IsFalse(error.empty());
			}
		}

		TEST_METHOD(SafeFitRemainsEffectiveAcrossRendererReplacement)
		{
			MadVRShaderRuntimeState state;
			const uint64_t firstRenderer = state.BeginRendererGeneration();
			MadVRNlsMappingDecision decision;
			decision.mode = MadVRNlsMappingMode::SAFE_FIT;
			decision.sourceAspect = 4.0 / 3.0;
			decision.targetAspect = 2.35;
			decision.safeFitFraction = decision.sourceAspect /
				decision.targetAspect;
			state.SetNlsDecision(decision);
			state.SetRuleSelection("nls", "nls",
				MadVRNlsMappingMode::SAFE_FIT);
			MadVRActivePictureGeometry geometry;
			geometry.aspectRatio = decision.sourceAspect;
			geometry.left = 0.125;
			geometry.right = 0.875;
			geometry.bottom = 1.0;
			geometry.rendererGeneration = firstRenderer;
			geometry.stable = true;
			Assert::IsTrue(state.SetActiveGeometry(geometry));

			Assert::IsTrue(
				state.PrepareNlsOutputContractRendererReplacement());
			const uint64_t secondRenderer = state.BeginRendererGeneration();
			const MadVRShaderRuntimeSnapshot snapshot = state.GetSnapshot();
			Assert::AreEqual(
				static_cast<int>(MadVRNlsMappingMode::SAFE_FIT),
				static_cast<int>(snapshot.nlsMode));
			Assert::AreEqual(
				static_cast<int>(MadVRNlsMappingMode::SAFE_FIT),
				static_cast<int>(snapshot.lastSafeNlsMode));
			Assert::AreEqual(secondRenderer, snapshot.rendererGeneration);
			Assert::IsTrue(snapshot.activeGeometry.stable);
			Assert::AreEqual(secondRenderer,
				snapshot.activeGeometry.rendererGeneration);
			Assert::AreEqual(geometry.left,
				snapshot.activeGeometry.left, 0.000001);
			Assert::AreEqual(4.0 / 3.0,
				snapshot.nlsDecision.sourceAspect, 0.000001);
			Assert::AreEqual(2.35,
				snapshot.nlsDecision.targetAspect, 0.000001);
		}

		TEST_METHOD(WindowedNlsUsesConfiguredScopeCanvas)
		{
			const DirectShowViewportPlacement windowed =
				ResolveDirectShowViewportPlacement(2560, 1440, false, true,
					47.0 / 20.0);
			Assert::IsTrue(windowed.usesWindowedScopeCanvas);
			Assert::AreEqual(0L, windowed.x);
			Assert::AreEqual(175L, windowed.y);
			Assert::AreEqual(2560L, windowed.width);
			Assert::AreEqual(1089L, windowed.height);

			const DirectShowViewportPlacement fullscreen =
				ResolveDirectShowViewportPlacement(2560, 1440, true, true,
					47.0 / 20.0);
			Assert::IsFalse(fullscreen.usesWindowedScopeCanvas);
			Assert::AreEqual(1440L, fullscreen.height);

			const DirectShowViewportPlacement native =
				ResolveDirectShowViewportPlacement(2560, 1440, false, true,
					16.0 / 9.0);
			Assert::IsFalse(native.usesWindowedScopeCanvas);
			Assert::AreEqual(1440L, native.height);
		}
	};
}
