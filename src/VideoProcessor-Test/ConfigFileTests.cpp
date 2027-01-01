#include "pch.h"
#include <set>
#include <PicturePlacementUpdatePolicy.h>
#include <MotionPlaybackStatus.h>
#include "BackendInputConfig.h"

#include <ApplicationInterface.h>
#include <ApplicationShutdownPolicy.h>
#include <BuildIdentityPolicy.h>
#include <ModernOperatorLayout.h>
#include <ModernOperatorStatusPolicy.h>
#include <ConfigFile.h>
#include <ActiveProfileStatus.h>
#include <PPMCorrectionLoader.h>
#include <ColorOutputProfileMigration.h>
#include <ConfigurationLiveApply.h>
#include <ConfigurationApplyPolicy.h>
#include <DisplayTopologySession.h>
#include <EventActionLauncher.h>
#include <MainConfigSchema.h>
#include <vprenderer/StatsOsdSettings.h>
#include <QueueConfiguration.h>
#include <QueueProfileRestartPolicy.h>
#include <ProfileChangeOverlay.h>
#include <blackmagic_decklink/BlackMagicDeckLinkTranslate.h>
#include <guid.h>
#include <microsoft_directshow/DirectShowTranslations.h>
#include <microsoft_directshow/MadVRShaderLoader.h>
#include <microsoft_directshow/video_renderers/DirectShowVideoRenderers.h>
#include <RendererConfigView.h>
#include <RendererProfileConfig.h>
#include <ShaderConfigValidation.h>
#include <UnifiedProfileRuntime.h>
#include <SourceAspectPublication.h>
#include <VideoConversionOverride.h>
#include <vprenderer/LibplaceboRendererPluginApi.h>
#include "CppUnitTest.h"

#include <cmath>
#include <fstream>
#include <map>
#include <sstream>
#include <vector>
using namespace Microsoft::VisualStudio::CppUnitTestFramework;

namespace VideoProcessorTest
{
	struct CachedConfigTestFile
	{
		std::string path;
		CachedConfigTestFile()
		{
			char directory[MAX_PATH]{}, file[MAX_PATH]{};
			Assert::IsTrue(GetTempPathA(MAX_PATH, directory) != 0);
			Assert::IsTrue(GetTempFileNameA(directory, "vpc", 0, file) != 0);
			path = file;
		}
		~CachedConfigTestFile() { DeleteFileA(path.c_str()); }
		void Write(const char* value)
		{
			std::ofstream file(path, std::ios::trunc);
			file << "[general]\nvalue: " << value << "\n";
		}
	};

	TEST_CLASS(ConfigurationReadCacheTests)
	{
	public:
        TEST_METHOD(LocalDeploymentConfigInitializesPlayerProfiles)
        {
            char path[MAX_PATH]{};
            const auto length = GetEnvironmentVariableA("VP_TEST_STARTUP_CONFIG", path, MAX_PATH);
            CachedConfigTestFile fixture;
            if (!length)
            {
                std::ofstream(fixture.path) <<
                    "[general]\npersist_profile_selection: false\n"
                    "[vprenderer.subtitles.Classic]\ntype: classic\nsubtitle_analysis_cadence: every_frame\n"
                    "[vprenderer.subtitles.Reconstruction]\ntype: generated_gray\nsubtitle_analysis_cadence: paired\n"
                    "[actions.wide]\non: source.aspect.changed\nwhen: ${source_aspect} >= 2.30\n"
                    "run: C:\\Windows\\System32\\cmd.exe ${source_aspect}\n";
                strcpy_s(path, fixture.path.c_str());
            }
            Assert::IsTrue(length < MAX_PATH);
            ConfigFile config;
            Assert::IsTrue(config.Load(path));
            Assert::IsTrue(config.GetWarnings().empty(), L"Configuration syntax warning");
            std::string error;
            const auto check = [&](bool ok) {
                if (!ok) Assert::Fail(std::wstring(error.begin(), error.end()).c_str());
            };
            check(MainConfigSchema::Validate(config, error));
            check(DisplayRuleExpression::ValidateConfig(config, error));
            check(RendererProfileConfig::ValidateOwnedSections(config, error));
            UnifiedProfileRuntime::Runtime runtime;
            check(runtime.Initialize(config, {}, error));
            Assert::IsTrue(runtime.IsInitialized());
            Assert::IsTrue(runtime.GetSnapshot() != nullptr);
        }

        TEST_METHOD(SourceAspectProfileActivationKeepsMovieAndScreenIndependent)
        {
            CachedConfigTestFile fixture;
            std::ofstream(fixture.path) <<
                "[general]\npersist_profile_selection: false\n"
                "[vprenderer.viewport]\nscreen_aspect: 16:9\n"
                "[vprenderer.viewport.scope]\nscreen_aspect: 2.35:1\n"
                "[actions.wide]\non: source.aspect.changed\n"
                "when: ${source_aspect} >= 2.30\nactivate_profiles: viewport=scope\n"
                "[actions.read]\non: profile.viewport.changed\n"
                "run: C:\\Windows\\System32\\cmd.exe ${source_aspect} ${screen_aspect}\n";
            ConfigFile config; Assert::IsTrue(config.Load(fixture.path));
            std::string error; UnifiedProfileRuntime::Runtime runtime;
            Assert::IsTrue(runtime.Initialize(config, {}, error), std::wstring(error.begin(), error.end()).c_str());
            std::vector<UnifiedProfileRuntime::ActionInvocation> actions;
            Assert::AreEqual(16.0/9, runtime.GetSnapshot()->viewport.screenAspect.value, 1e-12);
            Assert::IsTrue(runtime.ObserveSourceAspect({1,1,1.78,true}, actions, error));
            Assert::IsTrue(actions.empty());
            Assert::IsTrue(runtime.ObserveSourceAspect({1,2,2.4,true}, actions, error));
            Assert::AreEqual(size_t(1), actions.size());
            UnifiedProfileRuntime::SelectionResult selected;
            Assert::IsTrue(runtime.ActivateProfiles(actions.front(), {}, selected, error));
            Assert::IsTrue(selected.changed, L"Aspect action did not switch the viewport");
            Assert::AreEqual("scope", selected.snapshot->viewport.profile.c_str());
            Assert::AreEqual(size_t(1), selected.actions.size());
            const auto& args = selected.actions.front().action.arguments;
            Assert::AreEqual(2.4, std::stod(args), 1e-12);
            Assert::AreEqual(2.35, std::stod(args.substr(args.find(' '))), 1e-12);
        }

        TEST_METHOD(SourceAspectChangeLaunchesCommandWithBothRatios)
        {
            CachedConfigTestFile fixture, output;
            // Launch uses the config directory. Only pass the generated leaf to cmd.
            const auto leaf = output.path.substr(output.path.find_last_of("\\/") + 1);
            std::ofstream(fixture.path) <<
                "[general]\npersist_profile_selection: false\n"
                "[actions.wide]\non: source.aspect.changed\n"
                "when: ${source_aspect} >= 2.30 && ${previous.source_aspect} < 2.30\n"
                "run: C:\\Windows\\System32\\cmd.exe /d /c echo ${source_aspect} ${previous.source_aspect} > " << leaf << "\n";
            ConfigFile config;
            Assert::IsTrue(config.Load(fixture.path));
            UnifiedProfileRuntime::Runtime runtime;
            std::string error;
            Assert::IsTrue(runtime.Initialize(config, {}, error));
            std::vector<UnifiedProfileRuntime::ActionInvocation> actions;
            Assert::IsTrue(runtime.ObserveSourceAspect({1,1,1.78,true}, actions, error));
            Assert::IsTrue(actions.empty());
            Assert::IsTrue(runtime.ObserveSourceAspect({1,2,2.39,true}, actions, error));
            Assert::AreEqual(size_t(1), actions.size());
            Assert::IsTrue(runtime.IsCurrentActionInvocation(actions.front()));
            EventActionLauncher::Launch(actions.front().action, fixture.path, true);
            double current = 0, previous = 0;
            std::ifstream result(output.path);
            Assert::IsTrue(bool(result >> current >> previous));
            Assert::AreEqual(2.39, current, 1e-12);
            Assert::AreEqual(1.78, previous, 1e-12);
        }

        TEST_METHOD(SourceAspectActionsUseOnlyChangedNativePublications)
        {
            CachedConfigTestFile fixture;
            std::ofstream(fixture.path) <<
                "[general]\npersist_profile_selection: false\n"
                "[actions.wide]\non: source.aspect.changed\n"
                "when: ${source_aspect} >= 2.30 && ${previous.source_aspect} < 2.30\n"
                "run: C:\\Windows\\System32\\cmd.exe ${source_aspect} ${previous.source_aspect}\n"
                "[actions.flat]\non: source.aspect.changed\n"
                "when: ${source_aspect} < 2.30\nrun: C:\\Windows\\System32\\cmd.exe ${event}\n"
                "[actions.read]\non: renderer.ready\nrun: C:\\Windows\\System32\\cmd.exe ${source_aspect}\n";
            ConfigFile config; Assert::IsTrue(config.Load(fixture.path));
            std::string error; UnifiedProfileRuntime::Runtime runtime;
            Assert::IsTrue(runtime.Initialize(config, {}, error), std::wstring(error.begin(), error.end()).c_str());
            const auto snapshot = runtime.GetSnapshot();
            Assert::IsTrue(runtime.HasActionForEvent("source.aspect.changed"));
            std::vector<UnifiedProfileRuntime::ActionInvocation> actions;
            UnifiedProfileRuntime::ActionInvocation manual;
            Assert::IsFalse(runtime.PrepareManualAction("read", manual, error));
            const auto observe = [&](const DetectedPictureAspect& reading, size_t count) {
                Assert::IsTrue(runtime.ObserveSourceAspect(reading, actions, error));
                Assert::AreEqual(count, actions.size());
            };
            SourceAspectPublication source;
            using Class = ActivePictureClassification;
            using Origin = ActivePictureAuthorityOrigin;
            ActivePictureBounds full{0,0,1920,1080}, scope{0,138,1920,942};
            source.BeginSource(7);
            observe(source.last, 0);
            Assert::IsTrue(source.Publish(7,1,full,Class::FULL_RASTER_TRUSTED,Origin::NATIVE));
            observe(source.last, 0);
            Assert::IsTrue(runtime.PrepareManualAction("read", manual, error));
            Assert::AreEqual(16.0/9, std::stod(manual.action.arguments), 1e-12);
            Assert::IsFalse(runtime.PrepareManualAction("wide", manual, error));
            Assert::IsFalse(source.Publish(7,2,scope,Class::PROVISIONAL,Origin::NATIVE));
            Assert::IsFalse(source.Publish(7,3,scope,Class::BAR_CROP_TRUSTED,Origin::REMEMBERED_EDGE_RETURN));
            Assert::IsFalse(source.Publish(8,4,scope,Class::BAR_CROP_TRUSTED,Origin::NATIVE));
            Assert::IsTrue(source.Publish(7,5,scope,Class::BAR_CROP_TRUSTED,Origin::NATIVE));
            observe(source.last, 1);
            const auto pending = actions.front();
            Assert::AreEqual("wide", pending.action.name.c_str());
            const auto args = pending.action.arguments;
            Assert::AreEqual(1920.0/804, std::stod(args), 1e-12);
            Assert::AreEqual(16.0/9, std::stod(args.substr(args.find(' '))), 1e-12);
            observe(source.last, 0);
            observe({7,4,1.33,true}, 0);
            observe({7,6,0,false}, 0);
            ++scope.top; ++scope.bottom;
            Assert::IsFalse(source.Publish(7,6,scope,Class::BAR_CROP_TRUSTED,Origin::NATIVE));
            Assert::IsTrue(runtime.IsCurrentActionInvocation(pending));
            Assert::IsTrue(source.Publish(7,7,full,Class::FULL_RASTER_TRUSTED,Origin::NATIVE));
            observe(source.last, 1);
            Assert::AreEqual("source.aspect.changed", actions.front().action.arguments.c_str());
            Assert::IsFalse(runtime.IsCurrentActionInvocation(pending));
            observe({7,8,1920.0/804,true}, 1);
            Assert::IsFalse(runtime.IsCurrentActionInvocation(pending));
            observe({8,0,0,false}, 0);
            observe({7,9,2.39,true}, 0); // Retired queue finished late.
            Assert::IsFalse(runtime.PrepareManualAction("read", manual, error));
            observe({8,1,1.85,true}, 0);
            runtime.ResetSourceAspect();
            observe({8,1,2.35,true}, 0);
            Assert::IsTrue(snapshot == runtime.GetSnapshot());
        }

        TEST_METHOD(MeasuredVideoDelayIsNumericAndExclusiveToTheSettledEvent)
        {
            CachedConfigTestFile fixture;
            std::ofstream(fixture.path) <<
                "[general]\npersist_profile_selection: false\n"
                "[actions.delay]\non: renderer.delay_ready\nwhen: ${video_delay_ms} >= 275\n"
                "run: C:\\Windows\\System32\\cmd.exe ${video_delay_ms}\n";
            ConfigFile config; Assert::IsTrue(config.Load(fixture.path));
            std::string error; UnifiedProfileRuntime::Runtime runtime;
            Assert::IsTrue(runtime.Initialize(config, {}, error), std::wstring(error.begin(), error.end()).c_str());
            Assert::IsTrue(runtime.HasActionForEvent("renderer.delay_ready"));
            Assert::IsFalse(runtime.HasActionForEvent("renderer.ready"));
            std::vector<UnifiedProfileRuntime::ActionInvocation> actions;
            for (int ms : {99,275,299}) {
                auto values = [ms](const std::string& key, std::string& value) {
                    if (key != "video_delay_ms") return false;
                    value=std::to_string(ms); return true;
                };
                Assert::IsTrue(runtime.CollectActionInvocations("renderer.delay_ready", "measured",
                    nullptr, runtime.GetSnapshot(), actions, error, values), std::wstring(error.begin(), error.end()).c_str());
                Assert::AreEqual(size_t(ms>=275),actions.size());
                if (!actions.empty()) Assert::AreEqual(std::to_string(ms),actions.front().action.arguments);
            }
            for (auto other : {"refresh.confirmed","application.startup","renderer.ready","profile.changed"})
                Assert::IsFalse(RendererProfileConfig::IsActionVariableAvailableForEvents(
                    "video_delay_ms",{"renderer.delay_ready",other}));
            Assert::IsFalse(RendererProfileConfig::IsActionVariableAvailableForEvents(
                "previous.video_delay_ms",{"renderer.delay_ready"}));
        }

        TEST_METHOD(ProfileNamesKeepExactLabelsAndSeparateSelectionIds)
        {
            CachedConfigTestFile fixture;
            const std::string name = "#1 [4K] ; film_A / 2.35:1]";
            std::ofstream(fixture.path) <<
                "[vprenderer.motion.profile_1]\nlabel: Default\nsmooth_motion: auto\n"
                "[vprenderer.motion.profile_off]\nlabel: off\nsmooth_motion: off\n"
                "[vprenderer.scaling.movies]\nlabel: iMovie_24\n"
                "[vprenderer.scaling.TV]\n"
                "[vprenderer.standard]\nlabel: " << ConfigFile::EncodeLabel(name) << " ; old comment\n";
            ConfigFile config;
            Assert::IsTrue(config.Load(fixture.path));
            RendererProfileConfig::Model model;
            std::string error;
            Assert::IsTrue(RendererProfileConfig::Read(config, model, error));
            Assert::IsTrue(model.profiles.at("display.standard").label == name);
            Assert::IsTrue(model.profiles.at("scaling.tv").label.empty());
            const auto items = ProfileChangeOverlay::CollectAll(
                {{"motion","profile_off"},{"scaling","tv"},{"display","standard"}}, {}, &config);
            Assert::AreEqual(size_t(3), items.size());
            for (const auto& item : items)
                Assert::IsTrue(item.value == (item.group == "motion" ? "off" :
                    item.group == "scaling" ? "TV" : name));
            const auto change = ProfileChangeOverlay::CollectChanges(
                {{"scaling","tv"}}, {{"scaling","movies"}}, {}, &config);
            Assert::IsTrue(change.size() == 1 && change.front().value == "iMovie_24");
        }

        TEST_METHOD(StateOverlayUsesConfiguredLabelsAndRetainsGroupIds)
        {
            CachedConfigTestFile fixture;
            std::ofstream(fixture.path) <<
                "[state.lamp]\nlabel: Lamp\ndefault: low\n"
                "[state.lamp.low]\nlabel: Low & Warm\n"
                "[state.lamp.high]\nlabel: HIGH / 42%!\n"
                "[state.filter]\nlabel: Color Filter\ndefault: off\n"
                "[state.filter.off]\nlabel: OFF - bypass\n"
                "[state.filter.on]\nlabel: On + Cinema!\n"
                "[state.custom_mode]\ndefault: high_output\n"
                "[state.custom_mode.high_output]\n";
            ConfigFile config; Assert::IsTrue(config.Load(fixture.path));
            const std::map<std::string, std::string> current{
                {"display", "bt2020"}, {"viewport", "scope"},
                {"nls", "on:Studio NLS"}, {"state.lamp", "high"},
                {"state.filter", "on"}, {"state.custom_mode", "high_output"}};
            const auto all = ProfileChangeOverlay::CollectAll(current, "Scope 2.35", &config);
            const auto find = [](const std::vector<ProfileChangeOverlay::Item>& items, const char* group)
                -> const ProfileChangeOverlay::Item&
            {
                const auto item = std::find_if(items.begin(), items.end(),
                    [group](const auto& candidate) { return candidate.group == group; });
                Assert::IsTrue(item != items.end());
                return *item;
            };
            const auto& lamp = find(all, "state.lamp");
            Assert::AreEqual("Lamp", lamp.label.c_str());
            Assert::AreEqual("HIGH / 42%!", lamp.value.c_str());
            Assert::IsTrue(lamp.indicator == ProfileChangeOverlay::Item::Indicator::None);
            const auto& filter = find(all, "state.filter");
            Assert::AreEqual("Color Filter", filter.label.c_str());
            Assert::AreEqual("On + Cinema!", filter.value.c_str());
            const auto& fallback = find(all, "state.custom_mode");
            Assert::AreEqual("custom_mode", fallback.label.c_str());
            Assert::AreEqual("high_output", fallback.value.c_str());
            Assert::AreEqual("Rendering", find(all, "display").label.c_str());
            Assert::AreEqual("BT2020", find(all, "display").value.c_str());
            Assert::AreEqual("Screen", find(all, "viewport").label.c_str());
            Assert::AreEqual("Scope 2.35", find(all, "viewport").value.c_str());
            Assert::AreEqual("NLS", find(all, "nls").label.c_str());
            Assert::AreEqual("Studio NLS", find(all, "nls").value.c_str());
            Assert::IsTrue(find(all, "nls").indicator == ProfileChangeOverlay::Item::Indicator::On);
            const auto withoutConfig = ProfileChangeOverlay::CollectAll(current, "Scope 2.35");
            Assert::AreEqual("lamp", find(withoutConfig, "state.lamp").label.c_str());
            Assert::AreEqual("high", find(withoutConfig, "state.lamp").value.c_str());
            Assert::AreEqual("Screen", find(withoutConfig, "viewport").label.c_str());

            auto previous = current;
            previous["state.lamp"] = "low";
            previous["state.filter"] = "off";
            const auto changed = ProfileChangeOverlay::CollectChanges(previous, current, "Scope 2.35", &config);
            Assert::AreEqual(size_t(2), changed.size());
            Assert::AreEqual("Lamp", find(changed, "state.lamp").label.c_str());
            Assert::AreEqual("HIGH / 42%!", find(changed, "state.lamp").value.c_str());
            Assert::AreEqual("Color Filter", find(changed, "state.filter").label.c_str());
            Assert::AreEqual("On + Cinema!", find(changed, "state.filter").value.c_str());
            Assert::IsTrue(ProfileChangeOverlay::CollectChanges(current, current, "Scope 2.35", &config).empty());
            auto off = current;
            off["state.filter"] = "off";
            const auto offItems = ProfileChangeOverlay::CollectChanges(current, off, {}, &config);
            Assert::AreEqual(size_t(1), offItems.size());
            Assert::AreEqual("OFF - bypass", find(offItems, "state.filter").value.c_str());
            Assert::IsTrue(find(offItems, "state.filter").indicator == ProfileChangeOverlay::Item::Indicator::None);
        }

        TEST_METHOD(StateDrivenDisplayRulesResolveAllRoutesAtomically)
        {
            CachedConfigTestFile fixture;
            {
                std::ofstream file(fixture.path);
                file << "[general]\npersist_profile_selection: true\n"
                    "[state.lamp]\ndefault: low\n[state.lamp.low]\nlabel: Low\nshortcut: Ctrl+Alt+4\n"
                    "[state.lamp.high]\nlabel: High\nshortcut: Ctrl+Alt+8\n"
                    "[state.filter]\ndefault: natural\n[state.filter.natural]\nlabel: Natural\n"
                    "[state.filter.cinema]\nlabel: Cinema\n"
                    "[vprenderer.viewport.flat]\nlabel: 16x9\nscreen_aspect: 16:9\n"
                    "[vprenderer.viewport.scope]\nlabel: Scope\nscreen_aspect: 2.35:1\n"
                    "[vprenderer.viewport.bottom]\nlabel: Scope - Bottom\nscreen_aspect: 2.35:1\nvertical_alignment: bottom\n"
                    "[vprenderer.color.reference]\nsdr_target_primaries: REC709\n"
                    "[vprenderer.zoom.fill]\ncrop_narrower_content_to_fill_screen: true\n";
                for (const std::string lamp : {"low", "high"})
                for (const std::string filter : {"natural", "cinema"})
                for (const std::string screen : {"16x9", "scope"})
                {
                    const std::string base = filter == "natural" ? (lamp == "low" ? "standard" : "bright") :
                        (lamp == "low" ? "low_cinema_filter" : "cinema_filter");
                    file << "[vprenderer." << base << "_" << screen << "]\nquality: high\n"
                        << "when: ${state.lamp}==\"" << lamp << "\" && ${state.filter}==\"" << filter << "\" && ";
                    if (screen == "scope") file << "(${screen_config}==\"Scope\" || ${screen_config}==\"Scope - Bottom\")\n";
                    else file << "${screen_config}==\"16x9\"\n";
                }
                file << "[actions.observe]\non: profile.changed\nrun: C:\\Windows\\System32\\cmd.exe ${state.lamp} ${profile.display}\n"
                    "[actions.force_cinema]\non: renderer.ready\nactivate_profiles: state.filter=cinema\n";
            }
            ConfigFile config; Assert::IsTrue(config.Load(fixture.path));
            const std::string statePath = RendererProfileConfig::StatePath(config);
            struct Cleanup { std::string path; ~Cleanup() { DeleteFileA(path.c_str()); } } cleanup{statePath};
            const auto source = [](const std::string& name, std::string& value)
            { if (name != "eotf") return false; value = "pq"; return true; };
            const auto expected = [](const std::string& lamp, const std::string& filter, const std::string& screen)
            {
                const std::string base = filter == "natural" ? (lamp == "low" ? "standard" : "bright") :
                    (lamp == "low" ? "low_cinema_filter" : "cinema_filter");
                return base + (screen == "flat" ? "_16x9" : "_scope");
            };
            for (const std::string lamp : {"low", "high"})
            for (const std::string filter : {"natural", "cinema"})
            for (const std::string screen : {"flat", "scope", "bottom"})
            {
                { std::ofstream state(statePath, std::ios::trunc);
                  state << "state.lamp: " << lamp << "\nstate.filter: " << filter <<
                    "\nprofile.viewport: " << screen << "\nprofile.display: bright_scope\n"; }
                std::string error; UnifiedProfileRuntime::Runtime runtime;
                Assert::IsTrue(runtime.Initialize(config, source, error), std::wstring(error.begin(), error.end()).c_str());
                const auto before = runtime.GetSnapshot();
                Assert::AreEqual(expected(lamp,filter,screen), before->effectiveSelections.at("display").front(), L"The restored stale display must not override the matching rule");
                Assert::AreEqual(screen, before->effectiveSelections.at("viewport").front());
                Assert::AreEqual("reference", before->effectiveSelections.at("color").front().c_str());
                Assert::AreEqual("fill", before->effectiveSelections.at("zoom").front().c_str());
                std::string eotf; Assert::IsTrue(before->LookupVariable("eotf", eotf)); Assert::AreEqual("pq", eotf.c_str());
                UnifiedProfileRuntime::SelectionResult selected;
                const std::string nextLamp = lamp == "low" ? "high" : "low";
                Assert::IsTrue(runtime.SelectKey(lamp == "low" ? "Ctrl+Alt+8" : "Ctrl+Alt+4", {}, selected, error), std::wstring(error.begin(), error.end()).c_str());
                Assert::IsTrue(selected.changed && selected.rendererChanged);
                Assert::AreEqual(before->generation + 1, selected.snapshot->generation);
                Assert::AreEqual(expected(nextLamp,filter,screen), selected.snapshot->effectiveSelections.at("display").front());
                Assert::AreEqual(screen, selected.snapshot->effectiveSelections.at("viewport").front());
                Assert::AreEqual("reference", selected.snapshot->effectiveSelections.at("color").front().c_str());
                Assert::AreEqual("fill", selected.snapshot->effectiveSelections.at("zoom").front().c_str());
                Assert::IsTrue(selected.snapshot->LookupVariable("eotf", eotf)); Assert::AreEqual("pq", eotf.c_str());
                Assert::AreEqual(size_t(1), selected.actions.size());
                Assert::AreEqual("profile.changed", selected.actions.front().event.c_str());
                Assert::AreEqual(nextLamp + " " + expected(nextLamp,filter,screen), selected.actions.front().action.arguments);
                const auto generation = selected.snapshot->generation;
                const std::string nextScreen = screen == "flat" ? "scope" : "flat";
                Assert::IsTrue(runtime.SelectProfile("viewport", nextScreen, true, source, selected, error), std::wstring(error.begin(), error.end()).c_str());
                Assert::IsTrue(selected.changed && selected.rendererChanged);
                Assert::AreEqual(generation + 1, selected.snapshot->generation);
                Assert::AreEqual(expected(nextLamp,filter,nextScreen), selected.snapshot->effectiveSelections.at("display").front());
                Assert::AreEqual(size_t(1), selected.actions.size());
                if (filter == "natural")
                {
                    UnifiedProfileRuntime::ActionInvocation invocation;
                    Assert::IsTrue(runtime.PrepareManualAction("force_cinema", invocation, error));
                    const auto beforeActionGeneration = selected.snapshot->generation;
                    Assert::IsTrue(runtime.ActivateProfiles(invocation, {}, selected, error), std::wstring(error.begin(), error.end()).c_str());
                    Assert::IsTrue(selected.changed && selected.rendererChanged);
                    Assert::AreEqual(beforeActionGeneration + 1, selected.snapshot->generation);
                    Assert::AreEqual("cinema", selected.snapshot->effectiveSelections.at("state.filter").front().c_str());
                    Assert::AreEqual(expected(nextLamp,"cinema",nextScreen), selected.snapshot->effectiveSelections.at("display").front());
                    Assert::AreEqual("fill", selected.snapshot->effectiveSelections.at("zoom").front().c_str());
                    Assert::IsTrue(selected.snapshot->LookupVariable("eotf", eotf)); Assert::AreEqual("pq", eotf.c_str());
                }
            }
        }

        TEST_METHOD(StateDisplayRuleWithoutMatchKeepsRememberedFallback)
        {
            CachedConfigTestFile fixture;
            std::ofstream(fixture.path) <<
                "[general]\npersist_profile_selection: true\n"
                "[state.lamp]\ndefault: low\n[state.lamp.low]\nlabel: Low\n"
                "[state.lamp.high]\nlabel: High\n"
                "[vprenderer.base]\nquality: high\nwhen: ${state.lamp}==\"high\"\n"
                "[vprenderer.other]\nquality: fast\n";
            ConfigFile config; Assert::IsTrue(config.Load(fixture.path));
            const std::string statePath = RendererProfileConfig::StatePath(config);
            struct Cleanup { std::string path; ~Cleanup() { DeleteFileA(path.c_str()); } } cleanup{statePath};
            std::ofstream(statePath) << "state.lamp: low\nprofile.display: other\n";
            std::string error; UnifiedProfileRuntime::Runtime runtime;
            Assert::IsTrue(runtime.Initialize(config, {}, error), std::wstring(error.begin(), error.end()).c_str());
            Assert::AreEqual("other", runtime.GetSnapshot()->effectiveSelections.at("display").front().c_str());
            UnifiedProfileRuntime::SelectionResult selected;
            Assert::IsTrue(runtime.SelectProfile("state.lamp", "high", true, {}, selected, error), std::wstring(error.begin(), error.end()).c_str());
            Assert::AreEqual("base", selected.snapshot->effectiveSelections.at("display").front().c_str());
            Assert::IsTrue(runtime.SelectProfile("state.lamp", "low", true, {}, selected, error), std::wstring(error.begin(), error.end()).c_str());
            Assert::AreEqual("other", selected.snapshot->effectiveSelections.at("display").front().c_str());
        }

        TEST_METHOD(StateRulesMigrateStaleActionHoldAndPreserveLegacyManualChoices)
        {
            CachedConfigTestFile fixture;
            const auto writeConfig = [&](bool routes)
            {
                std::ofstream file(fixture.path, std::ios::trunc);
                file << "[general]\npersist_profile_selection: false\n"
                    "[state.lamp]\ndefault: low\n[state.lamp.low]\nlabel: Low\n"
                    "[state.lamp.high]\nlabel: High\n"
                    "[state.aux]\ndefault: off\n[state.aux.off]\nlabel: Off\n[state.aux.on]\nlabel: On\n"
                    "[vprenderer.old]\nquality: fast\n";
                if (routes) file << "when: ${state.lamp}==\"low\"\n";
                file << "[vprenderer.routed]\nquality: high\n";
                if (routes) file << "when: ${state.lamp}==\"high\"\n";
                file << "[actions.old_hold]\non: renderer.ready\nactivate_profiles: display=old\n";
            };
            writeConfig(false);
            ConfigFile oldConfig; Assert::IsTrue(oldConfig.Load(fixture.path));
            std::string error; UnifiedProfileRuntime::Runtime runtime;
            Assert::IsTrue(runtime.Initialize(oldConfig, {}, error), std::wstring(error.begin(), error.end()).c_str());
            UnifiedProfileRuntime::SelectionResult selected;
            Assert::IsTrue(runtime.SelectProfile("display", "routed", true, {}, selected, error));
            Assert::IsTrue(runtime.SelectProfile("state.lamp", "high", true, {}, selected, error));
            Assert::AreEqual("routed", selected.snapshot->effectiveSelections.at("display").front().c_str(), L"No-rule configurations must retain explicit manual Rendering selections");
            UnifiedProfileRuntime::ActionInvocation oldHold;
            Assert::IsTrue(runtime.PrepareManualAction("old_hold", oldHold, error));
            Assert::IsTrue(runtime.ActivateProfiles(oldHold, {}, selected, error));
            Assert::AreEqual("old", selected.snapshot->effectiveSelections.at("display").front().c_str());
            writeConfig(true);
            ConfigFile migrated; Assert::IsTrue(migrated.Load(fixture.path, ConfigFile::ReadPolicy::Fresh));
            UnifiedProfileRuntime::RefreshResult reload;
            Assert::IsTrue(runtime.Reload(migrated, {}, reload, error), std::wstring(error.begin(), error.end()).c_str());
            Assert::AreEqual("high", reload.snapshot->effectiveSelections.at("state.lamp").front().c_str());
            Assert::AreEqual("routed", reload.snapshot->effectiveSelections.at("display").front().c_str(), L"A stale native-action Rendering hold must not suppress the migrated rule");
            Assert::IsTrue(runtime.SelectProfile("state.lamp", "low", true, {}, selected, error));
            Assert::IsTrue(runtime.SelectProfile("display", "old", true, {}, selected, error));
            Assert::IsTrue(runtime.SelectProfile("state.aux", "on", true, {}, selected, error));
            Assert::AreEqual("old", selected.snapshot->effectiveSelections.at("display").front().c_str(), L"An unrelated state change must preserve a manual Rendering choice");
            Assert::IsTrue(runtime.SelectProfile("state.lamp", "high", true, {}, selected, error), std::wstring(error.begin(), error.end()).c_str());
            Assert::AreEqual("routed", selected.snapshot->effectiveSelections.at("display").front().c_str(), L"A changed rule input must re-evaluate the Rendering route");
        }

        TEST_METHOD(SourceOnlyDisplayRuleKeepsManualSessionOverride)
        {
            CachedConfigTestFile fixture;
            std::ofstream(fixture.path) << "[general]\npersist_profile_selection: false\n"
                "[vprenderer.sdr]\nquality: fast\n"
                "[vprenderer.hdr]\nquality: high\nwhen: ${eotf}==\"pq\"\n";
            ConfigFile config; Assert::IsTrue(config.Load(fixture.path));
            const auto source = [](const char* eotf) { return [eotf](const std::string& name, std::string& value)
            { if (name != "eotf") return false; value = eotf; return true; }; };
            std::string error; UnifiedProfileRuntime::Runtime runtime;
            Assert::IsTrue(runtime.Initialize(config, source("sdr"), error), std::wstring(error.begin(), error.end()).c_str());
            UnifiedProfileRuntime::SelectionResult selected;
            Assert::IsTrue(runtime.SelectProfile("display", "sdr", true, source("sdr"), selected, error));
            UnifiedProfileRuntime::RefreshResult refresh;
            Assert::IsTrue(runtime.Refresh(source("pq"), refresh, error), std::wstring(error.begin(), error.end()).c_str());
            Assert::AreEqual("sdr", refresh.snapshot->effectiveSelections.at("display").front().c_str());
        }

        TEST_METHOD(UserStatePersistenceOverridesLegacyPreferencePerGroup)
        {
            CachedConfigTestFile fixture;
            std::ofstream(fixture.path) <<
                "[general]\npersist_profile_selection: false\n"
                "[profile_persistence]\nstate.lamp: true\nviewport: false\n"
                "[state.lamp]\nlabel: Lamp\ndefault: low\n"
                "[state.lamp.low]\nlabel: Low\nshortcut: F7\n"
                "[state.lamp.high]\nlabel: High\nshortcut: F8\n"
                "[vprenderer.viewport.scope]\nscreen_aspect: 2.35:1\n"
                "[vprenderer.viewport.flat]\nscreen_aspect: 16:9\n";
            ConfigFile config; Assert::IsTrue(config.Load(fixture.path));
            const std::string statePath = RendererProfileConfig::StatePath(config);
            DeleteFileA(statePath.c_str());
            struct Cleanup { std::string path; ~Cleanup() { DeleteFileA(path.c_str()); } } cleanup{statePath};
            std::ofstream(statePath) << "# keep recovery data\nrecovery.example: preserved\n"
                "state.lamp: high\nprofile.viewport: flat\n";
            std::string error;
            UnifiedProfileRuntime::Runtime runtime;
            Assert::IsTrue(runtime.Initialize(config, {}, error), std::wstring(error.begin(), error.end()).c_str());
            auto initial = runtime.GetSnapshot();
            Assert::AreEqual("high", initial->effectiveSelections.at("state.lamp").front().c_str());
            Assert::AreEqual("scope", initial->effectiveSelections.at("viewport").front().c_str());
            UnifiedProfileRuntime::SelectionResult selected;
            Assert::IsTrue(runtime.SelectKey("F7", {}, selected, error), std::wstring(error.begin(), error.end()).c_str());
            Assert::IsTrue(selected.changed);
            Assert::AreEqual("low", selected.snapshot->effectiveSelections.at("state.lamp").front().c_str());
            std::ifstream savedFile(statePath);
            const std::string saved((std::istreambuf_iterator<char>(savedFile)), std::istreambuf_iterator<char>());
            Assert::IsTrue(saved.find("state.lamp: low") != std::string::npos);
            Assert::IsTrue(saved.find("recovery.example: preserved") != std::string::npos);
            UnifiedProfileRuntime::Runtime restarted;
            Assert::IsTrue(restarted.Initialize(config, {}, error), std::wstring(error.begin(), error.end()).c_str());
            Assert::AreEqual("low", restarted.GetSnapshot()->effectiveSelections.at("state.lamp").front().c_str());
        }

        TEST_METHOD(DisplayActionPreservesCommittedSourceUntilGenuineRefresh)
        {
            CachedConfigTestFile fixture;
            std::ofstream(fixture.path) <<
                "[general]\npersist_profile_selection: false\n"
                "[vprenderer.base]\nquality: high\n[vprenderer.cinema]\nquality: fast\n"
                "[vprenderer.viewport.flat]\nscreen_aspect: 16:9\n"
                "[vprenderer.viewport.scope]\nwhen: $eotf==\"pq\"\nscreen_aspect: 2.35:1\n"
                "[vprenderer.color.base]\nsdr_target_primaries: REC709\n"
                "[vprenderer.color.hdr]\nwhen: $eotf==\"pq\"\nsdr_target_primaries: BT2020\n"
                "[vprenderer.zoom.base]\ncrop_narrower_content_to_fill_screen: false\n"
                "[vprenderer.zoom.hdr]\nwhen: $eotf==\"pq\"\ncrop_narrower_content_to_fill_screen: true\n"
                "[actions.cinema]\non: renderer.ready\nactivate_profiles: display=cinema\n";
            ConfigFile config; Assert::IsTrue(config.Load(fixture.path));
            const auto makeSource = [](const char* eotf)
            {
                return [eotf](const std::string& name, std::string& value)
                { if (name != "eotf") return false; value = eotf; return true; };
            };
            for (const bool stale : {false, true})
            {
                std::string error; UnifiedProfileRuntime::Runtime runtime;
                Assert::IsTrue(runtime.Initialize(config, makeSource("pq"), error), std::wstring(error.begin(), error.end()).c_str());
                const auto before = runtime.GetSnapshot();
                Assert::AreEqual("scope", before->effectiveSelections.at("viewport").front().c_str());
                Assert::AreEqual("hdr", before->effectiveSelections.at("color").front().c_str());
                Assert::AreEqual("hdr", before->effectiveSelections.at("zoom").front().c_str());
                UnifiedProfileRuntime::ActionInvocation invocation;
                Assert::IsTrue(runtime.PrepareManualAction("cinema", invocation, error));
                UnifiedProfileRuntime::SelectionResult result;
                DisplayRuleExpression::ValueLookup pendingSource;
                if (stale) pendingSource = makeSource("sdr");
                Assert::IsTrue(runtime.ActivateProfiles(invocation, pendingSource, result, error), std::wstring(error.begin(), error.end()).c_str());
                Assert::IsTrue(result.changed);
                Assert::AreEqual("cinema", result.snapshot->effectiveSelections.at("display").front().c_str());
                for (const char* group : {"viewport", "color", "zoom"})
                    Assert::AreEqual(before->effectiveSelections.at(group).front(), result.snapshot->effectiveSelections.at(group).front());
                std::string eotf;
                Assert::IsTrue(result.snapshot->LookupVariable("eotf", eotf));
                Assert::AreEqual("pq", eotf.c_str());
                UnifiedProfileRuntime::RefreshResult refresh;
                Assert::IsTrue(runtime.Refresh(makeSource("sdr"), refresh, error), std::wstring(error.begin(), error.end()).c_str());
                Assert::IsTrue(refresh.changed);
                Assert::AreEqual("flat", refresh.snapshot->effectiveSelections.at("viewport").front().c_str());
                Assert::AreEqual("cinema", refresh.snapshot->effectiveSelections.at("display").front().c_str());
            }
        }

        TEST_METHOD(StateOnlyAutoValueAndMissingSourcePreserveBuiltInProfiles)
        {
            CachedConfigTestFile minimal;
            std::ofstream(minimal.path) << "[general]\npersist_profile_selection: false\n"
                "[state.mode]\ndefault: auto\n[state.mode.auto]\nlabel: Auto\n"
                "[state.mode.manual]\nlabel: Manual\nshortcut: F9\n";
            ConfigFile config; Assert::IsTrue(config.Load(minimal.path));
            std::string error; UnifiedProfileRuntime::Runtime stateOnly;
            Assert::IsTrue(stateOnly.Initialize(config, {}, error), std::wstring(error.begin(), error.end()).c_str());
            Assert::AreEqual("auto", stateOnly.GetSnapshot()->effectiveSelections.at("state.mode").front().c_str());
            UnifiedProfileRuntime::SelectionResult selected;
            Assert::IsTrue(stateOnly.SelectKey("F9", {}, selected, error), std::wstring(error.begin(), error.end()).c_str());
            Assert::AreEqual("manual", selected.snapshot->effectiveSelections.at("state.mode").front().c_str());
            Assert::IsTrue(stateOnly.SelectProfile("state.mode", "auto", true, {}, selected, error));
            Assert::AreEqual("auto", selected.snapshot->effectiveSelections.at("state.mode").front().c_str());

            CachedConfigTestFile withRenderer;
            std::ofstream(withRenderer.path) << "[general]\npersist_profile_selection: false\n"
                "[state.mode]\ndefault: auto\n[state.mode.auto]\nlabel: Auto\n[state.mode.manual]\nlabel: Manual\n"
                "[vprenderer.viewport.flat]\nscreen_aspect: 16:9\n"
                "[vprenderer.viewport.scope]\nwhen: $eotf==\"pq\"\nscreen_aspect: 2.35:1\n";
            Assert::IsTrue(config.Load(withRenderer.path));
            const auto source = [](const std::string& name, std::string& value)
            { if (name != "eotf") return false; value = "pq"; return true; };
            UnifiedProfileRuntime::Runtime runtime;
            Assert::IsTrue(runtime.Initialize(config, source, error), std::wstring(error.begin(), error.end()).c_str());
            Assert::AreEqual("scope", runtime.GetSnapshot()->viewport.profile.c_str());
            Assert::IsTrue(runtime.SelectProfile("state.mode", "manual", true, {}, selected, error), std::wstring(error.begin(), error.end()).c_str());
            Assert::IsTrue(selected.changed);
            Assert::IsFalse(selected.rendererChanged);
            Assert::AreEqual("scope", selected.snapshot->viewport.profile.c_str());
            std::string eotf;
            Assert::IsTrue(selected.snapshot->LookupVariable("eotf", eotf));
            Assert::AreEqual("pq", eotf.c_str());
        }

        TEST_METHOD(RoutingActionsFollowStatesAndBothScreensInEitherOrder)
        {
            CachedConfigTestFile fixture;
            std::ofstream(fixture.path) <<
                "[general]\npersist_profile_selection: false\n"
                "[state.lamp_level]\ndefault: high\n[state.lamp_level.low]\nlabel: Low\n[state.lamp_level.high]\nlabel: High\nshortcut: F3\n"
                "[state.filter]\ndefault: off\n[state.filter.off]\nlabel: Off\n[state.filter.on]\nlabel: On\n"
                "[vprenderer.base]\nquality: high\n"
                "[vprenderer.low_cinema_filter_scope]\nquality: high\n"
                "[vprenderer.low_cinema_filter_16x9]\nquality: fast\n"
                "[vprenderer.viewport.flat]\nlabel: 16x9\nscreen_aspect: 16:9\n"
                "[vprenderer.viewport.scope]\nlabel: Scope\nscreen_aspect: 2.35:1\n"
                "[vprenderer.color.reference]\nsdr_target_primaries: REC709\n"
                "[vprenderer.zoom.fill]\ncrop_narrower_content_to_fill_screen: true\n"
                "[actions.scope_route]\non: profile.changed\n"
                "when: ${state.lamp_level}==\"LoW\" && ${state.filter}==\"ON\" && ${screen_config}==\"sCoPe\"\n"
                "activate_profiles: display=low_cinema_filter_scope\n"
                "[actions.flat_route]\non: profile.changed\n"
                "when: ${state.lamp_level}==\"LoW\" && ${state.filter}==\"ON\" && ${screen_config}==\"16x9\"\n"
                "activate_profiles: display=low_cinema_filter_16x9\n";
            ConfigFile config; Assert::IsTrue(config.Load(fixture.path));
            for (const bool stateFirst : {false, true})
            {
                std::string error; UnifiedProfileRuntime::Runtime runtime;
                Assert::IsTrue(runtime.Initialize(config, {}, error), std::wstring(error.begin(), error.end()).c_str());
                UnifiedProfileRuntime::SelectionResult result;
                const auto choose = [&](const char* group, const char* value)
                {
                    Assert::IsTrue(runtime.SelectProfile(group, value, true, {}, result, error), std::wstring(error.begin(), error.end()).c_str());
                };
                if (stateFirst)
                {
                    choose("state.lamp_level", "low"); Assert::IsTrue(result.actions.empty());
                    choose("state.filter", "on");
                    Assert::AreEqual(size_t(1), result.actions.size());
                    Assert::AreEqual("flat_route", result.actions.front().action.name.c_str());
                    auto initialRoute = result.actions.front();
                    Assert::IsTrue(runtime.ActivateProfiles(initialRoute, {}, result, error), std::wstring(error.begin(), error.end()).c_str());
                    Assert::IsTrue(result.changed);
                    Assert::AreEqual("low_cinema_filter_16x9", result.snapshot->effectiveSelections.at("display").front().c_str());
                    choose("viewport", "scope");
                }
                else
                {
                    choose("viewport", "scope"); Assert::IsTrue(result.actions.empty());
                    choose("state.filter", "on"); Assert::IsTrue(result.actions.empty());
                    choose("state.lamp_level", "low");
                }
                Assert::AreEqual(size_t(1), result.actions.size());
                Assert::AreEqual("scope_route", result.actions.front().action.name.c_str());
                auto route = result.actions.front();
                Assert::IsTrue(runtime.ActivateProfiles(route, {}, result, error), std::wstring(error.begin(), error.end()).c_str());
                Assert::IsTrue(result.changed);
                Assert::AreEqual("low_cinema_filter_scope", result.snapshot->effectiveSelections.at("display").front().c_str());
                Assert::AreEqual("reference", result.snapshot->effectiveSelections.at("color").front().c_str());
                Assert::AreEqual("fill", result.snapshot->effectiveSelections.at("zoom").front().c_str());
                Assert::IsTrue(result.actions.empty(), L"The causal action must not enqueue itself");
                Assert::IsTrue(runtime.PrepareManualAction("scope_route", route, error));
                Assert::IsTrue(runtime.ActivateProfiles(route, {}, result, error), std::wstring(error.begin(), error.end()).c_str());
                Assert::IsFalse(result.changed);
                Assert::IsTrue(result.actions.empty());
                choose("viewport", "flat");
                Assert::AreEqual(size_t(1), result.actions.size());
                Assert::AreEqual("flat_route", result.actions.front().action.name.c_str());
                route = result.actions.front();
                Assert::IsTrue(runtime.ActivateProfiles(route, {}, result, error), std::wstring(error.begin(), error.end()).c_str());
                Assert::IsTrue(result.changed);
                Assert::AreEqual("low_cinema_filter_16x9", result.snapshot->effectiveSelections.at("display").front().c_str());
                Assert::AreEqual("reference", result.snapshot->effectiveSelections.at("color").front().c_str());
                Assert::AreEqual("fill", result.snapshot->effectiveSelections.at("zoom").front().c_str());
                choose("state.filter", "off");
                Assert::IsTrue(result.actions.empty());
                choose("viewport", "scope");
                Assert::IsTrue(result.actions.empty());
                Assert::IsTrue(runtime.SelectKey("F3", {}, result, error), std::wstring(error.begin(), error.end()).c_str());
                Assert::AreEqual("high", result.snapshot->effectiveSelections.at("state.lamp_level").front().c_str());
                Assert::IsTrue(result.actions.empty());
            }
        }

        TEST_METHOD(NativeActionCyclesStopWithoutSuppressingFirstTransitions)
        {
            CachedConfigTestFile fixture;
            std::ofstream(fixture.path) <<
                "[general]\npersist_profile_selection: false\n"
                "[state.a]\ndefault: low\n[state.a.low]\nlabel: Low\n[state.a.high]\nlabel: High\n"
                "[state.b]\ndefault: low\n[state.b.low]\nlabel: Low\n[state.b.high]\nlabel: High\n"
                "[actions.a_high]\non: state.a.changed\nwhen: ${state.a}==\"high\"\nactivate_profiles: state.b=high\n"
                "[actions.b_high]\non: state.b.changed\nwhen: ${state.b}==\"high\"\nactivate_profiles: state.a=low\n"
                "[actions.a_low]\non: state.a.changed\nwhen: ${state.a}==\"low\"\nactivate_profiles: state.b=low\n"
                "[actions.b_low]\non: state.b.changed\nwhen: ${state.b}==\"low\"\nactivate_profiles: state.a=high\n";
            ConfigFile config; Assert::IsTrue(config.Load(fixture.path));
            std::string error; UnifiedProfileRuntime::Runtime runtime;
            Assert::IsTrue(runtime.Initialize(config, {}, error), std::wstring(error.begin(), error.end()).c_str());
            UnifiedProfileRuntime::SelectionResult selected;
            Assert::IsTrue(runtime.SelectProfile("state.a", "high", true, {}, selected, error), std::wstring(error.begin(), error.end()).c_str());
            auto pending = selected.actions;
            unsigned changes = 0;
            for (unsigned step = 0; !pending.empty() && step < 10; ++step)
            {
                Assert::AreEqual(size_t(1), pending.size());
                const auto action = pending.front();
                Assert::IsTrue(runtime.ActivateProfiles(action, {}, selected, error), std::wstring(error.begin(), error.end()).c_str());
                if (selected.changed) ++changes;
                pending = selected.actions;
            }
            Assert::IsTrue(pending.empty(), L"A cyclic chain kept scheduling native profile actions");
            Assert::AreEqual(4u, changes, L"Cycle prevention must preserve the initial distinct transitions");
            Assert::AreEqual("high", runtime.GetSnapshot()->effectiveSelections.at("state.a").front().c_str());
            Assert::AreEqual("low", runtime.GetSnapshot()->effectiveSelections.at("state.b").front().c_str());
        }

        TEST_METHOD(NativeProfileActionsSwitchBothScreenCasesAndDiscardStaleWork)
        {
            CachedConfigTestFile fixture;
            std::ofstream(fixture.path) <<
                "[general]\npersist_profile_selection: false\n"
                "[vprenderer.viewport.scope]\nscreen_aspect: 2.35:1\n"
                "[vprenderer.viewport.flat]\nscreen_aspect: 16:9\n"
                "[actions.flat]\non: renderer.ready\nactivate_profiles: viewport=flat\n"
                "[actions.scope]\non: renderer.ready\nactivate_profiles: viewport=scope\n"
                "[actions.legacy]\non: renderer.ready\nrun: C:\\Windows\\System32\\cmd.exe /c exit 0\n";
            ConfigFile config; Assert::IsTrue(config.Load(fixture.path));
            std::string error; UnifiedProfileRuntime::Runtime runtime;
            Assert::IsTrue(runtime.Initialize(config, {}, error), std::wstring(error.begin(), error.end()).c_str());
            UnifiedProfileRuntime::ActionInvocation stale, flat, scope;
            Assert::IsTrue(runtime.PrepareManualAction("flat", stale, error));
            Assert::IsTrue(runtime.PrepareManualAction("flat", flat, error));
            UnifiedProfileRuntime::SelectionResult selected;
            Assert::IsTrue(runtime.ActivateProfiles(flat, {}, selected, error), std::wstring(error.begin(), error.end()).c_str());
            Assert::IsTrue(selected.changed);
            Assert::AreEqual("flat", selected.snapshot->viewport.profile.c_str());
            Assert::AreEqual(16.0 / 9.0, selected.snapshot->viewport.screenAspect.value, 0.00001);
            Assert::IsTrue(runtime.PrepareManualAction("scope", scope, error));
            Assert::IsTrue(runtime.ActivateProfiles(scope, {}, selected, error), std::wstring(error.begin(), error.end()).c_str());
            Assert::IsTrue(selected.changed);
            Assert::AreEqual("scope", selected.snapshot->viewport.profile.c_str());
            Assert::AreEqual(2.35, selected.snapshot->viewport.screenAspect.value, 0.00001);
            Assert::IsTrue(runtime.ActivateProfiles(stale, {}, selected, error), std::wstring(error.begin(), error.end()).c_str());
            Assert::IsFalse(selected.changed);
            Assert::AreEqual("scope", runtime.GetSnapshot()->viewport.profile.c_str());
            std::vector<UnifiedProfileRuntime::ActionInvocation> ready;
            Assert::IsTrue(runtime.CollectActionInvocations("renderer.ready", "renderer_ready", nullptr, runtime.GetSnapshot(), ready, error));
            const auto command = std::find_if(ready.begin(), ready.end(), [](const auto& a) { return a.action.name == "legacy"; });
            Assert::IsTrue(command != ready.end());
            Assert::AreEqual("/c exit 0", command->action.arguments.c_str());
            Assert::IsTrue(command->action.profileActivations.empty());
        }

        TEST_METHOD(StartupProfileActionUsesRestoredStateAndCommitsAtomicallyOnce)
        {
            CachedConfigTestFile fixture;
            std::ofstream(fixture.path) <<
                "[general]\npersist_profile_selection: true\n"
                "[state.lamp]\ndefault: low\n[state.lamp.low]\nlabel: Low\n"
                "[state.lamp.high]\nlabel: High\n"
                "[vprenderer.viewport.scope]\nscreen_aspect: 2.35:1\n"
                "[vprenderer.viewport.flat]\nscreen_aspect: 16:9\n"
                "[actions.restore_scene]\nevaluate_at_startup: true\n"
                "when: ${state.lamp}==\"high\" && ${profile.viewport}==\"scope\"\n"
                "activate_profiles: state.lamp=low, viewport=flat\n"
                "[actions.not_startup]\non: renderer.ready\n"
                "run: C:\\Windows\\System32\\cmd.exe /c exit 0\n";
            ConfigFile config; Assert::IsTrue(config.Load(fixture.path));
            const std::string statePath = RendererProfileConfig::StatePath(config);
            struct Cleanup { std::string path; ~Cleanup() { DeleteFileA(path.c_str()); } } cleanup{statePath};
            std::ofstream(statePath) << "state.lamp: high\n";
            std::string error; UnifiedProfileRuntime::Runtime runtime;
            Assert::IsTrue(runtime.Initialize(config, {}, error), std::wstring(error.begin(), error.end()).c_str());
            std::vector<UnifiedProfileRuntime::ActionInvocation> startup;
            Assert::IsTrue(runtime.CollectStartupActionInvocations(startup, error), std::wstring(error.begin(), error.end()).c_str());
            Assert::AreEqual(size_t(1), startup.size());
            Assert::AreEqual("restore_scene", startup.front().action.name.c_str());
            Assert::AreEqual("application.startup", startup.front().event.c_str());
            const auto invocation = startup.front();
            UnifiedProfileRuntime::SelectionResult selected;
            Assert::IsTrue(runtime.ActivateProfiles(invocation, {}, selected, error), std::wstring(error.begin(), error.end()).c_str());
            Assert::IsTrue(selected.changed);
            Assert::AreEqual("low", selected.snapshot->effectiveSelections.at("state.lamp").front().c_str());
            Assert::AreEqual("flat", selected.snapshot->effectiveSelections.at("viewport").front().c_str());
            Assert::IsTrue(runtime.ActivateProfiles(invocation, {}, selected, error), std::wstring(error.begin(), error.end()).c_str());
            Assert::IsFalse(selected.changed);
            Assert::IsTrue(selected.actions.empty());
            startup.clear();
            Assert::IsTrue(runtime.CollectStartupActionInvocations(startup, error));
            Assert::IsTrue(startup.empty());
        }

        TEST_METHOD(UserStateEventsExposeAllCurrentGroupsAndPreviousValue)
        {
            CachedConfigTestFile fixture;
            std::ofstream(fixture.path) <<
                "[general]\npersist_profile_selection: false\n"
                "[state.lamp]\ndefault: low\n[state.lamp.low]\nlabel: Low\n"
                "[state.lamp.high]\nlabel: High\nshortcut: F8\n"
                "[state.mode]\ndefault: movie\n[state.mode.movie]\nlabel: Movie\n"
                "[vprenderer.viewport.scope]\nscreen_aspect: 2.35:1\n"
                "[actions.specific]\non: state.lamp.changed\n"
                "when: ${state.lamp}==\"high\" && ${state.mode}==\"movie\" && ${profile.viewport}==\"scope\" && ${previous.state.lamp}==\"low\"\n"
                "run: C:\\Windows\\System32\\cmd.exe ${state.lamp} ${state.mode} ${profile.viewport}\n"
                "[actions.any]\non: profile.changed\nwhen: ${state.lamp}==\"high\"\n"
                "run: C:\\Windows\\System32\\cmd.exe /c exit 0\n"
                "[actions.refresh]\non: refresh.applied\nwhen: ${state.mode}==\"movie\" && ${profile.viewport}==\"scope\"\n"
                "run: C:\\Windows\\System32\\cmd.exe ${profile.viewport} ${actual_refresh}\n"
                "[actions.ready]\non: renderer.ready\nwhen: ${state.lamp}==\"high\" && ${state.mode}==\"movie\"\n"
                "run: C:\\Windows\\System32\\cmd.exe ${state.mode}\n";
            ConfigFile config; Assert::IsTrue(config.Load(fixture.path));
            std::string error; UnifiedProfileRuntime::Runtime runtime;
            Assert::IsTrue(runtime.Initialize(config, {}, error), std::wstring(error.begin(), error.end()).c_str());
            UnifiedProfileRuntime::SelectionResult selected;
            Assert::IsTrue(runtime.SelectKey("F8", {}, selected, error), std::wstring(error.begin(), error.end()).c_str());
            const auto specific = std::find_if(selected.actions.begin(), selected.actions.end(), [](const auto& action) { return action.action.name == "specific"; });
            Assert::IsTrue(specific != selected.actions.end());
            Assert::AreEqual("state.lamp.changed", specific->event.c_str());
            Assert::AreEqual("high movie scope", specific->action.arguments.c_str());
            Assert::IsTrue(std::any_of(selected.actions.begin(), selected.actions.end(), [](const auto& action) { return action.action.name == "any" && action.event == "profile.changed"; }));
            std::vector<UnifiedProfileRuntime::ActionInvocation> ready;
            Assert::IsTrue(runtime.CollectActionInvocations("renderer.ready", "renderer_ready", nullptr, selected.snapshot, ready, error), std::wstring(error.begin(), error.end()).c_str());
            Assert::AreEqual(size_t(1), ready.size());
            Assert::AreEqual("movie", ready.front().action.arguments.c_str());
            std::vector<UnifiedProfileRuntime::ActionInvocation> refresh;
            auto values = [](const std::string& name, std::string& value) { if (name != "actual_refresh") return false; value = "59.94"; return true; };
            Assert::IsTrue(runtime.CollectActionInvocations("refresh.applied", "refresh", nullptr, selected.snapshot, refresh, error, values), std::wstring(error.begin(), error.end()).c_str());
            Assert::AreEqual(size_t(1), refresh.size());
            Assert::AreEqual("scope 59.94", refresh.front().action.arguments.c_str());
            Assert::IsTrue(runtime.SelectKey("F8", {}, selected, error));
            Assert::IsFalse(selected.changed);
            Assert::IsTrue(selected.actions.empty());
        }

        TEST_METHOD(PlacementConfigContractRetainsUnknownDetectorKeysAndOrder)
        {
            CachedConfigTestFile file; std::string contract;
            for (const std::string trim : {"", "picture_alignment_mode: auto\nscreen_edge_padding: -30\n"}) {
                std::ofstream(file.path) << "[general]\npersist_profile_selection: false\n[ar.test]\nfuture_detector_key: 10\n"
                    "[vprenderer.viewport.scope]\nscreen_aspect: 2.35:1\n" << trim;
                ConfigFile config; Assert::IsTrue(config.Load(file.path));
                auto next=PicturePlacementConfigurationContract(config);
                if (contract.empty()) contract=next; else Assert::AreEqual(contract,next);
            }
            std::ofstream(file.path) << "[general]\npersist_profile_selection: false\n[ar.test]\nfuture_detector_key: 11\n"
                "[vprenderer.viewport.scope]\nscreen_aspect: 2.35:1\npicture_alignment_mode: auto\n";
            ConfigFile changed; Assert::IsTrue(changed.Load(file.path));
            Assert::IsTrue(contract!=PicturePlacementConfigurationContract(changed));
            CachedConfigTestFile splitFile, joinedFile;
            std::ofstream(splitFile.path) << "[s]\na: b\n[x]\ny: z\n";
            ConfigFile split; Assert::IsTrue(split.Load(splitFile.path));
            std::ofstream(joinedFile.path) << "[s]\na: b\nx: y\n[z]\n";
            ConfigFile joined; Assert::IsTrue(joined.Load(joinedFile.path));
            Assert::IsTrue(PicturePlacementConfigurationContract(split)!=PicturePlacementConfigurationContract(joined));
        }

        TEST_METHOD(AutoPictureAlignmentConfigurationDefaultsInheritanceAndValidation)
        {
            CachedConfigTestFile file;
            for (const bool screenEdge : {false, true}) {
                std::ofstream(file.path) << "[general]\npersist_profile_selection: false\n"
                    "[vprenderer.viewport.scope]\nscreen_aspect: 47:20\nvertical_alignment: bottom\n" <<
                    (screenEdge ? "picture_alignment_mode: auto\nscreen_edge_padding: -24\n" : "screen_edge_padding: 280\n");
                ConfigFile config; Assert::IsTrue(config.Load(file.path)); std::string error;
                Assert::IsTrue(MainConfigSchema::Validate(config,error));
                UnifiedProfileRuntime::Runtime runtime; Assert::IsTrue(runtime.Initialize(config,{},error));
                auto snapshot=runtime.GetSnapshot(); Assert::IsTrue(snapshot!=nullptr);
                Assert::AreEqual(screenEdge,snapshot->viewport.autoPictureAlignment);
                Assert::AreEqual(screenEdge ? -24 : 280,snapshot->viewport.screenEdgePadding);
            }
            {
                std::ofstream(file.path) << "[general]\npersist_profile_selection: false\n"
                    "[vprenderer.viewport.baseline_scope]\nscreen_aspect: 2.35:1\npicture_alignment_mode: auto\nscreen_edge_padding: -19\n"
                    "[vprenderer.viewport.inherited]\nvertical_alignment: top\n";
                ConfigFile config; Assert::IsTrue(config.Load(file.path)); std::string error;
                UnifiedProfileRuntime::Runtime runtime; Assert::IsTrue(runtime.Initialize(config,{},error));
                UnifiedProfileRuntime::SelectionResult selected;
                Assert::IsTrue(runtime.SelectProfile("viewport","inherited",true,{},selected,error));
                Assert::IsTrue(selected.snapshot->viewport.autoPictureAlignment);
                Assert::AreEqual(-19,selected.snapshot->viewport.screenEdgePadding);
            }
            for (const std::string setting : {"picture_alignment_mode: bad", "screen_edge_padding: 100001", "screen_edge_padding: -100001", "screen_edge_padding: 1.5"}) {
                std::ofstream(file.path) << "[vprenderer.viewport.scope]\n" << setting << "\n";
                ConfigFile config; Assert::IsTrue(config.Load(file.path)); std::string error;
                UnifiedProfileRuntime::Runtime runtime;
                Assert::IsFalse(runtime.Initialize(config,{},error),std::wstring(setting.begin(),setting.end()).c_str());
            }
        }

        TEST_METHOD(CurrentBetaScreenEdgePaddingSurvivesAcceptedConfiguration)
        {
            CachedConfigTestFile file;
            std::ofstream(file.path) << "[general]\npersist_profile_selection: false\n"
                "[vprenderer.viewport.scope]\nscreen_aspect: 47:20\n"
                "vertical_alignment: bottom\nscreen_edge_padding: 50\n";
            ConfigFile config;
            Assert::IsTrue(config.Load(file.path));
            std::string error;
            Assert::IsTrue(MainConfigSchema::Validate(config, error),
                std::wstring(error.begin(), error.end()).c_str());
            UnifiedProfileRuntime::Runtime runtime;
            Assert::IsTrue(runtime.Initialize(config, {}, error),
                std::wstring(error.begin(), error.end()).c_str());
            const auto snapshot = runtime.GetSnapshot();
            Assert::IsTrue(snapshot != nullptr);
            Assert::AreEqual(50, snapshot->viewport.screenEdgePadding);
            Assert::AreEqual(std::string("bottom"), snapshot->viewport.verticalAlignment);
            std::string padding;
            Assert::IsTrue(snapshot->configuration->TryGetString(
                "vprenderer.viewport.scope", "screen_edge_padding", padding));
            Assert::AreEqual(std::string("50"), padding);
        }

		TEST_METHOD(RestartReadersReuseOneReadAndExplicitReloadSamplesIndependently)
		{
			CachedConfigTestFile file;
			file.Write("one");
			const auto before = ConfigFile::GetLoadCount();
			for (int restart = 0; restart < 51; ++restart)
			{
				ConfigFile reader;
				Assert::IsTrue(reader.Load(file.path));
				std::string value;
				Assert::IsTrue(reader.TryGetString("general", "value", value));
				Assert::AreEqual(std::string("one"), value);
			}
			Assert::IsTrue(ConfigFile::GetLoadCount() == before + 1);
			ConfigFile first, second;
			Assert::IsTrue(first.Load(file.path, ConfigFile::ReadPolicy::Fresh));
			Assert::IsTrue(second.Load(file.path, ConfigFile::ReadPolicy::Fresh));
			Assert::IsTrue(ConfigFile::GetLoadCount() == before + 3);
		}

		TEST_METHOD(RendererPathAliasSharesCachedContentAndWarnings)
		{
			CachedConfigTestFile file;
			std::ofstream(file.path) << "[general]\nvalue: one\nvalue: two\n";
			struct RestorePath
			{
				std::string path = ConfigFile::GetRendererConfigurationPath();
				~RestorePath() { ConfigFile::SetRendererConfigurationPath(path); }
			} restore;
			ConfigFile::SetRendererConfigurationPath(file.path);
			ConfigFile main, renderer;
			Assert::IsTrue(main.Load(file.path));
			const auto before = ConfigFile::GetLoadCount();
			Assert::IsTrue(renderer.Load(ConfigFile::RENDERER_FILENAME));
			Assert::IsTrue(ConfigFile::GetLoadCount() == before);
			Assert::IsFalse(main.GetWarnings().empty());
			Assert::IsTrue(main.GetWarnings() == renderer.GetWarnings());
			Assert::IsTrue(main.GetContentIdentity() == renderer.GetContentIdentity());
		}

		TEST_METHOD(SameSizeEditWithRestoredWriteTimeInvalidatesCache)
		{
			CachedConfigTestFile file;
			file.Write("one");
			ConfigFile original;
			Assert::IsTrue(original.Load(file.path));
			WIN32_FILE_ATTRIBUTE_DATA attributes{};
			Assert::IsTrue(GetFileAttributesExA(file.path.c_str(), GetFileExInfoStandard, &attributes) != 0);
			file.Write("two");
			HANDLE handle = CreateFileA(file.path.c_str(), FILE_WRITE_ATTRIBUTES,
				FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
				OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
			Assert::IsTrue(handle != INVALID_HANDLE_VALUE);
			const BOOL restored = SetFileTime(handle, nullptr, nullptr, &attributes.ftLastWriteTime);
			CloseHandle(handle);
			Assert::IsTrue(restored != 0);
			const auto before = ConfigFile::GetLoadCount();
			ConfigFile changed;
			Assert::IsTrue(changed.Load(file.path));
			std::string value;
			Assert::IsTrue(changed.TryGetString("general", "value", value));
			Assert::AreEqual(std::string("two"), value);
			Assert::IsTrue(ConfigFile::GetLoadCount() == before + 1);
			Assert::IsTrue(original.TryGetString("general", "value", value));
			Assert::AreEqual(std::string("one"), value);
		}

		TEST_METHOD(ReplacementDeletionAndRecreationNeverReturnStaleConfig)
		{
			CachedConfigTestFile file, replacement;
			file.Write("one"); replacement.Write("two");
			ConfigFile config;
			Assert::IsTrue(config.Load(file.path));
			Assert::IsTrue(MoveFileExA(replacement.path.c_str(), file.path.c_str(), MOVEFILE_REPLACE_EXISTING) != 0);
			Assert::IsTrue(config.Load(file.path));
			std::string value;
			Assert::IsTrue(config.TryGetString("general", "value", value));
			Assert::AreEqual(std::string("two"), value);
			Assert::IsTrue(DeleteFileA(file.path.c_str()) != 0);
			Assert::IsFalse(config.Load(file.path));
			Assert::IsFalse(config.IsLoaded());
			Assert::IsFalse(config.TryGetString("general", "value", value));
			file.Write("new");
			Assert::IsTrue(config.Load(file.path));
			Assert::IsTrue(config.TryGetString("general", "value", value));
			Assert::AreEqual(std::string("new"), value);
		}
	};

	TEST_CLASS(ConfigFileTests)
	{
	public:

        TEST_METHOD(SubstringRuleRuntimeRefreshAndManualSelection)
        {
            CachedConfigTestFile file;
            std::ofstream(file.path) << "[general]\npersist_profile_selection: false\n"
                "[queue.Default]\nqueue_size: 16\ntarget_frames: 2\n"
                "[queue.VP_Low_Rate]\nqueue_size: 24\ntarget_frames: 3\n"
                "when: ${renderer} ~= \"VP Renderer\" && ${source_rate} <= 30\n";
            ConfigFile config;
            Assert::IsTrue(config.Load(file.path));
            std::string renderer = "VP Renderer", rate = "24", error;
            const auto lookup = [&](const std::string& name, std::string& value) {
                if (name == "renderer") value = renderer;
                else if (name == "source_rate") value = rate;
                else return false;
                return true;
            };
            UnifiedProfileRuntime::Runtime runtime;
            Assert::IsTrue(runtime.Initialize(config, lookup, error));
            Assert::AreEqual(std::string("vp_low_rate"), runtime.GetSnapshot()->queue.profile);
            UnifiedProfileRuntime::RefreshResult refreshed;
            renderer = "VP Renderer (Beta)";
            Assert::IsTrue(runtime.Refresh(lookup, refreshed, error));
            Assert::AreEqual(std::string("vp_low_rate"), runtime.GetSnapshot()->queue.profile);
            rate = "60";
            Assert::IsTrue(runtime.Refresh(lookup, refreshed, error));
            Assert::AreEqual(std::string("default"), runtime.GetSnapshot()->queue.profile);
            renderer = "madVR"; rate = "24";
            Assert::IsTrue(runtime.Refresh(lookup, refreshed, error));
            Assert::AreEqual(std::string("default"), runtime.GetSnapshot()->queue.profile);
            UnifiedProfileRuntime::SelectionResult selected;
            Assert::IsTrue(runtime.SelectProfile("queue", "vp_low_rate", true, lookup, selected, error));
            Assert::AreEqual(std::string("vp_low_rate"), selected.snapshot->queue.profile);
        }

        TEST_METHOD(ShaderPreparationSharesProfileBannerAcrossSelectionChanges) {
            using namespace ProfileChangeOverlay;
            const std::vector<Item> initial{{"subtitles", "Subtitles", "Clear / Yellow"}};
            auto items = WithShaderStatus(initial, true);
            Assert::AreEqual(size_t(2), items.size());
            Assert::AreEqual(std::string("Shaders"), items.back().label);
            Assert::IsTrue(items.back().indicator == Item::Indicator::Preparing);
            items = WithShaderStatus(items, true); // Repeated poll cannot duplicate a column.
            Assert::AreEqual(size_t(2), items.size());
            const std::vector<Item> changed{{"nls", "NLS", "NLS+", Item::Indicator::On}};
            items = WithShaderStatus(changed, true);
            Assert::AreEqual(std::string("NLS+"), items.front().value);
            Assert::AreEqual(size_t(2), items.size());
            items = WithShaderStatus(items, false);
            Assert::AreEqual(size_t(1), items.size());
            Assert::AreEqual(size_t(1), WithShaderStatus({}, true).size());
            Assert::AreEqual(size_t(0), WithShaderStatus({}, false).size());
            items = WithShaderStatus(changed, false, true);
            Assert::IsTrue(items.back().indicator == Item::Indicator::None);
            Assert::AreEqual(std::string("Unavailable"), items.back().value);
        }

		TEST_METHOD(ManualQueueSelectionUsesSavedSectionIdWithoutShortcut)
		{
			CachedConfigTestFile file;
			std::ofstream(file.path) <<
				"[queue.Default]\nqueue_size: 16\ntarget_frames: 2\n"
				"[queue.VP_60]\nqueue_size: 24\ntarget_frames: 3\n";
			ConfigFile config;
			Assert::IsTrue(config.Load(file.path));
			UnifiedProfileRuntime::Runtime runtime;
			std::string error;
			Assert::IsTrue(runtime.Initialize(config, {}, error),
				std::wstring(error.begin(), error.end()).c_str());
			UnifiedProfileRuntime::SelectionResult selected;
			Assert::IsTrue(runtime.SelectProfile("QUEUE", "VP_60", true,
				{}, selected, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::IsTrue(selected.changed);
			Assert::AreEqual(std::string("vp_60"),
				selected.snapshot->queue.profile);
		}

        TEST_METHOD(AllProfileGroupsPublishThroughSharedStatus)
        {
            std::map<std::string, std::string> selections;
            std::set<std::string> expected;
            for (const auto& group : ProfileGroups::Definitions())
            {
                Assert::IsTrue(ProfileGroups::ForSection(group.section) == &group);
                if (group.shader) continue;
                selections[group.name] = "chosen";
                expected.insert(std::string(group.section) + ".chosen");
            }
            ActiveProfileStatus::Publish(GetCurrentProcessId(), 100, selections, 1, false, {});
            ActiveProfileStatus::Snapshot active;
            Assert::IsTrue(ActiveProfileStatus::Read(GetCurrentProcessId(), active));
            Assert::AreEqual(expected.size(), size_t(active.profileCount));
            std::set<std::string> actual;
            for (uint32_t index = 0; index < active.profileCount; ++index)
                actual.insert(active.profiles[index]);
            Assert::IsTrue(expected == actual);
            Assert::IsTrue(actual.count("lldv.chosen") == 1);
            Assert::IsTrue(actual.count("vprenderer.input.chosen") == 1);
        }

        TEST_METHOD(FilmFiAdvancedModesAreInheritedPerInputAndResetToAuto)
        {
            CachedConfigTestFile file;
            std::ofstream(file.path) <<
                "[vprenderer.motion.Default]\nfilmfi: true\nfilmfi_refresh_rate: advanced\n"
                "filmfi_preferred_23976: 3840x2160p48000/1001\nfilmfi_fallback_23976: 3840x2160p59.94\n"
                "filmfi_preferred_24: 1920x1080p48\n"
                "[vprenderer.motion.Child]\nfilmfi_preferred_24: auto\n"
                "[vprenderer.motion.Double]\nfilmfi_refresh_rate: prefer_2x\n";
            ConfigFile config;
            Assert::IsTrue(config.Load(file.path));
            std::string error;
            RendererProfileConfig::Model model;
            Assert::IsTrue(RendererProfileConfig::Read(config,model,error));
            MotionConfig::Settings base;
            MotionConfig::Read(config,"vprenderer.motion.default",base);
            const auto movie=base.FilmRequest({24000,1001});
            Assert::IsTrue(DisplayRefreshRatesExactlyEqual(movie.preferred.refreshRate,{48000,1001}));
            Assert::IsTrue(DisplayRefreshRatesExactlyEqual(movie.fallback.refreshRate,{60000,1001}));
            auto child=base;
            MotionConfig::Read(config,"vprenderer.motion.child",child);
            Assert::IsTrue(child.Fingerprint()!=base.Fingerprint());
            Assert::IsFalse(child.FilmRequest({24000,1001})!=movie);
            Assert::IsTrue(child.FilmRequest({24,1}).mode==FilmFiRefreshMode::Best);
            Assert::IsTrue(child.FilmRequest({24,1})!=base.FilmRequest({24,1}));
            MotionConfig::Read(config,"vprenderer.motion.double",child);
            Assert::IsTrue(child.FilmRequest({24,1}).mode==FilmFiRefreshMode::PreferDouble);
            for(const char* value:{"48","1920x1080i60","1920x1080p120","1920x1080p24","1920x1080p0/0"})
                Assert::IsFalse(RendererProfileConfig::ValidateProfileSetting("motion","filmfi_preferred_24",value,error));
            Assert::IsFalse(RendererProfileConfig::ValidateProfileSetting("motion","filmfi_preferred_23","auto",error));
        }

        TEST_METHOD(FilmFiRefreshPreferenceBelongsToTheMotionProfile)
        {
            CachedConfigTestFile file;
            std::ofstream(file.path) <<
                "[vprenderer.motion.Default]\nfilmfi: true\nsmooth_motion: off\n"
                "[vprenderer.motion.Fractional]\nfilmfi_refresh_rate: 59.94\n"
                "[vprenderer.motion.Integer]\nfilmfi_refresh_rate: 60\n"
                "[vprenderer.motion.Automatic]\nfilmfi_refresh_rate: BEST\n";
            ConfigFile config;
            Assert::IsTrue(config.Load(file.path));
            std::string error;
            RendererProfileConfig::Model model;
            Assert::IsTrue(RendererProfileConfig::Read(config,model,error));
            const auto& variant=model.profiles.at("motion.fractional").settings;
            Assert::AreEqual(std::string("59.94"),variant.at("filmfi_refresh_rate"));
            Assert::AreEqual(std::string("true"),variant.at("filmfi"));
            MotionConfig::Settings baseline;
            MotionConfig::Read(config,"vprenderer.motion.default",baseline);
            Assert::AreEqual(std::string("best"),baseline.filmFiRefreshRate);
            auto selected=baseline;
            MotionConfig::Read(config,"vprenderer.motion.fractional",selected);
            Assert::AreEqual(std::string("59.94"),selected.filmFiRefreshRate);
            Assert::IsTrue(selected.filmFi && selected.Fingerprint()!=baseline.Fingerprint());
            const auto fractional=selected.Fingerprint();
            MotionConfig::Read(config,"vprenderer.motion.integer",selected);
            Assert::AreEqual(std::string("60"),selected.filmFiRefreshRate);
            Assert::IsTrue(selected.Fingerprint()!=fractional);
            MotionConfig::Read(config,"vprenderer.motion.automatic",selected);
            Assert::AreEqual(baseline.Fingerprint(),selected.Fingerprint());
            baseline.filmFi=selected.filmFi=false;
            MotionConfig::Read(config,"vprenderer.motion.integer",selected);
            Assert::AreEqual(baseline.Fingerprint(),selected.Fingerprint());
        }

        TEST_METHOD(FilmFiSportsRequiresAnOptInMotionProfile)
        {
            CachedConfigTestFile file;
            std::ofstream(file.path) <<
                "[vprenderer.motion.Default]\nfilmfi: true\n"
                "[vprenderer.motion.Sports]\nfilmfi_sports: yes\nfilmfi_strength: 100\n"
                "[vprenderer.motion.Film]\nfilmfi_sports: off\n";
            ConfigFile config;
            Assert::IsTrue(config.Load(file.path));
            std::string error;
            RendererProfileConfig::Model model;
            Assert::IsTrue(RendererProfileConfig::Read(config,model,error));
            const auto& sports=model.profiles.at("motion.sports").settings;
            Assert::AreEqual(std::string("true"),sports.at("filmfi"));
            Assert::IsTrue(sports.count("filmfi_sports")==1);
            MotionConfig::Settings settings;
            MotionConfig::Read(config,"vprenderer.motion.default",settings);
            Assert::IsTrue(settings.filmFi && !settings.filmFiSports);
            MotionConfig::Read(config,"vprenderer.motion.sports",settings);
            Assert::IsTrue(settings.filmFi && settings.filmFiSports);
            Assert::AreEqual(30,settings.filmFiSportsFps);
            Assert::AreEqual(100,settings.filmFiStrength);
            auto film=settings;
            MotionConfig::Read(config,"vprenderer.motion.film",film);
            Assert::IsFalse(film.filmFiSports);
            Assert::IsTrue(settings.Fingerprint()!=film.Fingerprint());
            settings.filmFi=film.filmFi=false;
            Assert::AreEqual(settings.Fingerprint(),film.Fingerprint());
            Assert::IsFalse(RendererProfileConfig::ValidateProfileSetting("motion","filmfi_sports","maybe",error));
            for(double hz:{59.8,60000./1001.,60.,60.2})Assert::IsTrue(MotionConfig::SportsRate(hz));
            for(double hz:{23.976,29.97,50.,59.79,60.21,120.})Assert::IsFalse(MotionConfig::SportsRate(hz));
        }

        TEST_METHOD(FilmFiSportsModesAffectOnlyThirtyAndSurviveProfileSelection)
        {
            std::string error;
            for(const char* mode:{"standard","subframe","adaptive","pan"}) {
                CachedConfigTestFile file;
                std::ofstream(file.path) << "[vprenderer.motion.Sports]\nfilmfi: true\nfilmfi_sports: true\n"
                    "filmfi_sports_fps: 30\nfilmfi_sports_mode: " << mode << "\n";
                ConfigFile config;
                Assert::IsTrue(config.Load(file.path));
                RendererProfileConfig::Model model;
                Assert::IsTrue(RendererProfileConfig::Read(config,model,error));
                auto& values=model.profiles.at("motion.sports").settings;
                Assert::AreEqual(std::string(mode),values.at("filmfi_sports_mode"));
                MotionConfig::Settings settings;
                MotionConfig::Read(config,"vprenderer.motion.sports",settings);
                Assert::AreEqual(std::string(mode),settings.SportsEffect());
                auto ref=settings;ref.filmFiSportsMode="standard";
                Assert::IsTrue((ref.Fingerprint()==settings.Fingerprint())==(std::string(mode)=="standard"));
                settings.filmFiSportsFps=20;
                Assert::AreEqual(std::string("standard"),settings.SportsEffect());
                settings.filmFiSportsFps=30;settings.filmFiSports=false;
                Assert::AreEqual(std::string("standard"),settings.SportsEffect());
            }
            Assert::IsFalse(RendererProfileConfig::ValidateProfileSetting("motion","filmfi_sports_mode","auto",error));
        }

        TEST_METHOD(FilmFiNative60VariantsAreDistinctAndSpecificToNativeInput)
        {
            std::set<std::string> identities;
            for(const char* variant:{"native_ultra","native_five","native_adaptive","native_five_adaptive"}) {
                CachedConfigTestFile file;
                std::ofstream(file.path) << "[vprenderer.motion.Native]\nfilmfi: true\nfilmfi_sports: true\n"
                    "filmfi_sports_fps: 60\nfilmfi_strength: 100\nfilmfi_sports_mode: " << variant << "\n";
                ConfigFile config;
                Assert::IsTrue(config.Load(file.path));
                std::string error, mode=variant;
                RendererProfileConfig::Model model;
                Assert::IsTrue(RendererProfileConfig::Read(config,model,error));
                MotionConfig::Settings motion;
                MotionConfig::Read(config,"vprenderer.motion.native",motion);
                Assert::AreEqual(mode,motion.SportsEffect());
                Assert::IsTrue(identities.insert(motion.Fingerprint()).second);
                Assert::IsTrue(motion.FiveSamples()==(mode.find("five")!=std::string::npos));
                Assert::IsTrue(motion.AdaptiveExposure()==(mode.find("adaptive")!=std::string::npos));
                Assert::AreEqual(mode=="native_five"?.25f:.325f,motion.NativeSideWeight(),.0001f);
                motion.filmFiSportsFps=30;
                Assert::AreEqual(std::string("standard"),motion.SportsEffect());
                Assert::IsFalse(motion.FiveSamples() || motion.AdaptiveExposure());
            }
        }

        TEST_METHOD(FilmFiAdvancedControlsAreLocalToMotionProfiles)
        {
            CachedConfigTestFile file;
            std::ofstream(file.path) <<
                "[vprenderer.motion.Default]\nfilmfi: true\nfilmfi_sports: true\n"
                "filmfi_sports_fps: 60\nfilmfi_sports_mode: native_five\nfilmfi_strength: 100\n"
                "filmfi_samples: 3\nfilmfi_camera: on\nfilmfi_analysis: 960\nfilmfi_limit: 65\n"
                "[vprenderer.motion.Keep]\nfilmfi_strength: 100\n"
                "[vprenderer.motion.Tune]\nfilmfi_camera: on\nfilmfi_sensitivity: 200\n"
                "filmfi_ghost: high\nfilmfi_graphics: high\nfilmfi_limit: preset\n";
            ConfigFile config;
            Assert::IsTrue(config.Load(file.path));
            std::string error;
            RendererProfileConfig::Model model;
            Assert::IsTrue(RendererProfileConfig::Read(config,model,error));
            const auto& inherited=model.profiles.at("motion.keep").settings;
            Assert::AreEqual(std::string("native_five"),inherited.at("filmfi_sports_mode"));
            for(const auto* key:MotionConfig::AdvancedKeys)Assert::IsTrue(!inherited.count(key));
            MotionConfig::Settings base;
            MotionConfig::Read(config,"vprenderer.motion.default",base);
            Assert::IsTrue(base.AdaptiveExposure() && !base.FiveSamples() && base.AnalysisWidth()==960);
            Assert::AreEqual(.325f,base.NativeSideWeight(),.00001f);
            auto child=base;
            MotionConfig::Read(config,"vprenderer.motion.keep",child);
            Assert::IsTrue(child.FiveSamples() && !child.AdaptiveExposure() && child.AnalysisWidth()==720);
            Assert::AreEqual(.25f,child.NativeSideWeight(),.00001f);
            auto tuned=base;
            MotionConfig::Read(config,"vprenderer.motion.tune",tuned);
            Assert::IsTrue(tuned.AdaptiveExposure() && tuned.FiveSamples() && tuned.CameraSensitivity()==200);
            Assert::AreEqual(child.NativeSideWeight(),tuned.NativeSideWeight(),.00001f);
            Assert::IsTrue(tuned.GhostGain()>1 && tuned.GraphicsGain()<1);
            Assert::IsTrue(child.Fingerprint()!=tuned.Fingerprint());
            Assert::IsTrue(child.Fingerprint(false)==tuned.Fingerprint(false));
            MotionConfig::Read(config,"vprenderer.display.default",tuned);
            Assert::IsTrue(tuned.CameraSensitivity()==200);
            for(const auto* key:MotionConfig::AdvancedKeys)Assert::IsTrue(tuned.SetAdvanced(key,"preset"));
            Assert::AreEqual(child.Fingerprint(),tuned.Fingerprint());
        }

        TEST_METHOD(FilmFiDirectControlsDoNotInheritOrModifyTheSavedPreset)
        {
            CachedConfigTestFile file;
            std::ofstream(file.path) <<
                "[vprenderer.motion.Default]\nfilmfi: true\nfilmfi_sports: true\nfilmfi_strength: 100\n"
                "filmfi_sports_fps: 60\nfilmfi_sports_mode: native_five_adaptive\n"
                "filmfi_processing: advanced\nfilmfi_cadence: 30\nfilmfi_midpoint: pan\n"
                "filmfi_pan_limit: 5\nfilmfi_analysis: 480\n"
                "[vprenderer.motion.Inherit]\nfilmfi_strength: 80\n"
                "[vprenderer.motion.Direct]\nfilmfi_processing: advanced\nfilmfi_cadence: 60\n"
                "[vprenderer.motion.Film]\nfilmfi_processing: advanced\n"
                "[vprenderer.motion.Saved]\nfilmfi_processing: preset\nfilmfi_cadence: 20\n"
                "filmfi_samples: 3\nfilmfi_camera: off\nfilmfi_limit: 50\nfilmfi_analysis: 960\n";
            ConfigFile cfg;
            Assert::IsTrue(cfg.Load(file.path));
            RendererProfileConfig::Model model;
            std::string error;
            Assert::IsTrue(RendererProfileConfig::Read(cfg,model,error));
            const auto& inherited=model.profiles.at("motion.inherit").settings;
            for(const auto* key:MotionConfig::ProcessingKeys)Assert::IsTrue(!inherited.count(key));
            for(const auto* key:MotionConfig::AdvancedKeys)Assert::IsTrue(!inherited.count(key));
            Assert::AreEqual(std::string("native_five_adaptive"),inherited.at("filmfi_sports_mode"));
            MotionConfig::Settings parent;
            MotionConfig::Read(cfg,"vprenderer.motion.default",parent);
            Assert::IsTrue(parent.DirectProcessing() && parent.Sports30("pan"));
            Assert::IsTrue(parent.PanLimitBps()==5 && parent.AnalysisWidth()==480);
            MotionConfig::Read(cfg,"vprenderer.display.default",parent);
            Assert::IsTrue(parent.DirectProcessing() && parent.Sports30("pan"));
            for(const auto* section:{"vprenderer.motion.inherit","vprenderer.motion.saved"}) {
                auto child=parent;
                MotionConfig::Read(cfg,section,child);
                Assert::IsFalse(child.DirectProcessing());
                Assert::IsTrue(child.FiveSamples() && child.AdaptiveExposure() && child.BoostedLimit());
                Assert::IsTrue(child.AnalysisWidth()==720 && child.AdvancedFingerprint().empty());
            }
            auto native=parent;
            MotionConfig::Read(cfg,"vprenderer.motion.direct",native);
            Assert::IsTrue(native.DirectProcessing() && native.Native60() && native.AnalysisWidth()==720);
            Assert::IsFalse(native.FiveSamples() || native.AdaptiveExposure() || native.GuardGraphics());
            Assert::AreEqual(.25f,native.NativeSideWeight(),.00001f);
            Assert::IsTrue(MotionPlaybackStatus::SelectedEffect(native)==MotionPlaybackStatus::Effect::Direct60);
            auto film=parent;
            MotionConfig::Read(cfg,"vprenderer.motion.film",film);
            Assert::IsTrue(film.DirectProcessing() && !film.filmFiSports && film.AnalysisWidth()==720);
            Assert::IsTrue(film.AdvancedFingerprint().find("filmfi_processing=advanced")!=std::string::npos);
        }

        TEST_METHOD(FilmFiDirectControlsMatchEachPresetAndAllowIndependentGraphics)
        {
            using MotionConfig::Settings;
            for(const std::string effect:{"standard","native_ultra","native_five","native_adaptive","native_five_adaptive"}) {
                Settings preset;
                preset.filmFi=preset.filmFiSports=true;
                preset.filmFiSportsFps=60;
                preset.filmFiSportsMode=effect;
                Settings direct;
                direct.filmFi=true;
                for(const auto* key:MotionConfig::AdvancedKeys)
                    Assert::IsTrue(direct.SetAdvanced(key,preset.AdvancedValue(key)));
                Assert::IsTrue(direct.SetProcessing("60","single"));
                Assert::IsTrue(preset.FiveSamples()==direct.FiveSamples());
                Assert::IsTrue(preset.AdaptiveExposure()==direct.AdaptiveExposure());
                Assert::IsTrue(preset.GuardGraphics()==direct.GuardGraphics());
                Assert::AreEqual(preset.NativeSideWeight(),direct.NativeSideWeight(),.00001f);
            }
            Settings native;
            native.filmFi=true;
            Assert::IsTrue(native.SetProcessing("60","single"));
            Assert::IsTrue(native.SetAdvanced("filmfi_graphics","high"));
            Assert::IsTrue(native.GuardGraphics() && native.GraphicsGain()<1.f && !native.BoostedLimit());
            Assert::IsTrue(native.SetAdvanced("filmfi_graphics","off"));
            Assert::IsTrue(native.SetAdvanced("filmfi_limit","65"));
            Assert::IsTrue(!native.GuardGraphics() && native.BoostedLimit());
            Assert::IsTrue(native.SetAdvanced("filmfi_samples","5") && native.GuardGraphics());
            Assert::AreEqual(std::string("normal"),native.AdvancedValue("filmfi_graphics"));
            Assert::IsTrue(native.SetAdvanced("filmfi_samples","3") && !native.GuardGraphics());
            Assert::IsTrue(native.SetAdvanced("filmfi_camera","on") && native.GuardGraphics());
        }

        TEST_METHOD(FilmFiDirectControlsValidateAndResolveCadence)
        {
            std::string error;
            for(const auto* key:MotionConfig::ProcessingKeys) {
                Assert::IsTrue(MotionConfig::ProcessingSetting(key) && !MotionConfig::AdvancedSetting(key));
                for(const auto* bad:{"","native_five","/30","true","ADVANCED","auto"})
                    Assert::IsFalse(RendererProfileConfig::ValidateProfileSetting("motion",key,bad,error));
                Assert::IsTrue(ConfigurationApplyPolicy::ClassifyChange({"vprenderer.motion.Active",key},false)==
                    ConfigurationApplyPolicy::Action::ApplyProfiles);
            }
            MotionConfig::Settings m;
            m.filmFi=true;
            Assert::IsFalse(m.SetProcessing("30","bad") || m.SetProcessing("24","single") || m.DirectProcessing());
            Assert::IsTrue(m.SetAdvanced("filmfi_analysis","adaptive") && m.SetAdvanced("filmfi_retry","off"));
            for(const auto* rate:{"film","60","30","20"}) {
                Assert::IsTrue(RendererProfileConfig::ValidateProfileSetting("motion","filmfi_cadence",rate,error));
                for(const auto* midpoint:{"single","subframe","pan"}) {
                    Assert::IsTrue(RendererProfileConfig::ValidateProfileSetting("motion","filmfi_midpoint",midpoint,error));
                    Assert::IsTrue(m.SetProcessing(rate,midpoint));
                    const bool film=std::string(rate)=="film",thirty=std::string(rate)=="30";
                    const bool automatic=film || (thirty && std::string(midpoint)=="single");
                    Assert::IsTrue(m.filmFiSports!=film && (film || m.filmFiSportsFps==std::atoi(rate)));
                    Assert::IsTrue(m.AnalysisWidth()==(automatic?0u:720u) && m.RetryFast()!=automatic);
                    if(thirty)Assert::AreEqual(std::string(automatic?"adaptive":midpoint),m.SportsEffect());
                }
            }
            Assert::IsTrue(m.SetProcessing("30","single") && m.Sports30("adaptive"));
            Assert::IsTrue(m.SetAdvanced("filmfi_analysis","960") && m.Sports30("standard") && m.AnalysisWidth()==960);
            Assert::IsTrue(m.SetAdvanced("filmfi_analysis","adaptive") && m.Sports30("adaptive"));
        }

        TEST_METHOD(FilmFiLiveEditsRequireUnchangedPictureAndTimingSettings)
        {
            struct Live {
                MotionConfig::Settings motion;
                uint64_t configurationIdentity=0;
                std::string processingContract;
                int crop=0;
            };
            const auto parse=[](const char* settings) {
                CachedConfigTestFile file;
                std::ofstream(file.path) << "[vprenderer.motion.Default]\nfilmfi: true\n" << settings;
                ConfigFile cfg;
                Assert::IsTrue(cfg.Load(file.path));
                Live value;
                MotionConfig::Read(cfg,"vprenderer.motion.default",value.motion);
                value.configurationIdentity=cfg.GetContentIdentity();
                value.processingContract=FilmFiProcessingContract(cfg);
                return value;
            };
            const auto fingerprint=[](const Live& s) {
                return std::to_string(s.configurationIdentity)+"|"+s.motion.Fingerprint()+"|"+std::to_string(s.crop);
            };
            auto before=parse("filmfi_strength: 60\n");
            auto next=parse("filmfi_strength: 60\nfilmfi_analysis: 960\n");
            Assert::IsTrue(IsFilmFiProcessingOnlyUpdate(before,next,fingerprint));
            Assert::IsTrue(IsFilmFiProcessingOnlyUpdate(next,before,fingerprint));
            auto film=parse("filmfi_strength: 60\nfilmfi_processing: advanced\nfilmfi_cadence: film\n"
                            "filmfi_midpoint: single\nfilmfi_analysis: 480\n");
            Assert::IsTrue(IsFilmFiProcessingOnlyUpdate(before,film,fingerprint));
            Assert::IsTrue(IsFilmFiProcessingOnlyUpdate(film,before,fingerprint));
            auto native=parse("filmfi_sports: true\nfilmfi_sports_fps: 60\nfilmfi_sports_mode: native_five\n");
            auto direct=parse("filmfi_sports: true\nfilmfi_sports_fps: 60\nfilmfi_sports_mode: native_five\n"
                              "filmfi_processing: advanced\nfilmfi_cadence: 60\nfilmfi_samples: 3\nfilmfi_graphics: off\n");
            Assert::IsTrue(IsFilmFiProcessingOnlyUpdate(native,direct,fingerprint));
            Assert::IsTrue(IsFilmFiProcessingOnlyUpdate(direct,native,fingerprint));
            auto otherCadence=parse("filmfi_sports: true\nfilmfi_sports_fps: 60\nfilmfi_sports_mode: native_five\n"
                                    "filmfi_processing: advanced\nfilmfi_cadence: 30\nfilmfi_midpoint: pan\n");
            Assert::IsFalse(IsFilmFiProcessingOnlyUpdate(direct,otherCadence,fingerprint));
            auto otherEffect=parse("filmfi_sports: true\nfilmfi_sports_fps: 60\nfilmfi_sports_mode: native_five\n"
                                   "filmfi_processing: advanced\nfilmfi_cadence: 30\nfilmfi_midpoint: subframe\n");
            Assert::IsFalse(IsFilmFiProcessingOnlyUpdate(otherCadence,otherEffect,fingerprint));
            next.crop=1;
            Assert::IsFalse(IsFilmFiProcessingOnlyUpdate(before,next,fingerprint));
            auto mixed=parse("filmfi_strength: 60\nfilmfi_analysis: 960\n[unmodeled]\nfilmfi_camera: on\n");
            Assert::IsFalse(IsFilmFiProcessingOnlyUpdate(before,mixed,fingerprint));
            auto refresh=parse("filmfi_strength: 60\nfilmfi_analysis: 960\nfilmfi_refresh_rate: 60\n");
            Assert::IsFalse(IsFilmFiProcessingOnlyUpdate(before,refresh,fingerprint));
        }

        TEST_METHOD(FilmFiAdvancedSettingsValidateExactlyAndIgnoreDormantChoices)
        {
            std::string error;
            MotionConfig::Settings m;
            m.filmFi=true;
            for(const auto* key:MotionConfig::AdvancedKeys) {
                for(const auto* value:MotionConfig::AdvancedChoices[MotionConfig::ControlIndex(key)])
                    if(value)Assert::IsTrue(RendererProfileConfig::ValidateProfileSetting("motion",key,value,error));
                for(const auto* bad:{"","auto","-5","1000","0.5","720px","-480","/on","TRUE"}) {
                    Assert::IsFalse(RendererProfileConfig::ValidateProfileSetting("motion",key,bad,error));
                    Assert::IsFalse(m.SetAdvanced(key,bad));
                }
                Assert::IsTrue(m.SetAdvanced(key,m.AdvancedValue(key)));
            }
            Assert::IsTrue(m.AdvancedFingerprint().empty());
            Assert::IsFalse(m.SetAdvanced("filmfi_nonexistent","preset"));
            m.advanced={};
            m.SetAdvanced("filmfi_samples","5");
            m.SetAdvanced("filmfi_pan_limit","5");
            m.SetAdvanced("filmfi_spacing","16");
            m.SetAdvanced("filmfi_retry","off");
            Assert::IsTrue(m.AdvancedFingerprint().empty());
            m.SetAdvanced("filmfi_analysis","adaptive");
            Assert::IsTrue(m.AnalysisWidth()==0 && !m.RetryFast());
            m.filmFiSports=true;
            Assert::IsTrue(m.AnalysisWidth()==720 && m.RetryFast() && m.AdvancedFingerprint().empty());
            m.filmFiSportsMode="pan";
            Assert::IsTrue(m.PanLimitBps()==5 && m.ExposureSpacing()==8);
            m.filmFiSportsMode="subframe";
            Assert::IsTrue(m.ExposureSpacing()==16 && m.PanLimitBps()==15);
            m.filmFiSportsMode="adaptive";
            m.SetAdvanced("filmfi_analysis","960");
            Assert::IsTrue(m.AnalysisWidth()==0 && !m.RetryFast());
            m.filmFiSportsFps=20;
            Assert::IsTrue(m.AnalysisWidth()==960 && m.RetryFast());
            m.filmFiSportsFps=60;
            m.filmFiSportsMode="native_five_adaptive";
            m.SetAdvanced("filmfi_camera","off");
            Assert::IsTrue(!m.AdaptiveExposure() && m.BoostedLimit() && m.GuardGraphics());
            m.filmFi=false;
            Assert::IsTrue(m.AdvancedFingerprint().empty());
        }

        TEST_METHOD(FilmFiNative60KeepsEveryCenterAndResolvesStrength)
        {
            CachedConfigTestFile file;
            std::ofstream(file.path) << "[vprenderer.motion.Native]\nfilmfi: true\nfilmfi_sports: true\n"
                "filmfi_sports_fps: 60\nfilmfi_strength: 60\nfilmfi_sports_mode: pan\n";
            ConfigFile config;
            Assert::IsTrue(config.Load(file.path));
            std::string error;
            RendererProfileConfig::Model model;
            Assert::IsTrue(RendererProfileConfig::Read(config,model,error));
            MotionConfig::Settings motion;
            MotionConfig::Read(config,"vprenderer.motion.native",motion);
            Assert::IsTrue(motion.Native60());
            Assert::AreEqual(std::string("native60"),motion.SportsEffect());
            Assert::AreEqual(.15f,motion.NativeSideWeight(),.00001f);
            auto thirty=motion;thirty.filmFiSportsFps=30;
            Assert::AreNotEqual(thirty.Fingerprint(),motion.Fingerprint());
            motion.filmFiStrength=30;
            Assert::AreEqual(.075f,motion.NativeSideWeight(),.00001f);
            motion.filmFiStrength=100;
            Assert::AreEqual(.25f,motion.NativeSideWeight(),.00001f);
            motion.filmFiSports=false;
            Assert::IsFalse(motion.Native60());
        }

        TEST_METHOD(FilmFiSportsFpsOverridesOnlyActiveSportsProfiles)
        {
            CachedConfigTestFile file;
            std::ofstream(file.path) <<
                "[vprenderer.motion.Default]\nfilmfi: true\nfilmfi_sports: true\nfilmfi_sports_fps: 20\n"
                "[vprenderer.motion.Child]\nfilmfi_strength: 50\n"
                "[vprenderer.motion.Thirty]\nfilmfi_sports_fps: 30\n";
            ConfigFile config;
            Assert::IsTrue(config.Load(file.path));
            std::string error;
            RendererProfileConfig::Model model;
            Assert::IsTrue(RendererProfileConfig::Read(config,model,error));
            Assert::AreEqual(std::string("20"),model.profiles.at("motion.child").settings.at("filmfi_sports_fps"));
            MotionConfig::Settings twenty;
            MotionConfig::Read(config,"vprenderer.motion.default",twenty);
            Assert::AreEqual(20,twenty.filmFiSportsFps);
            auto thirty=twenty;
            MotionConfig::Read(config,"vprenderer.motion.thirty",thirty);
            Assert::AreEqual(30,thirty.filmFiSportsFps);
            Assert::IsTrue(twenty.Fingerprint()!=thirty.Fingerprint());
            twenty.filmFiSports=thirty.filmFiSports=false;
            Assert::AreEqual(twenty.Fingerprint(),thirty.Fingerprint());
            int value=20;
            for (const char* bad:{"", "0", "19", "25", "30.0", "60.0", "61", "-20", "20fps"}) {
                Assert::IsFalse(RendererProfileConfig::ValidateProfileSetting("motion","filmfi_sports_fps",bad,error));
                Assert::IsFalse(MotionConfig::ParseFilmFiSportsFps(bad,value));
                Assert::AreEqual(20,value);
            }
        }

        TEST_METHOD(FilmFiRefreshPreferenceRejectsInvalidValuesWithoutOverwritingTheBase)
        {
            std::string expected,rate="59.94";
            for(const char* value:{"", "auto", "59", "50", "60.0", "-60", "/best", "60Hz", "60000/1001"}) {
                Assert::IsFalse(RendererProfileConfig::ValidateProfileSetting("motion","filmfi_refresh_rate",value,expected));
                Assert::IsFalse(MotionConfig::ParseFilmFiRefreshRate(value,rate));
                Assert::AreEqual(std::string("59.94"),rate);
            }
        }

        TEST_METHOD(ManualMotionSelectionOverridesRulesAndPublishesSavedSection)
        {
            CachedConfigTestFile file;
            std::ofstream(file.path) <<
                "[general]\npersist_profile_selection: false\n"
                "[vprenderer.motion.Default]\nsmooth_motion: auto\nframe_mixer: oversample\n"
                "[vprenderer.motion.Test]\nsmooth_motion: always\nframe_mixer: linear\ndeinterlace: off\n";
            ConfigFile config;
            Assert::IsTrue(config.Load(file.path));
            UnifiedProfileRuntime::Runtime runtime;
            std::string error;
            Assert::IsTrue(runtime.Initialize(config, {}, error));
            Assert::AreEqual(std::string("default"),
                runtime.GetSnapshot()->effectiveSelections.at("motion").front());
            UnifiedProfileRuntime::SelectionResult selected;
            Assert::IsTrue(runtime.SelectProfile("motion", "Test", true, {}, selected, error));
            Assert::IsTrue(selected.changed);
            Assert::AreEqual(std::string("test"),
                selected.snapshot->effectiveSelections.at("motion").front());
            const auto selections = RendererProfileConfig::FormatSelections(selected.snapshot->effectiveSelections);
            Assert::AreEqual(std::string("test"), selections.at("motion"));
            ActiveProfileStatus::Publish(GetCurrentProcessId(), selected.snapshot->generation,
                selections, 1, false, {}, {}, {}, {}, false, false, 0, {}, &config);
            ActiveProfileStatus::Snapshot active;
            Assert::IsTrue(ActiveProfileStatus::Read(GetCurrentProcessId(), active));
            Assert::AreEqual(std::string("vprenderer.motion.test"), std::string(active.motion));
            Assert::IsTrue(runtime.SelectProfile("motion", "Default", true, {}, selected, error));
            Assert::AreEqual(std::string("default"),
                selected.snapshot->effectiveSelections.at("motion").front());
        }

		TEST_METHOD(ManualProfileAndActionCommandsUseSavedRuntimeModel)
		{
			CachedConfigTestFile file;
			std::ofstream(file.path) <<
				"[general]\npersist_profile_selection: false\n"
				"[vprenderer.viewport.scope]\nscreen_aspect: 47:20\n"
				"[shader.standard]\ntype: multi\n"
				"[shader.standard.deband]\nshader_type: custom\n"
				"stage: pre_resize\nhlsl_file: Deband.hlsl\n"
				"[shader.standard.sharpen]\nshader_type: custom\n"
				"stage: pre_resize\nhlsl_file: Sharpen.hlsl\n"
				"[actions.do_it]\non: profile.viewport.changed\n"
				"run: C:\\Windows\\System32\\cmd.exe /c echo ${event}\n"
				"delay_seconds: 20\n"
				"[actions.draft]\nenabled: false\n";
			ConfigFile config;
			Assert::IsTrue(config.Load(file.path));
			UnifiedProfileRuntime::Runtime runtime;
			std::string error;
			Assert::IsTrue(runtime.Initialize(config, {}, error),
				std::wstring(error.begin(), error.end()).c_str());
			UnifiedProfileRuntime::SelectionResult selected;
			Assert::IsTrue(runtime.SelectProfile("viewport", "scope", true,
				{}, selected, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::IsTrue(selected.changed);
			Assert::AreEqual(std::string("scope"),
				selected.snapshot->viewport.profile);
			Assert::IsFalse(runtime.SelectProfile("viewport", "unknown", true,
				{}, selected, error));
			Assert::IsTrue(runtime.SelectProfile("standard_shaders", "deband",
				true, {}, selected, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::AreEqual(std::string("deband"),
				RendererProfileConfig::FormatSelection(
					selected.snapshot->effectiveSelections.at("standard_shaders")));
			Assert::IsTrue(runtime.SelectProfile("standard_shaders", "sharpen",
				true, {}, selected, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::AreEqual(std::string("deband|sharpen"),
				RendererProfileConfig::FormatSelection(
					selected.snapshot->effectiveSelections.at("standard_shaders")));
			Assert::IsTrue(runtime.SelectProfile("standard_shaders", "deband",
				false, {}, selected, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::AreEqual(std::string("sharpen"),
				RendererProfileConfig::FormatSelection(
					selected.snapshot->effectiveSelections.at("standard_shaders")));
			Assert::IsTrue(runtime.SelectProfile("standard_shaders", "sharpen",
				false, {}, selected, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::AreEqual(std::string("base"),
				RendererProfileConfig::FormatSelection(
					selected.snapshot->effectiveSelections.at("standard_shaders")));
			UnifiedProfileRuntime::ActionInvocation invocation;
			Assert::IsTrue(runtime.PrepareManualAction("Do_It", invocation, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::AreEqual(0, invocation.action.delaySeconds);
			Assert::IsTrue(invocation.action.arguments.find("manual") !=
				std::string::npos);
			Assert::IsFalse(runtime.PrepareManualAction("draft", invocation, error));
		}

        TEST_METHOD(UnifiedColorOutputMigrationPreservesEveryBaselineSettingAndArchivesSelectors)
        {
            using namespace ColorOutputProfileMigration;
            Settings baseline = {
                {"output_presentation","direct"}, {"output_range","limited"},
                {"output_transport_gamma","2.2"}, {"output_path_profile","custom"},
                {"output_diagnostics","true"}, {"diagnostic_disable_shader_cache","true"},
                {"diagnostic_disable_compute","true"}, {"diagnostic_force_8bit_sdr_swapchain","true"},
                {"diagnostic_allow_limited_g22","true"}, {"diagnostic_allow_full_g22","false"},
                {"diagnostic_vp_owned_dxgi_presenter","true"}, {"shortcut","F9"},
                {"when","${width} > 1"}, {"cycle_shortcut","F10"} };
            Sections sections = {{"vprenderer.output.first",baseline},
                {"vprenderer.output.second",{{"output_range","full"},{"shortcut","F11"}}},
                {"vprenderer.color.rec709",{{"output_gamma","2.2"},{"shortcut","F5"}}},
                {"vprenderer.color.bt2020",{{"sdr_target_primaries","bt2020"},{"shortcut","F6"}}}};
            std::vector<std::string> order = {"vprenderer.output.first","vprenderer.output.second",
                "vprenderer.color.rec709","vprenderer.color.bt2020"};
            Assert::IsTrue(Apply(sections, order));
            for (const auto* color : {"vprenderer.color.rec709","vprenderer.color.bt2020"})
                for (const auto& setting : baseline)
                    if (!IsSelector(setting.first)) Assert::AreEqual(setting.second,
                        sections.at(color).at(setting.first));
            Assert::AreEqual(std::string("F5"), sections.at("vprenderer.color.rec709").at("shortcut"));
            Assert::IsTrue(sections.at("legacy_output.first") == baseline);
            Assert::AreEqual(std::string("F11"), sections.at("legacy_output.second").at("shortcut"));
            Assert::IsFalse(Apply(sections, order));
            Sections only = {{"vprenderer.output",baseline}};
            std::vector<std::string> onlyOrder = {"vprenderer.output"};
            Assert::IsTrue(Apply(only, onlyOrder));
            Assert::AreEqual(std::string("limited"), only.at("vprenderer.color.default").at("output_range"));
        }

        TEST_METHOD(UnifiedColorOutputRuntimeMigrationRetainsRulesAndRejectsMalformedProfiles)
        {
            char directory[MAX_PATH] = {};
            Assert::IsTrue(GetTempPathA(ARRAYSIZE(directory), directory) > 0);
            const std::string path = std::string(directory) + "VP0174-runtime-migration.cfg";
            {
                std::ofstream file(path);
                file << "[vprenderer.color.Rec709]\noutput_gamma: 2.2\nshortcut: F5\n"
                    "[vprenderer.color.BT2020]\nwhen: ${width} > 1920\nsdr_target_primaries: bt2020\n"
                    "[vprenderer.output.First]\noutput_range: limited\noutput_transport_gamma: 2.2\n"
                    "diagnostic_allow_limited_g22: true\nshortcut: F9\n"
                    "[vprenderer.output.First_2]\noutput_range: full\n"
                    "[legacy_output.first]\noriginal: retained\n";
            }
            ConfigFile config;
            Assert::IsTrue(config.Load(path));
            RendererProfileConfig::Model model;
            std::string error;
            Assert::IsTrue(RendererProfileConfig::Read(config, model, error),
                std::wstring(error.begin(), error.end()).c_str());
            Assert::IsTrue(RendererProfileConfig::ValidateOwnedSections(config, error),
                L"Startup rejected editor-compatible migrated Output archives");
            for (const auto& group : model.groups) Assert::IsTrue(group.name != "output");
            const auto& second = model.profiles.at("color.bt2020");
            Assert::AreEqual(std::string("limited"), second.settings.at("output_range"));
            Assert::AreEqual(std::string("2.2"), second.settings.at("output_gamma"));
            Assert::AreEqual(std::string("${width} > 1920"), second.when);
            Assert::IsTrue(config.HasSection("legacy_output.first_2"));
            Assert::IsTrue(config.HasSection("legacy_output.first_2_2"));
            Assert::AreEqual(std::string("retained"), config.GetSectionValues("legacy_output.first")->at("original"));
            {
                std::ofstream file(path);
                file << "[vprenderer.output.bad.nested]\noutput_range: limited\n";
            }
            Assert::IsTrue(config.Load(path));
            Assert::IsFalse(RendererProfileConfig::Read(config, model, error));
            DeleteFileA(path.c_str());
        }

        TEST_METHOD(StartupOwnershipAcceptsOldAndSavedOutputArchivesButRejectsUnknownSections)
        {
            char directory[MAX_PATH] = {};
            Assert::IsTrue(GetTempPathA(ARRAYSIZE(directory), directory) > 0);
            const std::string path = std::string(directory) + "VP0174-startup-compatibility.cfg";
            for (const char* section : {"vprenderer.output.Default", "legacy_output.default",
                "legacy_output", "legacy_output_2", "legacy_output.default_2"})
            {
                { std::ofstream file(path); file << "[vprenderer.color.Rec709]\noutput_gamma: 2.2\n["
                    << section << "]\noutput_range: limited\n"; }
                ConfigFile config;
                Assert::IsTrue(config.Load(path));
                std::string error;
                Assert::IsTrue(RendererProfileConfig::ValidateOwnedSections(config, error));
                RendererProfileConfig::Model model;
                Assert::IsTrue(RendererProfileConfig::Read(config, model, error));
            }
            // Only the reserved archive namespace is accepted, not arbitrary unknown owners.
            { std::ofstream file(path); file << "[unknown_settings]\nvalue: kept\n"; }
            ConfigFile config;
            Assert::IsTrue(config.Load(path));
            std::string error;
            Assert::IsFalse(RendererProfileConfig::ValidateOwnedSections(config, error));
            DeleteFileA(path.c_str());
        }

		TEST_METHOD(BackendInputSettingsRemainScoped)
		{
			char dir[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(MAX_PATH, dir) > 0);
			const std::string path = std::string(dir) + "vp0188-input.cfg";
			for (const char* key : { "video_conversion", "container_colorspace", "hdr_colorspace", "hdr_luminance" })
			{
				std::ofstream(path) << "[directshow]\n" << key << ": direct\n";
				ConfigFile config;
				Assert::IsTrue(config.Load(path));
				std::string value;
				Assert::IsTrue(BackendInputConfig::TryGet(config, false, key, value));
				Assert::AreEqual("direct", value.c_str());
				Assert::IsFalse(BackendInputConfig::TryGet(config, true, key, value));
				std::ofstream(path, std::ios::app) << "[general]\n" << key << ": shared\n";
				Assert::IsTrue(config.Load(path));
				Assert::IsTrue(BackendInputConfig::TryGet(config, true, key, value));
				Assert::AreEqual("shared", value.c_str());
				Assert::IsTrue(BackendInputConfig::TryGet(config, false, key, value));
				Assert::AreEqual("direct", value.c_str());
				std::ofstream(path, std::ios::app) << "[vprenderer.input_processing]\n" << key << ": vp\n";
				Assert::IsTrue(config.Load(path));
				Assert::IsTrue(BackendInputConfig::TryGet(config, true, key, value));
				Assert::AreEqual("vp", value.c_str());
			}
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(SharedRefreshPolicyDoesNotWarnAsLegacyRendererPolicy)
		{
			char dir[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(MAX_PATH, dir) > 0);
			const std::string path = std::string(dir) + "vp0188-refresh.cfg";
			std::ofstream(path) << "[general]\nswitch_refresh_rate: fullscreen_only\n";
			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			std::string error, value;
			std::vector<std::string> warnings;
			Assert::IsTrue(RendererConfigView(config).Validate(error, warnings));
			Assert::IsTrue(warnings.empty());
			Assert::IsTrue(RendererConfigView(config).TryGetPolicyString("switch_refresh_rate", value));
			Assert::AreEqual("fullscreen_only", value.c_str());
			std::ofstream(path, std::ios::app) << "output_diagnostics: true\n";
			Assert::IsTrue(config.Load(path));
			Assert::IsTrue(RendererConfigView(config).Validate(error, warnings));
			Assert::IsFalse(warnings.empty());
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(ProfileSnapshotsReuseAcceptedConfigurationUntilExplicitReload)
		{
			char dir[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(MAX_PATH, dir) > 0);
			const std::string path = std::string(dir) + "vp0188-snapshot.cfg";
			const std::string original = "[general]\npersist_profile_selection: false\n"
				"[vprenderer]\nquality: high\n";
			std::ofstream(path) << original;
			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			UnifiedProfileRuntime::Runtime runtime;
			std::string error;
			Assert::IsTrue(runtime.Initialize(config, {}, error));
			const auto accepted = runtime.GetSnapshot()->configuration;
			Assert::IsTrue(accepted != nullptr);
			const auto reads = ConfigFile::GetLoadCount();
			// Remove the file entirely: source/profile evaluation must not need it.
			DeleteFileA(path.c_str());
			for (int n = 0; n < 20; ++n)
			{
				UnifiedProfileRuntime::RefreshResult result;
				Assert::IsTrue(runtime.Refresh({}, result, error));
				Assert::IsTrue(result.snapshot->configuration == accepted);
				UnifiedProfileRuntime::SelectionResult selection;
				Assert::IsTrue(runtime.SelectKey("F4", {}, selection, error));
				Assert::IsTrue(selection.snapshot->configuration == accepted);
			}
			Assert::AreEqual(reads, ConfigFile::GetLoadCount());
			std::ofstream(path) << "[general]\npersist_profile_selection: false\n[vprenderer]\nquality: balanced\n";
			Assert::IsTrue(config.Load(path));
			UnifiedProfileRuntime::RefreshResult reload;
			Assert::IsTrue(runtime.Reload(config, {}, reload, error));
			Assert::IsTrue(reload.snapshot->configuration != accepted);
			std::string quality;
			Assert::IsTrue(reload.snapshot->configuration->TryGetString("vprenderer", "quality", quality));
			Assert::AreEqual("balanced", quality.c_str());
			const auto updated = reload.snapshot->configuration;
			std::ofstream(path) << "[vprenderer]\nquality: invalid-quality\n";
			Assert::IsTrue(config.Load(path));
			Assert::IsFalse(runtime.Reload(config, {}, reload, error));
			Assert::IsTrue(runtime.GetSnapshot()->configuration == updated);
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(VideoConversionOverrideAcceptsConfiguredDisabledValues)
		{
			VideoConversionOverride parsed =
				VideoConversionOverride::VIDEOCONVERSION_V210_TO_P010;
			Assert::IsTrue(TryParseVideoConversionOverride(TEXT("NONE"), parsed));
			Assert::IsTrue(parsed ==
				VideoConversionOverride::VIDEOCONVERSION_NONE);
			Assert::IsTrue(TryParseVideoConversionOverride(TEXT("off"), parsed));
			Assert::IsTrue(parsed ==
				VideoConversionOverride::VIDEOCONVERSION_NONE);
			Assert::IsTrue(TryParseVideoConversionOverride(
				TEXT("V210_TO_P010"), parsed));
			Assert::IsTrue(parsed ==
				VideoConversionOverride::VIDEOCONVERSION_V210_TO_P010);
			Assert::IsTrue(TryParseVideoConversionOverride(
				TEXT("uyvy_to_p010"), parsed));
			Assert::IsFalse(TryParseVideoConversionOverride(
				TEXT("NOT_A_CONVERSION"), parsed));
		}

		TEST_METHOD(ModernOperatorBuildIdentityUsesBranchForCleanBuildsAndCommitForDirtyBuilds)
		{
			Assert::AreEqual(std::wstring(L"v1.3.003-beta"),
				BuildIdentityPolicy::Format(
					L" v1.3.003-beta ", L"9a5dd0b",
					L"v1.1.016-beta-326-g9a5dd0b", false));
			Assert::AreEqual(std::wstring(L"ci/merge @ abc1234"),
				BuildIdentityPolicy::Format(L"ci/merge", L"abc1234", L"tag", true));
			Assert::AreEqual(std::wstring(L"v1.2.3-gabc1234"),
				BuildIdentityPolicy::Format(L"", L"abc1234",
					L"v1.2.3-gabc1234", false));
			Assert::AreEqual(std::wstring(L"v1.2.3-gabc1234 @ abc1234"),
				BuildIdentityPolicy::Format(L"", L"abc1234",
					L"v1.2.3-gabc1234", true));
			Assert::AreEqual(std::wstring(L"detached"),
				BuildIdentityPolicy::Format(L"", L"", L"", false));
		}

		TEST_METHOD(FullscreenActivationNeverStealsAnotherProcessForeground)
		{
			Assert::IsTrue(ConfigurationLiveApply::MayActivateFullscreen(
				42, 42, true));
			Assert::IsTrue(ConfigurationLiveApply::MayActivateFullscreen(
				42, 0, false));
			Assert::IsFalse(ConfigurationLiveApply::MayActivateFullscreen(
				42, 84, true));
			const auto editorPopup =
				ConfigurationLiveApply::ResolvePresentationFocus(42, 84, true);
			Assert::IsFalse(editorPopup.mayActivatePresentation);
			Assert::IsTrue(editorPopup.preserveForeground);
			Assert::IsFalse(editorPopup.consumeKeyboardMessage);
			const auto vpForeground =
				ConfigurationLiveApply::ResolvePresentationFocus(42, 42, true);
			Assert::IsTrue(vpForeground.mayActivatePresentation);
			Assert::IsFalse(vpForeground.preserveForeground);
			Assert::IsFalse(vpForeground.consumeKeyboardMessage);
			Assert::IsTrue(ConfigurationLiveApply::MayDispatchGlobalShortcut(
				42, 84, false));
			Assert::IsTrue(
				ConfigurationLiveApply::MayDispatchForegroundPresentationShortcut(
					true, true));
		}

		TEST_METHOD(ConfigurationEditorShortcutAlwaysStartsFreshReveal)
		{
			using Action = ConfigurationLiveApply::ConfigurationEditorToggleAction;
			Assert::IsTrue(Action::RevealOrActivate ==
				ConfigurationLiveApply::ResolveConfigurationEditorToggle(
					true, true, false));
			Assert::IsTrue(Action::RevealOrActivate ==
				ConfigurationLiveApply::ResolveConfigurationEditorToggle(
					true, false, false));
			Assert::IsTrue(Action::RevealOrActivate ==
				ConfigurationLiveApply::ResolveConfigurationEditorToggle(
					false, false, false));
			Assert::IsTrue(Action::RevealOrActivate ==
				ConfigurationLiveApply::ResolveConfigurationEditorToggle(
					false, false, true));
		}

		TEST_METHOD(ConfigurationEditorStaleHandleRediscoveryIsBounded)
		{
			Assert::IsTrue(ConfigurationLiveApply::
				ShouldRediscoverConfigurationEditor(true, 0, false));
			Assert::IsFalse(ConfigurationLiveApply::
				ShouldRediscoverConfigurationEditor(true, 0, true));
			Assert::IsFalse(ConfigurationLiveApply::
				ShouldRediscoverConfigurationEditor(true, 1, false));
			Assert::IsTrue(ConfigurationLiveApply::
				ConfigurationEditorRevealAcknowledged(true, 1));
			Assert::IsFalse(ConfigurationLiveApply::
				ConfigurationEditorRevealAcknowledged(true, 0));
			Assert::IsTrue(ConfigurationLiveApply::
				ConfigurationEditorToggleAction::RevealOrActivate ==
				ConfigurationLiveApply::ResolveConfigurationEditorToggle(
					true, false, true));
			Assert::IsFalse(ConfigurationLiveApply::
				ResolvePresentationFocus(42, 84, true).consumeKeyboardMessage);
		}

		TEST_METHOD(ConfigurationEditorRevealIntentSurvivesColdStartupTransitions)
		{
			using Outcome =
				ConfigurationLiveApply::ConfigurationEditorRevealOutcome;
			Assert::IsTrue(Outcome::Pending ==
				ConfigurationLiveApply::ResolveConfigurationEditorReveal(
					true, false, false, 1500, 20000));
			// A denied foreground fallback and arbitrary renderer/fullscreen
			// transitions do not alter the durable reveal state.
			Assert::IsTrue(Outcome::Pending ==
				ConfigurationLiveApply::ResolveConfigurationEditorReveal(
					true, false, false, 5000, 20000));
			Assert::IsTrue(ConfigurationLiveApply::
				ShouldRetryRevealForAssociation(true, true));
			Assert::IsTrue(Outcome::Complete ==
				ConfigurationLiveApply::ResolveConfigurationEditorReveal(
					true, true, true, 7000, 20000));
			Assert::IsTrue(Outcome::Expired ==
				ConfigurationLiveApply::ResolveConfigurationEditorReveal(
					true, false, false, 20000, 20000));
			Assert::IsTrue(Outcome::Expired ==
				ConfigurationLiveApply::ResolveConfigurationEditorReveal(
					true, false, false, 10, 20000, true));
		}

		TEST_METHOD(ConfigurationEditorActivationAckBreaksReverseCallbackCycle)
		{
			Assert::IsFalse(ConfigurationLiveApply::
				AssociationPublicationMayBlockActivateHandler());
			Assert::IsFalse(ConfigurationLiveApply::
				ShouldRetryConfigurationEditorActivate(
					true, true, 250, 1500, true));
			Assert::IsTrue(ConfigurationLiveApply::
				ShouldRetryConfigurationEditorActivate(
					true, true, 1500, 1500, true));
			Assert::IsTrue(ConfigurationLiveApply::
				ShouldRetryConfigurationEditorActivate(
					true, false, 0, 1500, true));
			Assert::IsFalse(ConfigurationLiveApply::
				ShouldRetryConfigurationEditorActivate(
					false, false, 0, 1500, true));
		}

		TEST_METHOD(SessionRendererSelectionSurvivesLifecyclePublication)
		{
			using Source =
				ConfigurationLiveApply::RendererPublicationSource;
			auto decision = ConfigurationLiveApply::ResolveRendererPublication(
				L"DirectShow - madVR", L"VP Renderer", L"DirectShow - madVR",
				false, true);
			Assert::AreEqual(std::wstring(L"VP Renderer"), decision.renderer);
			Assert::IsTrue(Source::SessionOverride == decision.source);

			decision = ConfigurationLiveApply::ResolveRendererPublication(
				L"VP Renderer", L"DirectShow - madVR", L"VP Renderer",
				false, true);
			Assert::AreEqual(std::wstring(L"DirectShow - madVR"),
				decision.renderer);
			Assert::IsTrue(Source::SessionOverride == decision.source);

			decision = ConfigurationLiveApply::ResolveRendererPublication(
				L"VP Renderer", L"DirectShow - madVR", L"DirectShow - madVR",
				false, false);
			Assert::AreEqual(std::wstring(L"DirectShow - madVR"),
				decision.renderer);
			Assert::IsTrue(Source::SessionOverride == decision.source);

			decision = ConfigurationLiveApply::ResolveRendererPublication(
				L"VP Renderer", L"DirectShow - madVR", L"DirectShow - madVR",
				true, true);
			Assert::AreEqual(std::wstring(L"VP Renderer"), decision.renderer);
			Assert::IsTrue(Source::SavedConfiguration == decision.source);

			decision = ConfigurationLiveApply::ResolveRendererPublication(
				L"VP Renderer", L"", L"DirectShow - madVR", false, false);
			Assert::AreEqual(std::wstring(L"DirectShow - madVR"),
				decision.renderer);
			Assert::IsTrue(Source::AcceptedRuntime == decision.source);
		}

		TEST_METHOD(GlobalShortcutPolicyAllowsBareKeysOutsideConfig)
		{
			Assert::IsTrue(ConfigurationLiveApply::MayDispatchGlobalShortcut(
				42, 84, false));
			Assert::IsFalse(ConfigurationLiveApply::MayDispatchGlobalShortcut(
				42, 42, false));
			Assert::IsFalse(ConfigurationLiveApply::MayDispatchGlobalShortcut(
				42, 84, true));
			Assert::IsTrue(
				ConfigurationLiveApply::MayDispatchBackgroundAccelerator(
					false, false, false));
			Assert::IsTrue(
				ConfigurationLiveApply::MayDispatchBackgroundAccelerator(
					true, false, false));
			Assert::IsTrue(
				ConfigurationLiveApply::MayDispatchBackgroundAccelerator(
					false, true, false));
			Assert::IsTrue(
				ConfigurationLiveApply::MayDispatchBackgroundAccelerator(
					false, false, true));
			Assert::IsTrue(ConfigurationLiveApply::ShortcutModifiersMatch(
				true, false, true, true, false, true));
			Assert::IsFalse(ConfigurationLiveApply::ShortcutModifiersMatch(
				true, false, true, true, false, false));
			Assert::IsTrue(ConfigurationLiveApply::MayDispatchInjectedShortcut(
				true, 42, 84));
			Assert::IsFalse(ConfigurationLiveApply::MayDispatchInjectedShortcut(
				false, 42, 84));
			Assert::IsFalse(ConfigurationLiveApply::MayDispatchInjectedShortcut(
				true, 42, 42));
		}

		TEST_METHOD(ModernBackgroundAndConfigurationModalPoliciesAreFailSafe)
		{
			Assert::IsTrue(
				ConfigurationLiveApply::ShouldEnableBackgroundShortcuts(true, false, false));
			Assert::IsFalse(
				ConfigurationLiveApply::ShouldEnableBackgroundShortcuts(false, false, false));
			Assert::IsFalse(
				ConfigurationLiveApply::ShouldEnableBackgroundShortcuts(true, true, false));
			Assert::IsFalse(
				ConfigurationLiveApply::ShouldEnableBackgroundShortcuts(true, false, true));
			Assert::IsTrue(ConfigurationLiveApply::ShouldRequestPresentationFocus(
				true, false, true));
			Assert::IsFalse(ConfigurationLiveApply::ShouldRequestPresentationFocus(
				false, false, true));
			Assert::IsFalse(ConfigurationLiveApply::ShouldRequestPresentationFocus(
				true, true, true));
			Assert::IsTrue(ConfigurationLiveApply::ShouldReturnPresentationFocus(
				true, true, true));
			Assert::IsFalse(ConfigurationLiveApply::ShouldReturnPresentationFocus(
				false, true, true));
			Assert::IsTrue(
				ConfigurationLiveApply::ShouldSuppressFullscreenTopmost(false, true, false));
			Assert::IsTrue(
				ConfigurationLiveApply::ShouldSuppressFullscreenTopmost(false, false, true));
			Assert::IsTrue(ConfigurationLiveApply::MayEnterConfigurationModal(
				true, false, 84, 84));
			Assert::IsFalse(ConfigurationLiveApply::MayEnterConfigurationModal(
				true, false, 84, 42));
			Assert::IsFalse(ConfigurationLiveApply::MayEnterConfigurationModal(
				true, true, 84, 84));
			Assert::IsTrue(ConfigurationLiveApply::IsDuplicateBackgroundShortcut(
				33200, 33200, 100, 250));
			Assert::IsFalse(ConfigurationLiveApply::IsDuplicateBackgroundShortcut(
				33200, 33201, 100, 250));
			Assert::IsFalse(ConfigurationLiveApply::IsDuplicateBackgroundShortcut(
				33200, 33200, 251, 250));
			Assert::IsTrue(
				ConfigurationLiveApply::MayDispatchWhileConfigurationModal(
					true, true));
			Assert::IsTrue(
				ConfigurationLiveApply::MayDispatchWhileConfigurationModal(
					true, false));
			Assert::IsFalse(
				ConfigurationLiveApply::ShouldPromoteFullscreenAfterLiveFrame(
					true, true, false, false));
			Assert::IsTrue(
				ConfigurationLiveApply::ShouldPromoteFullscreenAfterLiveFrame(
					true, true, true, false));
			Assert::IsFalse(
				ConfigurationLiveApply::ShouldPromoteFullscreenAfterLiveFrame(
					true, true, true, true));
			Assert::IsTrue(
				ConfigurationLiveApply::ShouldRecreateFullscreenHostForBackendHandoff(
					true, false, true, true, false));
			Assert::IsFalse(
				ConfigurationLiveApply::ShouldRecreateFullscreenHostForBackendHandoff(
					true, true, true, true, false));
		}

		TEST_METHOD(AlphaHostReconstructionRevealsOnlyCurrentGenerationAndTarget)
		{
			using ConfigurationLiveApply::
				ShouldRetireWaitingSurfaceAfterLiveFrame;
			constexpr uintptr_t windowedTarget = 0x1001;
			constexpr uintptr_t fullscreenTarget = 0x2002;

			Assert::IsFalse(ShouldRetireWaitingSurfaceAfterLiveFrame(
				3, windowedTarget, 4, fullscreenTarget, 4, fullscreenTarget,
				true, true, true, false, false));
			Assert::IsFalse(ShouldRetireWaitingSurfaceAfterLiveFrame(
				4, windowedTarget, 4, fullscreenTarget, 4, fullscreenTarget,
				true, true, true, false, false));
			Assert::IsTrue(ShouldRetireWaitingSurfaceAfterLiveFrame(
				4, fullscreenTarget, 4, fullscreenTarget, 4, fullscreenTarget,
				true, true, true, false, false));

			// Editor visibility suppresses focus promotion, never retirement of a
			// verified current waiting surface.
			Assert::IsTrue(ShouldRetireWaitingSurfaceAfterLiveFrame(
				4, fullscreenTarget, 4, fullscreenTarget, 4, fullscreenTarget,
				true, true, true, false, true));
			Assert::IsFalse(
				ConfigurationLiveApply::ShouldPromoteFullscreenAfterLiveFrame(
					true, true, true, true));

			// The inverse fullscreen-to-windowed reconstruction uses the same
			// generation/target contract.
			Assert::IsFalse(ShouldRetireWaitingSurfaceAfterLiveFrame(
				4, fullscreenTarget, 5, windowedTarget, 5, windowedTarget,
				true, true, true, false, false));
			Assert::IsTrue(ShouldRetireWaitingSurfaceAfterLiveFrame(
				5, windowedTarget, 5, windowedTarget, 5, windowedTarget,
				true, true, true, false, false));
		}

#if 0
		TEST_METHOD(ConfigurationEditorPresentationLeaseUsesActualWindowZOrder)
		{
			struct Windows
			{
				HWND host = nullptr;
				HWND editor = nullptr;
				HWND popup = nullptr;
				~Windows()
				{
					if (popup) DestroyWindow(popup);
					if (editor) DestroyWindow(editor);
					if (host) DestroyWindow(host);
				}
			} windows;
			windows.host = CreateWindowExW(WS_EX_TOPMOST, L"STATIC",
				L"VP fullscreen test host", WS_POPUP | WS_VISIBLE,
				0, 0, 320, 180, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
			windows.editor = CreateWindowExW(0, L"STATIC",
				L"VP configuration test editor", WS_POPUP | WS_VISIBLE,
				16, 16, 160, 90, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
			Assert::IsNotNull(windows.host);
			Assert::IsNotNull(windows.editor);
			windows.popup = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC",
				L"VP configuration combo popup", WS_POPUP | WS_VISIBLE,
				32, 32, 120, 80, windows.editor, nullptr,
				GetModuleHandleW(nullptr), nullptr);
			Assert::IsNotNull(windows.popup);
			std::vector<RECT> monitorRects;
			EnumDisplayMonitors(nullptr, nullptr,
				[](HMONITOR, HDC, LPRECT rect, LPARAM context) -> BOOL
				{
					reinterpret_cast<std::vector<RECT>*>(context)->push_back(*rect);
					return TRUE;
				}, reinterpret_cast<LPARAM>(&monitorRects));
			if (monitorRects.size() > 1)
			{
				const RECT& second = monitorRects[1];
				SetWindowPos(windows.host, nullptr, second.left, second.top,
					320, 180, SWP_NOACTIVATE | SWP_NOZORDER);
			}
			RECT hostRectBefore = {};
			GetWindowRect(windows.host, &hostRectBefore);
			const LONG_PTR hostStyleBefore =
				GetWindowLongPtrW(windows.host, GWL_STYLE);
			constexpr bool fullscreenRequested = true;
			constexpr uint32_t rendererGeneration = 17;
			const uintptr_t selectedTarget = ConfigurationLiveApply::
				SelectConfigurationEditorPresentationTarget(true,
					reinterpret_cast<uintptr_t>(windows.host), 0, 0);
			Assert::AreEqual(reinterpret_cast<uintptr_t>(windows.host),
				selectedTarget);
			Assert::AreEqual(
				reinterpret_cast<uintptr_t>(MonitorFromWindow(windows.host,
					MONITOR_DEFAULTTONEAREST)),
				reinterpret_cast<uintptr_t>(MonitorFromWindow(
					reinterpret_cast<HWND>(selectedTarget),
					MONITOR_DEFAULTTONEAREST)));
			Assert::IsTrue(ConfigurationLiveApply::
				IsValidatedPresentationTargetProcess(42, 42, true));
			Assert::IsFalse(ConfigurationLiveApply::
				IsValidatedPresentationTargetProcess(42, 84, true));
			Assert::IsFalse(ConfigurationLiveApply::
				ConfigurationEditorRuntimeUsesRecurringLease());
			Assert::IsTrue(ConfigurationLiveApply::
				ShouldRequestConfigurationEditorOneShotReassert(true, true));
			Assert::IsFalse(ConfigurationLiveApply::
				ShouldRequestConfigurationEditorOneShotReassert(false, true));
			Assert::IsFalse(ConfigurationLiveApply::
				ShouldRequestConfigurationEditorOneShotReassert(true, false));
			SetActiveWindow(windows.editor);
			const bool editorBecameForeground =
				SetForegroundWindow(windows.editor) != FALSE;

			Assert::IsTrue(ConfigurationEditorZOrder::Apply(
				windows.host, windows.editor));
			Assert::AreEqual(reinterpret_cast<uintptr_t>(windows.editor),
				reinterpret_cast<uintptr_t>(GetActiveWindow()));
			if (editorBecameForeground)
				Assert::AreEqual(reinterpret_cast<uintptr_t>(windows.editor),
					reinterpret_cast<uintptr_t>(GetForegroundWindow()));
			Assert::IsTrue(ConfigurationLiveApply::
				ShouldRestoreConfigurationEditorForeground(true, 42, 42));
			Assert::IsFalse(ConfigurationLiveApply::
				ShouldRestoreConfigurationEditorForeground(true, 42, 84));
			Assert::IsTrue(ConfigurationEditorZOrder::IsAbove(
				windows.editor, windows.host));
			Assert::IsTrue((GetWindowLongPtrW(
				windows.editor, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0);
			Assert::IsTrue((GetWindowLongPtrW(
				windows.host, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0);
			RECT hostRectAfter = {};
			GetWindowRect(windows.host, &hostRectAfter);
			Assert::IsTrue(EqualRect(&hostRectBefore, &hostRectAfter) != FALSE);
			Assert::AreEqual(hostStyleBefore,
				GetWindowLongPtrW(windows.host, GWL_STYLE));
			Assert::IsTrue(fullscreenRequested);
			Assert::AreEqual<uint32_t>(17, rendererGeneration);

			// A same-process combo popup owns Config interaction. Lease maintenance
			// must not collapse it back to the main window; only a VP foreground
			// takeover causes the main editor to be reasserted.
			SetActiveWindow(windows.popup);
			const LONG_PTR editorExStyleBeforeWatchdog =
				GetWindowLongPtrW(windows.editor, GWL_EXSTYLE);
			const LONG_PTR popupExStyleBeforeWatchdog =
				GetWindowLongPtrW(windows.popup, GWL_EXSTYLE);
			const bool popupAboveEditorBeforeWatchdog =
				ConfigurationEditorZOrder::IsAbove(
					windows.popup, windows.editor);
			for (int tick = 0; tick < 5; ++tick)
			{
				Assert::IsTrue(ConfigurationEditorZOrder::
					MaintainPresentationHost(windows.host));
			}
			Assert::AreEqual(reinterpret_cast<uintptr_t>(windows.popup),
				reinterpret_cast<uintptr_t>(GetActiveWindow()));
			Assert::AreEqual(editorExStyleBeforeWatchdog,
				GetWindowLongPtrW(windows.editor, GWL_EXSTYLE));
			Assert::AreEqual(popupExStyleBeforeWatchdog,
				GetWindowLongPtrW(windows.popup, GWL_EXSTYLE));
			Assert::AreEqual(popupAboveEditorBeforeWatchdog,
				ConfigurationEditorZOrder::IsAbove(
					windows.popup, windows.editor));
			SetActiveWindow(windows.host);
			Assert::IsTrue(ConfigurationLiveApply::
				ShouldRestoreConfigurationEditorForeground(true, 42, 42));
			SetActiveWindow(windows.editor);
			Assert::AreEqual(reinterpret_cast<uintptr_t>(windows.editor),
				reinterpret_cast<uintptr_t>(GetActiveWindow()));

			// Simulate renderer reconstruction or the delayed fullscreen pass
			// attempting to reassert the presentation host.
			SetWindowPos(windows.host, HWND_TOPMOST, 0, 0, 0, 0,
				SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
			Assert::IsTrue(ConfigurationEditorZOrder::Apply(
				windows.host, windows.editor));
			Assert::IsTrue(ConfigurationEditorZOrder::IsAbove(
				windows.editor, windows.host));
			Assert::AreEqual(reinterpret_cast<uintptr_t>(windows.editor),
				reinterpret_cast<uintptr_t>(GetActiveWindow()));
			if (editorBecameForeground)
				Assert::AreEqual(reinterpret_cast<uintptr_t>(windows.editor),
					reinterpret_cast<uintptr_t>(GetForegroundWindow()));

			ShowWindow(windows.host, SW_MINIMIZE);
			Assert::IsFalse(ConfigurationLiveApply::
				ShouldExecuteDeferredPresentationActivation(
					true, true, true, true, true, true));
			ShowWindow(windows.editor, SW_HIDE);
			Assert::IsTrue(ConfigurationLiveApply::
				ShouldExecuteDeferredPresentationActivation(
					true, false, true, true, true, true));
			ShowWindow(windows.host, SW_RESTORE);
			SetActiveWindow(windows.host);
			Assert::AreEqual(reinterpret_cast<uintptr_t>(windows.host),
				reinterpret_cast<uintptr_t>(GetActiveWindow()));
			Assert::IsFalse(ConfigurationLiveApply::
				ShouldExecuteDeferredPresentationActivation(
					false, false, true, true, true, true));

			Assert::IsTrue(ConfigurationEditorZOrder::Release(windows.editor));
			Assert::IsFalse((GetWindowLongPtrW(
				windows.editor, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0);
			RECT hostRectAfterHide = {};
			GetWindowRect(windows.host, &hostRectAfterHide);
			Assert::IsTrue(EqualRect(&hostRectBefore, &hostRectAfterHide) != FALSE);
			Assert::AreEqual(hostStyleBefore,
				GetWindowLongPtrW(windows.host, GWL_STYLE));
			Assert::IsTrue((GetWindowLongPtrW(
				windows.host, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0);
			Assert::AreEqual<uint32_t>(17, rendererGeneration);
		}
#endif

		TEST_METHOD(ConfigurationEditorUsesNativeOwnerWithoutRuntimePolling)
		{
			struct Windows
			{
				HWND host = nullptr;
				HWND editor = nullptr;
				HWND popup = nullptr;
				~Windows()
				{
					if (popup) DestroyWindow(popup);
					if (editor) DestroyWindow(editor);
					if (host) DestroyWindow(host);
				}
			} windows;
			windows.host = CreateWindowExW(WS_EX_TOPMOST, L"STATIC",
				L"VP presentation owner", WS_POPUP | WS_VISIBLE,
				0, 0, 320, 180, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
			windows.editor = CreateWindowExW(0, L"STATIC", L"Config",
				WS_POPUP | WS_VISIBLE, 16, 16, 160, 90,
				nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
			Assert::IsNotNull(windows.host);
			Assert::IsNotNull(windows.editor);
			SetWindowLongPtrW(windows.editor, GWLP_HWNDPARENT,
				reinterpret_cast<LONG_PTR>(windows.host));
			windows.popup = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC",
				L"Config combo", WS_POPUP | WS_VISIBLE, 32, 32, 120, 80,
				windows.editor, nullptr, GetModuleHandleW(nullptr), nullptr);
			Assert::IsNotNull(windows.popup);

			Assert::AreEqual(reinterpret_cast<uintptr_t>(windows.host),
				reinterpret_cast<uintptr_t>(GetWindow(windows.editor, GW_OWNER)));
			Assert::AreEqual(reinterpret_cast<uintptr_t>(windows.editor),
				reinterpret_cast<uintptr_t>(GetWindow(windows.popup, GW_OWNER)));
			Assert::IsFalse(ConfigurationLiveApply::
				ConfigurationEditorRuntimeUsesRecurringLease());

			RECT hostBefore = {};
			GetWindowRect(windows.host, &hostBefore);
			const LONG_PTR hostStyle = GetWindowLongPtrW(windows.host, GWL_STYLE);
			const LONG_PTR editorExStyle =
				GetWindowLongPtrW(windows.editor, GWL_EXSTYLE);
			const LONG_PTR popupExStyle =
				GetWindowLongPtrW(windows.popup, GWL_EXSTYLE);
			SetActiveWindow(windows.popup);
			for (int formerWatchdogTick = 0; formerWatchdogTick < 5;
				++formerWatchdogTick)
			{
				// Native-owner architecture intentionally performs no runtime call.
			}
			Assert::AreEqual(reinterpret_cast<uintptr_t>(windows.popup),
				reinterpret_cast<uintptr_t>(GetActiveWindow()));
			Assert::AreEqual(editorExStyle,
				GetWindowLongPtrW(windows.editor, GWL_EXSTYLE));
			Assert::AreEqual(popupExStyle,
				GetWindowLongPtrW(windows.popup, GWL_EXSTYLE));
			RECT hostAfter = {};
			GetWindowRect(windows.host, &hostAfter);
			Assert::IsTrue(EqualRect(&hostBefore, &hostAfter) != FALSE);
			Assert::AreEqual(hostStyle,
				GetWindowLongPtrW(windows.host, GWL_STYLE));
			Assert::AreEqual(reinterpret_cast<uintptr_t>(windows.host),
				ConfigurationLiveApply::SelectConfigurationEditorPresentationTarget(
					true, reinterpret_cast<uintptr_t>(windows.host), 0, 0));
			Assert::IsTrue(ConfigurationLiveApply::
				IsValidatedPresentationTargetProcess(42, 42, true));
			Assert::IsFalse(ConfigurationLiveApply::
				IsValidatedPresentationTargetProcess(42, 84, true));
		}

		TEST_METHOD(ConfigurationBoundaryDefersRendererForNewerCaptureState)
		{
			Assert::IsTrue(ConfigurationLiveApply::
				MayConstructRendererAfterConfigurationBoundary(41, 41));
			Assert::IsFalse(ConfigurationLiveApply::
				MayConstructRendererAfterConfigurationBoundary(41, 42));
			Assert::IsFalse(ConfigurationLiveApply::
				MayConstructRendererAfterConfigurationBoundary(0, 1));
		}

		TEST_METHOD(ConfigurationEditorOwnerSurvivesMissingOrChangingRenderer)
		{
			constexpr uintptr_t host = 0x1000;
			Assert::AreEqual(static_cast<uintptr_t>(0), ConfigurationLiveApply::
				SelectConfigurationEditorNativeOwner(host, 0));
			Assert::AreEqual(static_cast<uintptr_t>(0), ConfigurationLiveApply::
				SelectConfigurationEditorNativeOwner(host, 0x2000));
			Assert::AreEqual(static_cast<uintptr_t>(0), ConfigurationLiveApply::
				SelectConfigurationEditorNativeOwner(host, 0x3000));
		}

		TEST_METHOD(FreshRendererConsumesLatchedRestartIntent)
		{
			Assert::IsTrue(ConfigurationLiveApply::
				ShouldConsumeRestartForFreshRenderer(false, true));
			Assert::IsFalse(ConfigurationLiveApply::
				ShouldConsumeRestartForFreshRenderer(true, true));
			Assert::IsFalse(ConfigurationLiveApply::
				ShouldConsumeRestartForFreshRenderer(false, false));
		}

        TEST_METHOD(FrameOffsetAutoAndOmissionUseStableDefault)
        {
            for (const char* raw : { "", "auto", "0", "90", "135" })
            {
                bool automatic = false;
                int ms = -1;
                Assert::IsTrue(ConfigurationLiveApply::ParseFrameOffset(raw, automatic, ms));
                const bool isAuto = std::string(raw).empty() || std::string(raw) == "auto";
                Assert::AreEqual(isAuto, automatic);
                Assert::AreEqual(isAuto ? 90 : std::stoi(raw), ms);
            }
            Assert::AreEqual(90, ConfigurationLiveApply::AutomaticFrameOffsetMs(false));
            Assert::AreEqual(0, ConfigurationLiveApply::AutomaticFrameOffsetMs(true));
            for (const char* raw : { "-1", "90oops", "2147483648" })
            {
                bool automatic = true; int ms = 90;
                Assert::IsFalse(ConfigurationLiveApply::ParseFrameOffset(raw, automatic, ms));
                Assert::IsTrue(automatic); Assert::AreEqual(90, ms);
            }
        }

        TEST_METHOD(NamedBaseIdentityAndRootCollision)
        {
            for (const char* root : { "vprenderer", "vprenderer.color" })
            {
                CachedConfigTestFile file;
                const std::string setting = std::string(root) == "vprenderer" ? "quality: fast\n" : "output_range: limited\n";
                std::ofstream(file.path) << "[" << root << ".BaSe]\n" << setting
                    << "[" << root << ".Child]\n" << setting;
                ConfigFile config; Assert::IsTrue(config.Load(file.path));
                RendererProfileConfig::Model model; std::string error;
                Assert::IsTrue(RendererProfileConfig::Read(config, model, error), std::wstring(error.begin(),error.end()).c_str());
                Assert::AreEqual((std::string(root)+".base").c_str(),
                    ActiveProfileStatus::SectionFor(root, "base", &config).c_str());
                Assert::AreEqual((std::string(root)+".base").c_str(),
                    ProfileSectionIdentity::Resolve(config,root,"BASE").c_str());
                std::ofstream(file.path) << "[" << root << "]\n" << setting << "[" << root << ".Base]\n" << setting;
                Assert::IsTrue(config.Load(file.path, ConfigFile::ReadPolicy::Fresh));
                Assert::IsFalse(RendererProfileConfig::Read(config, model, error));
                Assert::IsTrue(error.find("rename") != std::string::npos);
            }
        }

        TEST_METHOD(PpmNumericSentinelDoesNotEnableAutomaticMode)
        {
            for (const char* raw : { "auto", "999999", "0", "-12" })
            {
                CachedConfigTestFile file;
                std::ofstream(file.path) << "[directshow.ppm]\nppm: " << raw << "\n";
                ConfigFile config; Assert::IsTrue(config.Load(file.path));
                PPMCorrectionLoader loader; Assert::IsTrue(loader.LoadCorrections(config));
                for (double rate : { 23.976, 50.0, 59.94 })
                {
                    const bool automatic = std::string(raw) == "auto";
                    Assert::AreEqual(automatic, loader.IsAutomatic(rate));
                    Assert::AreEqual(automatic ? 0 : std::stoi(raw), loader.GetPPMCorrection(rate));
                }
                loader.Clear(); Assert::IsFalse(loader.IsAutomatic(60));
            }
        }

		TEST_METHOD(OmittedHardwareSelectionsUseFirstDiscoveredValues)
		{
			Assert::IsTrue(ConfigurationLiveApply::
				ShouldSelectFirstDiscoveredValue(false, -1, 2));
			Assert::IsFalse(ConfigurationLiveApply::
				ShouldSelectFirstDiscoveredValue(true, -1, 2));
			Assert::IsFalse(ConfigurationLiveApply::
				ShouldSelectFirstDiscoveredValue(false, 0, 2));
			Assert::IsFalse(ConfigurationLiveApply::
				ShouldSelectFirstDiscoveredValue(false, -1, 0));
		}

		TEST_METHOD(FailedReloadRestoresAcceptedRendererSelection)
		{
			Assert::IsTrue(ConfigurationLiveApply::
				ShouldRestoreAcceptedRendererAfterReload(false, true, true));
			Assert::IsFalse(ConfigurationLiveApply::
				ShouldRestoreAcceptedRendererAfterReload(true, true, true));
			Assert::IsFalse(ConfigurationLiveApply::
				ShouldRestoreAcceptedRendererAfterReload(false, false, true));
			Assert::IsFalse(ConfigurationLiveApply::
				ShouldRestoreAcceptedRendererAfterReload(false, true, false));
		}

		TEST_METHOD(ShortcutTableStagesWithoutRendererRestart)
		{
			Assert::IsTrue(ConfigurationLiveApply::
				ShouldStageShortcutTable(true, false));
			Assert::IsTrue(ConfigurationLiveApply::
				ShouldStageShortcutTable(false, true));
			Assert::IsFalse(ConfigurationLiveApply::
				ShouldStageShortcutTable(false, false));
		}

		TEST_METHOD(ConfigurationPublicationPreservesTransientPresentation)
		{
			const auto windowedVideoOnly = ConfigurationLiveApply::
				PreserveSessionPresentation(true, false);
			Assert::IsTrue(windowedVideoOnly.videoOnly);
			Assert::IsFalse(windowedVideoOnly.fullscreen);

			const auto fullscreenWithUi = ConfigurationLiveApply::
				PreserveSessionPresentation(false, true);
			Assert::IsFalse(fullscreenWithUi.videoOnly);
			Assert::IsTrue(fullscreenWithUi.fullscreen);
			Assert::IsFalse(ConfigurationLiveApply::
				SessionPresentationControlIsPersistent());
		}

		TEST_METHOD(FullscreenToggleUsesRequestedAndEffectiveState)
		{
			using Action = ConfigurationLiveApply::FullscreenToggleAction;
			using Direction = ConfigurationLiveApply::
				FullscreenTransitionDirection;
			const auto pendingRequest = ConfigurationLiveApply::
				ResolveFullscreenToggle(true, false, Direction::None);
			const auto pendingEnter = ConfigurationLiveApply::
				ResolveFullscreenToggle(true, false, Direction::Entering);
			const auto pendingExit = ConfigurationLiveApply::
				ResolveFullscreenToggle(false, false, Direction::Exiting);
			const auto active = ConfigurationLiveApply::
				ResolveFullscreenToggle(true, true, Direction::None);
			const auto inactive = ConfigurationLiveApply::
				ResolveFullscreenToggle(false, false, Direction::None);
			Assert::IsTrue(pendingRequest == Action::ExitFullscreen);
			Assert::IsTrue(pendingEnter == Action::CancelPending);
			Assert::IsTrue(pendingExit == Action::EnterFullscreen);
			Assert::IsTrue(active == Action::ExitFullscreen);
			Assert::IsTrue(inactive == Action::EnterFullscreen);
			Assert::IsFalse(ConfigurationLiveApply::
				FullscreenRequestedAfterToggle(pendingEnter));
			Assert::IsFalse(ConfigurationLiveApply::
				FullscreenRequestedAfterToggle(active));
			Assert::IsTrue(ConfigurationLiveApply::
				FullscreenRequestedAfterToggle(inactive));
			Assert::IsFalse(ConfigurationLiveApply::
				EffectiveFullscreenToggleActive(true, false));
			Assert::IsTrue(ConfigurationLiveApply::
				EffectiveFullscreenToggleActive(false, true));
			Assert::IsFalse(ConfigurationLiveApply::
				EffectiveFullscreenToggleActive(false, false));
		}

		TEST_METHOD(RightAltFullscreenAndModifiedEnterAreFailSafe)
		{
			Assert::IsTrue(ConfigurationLiveApply::
				FullscreenShortcutModifiersMatch(
					false, true, false, false, true, false, false));
			Assert::IsTrue(ConfigurationLiveApply::
				FullscreenShortcutModifiersMatch(
					false, true, false, true, true, false, true));
			Assert::IsFalse(ConfigurationLiveApply::
				FullscreenShortcutModifiersMatch(
					false, true, false, true, true, false, false));
			Assert::IsTrue(ConfigurationLiveApply::
				FullscreenShortcutModifiersMatch(
					true, true, false, true, true, false, true));
			Assert::IsFalse(ConfigurationLiveApply::
				FullscreenShortcutModifiersMatch(
					false, true, true, true, true, false, true));

			Assert::IsTrue(ConfigurationLiveApply::
				ShouldConsumeUnmatchedModifiedEnter(
					true, 0x0d, true, true, false));
			Assert::IsTrue(ConfigurationLiveApply::
				ShouldConsumeUnmatchedModifiedEnter(
					true, 0x0d, false, false, true));
			Assert::IsFalse(ConfigurationLiveApply::
				ShouldConsumeUnmatchedModifiedEnter(
					true, 0x0d, false, false, false));
			Assert::IsFalse(ConfigurationLiveApply::
				ShouldConsumeUnmatchedModifiedEnter(
					false, 0x0d, true, true, false));
			Assert::IsFalse(ConfigurationLiveApply::
				ShouldConsumeUnmatchedModifiedEnter(
					true, 'R', true, true, false));
		}

		TEST_METHOD(VideoOnlyRetainsForegroundEscapeShortcuts)
		{
			Assert::AreEqual(static_cast<int>('U'), static_cast<int>(
				ConfigurationLiveApply::VideoOnlyToggleDefaultKey));
			Assert::AreEqual(0x0c, static_cast<int>(
				ConfigurationLiveApply::VideoOnlyToggleDefaultModifiers));
			Assert::AreEqual(0x0d, static_cast<int>(
				ConfigurationLiveApply::ViewToggleDefaultKey));
			Assert::AreEqual(0x10, static_cast<int>(
				ConfigurationLiveApply::ViewToggleDefaultModifiers));
			Assert::IsTrue(ConfigurationLiveApply::
				MayDispatchForegroundPresentationShortcut(true, true));
			Assert::IsFalse(ConfigurationLiveApply::
				MayDispatchForegroundPresentationShortcut(false, true));
		}

		TEST_METHOD(WindowCloseAlwaysAdvancesSafeShutdown)
		{
			Assert::IsTrue(ApplicationShutdownPolicy::
				IsCloseSystemCommand(0xf060));
			Assert::IsTrue(ApplicationShutdownPolicy::
				IsCloseSystemCommand(0xf061));
			Assert::IsFalse(ApplicationShutdownPolicy::
				IsCloseSystemCommand(0xf020));
			Assert::IsTrue(ApplicationShutdownPolicy::
				MayFinalizeCaptureAfterStopReturns(true, true));
			Assert::IsFalse(ApplicationShutdownPolicy::
				MayFinalizeCaptureAfterStopReturns(false, true));
			Assert::IsFalse(ApplicationShutdownPolicy::
				MayFinalizeCaptureAfterStopReturns(true, false));

			using Source = ApplicationShutdownPolicy::CloseSource;
			using Lifecycle = ApplicationShutdownPolicy::Lifecycle;
			for (const Source source : {
				Source::MainDialog, Source::OperatorView,
				Source::WindowedVideoHost, Source::FullscreenHost,
				Source::RendererSurface, Source::StatsOverlay,
				Source::OwnedTopLevel })
			{
				for (const Lifecycle lifecycle : {
					Lifecycle::Running, Lifecycle::StoppingRenderer,
					Lifecycle::RetiringRenderer, Lifecycle::Terminating })
				{
					const auto decision = ApplicationShutdownPolicy::
						ResolveClose(source, lifecycle);
					Assert::IsTrue(decision.routeToCoordinator);
					Assert::IsTrue(decision.consumeOriginal);
					Assert::IsTrue(decision.preserveSourceSurface);
					Assert::AreEqual(
						lifecycle == Lifecycle::Terminating,
						decision.advanceExistingTermination);
				}
			}
			Assert::IsTrue(ApplicationShutdownPolicy::
				IsAltF4(0x0104, 0x73, true));
			Assert::IsFalse(ApplicationShutdownPolicy::
				IsAltF4(0x0104, 0x73, false));
			Assert::IsFalse(ApplicationShutdownPolicy::
				IsAltF4(0x0104, 'R', true));
		}

		TEST_METHOD(ApplicationInterfaceDefaultsToModern)
		{
			const auto selection = ApplicationInterface::Resolve(
				false, {}, {});
			Assert::IsTrue(selection.mode == ApplicationInterface::Mode::Modern);
			Assert::IsTrue(selection.source ==
				ApplicationInterface::Source::DefaultModern);
			Assert::IsTrue(selection.warning.empty());
		}

		TEST_METHOD(ApplicationInterfaceConfigurationSelectsEitherUi)
		{
			const auto classic = ApplicationInterface::Resolve(false, {},
				ApplicationInterface::ParsePreference(
					true, " CLASSIC ", "configured"));
			const auto modern = ApplicationInterface::Resolve(false, {},
				ApplicationInterface::ParsePreference(
					true, "MoDeRn", "configured"));
			Assert::IsTrue(classic.mode == ApplicationInterface::Mode::Classic);
			Assert::IsTrue(modern.mode == ApplicationInterface::Mode::Modern);
			Assert::IsTrue(modern.source ==
				ApplicationInterface::Source::Configuration);
		}

		TEST_METHOD(ApplicationInterfaceCommandLineOverridesConfiguration)
		{
			const auto commandLine = ApplicationInterface::ParseCommandLine(
				{ L"VideoProcessor.exe", L"/InTeRfAcE", L"modern" });
			const auto configuration = ApplicationInterface::ParsePreference(
				true, "classic", "configured");
			const auto selection = ApplicationInterface::Resolve(
				false, commandLine, configuration);
			Assert::IsTrue(selection.mode == ApplicationInterface::Mode::Modern);
			Assert::IsTrue(selection.source ==
				ApplicationInterface::Source::CommandLine);
		}

		TEST_METHOD(ApplicationInterfaceInvalidCommandLineFallsBackToConfiguration)
		{
			const auto commandLine = ApplicationInterface::ParseCommandLine(
				{ L"VideoProcessor.exe", L"/interface", L"future" });
			const auto configuration = ApplicationInterface::ParsePreference(
				true, "modern", "configured");
			const auto selection = ApplicationInterface::Resolve(
				false, commandLine, configuration);
			Assert::IsTrue(selection.mode == ApplicationInterface::Mode::Modern);
			Assert::IsTrue(selection.source ==
				ApplicationInterface::Source::Configuration);
			Assert::IsTrue(selection.warning.find("expected classic or modern") !=
				std::string::npos);
		}

		TEST_METHOD(ApplicationInterfaceMissingCommandLineValueFallsBackToModern)
		{
			const auto commandLine = ApplicationInterface::ParseCommandLine(
				{ L"VideoProcessor.exe", L"/interface", L"/fullscreen" });
			const auto selection = ApplicationInterface::Resolve(
				false, commandLine, {});
			Assert::IsTrue(selection.mode == ApplicationInterface::Mode::Modern);
			Assert::IsTrue(selection.warning.find("missing value") !=
				std::string::npos);
		}

		TEST_METHOD(ApplicationInterfaceNoUiAlwaysWins)
		{
			const auto commandLine = ApplicationInterface::ParseCommandLine(
				{ L"VideoProcessor.exe", L"/interface", L"modern" });
			const auto selection = ApplicationInterface::Resolve(
				true, commandLine, ApplicationInterface::ParsePreference(
					true, "classic", "configured"));
			Assert::IsTrue(selection.mode == ApplicationInterface::Mode::None);
			Assert::IsTrue(selection.source == ApplicationInterface::Source::NoUi);
		}

		TEST_METHOD(ApplicationInterfaceValuesAreCaseInsensitiveAndTrimmed)
		{
			const auto classic = ApplicationInterface::ParsePreference(
				true, "  ClAsSiC\t", "configured");
			const auto modern = ApplicationInterface::ParseCommandLine(
				{ L"VideoProcessor.exe", L"/INTERFACE", L"MoDeRn" });
			Assert::IsTrue(classic.valid);
			Assert::IsTrue(classic.mode == ApplicationInterface::Mode::Classic);
			Assert::IsTrue(modern.valid);
			Assert::IsTrue(modern.mode == ApplicationInterface::Mode::Modern);
		}

		TEST_METHOD(ApplicationInterfaceDuplicateOptionWarnsAndUsesConfiguration)
		{
			const auto commandLine = ApplicationInterface::ParseCommandLine(
				{ L"VideoProcessor.exe", L"/interface", L"modern",
				  L"/interface", L"classic" });
			const auto selection = ApplicationInterface::Resolve(false,
				commandLine, ApplicationInterface::ParsePreference(
					true, "modern", "configured"));
			Assert::IsFalse(commandLine.valid);
			Assert::IsTrue(selection.mode == ApplicationInterface::Mode::Modern);
			Assert::IsTrue(selection.source ==
				ApplicationInterface::Source::Configuration);
			Assert::IsFalse(selection.warning.empty());
		}

		TEST_METHOD(ApplicationInterfaceNoUiSuppressesInvalidSelection)
		{
			const auto commandLine = ApplicationInterface::ParseCommandLine(
				{ L"VideoProcessor.exe", L"/interface", L"future" });
			const auto selection = ApplicationInterface::Resolve(true,
				commandLine, ApplicationInterface::ParsePreference(
					true, "modern", "configured"));
			Assert::IsTrue(selection.mode == ApplicationInterface::Mode::None);
			Assert::IsTrue(selection.source == ApplicationInterface::Source::NoUi);
			Assert::IsFalse(selection.warning.empty());
		}

		TEST_METHOD(ModernOperatorLayoutMatchesApprovedDefaultGeometry)
		{
			const auto layout = ModernOperatorLayout::Calculate(1600, 671);
			Assert::AreEqual(16, layout.information.x);
			Assert::AreEqual(70, layout.information.y);
			Assert::AreEqual(512, layout.information.width);
			Assert::AreEqual(544, layout.preview.x);
			Assert::AreEqual(70, layout.preview.y);
			Assert::AreEqual(1040, layout.preview.width);
			Assert::AreEqual(585, layout.preview.height);
			Assert::AreEqual(655,
				layout.preview.y + layout.preview.height);
		}

		TEST_METHOD(ModernOperatorLayoutScalesApprovedGeometryWithDpi)
		{
			const auto layout = ModernOperatorLayout::Calculate(2400, 1007, 144);
			Assert::AreEqual(24, layout.information.x);
			Assert::AreEqual(105, layout.information.y);
			Assert::AreEqual(768, layout.information.width);
			Assert::AreEqual(820, layout.preview.x);
			Assert::AreEqual(107, layout.preview.y);
			Assert::AreEqual(1552, layout.preview.width);
			Assert::AreEqual(873, layout.preview.height);
		}

		TEST_METHOD(ModernOperatorHeaderControlsAreCompactAndDpiAligned)
		{
			const auto normal = ModernOperatorLayout::
				CalculateHeaderControls(1600);
			Assert::AreEqual(16, 1600 -
				(normal.configuration.x + normal.configuration.width));
			Assert::AreEqual(8, normal.configuration.x -
				(normal.fullscreen.x + normal.fullscreen.width));
			Assert::AreEqual(8, normal.fullscreen.x -
				(normal.videoOnly.x + normal.videoOnly.width));
			Assert::AreEqual(32, normal.configuration.width);
			Assert::AreEqual(90, normal.fullscreen.width);
			Assert::AreEqual(86, normal.videoOnly.width);

			const auto highDpi = ModernOperatorLayout::
				CalculateHeaderControls(2400, 144);
			Assert::AreEqual(24, 2400 -
				(highDpi.configuration.x + highDpi.configuration.width));
			Assert::AreEqual(12, highDpi.configuration.x -
				(highDpi.fullscreen.x + highDpi.fullscreen.width));
			Assert::AreEqual(highDpi.configuration.y, highDpi.fullscreen.y);
			Assert::AreEqual(highDpi.fullscreen.y, highDpi.videoOnly.y);
		}

		TEST_METHOD(ModernCapturedVideoNeverLeaksTemplatePlaceholders)
		{
			for (const wchar_t* placeholder : {
				L"", L"<display mode>", L"<pixel format>",
				L"<color space>", L"<colorspace>", L"<eotf>",
				L"<encoding>", L"<bd>" })
			Assert::AreEqual(std::wstring(L"---"),
				ModernOperatorStatusPolicy::NormalizeCapturedValue(placeholder));
			Assert::AreEqual(std::wstring(L"3840x2160p - 4K UHDTV"),
				ModernOperatorStatusPolicy::NormalizeCapturedValue(
					L"3840x2160p - 4K UHDTV"));
			Assert::AreEqual(std::wstring(L"P010"),
				ModernOperatorStatusPolicy::NormalizeCapturedValue(L"P010"));
			Assert::AreEqual(std::wstring(L"BT.2020"),
				ModernOperatorStatusPolicy::NormalizeCapturedValue(L"BT.2020"));
			Assert::AreEqual(std::wstring(L"PQ"),
				ModernOperatorStatusPolicy::NormalizeCapturedValue(L"PQ"));
		}

		TEST_METHOD(ModernOperatorPreviewRemainsSixteenByNineWhenResized)
		{
			const auto layout = ModernOperatorLayout::Calculate(1900, 900);
			Assert::IsTrue(layout.preview.x >= 544);
			Assert::IsTrue(layout.preview.y >= 70);
			Assert::IsTrue(layout.preview.x + layout.preview.width <= 1884);
			Assert::IsTrue(layout.preview.y + layout.preview.height <= 884);
			Assert::AreEqual(
				layout.preview.width * 9,
				layout.preview.height * 16);
		}

		TEST_METHOD(ModernOperatorPreviewStaysBoundedAtTwoHundredPercentDpi)
		{
			const auto layout = ModernOperatorLayout::Calculate(3200, 1342, 192);
			Assert::AreEqual(layout.preview.width * 9,
				layout.preview.height * 16);
			Assert::IsTrue(layout.preview.x >= 1088);
			Assert::IsTrue(layout.preview.y >= 140);
			Assert::IsTrue(layout.preview.x + layout.preview.width <= 3168);
			Assert::IsTrue(layout.preview.y + layout.preview.height <= 1310);
		}

		TEST_METHOD(NoUiVideoGeometryIsSixteenByNineAtDefaultAndMinimum)
		{
			Assert::AreEqual(NoUiLayout::DefaultClientWidth * 9,
				NoUiLayout::DefaultClientHeight * 16);
			Assert::AreEqual(NoUiLayout::MinimumClientWidth * 9,
				NoUiLayout::MinimumClientHeight * 16);
			Assert::AreEqual(960, NoUiLayout::DefaultClientWidth);
			Assert::AreEqual(540, NoUiLayout::DefaultClientHeight);
			Assert::AreEqual(320, NoUiLayout::MinimumClientWidth);
			Assert::AreEqual(180, NoUiLayout::MinimumClientHeight);
		}

		TEST_METHOD(VideoOnlyFillsClientWithoutChangingOuterWindowBounds)
		{
			const ModernOperatorLayout::Rect outer = { 37, 52, 1600, 900 };
			const auto video = NoUiLayout::FillClient(1584, 839);
			Assert::AreEqual(0, video.x);
			Assert::AreEqual(0, video.y);
			Assert::AreEqual(1584, video.width);
			Assert::AreEqual(839, video.height);
			Assert::IsTrue(NoUiLayout::PreservesOuterBounds(outer, outer));
			Assert::IsFalse(NoUiLayout::PreservesOuterBounds(
				outer, { 37, 52, 960, 540 }));
		}

		TEST_METHOD(VideoOnlyImmediatelyReflowsVideoBoundsInBothDirections)
		{
			const ModernOperatorLayout::Rect outer = { 37, 52, 1600, 900 };
			const ModernOperatorLayout::Rect operatorPreview = {
				544, 70, 1040, 585 };
			const auto videoOnly = NoUiLayout::ResolveVideoBounds(
				true, 1600, 839, operatorPreview);
			const auto operatorView = NoUiLayout::ResolveVideoBounds(
				false, 1600, 839, operatorPreview);
			Assert::AreEqual(0, videoOnly.x);
			Assert::AreEqual(0, videoOnly.y);
			Assert::AreEqual(1600, videoOnly.width);
			Assert::AreEqual(839, videoOnly.height);
			Assert::AreEqual(operatorPreview.x, operatorView.x);
			Assert::AreEqual(operatorPreview.y, operatorView.y);
			Assert::AreEqual(operatorPreview.width, operatorView.width);
			Assert::AreEqual(operatorPreview.height, operatorView.height);
			Assert::IsTrue(NoUiLayout::PreservesOuterBounds(outer, outer));
		}

		TEST_METHOD(DeckLinkEightBitYuvUsesHdycOnlyForRec709)
		{
			Assert::AreEqual(static_cast<int>(VideoFrameEncoding::HDYC),
				static_cast<int>(Translate(
					bmdFormat8BitYUV, ColorSpace::REC_709)));
			for (const ColorSpace colorSpace : {
				ColorSpace::UNKNOWN, ColorSpace::REC_601_525,
				ColorSpace::REC_601_576, ColorSpace::REC_601_625,
				ColorSpace::BT_2020 })
			{
				Assert::AreEqual(static_cast<int>(VideoFrameEncoding::UYVY),
					static_cast<int>(Translate(bmdFormat8BitYUV, colorSpace)));
			}
			Assert::IsTrue(IsEqualGUID(
				TranslateToMediaSubType(VideoFrameEncoding::HDYC),
				MEDIASUBTYPE_HDYC));
			Assert::IsTrue(IsEqualGUID(
				TranslateToMediaSubType(VideoFrameEncoding::UYVY),
				MEDIASUBTYPE_UYVY));
		}

		TEST_METHOD(DeckLinkCapturePackingDefaultsRemainCanonical)
		{
			const DeckLinkCaptureFormatPreferences preferences;
			const auto rgb8 = static_cast<BMDDetectedVideoInputFormatFlags>(
				bmdDetectedVideoInputRGB444 | bmdDetectedVideoInput8BitDepth);
			const auto rgb10 = static_cast<BMDDetectedVideoInputFormatFlags>(
				bmdDetectedVideoInputRGB444 | bmdDetectedVideoInput10BitDepth);
			const auto rgb12 = static_cast<BMDDetectedVideoInputFormatFlags>(
				bmdDetectedVideoInputRGB444 | bmdDetectedVideoInput12BitDepth);
			Assert::AreEqual(static_cast<unsigned int>(bmdFormat8BitARGB),
				static_cast<unsigned int>(PreferredDeckLinkCapturePixelFormat(
					rgb8, preferences)));
			Assert::AreEqual(static_cast<unsigned int>(bmdFormat10BitRGB),
				static_cast<unsigned int>(PreferredDeckLinkCapturePixelFormat(
					rgb10, preferences)));
			Assert::AreEqual(static_cast<unsigned int>(bmdFormat12BitRGB),
				static_cast<unsigned int>(PreferredDeckLinkCapturePixelFormat(
					rgb12, preferences)));
		}

		TEST_METHOD(DeckLinkCapturePackingConfigurationExposesEveryRgbVariant)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-decklink-packing.cfg";
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[decklink]\n"
					"rgb_8bit_packing: BGRA\n"
					"rgb_10bit_packing: R10L\n"
					"rgb_12bit_packing: R12L\n";
			}
			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			std::string error;
			Assert::IsTrue(MainConfigSchema::Validate(config, error));
			DeckLinkCaptureFormatPreferences preferences;
			Assert::IsTrue(ReadDeckLinkCaptureFormatPreferences(
				config, preferences, error));
			Assert::AreEqual(static_cast<unsigned int>(bmdFormat8BitBGRA),
				static_cast<unsigned int>(preferences.rgb8));
			Assert::AreEqual(static_cast<unsigned int>(bmdFormat10BitRGBXLE),
				static_cast<unsigned int>(preferences.rgb10));
			Assert::AreEqual(static_cast<unsigned int>(bmdFormat12BitRGBLE),
				static_cast<unsigned int>(preferences.rgb12));
			Assert::AreEqual(static_cast<int>(VideoFrameEncoding::BGRA_8BIT),
				static_cast<int>(Translate(preferences.rgb8, ColorSpace::REC_709)));
			Assert::AreEqual(static_cast<int>(VideoFrameEncoding::R10l),
				static_cast<int>(Translate(preferences.rgb10, ColorSpace::REC_709)));
			Assert::AreEqual(static_cast<int>(VideoFrameEncoding::R12L),
				static_cast<int>(Translate(preferences.rgb12, ColorSpace::REC_709)));
			const auto rgb8 = static_cast<BMDDetectedVideoInputFormatFlags>(
				bmdDetectedVideoInputRGB444 | bmdDetectedVideoInput8BitDepth);
			const auto rgb10 = static_cast<BMDDetectedVideoInputFormatFlags>(
				bmdDetectedVideoInputRGB444 | bmdDetectedVideoInput10BitDepth);
			const auto rgb12 = static_cast<BMDDetectedVideoInputFormatFlags>(
				bmdDetectedVideoInputRGB444 | bmdDetectedVideoInput12BitDepth);
			Assert::AreEqual(static_cast<unsigned int>(bmdFormat8BitBGRA),
				static_cast<unsigned int>(PreferredDeckLinkCapturePixelFormat(
					rgb8, preferences)));
			Assert::AreEqual(static_cast<unsigned int>(bmdFormat10BitRGBXLE),
				static_cast<unsigned int>(PreferredDeckLinkCapturePixelFormat(
					rgb10, preferences)));
			Assert::AreEqual(static_cast<unsigned int>(bmdFormat12BitRGBLE),
				static_cast<unsigned int>(PreferredDeckLinkCapturePixelFormat(
					rgb12, preferences)));

			// The other 10-bit alternative is independently accepted.
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[decklink]\nrgb_10bit_packing: R10B\n";
			}
			Assert::IsTrue(config.Load(path));
			Assert::IsTrue(ReadDeckLinkCaptureFormatPreferences(
				config, preferences, error));
			Assert::AreEqual(static_cast<unsigned int>(bmdFormat10BitRGBX),
				static_cast<unsigned int>(preferences.rgb10));
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(DeckLinkCapturePackingFallsBackWhenDeviceRejectsPreference)
		{
			DeckLinkCaptureFormatPreferences preferences;
			preferences.rgb8 = bmdFormat8BitBGRA;
			preferences.rgb10 = bmdFormat10BitRGBX;
			preferences.rgb12 = bmdFormat12BitRGBLE;
			const auto rgb10 = static_cast<BMDDetectedVideoInputFormatFlags>(
				bmdDetectedVideoInputRGB444 | bmdDetectedVideoInput10BitDepth);

			bool usedFallback = false;
			BMDPixelFormat selected = ResolveDeckLinkCapturePixelFormat(
				rgb10, preferences,
				[](BMDPixelFormat format)
					{ return format == bmdFormat10BitRGBX; }, usedFallback);
			Assert::IsFalse(usedFallback);
			Assert::AreEqual(static_cast<unsigned int>(bmdFormat10BitRGBX),
				static_cast<unsigned int>(selected));

			selected = ResolveDeckLinkCapturePixelFormat(rgb10, preferences,
				[](BMDPixelFormat) { return false; }, usedFallback);
			Assert::IsTrue(usedFallback);
			Assert::AreEqual(static_cast<unsigned int>(bmdFormat10BitRGB),
				static_cast<unsigned int>(selected));
		}

		TEST_METHOD(DeckLinkCapturePackingSchemaRejectsInvalidDepthVariant)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-decklink-invalid-packing.cfg";
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[decklink]\nrgb_8bit_packing: R12L\n";
			}
			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			std::string error;
			Assert::IsFalse(MainConfigSchema::Validate(config, error));
			Assert::IsTrue(error.find("rgb_8bit_packing") != std::string::npos);
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(IndexedShortcutKeyParsesOneBasedIndex)
		{
			unsigned int index = 0;
			Assert::IsTrue(ConfigFile::TryParseIndexedKey(
				"Render.12",
				"render",
				index));
			Assert::AreEqual(12u, index);
		}

		TEST_METHOD(LegacyRendererPolicyDefaultsToHiddenAndAcceptsExplicitFalse)
		{
			ConfigFile missingConfiguration;
			Assert::IsTrue(DirectShowHideLegacyRenderers(missingConfiguration));

			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path =
				std::string(temporaryDirectory) + "VideoProcessor-legacy-renderer-policy-test.cfg";
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[general]\nhide_legacy_renderers: false\n";
			}

			ConfigFile configuration;
			Assert::IsTrue(configuration.Load(path));
			Assert::IsFalse(DirectShowHideLegacyRenderers(configuration));
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(LegacyRendererPolicyFallsBackToHiddenForMalformedValue)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path =
				std::string(temporaryDirectory) + "VideoProcessor-legacy-renderer-invalid-policy-test.cfg";
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[general]\nhide_legacy_renderers: unexpected\n";
			}

			ConfigFile configuration;
			Assert::IsTrue(configuration.Load(path));
			Assert::IsTrue(DirectShowHideLegacyRenderers(configuration));
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(IndexedShortcutKeyRejectsZeroAndMalformedValues)
		{
			unsigned int index = 99;
			Assert::IsFalse(ConfigFile::TryParseIndexedKey(
				"render.0",
				"render",
				index));
			Assert::IsFalse(ConfigFile::TryParseIndexedKey(
				"render.external",
				"render",
				index));
			Assert::IsFalse(ConfigFile::TryParseIndexedKey(
				"renderer.1",
				"render",
				index));
		}

		TEST_METHOD(IndexedShortcutKeyRejectsOverflow)
		{
			unsigned int index = 0;
			Assert::IsFalse(ConfigFile::TryParseIndexedKey(
				"render.999999999999999999999999999",
				"render",
				index));
		}

		TEST_METHOD(DuplicateKeyWarnsAndLastValueWins)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path =
				std::string(temporaryDirectory) + "VideoProcessor-duplicate-config-test.cfg";
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[display]\ncontrast_recovery: 0\ncontrast_recovery: AUTO\n";
			}

			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			std::string value;
			Assert::IsTrue(config.TryGetString("display", "contrast_recovery", value));
			Assert::AreEqual("AUTO", value.c_str());
			Assert::AreEqual(static_cast<size_t>(1), config.GetWarnings().size());
			Assert::IsTrue(
				config.GetWarnings().front().find("duplicate [display] key 'contrast_recovery'") !=
				std::string::npos);
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(DisplayRuleLutValuesPreserveBasePathAndBlankOverride)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path =
				std::string(temporaryDirectory) + "VideoProcessor-display-lut-config-test.cfg";
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[display]\n"
					"lut: lut\\base-calibration.cube\n"
					"[display_rules.rec709]\n"
					"lut:\n";
			}

			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			std::string baseLut;
			std::string ruleLut;
			Assert::IsTrue(config.TryGetString("display", "lut", baseLut));
			Assert::IsTrue(config.TryGetString("display_rules.rec709", "lut", ruleLut));
			Assert::AreEqual("lut\\base-calibration.cube", baseLut.c_str());
			Assert::IsTrue(ruleLut.empty());
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(CommandLineConfigOptionAcceptsSeparateAndEqualsValues)
		{
			std::string value;
			std::string error;
			Assert::IsTrue(ConfigFile::TryParseCommandLineOption(
				{ "VideoProcessor.exe", "--config", "C:\\VP Test\\main.cfg" },
				"--config",
				value,
				error));
			Assert::AreEqual("C:\\VP Test\\main.cfg", value.c_str());
			Assert::IsTrue(error.empty());

			Assert::IsTrue(ConfigFile::TryParseCommandLineOption(
				{ "VideoProcessor.exe", "--vr_config=renderer-test.cfg" },
				"--vr_config",
				value,
				error));
			Assert::AreEqual("renderer-test.cfg", value.c_str());
			Assert::IsTrue(error.empty());
		}

		TEST_METHOD(CommandLineConfigOptionIsCaseInsensitive)
		{
			std::string value;
			std::string error;
			Assert::IsTrue(ConfigFile::TryParseCommandLineOption(
				{ "VideoProcessor.exe", "/VR_CONFIG", "renderer.cfg" },
				"--vr_config",
				value,
				error));
			Assert::AreEqual("renderer.cfg", value.c_str());
			Assert::IsTrue(error.empty());
		}

		TEST_METHOD(CommandLineConfigOptionRejectsMissingValue)
		{
			std::string value;
			std::string error;
			Assert::IsFalse(ConfigFile::TryParseCommandLineOption(
				{ "VideoProcessor.exe", "--vr_config", "--fullscreen" },
				"--vr_config",
				value,
				error));
			Assert::IsTrue(error.find("Missing value") != std::string::npos);
		}

		TEST_METHOD(RendererConfigSelectionDefaultsToPrimaryConfig)
		{
			std::string filename;
			std::string error;
			bool explicitSelection = true;
			bool compatibilityOverride = true;
			Assert::IsTrue(ConfigFile::TryResolveRendererConfigSelection(
				{ "VideoProcessor.exe" },
				filename,
				explicitSelection,
				compatibilityOverride,
				error));
			Assert::AreEqual(
				ConfigFile::DEFAULT_FILENAME, filename.c_str());
			Assert::IsFalse(explicitSelection);
			Assert::IsFalse(compatibilityOverride);
			Assert::IsTrue(error.empty());
		}

		TEST_METHOD(RendererConfigSelectionFollowsPrimaryConfig)
		{
			std::string filename;
			std::string error;
			bool explicitSelection = false;
			bool compatibilityOverride = true;
			Assert::IsTrue(ConfigFile::TryResolveRendererConfigSelection(
				{ "VideoProcessor.exe", "--config", "combined.cfg" },
				filename,
				explicitSelection,
				compatibilityOverride,
				error));
			Assert::AreEqual("combined.cfg", filename.c_str());
			Assert::IsTrue(explicitSelection);
			Assert::IsFalse(compatibilityOverride);
		}

		TEST_METHOD(RendererConfigSelectionExplicitOverrideWins)
		{
			std::string filename;
			std::string error;
			bool explicitSelection = false;
			bool compatibilityOverride = false;
			Assert::IsTrue(ConfigFile::TryResolveRendererConfigSelection(
				{ "VideoProcessor.exe", "--config=combined.cfg",
				  "--vr_config", "renderer.cfg" },
				filename,
				explicitSelection,
				compatibilityOverride,
				error));
			Assert::AreEqual("renderer.cfg", filename.c_str());
			Assert::IsTrue(explicitSelection);
			Assert::IsTrue(compatibilityOverride);
		}

		TEST_METHOD(CommandLineConfigOptionRejectsDuplicates)
		{
			std::string value;
			std::string error;
			Assert::IsFalse(ConfigFile::TryParseCommandLineOption(
				{
					"VideoProcessor.exe",
					"--config", "first.cfg",
					"--config=second.cfg"
				},
				"--config",
				value,
				error));
			Assert::IsTrue(error.find("Duplicate") != std::string::npos);
		}

		TEST_METHOD(ColonAssignmentsPreserveEqualityExpressions)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-colon-config-test.cfg";
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[profile]\n"
					"when: $key==\"F5\"\n"
					"quality: high\n";
			}
			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			std::string value;
			Assert::IsTrue(config.TryGetString("profile", "when", value));
			Assert::AreEqual("$key==\"F5\"", value.c_str());
			Assert::IsTrue(config.TryGetString("profile", "quality", value));
			Assert::AreEqual("high", value.c_str());
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(LegacyEqualsAssignmentsRemainReadable)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-equals-compatibility-test.cfg";
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[command_line]\nqueue_size=32\n";
			}
			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			std::string value;
			Assert::IsTrue(config.TryGetString(
				"command_line", "queue_size", value));
			Assert::AreEqual("32", value.c_str());
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(MainConfigSchemaUsesSharedTypedValidation)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-main-schema-valid.cfg";
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[command_line]\n"
					"renderer: VideoProcessor Renderer (Alpha)\n"
					"queue_size: 32\n"
					"fullscreen: true\n"
					"disable_detection_features: true\n"
					"scene_correction_basic: false\n"
					"frame_offset: AUTO\n"
					"[queue]\n"
					"queue_size: 32\n"
					"lead_frames: 1\n"
					"target_frames: 2\n"
					"[queue_recovery]\n"
					"reset_after_render_restart_seconds: 3\n"
					"reset_queue_too_large_percent: 70\n"
					"[lldv]\n"
					"max_cll: 1000\n"
					"mastering_min_luminance: 0.001\n"
					"mastering_max_luminance: 4000\n";
			}

			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			std::string error;
			Assert::IsTrue(MainConfigSchema::Validate(config, error));
			Assert::IsTrue(error.empty());
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(GeneralRecoveryToggleDefaultsBoundedAndValidatesBothModes)
		{
			ConfigFile config;
			Assert::IsTrue(MainConfigSchema::BoundedInvalidCaptureRecoveryEnabled(config));
			Assert::IsTrue(MainConfigSchema::OwnsSection("general"));
			char directory[MAX_PATH] = {}, path[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(ARRAYSIZE(directory), directory) > 0);
			Assert::IsTrue(GetTempFileNameA(directory, "vpi", 0, path) != 0);
			for (const char* value : { "false", "true", "invalid" })
			{
				{
					std::ofstream file(path, std::ios::out | std::ios::trunc);
					file << "[general]\nbounded_invalid_capture_recovery: " << value << "\n";
				}
				Assert::IsTrue(config.Load(path));
				std::string error;
				const bool valid = std::string(value) != "invalid";
				Assert::AreEqual(valid, MainConfigSchema::Validate(config, error));
				if (valid)
					Assert::AreEqual(std::string(value) == "true",
						MainConfigSchema::BoundedInvalidCaptureRecoveryEnabled(config));
				if (!valid)
					Assert::IsTrue(error.find("bounded_invalid_capture_recovery") != std::string::npos);
			}
			DeleteFileA(path);
		}

		TEST_METHOD(MainConfigSchemaValidatesTargetOnlyDisplaySessionMode)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-display-session-schema.cfg";
			ConfigFile config;
			std::string error;
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[general]\n"
					"fullscreen_monitor_name: EPSON PJ\n"
					"fullscreen_monitor_session_mode: target-only\n"
					"[vprenderer]\n";
			}
			Assert::IsTrue(config.Load(path));
			Assert::IsTrue(MainConfigSchema::Validate(config, error));
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[general]\n"
					"fullscreen_monitor_session_mode: dangerous\n"
					"[vprenderer]\n";
			}
			Assert::IsTrue(config.Load(path));
			Assert::IsFalse(MainConfigSchema::Validate(config, error));
			Assert::IsTrue(error.find("fullscreen_monitor_session_mode") !=
				std::string::npos);
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(DisplayRecoveryDetectionIsStateFileScoped)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-display-recovery-detection.state";
			DeleteFileA(path.c_str());
			Assert::IsFalse(
				DisplayTopologySession::HasPendingRecovery(path));
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "# Managed by VideoProcessor.\n"
					"profile.viewport: scope\n"
					"display_recovery.v1: DEADBEEF\n";
			}
			Assert::IsTrue(
				DisplayTopologySession::HasPendingRecovery(path));
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(MainAndRendererSchemasAcceptOneCombinedConfig)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-combined-schema.cfg";
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[command_line]\n"
					"renderer: VideoProcessor Renderer (Alpha)\n"
					"[shortcuts]\nrender.6: A\n"
					"[general]\npersist_profile_selection: true\n"
					"[vpvr.display]\nquality: high\n"
					"[vpvr.general]\nswitch_refresh_rate: true\n";
				for (const char* group :
					{ "input", "scaling", "display", "viewport" })
				{
					file << "[profile_groups." << group << "]\n"
						"profiles: base\n"
						"default: base\n"
						"[profiles." << group << ".base]\n";
				}
			}

			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			std::string error;
			Assert::IsTrue(MainConfigSchema::Validate(config, error));
			RendererProfileConfig::Model model;
			Assert::IsTrue(
				RendererProfileConfig::Read(config, model, error));
			Assert::AreEqual(static_cast<size_t>(4), model.groups.size());
			Assert::IsTrue(model.warnings.empty());
			Assert::IsTrue(MainConfigSchema::OwnsSection("command_line"));
			Assert::IsTrue(MainConfigSchema::OwnsSection("queue"));
			Assert::IsTrue(MainConfigSchema::OwnsSection("directshow"));
			Assert::IsTrue(RendererProfileConfig::OwnsSection(
				"profiles.display.base"));
			Assert::IsFalse(MainConfigSchema::OwnsSection("unknown"));
			Assert::IsFalse(RendererProfileConfig::OwnsSection("unknown"));
			Assert::AreEqual(
				(path.substr(0, path.size() - 4) + ".state").c_str(),
				RendererProfileConfig::StatePath(config).c_str());
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(Vp0079OwnerVariantsPersistAndRestoreProfileState)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-vp0079-config.cfg";
			const std::string statePath = path.substr(0, path.size() - 4) +
				".state";
			DeleteFileA(statePath.c_str());
			DeleteFileA((statePath + ".tmp").c_str());
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[general]\n"
					"renderer: VideoProcessor Renderer (Alpha)\n"
					"fullscreen: true\n"
					"[renderer_alias]\nvp: 1\nmadvr: 2\n"
					"[queue]\nwhen: $key==\"l\"\nqueue_size: 32\nlead_frames: 4\ntarget_frames: 3\nactive_picture_lookahead_frames: 2\n"
					"[queue.low_latency]\nwhen: $key==\"Shift+L\"\nqueue_size: 1\ntarget_frames: 1\n"
					"[directshow]\nvideo_conversion: V210_TO_P010\nframe_offset: 90\n"
					"[directshow.conversion]\nconversion_method: SIMD\nmin_core_count: 1\nmax_core_count: 2\n"
					"[directshow.ppm]\nppm: -17\n"
					"[vprenderer]\nwhen: $key==\"F4\"\nquality: high\nswitch_refresh_rate: true\n"
					"[vprenderer.rec709]\nwhen: $key==\"F5\"\ntone_mapping: spline\n"
					"[vprenderer.viewport]\nwhen: $key==\"F3\"\n"
					"[vprenderer.viewport.scope]\nwhen: $key==\"F2\"\nscreen_aspect: 2.1:1\nvertical_alignment: TOP\nautomatic_crop: true\nsubtitle_fit: true\n"
					"[actions.audio_delay_film]\non: refresh.applied,refresh.confirmed\nwhen: $actual_refresh<=30\nrun: C:\\Videoprocessor\\audio\\audio_delay.bat 100\n"
					"[shader.nls]\nwhen: $key==\"n\"\n"
					"[shader.nls.standard]\nwhen: $key==\"Shift+n\"\nshader_type: nls\nglsl_file: NLS.glsl\n"
					"[shader.cleanup]\ntype: multi\nwhen: $key==\"d\"\n"
					"[shader.cleanup.deband]\nwhen: $key==\"Shift+D\"\nshader_type: custom\nhlsl_file: Deband.hlsl\nstage: pre_resize\norder: 30\n";
			}

			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			std::string error;
			Assert::IsTrue(MainConfigSchema::Validate(config, error),
				std::wstring(error.begin(), error.end()).c_str());
			RendererProfileConfig::Model model;
			Assert::IsTrue(RendererProfileConfig::Read(config, model, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::IsTrue(model.persistSelection);
			Assert::AreEqual(static_cast<size_t>(5), model.groups.size());

			std::vector<RendererProfileConfig::KeySelection> selections;
			Assert::IsTrue(RendererProfileConfig::SelectForKey(model, "Shift+L",
				[](const std::string&, std::string&) { return false; },
				selections, error));
			Assert::AreEqual(static_cast<size_t>(1), selections.size());
			Assert::AreEqual("queue", selections.front().group.c_str());
			Assert::AreEqual("low_latency", selections.front().profiles.front().c_str());

			Assert::IsTrue(RendererProfileConfig::SelectForKey(model, "F2",
				[](const std::string&, std::string&) { return false; },
				selections, error));
			Assert::AreEqual("viewport", selections.front().group.c_str());
			Assert::AreEqual("scope", selections.front().profiles.front().c_str());
			RendererProfileConfig::ResolvedViewport viewport;
			Assert::IsTrue(RendererProfileConfig::ResolveViewport(model,
				"scope", 1, viewport, error));
			Assert::AreEqual(21ull, viewport.screenAspect.numerator);
			Assert::AreEqual(10ull, viewport.screenAspect.denominator);
			Assert::IsTrue(viewport.hasScreenAspect);
			Assert::AreEqual("top", viewport.verticalAlignment.c_str());
			Assert::IsTrue(viewport.automaticCrop);
			Assert::IsFalse(viewport.subtitleFit); // Retired Screen setting is ignored.

			UnifiedProfileRuntime::Runtime runtime;
			Assert::IsTrue(runtime.Initialize(config,
				[](const std::string&, std::string&) { return false; }, error));
			Assert::AreEqual(statePath.c_str(), runtime.StatePath().c_str());
			UnifiedProfileRuntime::SelectionResult result;
			Assert::IsTrue(runtime.SelectKey("L",
				[](const std::string&, std::string&) { return false; },
				result, error));
			Assert::IsTrue(result.changed);
			Assert::IsTrue(result.snapshot->queue.hasQueueSize);
			Assert::AreEqual(static_cast<size_t>(32),
				result.snapshot->queue.queueSize);

			Assert::IsTrue(runtime.SelectKey("F2",
				[](const std::string&, std::string&) { return false; },
				result, error));
			Assert::IsTrue(result.changed);
			Assert::AreEqual("scope", result.snapshot->viewport.profile.c_str());

			std::ifstream state(statePath);
			const std::string stateContents(
				(std::istreambuf_iterator<char>(state)),
				std::istreambuf_iterator<char>());
			Assert::IsTrue(stateContents.find("profile.viewport: scope") !=
				std::string::npos);

			ConfigFile restoredConfig;
			Assert::IsTrue(restoredConfig.Load(path));
			UnifiedProfileRuntime::Runtime restoredRuntime;
			Assert::IsTrue(restoredRuntime.Initialize(restoredConfig,
				[](const std::string&, std::string&) { return false; }, error));
			Assert::AreEqual("scope",
				restoredRuntime.GetSnapshot()->viewport.profile.c_str());
			DeleteFileA(path.c_str());
			DeleteFileA(statePath.c_str());
			DeleteFileA((statePath + ".tmp").c_str());
		}

		TEST_METHOD(QueueDepthTracksRateAndManualSelectionWithoutChangingCapacity)
		{
			char temp[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(ARRAYSIZE(temp),temp)>0);
			const auto path = std::string(temp)+"vp-queue-depth-selection.cfg";
			const auto statePath=path.substr(0,path.size()-4)+".state";
			DeleteFileA(statePath.c_str());
			{
				std::ofstream file(path);
				file << "[general]\nrenderer: VP Renderer\npresentation_queue_depth: 3\n"
					"[vprenderer.primary]\nquality: high\n"
					"[queue.Normal]\nqueue_size: 8\ntarget_frames: 4\noptimize_startup_delay: false\nexpected_delay_ms: 140\n"
					"[queue.Film]\nwhen: $source_rate <= 30\npresentation_queue_depth: 2\ncorrect_presentation_delay: false\nexpected_delay_ms: 225\n"
					"[queue.Fast]\nwhen: $source_rate > 50\npresentation_queue_depth: 5\n"
					"[queue.Manual]\nshortcut: Shift+L\npresentation_queue_depth: 1\nexpected_delay_ms: 0\n"
                    "[output_display.Default]\nmonitor: auto\nfullscreen_presentation: windows_managed\n";
			}
			ConfigFile config;
			std::string error,rate="24";
			Assert::IsTrue(config.Load(path));
			Assert::IsTrue(MainConfigSchema::Validate(config,error),std::wstring(error.begin(),error.end()).c_str());
			const auto lookup=[&rate](const std::string& name,std::string& value){
				if(name!="source_rate")return false;
				value=rate;return true;
			};
			UnifiedProfileRuntime::Runtime runtime;
			Assert::IsTrue(runtime.Initialize(config,lookup,error),std::wstring(error.begin(),error.end()).c_str());
			auto verify=[&](int expected, bool startup, bool presentation, int expectedMs) {
				const auto snapshot=runtime.GetSnapshot();
				Assert::IsTrue(snapshot!=nullptr);
                Assert::IsTrue(snapshot->queue.delay.startup == startup);
                Assert::IsTrue(snapshot->queue.delay.presentation == presentation);
                Assert::AreEqual(expectedMs,snapshot->queue.delay.expectedMs);
                Assert::IsFalse(snapshot->preferIndependentFlip);
				Assert::AreEqual(expected,snapshot->queue.PresentationDepth(config));
				Assert::AreEqual(size_t(8),snapshot->queue.queueSize);
				Assert::AreEqual(size_t(4),snapshot->queue.targetFrames);
				Assert::AreEqual(unsigned(expected+1),PresentationConfig::BufferCount(expected,false));
			};
			verify(2,true,false,225);
			UnifiedProfileRuntime::RefreshResult result;
			rate="59.94";
			Assert::IsTrue(runtime.Refresh(lookup,result,error));
			verify(5,true,true,0);
			rate="48";
			Assert::IsTrue(runtime.Refresh(lookup,result,error));
			verify(3,false,true,140);
			UnifiedProfileRuntime::SelectionResult selected;
			Assert::IsTrue(runtime.SelectKey("Shift+L",lookup,selected,error));
			Assert::IsTrue(selected.changed && selected.rendererChanged);
			verify(1,true,true,0);
			DeleteFileA(statePath.c_str());
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(UnifiedQueueProfileRestartPolicyUsesCommittedLatestQueueSelection)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-queue-profile-restart.cfg";
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[queue]\n"
					"when: $key==\"F1\"\n"
					"queue_size: 32\n"
					"[queue.low_latency]\n"
					"when: $key==\"F2\"\n"
					"queue_size: 4\n"
					"[vprenderer.viewport]\n"
					"screen_aspect: 16:9\n"
					"[vprenderer.viewport.scope]\n"
					"when: $key==\"F3\"\n"
					"screen_aspect: 2.35:1\n";
			}

			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			std::string error;
			UnifiedProfileRuntime::Runtime runtime;
			Assert::IsTrue(runtime.Initialize(config,
				[](const std::string&, std::string&) { return false; }, error),
				std::wstring(error.begin(), error.end()).c_str());

			UnifiedProfileRuntime::SelectionResult queueSelection;
			Assert::IsTrue(runtime.SelectKey("F2",
				[](const std::string&, std::string&) { return false; },
				queueSelection, error));
			Assert::IsTrue(queueSelection.changed);
			Assert::IsTrue(runtime.GetSnapshot() == queueSelection.snapshot);
			Assert::IsTrue(QueueProfileRestartPolicy::
				RequiresResetAfterManualSelection(true,
					queueSelection.snapshot->queue.profile,
					queueSelection.changed));

			QueueProfileRestartPolicy::PendingRequest pending;
			Assert::IsTrue(QueueProfileRestartPolicy::EnqueueResult::Queued ==
				QueueProfileRestartPolicy::Enqueue(pending,
					queueSelection.snapshot->generation,
					queueSelection.snapshot->queue.profile, "shortcut:F2"));

			UnifiedProfileRuntime::SelectionResult reselect;
			Assert::IsTrue(runtime.SelectKey("F2",
				[](const std::string&, std::string&) { return false; }, reselect,
				error));
			Assert::IsFalse(reselect.changed);
			Assert::IsFalse(QueueProfileRestartPolicy::
				RequiresResetAfterManualSelection(true,
					reselect.snapshot->queue.profile, reselect.changed));

			UnifiedProfileRuntime::SelectionResult viewportSelection;
			Assert::IsTrue(runtime.SelectKey("F3",
				[](const std::string&, std::string&) { return false; },
				viewportSelection, error));
			Assert::IsTrue(viewportSelection.changed);
			Assert::IsFalse(QueueProfileRestartPolicy::
				RequiresResetAfterManualSelection(false,
					viewportSelection.snapshot->queue.profile,
					viewportSelection.changed));
			Assert::IsFalse(QueueProfileRestartPolicy::
				RequiresResetAfterManualSelection(false, "base", true));

			UnifiedProfileRuntime::SelectionResult firstRapidSelection;
			Assert::IsTrue(runtime.SelectKey("F1",
				[](const std::string&, std::string&) { return false; },
				firstRapidSelection, error));
			Assert::IsTrue(QueueProfileRestartPolicy::
				RequiresResetAfterManualSelection(true,
					firstRapidSelection.snapshot->queue.profile,
					firstRapidSelection.changed));
			Assert::IsTrue(QueueProfileRestartPolicy::EnqueueResult::Coalesced ==
				QueueProfileRestartPolicy::Enqueue(pending,
					firstRapidSelection.snapshot->generation,
					firstRapidSelection.snapshot->queue.profile, "shortcut:F1"));

			UnifiedProfileRuntime::SelectionResult finalRapidSelection;
			Assert::IsTrue(runtime.SelectKey("F2",
				[](const std::string&, std::string&) { return false; },
				finalRapidSelection, error));
			Assert::IsTrue(QueueProfileRestartPolicy::
				RequiresResetAfterManualSelection(true,
					finalRapidSelection.snapshot->queue.profile,
					finalRapidSelection.changed));
			Assert::IsTrue(QueueProfileRestartPolicy::EnqueueResult::Coalesced ==
				QueueProfileRestartPolicy::Enqueue(pending,
					finalRapidSelection.snapshot->generation,
					finalRapidSelection.snapshot->queue.profile, "shortcut:F2"));

			QueueProfileRestartPolicy::PendingRequest finalRequest;
			Assert::IsTrue(QueueProfileRestartPolicy::Consume(pending,
				finalRequest));
			Assert::AreEqual(finalRapidSelection.snapshot->queue.profile.c_str(),
				finalRequest.profile.c_str());
			Assert::IsFalse(QueueProfileRestartPolicy::Consume(pending,
				finalRequest));
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(FreshAlphaConstructionConsumesMatchingPendingProfileReset)
		{
			QueueProfileRestartPolicy::PendingRequest pending;
			Assert::IsTrue(QueueProfileRestartPolicy::EnqueueResult::Queued ==
				QueueProfileRestartPolicy::Enqueue(
					pending, 8, "vp_60", "shortcut:Shift+V"));

			QueueProfileRestartPolicy::FreshConstructionEvidence evidence;
			evidence.freshConstruction = true;
			evidence.running = true;
			evidence.rendererGeneration = 4;
			evidence.appliedSnapshotGeneration = 10;
			evidence.appliedProfile = "vp_60";
			evidence.currentSnapshotGeneration = 10;
			evidence.currentProfile = "vp_60";

			QueueProfileRestartPolicy::PendingRequest satisfied;
			Assert::IsTrue(QueueProfileRestartPolicy::
				ConsumeIfSatisfiedByFreshConstruction(
					pending, evidence, satisfied));
			Assert::IsFalse(pending.pending);
			Assert::IsTrue(satisfied.pending);
			Assert::AreEqual<uint64_t>(8, satisfied.snapshotGeneration);
			Assert::AreEqual("vp_60", satisfied.profile.c_str());
			Assert::AreEqual("shortcut:Shift+V", satisfied.source.c_str());
		}

		TEST_METHOD(RejectedQueueProfileResetSubmissionRestoresExactIdentity)
		{
			QueueProfileRestartPolicy::PendingRequest pending;
			QueueProfileRestartPolicy::Enqueue(
				pending, 23, "madvr_queue", "shortcut:Shift+M");
			QueueProfileRestartPolicy::PendingRequest dispatched;
			Assert::IsTrue(QueueProfileRestartPolicy::Consume(
				pending, dispatched));
			Assert::IsTrue(QueueProfileRestartPolicy::RestoreConsumedIfEmpty(
				pending, dispatched));
			Assert::AreEqual<uint64_t>(23, pending.snapshotGeneration);
			Assert::AreEqual("madvr_queue", pending.profile.c_str());
			Assert::AreEqual("shortcut:Shift+M", pending.source.c_str());

			QueueProfileRestartPolicy::PendingRequest newer;
			QueueProfileRestartPolicy::Enqueue(
				newer, 24, "vp_queue", "shortcut:Shift+V");
			Assert::IsFalse(QueueProfileRestartPolicy::RestoreConsumedIfEmpty(
				newer, dispatched));
			Assert::AreEqual<uint64_t>(24, newer.snapshotGeneration);
			Assert::AreEqual("vp_queue", newer.profile.c_str());
		}

		TEST_METHOD(FreshDirectShowConstructionRequiresCompleteConsistentAudit)
		{
			QueueProfileRestartPolicy::PendingRequest pending;
			QueueProfileRestartPolicy::Enqueue(
				pending, 14, "madvr_queue", "shortcut:Shift+M");

			QueueProfileRestartPolicy::FreshConstructionEvidence evidence;
			evidence.freshConstruction = true;
			evidence.running = true;
			evidence.directShow = true;
			evidence.rendererGeneration = 5;
			evidence.appliedSnapshotGeneration = 14;
			evidence.appliedProfile = "madvr_queue";
			evidence.currentSnapshotGeneration = 14;
			evidence.currentProfile = "madvr_queue";

			QueueProfileRestartPolicy::PendingRequest satisfied;
			Assert::IsFalse(QueueProfileRestartPolicy::
				ConsumeIfSatisfiedByFreshConstruction(
					pending, evidence, satisfied));
			Assert::IsTrue(pending.pending);
			Assert::AreEqual("shortcut:Shift+M", pending.source.c_str());

			evidence.directShowAuditComplete = true;
			Assert::IsFalse(QueueProfileRestartPolicy::
				ConsumeIfSatisfiedByFreshConstruction(
					pending, evidence, satisfied));
			Assert::IsTrue(pending.pending);

			evidence.directShowAuditConsistent = true;
			Assert::IsTrue(QueueProfileRestartPolicy::
				ConsumeIfSatisfiedByFreshConstruction(
					pending, evidence, satisfied));
			Assert::AreEqual("shortcut:Shift+M", satisfied.source.c_str());
		}

		TEST_METHOD(FreshConstructionDoesNotConsumeNewerOrChangedProfileIntent)
		{
			QueueProfileRestartPolicy::PendingRequest pending;
			QueueProfileRestartPolicy::Enqueue(
				pending, 15, "madvr_queue", "rule-context:renderer-shortcut");
			const QueueProfileRestartPolicy::PendingRequest original = pending;

			QueueProfileRestartPolicy::FreshConstructionEvidence evidence;
			evidence.rendererGeneration = 5;
			evidence.appliedSnapshotGeneration = 15;
			evidence.appliedProfile = "madvr_queue";
			evidence.currentSnapshotGeneration = 15;
			evidence.currentProfile = "madvr_queue";

			QueueProfileRestartPolicy::PendingRequest satisfied;
			Assert::IsFalse(QueueProfileRestartPolicy::
				ConsumeIfSatisfiedByFreshConstruction(
					pending, evidence, satisfied));
			Assert::AreEqual(original.source.c_str(), pending.source.c_str());

			evidence.freshConstruction = true;
			Assert::IsFalse(QueueProfileRestartPolicy::
				ConsumeIfSatisfiedByFreshConstruction(
					pending, evidence, satisfied));
			Assert::AreEqual(original.source.c_str(), pending.source.c_str());

			evidence.running = true;
			evidence.appliedSnapshotGeneration = 14;
			evidence.currentSnapshotGeneration = 14;
			Assert::IsFalse(QueueProfileRestartPolicy::
				ConsumeIfSatisfiedByFreshConstruction(
					pending, evidence, satisfied));
			Assert::AreEqual(original.snapshotGeneration,
				pending.snapshotGeneration);
			Assert::AreEqual(original.profile.c_str(), pending.profile.c_str());
			Assert::AreEqual(original.source.c_str(), pending.source.c_str());

			evidence.appliedSnapshotGeneration = 15;
			evidence.currentSnapshotGeneration = 16;
			Assert::IsFalse(QueueProfileRestartPolicy::
				ConsumeIfSatisfiedByFreshConstruction(
					pending, evidence, satisfied));
			Assert::IsTrue(pending.pending);

			evidence.appliedSnapshotGeneration = 16;
			evidence.appliedProfile = "vp_60";
			evidence.currentProfile = "vp_60";
			Assert::IsFalse(QueueProfileRestartPolicy::
				ConsumeIfSatisfiedByFreshConstruction(
					pending, evidence, satisfied));
			Assert::IsTrue(pending.pending);
			Assert::AreEqual("rule-context:renderer-shortcut",
				pending.source.c_str());
		}

		TEST_METHOD(UnifiedProfileRuntimeReloadsEditedViewportAndKeepsSelection)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-live-profile-reload.cfg";
			auto writeConfiguration = [&path](const char* scopeAspect)
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[vprenderer.viewport]\n"
					"when: $key==\"F3\"\n"
					"screen_aspect: 16:9\n"
					"[vprenderer.viewport.scope]\n"
					"when: $key==\"F2\"\n"
					"screen_aspect: " << scopeAspect << "\n";
			};

			writeConfiguration("2.35:1");
			ConfigFile initialConfig;
			Assert::IsTrue(initialConfig.Load(path));
			std::string error;
			UnifiedProfileRuntime::Runtime runtime;
			Assert::IsTrue(runtime.Initialize(initialConfig,
				[](const std::string&, std::string&) { return false; }, error),
				std::wstring(error.begin(), error.end()).c_str());
			UnifiedProfileRuntime::SelectionResult selected;
			Assert::IsTrue(runtime.SelectKey("F2",
				[](const std::string&, std::string&) { return false; },
				selected, error));
			Assert::AreEqual("scope",
				selected.snapshot->viewport.profile.c_str());

			writeConfiguration("2.40:1");
			ConfigFile editedConfig;
			Assert::IsTrue(editedConfig.Load(path));
			UnifiedProfileRuntime::RefreshResult reloaded;
			Assert::IsTrue(runtime.Reload(editedConfig,
				[](const std::string&, std::string&) { return false; },
				reloaded, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::IsTrue(reloaded.changed);
			Assert::AreEqual("scope",
				reloaded.snapshot->viewport.profile.c_str());
			Assert::AreEqual(12ull,
				reloaded.snapshot->viewport.screenAspect.numerator);
			Assert::AreEqual(5ull,
				reloaded.snapshot->viewport.screenAspect.denominator);
			DeleteFileA(path.c_str());
		}


        TEST_METHOD(SubtitleHdrAnalysisOverridesLegacyZoomForEveryStyle)
        {
            for(const char* style : {"classic","generated_gray","black","off"})
                for(bool explicitOverride : {false,true}) {
                    CachedConfigTestFile fixture;
                    {
                        std::ofstream file(fixture.path);
                        file << "[vprenderer.zoom.Legacy]\nhdr_peak_analysis_picture_only: true\n"
                            "hdr_peak_analysis_motion_compensation: false\nhdr_peak_analysis_height_percent: 68\n"
                            "hdr_peak_analysis_position: bottom\n[vprenderer.subtitles.Current]\ntype: " << style << "\n";
                        if(explicitOverride) file << "hdr_peak_analysis_picture_only: false\n"
                            "hdr_peak_analysis_motion_compensation: true\nhdr_peak_analysis_height_percent: 80\n"
                            "hdr_peak_analysis_position: top\n";
                    }
                    ConfigFile config;Assert::IsTrue(config.Load(fixture.path));
                    UnifiedProfileRuntime::Runtime runtime;std::string error;
                    Assert::IsTrue(runtime.Initialize(config,[](const std::string&,std::string&){return false;},error),std::wstring(error.begin(),error.end()).c_str());
                    const auto& view=runtime.GetSnapshot()->viewport;
                    Assert::AreEqual(!explicitOverride,view.hdrPeakAnalysisPictureOnly);
                    Assert::AreEqual(explicitOverride,view.hdrPeakAnalysisMotionCompensation);
                    Assert::AreEqual(explicitOverride?80:68,view.hdrPeakAnalysisHeightPercent);
                    Assert::AreEqual(std::string(explicitOverride?"top":"bottom"),view.hdrPeakAnalysisPosition);
                }
            std::string expected;
            Assert::IsFalse(RendererProfileConfig::ValidateProfileSetting("subtitles","hdr_peak_analysis_height_percent","9",expected));
            Assert::IsFalse(RendererProfileConfig::ValidateProfileSetting("subtitles","hdr_peak_analysis_picture_only","maybe",expected));
        }

        TEST_METHOD(ClassicSubtitleDefaultsRestoreDriftAndPreserveExplicitZero)
        {
            for (bool explicitZero : { false, true }) {
                CachedConfigTestFile fixture;
                {
                    std::ofstream file(fixture.path);
                    // Legacy values must not leak into the new independent profile.
                    file << "[vprenderer.zoom.Old]\nsubtitle_engage_drift_ms: 999\nsubtitle_padding_pixels: 99\n"
                        "[vprenderer.subtitles.Classic]\ntype: classic\n";
                    if (explicitZero) file << "offset_pixels: 0\nsubtitle_engage_drift_ms: 0\nsubtitle_release_drift_ms: 0\nsubtitle_target_buffer_pixels: 0\n";
                }
                ConfigFile config; Assert::IsTrue(config.Load(fixture.path));
                std::string error; UnifiedProfileRuntime::Runtime runtime;
                Assert::IsTrue(runtime.Initialize(config,[](const std::string&,std::string&){return false;},error),std::wstring(error.begin(),error.end()).c_str());
                const auto& view=runtime.GetSnapshot()->viewport;
                Assert::IsTrue(view.subtitleFit);
                Assert::AreEqual(uint64_t(2000),view.subtitleHoldMilliseconds);
                Assert::AreEqual(uint64_t(explicitZero ? 0 : 500),view.subtitleEngageDriftMilliseconds);
                Assert::AreEqual(uint64_t(explicitZero ? 0 : 2000),view.subtitleReleaseDriftMilliseconds);
                Assert::AreEqual(explicitZero ? 0 : 20,view.subtitlePaddingPixels);
                Assert::AreEqual(explicitZero ? 0 : 10,view.subtitleTargetBufferPixels);
            }
        }

        TEST_METHOD(SubtitleAnalysisCadenceIsAnExplicitProfileChoice)
        {
            std::string expected;
            for(const auto value:{"paired","every_frame"})
                Assert::IsTrue(RendererProfileConfig::ValidateProfileSetting("subtitles","subtitle_analysis_cadence",value,expected));
            for(const auto value:{"","skip","2","off"})
                Assert::IsFalse(RendererProfileConfig::ValidateProfileSetting("subtitles","subtitle_analysis_cadence",value,expected));
        }
        TEST_METHOD(SubtitleSpatialCleanupModesValidateWithoutChangingLegacyChoices)
        {
            std::string expected;
            for(const auto value:{"mirror","stretch","temporal","surround"})
                Assert::IsTrue(RendererProfileConfig::ValidateProfileSetting("subtitles","cleanup_fill",value,expected));
            for(const auto value:{"","unknown","surrounding","2"})
                Assert::IsFalse(RendererProfileConfig::ValidateProfileSetting("subtitles","cleanup_fill",value,expected));
        }
        TEST_METHOD(SubtitleBackgroundLayoutDefaultsValidationAndLiveProfilePolicy)
        {
            std::string expected;
            for(const char* value:{"true","false","on","off","1","0"})
                Assert::IsTrue(RendererProfileConfig::ValidateProfileSetting("subtitles","rounded_corners",value,expected));
            for(const char* value:{"extend","float"})
                Assert::IsTrue(RendererProfileConfig::ValidateProfileSetting("subtitles","background_edge",value,expected));
            Assert::IsFalse(RendererProfileConfig::ValidateProfileSetting("subtitles","rounded_corners","maybe",expected));
            Assert::IsFalse(RendererProfileConfig::ValidateProfileSetting("subtitles","background_edge","auto",expected));
            for(const char* type:{"off","classic","generated_gray","black"}) {
                std::map<std::string,std::string> values{{"type",type}};
                auto layout=RendererProfileConfig::ResolveSubtitleBackgroundLayout(values);
                Assert::IsTrue(layout.roundedCorners && !layout.floatBackground);
                values["rounded_corners"]="false";values["background_edge"]="float";
                layout=RendererProfileConfig::ResolveSubtitleBackgroundLayout(values);
                const bool moved=std::string(type)=="generated_gray" || std::string(type)=="black";
                Assert::IsTrue(layout.roundedCorners==!moved && layout.floatBackground==moved);
                values["rounded_corners"]="bad";values["background_edge"]="bad";
                layout=RendererProfileConfig::ResolveSubtitleBackgroundLayout(values);
                Assert::IsTrue(layout.roundedCorners && !layout.floatBackground);
            }
            for(const char* type:{"generated_gray","black"}) {
                CachedConfigTestFile fixture;
                { std::ofstream file(fixture.path);file<<"[vprenderer.subtitles.Shape]\ntype: "<<type<<"\nrounded_corners: false\nbackground_edge: float\n"; }
                ConfigFile config;Assert::IsTrue(config.Load(fixture.path));
                RendererProfileConfig::Model model;std::string error;
                Assert::IsTrue(RendererProfileConfig::Read(config,model,error));
                const auto layout=RendererProfileConfig::ResolveSubtitleBackgroundLayout(model.profiles.at("subtitles.shape").settings);
                Assert::IsTrue(!layout.roundedCorners && layout.floatBackground);
            }
            for(const char* key:{"rounded_corners","background_edge"})
                Assert::IsTrue(ConfigurationApplyPolicy::ClassifyChange({"vprenderer.subtitles.Shape",key})==ConfigurationApplyPolicy::Action::ApplyProfiles);
        }

        TEST_METHOD(ArOscillationProtectionResolvesSelectedZoomInSeconds)
        {
            CachedConfigTestFile fixture;
            { std::ofstream file(fixture.path); file <<
                "[vprenderer.viewport.Scope]\nscreen_aspect: 2.35:1\nar_oscillation_protection_seconds: 3.25\n"
                "[vprenderer.zoom.First]\nlabel: Inherit screen\n"
                "[vprenderer.zoom.Off]\nar_oscillation_protection_seconds: 0\n"
                "[vprenderer.zoom.Long]\nar_oscillation_protection_seconds: 20\n"; }
            ConfigFile config;
            Assert::IsTrue(config.Load(fixture.path));
            RendererProfileConfig::Model model;
            RendererProfileConfig::ResolvedViewport viewport;
            std::string error;
            Assert::IsTrue(RendererProfileConfig::Read(config,model,error));
            Assert::IsTrue(RendererProfileConfig::ResolveViewport(model,"default",1,viewport,error));
            Assert::AreEqual(2000u,viewport.arOscillationProtectionMs);
            Assert::IsTrue(RendererProfileConfig::ResolveViewport(model,"scope",2,viewport,error));
            Assert::IsTrue(RendererProfileConfig::ResolveZoom(model,"first",viewport,error));
            Assert::AreEqual(3250u,viewport.arOscillationProtectionMs);
            Assert::IsTrue(RendererProfileConfig::ResolveZoom(model,"off",viewport,error));
            Assert::AreEqual(0u,viewport.arOscillationProtectionMs);
            Assert::IsTrue(RendererProfileConfig::ResolveZoom(model,"long",viewport,error));
            Assert::AreEqual(20000u,viewport.arOscillationProtectionMs);
            CachedConfigTestFile rootFixture;
            { std::ofstream file(rootFixture.path); file <<
                "[vprenderer.zoom]\nar_oscillation_protection_seconds: 0.75\n"
                "[vprenderer.zoom.Inherited]\nlabel: Inherited\n"; }
            ConfigFile rootConfig;
            Assert::IsTrue(rootConfig.Load(rootFixture.path));
            RendererProfileConfig::Model rootModel;
            Assert::IsTrue(RendererProfileConfig::Read(rootConfig,rootModel,error));
            Assert::IsTrue(RendererProfileConfig::ResolveZoom(rootModel,"inherited",viewport,error));
            Assert::AreEqual(750u,viewport.arOscillationProtectionMs);
            for (const char* invalid : {"-0.1", "20.001", "NaN", "inf", "seconds"})
                Assert::IsFalse(RendererProfileConfig::ValidateProfileSetting("zoom",
                    "ar_oscillation_protection_seconds",invalid,error));
        }

        TEST_METHOD(OffZoomHoldIsIndependentBoundedAndDefaultsToTwoSeconds)
        {
            std::string expected;
            Assert::AreEqual(uint64_t(2000),RendererProfileConfig::ResolveOffZoomHoldMs({}));
            for(const char* value:{"0","0.25","2","5.5","30"}) {
                Assert::IsTrue(RendererProfileConfig::ValidateProfileSetting("subtitles","off_zoom_hold_seconds",value,expected));
                CachedConfigTestFile fixture;
                { std::ofstream file(fixture.path);file<<"[vprenderer.subtitles.Off]\ntype: off\noff_zoom_hold_seconds: "<<value<<"\nsubtitle_hold_seconds: 7\n"; }
                ConfigFile config;Assert::IsTrue(config.Load(fixture.path));RendererProfileConfig::Model model;std::string error;
                Assert::IsTrue(RendererProfileConfig::Read(config,model,error));
                const auto& settings=model.profiles.at("subtitles.off").settings;
                double seconds=0;Assert::IsTrue(DisplayRuleExpression::ParseNumber(value,seconds));
                Assert::AreEqual(uint64_t(std::llround(seconds*1000)),RendererProfileConfig::ResolveOffZoomHoldMs(settings));
            }
            for(const char* value:{"-1","31","nan","inf","two",""}) {
                Assert::IsFalse(RendererProfileConfig::ValidateProfileSetting("subtitles","off_zoom_hold_seconds",value,expected));
                Assert::AreEqual(uint64_t(2000),RendererProfileConfig::ResolveOffZoomHoldMs({{"off_zoom_hold_seconds",value}}));
            }
            Assert::IsTrue(ConfigurationApplyPolicy::ClassifyChange({"vprenderer.subtitles.Off","off_zoom_hold_seconds"})==ConfigurationApplyPolicy::Action::ApplyProfiles);
        }

        TEST_METHOD(SubtitleTextReductionIsOptionalBoundedAndMovedProfileOnly)
        {
            std::string expected;
            for(const char* value:{"0","1","25","50","75"})
                Assert::IsTrue(RendererProfileConfig::ValidateProfileSetting("subtitles","text_reduction_percent",value,expected));
            for(const char* value:{"-1","76","100","25.5","none","","999999999999999"})
                Assert::IsFalse(RendererProfileConfig::ValidateProfileSetting("subtitles","text_reduction_percent",value,expected));
            for(const char* type:{"off","classic","generated_gray","black"}) {
                std::map<std::string,std::string> settings{{"type",type}};
                Assert::AreEqual(0,RendererProfileConfig::ResolveSubtitleTextReduction(settings));
                settings["text_reduction_percent"]="75";
                const bool moved=std::string(type)=="generated_gray" || std::string(type)=="black";
                Assert::AreEqual(moved?75:0,RendererProfileConfig::ResolveSubtitleTextReduction(settings));
                settings["text_reduction_percent"]="0";
                Assert::AreEqual(0,RendererProfileConfig::ResolveSubtitleTextReduction(settings));
                settings["text_reduction_percent"]="76";
                Assert::AreEqual(0,RendererProfileConfig::ResolveSubtitleTextReduction(settings));
            }
            for(const char* type:{"generated_gray","black"}) {
                CachedConfigTestFile fixture;
                { std::ofstream file(fixture.path);file<<"[vprenderer.subtitles.Small]\ntype: "<<type<<"\ntext_reduction_percent: 75\n"; }
                ConfigFile config;Assert::IsTrue(config.Load(fixture.path));
                RendererProfileConfig::Model model;std::string error;
                Assert::IsTrue(RendererProfileConfig::Read(config,model,error));
                Assert::AreEqual(75,RendererProfileConfig::ResolveSubtitleTextReduction(model.profiles.at("subtitles.small").settings));
            }
        }

        TEST_METHOD(ClassicSubtitleControlsResolveFromTheirOwnProfile)
        {
            CachedConfigTestFile fixture;
            {
                std::ofstream file(fixture.path);
                file << "[vprenderer.subtitles.Classic]\ntype: classic\noffset_pixels: 23\n"
                    "subtitle_hold_seconds: 1.5\nsubtitle_engage_drift_ms: 500\nsubtitle_release_drift_ms: 1700\nsubtitle_target_buffer_pixels: 12\n";
            }
            ConfigFile config; Assert::IsTrue(config.Load(fixture.path));
            std::string error; UnifiedProfileRuntime::Runtime runtime;
            Assert::IsTrue(runtime.Initialize(config,[](const std::string&,std::string&){return false;},error),std::wstring(error.begin(),error.end()).c_str());
            const auto& view=runtime.GetSnapshot()->viewport;
            Assert::IsTrue(view.subtitleFit);
            Assert::AreEqual(uint64_t(1500),view.subtitleHoldMilliseconds);
            Assert::AreEqual(uint64_t(500),view.subtitleEngageDriftMilliseconds);
            Assert::AreEqual(uint64_t(1700),view.subtitleReleaseDriftMilliseconds);
            Assert::AreEqual(23,view.subtitlePaddingPixels);
            Assert::AreEqual(12,view.subtitleTargetBufferPixels);
            std::string expected;
            Assert::IsFalse(RendererProfileConfig::ValidateProfileSetting("subtitles","subtitle_hold_seconds","0.1",expected));
            Assert::IsFalse(RendererProfileConfig::ValidateProfileSetting("subtitles","subtitle_target_buffer_pixels","51",expected));
            Assert::IsFalse(RendererProfileConfig::ValidateProfileSetting("subtitles","subtitle_engage_drift_ms","30001",expected));
        }

        TEST_METHOD(SubtitleProfilesCycleIndependentlyAndIgnoreLegacyKnobs)
        {
            CachedConfigTestFile fixture;
            {
                std::ofstream file(fixture.path);
                file << "[general]\npersist_profile_selection: false\n"
                    "[vprenderer]\nsubtitle_move_inset: broken-old-value\nsubtitle_cut_paste_test: true\n"
                    "[vprenderer.viewport.Scope]\nscreen_aspect: 2.35:1\nsubtitle_fit: false\n"
                    "[vprenderer.zoom.Fill]\nautomatic_crop: true\nsubtitle_padding_pixels: 499\n"
                    "[vprenderer.subtitles.Classic]\ntype: classic\noffset_pixels: 15\ncycle_shortcut: Ctrl+Shift+T\n"
                    "[vprenderer.subtitles.Gray]\ntype: generated_gray\ncycle_shortcut: Ctrl+Shift+T\n"
                    "[vprenderer.subtitles.Black]\ntype: black\ncycle_shortcut: Ctrl+Shift+T\n"
                    "[vprenderer.subtitles.Off]\ntype: off\ncycle_shortcut: Ctrl+Shift+T\n";
            }
            ConfigFile config; Assert::IsTrue(config.Load(fixture.path));
            std::string error;
            RendererProfileConfig::Model model;
            Assert::IsTrue(RendererProfileConfig::Read(config,model,error),std::wstring(error.begin(),error.end()).c_str());
            Assert::IsTrue(model.profiles.at("display.base").settings.count("subtitle_move_inset")==0);
            Assert::IsTrue(model.profiles.at("zoom.fill").settings.count("subtitle_padding_pixels")==0);
            Assert::AreEqual(std::string("15"),model.profiles.at("subtitles.gray").settings.at("offset_pixels"));
            UnifiedProfileRuntime::Runtime runtime;
            const auto lookup=[](const std::string&,std::string&){return false;};
            Assert::IsTrue(runtime.Initialize(config,lookup,error),std::wstring(error.begin(),error.end()).c_str());
            Assert::IsTrue(runtime.GetSnapshot()->viewport.subtitleFit);
            UnifiedProfileRuntime::SelectionResult selection;
            for(const char* name:{"gray","black","off","classic"}) {
                Assert::IsTrue(runtime.SelectCycleKey("Ctrl+Shift+T",lookup,selection,error));
                Assert::AreEqual(std::string(name),selection.snapshot->effectiveSelections.at("subtitles").front());
                Assert::AreEqual(std::string("scope"),selection.snapshot->viewport.profile);
                Assert::AreEqual(std::string("fill"),selection.snapshot->viewport.zoomProfile);
                Assert::IsTrue(selection.snapshot->viewport.automaticCrop);
                Assert::AreEqual(std::string(name)=="classic",selection.snapshot->viewport.subtitleFit);
                Assert::AreEqual(15,selection.snapshot->viewport.subtitlePaddingPixels);
            }
            Assert::AreEqual(std::string("vprenderer.subtitles"),ConfigurationApplyPolicy::OrderedProfileGroup("vprenderer.subtitles.gray"));
            std::string expected;
            Assert::IsFalse(RendererProfileConfig::ValidateProfileSetting("subtitles","type","blend",expected));
            Assert::IsFalse(RendererProfileConfig::ValidateProfileSetting("subtitles","offset_pixels","501",expected));
            Assert::IsFalse(RendererProfileConfig::ValidateProfileSetting("subtitles","subtitle_move_inset","15",expected));
            const auto osd=ProfileChangeOverlay::CollectAll({{"subtitles","gray"}});
            Assert::AreEqual(size_t(1),osd.size());
            Assert::AreEqual(std::string("Subtitles"),osd.front().label);
        }

		TEST_METHOD(ZoomShortcutNeverChangesSelectedScreenProfile)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-independent-zoom.cfg";
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[vprenderer.viewport]\n"
					"screen_aspect: 16:9\n"
					"[vprenderer.viewport.scope]\n"
					"when: $key==\"F2\"\n"
					"screen_aspect: 2.35:1\n"
					"[vprenderer.zoom]\n"
					"crop_narrower_content_to_fill_screen: true\n"
					"[vprenderer.zoom.scope]\n"
					"when: $key==\"F2\"\n"
					"crop_narrower_content_to_fill_screen: false\n"
					"[vprenderer.zoom.scope_and_crop]\n"
					"when: $key==\"Shift+2\"\n"
					"crop_narrower_content_aspect_limit: 2.20:1\n";
			}

			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			std::string error;
			UnifiedProfileRuntime::Runtime runtime;
			Assert::IsTrue(runtime.Initialize(config,
				[](const std::string&, std::string&) { return false; }, error),
				std::wstring(error.begin(), error.end()).c_str());
			UnifiedProfileRuntime::SelectionResult selected;
			Assert::IsTrue(runtime.SelectKey("F2",
				[](const std::string&, std::string&) { return false; },
				selected, error));
			Assert::AreEqual("scope", selected.snapshot->viewport.profile.c_str());
			Assert::AreEqual("scope", selected.snapshot->viewport.zoomProfile.c_str());
			Assert::AreEqual(2.35, selected.snapshot->viewport.screenAspect.value,
				0.000001);
			Assert::IsFalse(selected.snapshot->viewport.cropNarrowerContentToFillScreen);

			Assert::IsTrue(runtime.SelectKey("Shift+2",
				[](const std::string&, std::string&) { return false; },
				selected, error));
			Assert::AreEqual("scope", selected.snapshot->viewport.profile.c_str());
			Assert::AreEqual("scope_and_crop",
				selected.snapshot->viewport.zoomProfile.c_str());
			Assert::AreEqual(2.35, selected.snapshot->viewport.screenAspect.value,
				0.000001);
			Assert::IsTrue(selected.snapshot->viewport.cropNarrowerContentToFillScreen);
			Assert::IsTrue(selected.snapshot->viewport.hasCropNarrowerContentAspectLimit);
			Assert::AreEqual(2.20,
				selected.snapshot->viewport.cropNarrowerContentAspectLimit.value,
				0.000001);
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(Vp0103VerticalAlignmentDefaultsValidatesAndPublishes)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-vp0103-vertical-alignment.cfg";
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[general]\nrenderer: VideoProcessor Renderer (Alpha)\n"
					"profile_update_mode: never\n"
					"[vprenderer.viewport]\nscreen_aspect: 16:9\n"
					"[vprenderer.viewport.scope]\nwhen: $key==\"F2\"\n"
					"screen_aspect: 16:9\nvertical_alignment: BOTTOM\n"
					"crop_narrower_content_to_fill_screen: true\n"
					"crop_narrower_content_aspect_limit: 2.20:1\n"
					"crop_wider_content_to_fill_screen: true\n"
					"crop_wider_content_aspect_limit: 2.76:1\n"
					"subtitle_fit: true\n";
			}

			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			std::string error;
			RendererProfileConfig::Model model;
			Assert::IsTrue(RendererProfileConfig::Read(config, model, error),
				std::wstring(error.begin(), error.end()).c_str());
			RendererProfileConfig::ResolvedViewport base;
			Assert::IsTrue(RendererProfileConfig::ResolveViewport(
				model, "base", 1, base, error));
			Assert::AreEqual("center", base.verticalAlignment.c_str());
			RendererProfileConfig::ResolvedViewport scope;
			Assert::IsTrue(RendererProfileConfig::ResolveViewport(
				model, "scope", 2, scope, error));
			Assert::AreEqual("bottom", scope.verticalAlignment.c_str());
			Assert::IsTrue(scope.cropNarrowerContentToFillScreen);
			Assert::IsTrue(scope.hasCropNarrowerContentAspectLimit);
			Assert::AreEqual(2.20,
				scope.cropNarrowerContentAspectLimit.value, 0.000001);
			Assert::IsTrue(scope.cropWiderContentToFillScreen);
			Assert::IsTrue(scope.hasCropWiderContentAspectLimit);
			Assert::AreEqual(2.76,
				scope.cropWiderContentAspectLimit.value, 0.000001);

			UnifiedProfileRuntime::Runtime runtime;
			Assert::IsTrue(runtime.Initialize(config,
				[](const std::string&, std::string&) { return false; }, error));
			UnifiedProfileRuntime::SelectionResult selected;
			Assert::IsTrue(runtime.SelectKey("F2",
				[](const std::string&, std::string&) { return false; },
				selected, error));
			std::string published;
			Assert::IsTrue(selected.snapshot->variables.Lookup(
				"vertical_alignment", published));
			Assert::AreEqual("bottom", published.c_str());
			const StateVariables::Value* narrowerAspectLimit =
				selected.snapshot->variables.Find(
					"$crop_narrower_content_aspect_limit");
			Assert::IsNotNull(narrowerAspectLimit);
			Assert::IsTrue(narrowerAspectLimit->type ==
				StateVariables::ValueType::Aspect);
			Assert::AreEqual(2.20, narrowerAspectLimit->number, 0.000001);
			const StateVariables::Value* widerAspectLimit =
				selected.snapshot->variables.Find(
					"$crop_wider_content_aspect_limit");
			Assert::IsNotNull(widerAspectLimit);
			Assert::IsTrue(widerAspectLimit->type ==
				StateVariables::ValueType::Aspect);
			Assert::AreEqual(2.76, widerAspectLimit->number, 0.000001);

			// Optional limits are best-effort. A legacy or malformed value must not
			// reject the complete renderer configuration.
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[general]\nrenderer: VideoProcessor Renderer (Alpha)\n"
					"[vprenderer.viewport]\n"
					"screen_aspect: 2.35:1\n"
					"crop_narrower_content_aspect_limit: 2.20:1\n"
					"crop_wider_content_aspect_limit: 2.76:1\n"
					"[vprenderer.viewport.scope]\nwhen: $key==\"F2\"\n"
					"crop_narrower_content_aspect_limit: legacy-missing\n"
					"crop_wider_content_aspect_limit: not-a-ratio\n";
			}
			Assert::IsTrue(config.Load(path));
			error.clear();
			Assert::IsTrue(RendererProfileConfig::Read(config, model, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::IsTrue(RendererProfileConfig::ResolveViewport(
				model, "scope", 3, scope, error));
			Assert::IsFalse(scope.hasCropNarrowerContentAspectLimit);
			Assert::IsFalse(scope.hasCropWiderContentAspectLimit);

			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[vprenderer.viewport]\n"
					"crop_narrower_content_aspect_limit: not-a-ratio\n"
					"crop_wider_content_aspect_limit: 4.1:1\n";
			}
			Assert::IsTrue(config.Load(path));
			error.clear();
			Assert::IsTrue(RendererProfileConfig::Read(config, model, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::IsTrue(RendererProfileConfig::ResolveViewport(
				model, "base", 4, base, error));
			Assert::IsFalse(base.hasCropNarrowerContentAspectLimit);
			Assert::IsFalse(base.hasCropWiderContentAspectLimit);
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(Vp0098RejectsRemovedSecondScreenAspect)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-vp0098-single-screen-aspect.cfg";
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[vprenderer.viewport.scope]\n"
					"when: $key==\"F2\"\n"
					"screen_aspect: 2.35:1\n"
					"physical_screen_aspect: 2.35:1\n";
			}

			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			RendererProfileConfig::Model model;
			std::string error;
			Assert::IsFalse(RendererProfileConfig::Read(config, model, error));
			Assert::IsTrue(error.find("physical_screen_aspect") !=
				std::string::npos);
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(UnifiedActionsPublishCommittedSourceAndProfileEvents)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-unified-actions.cfg";
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[general]\nrenderer: VideoProcessor Renderer (Alpha)\n"
					"[queue]\nqueue_size: 16\n"
					"[queue.low_latency]\nwhen: $eotf==\"pq\"\nqueue_size: 1\n"
					"[vprenderer]\nquality: high\n"
					"[vprenderer.color.rec709]\nshortcut: F5\n"
					"sdr_target_primaries: REC709\n"
					"[vprenderer.color.bt2020]\nshortcut: F6\n"
					"sdr_target_primaries: BT2020\n"
					"[vprenderer.viewport]\nlabel: 16x9\nscreen_aspect: 16:9\n"
					"[vprenderer.viewport.scope]\nwhen: $eotf==\"pq\"\n"
					"label: Scope\nscreen_aspect: 2.35:1\nautomatic_crop: true\n"
					"[actions.committed_scope_pq]\n"
					"on: state.committed\n"
					"when: $eotf==\"pq\" && $profile.viewport==\"scope\" && $previous.eotf==\"sdr\"\n"
					"run: C:\\Windows\\System32\\cmd.exe /c exit 0\n"
					"[actions.eotf_pq]\n"
					"on: source.eotf.changed\n"
					"when: $eotf==\"pq\" && $previous.eotf==\"sdr\"\n"
					"run: C:\\Windows\\System32\\cmd.exe /c exit 0\n"
					"[actions.eotf_context]\n"
					"on: source.eotf.changed\n"
					"when: $primaries==\"rec709\"\n"
					"run: C:\\Windows\\System32\\cmd.exe ${eotf} ${primaries} ${previous.eotf} ${profile.viewport} ${event} ${event_reason}\n"
					"[actions.rec709]\n"
					"on: source.primaries.changed\n"
					"when: $primaries==\"rec709\"\n"
					"run: C:\\Windows\\System32\\cmd.exe /c exit 0\n"
					"[actions.scope_entered]\n"
					"on: profile.viewport.changed\n"
					"when: $profile.viewport==\"scope\"\n"
					"run: C:\\Windows\\System32\\cmd.exe /c exit 0\n"
					"[actions.scope_visible_name]\n"
					"on: profile.viewport.changed\n"
					"when: $screen_config==\"Scope\"\n"
					"run: C:\\Windows\\System32\\cmd.exe /c exit 0\n"
					"[actions.scope_left]\n"
					"on: profile.viewport.changed\n"
					"when: $previous_profile.viewport==\"scope\" && $profile.viewport==\"base\"\n"
					"run: C:\\Windows\\System32\\cmd.exe /c exit 0\n"
					"[actions.queue_canonical]\n"
					"on: profile.queue.changed\n"
					"when: ${profile.queue}==\"low_latency\"\n"
					"run: C:\\Windows\\System32\\cmd.exe ${profile.queue}\n"
					"[actions.queue_ui_label]\n"
					"on: profile.queue.changed\n"
					"when: ${profile.queue}==\"Low Latency\"\n"
					"run: C:\\Windows\\System32\\cmd.exe ${profile.queue}\n"
					"[actions.queue_ui_label_left]\n"
					"on: profile.queue.changed\n"
					"when: ${previous_profile.queue}==\"Low Latency\" && ${profile.queue}==\"base\"\n"
					"run: C:\\Windows\\System32\\cmd.exe /c exit 0\n"
					"[actions.color_bt2020]\n"
					"on: profile.color.changed\n"
					"when: $profile.color==\"bt2020\" && $previous_profile.color==\"rec709\"\n"
					"coalesce_role: color-state\n"
					"delay_seconds: 0\n"
					"run: C:\\Windows\\System32\\cmd.exe /c exit 0\n"
					"[actions.renderer_scope_ready]\n"
					"on: renderer.ready\n"
					"when: $event_reason==\"renderer_ready\" && $profile.viewport==\"scope\"\n"
					"run: C:\\Windows\\System32\\cmd.exe /c exit 0\n"
					"[actions.refresh_values]\n"
					"on: refresh.applied\n"
					"when: $requested_refresh==\"59.94\"\n"
					"run: C:\\Windows\\System32\\cmd.exe ${actual_refresh} ${requested_refresh} ${previous_refresh}\n"
					"[actions.any_commit]\n"
					"on: state.committed\n"
					"run: C:\\Windows\\System32\\cmd.exe /c exit 0\n"
					"[actions.incomplete_draft]\n"
					"enabled: false\n"
					"on: not.a.real.event\n"
					"when: (\n"
					"run: sd\n"
					"renderer: unavailable\n";
			}

			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			std::string error;
			RendererProfileConfig::Model model;
			Assert::IsTrue(RendererProfileConfig::Read(config, model, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::AreEqual(static_cast<size_t>(14), model.actions.size());
			const auto configuredColorAction = std::find_if(model.actions.begin(),
				model.actions.end(), [](const auto& action)
				{
					return action.name == "color_bt2020";
				});
			Assert::IsTrue(configuredColorAction != model.actions.end());
			Assert::AreEqual("color-state",
				configuredColorAction->coalesceRole.c_str());
			Assert::AreEqual(0, configuredColorAction->delaySeconds);

			auto source = [](const char* eotf, const char* primaries)
			{
				return [eotf, primaries](const std::string& name,
					std::string& value)
				{
					if (name == "eotf" || name == "transfer")
					{
						value = eotf;
						return true;
					}
					if (name == "primaries" || name == "colorspace")
					{
						value = primaries;
						return true;
					}
					return false;
				};
			};
			auto hasInvocation = [](const std::vector<
				UnifiedProfileRuntime::ActionInvocation>& actions,
				const char* actionName, const char* event)
			{
				return std::any_of(actions.begin(), actions.end(),
					[actionName, event](const UnifiedProfileRuntime::ActionInvocation& action)
					{
						return action.action.name == actionName &&
							action.event == event;
					});
			};

			UnifiedProfileRuntime::Runtime runtime;
			Assert::IsTrue(runtime.Initialize(config, source("sdr", "bt2020"), error),
				std::wstring(error.begin(), error.end()).c_str());
			UnifiedProfileRuntime::RefreshResult entered;
			Assert::IsTrue(runtime.Refresh(source("pq", "rec709"), entered, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::IsTrue(entered.changed);
			Assert::AreEqual("scope", entered.snapshot->viewport.profile.c_str());
			Assert::IsTrue(hasInvocation(entered.actions,
				"committed_scope_pq", "state.committed"));
			Assert::IsTrue(hasInvocation(entered.actions,
				"any_commit", "state.committed"));
			Assert::IsTrue(hasInvocation(entered.actions,
				"eotf_pq", "source.eotf.changed"));
			const auto context = std::find_if(entered.actions.begin(),
				entered.actions.end(), [](const UnifiedProfileRuntime::ActionInvocation& action)
				{
					return action.action.name == "eotf_context" &&
						action.event == "source.eotf.changed";
				});
			Assert::IsTrue(context != entered.actions.end());
			Assert::AreEqual(
				"pq rec709 sdr scope source.eotf.changed source",
				context->action.arguments.c_str());
			Assert::IsTrue(hasInvocation(entered.actions,
				"rec709", "source.primaries.changed"));
			Assert::IsTrue(hasInvocation(entered.actions,
				"scope_entered", "profile.viewport.changed"));
			Assert::IsTrue(hasInvocation(entered.actions,
				"scope_visible_name", "profile.viewport.changed"));
			std::string visibleScreenConfig;
			Assert::IsTrue(entered.snapshot->LookupVariable(
				"screen_config", visibleScreenConfig));
			Assert::AreEqual("Scope", visibleScreenConfig.c_str());
			Assert::IsTrue(hasInvocation(entered.actions,
				"queue_canonical", "profile.queue.changed"));
			const auto queueUiLabel = std::find_if(entered.actions.begin(),
				entered.actions.end(), [](const UnifiedProfileRuntime::ActionInvocation& action)
				{
					return action.action.name == "queue_ui_label" &&
						action.event == "profile.queue.changed";
				});
			Assert::IsTrue(queueUiLabel != entered.actions.end());
			Assert::AreEqual("low_latency", queueUiLabel->action.arguments.c_str());

			std::vector<UnifiedProfileRuntime::ActionInvocation> ready;
			Assert::IsTrue(runtime.CollectActionInvocations("renderer.ready",
				"renderer_ready", nullptr, entered.snapshot, ready, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::IsTrue(hasInvocation(ready, "renderer_scope_ready",
				"renderer.ready"));

			std::vector<UnifiedProfileRuntime::ActionInvocation> refresh;
			const EventActionLauncher::ActionValueLookup refreshValues =
				[](const std::string& variable, std::string& value)
				{
					const std::map<std::string, std::string> values = {
						{ "actual_refresh", "59.9401" },
						{ "requested_refresh", "59.94" },
						{ "previous_refresh", "23.976" }
					};
					const auto found = values.find(variable);
					if (found == values.end()) return false;
					value = found->second;
					return true;
				};
			Assert::IsTrue(runtime.CollectActionInvocations("refresh.applied",
				"refresh", nullptr, entered.snapshot, refresh, error, refreshValues),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::IsTrue(hasInvocation(refresh, "refresh_values",
				"refresh.applied"));
			Assert::AreEqual("59.9401 59.94 23.976",
				refresh.front().action.arguments.c_str());

			UnifiedProfileRuntime::RefreshResult left;
			Assert::IsTrue(runtime.Refresh(source("sdr", "bt2020"), left, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::IsTrue(left.changed);
			Assert::AreEqual("base", left.snapshot->viewport.profile.c_str());
			Assert::IsTrue(hasInvocation(left.actions, "scope_left",
				"profile.viewport.changed"));
			Assert::IsTrue(hasInvocation(left.actions, "queue_ui_label_left",
				"profile.queue.changed"));

			// Establish the color selection explicitly before exercising the
			// Rec.709-to-BT.2020 transition. Persisted selections from a previous
			// test run are intentionally a fallback and must not make this action
			// assertion dependent on the temporary state file.
			UnifiedProfileRuntime::SelectionResult rec709Selection;
			Assert::IsTrue(runtime.SelectKey("F5", source("sdr", "bt2020"),
				rec709Selection, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::IsTrue(rec709Selection.changed);
			Assert::AreEqual("rec709", RendererProfileConfig::FormatSelection(
				rec709Selection.snapshot->effectiveSelections.at("color")).c_str());

			UnifiedProfileRuntime::SelectionResult colorSelection;
			Assert::IsTrue(runtime.SelectKey("F6", source("sdr", "bt2020"),
				colorSelection, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::IsTrue(colorSelection.changed);
			Assert::AreEqual("bt2020", RendererProfileConfig::FormatSelection(
				colorSelection.snapshot->effectiveSelections.at("color")).c_str());
			Assert::IsTrue(hasInvocation(colorSelection.actions, "color_bt2020",
				"profile.color.changed"));
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(PendingEventActionsCoalesceToNewestTrigger)
		{
			RendererProfileConfig::Model::EventAction action;
			action.name = "Renderer Nits";
			action.renderer = "VP Renderer";
			action.rendererSelectorIndex = 2;
			const std::string identity =
				EventActionLauncher::ActionIdentity(action);

			EventActionLauncher::PendingActionCoalescer coalescer;
			const uint64_t first = coalescer.Schedule(identity);
			const uint64_t second = coalescer.Schedule(identity);
			Assert::IsFalse(coalescer.Claim(identity, first));
			Assert::IsTrue(coalescer.Claim(identity, second));
			Assert::IsFalse(coalescer.Claim(identity, second));

			RendererProfileConfig::Model::EventAction sameAction = action;
			sameAction.rendererSelectorIndex = 3;
			const std::string sameIdentity =
				EventActionLauncher::ActionIdentity(sameAction);
			Assert::AreEqual(identity.c_str(), sameIdentity.c_str());
			const uint64_t other = coalescer.Schedule(sameIdentity);
			coalescer.CancelAll();
			Assert::IsFalse(coalescer.Claim(sameIdentity, other));

			RendererProfileConfig::Model::EventAction rec709 = action;
			rec709.name = "Rec709";
			rec709.coalesceRole = "Color State";
			RendererProfileConfig::Model::EventAction bt2020 = rec709;
			bt2020.name = "BT2020";
			const std::string colorIdentity =
				EventActionLauncher::ActionIdentity(rec709);
			Assert::AreEqual(colorIdentity.c_str(),
				EventActionLauncher::ActionIdentity(bt2020).c_str());
			const uint64_t oldColor = coalescer.Schedule(colorIdentity);
			const uint64_t newColor = coalescer.Schedule(colorIdentity);
			Assert::IsFalse(coalescer.Claim(colorIdentity, oldColor));
			Assert::IsTrue(coalescer.Claim(colorIdentity, newColor));
		}


        TEST_METHOD(ScreenIntentSurvivesRunningProfileScript)
        {
            for (const auto event : { "profile.viewport.changed", "profile.zoom.changed",
                "profile.color.changed", "profile.queue.changed", "profile.nls.changed" })
                Assert::IsFalse(EventActionLauncher::IsProfileActionFeedback(true, event, "manual"));
        }

        TEST_METHOD(RenderingFeedbackRemainsSuppressedDuringScriptOnly)
        {
            Assert::IsTrue(EventActionLauncher::IsProfileActionFeedback(true,
                "profile.display.changed", "manual"));
            Assert::IsFalse(EventActionLauncher::IsProfileActionFeedback(false,
                "profile.display.changed", "manual"));
            Assert::IsFalse(EventActionLauncher::IsProfileActionFeedback(true,
                "profile.display.changed", "cycle"));
            Assert::IsFalse(EventActionLauncher::IsProfileActionFeedback(true,
                "renderer.ready", "renderer_ready"));
        }

        TEST_METHOD(DelayedActionCannotClaimReusedGenerationAfterCompletion)
        {
            EventActionLauncher::PendingActionCoalescer queue;
            const auto stale = queue.Schedule("screen-state");
            const auto settled = queue.Schedule("screen-state");
            Assert::IsTrue(queue.Claim("screen-state", settled));
            const auto latest = queue.Schedule("screen-state");
            Assert::IsFalse(queue.Claim("screen-state", stale));
            Assert::IsTrue(queue.Claim("screen-state", latest));
        }

        TEST_METHOD(CanceledActionCannotClaimNewSelectionAfterReload)
        {
            EventActionLauncher::PendingActionCoalescer queue;
            const auto canceled = queue.Schedule("renderer-nits");
            queue.CancelAll();
            const auto current = queue.Schedule("renderer-nits");
            Assert::IsFalse(queue.Claim("renderer-nits", canceled));
            Assert::IsTrue(queue.Claim("renderer-nits", current));
        }


        TEST_METHOD(ScopeActionSurvivesOldRenderingFeedbackAndRepeatedSelections)
        {
            char directory[MAX_PATH] = {};
            Assert::IsTrue(GetTempPathA(ARRAYSIZE(directory), directory) > 0);
            const std::string path = std::string(directory) + "VP-action-latest-regression.cfg";
            {
                std::ofstream file(path);
                file << "[vprenderer.rec709_169]\nshortcut: Q\nsdr_target_nits: 113\n"
                    "[vprenderer.rec709_scope]\nshortcut: Ctrl+Q\nsdr_target_nits: 117\n"
                    "[vprenderer.viewport.wide]\nlabel: 16x9\nshortcut: F3\nscreen_aspect: 16:9\n"
                    "[vprenderer.viewport.scope]\nlabel: Scope\nshortcut: F2\nscreen_aspect: 2.35:1\n"
                    "[actions.screen_wide]\non: profile.viewport.changed\n"
                    "when: ${screen_config} == \"16x9\"\ncoalesce_role: screen-state\n"
                    "run: C:\\Windows\\System32\\cmd.exe /c exit 0\n"
                    "[actions.screen_scope]\non: profile.viewport.changed\n"
                    "when: ${screen_config} == \"Scope\"\ncoalesce_role: screen-state\n"
                    "run: C:\\Windows\\System32\\cmd.exe /c exit 0\n"
                    "[actions.rendering_feedback]\non: profile.display.changed\n"
                    "run: C:\\Windows\\System32\\cmd.exe /c exit 0\n"
                    "[actions.generic_feedback]\non: state.committed\n"
                    "run: C:\\Windows\\System32\\cmd.exe /c exit 0\n";
            }
            ConfigFile config;
            Assert::IsTrue(config.Load(path));
            UnifiedProfileRuntime::Runtime runtime;
            std::string error;
            const auto source = [](const std::string&, std::string&) { return false; };
            Assert::IsTrue(runtime.Initialize(config, source, error),
                std::wstring(error.begin(), error.end()).c_str());
            UnifiedProfileRuntime::SelectionResult selected;
            Assert::IsTrue(runtime.SelectKey("Ctrl+Q", source, selected, error));
            EventActionLauncher::PendingActionCoalescer queue;
            for (int cycle = 0; cycle < 3; ++cycle)
            {
                Assert::IsTrue(runtime.SelectKey("F3", source, selected, error));
                const auto old = queue.Schedule("screen-state");
                Assert::IsTrue(queue.Claim("screen-state", old)); // 16:9 script running
                Assert::IsTrue(runtime.SelectKey("F2", source, selected, error));
                Assert::AreEqual("scope", selected.snapshot->viewport.profile.c_str());
                const auto scope = std::find_if(selected.actions.begin(), selected.actions.end(),
                    [](const auto& a) { return a.action.name == "screen_scope"; });
                Assert::IsTrue(scope != selected.actions.end());
                Assert::IsFalse(EventActionLauncher::IsProfileActionFeedback(true, scope->event, scope->reason));
                const auto latest = queue.Schedule("screen-state");
                Assert::IsTrue(runtime.SelectKey("Q", source, selected, error)); // old script's key
                Assert::IsFalse(selected.actions.empty());
                Assert::IsTrue(EventActionLauncher::IsRenderingSelectionFeedback(true, selected.selections, false));
                Assert::IsTrue(std::any_of(selected.actions.begin(), selected.actions.end(),
                    [](const auto& a) { return a.event == "state.committed"; }));
                Assert::IsTrue(queue.Claim("screen-state", latest)); // queued Scope still runs
                Assert::IsTrue(runtime.SelectKey("Ctrl+Q", source, selected, error));
                Assert::AreEqual("scope", selected.snapshot->viewport.profile.c_str());
                Assert::IsTrue(runtime.SelectKey("Ctrl+Q", source, selected, error));
                Assert::IsFalse(selected.changed);
                Assert::IsTrue(selected.actions.empty()); // idempotent script does not loop
            }
            DeleteFileA(path.c_str());
        }

        TEST_METHOD(CoalescerReportsOnlyActualPendingReplacement)
        {
            EventActionLauncher::PendingActionCoalescer queue;
            bool replaced = true;
            const auto first = queue.Schedule("screen", &replaced);
            Assert::IsFalse(replaced);
            const auto next = queue.Schedule("screen", &replaced);
            Assert::IsTrue(replaced);
            Assert::IsFalse(queue.Claim("screen", first));
            Assert::IsTrue(queue.Claim("screen", next));
            const auto fresh = queue.Schedule("screen", &replaced);
            Assert::IsFalse(replaced);
            const auto color = queue.Schedule("color", &replaced);
            Assert::IsFalse(replaced);
            Assert::IsTrue(queue.Claim("color", color));
            Assert::IsTrue(queue.Claim("screen", fresh));
        }

        TEST_METHOD(RenderingFeedbackClassificationKeepsMixedAndCycleSelections)
        {
            std::vector<RendererProfileConfig::KeySelection> selection(1);
            selection[0].group = "display";
            Assert::IsTrue(EventActionLauncher::IsRenderingSelectionFeedback(true, selection, false));
            Assert::IsFalse(EventActionLauncher::IsRenderingSelectionFeedback(false, selection, false));
            Assert::IsFalse(EventActionLauncher::IsRenderingSelectionFeedback(true, selection, true));
            selection.emplace_back();
            selection.back().group = "viewport";
            Assert::IsFalse(EventActionLauncher::IsRenderingSelectionFeedback(true, selection, false));
            selection.erase(selection.begin());
            Assert::IsFalse(EventActionLauncher::IsRenderingSelectionFeedback(true, selection, false));
            selection.clear();
            Assert::IsFalse(EventActionLauncher::IsRenderingSelectionFeedback(true, selection, false));
        }

		TEST_METHOD(ProfileActionCircuitBreakerBoundsRecursiveLaunches)
		{
			using Decision = EventActionLauncher::ProfileActionCircuitBreaker::Decision;
			EventActionLauncher::ProfileActionCircuitBreaker breaker;
			for (uint64_t now : { 1000ull, 2000ull, 3000ull, 4000ull })
				Assert::AreEqual(static_cast<int>(Decision::Allow),
					static_cast<int>(breaker.BeginLaunch(now)));
			Assert::AreEqual(static_cast<int>(Decision::Tripped),
				static_cast<int>(breaker.BeginLaunch(5000)));
			Assert::AreEqual(static_cast<int>(Decision::Suppressed),
				static_cast<int>(breaker.BeginLaunch(12000)));
			Assert::AreEqual(static_cast<int>(Decision::Allow),
				static_cast<int>(breaker.BeginLaunch(15001)));
		}

		TEST_METHOD(ProfileChangeOverlayUsesFriendlyOrderedLabels)
		{
			const auto defaultTiming = ProfileChangeOverlay::ResolveTiming(5);
			Assert::IsTrue(defaultTiming.Enabled());
			Assert::AreEqual(5000ull, defaultTiming.totalMilliseconds);
			Assert::AreEqual(4125ull, defaultTiming.holdMilliseconds);
			Assert::AreEqual(875ull, defaultTiming.fadeMilliseconds);
			const auto disabledTiming = ProfileChangeOverlay::ResolveTiming(0);
			Assert::IsFalse(disabledTiming.Enabled());
			Assert::AreEqual(0ull, disabledTiming.totalMilliseconds);

			const std::map<std::string, std::string> previous = {
				{ "display", "rec709_169_med" },
				{ "color", "bt2020" },
				{ "viewport", "viewport_16x9" }
			};
			const std::map<std::string, std::string> current = {
				{ "display", "rec709_scope_med" },
				{ "color", "rec709" },
				{ "viewport", "scope" }
			};
			const auto items = ProfileChangeOverlay::CollectChanges(
				previous, current, "Scope");
			Assert::AreEqual(static_cast<size_t>(3), items.size());
			Assert::AreEqual("Rendering", items[0].label.c_str());
			Assert::AreEqual("Rec709 Scope Med", items[0].value.c_str());
			Assert::AreEqual("Color / Output", items[1].label.c_str());
			Assert::AreEqual("Rec709", items[1].value.c_str());
			Assert::AreEqual("Screen", items[2].label.c_str());
			Assert::AreEqual("Scope", items[2].value.c_str());
		}

		TEST_METHOD(ProfileOverlayIncludesQueueAndConfiguredNlsState)
		{
			const std::map<std::string, std::string> previous = {
				{ "display", "rec709_scope_med" },
				{ "queue", "standard" },
				{ "nls", "off" }
			};
			const std::map<std::string, std::string> current = {
				{ "display", "rec709_scope_med" },
				{ "queue", "low_latency" },
				{ "nls", "on:Nonlinear Stretch Protected" }
			};
			const auto changed = ProfileChangeOverlay::CollectChanges(
				previous, current);
			Assert::AreEqual(static_cast<size_t>(2), changed.size());
			Assert::AreEqual("Queue", changed[0].label.c_str());
			Assert::AreEqual("Low Latency", changed[0].value.c_str());
			Assert::AreEqual("NLS", changed[1].label.c_str());
			Assert::AreEqual("Nonlinear Stretch Protected",
				changed[1].value.c_str());
			Assert::IsTrue(changed[1].indicator ==
				ProfileChangeOverlay::Item::Indicator::On);

			const auto all = ProfileChangeOverlay::CollectAll(current);
			Assert::AreEqual(static_cast<size_t>(3), all.size());
			Assert::AreEqual("Rendering", all[0].label.c_str());
			Assert::AreEqual("Queue", all[1].label.c_str());
			Assert::AreEqual("NLS", all[2].label.c_str());

			const auto disabled = ProfileChangeOverlay::CollectChanges(
				current, previous);
			Assert::AreEqual(static_cast<size_t>(2), disabled.size());
			Assert::AreEqual("Off", disabled[1].value.c_str());
			Assert::IsTrue(disabled[1].indicator ==
				ProfileChangeOverlay::Item::Indicator::Off);

			const auto removed = ProfileChangeOverlay::CollectChanges(
				current, { { "display", "rec709_scope_med" },
					{ "queue", "low_latency" } });
			Assert::AreEqual(static_cast<size_t>(1), removed.size());
			Assert::AreEqual("NLS", removed.front().label.c_str());
			Assert::AreEqual("Off", removed.front().value.c_str());
			Assert::IsTrue(removed.front().indicator ==
				ProfileChangeOverlay::Item::Indicator::Off);
		}

		TEST_METHOD(ProfileOverlayDerivesShaderOffFromFilesNotNames)
		{
			RendererProfileConfig::Model model;
			RendererProfileConfig::Profile empty;
			empty.group = "nls";
			empty.name = "cinema";
			empty.label = "Cinema stretch";
			model.profiles.emplace("nls.cinema", empty);
			Assert::AreEqual("off", ProfileChangeOverlay::ShaderSelectionStatus(
				model, "nls", { "cinema" }).c_str(),
				L"A named profile with no shader files must be Off");

			RendererProfileConfig::Profile namedOff;
			namedOff.group = "nls";
			namedOff.name = "off";
			namedOff.label = "Off";
			namedOff.settings["hlsl_file"] = "NLS.hlsl";
			model.profiles.emplace("nls.off", namedOff);
			Assert::AreEqual("on:Off", ProfileChangeOverlay::ShaderSelectionStatus(
				model, "nls", { "off" }).c_str(),
				L"The word Off must not disable a configured shader profile");

			RendererProfileConfig::Profile sharpen;
			sharpen.group = "standard_shaders";
			sharpen.name = "adaptive_sharpen";
			sharpen.settings["glsl_file"] = "sharpen.glsl";
			model.profiles.emplace("standard_shaders.empty", empty);
			model.profiles.emplace("standard_shaders.adaptive_sharpen", sharpen);
			Assert::AreEqual("on:Adaptive Sharpen",
				ProfileChangeOverlay::ShaderSelectionStatus(model,
					"standard_shaders",
					{ "empty", "adaptive_sharpen" }).c_str());
		}

		TEST_METHOD(ProfileOverlayOmitsGroupsWithoutAChoice)
		{
			const std::map<std::string, std::string> selections = {
				{ "display", "cinema" },
				{ "queue", "normal" },
				{ "scaling", "sharp" },
				{ "nls", "on:Protected" }
			};
			const std::map<std::string, size_t> optionCounts = {
				{ "display", 3 },
				{ "queue", 1 },
				{ "scaling", 0 },
				{ "nls", 2 }
			};
			const auto filtered =
				ProfileChangeOverlay::FilterSingleOptionGroups(
					selections, optionCounts);
			Assert::AreEqual(static_cast<size_t>(2), filtered.size());
			Assert::IsTrue(filtered.find("display") != filtered.end());
			Assert::IsTrue(filtered.find("nls") != filtered.end());
			Assert::IsTrue(filtered.find("queue") == filtered.end());
			Assert::IsTrue(filtered.find("scaling") == filtered.end());
		}

		TEST_METHOD(ProfileOverlaySkipsResolutionWhenSelectionsAreUnchanged)
		{
			const RendererProfileConfig::Selections selections = {
				{ "display", { "cinema" } },
				{ "queue", { "low_latency" } }
			};
			Assert::IsTrue(ProfileChangeOverlay::NeedsSelectionResolution(
				false, selections, selections));
			Assert::IsFalse(ProfileChangeOverlay::NeedsSelectionResolution(
				true, selections, selections));

			auto changed = selections;
			changed["queue"] = { "normal" };
			Assert::IsTrue(ProfileChangeOverlay::NeedsSelectionResolution(
				true, selections, changed));
			Assert::IsTrue(ProfileChangeOverlay::NeedsSelectionResolution(
				true, selections, selections, true));
		}

		TEST_METHOD(LibplaceboPluginApiVersionCoversSnapshotsDiagnosticsAndExplicitLutReload)
		{
			// API 40 adds the expected video delay to the queue snapshot.
			// Host and renderer must reject older payload and vtable layouts.
			Assert::AreEqual(static_cast<uint32_t>(40),
				VP_LIBPLACEBO_PLUGIN_API_VERSION);
            using LutApplyMethod=void (IVideoRenderer::*)();
            const LutApplyMethod apply=&IVideoRenderer::RequestCalibrationLutReload;
            Assert::IsTrue(apply!=nullptr);
		}

        TEST_METHOD(ScaleOsdBooleanIsValidatedAndRestartsEitherRenderer)
        {
            CachedConfigTestFile temporaryFile;
            for (const char* value : { "true", "false", "on", "off", "2", "screen" })
            {
                {
                    std::ofstream file(temporaryFile.path, std::ios::out | std::ios::trunc);
                    Assert::IsTrue(file.is_open());
                    file << "[general]\nscale_osd: " << value << "\n[vprenderer]\nquality: high\n";
                    file.close();
                    Assert::IsFalse(file.fail());
                }
                ConfigFile config;
                Assert::IsTrue(config.Load(temporaryFile.path, ConfigFile::ReadPolicy::Fresh));
                std::string error;
                const bool valid = std::string(value) != "2" && std::string(value) != "screen";
                Assert::AreEqual(valid, MainConfigSchema::Validate(config, error));
                if (!valid)
                    Assert::IsTrue(error.find("scale_osd") != std::string::npos);
            }
            for (const bool directShow : { false, true })
                Assert::IsTrue(ConfigurationApplyPolicy::Action::RestartRenderer ==
                    ConfigurationApplyPolicy::ClassifyChange({ "general", "scale_osd" }, directShow));
        }
        TEST_METHOD(StatsOsdSizePercentValidatesSharedRendererIngressAndRestarts)
        {
            Assert::AreEqual(150.0f, StatsOsdSettings::ReadSizePercent(nullptr));
            CachedConfigTestFile temporaryFile;
            struct Sample { const char* value; bool valid; float expected; };
            const Sample samples[] = {
                {nullptr, true, 150.0f}, {"100", true, 100.0f},
                {"132.1875", true, 132.1875f}, {"125", true, 125.0f},
                {"50", true, 50.0f}, {"250", true, 250.0f}, {"150.0000", true, 150.0f},
                {"37.5", true, 37.5f}, {"375", true, 375.0f}, {"187.5", true, 187.5f},
                {"37.499999", false, 150.0f}, {"375.000001", false, 150.0f},
                {"-1", false, 150.0f}, {"nan", false, 150.0f},
                {"inf", false, 150.0f}, {"large", false, 150.0f}
            };
            for (const auto& sample : samples)
            {
                {
                    std::ofstream file(temporaryFile.path, std::ios::out | std::ios::trunc);
                    Assert::IsTrue(file.is_open());
                    file << "[general]\nscale_osd: true\n";
                    if (sample.value) file << "stats_osd_size_percent: " << sample.value << "\n";
                    file << "[vprenderer]\nquality: high\n";
                    file.close();
                    Assert::IsFalse(file.fail());
                }
                ConfigFile config;
                Assert::IsTrue(config.Load(temporaryFile.path, ConfigFile::ReadPolicy::Fresh));
                std::string error;
                Assert::AreEqual(sample.valid, MainConfigSchema::Validate(config, error),
                    std::wstring(error.begin(), error.end()).c_str());
                Assert::AreEqual(sample.expected, StatsOsdSettings::ReadSizePercent(&config), 0.00001f);
                if (!sample.valid)
                    Assert::IsTrue(error.find("stats_osd_size_percent") != std::string::npos);
            }
            for (const bool directShow : {false, true})
                Assert::IsTrue(ConfigurationApplyPolicy::Action::RestartRenderer ==
                    ConfigurationApplyPolicy::ClassifyChange({"general", "stats_osd_size_percent"}, directShow));
        }
        TEST_METHOD(StatsOsdWholePercentUiUsesRebasedDefaultAndSharedParsing)
        {
            Assert::AreEqual(100, StatsOsdSettings::UiPercentFromCalibration(150.0f));
            Assert::AreEqual(67, StatsOsdSettings::UiPercentFromCalibration(100.0f));
            Assert::AreEqual(88, StatsOsdSettings::UiPercentFromCalibration(132.1875f));
            Assert::AreEqual(25, StatsOsdSettings::UiPercentFromCalibration(37.5f));
            Assert::AreEqual(250, StatsOsdSettings::UiPercentFromCalibration(375.0f));
            Assert::AreEqual(150.0f, StatsOsdSettings::CalibrationFromUiPercent(100));
            Assert::AreEqual(187.5f, StatsOsdSettings::CalibrationFromUiPercent(125));
            Assert::AreEqual(37.5f, StatsOsdSettings::CalibrationFromUiPercent(25));
            Assert::AreEqual(375.0f, StatsOsdSettings::CalibrationFromUiPercent(250));
            Assert::AreEqual(150.0f, StatsOsdSettings::ParseSizePercent(""));
            Assert::AreEqual(150.0f, StatsOsdSettings::ParseSizePercent("invalid"));
            Assert::AreEqual(150.0f, StatsOsdSettings::ParseSizePercent("300:2"));
            Assert::AreEqual(132.1875f, StatsOsdSettings::ParseSizePercent(" 132.1875 "));
        }
		TEST_METHOD(ProfileChangeDisplayDurationIsBoundedAndLive)
		{
			CachedConfigTestFile temporaryFile;
			const auto& path = temporaryFile.path;
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				Assert::IsTrue(file.is_open());
				file << "[general]\nprofile_change_display_seconds: 60\n"
					"[vprenderer]\nquality: high\n";
				file.close();
				Assert::IsFalse(file.fail());
			}
			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			std::string error;
			Assert::IsTrue(MainConfigSchema::Validate(config, error));
			Assert::IsTrue(ConfigurationApplyPolicy::Action::ApplyInterface ==
				ConfigurationApplyPolicy::ClassifyChange(
					{ "general", "profile_change_display_seconds" }));
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				Assert::IsTrue(file.is_open());
				file << "[general]\nprofile_change_display_seconds: 61\n"
					"[vprenderer]\nquality: high\n";
				file.close();
				Assert::IsFalse(file.fail());
			}
			// Explicit reload validation uses Fresh in production; a same-length
			// edit must not depend on filesystem timestamp resolution in this test.
			Assert::IsTrue(config.Load(path, ConfigFile::ReadPolicy::Fresh));
			std::string reloadedDuration;
			Assert::IsTrue(config.TryGetString("general", "profile_change_display_seconds", reloadedDuration));
			Assert::AreEqual(std::string("61"), reloadedDuration);
			Assert::IsFalse(MainConfigSchema::Validate(config, error));
			Assert::IsTrue(error.find("profile_change_display_seconds") !=
				std::string::npos, std::wstring(error.begin(), error.end()).c_str());
		}

		TEST_METHOD(EventActionArgumentsExpandAllSupportedValues)
		{
			RendererProfileConfig::Model::EventAction action;
			action.arguments =
				"${eotf}|${previous.eotf}|${profile.viewport}|${event}|${event_reason}";
			RendererProfileConfig::Model::EventAction expanded;
			std::string error;
			Assert::IsTrue(EventActionLauncher::ExpandArgumentVariables(action,
				[](const std::string& variable, std::string& value)
				{
					const std::map<std::string, std::string> values = {
						{ "eotf", "pq" },
						{ "previous.eotf", "sdr" },
						{ "profile.viewport", "scope" },
						{ "event", "source.eotf.changed" },
						{ "event_reason", "source" }
					};
					const auto found = values.find(variable);
					if (found == values.end()) return false;
					value = found->second;
					return true;
				}, expanded, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::AreEqual("pq|sdr|scope|source.eotf.changed|source",
				expanded.arguments.c_str());

			action.arguments = "${missing}";
			Assert::IsFalse(EventActionLauncher::ExpandArgumentVariables(action,
				[](const std::string&, std::string&) { return false; },
				expanded, error));
			Assert::IsTrue(error.find("unavailable") != std::string::npos);
		}

		TEST_METHOD(UnifiedActionsRejectArgumentVariableForWrongEvent)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-invalid-unified-action-argument.cfg";
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[actions.invalid]\n"
					"on: source.eotf.changed\n"
					"when: $eotf==\"pq\"\n"
					"run: C:\\Windows\\System32\\cmd.exe ${actual_refresh}\n";
			}
			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			RendererProfileConfig::Model model;
			std::string error;
			Assert::IsFalse(RendererProfileConfig::Read(config, model, error));
			Assert::IsTrue(error.find("cannot expand variable") !=
				std::string::npos);
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(UnifiedActionsRejectValueEncodedEventNames)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-invalid-unified-action.cfg";
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[general]\nrenderer: VideoProcessor Renderer (Alpha)\n"
					"[actions.invalid]\n"
					"on: source.eotf.pq\n"
					"when: $eotf==\"pq\"\n"
					"run: C:\\Windows\\System32\\cmd.exe /c exit 0\n";
			}
			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			RendererProfileConfig::Model model;
			std::string error;
			Assert::IsFalse(RendererProfileConfig::Read(config, model, error));
			Assert::IsTrue(error.find("unsupported event") != std::string::npos);
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(UnifiedActionsRouteByBuiltInRendererAliasOrWildcard)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-unified-action-renderer.cfg";
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[renderer_alias]\ncinema_renderer: 2\n"
					"[actions.built_in]\n"
					"on: renderer.ready\n"
					"when: $event_reason==\"renderer_ready\"\n"
					"run: C:\\Windows\\System32\\cmd.exe /c exit 0\n"
					"[actions.named]\n"
					"renderer: cinema_renderer\n"
					"on: source.eotf.changed\n"
					"when: $eotf==\"pq\"\n"
					"run: C:\\Windows\\System32\\cmd.exe /c exit 0\n"
					"[actions.indexed]\n"
					"renderer: 3\n"
					"on: renderer.ready\n"
					"when: $event_reason==\"renderer_ready\"\n"
					"run: C:\\Windows\\System32\\cmd.exe /c exit 0\n"
					"[actions.all]\n"
					"renderer: *\n"
					"on: state.committed\n"
					"when: $eotf==\"sdr\"\n"
					"run: C:\\Windows\\System32\\cmd.exe /c exit 0\n";
			}

			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			std::string error;
			Assert::IsTrue(MainConfigSchema::Validate(config, error),
				std::wstring(error.begin(), error.end()).c_str());
			RendererProfileConfig::Model model;
			Assert::IsTrue(RendererProfileConfig::Read(config, model, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::AreEqual(static_cast<size_t>(4), model.actions.size());
			Assert::AreEqual("vprenderer", model.actions[0].renderer.c_str());
			Assert::AreEqual(0, model.actions[0].rendererSelectorIndex);
			Assert::AreEqual("cinema_renderer", model.actions[1].renderer.c_str());
			Assert::AreEqual(2, model.actions[1].rendererSelectorIndex);
			Assert::AreEqual("3", model.actions[2].renderer.c_str());
			Assert::AreEqual(3, model.actions[2].rendererSelectorIndex);
			Assert::AreEqual("*", model.actions[3].renderer.c_str());
			Assert::AreEqual(0, model.actions[3].rendererSelectorIndex);
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(UnifiedActionsRejectUnknownRendererAliasAndLegacyScope)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-invalid-unified-action-renderer.cfg";
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[actions.unknown_renderer]\n"
					"renderer: not_configured\n"
					"on: renderer.ready\n"
					"when: $event_reason==\"renderer_ready\"\n"
					"run: C:\\Windows\\System32\\cmd.exe /c exit 0\n";
			}

			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			RendererProfileConfig::Model model;
			std::string error;
			Assert::IsFalse(RendererProfileConfig::Read(config, model, error));
			Assert::IsTrue(error.find("renderer") != std::string::npos);

			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[actions.legacy_scope]\n"
					"scope: vprenderer\n"
					"on: renderer.ready\n"
					"when: $event_reason==\"renderer_ready\"\n"
					"run: C:\\Windows\\System32\\cmd.exe /c exit 0\n";
			}
			Assert::IsTrue(config.Load(path));
			error.clear();
			Assert::IsFalse(RendererProfileConfig::Read(config, model, error));
			Assert::IsTrue(error.find("unknown key 'scope'") != std::string::npos);
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(Vp0079FirstNamedVariantIsDefaultAndInheritedBaseline)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-vp0079-first-variant.cfg";
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[general]\nrenderer: VideoProcessor Renderer (Alpha)\n"
					"[vprenderer.rec709]\nwhen: $key==\"F4\"\nquality: high\n"
					"sdr_target_primaries: REC709\nreport_bt2020_to_display: false\n"
					"switch_refresh_rate: true\n"
					"[vprenderer.bt2020]\nwhen: $key==\"F5\"\n"
					"sdr_target_primaries: BT2020\nreport_bt2020_to_display: true\n"
					"[directshow.ppm]\nppm: AUTO\n";
			}

			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			const std::vector<std::string> sections = config.GetSectionNames();
			Assert::AreEqual(static_cast<size_t>(5), sections.size());
			Assert::AreEqual("general", sections[0].c_str());
			Assert::AreEqual("vprenderer.rec709", sections[1].c_str());
			Assert::AreEqual("vprenderer.bt2020", sections[2].c_str());
			Assert::AreEqual("directshow.ppm", sections[3].c_str());

			std::string error;
			Assert::IsTrue(MainConfigSchema::Validate(config, error),
				std::wstring(error.begin(), error.end()).c_str());
			RendererProfileConfig::Model model;
			Assert::IsTrue(RendererProfileConfig::Read(config, model, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::AreEqual(static_cast<size_t>(2), model.groups.size());
			const RendererProfileConfig::Group& display = *std::find_if(model.groups.begin(), model.groups.end(), [](const auto& group) { return group.name == "display"; });
			Assert::AreEqual("display", display.name.c_str());
			Assert::AreEqual("rec709", display.defaultSelection.c_str());
			Assert::AreEqual("rec709", display.profiles[0].c_str());
			Assert::AreEqual("bt2020", display.profiles[1].c_str());

			const auto bt2020 = model.profiles.find("display.bt2020");
			Assert::IsTrue(bt2020 != model.profiles.end());
			Assert::IsTrue(bt2020->second.settings.count("quality") == 0);
            Assert::AreEqual("ewa_lanczossharp", model.profiles.at("scaling.default").settings.at("upscaler").c_str());
			Assert::AreEqual("bt2020",
				ConfigFile::NormalizeName(
					bt2020->second.settings.at("target_primaries")).c_str());
			Assert::AreEqual("true",
				ConfigFile::NormalizeName(
					bt2020->second.settings.at("report_bt2020_to_display")).c_str());

			std::vector<RendererProfileConfig::AutomaticSelection> automatic;
			Assert::IsTrue(RendererProfileConfig::SelectAutomatic(model,
				[](const std::string&, std::string&) { return false; },
				automatic, error));
			Assert::AreEqual(static_cast<size_t>(2), automatic.size());
			Assert::AreEqual("rec709", (*std::find_if(automatic.begin(), automatic.end(), [](const auto& selection) { return selection.group == "display"; })).profiles.front().c_str());
			Assert::IsTrue((*std::find_if(automatic.begin(), automatic.end(), [](const auto& selection) { return selection.group == "display"; })).configuredDefault);

			std::vector<RendererProfileConfig::KeySelection> selections;
			Assert::IsTrue(RendererProfileConfig::SelectForKey(model, "F4",
				[](const std::string&, std::string&) { return false; },
				selections, error));
			Assert::AreEqual("rec709", selections.front().profiles.front().c_str());
			Assert::IsTrue(RendererProfileConfig::SelectForKey(model, "F5",
				[](const std::string&, std::string&) { return false; },
				selections, error));
			Assert::AreEqual("bt2020", selections.front().profiles.front().c_str());
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(Vp0097NamedViewportsUseFileOrderAndIgnoreLabels)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-vp0097-named-viewports.cfg";
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[general]\nrenderer: VideoProcessor Renderer (Alpha)\n"
					"[vprenderer]\nquality: balanced\n"
					"[vprenderer.viewport.scope_cinema]\n"
					"label: Scope Cinema 2.35:1\n"
					"mode: scope\n"
					"screen_aspect: 2.35:1\n"
					"automatic_crop: true\n"
					"[vprenderer.viewport.flat]\n"
					"label: Flat View\n"
					"when: $key==\"F2\"\n"
					"subtitle_fit: true\n";
			}

			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			std::string error;
			Assert::IsTrue(MainConfigSchema::Validate(config, error),
				std::wstring(error.begin(), error.end()).c_str());
			RendererProfileConfig::Model model;
			const bool read = RendererProfileConfig::Read(config, model, error);
			if (!read)
				Logger::WriteMessage(("RendererProfileConfig::Read: " + error).c_str());
			Assert::IsTrue(read, std::wstring(error.begin(), error.end()).c_str());
			const auto viewport = std::find_if(model.groups.begin(), model.groups.end(),
				[](const RendererProfileConfig::Group& group)
				{ return group.name == "viewport"; });
			Assert::IsTrue(viewport != model.groups.end());
			Assert::AreEqual("scope_cinema", viewport->defaultSelection.c_str());
			Assert::AreEqual("scope_cinema", viewport->profiles[0].c_str());
			Assert::AreEqual("flat", viewport->profiles[1].c_str());
			const auto flat = model.profiles.find("viewport.flat");
			Assert::IsTrue(flat != model.profiles.end());
			Assert::AreEqual("2.35:1", flat->second.settings.at("screen_aspect").c_str());
			Assert::IsTrue(flat->second.settings.find("label") == flat->second.settings.end());
			const auto scopeCinema = model.profiles.find("viewport.scope_cinema");
			Assert::IsTrue(scopeCinema != model.profiles.end());
			Assert::IsTrue(scopeCinema->second.settings.find("mode") ==
				scopeCinema->second.settings.end(),
				L"Legacy viewport mode must never masquerade as an applied setting.");
			Assert::IsTrue(std::any_of(model.warnings.begin(), model.warnings.end(),
				[](const std::string& warning)
				{ return warning.find("key 'mode' is deprecated and ignored") != std::string::npos; }),
				L"The model must warn that screen_aspect replaces viewport mode.");

			std::vector<RendererProfileConfig::AutomaticSelection> automatic;
			Assert::IsTrue(RendererProfileConfig::SelectAutomatic(model,
				[](const std::string&, std::string&) { return false; }, automatic, error));
			const auto automaticViewport = std::find_if(automatic.begin(), automatic.end(),
				[](const RendererProfileConfig::AutomaticSelection& selection)
				{ return selection.group == "viewport"; });
			Assert::IsTrue(automaticViewport != automatic.end());
			Assert::AreEqual("scope_cinema",
				automaticViewport->profiles.front().c_str());
			Assert::IsTrue(automaticViewport->configuredDefault);

			std::vector<RendererProfileConfig::KeySelection> selections;
			Assert::IsTrue(RendererProfileConfig::SelectForKey(model, "F2",
				[](const std::string&, std::string&) { return false; }, selections, error));
			const auto selectedViewport = std::find_if(selections.begin(), selections.end(),
				[](const RendererProfileConfig::KeySelection& selection)
				{ return selection.group == "viewport"; });
			Assert::IsTrue(selectedViewport != selections.end());
			Assert::AreEqual("flat", selectedViewport->profiles.front().c_str());
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(Vp0123InputProcessingChildIsNotADisplayProfile)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-vp0123-input-processing-child.cfg";
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[general]\nrenderer: VideoProcessor Renderer (Alpha)\n"
					"[vprenderer]\nquality: balanced\n"
					"[vprenderer.input_processing]\n"
					"video_conversion: none\n";
			}

			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			std::string error;
			Assert::IsTrue(MainConfigSchema::Validate(config, error),
				std::wstring(error.begin(), error.end()).c_str());
			RendererProfileConfig::Model model;
			Assert::IsTrue(RendererProfileConfig::Read(config, model, error),
				std::wstring(error.begin(), error.end()).c_str());
			const auto display = std::find_if(model.groups.begin(), model.groups.end(),
				[](const RendererProfileConfig::Group& group)
				{ return group.name == "display"; });
			Assert::IsTrue(display != model.groups.end());
			Assert::AreEqual(static_cast<size_t>(1), display->profiles.size());
			Assert::AreEqual("base", display->profiles.front().c_str());
			const auto base = model.profiles.find("display.base");
			Assert::IsTrue(base != model.profiles.end());
			Assert::IsTrue(base->second.settings.find("video_conversion") ==
				base->second.settings.end(),
				L"Input processing was misclassified as display-profile state.");
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(RenderingProfilesUseExactParsedNames)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-rendering-profile-names.cfg";
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[general]\nrenderer: VideoProcessor Renderer (Alpha)\n"
					"[vprenderer.Rec709_Scope_Med]\nquality: high\n"
					"[vprenderer.BT2020_Scope_High]\nquality: high\n"
					"[vprenderer.viewport.scope]\nscreen_aspect: 2.35:1\n"
					"[vprenderer.output.Default]\n"
					"[vprenderer.input_processing]\nvideo_conversion: none\n";
			}

			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			std::vector<std::string> profiles;
			std::string error;
			Assert::IsTrue(RendererProfileConfig::CollectRenderingProfileNames(
				config, profiles, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::AreEqual(static_cast<size_t>(2), profiles.size());
			// ConfigFile defines profile identifiers as normalized, case-insensitive
			// names. Consumers must use the model's identifiers verbatim instead
			// of deriving a second list from section text.
			Assert::AreEqual("rec709_scope_med", profiles[0].c_str());
			Assert::AreEqual("bt2020_scope_high", profiles[1].c_str());
			RendererProfileConfig::Model model;
			Assert::IsTrue(RendererProfileConfig::Read(config, model, error));
			Assert::IsTrue(model.profiles.find("display." + profiles[0]) !=
				model.profiles.end());
			Assert::IsTrue(model.profiles.find("display." + profiles[1]) !=
				model.profiles.end());
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(Vp0097ShortcutKeyCombinesWithOptionalProfileRule)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-vp0097-shortcut-profile.cfg";
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[general]\nrenderer: VideoProcessor Renderer (Alpha)\n"
					"[queue]\nshortcut: l\nqueue_size: 32\nlead_frames: 4\ntarget_frames: 3\n"
					"[queue.low_latency]\nwhen: $source_rate > 30\nshortcut: Shift+L\nqueue_size: 1\ntarget_frames: 1\n"
					"[vprenderer]\nshortcut: F4\nquality: high\n"
					"[vprenderer.cinema]\nwhen: $transfer == \"PQ\"\nshortcut: F6\n"
					"sdr_target_primaries: BT2020\n";
			}

			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			std::string error;
			Assert::IsTrue(MainConfigSchema::Validate(config, error),
				std::wstring(error.begin(), error.end()).c_str());
			RendererProfileConfig::Model model;
			Assert::IsTrue(RendererProfileConfig::Read(config, model, error),
				std::wstring(error.begin(), error.end()).c_str());

			std::vector<RendererProfileConfig::KeySelection> selections;
			Assert::IsTrue(RendererProfileConfig::SelectForKey(model, "F6",
				[](const std::string&, std::string&) { return false; }, selections, error));
			Assert::IsTrue(std::any_of(selections.begin(), selections.end(),
				[](const RendererProfileConfig::KeySelection& selected)
					{ return selected.group == "display" &&
						selected.profiles == RendererProfileConfig::Selection{ "cinema" }; }));
			Assert::IsTrue(RendererProfileConfig::SelectForKey(model, "Shift+L",
				[](const std::string&, std::string&) { return false; }, selections, error));
			Assert::IsTrue(std::any_of(selections.begin(), selections.end(),
				[](const RendererProfileConfig::KeySelection& selected)
					{ return selected.group == "queue" &&
						selected.profiles == RendererProfileConfig::Selection{ "low_latency" }; }));
			std::string canonical;
			Assert::IsTrue(RendererProfileConfig::CanonicalizeKeyChord(
				"Control+f2", canonical));
			Assert::AreEqual("Ctrl+F2", canonical.c_str());
			Assert::IsTrue(RendererProfileConfig::CanonicalizeKeyChord(
				"ShIfT+l", canonical));
			Assert::AreEqual("Shift+L", canonical.c_str());
			Assert::IsTrue(RendererProfileConfig::CanonicalizeKeyChord("l", canonical));
			Assert::AreEqual("L", canonical.c_str());
			Assert::IsTrue(RendererProfileConfig::CanonicalizeKeyChord("L", canonical));
			Assert::AreEqual("L", canonical.c_str());
			Assert::IsTrue(RendererProfileConfig::CanonicalizeKeyChord(
				"cTrL+sHiFt+l", canonical));
			Assert::AreEqual("Ctrl+Shift+L", canonical.c_str());

			std::vector<RendererProfileConfig::AutomaticSelection> automatic;
			Assert::IsTrue(RendererProfileConfig::SelectAutomatic(model,
				[](const std::string& variable, std::string& value)
				{
					if (variable == "transfer") { value = "PQ"; return true; }
					if (variable == "source_rate") { value = "24"; return true; }
					return false;
				}, automatic, error));
			Assert::IsTrue(std::any_of(automatic.begin(), automatic.end(),
				[](const RendererProfileConfig::AutomaticSelection& selected)
					{ return selected.group == "display" &&
						selected.profiles == RendererProfileConfig::Selection{ "cinema" }; }));

			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[vprenderer]\nquality: high\n"
					"[vprenderer.bad]\nshortcut: Ctrl+Shift\nquality: balanced\n";
			}
			Assert::IsTrue(config.Load(path));
			Assert::IsFalse(RendererProfileConfig::Read(config, model, error));
			Assert::IsTrue(error.find("shortcut") != std::string::npos);
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(AutomaticQueueProfilesMayUseRendererAndActualRefresh)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(ARRAYSIZE(temporaryDirectory),
				temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-queue-renderer-refresh.cfg";
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[queue]\nqueue_size: 16\n"
					"[queue.madvr]\nwhen: ${renderer}==\"madVR\"\nqueue_size: 32\n"
					"[queue.vp_60]\nwhen: ${renderer}==\"VP Renderer\" && ${actual_refresh}>=59\nqueue_size: 8\n";
			}

			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			RendererProfileConfig::Model model;
			std::string error;
			Assert::IsTrue(RendererProfileConfig::Read(config, model, error),
				std::wstring(error.begin(), error.end()).c_str());
			auto selectQueue = [&](const char* renderer, const char* refresh)
			{
				std::vector<RendererProfileConfig::AutomaticSelection> selections;
				Assert::IsTrue(RendererProfileConfig::SelectAutomatic(model,
					[renderer, refresh](const std::string& variable, std::string& value)
					{
						if (variable == "renderer") { value = renderer; return true; }
						if (variable == "actual_refresh") { value = refresh; return true; }
						return false;
					}, selections, error));
				const auto queue = std::find_if(selections.begin(), selections.end(),
					[](const RendererProfileConfig::AutomaticSelection& selected)
					{ return selected.group == "queue"; });
				Assert::IsTrue(queue != selections.end());
				return queue->profiles.front();
			};
			Assert::AreEqual("madvr", selectQueue("madVR", "59.94").c_str());
			Assert::AreEqual("vp_60", selectQueue("VP Renderer", "59.94").c_str());
			Assert::AreEqual("base", selectQueue("VP Renderer", "23.976").c_str());
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(InvalidSourceContextRetainsCompatibleQueueInsteadOfPersistedMadVRFallback)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(ARRAYSIZE(temporaryDirectory),
				temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-invalid-source-retains-queue.cfg";
			const std::string statePath = path.substr(0,
				path.find_last_of('.')) + ".state";
			DeleteFileA(path.c_str());
			DeleteFileA(statePath.c_str());
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[queue.base]\nqueue_size: 16\n"
					"[queue.madvr_queue]\nwhen: ${renderer}==\"DirectShow - madVR\"\nqueue_size: 3\n"
					"[queue.vp_60]\nwhen: ${renderer}==\"VP Renderer\" && ${source_rate}>30\nqueue_size: 32\n"
					"[queue.vp_24]\nwhen: ${renderer}==\"VP Renderer\" && ${source_rate}<=30\nqueue_size: 8\n";
			}
			{
				std::ofstream file(statePath, std::ios::out | std::ios::trunc);
				file << "# Managed by VideoProcessor.\nprofile.queue: madvr_queue\n";
			}

			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			auto source = [](const char* renderer, const char* sourceRate)
			{
				return [renderer, sourceRate](const std::string& variable,
					std::string& value)
				{
					if (variable == "renderer")
					{
						value = renderer;
						return true;
					}
					if (variable == "source_rate" && sourceRate)
					{
						value = sourceRate;
						return true;
					}
					return false;
				};
			};

			UnifiedProfileRuntime::Runtime runtime;
			std::string error;
			Assert::IsTrue(runtime.Initialize(config, source("VP Renderer", "59"), error),
				std::wstring(error.begin(), error.end()).c_str());
			const auto steady = runtime.GetSnapshot();
			Assert::IsTrue(steady != nullptr);
			Assert::AreEqual("madvr_queue", RendererProfileConfig::FormatSelection(
				steady->manualSelections.at("queue")).c_str());
			Assert::AreEqual("vp_60", RendererProfileConfig::FormatSelection(
				steady->effectiveSelections.at("queue")).c_str());

			UnifiedProfileRuntime::RefreshResult invalid;
			Assert::IsTrue(runtime.Refresh(source("VP Renderer", nullptr), false,
				invalid, error), std::wstring(error.begin(), error.end()).c_str());
			Assert::IsTrue(invalid.deferred);
			Assert::IsFalse(invalid.changed);
			Assert::IsTrue(invalid.actions.empty());
			Assert::IsTrue(invalid.snapshot == steady);
			Assert::AreEqual("vp_60", RendererProfileConfig::FormatSelection(
				invalid.snapshot->effectiveSelections.at("queue")).c_str());

			UnifiedProfileRuntime::RefreshResult recovered;
			Assert::IsTrue(runtime.Refresh(source("VP Renderer", "24"), recovered,
				error), std::wstring(error.begin(), error.end()).c_str());
			Assert::IsFalse(recovered.deferred);
			Assert::IsTrue(recovered.changed);
			Assert::AreEqual("vp_24", RendererProfileConfig::FormatSelection(
				recovered.snapshot->effectiveSelections.at("queue")).c_str());

			std::ifstream persistedState(statePath);
			const std::string persistedText((std::istreambuf_iterator<char>(persistedState)),
				std::istreambuf_iterator<char>());
			Assert::IsTrue(persistedText.find("profile.queue: madvr_queue") !=
				std::string::npos);
			DeleteFileA(statePath.c_str());
			DeleteFileA(path.c_str());
		}


		TEST_METHOD(AutomaticQueueRuleOverridesPersistedQueueSelection)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(ARRAYSIZE(temporaryDirectory),
				temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-automatic-queue-overrides-state.cfg";
			const std::string statePath = path.substr(0,
				path.find_last_of('.')) + ".state";
			DeleteFileA(path.c_str());
			DeleteFileA(statePath.c_str());
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[queue.base]\nqueue_size: 16\n"
					"[queue.vp_24]\nwhen: ${renderer}==\"VP Renderer\" && ${source_rate}<=30\nqueue_size: 8\n"
					"[queue.vp_60]\nwhen: ${renderer}==\"VP Renderer\" && ${source_rate}>30\nqueue_size: 32\n"
					"[queue.low_latency]\nshortcut: Shift+L\nqueue_size: 1\n";
			}
			{
				std::ofstream file(statePath, std::ios::out | std::ios::trunc);
				file << "# Managed by VideoProcessor.\nprofile.queue: vp_24\n";
			}

			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			UnifiedProfileRuntime::Runtime runtime;
			std::string error;
			Assert::IsTrue(runtime.Initialize(config,
				[](const std::string& variable, std::string& value)
				{
					if (variable == "renderer") { value = "VP Renderer"; return true; }
					if (variable == "source_rate") { value = "59"; return true; }
					return false;
				}, error), std::wstring(error.begin(), error.end()).c_str());
			const std::shared_ptr<const UnifiedProfileRuntime::Snapshot> snapshot =
				runtime.GetSnapshot();
			Assert::IsTrue(snapshot != nullptr);
			Assert::AreEqual("vp_24", RendererProfileConfig::FormatSelection(
				snapshot->manualSelections.at("queue")).c_str());
			Assert::AreEqual("vp_60", RendererProfileConfig::FormatSelection(
				snapshot->effectiveSelections.at("queue")).c_str());

			UnifiedProfileRuntime::Runtime fallbackRuntime;
			Assert::IsTrue(fallbackRuntime.Initialize(config,
				[](const std::string& variable, std::string& value)
				{
					if (variable == "renderer") { value = "VP Renderer"; return true; }
					return false;
				}, error), std::wstring(error.begin(), error.end()).c_str());
			const std::shared_ptr<const UnifiedProfileRuntime::Snapshot> fallback =
				fallbackRuntime.GetSnapshot();
			Assert::IsTrue(fallback != nullptr);
			Assert::AreEqual("vp_24", RendererProfileConfig::FormatSelection(
				fallback->effectiveSelections.at("queue")).c_str());

			UnifiedProfileRuntime::SelectionResult selection;
			Assert::IsTrue(runtime.SelectKey("Shift+L",
				[](const std::string& variable, std::string& value)
				{
					if (variable == "renderer") { value = "VP Renderer"; return true; }
					if (variable == "source_rate") { value = "59"; return true; }
					return false;
				}, selection, error), std::wstring(error.begin(), error.end()).c_str());
			Assert::IsTrue(selection.snapshot != nullptr);
			Assert::AreEqual("low_latency",
				RendererProfileConfig::FormatSelection(
					selection.snapshot->effectiveSelections.at("queue")).c_str());
			UnifiedProfileRuntime::RefreshResult refreshed;
			Assert::IsTrue(runtime.Refresh(
				[](const std::string& variable, std::string& value)
				{
					if (variable == "renderer") { value = "VP Renderer"; return true; }
					if (variable == "source_rate") { value = "59"; return true; }
					return false;
				}, refreshed, error), std::wstring(error.begin(), error.end()).c_str());
			Assert::AreEqual("low_latency",
				RendererProfileConfig::FormatSelection(
					refreshed.snapshot->effectiveSelections.at("queue")).c_str());

			UnifiedProfileRuntime::RefreshResult reapplied;
			std::vector<std::string> clearedGroups;
			Assert::IsTrue(runtime.ReapplyRules(
				[](const std::string& variable, std::string& value)
				{
					if (variable == "renderer") { value = "VP Renderer"; return true; }
					if (variable == "source_rate") { value = "59"; return true; }
					return false;
				}, reapplied, clearedGroups, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::IsTrue(reapplied.changed);
			Assert::AreEqual(static_cast<size_t>(1), clearedGroups.size());
			Assert::AreEqual("queue", clearedGroups.front().c_str());
			Assert::AreEqual("vp_60",
				RendererProfileConfig::FormatSelection(
					reapplied.snapshot->effectiveSelections.at("queue")).c_str());
			Assert::AreEqual("low_latency",
				RendererProfileConfig::FormatSelection(
					reapplied.snapshot->manualSelections.at("queue")).c_str());

			std::ifstream persistedState(statePath);
			const std::string persistedText((std::istreambuf_iterator<char>(persistedState)),
				std::istreambuf_iterator<char>());
			Assert::IsTrue(persistedText.find("profile.queue: low_latency") !=
				std::string::npos);

			UnifiedProfileRuntime::RefreshResult idempotent;
			clearedGroups.clear();
			Assert::IsTrue(runtime.ReapplyRules(
				[](const std::string& variable, std::string& value)
				{
					if (variable == "renderer") { value = "VP Renderer"; return true; }
					if (variable == "source_rate") { value = "59"; return true; }
					return false;
				}, idempotent, clearedGroups, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::IsFalse(idempotent.changed);
			Assert::IsTrue(clearedGroups.empty());
			Assert::AreEqual("vp_60",
				RendererProfileConfig::FormatSelection(
					idempotent.snapshot->effectiveSelections.at("queue")).c_str());

			UnifiedProfileRuntime::RefreshResult rememberedFallback;
			Assert::IsTrue(runtime.Refresh(
				[](const std::string& variable, std::string& value)
				{
					if (variable == "renderer") { value = "VP Renderer"; return true; }
					return false;
				}, rememberedFallback, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::IsTrue(rememberedFallback.changed);
			Assert::AreEqual("low_latency", RendererProfileConfig::FormatSelection(
				rememberedFallback.snapshot->effectiveSelections.at("queue")).c_str());

			UnifiedProfileRuntime::Runtime restartedRuntime;
			Assert::IsTrue(restartedRuntime.Initialize(config,
				[](const std::string& variable, std::string& value)
				{
					if (variable == "renderer") { value = "VP Renderer"; return true; }
					if (variable == "source_rate") { value = "59"; return true; }
					return false;
				}, error), std::wstring(error.begin(), error.end()).c_str());
			Assert::AreEqual("vp_60", RendererProfileConfig::FormatSelection(
				restartedRuntime.GetSnapshot()->effectiveSelections.at("queue")).c_str());
			DeleteFileA(statePath.c_str());
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(Vp0097LegacyViewportRootRetainsPrecedenceAndRejectsDefaultId)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-vp0097-legacy-viewport.cfg";
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[general]\nrenderer: VideoProcessor Renderer (Alpha)\n"
					"[vprenderer]\nquality: balanced\n"
					"[vprenderer.viewport.scope]\nwhen: $key==\"F2\"\n"
					"screen_aspect: 2.35:1\n"
					"[vprenderer.viewport]\nlabel: Legacy base\n"
					"screen_aspect: 16:9\n";
			}

			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			std::string error;
			RendererProfileConfig::Model model;
			Assert::IsTrue(RendererProfileConfig::Read(config, model, error),
				std::wstring(error.begin(), error.end()).c_str());
			const auto viewport = std::find_if(model.groups.begin(), model.groups.end(),
				[](const RendererProfileConfig::Group& group)
				{ return group.name == "viewport"; });
			Assert::IsTrue(viewport != model.groups.end());
			Assert::AreEqual("base", viewport->defaultSelection.c_str());
			Assert::AreEqual("base", viewport->profiles[0].c_str());

			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[general]\nrenderer: VideoProcessor Renderer (Alpha)\n"
					"[vprenderer]\nquality: balanced\n"
					"[vprenderer.viewport.default]\nscreen_aspect: 16:9\n";
			}
			Assert::IsTrue(config.Load(path));
			error.clear();
			Assert::IsFalse(RendererProfileConfig::Read(config, model, error));
			Assert::IsTrue(error.find("default") != std::string::npos);
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(Vp0097ProfileFileOrderIsPriorityAndRootShortcutSelectsDefault)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-vp0097-ordered-profiles.cfg";
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[vprenderer]\nshortcut: F4\nquality: balanced\n"
					"[vprenderer.first]\nwhen: ${transfer} == \"PQ\"\n"
					"priority: -100\nquality: fast\n"
					"[vprenderer.second]\nwhen: ${transfer} == \"PQ\"\n"
					"priority: 100\nquality: high\n";
			}
			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			RendererProfileConfig::Model model;
			std::string error;
			Assert::IsTrue(RendererProfileConfig::Read(config, model, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::IsFalse(model.warnings.empty());

			std::vector<RendererProfileConfig::AutomaticSelection> automatic;
			Assert::IsTrue(RendererProfileConfig::SelectAutomatic(model,
				[](const std::string& variable, std::string& value)
				{
					if (variable == "transfer") { value = "PQ"; return true; }
					return false;
				}, automatic, error));
			const auto display = std::find_if(automatic.begin(), automatic.end(),
				[](const RendererProfileConfig::AutomaticSelection& selection)
					{ return selection.group == "display"; });
			Assert::IsTrue(display != automatic.end());
			Assert::AreEqual("first", display->profiles.front().c_str());

			std::vector<RendererProfileConfig::KeySelection> keys;
			Assert::IsTrue(RendererProfileConfig::SelectForKey(model, "f4",
				[](const std::string&, std::string&) { return false; }, keys, error));
			const auto root = std::find_if(keys.begin(), keys.end(),
				[](const RendererProfileConfig::KeySelection& selection)
					{ return selection.group == "display"; });
			Assert::IsTrue(root != keys.end());
			Assert::AreEqual("base", root->profiles.front().c_str());
			Assert::IsFalse(root->resetToAutomatic);
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(CheckedInVp0079ConfigurationPassesStartupSchemas)
		{
			std::string path = __FILE__;
			std::replace(path.begin(), path.end(), '/', '\\');
			const std::string marker =
				"\\src\\VideoProcessor-Test\\ConfigFileTests.cpp";
			const size_t markerPosition = path.rfind(marker);
			Assert::IsTrue(markerPosition != std::string::npos);
			path.resize(markerPosition);
			path += "\\VideoProcessor.cfg";

			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			Assert::IsTrue(config.GetWarnings().empty());
			std::ifstream shippedFile(path, std::ios::in | std::ios::binary);
			std::ostringstream shippedText;
			shippedText << shippedFile.rdbuf();
			const std::string shipped = shippedText.str();
			Assert::IsTrue(shipped.find("\nwhen:") == std::string::npos);
			Assert::IsTrue(shipped.find("[actions.") == std::string::npos);
			Assert::IsTrue(shipped.find("[event_actions.") == std::string::npos);
			Assert::IsTrue(shipped.find("[display_rules.") == std::string::npos);

			std::string value;
			Assert::IsTrue(config.TryGetString(
				"general", "capture_device", value));
			Assert::AreEqual(
				"DeckLink Quad HDMI Recorder (1)", value.c_str());
			Assert::IsTrue(config.TryGetString("general", "renderer", value));
			Assert::AreEqual("VP Renderer", value.c_str());
			bool enabled = true;
			Assert::IsTrue(config.TryGetBool("general", "fullscreen", enabled));
			Assert::IsFalse(enabled);
			Assert::IsTrue(config.TryGetBool(
				"general", "windowed_fullscreen_mode", enabled));
			Assert::IsFalse(enabled);
			Assert::IsTrue(config.TryGetBool("general", "noui", enabled));
			Assert::IsFalse(enabled);
			Assert::IsTrue(config.TryGetBool(
				"general", "startminimized", enabled));
			Assert::IsFalse(enabled);
			Assert::IsTrue(config.TryGetBool(
				"general", "scene_detect", enabled));
			Assert::IsFalse(enabled);
			const std::pair<const char*, const char*> shortcuts[] = {
				{ "queue.normal", "Shift+Q" },
				{ "queue.low_latency", "Shift+L" },
				{ "vprenderer.color.rec709", "F5" },
				{ "vprenderer.color.bt2020", "F6" },
				{ "vprenderer.viewport.viewport_16x9", "F3" },
				{ "vprenderer.viewport.scope", "F2" },
				{ "shader.nls.off", "N" },
				{ "shader.nls.standard", "Shift+N" },
				{ "shader.nls.protected", "Shift+P" }
			};
			for (const auto& expected : shortcuts)
			{
				Assert::IsTrue(config.TryGetString(
					expected.first, "shortcut", value));
				Assert::AreEqual(expected.second, value.c_str());
			}
			Assert::IsTrue(config.TryGetString(
				"shader.nls.standard", "stage", value));
			Assert::AreEqual("pre_resize", value.c_str(),
				L"The shared profile keeps its default stage. madVR resolves the built-in HLSL separately.");
			Assert::IsTrue(config.TryGetString(
				"shader.nls.standard", "order", value));
			Assert::AreEqual("10", value.c_str());
			Assert::IsTrue(config.TryGetString("shader.standard", "type", value));
			Assert::AreEqual("multi", value.c_str());
			const std::pair<const char*, const char*> standardShaders[] = {
				{ "shader.standard.debanding_mild", "Debanding mild.hlsl" },
				{ "shader.standard.denoise", "Denoise.hlsl" },
				{ "shader.standard.adaptive_sharpen", "Adaptive sharpen.hlsl" },
				{ "shader.standard.invert", "Invert.hlsl" }
			};
			for (const auto& expected : standardShaders)
			{
				Assert::IsTrue(config.TryGetString(expected.first, "hlsl_file", value));
				Assert::AreEqual(expected.second, value.c_str());
				Assert::IsFalse(config.TryGetString(expected.first, "shortcut", value),
					L"Shipped standard shaders must remain opt-in");
				Assert::IsFalse(config.TryGetString(expected.first, "when", value),
					L"Shipped standard shaders must not auto-select");
			}
			std::string shaderError;
			Assert::IsTrue(ShaderConfigValidation::Validate(config, shaderError),
				std::wstring(shaderError.begin(), shaderError.end()).c_str());
			for (const auto selector : { "@shader-profiles:nls.standard", "@shader-profiles:nls.protected" })
			{
				for (const auto backend : { ShaderRendererBackend::MADVR, ShaderRendererBackend::LIBPLACEBO })
				{
					std::vector<ConfiguredShaderRule> selected;
					Assert::IsTrue(MadVRShaderLoader::ResolveConfiguredRuleSelection(
						config, selector, backend, selected, shaderError));
					Assert::AreEqual(static_cast<size_t>(1), selected.size());
					Assert::IsTrue(selected.front().nls);
					Assert::AreEqual(backend == ShaderRendererBackend::MADVR ?
						"NLS-post.hlsl" : "NLS.glsl", selected.front().filename.c_str());
				}
			}
			std::vector<ConfiguredShaderRule> configuredShaders;
			Assert::IsTrue(MadVRShaderLoader::ResolveConfiguredRuleSelection(
				config, "@shader-key:", ShaderRendererBackend::MADVR,
				configuredShaders,
				shaderError),
				std::wstring(shaderError.begin(), shaderError.end()).c_str());
			Assert::IsFalse(std::any_of(configuredShaders.begin(), configuredShaders.end(),
				[](const ConfiguredShaderRule& rule)
				{ return rule.name.rfind("standard.", 0) == 0; }),
				L"An unselected shipped standard shader must not enter the renderer chain");
			Assert::IsTrue(config.TryGetString(
				"shortcuts", "render.1", value));
			Assert::AreEqual("Shift+A", value.c_str());
			std::string error;
			Assert::IsTrue(MainConfigSchema::Validate(config, error),
				std::wstring(error.begin(), error.end()).c_str());
			RendererProfileConfig::Model model;
			Assert::IsTrue(RendererProfileConfig::Read(config, model, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::IsTrue(model.persistSelection);
			// The shipped sample must not invoke machine-local commands.
			Assert::AreEqual(static_cast<size_t>(0), model.actions.size());

			const auto viewportGroup = std::find_if(
				model.groups.begin(), model.groups.end(),
				[](const RendererProfileConfig::Group& group)
				{
					return group.name == "viewport";
				});
			Assert::IsTrue(viewportGroup != model.groups.end());
			Assert::AreEqual("viewport_16x9",
				viewportGroup->defaultSelection.c_str());
			Assert::AreEqual("viewport_16x9",
				viewportGroup->profiles.front().c_str());
			RendererProfileConfig::ResolvedViewport viewport;
			Assert::IsTrue(RendererProfileConfig::ResolveViewport(
				model, viewportGroup->defaultSelection, 1, viewport, error));
			Assert::AreEqual(16ull, viewport.screenAspect.numerator);
			Assert::AreEqual(9ull, viewport.screenAspect.denominator);
			Assert::IsFalse(viewport.automaticCrop);
			Assert::IsFalse(viewport.subtitleFit);
			Assert::IsTrue(RendererProfileConfig::ResolveViewport(
				model, "scope", 2, viewport, error));
			Assert::AreEqual(47ull, viewport.screenAspect.numerator);
			Assert::AreEqual(20ull, viewport.screenAspect.denominator);
			Assert::IsTrue(viewport.automaticCrop);
			Assert::IsFalse(viewport.subtitleFit); // Retired Screen setting is ignored.
		}

		TEST_METHOD(Vp0079EmptyShaderRootResolvesAsExplicitOff)
		{
			Assert::IsTrue(MadVRShaderLoader::RuleSelectorsEqual(
				"@shader-key:N", "@shader-key:n"));
			Assert::IsFalse(MadVRShaderLoader::RuleSelectorsEqual(
				"@shader-key:Shift+n", "@shader-key:n"));
			Assert::IsTrue(MadVRShaderLoader::RuleSelectorsEqual(
				"Legacy_NLS", "legacy_nls"));
			Assert::AreEqual("@shader-key:P",
				MadVRShaderLoader::CanonicalizeRuleSelector(
					" @shader-key:P ").c_str());
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-vp0079-empty-shader-root.cfg";
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[shader.nls]\n"
					"shortcut: n\n"
					"[shader.nls.standard]\n"
					"shortcut: Shift+n\n"
					"shader_type: nls\n"
					"glsl_file: NLS.glsl\n"
					"[shader.nls.unbound]\n"
					"shader_type: custom\n"
					"hlsl_file: Unbound.hlsl\n";
			}

			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			std::vector<ConfiguredShaderRule> selection;
			std::vector<std::string> activeSections;
			std::string error;
			Assert::IsTrue(MadVRShaderLoader::ResolveConfiguredRuleSelection(
				config, "@shader-key:n", ShaderRendererBackend::LIBPLACEBO,
				selection, activeSections, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::AreEqual(static_cast<size_t>(1), selection.size());
			Assert::IsTrue(selection.front().none,
				L"The empty shader root must explicitly turn Alpha NLS off");
			Assert::AreEqual(static_cast<size_t>(1), activeSections.size());
			Assert::AreEqual("shader.nls", activeSections.front().c_str());

			selection.clear();
			activeSections.clear();
			error.clear();
			Assert::IsTrue(MadVRShaderLoader::ResolveConfiguredRuleSelection(
				config, "@shader-key:Shift+N", ShaderRendererBackend::LIBPLACEBO,
				selection, activeSections, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::AreEqual(static_cast<size_t>(1), selection.size());
			Assert::IsTrue(selection.front().nls,
				L"A shader member shortcut must select its NLS effect");
			Assert::AreEqual(static_cast<size_t>(1), activeSections.size());
			Assert::AreEqual("shader.nls.standard",
				activeSections.front().c_str());
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(Vp0159ShaderProfilesShareRulesWithoutInheritance)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-vp0159-shader-profiles.cfg";
			const std::string statePath = std::string(temporaryDirectory) +
				"VideoProcessor-vp0159-shader-profiles.state";
			DeleteFileA(statePath.c_str());
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[shader.nls]\n"
					"label: Default NLS\n"
					"shader_type: nls\n"
					"strength: 0.4\n"
					"[shader.nls.classic]\n"
					"label: Classic\n"
					"when: ${transfer} == \"HDR\"\n"
					"shortcut: Ctrl+N\n"
					"shader_type: nls\n"
					"[shader.nls.protected]\n"
					"label: Protected\n"
					"when: ${transfer} == \"HDR\"\n"
					"shortcut: Ctrl+P\n"
					"shader_type: nls\n"
					"[shader.standard]\n"
					"type: multi\n"
					"shortcut: Ctrl+O\n"
					"[shader.standard.deband]\n"
					"when: ${transfer} == \"HDR\"\n"
					"shortcut: Ctrl+S\n"
					"shader_type: custom\n"
					"stage: pre_resize\n"
					"order: 90\n"
					"hlsl_file: Deband.hlsl\n"
					"[shader.standard.sharpen]\n"
					"when: ${transfer} == \"HDR\"\n"
					"shortcut: Ctrl+S\n"
					"shader_type: custom\n"
					"stage: pre_resize\n"
					"order: 10\n"
					"hlsl_file: Sharpen.hlsl\n"
					"[actions.shader_changed]\n"
					"on: profile.nls.changed, profile.standard_shaders.changed\n"
					"run: C:\\Windows\\System32\\cmd.exe /c exit 0\n";
			}

			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			std::string error;
			Assert::IsTrue(ShaderConfigValidation::Validate(config, error),
				std::wstring(error.begin(), error.end()).c_str());
			std::vector<ConfiguredShaderRule> offSelection;
			std::vector<std::string> activeSections;
			Assert::IsTrue(MadVRShaderLoader::ResolveConfiguredRuleSelection(
				config, "@shader-profiles:nls|standard",
				ShaderRendererBackend::LIBPLACEBO, offSelection,
				activeSections, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::AreEqual(static_cast<size_t>(1), offSelection.size());
			Assert::IsTrue(offSelection.front().none,
				L"Profiles without shader files must resolve to Off");
			Assert::AreEqual(static_cast<size_t>(2), activeSections.size());
			std::vector<ConfiguredShaderRule> orderedStandard;
			Assert::IsTrue(MadVRShaderLoader::ResolveConfiguredRuleSelection(
				config, "@shader-profiles:standard.deband|standard.sharpen",
				ShaderRendererBackend::MADVR, orderedStandard, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::AreEqual(static_cast<size_t>(2), orderedStandard.size());
			Assert::AreEqual("standard.deband",
				orderedStandard[0].name.c_str());
			Assert::AreEqual("standard.sharpen",
				orderedStandard[1].name.c_str());
			Assert::AreEqual(0u,
				orderedStandard[0].profileSelectionOrder);
			Assert::AreEqual(1u,
				orderedStandard[1].profileSelectionOrder);
			Assert::AreEqual(90u, orderedStandard[0].stageOrder);
			Assert::AreEqual(10u, orderedStandard[1].stageOrder,
				L"Legacy stage order must not override Standard profile-list order");
			RendererProfileConfig::Model model;
			Assert::IsTrue(RendererProfileConfig::Read(config, model, error),
				std::wstring(error.begin(), error.end()).c_str());
			const auto classic = model.profiles.find("nls.classic");
			Assert::IsTrue(classic != model.profiles.end());
			Assert::IsTrue(classic->second.settings.find("strength") ==
				classic->second.settings.end(),
				L"Shader profiles must not inherit root settings");

			auto sdr = [](const std::string& name, std::string& value)
			{
				if (name == "transfer") { value = "SDR"; return true; }
				return false;
			};
			auto hdr = [](const std::string& name, std::string& value)
			{
				if (name == "transfer") { value = "HDR"; return true; }
				return false;
			};
			UnifiedProfileRuntime::Runtime runtime;
			Assert::IsTrue(runtime.Initialize(config, sdr, error),
				std::wstring(error.begin(), error.end()).c_str());
			const auto initial = runtime.GetSnapshot();
			Assert::AreEqual("base", RendererProfileConfig::FormatSelection(
				initial->effectiveSelections.at("nls")).c_str());
			Assert::AreEqual("base",
				RendererProfileConfig::FormatSelection(
					initial->effectiveSelections.at("standard_shaders")).c_str());
			UnifiedProfileRuntime::SelectionResult selected;
			Assert::IsTrue(runtime.SelectKey("Ctrl+P", sdr, selected, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::AreEqual("protected",
				RendererProfileConfig::FormatSelection(
					selected.snapshot->effectiveSelections.at("nls")).c_str());
			Assert::IsTrue(runtime.SelectKey("Ctrl+S", sdr, selected, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::AreEqual("deband|sharpen",
				RendererProfileConfig::FormatSelection(
					selected.snapshot->effectiveSelections.at("standard_shaders")).c_str(),
				L"A shared standard shortcut replaces the complete selection");
			Assert::IsTrue(runtime.SelectKey("Ctrl+O", sdr, selected, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::AreEqual("base",
				RendererProfileConfig::FormatSelection(
					selected.snapshot->effectiveSelections.at("standard_shaders")).c_str(),
				L"An empty ordinary profile can replace standard shaders with Off");
			UnifiedProfileRuntime::RefreshResult reapplied;
			std::vector<std::string> clearedGroups;
			Assert::IsTrue(runtime.ReapplyRules(sdr, reapplied, clearedGroups, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::AreEqual("protected",
				RendererProfileConfig::FormatSelection(
					reapplied.snapshot->effectiveSelections.at("nls")).c_str());

			// A fresh runtime has no live shortcut override. It restores the manual
			// choices, then lets matching rules replace the configured defaults and
			// persisted fallbacks.
			UnifiedProfileRuntime::Runtime restoredRuntime;
			Assert::IsTrue(restoredRuntime.Initialize(config, sdr, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::AreEqual("protected", RendererProfileConfig::FormatSelection(
				restoredRuntime.GetSnapshot()->effectiveSelections.at("nls")).c_str());
			UnifiedProfileRuntime::RefreshResult refresh;
			Assert::IsTrue(restoredRuntime.Refresh(hdr, refresh, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::IsTrue(refresh.changed);
			Assert::AreEqual("classic",
				RendererProfileConfig::FormatSelection(
					refresh.snapshot->effectiveSelections.at("nls")).c_str());
			Assert::AreEqual("deband|sharpen",
				RendererProfileConfig::FormatSelection(
					refresh.snapshot->effectiveSelections.at("standard_shaders")).c_str());
			Assert::AreEqual(static_cast<size_t>(2), refresh.actions.size(),
				L"Profile-change actions must run for both shader profile groups");

			{
				std::ofstream state(statePath,
					std::ios::out | std::ios::trunc);
				state << "profile.nls: classic|protected\n"
					"profile.standard_shaders: deband|deband\n";
			}
			UnifiedProfileRuntime::Runtime invalidStateRuntime;
			Assert::IsTrue(invalidStateRuntime.Initialize(config, sdr, error),
				std::wstring(error.begin(), error.end()).c_str());
			const auto invalidState = invalidStateRuntime.GetSnapshot();
			Assert::IsTrue(invalidState->manualSelections.find("nls") ==
				invalidState->manualSelections.end());
			Assert::IsTrue(invalidState->manualSelections.find(
				"standard_shaders") == invalidState->manualSelections.end());
			Assert::AreEqual("base", RendererProfileConfig::FormatSelection(
				invalidState->effectiveSelections.at("nls")).c_str(),
				L"A corrupt multi-NLS state must fall back to the configured profile");
			Assert::AreEqual("base", RendererProfileConfig::FormatSelection(
				invalidState->effectiveSelections.at(
					"standard_shaders")).c_str(),
				L"A duplicate Standard state must fall back to the configured profile");

			// Removing the final configured shader profile must still send an
			// explicit empty typed selection to clear a previously active chain.
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[general]\n";
			}
			ConfigFile clearedConfig;
			Assert::IsTrue(clearedConfig.Load(path));
			offSelection.clear();
			activeSections.clear();
			Assert::IsTrue(MadVRShaderLoader::ResolveConfiguredRuleSelection(
				clearedConfig, "@shader-profiles:",
				ShaderRendererBackend::LIBPLACEBO, offSelection,
				activeSections, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::AreEqual(static_cast<size_t>(1), offSelection.size());
			Assert::IsTrue(offSelection.front().none);
			Assert::IsTrue(activeSections.empty());
			DeleteFileA(statePath.c_str());
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(Vp0159ShaderProfilesResolveRootBaseSelection)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-vp0159-root-base-selection.cfg";
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[shader.nls]\n"
					"[shader.nls.standard]\n"
					"shader_type: nls\n"
					"glsl_file: NLS.glsl\n"
					"[shader.nls.plus]\n"
					"shader_type: nls\n"
					"glsl_file: NLSPlus.glsl\n"
					"[shader.standard]\n"
					"type: multi\n";
			}

			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			std::string error;
			Assert::IsTrue(ShaderConfigValidation::Validate(config, error),
				std::wstring(error.begin(), error.end()).c_str());
			std::vector<ConfiguredShaderRule> selection;
			std::vector<std::string> activeSections;
			Assert::IsTrue(MadVRShaderLoader::ResolveConfiguredRuleSelection(
				config, "@shader-profiles:nls.plus|standard.base",
				ShaderRendererBackend::LIBPLACEBO, selection, activeSections,
				error), std::wstring(error.begin(), error.end()).c_str());
			Assert::AreEqual(static_cast<size_t>(1), selection.size());
			Assert::IsTrue(selection.front().nls);
			Assert::AreEqual("NLSPlus.glsl", selection.front().filename.c_str());
			Assert::AreEqual(static_cast<size_t>(2), activeSections.size());
			Assert::AreEqual("shader.nls.plus", activeSections[0].c_str());
			Assert::AreEqual("shader.standard", activeSections[1].c_str());
			selection.clear();
			activeSections.clear();
			error.clear();
			Assert::IsTrue(MadVRShaderLoader::ResolveConfiguredRuleSelection(
				config, "@shader-profiles:nls.standard|standard.base",
				ShaderRendererBackend::LIBPLACEBO, selection, activeSections,
				error), std::wstring(error.begin(), error.end()).c_str());
			Assert::AreEqual(static_cast<size_t>(1), selection.size());
			Assert::IsTrue(selection.front().nls);
			Assert::AreEqual("NLS.glsl", selection.front().filename.c_str());
			Assert::AreEqual(static_cast<size_t>(2), activeSections.size());
			Assert::AreEqual("shader.nls.standard", activeSections[0].c_str());
			Assert::AreEqual("shader.standard", activeSections[1].c_str());
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(Vp0159ReorderedNlsFallbackSelectsFirstProfile)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-vp0159-reordered-nls.cfg";
			const std::string statePath = std::string(temporaryDirectory) +
				"VideoProcessor-vp0159-reordered-nls.state";
			DeleteFileA(statePath.c_str());
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[shader.nls.stretch]\n"
					"label: Nonlinear Stretch\n"
					"shader_type: nls\n"
					"hlsl_file: NLS.hlsl\n"
					"glsl_file: NLS.glsl\n"
					"[shader.nls.off]\n"
					"label: Off\n"
					"shader_type: nls\n";
			}

			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			std::string error;
			Assert::IsTrue(ShaderConfigValidation::Validate(config, error),
				std::wstring(error.begin(), error.end()).c_str());
			auto noRules = [](const std::string&, std::string&) { return false; };
			UnifiedProfileRuntime::Runtime runtime;
			Assert::IsTrue(runtime.Initialize(config, noRules, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::AreEqual("stretch", RendererProfileConfig::FormatSelection(
				runtime.GetSnapshot()->effectiveSelections.at("nls")).c_str(),
				L"The first reordered NLS profile must become the fallback");

			std::vector<ConfiguredShaderRule> selection;
			std::vector<std::string> activeSections;
			Assert::IsTrue(MadVRShaderLoader::ResolveConfiguredRuleSelection(
				config, "@shader-profiles:nls.stretch",
				ShaderRendererBackend::LIBPLACEBO, selection, activeSections,
				error), std::wstring(error.begin(), error.end()).c_str());
			Assert::AreEqual(static_cast<size_t>(1), selection.size());
			Assert::IsTrue(selection.front().nls);
			Assert::IsFalse(selection.front().none);
			Assert::AreEqual("NLS.glsl", selection.front().filename.c_str());
			Assert::AreEqual(static_cast<size_t>(1), activeSections.size());
			Assert::AreEqual("shader.nls.stretch",
				activeSections.front().c_str());
			DeleteFileA(statePath.c_str());
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(Vp0099MaximumStretchRatioIsValidatedAndPublished)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-vp0099-max-stretch.cfg";

			auto resolve = [&](const char* configured,
				double expected, bool valid)
			{
				{
					std::ofstream file(path, std::ios::out | std::ios::trunc);
					file << "[shader.nls]\n"
						"when: $key==\"n\"\n"
						"[shader.nls.standard]\n"
						"when: $key==\"Shift+n\"\n"
						"shader_type: nls\n"
						"glsl_file: NLS.glsl\n"
						"hlsl_file: NLS.hlsl\n";
					if (configured)
						file << "max_stretch_ratio: " << configured << "\n";
				}
				ConfigFile config;
				Assert::IsTrue(config.Load(path));
				std::vector<ConfiguredShaderRule> selection;
				std::string error;
				const bool resolved =
					MadVRShaderLoader::ResolveConfiguredRuleSelection(
						config, "@shader-key:Shift+n", ShaderRendererBackend::LIBPLACEBO,
						selection, error);
				Assert::AreEqual(valid, resolved);
				if (valid)
				{
					Assert::AreEqual(static_cast<size_t>(1), selection.size());
					Assert::AreEqual(expected,
						selection.front().maximumStretchRatio, 0.000001);
					std::vector<ConfiguredShaderRule> madvrSelection;
					Assert::IsTrue(
						MadVRShaderLoader::ResolveConfiguredRuleSelection(
							config, "@shader-key:Shift+n", ShaderRendererBackend::MADVR,
							madvrSelection, error));
					Assert::AreEqual(static_cast<size_t>(1),
						madvrSelection.size());
					Assert::AreEqual(
						selection.front().maximumStretchRatio,
						madvrSelection.front().maximumStretchRatio, 0.000001);
				}
			};

			resolve(nullptr, NLS_DEFAULT_MAXIMUM_STRETCH_RATIO, true);
			resolve("1.0", 1.0, true);
			resolve("1.35", 1.35, true);
			resolve("1.5", 1.5, true);
			resolve("0.99", 0.0, false);
			resolve("1.5001", 0.0, false);
			resolve("not-a-number", 0.0, false);
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(Vp0099TypedNlsDefaultsToExpansionOnly)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-vp0099-expansion-only.cfg";

			auto resolve = [&](const char* direction,
				NlsAspectDirection expectedDirection)
			{
				{
					std::ofstream file(path, std::ios::out | std::ios::trunc);
					file << "[shader.nls]\n"
						"when: $key==\"n\"\n"
						"[shader.nls.standard]\n"
						"when: $key==\"Shift+n\"\n"
						"shader_type: nls\n"
						"glsl_file: NLS.glsl\n"
						"hlsl_file: NLS.hlsl\n";
					if (direction)
						file << "aspect_direction: " << direction << "\n";
				}
				ConfigFile config;
				Assert::IsTrue(config.Load(path));
				for (const ShaderRendererBackend backend : {
					ShaderRendererBackend::LIBPLACEBO,
					ShaderRendererBackend::MADVR })
				{
					std::vector<ConfiguredShaderRule> selection;
					std::string error;
					Assert::IsTrue(
						MadVRShaderLoader::ResolveConfiguredRuleSelection(
							config, "@shader-key:Shift+n", backend,
							selection, error));
					Assert::AreEqual(static_cast<size_t>(1), selection.size());
					Assert::AreEqual(static_cast<int>(expectedDirection),
						static_cast<int>(selection.front().aspectDirection));
				}
			};

			resolve(nullptr, NlsAspectDirection::NARROWER_ONLY);
			resolve("narrower_only", NlsAspectDirection::NARROWER_ONLY);
			resolve("wider_only", NlsAspectDirection::WIDER_ONLY);
			resolve("any", NlsAspectDirection::ANY);
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(Vp0089AndVp0131TypedAdvancedNlsSettingsResolveForAlpha)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-vp0089-vp0131-advanced-nls.cfg";
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[shader.nls]\nshortcut: n\n"
					"[shader.nls.plus]\nshortcut: b\n"
					"shader_type: nls\n"
					"glsl_file: NLSPlus.glsl\n"
					"axis_balance: 0.25\n"
					"max_center_zoom: 1.08\n"
					"horizontal_center_protection: 0.35\n"
					"vertical_center_protection: 0.25\n"
					"aspect_direction: wider_only\n"
					"vprenderer_max_crop_percent: 6\n"
					"vprenderer_crop_preference: minimize_distortion\n";
			}

			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			std::string error;
			Assert::IsTrue(MainConfigSchema::Validate(config, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::IsTrue(ShaderConfigValidation::Validate(config, error),
				std::wstring(error.begin(), error.end()).c_str());
			std::vector<ConfiguredShaderRule> selection;
			Assert::IsTrue(MadVRShaderLoader::ResolveConfiguredRuleSelection(
				config, "@shader-key:b", ShaderRendererBackend::LIBPLACEBO,
				selection, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::AreEqual(static_cast<size_t>(1), selection.size());
			Assert::AreEqual("NLSPlus.glsl",
				selection.front().filename.c_str());
			Assert::AreEqual(static_cast<int>(NlsAspectDirection::WIDER_ONLY),
				static_cast<int>(selection.front().aspectDirection));
			Assert::AreEqual(6.0,
				selection.front().vpRendererMaximumCropPercent, 0.000001);
			Assert::AreEqual(static_cast<int>(
				NlsPresentationCropPreference::MINIMIZE_DISTORTION),
				static_cast<int>(selection.front().vpRendererCropPreference));
			Assert::AreEqual(0.25, std::stod(selection.front().parameters.at(
				"axis_balance")), 0.000001);
			Assert::AreEqual(1.08, std::stod(selection.front().parameters.at(
				"max_center_zoom")), 0.000001);
			Assert::AreEqual(0.35, std::stod(selection.front().parameters.at(
				"horizontal_center_protection")), 0.000001);
			Assert::AreEqual(0.25, std::stod(selection.front().parameters.at(
				"vertical_center_protection")), 0.000001);
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(Vp0089NlsPlusNewParametersHaveBackwardCompatibleDefaults)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-vp0089-nls-plus-upgrade.cfg";
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[shader.nls]\nshortcut: n\n"
					"[shader.nls.plus]\nshortcut: b\n"
					"shader_type: nls\n"
					"glsl_file: NLSPlus.glsl\n"
					"axis_balance: 0.5\n";
			}

			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			std::string error;
			std::vector<ConfiguredShaderRule> selection;
			Assert::IsTrue(MadVRShaderLoader::ResolveConfiguredRuleSelection(
				config, "@shader-key:b", ShaderRendererBackend::LIBPLACEBO,
				selection, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::AreEqual(static_cast<size_t>(1), selection.size());
			Assert::AreEqual(1.08, std::stod(selection.front().parameters.at(
				"max_center_zoom")), 0.000001);
			Assert::AreEqual(0.35, std::stod(selection.front().parameters.at(
				"horizontal_center_protection")), 0.000001);
			Assert::AreEqual(0.25, std::stod(selection.front().parameters.at(
				"vertical_center_protection")), 0.000001);
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(Vp0089AndVp0131InvalidAdvancedNlsSettingsAreRejected)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-vp0089-vp0131-invalid-nls.cfg";
			auto rejects = [&](const char* setting)
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[shader.nls]\nshortcut: n\n"
					"[shader.nls.plus]\nshortcut: b\n"
					"shader_type: nls\n"
					"glsl_file: NLSPlus.glsl\n" << setting << "\n";
				file.close();
				ConfigFile config;
				Assert::IsTrue(config.Load(path));
				std::string error;
				Assert::IsFalse(ShaderConfigValidation::Validate(config, error));
			};
			rejects("axis_balance: 1.01");
			rejects("max_center_zoom: 1.251");
			rejects("horizontal_center_protection: 0.451");
			rejects("vertical_center_protection: -0.001");
			rejects("aspect_direction: sideways");
			rejects("vprenderer_max_crop_percent: 10.01");
			rejects("vprenderer_crop_preference: automatic");
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(MainConfigSchemaAcceptsLegacyQueueNamesButRejectsAmbiguousAliases)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-legacy-queue-schema.cfg";
			ConfigFile config;
			std::string error;

			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[queue]\n"
					"startup_preroll_frames: 0\n"
					"steady_reserve_frames: 2\n"
					"[directshow]\n"
					"presentation_lead_frames: 1\n";
			}
			Assert::IsTrue(config.Load(path));
			Assert::IsTrue(MainConfigSchema::Validate(config, error));

			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[queue]\n"
					"target_frames: 4\n"
					"steady_reserve_frames: 2\n";
			}
			Assert::IsTrue(config.Load(path));
			Assert::IsFalse(MainConfigSchema::Validate(config, error));
			Assert::IsTrue(error.find("both") != std::string::npos);

			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[queue]\nlead_frames: 1\n"
					"[directshow]\npresentation_lead_frames: 1\n";
			}
			Assert::IsTrue(config.Load(path));
			Assert::IsFalse(MainConfigSchema::Validate(config, error));
			Assert::IsTrue(error.find("both") != std::string::npos);
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(DirectShowSchemaOwnsAllRendererOverridesAndRejectsStartupKeys)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-directshow-schema.cfg";
			ConfigFile config;
			std::string error;

			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[directshow]\n"
					"frame_offset: AUTO\n"
					"renderer_transfer_matrix: BT2020_10\n"
					"renderer_primaries: BT2020\n";
			}
			Assert::IsTrue(config.Load(path));
			Assert::IsTrue(MainConfigSchema::Validate(config, error),
				std::wstring(error.begin(), error.end()).c_str());

			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[general]\n"
					"capture_input: HDMI\n"
					"video_conversion: V210_TO_P010\n"
					"container_colorspace: BT2020\n"
					"hdr_colorspace: FOLLOW_INPUT_LLDV\n"
					"hdr_luminance: FOLLOW_INPUT_LLDV\n"
					"[vprenderer]\nquality: high\n";
			}
			Assert::IsTrue(config.Load(path));
			Assert::IsTrue(MainConfigSchema::Validate(config, error),
				std::wstring(error.begin(), error.end()).c_str());

			// General is the shared default and DirectShow is now an explicit
			// override, so both fields are valid together.
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[general]\nvideo_conversion: V210_TO_P010\n"
					"container_colorspace: BT2020\n"
					"[directshow]\nvideo_conversion: NONE\n"
					"container_colorspace: REC709\n"
					"[vprenderer]\nquality: high\n"
					"video_conversion: V210_TO_P010\n"
					"hdr_colorspace: FOLLOW_INPUT_LLDV\n";
			}
			Assert::IsTrue(config.Load(path));
			Assert::IsTrue(MainConfigSchema::Validate(config, error),
				std::wstring(error.begin(), error.end()).c_str());
			RendererProfileConfig::Model rendererModel;
			Assert::IsTrue(RendererProfileConfig::Read(config, rendererModel, error),
				std::wstring(error.begin(), error.end()).c_str());

			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[directshow]\ncapture_device: not-valid-here\n";
			}
			Assert::IsTrue(config.Load(path));
			Assert::IsFalse(MainConfigSchema::Validate(config, error));
			Assert::IsTrue(error.find("capture_device") != std::string::npos);
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(QueueRecoveryUsesDefaultQueueAndRejectsLegacyDuplicates)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-queue-recovery-migration.cfg";
			ConfigFile config;
			std::string error;
			std::string value;
			std::string section;

			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[queue.normal]\n"
					"queue_size: 32\n"
					"reset_after_render_restart_seconds: 7\n"
					"[queue.low_latency]\n"
					"queue_size: 1\n"
					"[queue_recovery]\n"
					"reset_queue_too_large_percent: 70\n";
			}
			Assert::IsTrue(config.Load(path));
			Assert::IsTrue(MainConfigSchema::Validate(config, error),
				std::wstring(error.begin(), error.end()).c_str());
			RendererProfileConfig::Model model;
			Assert::IsTrue(RendererProfileConfig::Read(config, model, error),
				std::wstring(error.begin(), error.end()).c_str());
			const auto queue = std::find_if(model.groups.begin(), model.groups.end(),
				[](const RendererProfileConfig::Group& group)
				{ return group.name == "queue"; });
			Assert::IsTrue(queue != model.groups.end());
			Assert::AreEqual("normal", queue->defaultSelection.c_str());
			Assert::IsTrue(QueueConfiguration::TryGetRecoveryString(config,
				"reset_after_render_restart_seconds", value, &section));
			Assert::AreEqual("7", value.c_str());
			Assert::AreEqual("queue.normal", section.c_str());
			Assert::IsTrue(QueueConfiguration::TryGetRecoveryString(config,
				"reset_queue_too_large_percent", value, &section));
			Assert::AreEqual("70", value.c_str());
			Assert::AreEqual("queue_recovery", section.c_str());

			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[queue.named]\nqueue_size: 1\n"
					"[queue]\n"
					"reset_after_render_restart_seconds: 4\n";
			}
			Assert::IsTrue(config.Load(path));
			Assert::IsTrue(MainConfigSchema::Validate(config, error));
			Assert::IsTrue(QueueConfiguration::TryGetRecoveryString(config,
				"reset_after_render_restart_seconds", value, &section));
			Assert::AreEqual("4", value.c_str());
			Assert::AreEqual("queue", section.c_str());

			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[queue]\n"
					"reset_after_render_restart_seconds: 4\n"
					"[queue_recovery]\n"
					"reset_after_render_restart_seconds: 8\n";
			}
			Assert::IsTrue(config.Load(path));
			error.clear();
			Assert::IsFalse(MainConfigSchema::Validate(config, error));
			Assert::IsTrue(error.find("queue_recovery") != std::string::npos);
			Assert::IsTrue(error.find("reset_after_render_restart_seconds") !=
				std::string::npos);

			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[queue]\n"
					"reset_after_render_restart_seconds: 4\n"
					"[queue.low_latency]\n"
					"lead_frames: 0\n"
					"startup_preroll_frames: 1\n"
					"target_frames: 1\n"
					"active_picture_lookahead_frames: 2\n"
					"reset_after_render_restart_seconds: 2\n"
					"reset_queue_too_large_percent: 200\n";
			}
			Assert::IsTrue(config.Load(path));
			error.clear();
			Assert::IsTrue(MainConfigSchema::Validate(config, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::IsTrue(RendererProfileConfig::Read(config, model, error),
				std::wstring(error.begin(), error.end()).c_str());
			RendererProfileConfig::ResolvedQueue resolved;
			Assert::IsTrue(RendererProfileConfig::ResolveQueue(
				model, "low_latency", resolved, error));
			Assert::AreEqual(size_t{ 0 }, resolved.leadFrames);
			Assert::AreEqual(size_t{ 1 }, resolved.startupPrerollFrames);
			Assert::AreEqual(size_t{ 1 }, resolved.targetFrames);
			Assert::AreEqual(size_t{ 2 }, resolved.activePictureLookaheadFrames);
			Assert::AreEqual(2, resolved.resetAfterRendererRestartSeconds);
			Assert::AreEqual(200, resolved.resetQueueTooLargePercent);

			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[queue]\nreset_queue_too_large_percent: 201\n";
			}
			Assert::IsTrue(config.Load(path));
			error.clear();
			Assert::IsFalse(MainConfigSchema::Validate(config, error));
			Assert::IsTrue(error.find("1 to 200") != std::string::npos);
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(LldvProfilesUseOrderedSelectionAndInheritBaselineMetadata)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-lldv-profiles.cfg";
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[lldv.cinema]\n"
					"max_cll: 1000\n"
					"mastering_min_luminance: 0.001\n"
					"mastering_max_luminance: 4000\n"
					"[lldv.hdr]\n"
					"when: ${eotf}==\"HDR\"\n"
					"max_fall: 401\n"
					"[lldv.pq]\n"
					"when: ${transfer}==\"PQ\"\n"
					"shortcut: Shift+l\n"
					"max_fall: 500\n";
			}

			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			std::string error;
			Assert::IsTrue(MainConfigSchema::Validate(config, error),
				std::wstring(error.begin(), error.end()).c_str());
			RendererProfileConfig::Model model;
			Assert::IsTrue(RendererProfileConfig::Read(config, model, error),
				std::wstring(error.begin(), error.end()).c_str());
			const auto lldvGroup = std::find_if(model.groups.begin(),
				model.groups.end(), [](const RendererProfileConfig::Group& group)
				{ return group.name == "lldv"; });
			Assert::IsTrue(lldvGroup != model.groups.end());
			Assert::AreEqual("cinema", lldvGroup->defaultSelection.c_str());
			Assert::AreEqual(static_cast<size_t>(3), lldvGroup->profiles.size());
			Assert::AreEqual("hdr", lldvGroup->profiles[1].c_str());
			std::vector<std::string> chords;
			Assert::IsTrue(RendererProfileConfig::CollectKeyChords(model,
				chords, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::IsTrue(std::find(chords.begin(), chords.end(), "Shift+L") !=
				chords.end());

			UnifiedProfileRuntime::Runtime runtime;
			const auto hdrAndPq = [](const std::string& variable,
				std::string& value)
			{
				if (variable == "eotf") { value = "HDR"; return true; }
				if (variable == "transfer") { value = "PQ"; return true; }
				return false;
			};
			Assert::IsTrue(runtime.Initialize(config, hdrAndPq, error),
				std::wstring(error.begin(), error.end()).c_str());
			const auto initial = runtime.GetSnapshot();
			Assert::IsTrue(initial != nullptr);
			Assert::AreEqual("hdr", initial->lldv.profile.c_str());
			Assert::IsTrue(initial->lldv.hasMaxCll);
			Assert::IsTrue(std::abs(initial->lldv.maxCll - 1000.0) < 1e-12);
			Assert::IsTrue(initial->lldv.hasMaxFall);
			Assert::IsTrue(std::abs(initial->lldv.maxFall - 401.0) < 1e-12);
			Assert::IsTrue(std::abs(initial->lldv.masteringMaxLuminance -
				4000.0) < 1e-12);

			UnifiedProfileRuntime::SelectionResult selection;
			Assert::IsTrue(runtime.SelectKey("Shift+l", hdrAndPq,
				selection, error),
				std::wstring(error.begin(), error.end()).c_str());
			Assert::IsTrue(selection.changed);
			Assert::AreEqual("pq", selection.snapshot->lldv.profile.c_str());
			Assert::IsTrue(std::abs(selection.snapshot->lldv.maxCll -
				1000.0) < 1e-12);
			Assert::IsTrue(std::abs(selection.snapshot->lldv.maxFall -
				500.0) < 1e-12);
			Assert::IsTrue(std::abs(selection.snapshot->lldv.
				masteringMinLuminance - 0.001) < 1e-12);
			Assert::AreEqual("pq",
				RendererProfileConfig::FormatSelection(
					selection.snapshot->effectiveSelections.at("lldv")).c_str());

			const RendererProfileConfig::LldvMetadata legacyDefaults =
				RendererProfileConfig::DefaultLldvMetadata(false);
			const RendererProfileConfig::LldvMetadata newDefaults =
				RendererProfileConfig::DefaultLldvMetadata(true);
			Assert::IsTrue(std::abs(legacyDefaults.maxFall - 1000.0) < 1e-12);
			Assert::IsTrue(std::abs(legacyDefaults.masteringMinLuminance -
				0.0001) < 1e-12);
			Assert::IsTrue(std::abs(newDefaults.maxFall - 401.0) < 1e-12);
			Assert::IsTrue(std::abs(newDefaults.masteringMaxLuminance -
				4000.0) < 1e-12);

			DeleteFileA(path.c_str());
		}

		TEST_METHOD(DvProfilesResolveModeAndPublishModeOnlyReloads)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			char fixtureDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempFileNameA(temporaryDirectory, "dvp", 0, fixtureDirectory) != 0);
			Assert::IsTrue(DeleteFileA(fixtureDirectory));
			Assert::IsTrue(CreateDirectoryA(fixtureDirectory, nullptr));
			const std::string path = std::string(fixtureDirectory) + "\\VideoProcessor.cfg";
			const auto writeConfig = [&](const std::string& mode)
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[general]\ndolby_vision_tunnel: true\n"
					"[lldv.legacy]\nmax_cll: 1000\n"
					"[lldv.tunnel]\nmax_fall: 401\n";
				if (!mode.empty()) file << "dolby_vision_tunnel: " << mode << "\n";
				file << "[lldv.plain]\ndolby_vision_tunnel: false\n";
			};
			const auto source = [](const std::string& name, std::string& value)
			{
				if (name == "eotf") { value = "HDR"; return true; }
				if (name == "transfer") { value = "PQ"; return true; }
				return false;
			};
			writeConfig("true");
			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			std::string error;
			UnifiedProfileRuntime::Runtime runtime;
			Assert::IsTrue(runtime.Initialize(config, source, error),
				std::wstring(error.begin(), error.end()).c_str());
			const auto legacy = runtime.GetSnapshot();
			Assert::IsFalse(legacy->lldv.hasDolbyVisionTunnel);
			Assert::IsTrue(legacy->lldv.UseDolbyVisionTunnel(true));
			Assert::IsFalse(legacy->lldv.UseDolbyVisionTunnel(false));

			UnifiedProfileRuntime::SelectionResult selection;
			Assert::IsTrue(runtime.SelectProfile("lldv", "plain", true, source, selection, error));
			Assert::IsTrue(selection.snapshot->lldv.hasDolbyVisionTunnel);
			Assert::IsFalse(selection.snapshot->lldv.UseDolbyVisionTunnel(true));
			Assert::IsTrue(runtime.SelectProfile("lldv", "tunnel", true, source, selection, error));
			Assert::IsTrue(selection.snapshot->lldv.UseDolbyVisionTunnel(false));
			Assert::IsTrue(selection.snapshot->lldv.hasMaxCll);
			Assert::IsTrue(std::abs(selection.snapshot->lldv.maxCll - 1000.0) < 1e-12);

			writeConfig("false");
			ConfigFile updated;
			Assert::IsTrue(updated.Load(path));
			UnifiedProfileRuntime::RefreshResult reload;
			Assert::IsTrue(runtime.Reload(updated, source, reload, error));
			Assert::IsTrue(reload.changed);
			Assert::AreEqual("tunnel", reload.snapshot->lldv.profile.c_str());
			Assert::IsFalse(reload.snapshot->lldv.UseDolbyVisionTunnel(true));

			writeConfig("");
			ConfigFile legacyAgain;
			Assert::IsTrue(legacyAgain.Load(path));
			Assert::IsTrue(runtime.Reload(legacyAgain, source, reload, error));
			Assert::IsTrue(reload.changed);
			Assert::IsFalse(reload.snapshot->lldv.hasDolbyVisionTunnel);
			Assert::IsTrue(reload.snapshot->lldv.UseDolbyVisionTunnel(true));

			writeConfig("invalid");
			ConfigFile invalid;
			Assert::IsTrue(invalid.Load(path));
			Assert::IsFalse(runtime.Reload(invalid, source, reload, error));
			Assert::IsTrue(runtime.GetSnapshot()->lldv.UseDolbyVisionTunnel(true));
			DeleteFileA(runtime.StatePath().c_str());
			DeleteFileA(path.c_str());
			RemoveDirectoryA(fixtureDirectory);
		}
		TEST_METHOD(LegacyLldvRootRemainsTheBaselineProfile)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-lldv-root.cfg";
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[lldv]\nmax_cll: 900\n"
					"mastering_max_luminance: 3000\n";
			}
			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			std::string error;
			Assert::IsTrue(MainConfigSchema::Validate(config, error));
			UnifiedProfileRuntime::Runtime runtime;
			Assert::IsTrue(runtime.Initialize(config,
				[](const std::string&, std::string&) { return false; }, error),
				std::wstring(error.begin(), error.end()).c_str());
			const auto snapshot = runtime.GetSnapshot();
			Assert::AreEqual("base", snapshot->lldv.profile.c_str());
			Assert::IsTrue(std::abs(snapshot->lldv.maxCll - 900.0) < 1e-12);
			Assert::IsTrue(std::abs(snapshot->lldv.masteringMaxLuminance -
				3000.0) < 1e-12);
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(MainConfigSchemaRejectsForeignAndIllTypedKeys)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-main-schema-invalid.cfg";
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[command_line]\nalpha_queue_size: 1\n";
			}

			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			std::string error;
			Assert::IsFalse(MainConfigSchema::Validate(config, error));
			Assert::IsTrue(error.find("alpha_queue_size") != std::string::npos);

			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[command_line]\nqueue_size: 0\n";
			}
			Assert::IsTrue(config.Load(path));
			Assert::IsFalse(MainConfigSchema::Validate(config, error));
			Assert::IsTrue(error.find("queue_size") != std::string::npos);

			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[queue]\nqueue_size: 0\n";
			}
			Assert::IsTrue(config.Load(path));
			Assert::IsFalse(MainConfigSchema::Validate(config, error));
			Assert::IsTrue(error.find("queue_size") != std::string::npos);

			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[queue]\ntarget_frames: 17\n";
			}
			Assert::IsTrue(config.Load(path));
			Assert::IsFalse(MainConfigSchema::Validate(config, error));
			Assert::IsTrue(error.find("target_frames") != std::string::npos);

			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[queue]\nactive_picture_lookahead_frames: 9\n";
			}
			Assert::IsTrue(config.Load(path));
			Assert::IsFalse(MainConfigSchema::Validate(config, error));
			Assert::IsTrue(error.find("active_picture_lookahead_frames") !=
				std::string::npos);

			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[queue]\nlead_frames: 17\n";
			}
			Assert::IsTrue(config.Load(path));
			Assert::IsFalse(MainConfigSchema::Validate(config, error));
			Assert::IsTrue(
				error.find("lead_frames") != std::string::npos);
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(MainConfigSchemaValidatesForegroundOnlyShortcutPolicy)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-shortcut-focus-schema.cfg";
			ConfigFile config;
			std::string error;

			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[shortcuts]\nforeground_only: true\n";
			}
			Assert::IsTrue(config.Load(path));
			Assert::IsTrue(MainConfigSchema::Validate(config, error));

			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[shortcuts]\nforeground_only: sometimes\n";
			}
			Assert::IsTrue(config.Load(path));
			Assert::IsFalse(MainConfigSchema::Validate(config, error));
			Assert::IsTrue(error.find("foreground_only") != std::string::npos);
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(MainConfigSchemaOwnsOnlyTheKnownLoggingKey)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-logging-schema.cfg";
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				// Value validation intentionally belongs to the non-fatal
				// startup resolver, not the strict main schema.
				file << "[logging]\ndebug_log_retention: invalid\n";
			}

			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			std::string error;
			Assert::IsTrue(MainConfigSchema::OwnsSection("logging"));
			Assert::IsTrue(MainConfigSchema::Validate(config, error));

			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[logging]\nunknown_logging_key: 10\n";
			}
			Assert::IsTrue(config.Load(path));
			Assert::IsFalse(MainConfigSchema::Validate(config, error));
			Assert::IsTrue(
				error.find("unknown_logging_key") != std::string::npos);
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(RendererConfigViewReadsCanonicalNamespace)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-vpvr-canonical.cfg";
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[general]\n"
					"persist_profile_selection: true\n"
					"event_action_delay_seconds: 5\n"
					"[vpvr.display]\n"
					"quality: high\n"
					"sdr_target_nits: 100\n"
					"[vpvr.general]\n"
					"profile_update_mode: never\n"
					"live_profile_updates: true\n"
					"switch_refresh_rate: false\n";
			}

			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			RendererConfigView view(config);
			std::string error;
			std::vector<std::string> warnings;
			Assert::IsTrue(view.Validate(error, warnings));
			Assert::IsTrue(error.empty());
			Assert::IsTrue(warnings.empty());
			std::string quality;
			std::string profileUpdateMode;
			bool liveProfileUpdates = false;
			bool switchRefreshRate = true;
			Assert::IsTrue(view.TryGetDisplayString("quality", quality));
			Assert::AreEqual("high", quality.c_str());
			Assert::IsTrue(view.TryGetPolicyString(
				"profile_update_mode", profileUpdateMode));
			Assert::AreEqual("never", profileUpdateMode.c_str());
			Assert::IsTrue(view.TryGetPolicyBool(
				"live_profile_updates", liveProfileUpdates));
			Assert::IsTrue(liveProfileUpdates);
			Assert::IsTrue(view.TryGetPolicyBool(
				"switch_refresh_rate", switchRefreshRate));
			Assert::IsFalse(switchRefreshRate);
			Assert::IsTrue(RendererProfileConfig::OwnsSection(
				"vpvr.display"));
			Assert::IsTrue(RendererProfileConfig::OwnsSection(
				"vpvr.general"));
			Assert::IsFalse(RendererProfileConfig::OwnsSection(
				"vpvr.unknown"));
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(RendererConfigViewRejectsCanonicalDisplayCoexistence)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-vpvr-display-conflict.cfg";
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[vpvr.display]\nquality: high\n"
					"[display]\n";
			}

			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			std::string error;
			std::vector<std::string> warnings;
			Assert::IsFalse(
				RendererConfigView(config).Validate(error, warnings));
			Assert::IsTrue(error.find("vpvr.display") != std::string::npos);
			Assert::IsTrue(error.find("[display]") != std::string::npos);
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(RendererConfigViewRejectsPolicyKeyDuplicate)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-vpvr-policy-conflict.cfg";
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[general]\n"
					"persist_profile_selection: true\n"
					"output_diagnostics: true\n"
					"[vpvr.general]\n"
					"output_diagnostics: true\n";
			}

			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			std::string error;
			std::vector<std::string> warnings;
			Assert::IsFalse(
				RendererConfigView(config).Validate(error, warnings));
			Assert::IsTrue(
				error.find("output_diagnostics") != std::string::npos);
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(RendererConfigViewPreservesLegacyPrecedence)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-vpvr-legacy-precedence.cfg";
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[libplacebo]\n"
					"quality: fast\n"
					"sdr_target_nits: 80\n"
					"switch_refresh_rate: false\n"
					"[display]\n"
					"quality: high\n"
					"[general]\n"
					"switch_refresh_rate: true\n";
			}

			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			RendererConfigView view(config);
			std::string error;
			std::vector<std::string> warnings;
			Assert::IsTrue(view.Validate(error, warnings));
			Assert::AreEqual(static_cast<size_t>(2), warnings.size());
			std::string value;
			bool policy = false;
			Assert::IsTrue(view.TryGetDisplayString("quality", value));
			Assert::AreEqual("high", value.c_str());
			Assert::IsTrue(view.TryGetDisplayString(
				"sdr_target_nits", value));
			Assert::AreEqual("80", value.c_str());
			Assert::IsTrue(view.TryGetPolicyBool(
				"switch_refresh_rate", policy));
			Assert::IsTrue(policy);
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(RendererConfigViewWarnsOnlyForConsumedLegacySections)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-vpvr-unused-legacy.cfg";
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[display]\n"
					"quality: high\n"
					"[libplacebo]\n"
					"quality: fast\n";
			}

			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			std::string error;
			std::vector<std::string> warnings;
			Assert::IsTrue(
				RendererConfigView(config).Validate(error, warnings));
			Assert::AreEqual(static_cast<size_t>(1), warnings.size());
			Assert::IsTrue(
				warnings.front().find("[display]") != std::string::npos);
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(RendererConfigRejectsWrongCanonicalOwnership)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-vpvr-wrong-owner.cfg";
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[vpvr.display]\n"
					"switch_refresh_rate: true\n";
			}

			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			RendererProfileConfig::Model model;
			std::string error;
			Assert::IsFalse(
				RendererProfileConfig::Read(config, model, error));
			Assert::IsTrue(
				error.find("switch_refresh_rate") != std::string::npos);
			DeleteFileA(path.c_str());
		}

        TEST_METHOD(HdrToneMapTargetGammaAndTargetPrimariesValidateCanonicalAndOldKeys)
        {
            for (const std::string value : { "bt1886", "srgb", "1.8", "2.0", "2.2", "2.4", "2.6", "2.8" })
            {
                Assert::IsFalse(RendererProfileConfig::ValidateTargetRendererSetting("hdr_tone_map_target_gamma", value));
                Assert::IsTrue(RendererProfileConfig::ValidateColorConfigSetting("hdr_tone_map_target_gamma", value));
            }
            for (const std::string value : { "auto", "display", "pq", "2.5", "" })
                Assert::IsFalse(RendererProfileConfig::ValidateColorConfigSetting("hdr_tone_map_target_gamma", value));
            for (const std::string value : { "rec709", "p3_d65", "bt2020" })
                for (const std::string key : { "target_primaries", "sdr_target_primaries" })
                {
                    Assert::IsTrue(RendererProfileConfig::ValidateTargetRendererSetting(key, value));
                    Assert::IsTrue(RendererProfileConfig::ValidateColorConfigSetting(key, value));
                }
            Assert::IsFalse(RendererProfileConfig::ValidateColorConfigSetting("target_primaries", "auto"));
        }

        TEST_METHOD(P3MasteringSwitchValidatesAndColorProfileSelectionOverridesBaseline)
        {
            Assert::IsTrue(RendererProfileConfig::ValidateColorConfigSetting(
                "assume_p3_mastering", "true"));
            Assert::IsTrue(RendererProfileConfig::ValidateColorConfigSetting(
                "assume_p3_mastering", "false"));
            Assert::IsFalse(RendererProfileConfig::ValidateColorConfigSetting(
                "assume_p3_mastering", "maybe"));

            CachedConfigTestFile file;
            {
                std::ofstream output(file.path);
                output << "[vprenderer.Default]\nquality: high\n"
                    "[vprenderer.color]\nassume_p3_mastering: true\n"
                    "[vprenderer.color.Scope]\nwhen: ${width} > 0\n"
                    "assume_p3_mastering: false\n"
                    "[vprenderer.color.Inherited]\nwhen: ${width} < 0\n"
                    "output_gamma: 2.2\n";
            }
            ConfigFile config;
            Assert::IsTrue(config.Load(file.path));
            RendererProfileConfig::Model model;
            std::string error;
            Assert::IsTrue(RendererProfileConfig::Read(config, model, error),
                std::wstring(error.begin(), error.end()).c_str());
            Assert::AreEqual(std::string("true"),
                model.profiles.at("color.inherited").settings.at("assume_p3_mastering"));
            Assert::AreEqual(std::string("false"),
                model.profiles.at("color.scope").settings.at("assume_p3_mastering"));
            std::vector<RendererProfileConfig::AutomaticSelection> selected;
            Assert::IsTrue(RendererProfileConfig::SelectAutomatic(model,
                [](const std::string& key, std::string& value)
                { if (key != "width") return false; value = "3840"; return true; },
                selected, error));
            bool found = false;
            for (const auto& item : selected)
                if (item.group == "color")
                {
                    Assert::AreEqual(std::string("scope"), item.profiles.front());
                    found = true;
                }
            Assert::IsTrue(found);
        }

        TEST_METHOD(ColorCalibrationAliasesResolveBeforeInheritance)
        {
            char directory[MAX_PATH] = {};
            Assert::IsTrue(GetTempPathA(ARRAYSIZE(directory), directory) > 0);
            const std::string path = std::string(directory) + "VP0174-color-calibration-inheritance.cfg";
            for (const char* root : { "vprenderer.color", "vprenderer.color.Default" })
            {
                {
                    std::ofstream file(path);
                    file << "[vprenderer.Default]\nquality: high\n"
                        "[vprenderer.Fast]\nquality: fast\nwhen: ${width} > 2000\n"
                        "[" << root << "]\nhdr_tone_map_target_gamma: 2.6\ntarget_primaries: rec709\n"
                        "calibration_lut_enabled: true\ncalibration_lut_bt709: root.cube\n"
                        "[vprenderer.color.OldChild]\ncalibration_lut_input_transfer: 2.4\nsdr_target_primaries: bt2020\n"
                        "[vprenderer.color.DisplayChild]\ncalibration_lut_input_transfer: display\n"
                        "[vprenderer.color.BothChild]\nhdr_tone_map_target_gamma: 2.0\ncalibration_lut_input_transfer: 2.8\n"
                        "target_primaries: p3_d65\nsdr_target_primaries: bt2020\n"
                        "[vprenderer.color.Inherited]\noutput_gamma: 2.2\n"
                        "[vprenderer.color.Clear]\ncalibration_lut_enabled: false\ncalibration_lut_bt709: none\n";
                }
                ConfigFile config;
                Assert::IsTrue(config.Load(path));
                RendererProfileConfig::Model model;
                std::string error;
                Assert::IsTrue(RendererProfileConfig::Read(config, model, error),
                    std::wstring(error.begin(), error.end()).c_str());
                Assert::AreEqual(std::string("2.4"), model.profiles.at("color.oldchild").settings.at("hdr_tone_map_target_gamma"));
                Assert::AreEqual(std::string("2.2"), model.profiles.at("color.displaychild").settings.at("hdr_tone_map_target_gamma"));
                Assert::AreEqual(std::string("2.0"), model.profiles.at("color.bothchild").settings.at("hdr_tone_map_target_gamma"));
                Assert::AreEqual(std::string("2.6"), model.profiles.at("color.inherited").settings.at("hdr_tone_map_target_gamma"));
                Assert::AreEqual(std::string("root.cube"), model.profiles.at("color.inherited").settings.at("calibration_lut_bt709"));
                Assert::AreEqual(std::string("true"), model.profiles.at("color.inherited").settings.at("calibration_lut_enabled"));
                Assert::AreEqual(std::string("none"), model.profiles.at("color.clear").settings.at("calibration_lut_bt709"));
                Assert::AreEqual(std::string("false"), model.profiles.at("color.clear").settings.at("calibration_lut_enabled"));
                Assert::AreEqual(std::string("bt2020"), model.profiles.at("color.oldchild").settings.at("target_primaries"));
                Assert::AreEqual(std::string("p3_d65"), model.profiles.at("color.bothchild").settings.at("target_primaries"));
                for (const char* rendering : { "display.default", "display.fast" })
                    for (const auto& value : model.profiles.at(rendering).settings)
                        Assert::IsFalse(CalibrationProfileMigration::IsKey(value.first));
                std::string colorSelection;
                for (const char* width : { "1920", "3840" })
                {
                    std::vector<RendererProfileConfig::AutomaticSelection> selected;
                    Assert::IsTrue(RendererProfileConfig::SelectAutomatic(model,
                        [width](const std::string& key, std::string& value)
                        { if (key != "width") return false; value = width; return true; }, selected, error));
                    for (const auto& item : selected)
                        if (item.group == "color")
                        {
                            Assert::IsFalse(item.profiles.empty());
                            if (colorSelection.empty()) colorSelection = item.profiles.front();
                            Assert::AreEqual(colorSelection, item.profiles.front());
                        }
                }
                Assert::IsFalse(colorSelection.empty());
            }
            DeleteFileA(path.c_str());
        }

        TEST_METHOD(CalibrationArchivesPassRuntimeValidationForTargetAndOlderFormats)
        {
            char directory[MAX_PATH] = {};
            Assert::IsTrue(GetTempPathA(ARRAYSIZE(directory), directory) > 0);
            const std::string path = std::string(directory) + "VP0174-calibration-archive-ownership.cfg";
            for (const char* section : { "vprenderer.color.default", "display" })
                for (const char* archive : { "calibration_archive", "calibration_archive.default", "calibration_archive.default_2" })
                {
                    {
                        std::ofstream file(path);
                        file << "[" << section << "]\noutput_gamma: 2.2\n[" << archive << "]\n"
                            "calibration_lut_input_transfer: display\nunknown_original_setting: preserved\n"
                            "when: original selector retained verbatim\n";
                    }
                    ConfigFile config;
                    Assert::IsTrue(config.Load(path));
                    RendererProfileConfig::Model model;
                    std::string error;
                    Assert::IsTrue(RendererProfileConfig::ValidateOwnedSections(config, error),
                        std::wstring(error.begin(), error.end()).c_str());
                    const bool read = RendererProfileConfig::Read(config, model, error);
                    Assert::IsTrue(read, std::wstring(error.begin(), error.end()).c_str());
                    Assert::AreEqual(std::string("preserved"), config.GetSectionValues(archive)->at("unknown_original_setting"));
                }
            DeleteFileA(path.c_str());
        }

        TEST_METHOD(CalibrationMigrationPreservesDistinctSetsSelectorsAndArchiveCollisions)
        {
            using namespace CalibrationProfileMigration;
            Sections sections = {
                {"vprenderer.default", {{"quality","high"},{"calibration_lut_enabled","true"},{"calibration_lut_bt709","a.cube"},{"hdr_tone_map_target_gamma","2.2"},{"shortcut","F8"}}},
                {"vprenderer.cinema", {{"quality","balanced"},{"calibration_lut_bt709","b.cube"},{"hdr_tone_map_target_gamma","2.4"},{"when","${width} > 2000"}}},
                {"vprenderer.duplicate", {{"calibration_lut_bt709","b.cube"},{"calibration_lut_input_transfer","2.4"}}},
                {"vprenderer.color.rec709", {{"target_primaries","rec709"},{"output_gamma","2.2"},{"shortcut","F5"}}},
                {"vprenderer.color.bt2020", {{"target_primaries","bt2020"},{"output_gamma","2.4"},{"when","${width} > 2000"}}},
                {"calibration_archive.cinema", {{"prior","retained"}}} };
            std::vector<std::string> order = {"vprenderer.default","vprenderer.cinema","vprenderer.duplicate",
                "vprenderer.color.rec709","vprenderer.color.bt2020","calibration_archive.cinema"};
            Assert::IsTrue(Apply(sections, order));
            for (const char* color : {"vprenderer.color.rec709","vprenderer.color.bt2020"})
            {
                Assert::AreEqual(std::string("a.cube"), sections.at(color).at("calibration_lut_bt709"));
                Assert::AreEqual(std::string("none"), sections.at(color).at("calibration_lut_p3_d65"));
                const auto& extra = sections.at(std::string(color)+"_lut_cinema");
                Assert::AreEqual(std::string("b.cube"), extra.at("calibration_lut_bt709"));
                Assert::AreEqual(std::string("2.4"), extra.at("hdr_tone_map_target_gamma"));
                Assert::AreEqual(sections.at(color).at("target_primaries"), extra.at("target_primaries"));
                Assert::AreEqual(sections.at(color).at("output_gamma"), extra.at("output_gamma"));
                for (const auto& setting : extra) Assert::IsFalse(ColorOutputProfileMigration::IsSelector(setting.first));
                Assert::IsTrue(sections.count(std::string(color)+"_lut_duplicate") == 0);
            }
            Assert::AreEqual(std::string("F5"), sections.at("vprenderer.color.rec709").at("shortcut"));
            Assert::AreEqual(std::string("balanced"), sections.at("vprenderer.cinema").at("quality"));
            Assert::AreEqual(std::string("${width} > 2000"), sections.at("vprenderer.cinema").at("when"));
            Assert::AreEqual(std::string("b.cube"), sections.at("calibration_archive.cinema_2").at("calibration_lut_bt709"));
            Assert::AreEqual(std::string("retained"), sections.at("calibration_archive.cinema").at("prior"));
            for (const char* name : {"vprenderer.default","vprenderer.cinema","vprenderer.duplicate"})
                for (const auto& value : sections.at(name)) Assert::IsFalse(IsKey(value.first));
            const auto savedSections = sections;
            const auto savedOrder = order;
            Assert::IsFalse(Apply(sections, order));
            Assert::IsTrue(savedSections == sections && savedOrder == order);
        }

        TEST_METHOD(CalibrationMigrationUsesLiteralRootAndPreservesMixedColorOverrides)
        {
            using namespace CalibrationProfileMigration;
            Sections sections = {
                {"vprenderer.first", {{"calibration_lut_enabled","true"},{"calibration_lut_bt709","first.cube"}}},
                {"vprenderer", {{"calibration_lut_enabled","false"},{"calibration_lut_input_transfer","display"}}},
                {"vprenderer.color.default", {{"calibration_lut_enabled","true"},{"calibration_lut_bt709","color.cube"},{"hdr_tone_map_target_gamma","2.6"}}} };
            std::vector<std::string> order = {"vprenderer.first","vprenderer","vprenderer.color.default"};
            Assert::IsTrue(Apply(sections, order));
            Assert::AreEqual(std::string("color.cube"), sections.at("vprenderer.color.default").at("calibration_lut_bt709"));
            Assert::AreEqual(std::string("2.6"), sections.at("vprenderer.color.default").at("hdr_tone_map_target_gamma"));
            const auto& root = sections.at("vprenderer.color.default_lut_default");
            Assert::AreEqual(std::string("false"), root.at("calibration_lut_enabled"));
            Assert::AreEqual(std::string("none"), root.at("calibration_lut_bt709"));
            Assert::AreEqual(std::string("2.2"), root.at("hdr_tone_map_target_gamma"));
            Assert::AreEqual(std::string("first.cube"), sections.at("vprenderer.color.default_lut_first").at("calibration_lut_bt709"));
            Sections noColor = {{"vprenderer.default",{{"calibration_lut_enabled","false"}}}};
            std::vector<std::string> noColorOrder = {"vprenderer.default"};
            Assert::IsTrue(Apply(noColor, noColorOrder));
            Assert::IsTrue(noColor.at("vprenderer.color.default") == Defaults());
            Sections oldFormat = {{"display",{{"calibration_lut_bt709","old.cube"}}}};
            std::vector<std::string> oldOrder = {"display"};
            Assert::IsFalse(Apply(oldFormat, oldOrder));
            Assert::AreEqual(std::string("old.cube"), oldFormat.at("display").at("calibration_lut_bt709"));
        }

        TEST_METHOD(OldLutInputKeysRemainLoadableInTheirOriginalSections)
        {
            for (const std::string value : { "display", "bt1886", "srgb", "1.8", "2.0", "2.2", "2.4", "2.6", "2.8" })
            {
                Assert::IsFalse(RendererProfileConfig::ValidateTargetRendererSetting("calibration_lut_input_transfer", value));
                Assert::IsTrue(RendererProfileConfig::ValidateColorConfigSetting("calibration_lut_input_transfer", value));
                Assert::IsTrue(RendererProfileConfig::ValidateColorConfigSetting("calibration_lut_input_gamma", value));
            }
            Assert::IsFalse(RendererProfileConfig::ValidateTargetRendererSetting("calibration_lut_input_transfer", "auto"));
        }

		TEST_METHOD(CanonicalRendererAcceptsDocumentedPeakAndCalibrationLutValues)
		{
			char temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathA(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::string path = std::string(temporaryDirectory) +
				"VideoProcessor-vp0049-documented-renderer-values.cfg";
			{
				std::ofstream file(path, std::ios::out | std::ios::trunc);
				file << "[vpvr.display]\n"
					"peak_detection: high_quality\n"
					"calibration_lut_enabled: true\n"
					"calibration_lut_p3_d65: luts/projector-p3.cube\n";
			}

			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			RendererProfileConfig::Model model;
			std::string error;
			Assert::IsTrue(
				RendererProfileConfig::Read(config, model, error),
				std::wstring(error.begin(), error.end()).c_str());
			DeleteFileA(path.c_str());
		}

		TEST_METHOD(ConfigurationReferenceMatchesPublicFieldInventory)
		{
			auto readFile = [](const std::string& path)
			{
				std::ifstream file(path, std::ios::in | std::ios::binary);
				std::ostringstream contents;
				contents << file.rdbuf();
				std::string text = contents.str();
				text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
				return text;
			};
			auto sourceRoot = []()
			{
				std::string path = __FILE__;
				std::replace(path.begin(), path.end(), '/', '\\');
				const std::string marker =
					"\\src\\VideoProcessor-Test\\ConfigFileTests.cpp";
				const size_t markerPosition = path.rfind(marker);
				if (markerPosition != std::string::npos)
					return path.substr(0, markerPosition);

				char currentDirectory[MAX_PATH] = {};
				GetCurrentDirectoryA(ARRAYSIZE(currentDirectory), currentDirectory);
				path = currentDirectory;
				for (int parent = 0; parent < 8; ++parent)
				{
					if (GetFileAttributesA(
						(path + "\\CONFIGURATION.html").c_str()) !=
						INVALID_FILE_ATTRIBUTES)
						return path;
					const size_t separator = path.find_last_of("\\/");
					if (separator == std::string::npos)
						break;
					path.resize(separator);
				}
				return std::string();
			}();
			Assert::IsFalse(sourceRoot.empty(),
				L"Could not locate the VideoProcessor source root");

			const std::string inventoryText = readFile(
				sourceRoot + "\\docs\\configuration-public-fields.tsv");
			const std::string valueInventoryText = readFile(
				sourceRoot + "\\docs\\configuration-public-values.tsv");
			const std::string html = readFile(
				sourceRoot + "\\CONFIGURATION.html");
			Assert::IsFalse(inventoryText.empty());
			Assert::IsFalse(valueInventoryText.empty());
			Assert::IsFalse(html.empty());

			struct InventoryField
			{
				std::string token;
				std::string anchor;
				bool requiresAutoExplanation = false;
			};
			std::vector<InventoryField> inventory;
			std::set<std::string> inventoryTokens;
			std::set<std::string> inventoryAnchors;
			std::map<std::string, std::string> inventoryAnchorsByToken;
			std::istringstream inventoryStream(inventoryText);
			std::string line;
			while (std::getline(inventoryStream, line))
			{
				if (!line.empty() && line.back() == '\r')
					line.pop_back();
				if (line.empty() || line.front() == '#')
					continue;
				std::vector<std::string> columns;
				std::istringstream lineStream(line);
				std::string column;
				while (std::getline(lineStream, column, '\t'))
					columns.push_back(column);
				Assert::AreEqual(static_cast<size_t>(4), columns.size(),
					L"Every public-field inventory line needs four columns");
				Assert::IsTrue(inventoryTokens.insert(columns[0]).second,
					std::wstring(columns[0].begin(), columns[0].end()).c_str());
				inventoryAnchors.insert(columns[1]);
				inventoryAnchorsByToken.emplace(columns[0], columns[1]);
				inventory.push_back(
					{ columns[0], columns[1], columns[3] == "yes" });
			}
			Assert::IsTrue(inventory.size() > 50,
				L"The public inventory unexpectedly lost the core VP-0079 fields");

			struct InventoryValue
			{
				std::string field;
				std::string value;
			};
			std::vector<InventoryValue> valueInventory;
			std::set<std::string> valueTokens;
			std::istringstream valueInventoryStream(valueInventoryText);
			while (std::getline(valueInventoryStream, line))
			{
				if (!line.empty() && line.back() == '\r')
					line.pop_back();
				if (line.empty() || line.front() == '#')
					continue;
				const size_t separator = line.find('\t');
				Assert::IsTrue(separator != std::string::npos &&
					line.find('\t', separator + 1) == std::string::npos,
					L"Every public-value inventory line needs two columns");
				const std::string field = line.substr(0, separator);
				std::string value = line.substr(separator + 1);
				if (!value.empty() && value.back() == '\r')
					value.pop_back();
				Assert::IsTrue(inventoryTokens.find(field) != inventoryTokens.end(),
					std::wstring(field.begin(), field.end()).c_str());
				const std::string token = field + "\t" + value;
				Assert::IsTrue(valueTokens.insert(token).second,
					std::wstring(token.begin(), token.end()).c_str());
				valueInventory.push_back({ field, value });
			}
			Assert::IsTrue(valueInventory.size() > 50,
				L"The public-value inventory unexpectedly lost enum coverage");

			std::set<std::string> documentedTokens;
			size_t attribute = 0;
			while ((attribute = html.find("data-fields=\"", attribute)) !=
				std::string::npos)
			{
				attribute += strlen("data-fields=\"");
				const size_t end = html.find('"', attribute);
				Assert::IsTrue(end != std::string::npos);
				std::string values = html.substr(attribute, end - attribute);
				auto replaceAll = [&values](
					const std::string& from, const std::string& to)
				{
					size_t position = 0;
					while ((position = values.find(from, position)) !=
						std::string::npos)
					{
						values.replace(position, from.size(), to);
						position += to.size();
					}
				};
				replaceAll("&lt;", "<");
				replaceAll("&gt;", ">");
				replaceAll("&amp;", "&");
				std::istringstream valueStream(values);
				std::string value;
				while (valueStream >> value)
					Assert::IsTrue(documentedTokens.insert(value).second,
						std::wstring(value.begin(), value.end()).c_str());
				attribute = end + 1;
			}
			Assert::IsTrue(documentedTokens == inventoryTokens,
				L"CONFIGURATION.html data-fields differ from the public inventory");

			for (const std::string& anchor : inventoryAnchors)
			{
				const std::string marker = "id=\"" + anchor + "\"";
				const size_t first = html.find(marker);
				Assert::IsTrue(first != std::string::npos,
					std::wstring(anchor.begin(), anchor.end()).c_str());
				Assert::IsTrue(html.find(marker, first + marker.size()) ==
					std::string::npos,
					L"Configuration anchors must be unique");
			}
			for (const InventoryField& field : inventory)
			{
				if (!field.requiresAutoExplanation)
					continue;
				const size_t anchor = html.find(
					"id=\"" + field.anchor + "\"");
				const size_t articleEnd = html.find("</article>", anchor);
				Assert::IsTrue(anchor != std::string::npos &&
					articleEnd != std::string::npos &&
					html.substr(anchor, articleEnd - anchor).find(
						"AUTO behavior:") != std::string::npos,
					std::wstring(field.token.begin(), field.token.end()).c_str());
			}
			for (const InventoryValue& documentedValue : valueInventory)
			{
				const std::string& anchor =
					inventoryAnchorsByToken.at(documentedValue.field);
				const size_t article = html.find("id=\"" + anchor + "\"");
				const size_t articleEnd = html.find("</article>", article);
				const std::string expected = "<code>" + documentedValue.value +
					"</code>";
				const std::string diagnostic = documentedValue.field + "=" +
					documentedValue.value;
				Assert::IsTrue(article != std::string::npos &&
					articleEnd != std::string::npos &&
					html.substr(article, articleEnd - article).find(expected) !=
						std::string::npos,
					std::wstring(diagnostic.begin(), diagnostic.end()).c_str());
			}

			size_t link = 0;
			while ((link = html.find("href=\"#", link)) != std::string::npos)
			{
				link += strlen("href=\"#");
				const size_t end = html.find('"', link);
				Assert::IsTrue(end != std::string::npos);
				const std::string target = html.substr(link, end - link);
				Assert::IsTrue(
					html.find("id=\"" + target + "\"") != std::string::npos,
					std::wstring(target.begin(), target.end()).c_str());
				link = end + 1;
			}

			size_t example = 0;
			size_t exampleCount = 0;
			while ((example = html.find(
				"<pre data-ini-example=\"", example)) != std::string::npos)
			{
				const size_t contentStart = html.find('>', example);
				const size_t contentEnd = html.find("</pre>", contentStart);
				Assert::IsTrue(contentStart != std::string::npos &&
					contentEnd != std::string::npos);
				std::string configuration = html.substr(
					contentStart + 1, contentEnd - contentStart - 1);
				auto decode = [&configuration](
					const std::string& entity, const std::string& value)
				{
					size_t position = 0;
					while ((position = configuration.find(entity, position)) !=
						std::string::npos)
					{
						configuration.replace(position, entity.size(), value);
						position += value.size();
					}
				};
				decode("&lt;", "<");
				decode("&gt;", ">");
				decode("&amp;", "&");

				char temporaryDirectory[MAX_PATH] = {};
				Assert::IsTrue(GetTempPathA(
					ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
				const std::string path = std::string(temporaryDirectory) +
					"VideoProcessor-vp0049-html-example-" +
					std::to_string(exampleCount) + ".cfg";
				{
					std::ofstream file(path, std::ios::out | std::ios::trunc);
					file << configuration;
				}

				ConfigFile config;
				Assert::IsTrue(config.Load(path));
				std::string error;
				Assert::IsTrue(
					MainConfigSchema::Validate(config, error),
					std::wstring(error.begin(), error.end()).c_str());
				RendererProfileConfig::Model model;
				if (!RendererProfileConfig::Read(config, model, error))
				{
					Logger::WriteMessage((L"Configuration reference example " +
						std::to_wstring(exampleCount) + L" is invalid: " +
						std::wstring(error.begin(), error.end())).c_str());
					Assert::Fail(std::wstring(error.begin(), error.end()).c_str());
				}
				DeleteFileA(path.c_str());
				++exampleCount;
				example = contentEnd + strlen("</pre>");
			}
			Assert::IsTrue(exampleCount >= 1,
				L"No configuration example is marked for validation");

			for (const char* excluded :
				{ "[profile_groups", "[profiles.", "[event_actions]",
				  "[shaders]" })
				Assert::IsTrue(html.find(excluded) == std::string::npos,
					std::wstring(excluded, excluded + strlen(excluded)).c_str());
		}
	};
}
