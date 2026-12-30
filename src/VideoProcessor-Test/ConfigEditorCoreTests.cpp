#include "pch.h"

#include <ConfigEditorCore.h>
#include <ConfigFile.h>
#include <PresentationConfig.h>
#include <MainConfigSchema.h>
#include <ConfigurationIdentity.h>
#include <ConfigurationApplyPolicy.h>
#include <ConfigurationRpcProtocol.h>
#include <RendererResetPolicy.h>
#include "CppUnitTest.h"

#include <algorithm>
#include <fstream>
#include <iterator>

using namespace Microsoft::VisualStudio::CppUnitTestFramework;

namespace
{
	std::wstring MakeTemporaryConfigPath(const wchar_t* prefix)
	{
		wchar_t directory[MAX_PATH] = {};
		if (GetTempPathW(ARRAYSIZE(directory), directory) == 0)
			return {};
		wchar_t path[MAX_PATH] = {};
		if (GetTempFileNameW(directory, prefix, 0, path) == 0)
			return {};
		DeleteFileW(path);
		return path;
	}

	void WriteBytes(const std::wstring& path, const std::string& text)
	{
		std::ofstream output(path, std::ios::binary | std::ios::trunc);
		output.write(text.data(), static_cast<std::streamsize>(text.size()));
	}

	std::string ReadBytes(const std::wstring& path)
	{
		std::ifstream input(path, std::ios::binary);
		return std::string(std::istreambuf_iterator<char>(input),
			std::istreambuf_iterator<char>());
	}
}

namespace VideoProcessorTest
{
	TEST_CLASS(ConfigEditorCoreTests)
	{
	public:

        TEST_METHOD(FilmFiAdvancedEditsApplyWithoutRestartingTheRenderer)
        {
            using namespace ConfigurationApplyPolicy;
            for(const auto* key:MotionConfig::AdvancedKeys)
                Assert::IsTrue(ClassifyChange({"vprenderer.motion.Film",key},false)==Action::ApplyProfiles);
            Assert::IsTrue(ClassifyChanges({{"vprenderer.motion.Native","filmfi_analysis"},
                {"vprenderer.motion.Native","filmfi_ghost"}},false)==Action::ApplyProfiles);
            Assert::IsTrue(ClassifyChanges({{"vprenderer.motion.Native","filmfi_limit"},
                {"general","capture_device"}},false)==Action::RestartCapture);
            Assert::IsTrue(ClassifyChange({"vprenderer.motion.Native","filmfi_unknown"},false)==Action::RestartRenderer);
        }

        TEST_METHOD(DisplayRefreshPresentationRoundTripsAndValidatesWithoutChangingComments)
        {
            const std::wstring path = MakeTemporaryConfigPath(L"vpv");
            WriteBytes(path, "[general]\nrenderer: VP Renderer\n# keep display preferences\npresent_every_vsync: false\n"
                "[vprenderer.primary]\nquality: high\n");
            ConfigEditorCore::ConfigDocument document;
            std::wstring error;
            Assert::IsTrue(document.Load(path, error), error.c_str());
            document.SetKnown("general", "present_every_vsync", "true");
            const bool valid = ConfigEditorCore::ValidateCandidate(document, error);
            Assert::IsTrue(valid, error.c_str());
            ConfigEditorCore::SaveResult saved;
            Assert::IsTrue(ConfigEditorCore::SaveSafely(document, saved, error), error.c_str());
            ConfigEditorCore::ConfigDocument reloaded;
            Assert::IsTrue(reloaded.Load(path, error), error.c_str());
            Assert::AreEqual(std::string("true"), reloaded.Get("general", "present_every_vsync"));
            Assert::IsTrue(ReadBytes(path).find("# keep display preferences") != std::string::npos);
            reloaded.SetKnown("general", "present_every_vsync", "sometimes");
            Assert::IsFalse(ConfigEditorCore::ValidateCandidate(reloaded, error));
            using ConfigurationApplyPolicy::Action;
            Assert::AreEqual(static_cast<int>(Action::RestartRenderer),
                static_cast<int>(ConfigurationApplyPolicy::ClassifyChange({"general", "present_every_vsync"}, false)));
            Assert::AreEqual(static_cast<int>(Action::SaveOnly),
                static_cast<int>(ConfigurationApplyPolicy::ClassifyChange({"general", "present_every_vsync"}, true)));
            DeleteFileW(path.c_str());
        }

        TEST_METHOD(VpSchedulingFileOnlyBoundsAndRestart)
        {
            const auto path=MakeTemporaryConfigPath(L"vps");
            WriteBytes(path,"[general]\nrenderer: VP Renderer\n# scheduling test\n"
                "[vprenderer.primary]\nquality: high\n[queue.Normal]\nqueue_size: 8\ntarget_frames: 4\n");
            std::wstring error;
            ConfigEditorCore::ConfigDocument doc;
            Assert::IsTrue(doc.Load(path,error));
            using ConfigurationApplyPolicy::Action;
            for(const auto* key:{"vp_render_mmcss","vp_gpu_priority","vp_conversion_above_normal","vp_capture_mmcss"}) {
                Assert::AreEqual(int(Action::RestartRenderer),int(ConfigurationApplyPolicy::ClassifyChange({"general",key},false)));
                Assert::AreEqual(int(Action::SaveOnly),int(ConfigurationApplyPolicy::ClassifyChange({"general",key},true)));
                const bool flag=std::string(key)=="vp_conversion_above_normal" || std::string(key)=="vp_capture_mmcss";
                for(const auto* invalid:{"3","-1","/1","1.5","bad"}) {
                    doc.SetKnown("general",key,invalid);
                    const std::string why=std::string("Unexpectedly accepted ")+key+"="+invalid;
                    Assert::IsFalse(ConfigEditorCore::ValidateCandidate(doc,error),
                        std::wstring(why.begin(),why.end()).c_str());
                }
                doc.SetKnown("general",key,flag?"true":"2");
                Assert::IsTrue(ConfigEditorCore::ValidateCandidate(doc,error),error.c_str());
            }
            ConfigEditorCore::SaveResult saved;
            Assert::IsTrue(ConfigEditorCore::SaveSafely(doc,saved,error),error.c_str());
            Assert::IsTrue(ReadBytes(path).find("# scheduling test")!=std::string::npos);
            DeleteFileW(path.c_str());
        }

        TEST_METHOD(VpSchedulingReadsIndependentSettingsAndDefaultsOff)
        {
            ConfigFile cfg;
            auto s=PresentationConfig::ReadScheduling(cfg);
            Assert::IsTrue(!s.playback && !s.gpu && !s.capture && !s.conversion);
            const auto path=MakeTemporaryConfigPath(L"vps");
            const int n=WideCharToMultiByte(CP_ACP,0,path.c_str(),int(path.size()),nullptr,0,nullptr,nullptr);
            Assert::IsTrue(n>0);
            std::string file(n,'\0');
            WideCharToMultiByte(CP_ACP,0,path.c_str(),int(path.size()),&file[0],n,nullptr,nullptr);
            for(int level=0;level<=2;++level) {
                WriteBytes(path,std::string("[general]\nrenderer: VP Renderer\nvp_render_mmcss: ")+std::to_string(level)+
                    "\nvp_gpu_priority: "+std::to_string(2-level)+"\nvp_capture_mmcss: false\nvp_conversion_above_normal: true\n"
                    "[vprenderer.primary]\nquality: high\n[queue.Normal]\nqueue_size: 8\ntarget_frames: 4\n");
                Assert::IsTrue(cfg.Load(file,ConfigFile::ReadPolicy::Fresh));
                std::string error;
                Assert::IsTrue(MainConfigSchema::Validate(cfg,error));
                Assert::IsTrue(PresentationConfig::Validate(cfg,error));
                s=PresentationConfig::ReadScheduling(cfg);
                Assert::IsTrue(s.playback==level && s.gpu==2-level && !s.capture && s.conversion);
            }
            DeleteFileW(path.c_str());
        }

        TEST_METHOD(PresentationDepthIsIndependentValidatedAndRestartsOnlyVpRenderer)
        {
            const auto path=MakeTemporaryConfigPath(L"vpp");
            WriteBytes(path,"[general]\nrenderer: VP Renderer\n# presentation comment\n"
                "[vprenderer.primary]\nquality: high\n[queue.Normal]\nqueue_size: 32\ntarget_frames: 3\n");
            ConfigEditorCore::ConfigDocument document;
            std::wstring error;
            Assert::IsTrue(document.Load(path,error),error.c_str());
            for(int depth=1;depth<=8;++depth) {
                document.SetKnown("general","presentation_queue_depth",std::to_string(depth));
                Assert::IsTrue(ConfigEditorCore::ValidateCandidate(document,error),error.c_str());
            }
            for(const auto* invalid:{"0","9","-1","1.5","broken"}) {
                document.SetKnown("general","presentation_queue_depth",invalid);
                Assert::IsFalse(ConfigEditorCore::ValidateCandidate(document,error));
            }
            document.SetKnown("general","presentation_queue_depth","4");
            for(const auto* invalid:{"0","9","-1","1.5","broken"}) {
                document.SetKnown("queue.Normal","presentation_queue_depth",invalid);
                Assert::IsFalse(ConfigEditorCore::ValidateCandidate(document,error));
            }
            for(int depth=1;depth<=8;++depth) {
                document.SetKnown("queue.Normal","presentation_queue_depth",std::to_string(depth));
                Assert::IsTrue(ConfigEditorCore::ValidateCandidate(document,error),error.c_str());
            }
            for (const auto* invalid : {"-1","2001","240.5","auto","999999999999999"}) {
                document.SetKnown("queue.Normal","expected_delay_ms",invalid);
                Assert::IsFalse(ConfigEditorCore::ValidateCandidate(document,error));
            }
            for (const auto* valid : {"0","1","2000","225"}) {
                document.SetKnown("queue.Normal","expected_delay_ms",valid);
                Assert::IsTrue(ConfigEditorCore::ValidateCandidate(document,error),error.c_str());
            }
            document.SetKnown("general","optimize_startup_delay","invalid");
            Assert::IsFalse(ConfigEditorCore::ValidateCandidate(document,error));
            document.SetKnown("general","optimize_startup_delay","false");
            for (const char* key : {"optimize_startup_delay","correct_presentation_delay"}) {
                document.SetKnown("queue.Normal",key,"unknown");
                Assert::IsFalse(ConfigEditorCore::ValidateCandidate(document,error));
                document.SetKnown("queue.Normal",key,"true");
                using ConfigurationApplyPolicy::Action;
                Assert::AreEqual(int(Action::RestartRenderer),int(ConfigurationApplyPolicy::ClassifyChange({"queue.Normal",key},false)));
                Assert::AreEqual(int(Action::SaveOnly),int(ConfigurationApplyPolicy::ClassifyChange({"queue.Normal",key},true)));
            }
            document.SetKnown("output_display.Default","monitor","auto");
            document.SetKnown("output_display.Default","fullscreen_presentation","invalid");
            Assert::IsFalse(ConfigEditorCore::ValidateCandidate(document,error));
            document.SetKnown("output_display.Default","fullscreen_presentation","windows_managed");
            Assert::IsTrue(ConfigEditorCore::ValidateCandidate(document,error),error.c_str());
            ConfigEditorCore::SaveResult saved;
            Assert::IsTrue(ConfigEditorCore::SaveSafely(document,saved,error),error.c_str());
            ConfigEditorCore::ConfigDocument reopened;
            Assert::IsTrue(reopened.Load(path,error),error.c_str());
            Assert::AreEqual(std::string("4"),reopened.Get("general","presentation_queue_depth"));
            Assert::AreEqual(std::string("8"),reopened.Get("queue.Normal","presentation_queue_depth"));
            Assert::AreEqual(std::string("225"),reopened.Get("queue.Normal","expected_delay_ms"));
            Assert::AreEqual(std::string("3"),reopened.Get("queue.Normal","target_frames"));
            Assert::IsTrue(ReadBytes(path).find("# presentation comment")!=std::string::npos);
            using ConfigurationApplyPolicy::Action;
            Assert::AreEqual(std::string("false"),reopened.Get("general","optimize_startup_delay"));
            Assert::AreEqual(std::string("true"),reopened.Get("queue.Normal","optimize_startup_delay"));
            Assert::AreEqual(std::string("true"),reopened.Get("queue.Normal","correct_presentation_delay"));
            Assert::AreEqual(std::string("windows_managed"),reopened.Get("output_display.Default","fullscreen_presentation"));
            Assert::AreEqual(int(Action::RestartRenderer),int(ConfigurationApplyPolicy::ClassifyChange({"general","optimize_startup_delay"},false)));
            Assert::AreEqual(int(Action::SaveOnly),int(ConfigurationApplyPolicy::ClassifyChange({"general","optimize_startup_delay"},true)));
            Assert::AreEqual(int(Action::RestartRenderer),int(ConfigurationApplyPolicy::ClassifyChange({"general","presentation_queue_depth"},false)));
            Assert::AreEqual(int(Action::SaveOnly),int(ConfigurationApplyPolicy::ClassifyChange({"general","presentation_queue_depth"},true)));
            for(const char* section : {"queue","queue.Fast","profiles.queue.Normal"}) {
                Assert::AreEqual(int(Action::RestartRenderer),int(ConfigurationApplyPolicy::ClassifyChange({section,"presentation_queue_depth"},false)));
                Assert::AreEqual(int(Action::SaveOnly),int(ConfigurationApplyPolicy::ClassifyChange({section,"presentation_queue_depth"},true)));
                Assert::AreEqual(int(Action::RestartRenderer),int(ConfigurationApplyPolicy::ClassifyChange({section,"expected_delay_ms"},false)));
                Assert::AreEqual(int(Action::SaveOnly),int(ConfigurationApplyPolicy::ClassifyChange({section,"expected_delay_ms"},true)));
            }
            DeleteFileW(path.c_str());
        }
        TEST_METHOD(OutputDisplayProfilesRoundTripAndRejectInvalidAdvancedModes)
        {
            const std::wstring path = MakeTemporaryConfigPath(L"vpd");
            WriteBytes(path, "[output_display.Default]\nmode_policy: auto\n"
                "restore_previous_mode: true\nallowed_modes: 1920x1080p60\n"
                "[output_display.Film]\nmode_policy: advanced\n"
                "allowed_modes: 3840x2160p23.976,1920x1080p24\n");
            ConfigEditorCore::ConfigDocument document;
            std::wstring error;
            Assert::IsTrue(document.Load(path, error), error.c_str());
            Assert::IsTrue(ConfigEditorCore::ValidateCandidate(document, error), error.c_str());
            ConfigEditorCore::SaveResult saved;
            Assert::IsTrue(ConfigEditorCore::SaveSafely(document, saved, error), error.c_str());
            ConfigEditorCore::ConfigDocument reloaded;
            Assert::IsTrue(reloaded.Load(path, error), error.c_str());
            Assert::AreEqual(std::string("auto"), reloaded.Get("output_display.Default", "mode_policy"));
            Assert::AreEqual(std::string("1920x1080p60"), reloaded.Get("output_display.Default", "allowed_modes"));
            Assert::AreEqual(std::string("3840x2160p23.976,1920x1080p24"),
                reloaded.Get("output_display.Film", "allowed_modes"));
            reloaded.SetKnown("output_display.Film", "allowed_modes", "");
            Assert::IsFalse(ConfigEditorCore::ValidateCandidate(reloaded, error));
            reloaded.SetKnown("output_display.Film", "mode_policy", "auto");
            Assert::IsTrue(ConfigEditorCore::ValidateCandidate(reloaded, error), error.c_str());
            reloaded.SetKnown("output_display.Film", "allowed_modes",
                "1920x1080p59.94,1920x1080p60000/1001");
            Assert::IsFalse(ConfigEditorCore::ValidateCandidate(reloaded, error));
            DeleteFileW(path.c_str());
        }

        TEST_METHOD(ConfigurationApplyPolicyAppliesOutputDisplayEditsAndReordersLive)
        {
            using ConfigurationApplyPolicy::Action;
            using ConfigurationApplyPolicy::ClassifyChanges;
            Assert::AreEqual(static_cast<int>(Action::ApplyProfiles),
                static_cast<int>(ClassifyChanges({{"output_display.Film", "allowed_modes"}})));
            Assert::AreEqual(static_cast<int>(Action::ApplyProfiles),
                static_cast<int>(ClassifyChanges({{"output_display.Default", "mode_policy"}})));
            Assert::AreEqual(static_cast<int>(Action::ApplyProfiles),
                static_cast<int>(ClassifyChanges({{"output_display.Film", "profile_section_order"}})));
            Assert::AreEqual(static_cast<int>(Action::ReloadShortcuts),
                static_cast<int>(ClassifyChanges({{"output_display.Film", "shortcut"}})));
            Assert::AreEqual(std::string("output_display"),
                ConfigurationApplyPolicy::OrderedProfileGroup("output_display.Film"));
        }
        TEST_METHOD(SubstringRuleConfigRoundTripAndValidation)
        {
            const std::wstring path = MakeTemporaryConfigPath(L"vps");
            WriteBytes(path, "[vprenderer.Default]\nwhen: ${renderer} == \"VP Renderer\"\n");
            ConfigEditorCore::ConfigDocument document;
            std::wstring error;
            Assert::IsTrue(document.Load(path, error), error.c_str());
            const std::string rule = "${renderer} ~= \"VP Renderer\" && ${source_rate} <= 30";
            Assert::IsTrue(document.SetKnown("vprenderer.Default", "when", rule));
            Assert::IsTrue(ConfigEditorCore::ValidateCandidate(document, error), error.c_str());
            ConfigEditorCore::SaveResult saved;
            Assert::IsTrue(ConfigEditorCore::SaveSafely(document, saved, error), error.c_str());
            ConfigEditorCore::ConfigDocument reloaded;
            Assert::IsTrue(reloaded.Load(path, error), error.c_str());
            Assert::AreEqual(rule, reloaded.Get("vprenderer.Default", "when"));
            Assert::IsTrue(ConfigEditorCore::ValidateCandidate(reloaded, error), error.c_str());
            for (const auto& invalid : {"${renderer} ~= \"\"", "${source_rate} ~= \"30\""})
            {
                Assert::IsTrue(reloaded.SetKnown("vprenderer.Default", "when", invalid));
                Assert::IsFalse(ConfigEditorCore::ValidateCandidate(reloaded, error));
                Assert::IsFalse(error.empty());
            }
            DeleteFileW(path.c_str());
        }

		TEST_METHOD(ConfigurationRpcDiscoveryReplyRequiresCompleteIdentity)
		{
			using namespace ConfigurationRpcProtocol;
			const DiscoveryAdvertisement offered{
				"host-install-42", "LIVINGROOM", "v1.3.005-beta", 41686 };
			Frame reply;
			Assert::IsTrue(BuildDiscoveryReply(offered, reply));
			std::vector<uint8_t> bytes;
			Assert::IsTrue(Encode(reply, bytes));
			Frame decoded;
			Assert::IsTrue(Decode(bytes.data(), bytes.size(), decoded));
			DiscoveryAdvertisement parsed;
			Assert::IsTrue(ParseDiscoveryReply(decoded, parsed));
			Assert::AreEqual(offered.instanceId, parsed.instanceId);
			Assert::AreEqual(offered.computerName, parsed.computerName);
			Assert::AreEqual(offered.vpVersion, parsed.vpVersion);
			Assert::IsTrue(offered.rpcPort == parsed.rpcPort);
			decoded.payload.push_back(0);
			Assert::IsFalse(ParseDiscoveryReply(decoded, parsed));
			Assert::IsFalse(BuildDiscoveryReply(
				{ "", "LIVINGROOM", "v1.3.005-beta", 41686 }, reply));
		}

		TEST_METHOD(TargetStagesCandidateWithLogicalConfigPathBeforeSafeSave)
		{
			const std::wstring path = MakeTemporaryConfigPath(L"rpc");
			const std::wstring stagePath = path + L".stage";
			const std::string original =
				"# preserve this note\r\n[command_line]\r\nstartminimized: false\r\n";
			const std::string candidate =
				"# preserve this note\r\n[command_line]\r\nstartminimized: true\r\n";
			WriteBytes(path, original);
			WriteBytes(stagePath, candidate);
			const auto narrow = [](const std::wstring& wide)
			{
				const int length = WideCharToMultiByte(CP_ACP, 0,
					wide.c_str(), -1, nullptr, 0, nullptr, nullptr);
				std::string result(static_cast<size_t>(length), '\0');
				WideCharToMultiByte(CP_ACP, 0, wide.c_str(), -1,
					&result[0], length, nullptr, nullptr);
				result.pop_back();
				return result;
			};
			ConfigFile staged;
			Assert::IsTrue(staged.LoadStagedCandidate(narrow(stagePath),
				narrow(path)));
			Assert::AreEqual(narrow(path), staged.GetLoadedPath());
			Assert::AreEqual(original, ReadBytes(path));
			ConfigEditorCore::ConfigDocument document;
			std::wstring error;
			Assert::IsTrue(document.Load(path, error), error.c_str());
			document.ReplaceContents(candidate);
			Assert::AreEqual(original, document.loadedBytes);
			Assert::AreEqual(candidate, document.Serialize());
			ConfigEditorCore::SaveResult save;
			const bool saved = ConfigEditorCore::SaveSafely(document, save, error);
			if (!saved) Logger::WriteMessage(error.c_str());
			Assert::IsTrue(saved, error.c_str());
			Assert::AreEqual(candidate, ReadBytes(path));
			DeleteFileW(stagePath.c_str());
			DeleteFileW(path.c_str());
		}

		TEST_METHOD(ConfigurationRpcRejectsMalformedAndOversizedFrames)
		{
			using namespace ConfigurationRpcProtocol;
			Frame request;
			request.operation = static_cast<uint16_t>(Operation::ApplyConfig);
			Assert::IsTrue(WriteString(request.payload,
				"# exact bytes\r\n[general]\r\nrenderer: alpha\r\n"));
			std::vector<uint8_t> wire;
			Assert::IsTrue(Encode(request, wire));
			Frame decoded;
			Assert::IsTrue(Decode(wire.data(), wire.size(), decoded));
			Assert::IsTrue(request.operation == decoded.operation);
			size_t cursor = 0;
			std::string candidate;
			Assert::IsTrue(ReadString(decoded.payload, cursor, candidate));
			Assert::AreEqual(std::string(
				"# exact bytes\r\n[general]\r\nrenderer: alpha\r\n"), candidate);
			Assert::IsTrue(cursor == decoded.payload.size());
			Assert::IsFalse(Decode(wire.data(), wire.size() - 1, decoded));
			const uint16_t incompatibleVersion = Version + 1;
			wire[4] = static_cast<uint8_t>(incompatibleVersion >> 8);
			wire[5] = static_cast<uint8_t>(incompatibleVersion);
			Assert::IsFalse(Decode(wire.data(), wire.size(), decoded));
			wire[4] = static_cast<uint8_t>(Version >> 8);
			wire[5] = static_cast<uint8_t>(Version);
			wire[8] = 0xff;
			uint32_t payloadBytes = 0;
			Assert::IsFalse(DecodeHeader(wire.data(), wire.size(),
				decoded.operation, payloadBytes));
		}

		TEST_METHOD(RemoteDocumentLoadsExactBytesWithoutClientFileAccess)
		{
			const std::wstring targetPath =
				L"Z:\\target-only\\VideoProcessor.cfg";
			const std::string original =
				"# operator note\r\n[general]\r\nrenderer: alpha # keep comment\r\n"
				"[unknown.section]\r\ncustom: unchanged\r\n";
			ConfigEditorCore::ConfigDocument document;
			document.LoadBytes(targetPath, original);
			Assert::AreEqual(targetPath, document.path);
			Assert::AreEqual(original, document.Serialize());
			Assert::AreEqual(original, document.loadedBytes);
			Assert::IsTrue(document.existedAtLoad);
			Assert::IsTrue(document.remoteSource);
			Assert::IsTrue(document.SetKnown("general", "renderer", "madvr"));
			Assert::IsTrue(document.Serialize().find(
				"[unknown.section]\r\ncustom: unchanged") != std::string::npos);
			ConfigEditorCore::SaveResult result;
			std::wstring error;
			Assert::IsFalse(ConfigEditorCore::SaveSafely(document, result, error,
				true));
			Assert::IsTrue(error.find(L"RPC target") != std::wstring::npos);
		}

        TEST_METHOD(RendererAndEditorConfigurationIdentityAgreeAcrossTextFormatsAndEdits)
        {
            const std::wstring path = MakeTemporaryConfigPath(L"vpc");
            const int pathBytes = WideCharToMultiByte(CP_ACP, 0, path.c_str(),
                static_cast<int>(path.size()), nullptr, 0, nullptr, nullptr);
            Assert::IsTrue(pathBytes > 0);
            std::string parserPath(static_cast<size_t>(pathBytes), '\0');
            Assert::AreEqual(pathBytes, WideCharToMultiByte(CP_ACP, 0, path.c_str(),
                static_cast<int>(path.size()), &parserPath[0], pathBytes, nullptr, nullptr));
            uint64_t identitiesByBom[2] = {};
            for (const bool withBom : { false, true })
                for (const char* newline : { "\n", "\r\n" })
                    for (const bool terminalNewline : { false, true })
                    {
                        const std::string original = (withBom ? "\xEF\xBB\xBF" : "") +
                            std::string("# calibration identity") + newline +
                            "[vprenderer.color.Default]" + newline +
                            "hdr_tone_map_target_gamma: 2.2" +
                            (terminalNewline ? newline : "");
                        WriteBytes(path, original);
                        ConfigFile parsed;
                        Assert::IsTrue(parsed.Load(parserPath));
                        std::string gamma;
                        Assert::IsTrue(parsed.TryGetString("vprenderer.color.Default",
                            "hdr_tone_map_target_gamma", gamma));
                        Assert::AreEqual(std::string("2.2"), gamma);
                        ConfigEditorCore::ConfigDocument document;
                        std::wstring error;
                        Assert::IsTrue(document.Load(path, error), error.c_str());
                        Assert::AreEqual(original, document.Serialize());
                        const uint64_t identity = parsed.GetContentIdentity();
                        Assert::IsTrue(identity == ConfigurationIdentity::FromText(document.Serialize()),
                            L"Running parser and editor must identify the same loaded document");
                        uint64_t& baseline = identitiesByBom[withBom ? 1 : 0];
                        if (baseline == 0) baseline = identity;
                        Assert::IsTrue(identity == baseline,
                            L"Line-ending style and the final newline must not change identity");

                        ConfigEditorCore::ConfigDocument commentEdit = document;
                        commentEdit.lines.front() += " changed";
                        WriteBytes(path, commentEdit.Serialize());
                        Assert::IsTrue(parsed.Load(parserPath));
                        Assert::IsTrue(parsed.GetContentIdentity() != identity,
                            L"A comment edit must invalidate the conservative live identity");
                        Assert::IsTrue(parsed.GetContentIdentity() ==
                            ConfigurationIdentity::FromText(commentEdit.Serialize()));

                        Assert::IsTrue(document.SetKnown("vprenderer.color.Default",
                            "hdr_tone_map_target_gamma", "2.4"));
                        WriteBytes(path, document.Serialize());
                        Assert::IsTrue(parsed.Load(parserPath));
                        Assert::IsTrue(parsed.GetContentIdentity() != identity,
                            L"A changed setting must invalidate live configuration evidence");
                        Assert::IsTrue(parsed.GetContentIdentity() ==
                            ConfigurationIdentity::FromText(document.Serialize()));
                    }
            DeleteFileW(path.c_str());
        }

        TEST_METHOD(CalibrationProfileMigrationPreservesRawArchivesAndBacksUpOriginalOnSave)
        {
            const std::wstring path = MakeTemporaryConfigPath(L"vpc");
            const std::string original =
                "# user preamble\r\n[vprenderer.Default]\r\nquality: high # processing stays\r\n"
                "calibration_lut_enabled: true # measured calibration\r\n"
                "calibration_lut_bt709: old.cube # keep this file\r\n"
                "calibration_lut_input_transfer: display # original transfer declaration\r\n"
                "[vprenderer.Cinema]\r\ncalibration_lut_bt709: cinema.cube\r\n"
                "calibration_lut_input_transfer: 2.4\r\nwhen: ${width} > 2000\r\n"
                "[vprenderer.color.Rec709]\r\ntarget_primaries: rec709\r\nshortcut: F5\r\n";
            WriteBytes(path, original);
            ConfigEditorCore::ConfigDocument document;
            std::wstring error;
            Assert::IsTrue(document.Load(path, error), error.c_str());
            Assert::IsTrue(document.MigrateCalibrationProfiles());
            Assert::IsTrue(document.requiresMigrationBackup);
            Assert::AreEqual(original, ReadBytes(path));
            Assert::AreEqual(std::string("high"), document.Get("vprenderer.Default", "quality"));
            Assert::IsTrue(document.Get("vprenderer.Default", "calibration_lut_bt709").empty());
            Assert::AreEqual(std::string("old.cube"), document.Get("vprenderer.color.Rec709", "calibration_lut_bt709"));
            Assert::AreEqual(std::string("none"), document.Get("vprenderer.color.Rec709", "calibration_lut_bt2020"));
            Assert::AreEqual(std::string("F5"), document.Get("vprenderer.color.Rec709", "shortcut"));
            Assert::AreEqual(std::string("cinema.cube"), document.Get("vprenderer.color.rec709_lut_cinema", "calibration_lut_bt709"));
            Assert::IsTrue(document.Get("vprenderer.color.rec709_lut_cinema", "when").empty());
            Assert::IsTrue(document.Serialize().find("calibration_lut_bt709: old.cube # keep this file") != std::string::npos);
            Assert::AreEqual(std::string("true"), document.Get("calibration_archive.default", "calibration_lut_enabled"));
            Assert::AreEqual(std::string("display"), document.Get("calibration_archive.default", "calibration_lut_input_transfer"));
            Assert::AreEqual(std::string("2.2"), document.Get("vprenderer.color.Rec709", "hdr_tone_map_target_gamma"));
            Assert::AreEqual(std::string("2.4"), document.Get("vprenderer.color.rec709_lut_cinema", "hdr_tone_map_target_gamma"));
            Assert::AreEqual(std::string("${width} > 2000"), document.Get("calibration_archive.cinema", "when"));
            Assert::IsTrue(ConfigEditorCore::ValidateCandidate(document, error), error.c_str());
            ConfigEditorCore::SaveResult result;
            Assert::IsTrue(ConfigEditorCore::SaveSafely(document, result, error), error.c_str());
            Assert::IsFalse(result.backupPath.empty());
            Assert::AreEqual(original, ReadBytes(result.backupPath));
            ConfigEditorCore::ConfigDocument reloaded;
            Assert::IsTrue(reloaded.Load(path, error), error.c_str());
            Assert::IsFalse(reloaded.MigrateCalibrationProfiles());
            Assert::IsTrue(ConfigEditorCore::ValidateCandidate(reloaded, error), error.c_str());
            Assert::AreEqual(document.Serialize(), reloaded.Serialize());
            DeleteFileW(result.backupPath.c_str());
            DeleteFileW(path.c_str());
        }

        TEST_METHOD(CalibrationAliasesLoadWithoutRewritingTheDocument)
        {
            const std::wstring path = MakeTemporaryConfigPath(L"vpc");
            const std::string original =
                "[vprenderer.Default]\r\ncalibration_lut_input_transfer: display # old input\r\n"
                "[vprenderer.Other]\r\ncalibration_lut_input_transfer: 2.4\r\nhdr_tone_map_target_gamma: 2.6\r\n"
                "[vprenderer.color.Default]\r\nsdr_target_primaries: BT2020\r\ncalibration_lut_input_gamma: 2.8\r\n"
                "[vprenderer.color.Other]\r\nsdr_target_primaries: REC709\r\ntarget_primaries: P3_D65\r\n";
            WriteBytes(path, original);
            ConfigEditorCore::ConfigDocument document;
            std::wstring error;
            Assert::IsTrue(document.Load(path, error), error.c_str());
            Assert::AreEqual(std::string("2.2"), document.Get("vprenderer.Default", "hdr_tone_map_target_gamma"));
            Assert::AreEqual(std::string("2.6"), document.Get("vprenderer.Other", "hdr_tone_map_target_gamma"));
            Assert::AreEqual(std::string("BT2020"), document.Get("vprenderer.color.Default", "target_primaries"));
            Assert::AreEqual(std::string("P3_D65"), document.Get("vprenderer.color.Other", "target_primaries"));
            Assert::IsTrue(document.Get("vprenderer.color.Default", "hdr_tone_map_target_gamma").empty(),
                L"Old Color input must not become a hidden HDR setting");
            Assert::AreEqual(original, document.Serialize());
            Assert::AreEqual(original, ReadBytes(path));
            Assert::IsTrue(ConfigEditorCore::ValidateCandidate(document, error), error.c_str());
            DeleteFileW(path.c_str());
        }

        TEST_METHOD(CalibrationAliasEditsPreserveCommentsAndResetCannotRestoreOldOverrides)
        {
            const std::wstring path = MakeTemporaryConfigPath(L"vpc");
            WriteBytes(path,
                "[vprenderer.Default]\r\n  CALIBRATION_LUT_INPUT_TRANSFER = display # calibration\r\n"
                "[vprenderer.color.Default]\r\n  sdr_target_primaries: rec709 # gamut\r\n"
                "[vprenderer.color.Other]\r\nsdr_target_primaries: rec709\r\ntarget_primaries: bt2020\r\n");
            ConfigEditorCore::ConfigDocument document;
            std::wstring error;
            Assert::IsTrue(document.Load(path, error), error.c_str());
            Assert::IsTrue(document.SetKnown("vprenderer.Default", "hdr_tone_map_target_gamma", "2.4"));
            Assert::IsTrue(document.SetKnown("vprenderer.color.Default", "target_primaries", "p3_d65"));
            Assert::IsTrue(document.Serialize().find("  hdr_tone_map_target_gamma = 2.4 # calibration") != std::string::npos);
            Assert::IsTrue(document.Serialize().find("  target_primaries: p3_d65 # gamut") != std::string::npos);
            Assert::IsTrue(document.Get("vprenderer.Default", "calibration_lut_input_transfer").empty());
            Assert::IsTrue(document.RemoveKnown("vprenderer.color.Other", "target_primaries"));
            Assert::IsTrue(document.Get("vprenderer.color.Other", "target_primaries").empty());
            Assert::IsTrue(document.Get("vprenderer.color.Other", "sdr_target_primaries").empty());
            Assert::IsTrue(ConfigEditorCore::ValidateCandidate(document, error), error.c_str());
            DeleteFileW(path.c_str());
        }

		TEST_METHOD(MissingConfigurationLoadsAsCreatableDocumentAndSavesAtomically)
		{
			const std::wstring path = MakeTemporaryConfigPath(L"vpc");
			ConfigEditorCore::ConfigDocument document;
			std::wstring error;
			Assert::IsTrue(document.Load(path, error), error.c_str());
			Assert::IsFalse(document.existedAtLoad);
			Assert::IsTrue(document.AddSection("vprenderer"));
			Assert::IsTrue(document.AddSection("general"));
			Assert::IsTrue(document.SetKnown(
				"general", "renderer", "VP Renderer"));

			ConfigEditorCore::SaveResult result;
			const bool saved = ConfigEditorCore::SaveSafely(document, result, error);
			const std::wstring saveMessage =
				L"A valid missing configuration must be created: " + error;
			Assert::IsTrue(saved, saveMessage.c_str());
			Assert::IsTrue(result.backupPath.empty(),
				L"The first save must not report a backup for a file that did not exist.");
			Assert::IsTrue(document.existedAtLoad,
				L"A successful first save must transition the document to existing.");
			Assert::IsTrue(ReadBytes(path).find(
				"renderer: VP Renderer") != std::string::npos);
			DeleteFileW(path.c_str());
		}

		TEST_METHOD(MissingConfigurationCreationRefusesExternalCollision)
		{
			const std::wstring path = MakeTemporaryConfigPath(L"vpc");
			ConfigEditorCore::ConfigDocument document;
			std::wstring error;
			Assert::IsTrue(document.Load(path, error), error.c_str());
			WriteBytes(path, "[general]\r\nrenderer: External\r\n");
			ConfigEditorCore::SaveResult result;
			Assert::IsFalse(ConfigEditorCore::SaveSafely(
				document, result, error));
			Assert::IsTrue(error.find(L"created outside") != std::wstring::npos);
			Assert::AreEqual(std::string("[general]\r\nrenderer: External\r\n"),
				ReadBytes(path));
			DeleteFileW(path.c_str());
		}

		TEST_METHOD(EmptyConfigurationAcceptsDiscoveredStartupDefaults)
		{
			const std::wstring path = MakeTemporaryConfigPath(L"vpc");
			WriteBytes(path, "");
			ConfigEditorCore::ConfigDocument document;
			std::wstring error;
			Assert::IsTrue(document.Load(path, error), error.c_str());
			Assert::IsTrue(document.existedAtLoad);
			Assert::IsTrue(document.loadedBytes.empty());
			Assert::IsTrue(document.AddSection("vprenderer"));
			Assert::IsTrue(document.AddSection("general"));
			Assert::IsTrue(document.SetKnown(
				"general", "capture_device", "DeckLink Test Device"));
			Assert::IsTrue(document.SetKnown(
				"general", "renderer", "VP Renderer"));

			ConfigEditorCore::SaveResult result;
			Assert::IsTrue(ConfigEditorCore::SaveSafely(
				document, result, error), error.c_str());
			Assert::IsTrue(result.backupPath.empty(),
				L"Saving an existing configuration must not create a backup.");
			const std::string saved = ReadBytes(path);
			Assert::IsTrue(saved.find("capture_device: DeckLink Test Device") !=
				std::string::npos);
			Assert::IsTrue(saved.find("renderer: VP Renderer") !=
				std::string::npos);
			DeleteFileW(path.c_str());
		}

		TEST_METHOD(EmptyShortcutAssignmentsAreHandledAsUnset)
		{
			const std::wstring path = MakeTemporaryConfigPath(L"vpc");
			WriteBytes(path,
				"[shortcuts]\r\nrender.1: Shift+A\r\n"
				"video_conversion_off: \r\n"
				"video_conversion_p010:\r\n"
				"capture_1: \r\n");
			ConfigEditorCore::ConfigDocument document;
			std::wstring error;
			Assert::IsTrue(document.Load(path, error), error.c_str());
			const bool valid = ConfigEditorCore::ValidateCandidate(document, error);
			if (!valid) Logger::WriteMessage(error.c_str());
			Assert::IsTrue(valid);
			const std::string disabled =
				document.Get("shortcuts", "video_conversion_off");
			if (!disabled.empty())
			{
				const std::wstring detail = L"Unexpected disabled shortcut length: " +
					std::to_wstring(disabled.size());
				Assert::Fail(detail.c_str());
			}
			DeleteFileW(path.c_str());
		}

		TEST_METHOD(ConfigurationApplyPolicyClassifiesEveryDocumentedRestartCategory)
		{
			using ConfigurationApplyPolicy::Action;
			const char* restartSections[] = {
				// Startup, hardware, input processing, and general behavior.
				"command_line", "general", "renderer_alias", "decklink",
				"p010_conversion", "ppm_correction",
				"display_refresh_rate_override",
				// LLDV metadata and policy.
				"lldv", "lldv.cinema",
				// Shader definitions, rules, and legacy shader sections.
				"shader", "shader.nls.standard", "shaders", "shaders.legacy",
				// Renderer and legacy profile roots.
				"profiles", "profiles.viewport.scope",
				"viewport", "viewport.scope",
				// Action and state edits are classified separately below.
			};
			for (const char* section : restartSections)
			{
				const Action actual = ConfigurationApplyPolicy::ClassifySection(section);
				if (actual != Action::RestartRenderer) Logger::WriteMessage(section);
				Assert::AreEqual(static_cast<int>(Action::RestartRenderer),
					static_cast<int>(actual));
			}
			for (const char* section : { "actions.audio_delay_film", "event_actions.legacy", "state.lamp", "state.lamp.low", "profile_persistence" })
				Assert::AreEqual(static_cast<int>(Action::ApplyState),
					static_cast<int>(ConfigurationApplyPolicy::ClassifySection(section)));
			Assert::AreEqual(static_cast<int>(Action::ApplyState),
				static_cast<int>(ConfigurationApplyPolicy::ClassifyChange({ "general", "persist_profile_selection" })));
			Assert::AreEqual(static_cast<int>(Action::ApplyProfiles),
				static_cast<int>(ConfigurationApplyPolicy::ClassifySection("vprenderer")));
			Assert::AreEqual(static_cast<int>(Action::ApplyProfiles),
				static_cast<int>(ConfigurationApplyPolicy::ClassifySection("vprenderer.rec709")));
			Assert::AreEqual(static_cast<int>(Action::ApplyProfiles),
				static_cast<int>(ConfigurationApplyPolicy::ClassifySection("vprenderer.viewport")));
			Assert::AreEqual(static_cast<int>(Action::ApplyProfiles),
				static_cast<int>(ConfigurationApplyPolicy::ClassifySection("vprenderer.viewport.scope")));
			Assert::AreEqual(static_cast<int>(Action::ApplyProfiles),
				static_cast<int>(ConfigurationApplyPolicy::ClassifySection("vprenderer.scaling.film")));
		}

		TEST_METHOD(ConfigurationApplyPolicyClassifiesNoOpAndSaveOnlyContent)
		{
			using ConfigurationApplyPolicy::Action;
			Assert::AreEqual(static_cast<int>(Action::SaveOnly),
				static_cast<int>(ConfigurationApplyPolicy::ClassifySections({})));
			Assert::AreEqual(static_cast<int>(Action::SaveOnly),
				static_cast<int>(ConfigurationApplyPolicy::ClassifyChanges({})));
			const char* saveOnlySections[] = {
				"logging", "unrecognized", "unrecognized.extension"
			};
			for (const char* section : saveOnlySections)
			{
				const Action actual = ConfigurationApplyPolicy::ClassifySection(section);
				if (actual != Action::SaveOnly) Logger::WriteMessage(section);
				Assert::AreEqual(static_cast<int>(Action::SaveOnly),
					static_cast<int>(actual));
			}
			// Section names are case-insensitive in the configuration parser.
			Assert::AreEqual(static_cast<int>(Action::SaveOnly),
				static_cast<int>(ConfigurationApplyPolicy::ClassifySection("LOGGING")));
			Assert::AreEqual(static_cast<int>(Action::RestartRenderer),
				static_cast<int>(ConfigurationApplyPolicy::ClassifySection("GENERAL")));
		}

		TEST_METHOD(ConfigurationApplyPolicyGroupsOnlyOrderedProfiles)
		{
			using ConfigurationApplyPolicy::OrderedProfileGroup;
			Assert::AreEqual(std::string("vprenderer.viewport"),
				OrderedProfileGroup("vprenderer.viewport.viewport_16x9"));
			Assert::AreEqual(std::string("vprenderer.zoom"),
				OrderedProfileGroup("vprenderer.zoom.close"));
			Assert::AreEqual(std::string("shader.nls"),
				OrderedProfileGroup("shader.nls.film"));
			Assert::AreEqual(std::string("queue"),
				OrderedProfileGroup("queue.low_latency"));
			Assert::AreEqual(std::string(), OrderedProfileGroup("general"));
			Assert::AreEqual(std::string(), OrderedProfileGroup("vprenderer.input_processing"));
		}

		TEST_METHOD(ConfigurationApplyPolicyClassifiesShortcutOnlyChangesForLiveReload)
		{
			using ConfigurationApplyPolicy::Action;
			using ConfigurationApplyPolicy::Change;

			Assert::AreEqual(static_cast<int>(Action::ReloadShortcuts),
				static_cast<int>(ConfigurationApplyPolicy::ClassifySection("shortcuts")));
			Assert::AreEqual(static_cast<int>(Action::ReloadShortcuts),
				static_cast<int>(ConfigurationApplyPolicy::ClassifySection("SHORTCUTS")));
			Assert::AreEqual(std::string("Apply shortcuts live"), std::string(
				ConfigurationApplyPolicy::ActionLabel(Action::ReloadShortcuts)));

			const Change profileShortcuts[] = {
				{ "queue.low_latency", "shortcut" },
				{ "lldv.cinema", "SHORTCUT" },
				{ "vprenderer.rec709", "shortcut" },
				{ "vprenderer.viewport.scope", "shortcut" },
				{ "shader.nls.standard", "shortcut" },
				{ "shaders.legacy", "shortcut" },
				{ "profiles.queue.low_latency", "shortcut" },
				{ "profiles.lldv.cinema", "shortcut" },
				{ "profiles.renderer.madvr", "shortcut" },
				{ "profiles.viewport.scope", "shortcut" },
				{ "profiles.shader.nls", "shortcut" }
			};
			for (const Change& change : profileShortcuts)
			{
				Assert::IsTrue(ConfigurationApplyPolicy::IsShortcutAffectingChange(change));
				Assert::AreEqual(static_cast<int>(Action::ReloadShortcuts),
					static_cast<int>(ConfigurationApplyPolicy::ClassifyChange(change)));
			}

			// A non-shortcut value in the same profile retains the profile's normal
			// effect, and unknown content never becomes live merely by using this key.
			Assert::AreEqual(static_cast<int>(Action::ApplyProfiles),
				static_cast<int>(ConfigurationApplyPolicy::ClassifyChange(
					{ "vprenderer.rec709", "quality" })));
			Assert::AreEqual(static_cast<int>(Action::ApplyProfiles),
				static_cast<int>(ConfigurationApplyPolicy::ClassifyChange(
					{ "vprenderer.viewport.scope", "crop_narrower_content_aspect_limit" })));
			Assert::AreEqual(static_cast<int>(Action::ApplyProfiles),
				static_cast<int>(ConfigurationApplyPolicy::ClassifyChange(
					{ "vprenderer.scaling.film", "upscaler" })));
			Assert::AreEqual(static_cast<int>(Action::SaveOnly),
				static_cast<int>(ConfigurationApplyPolicy::ClassifyChange(
					{ "manual.extension", "shortcut" })));

			Assert::AreEqual(static_cast<int>(Action::ReloadShortcuts),
				static_cast<int>(ConfigurationApplyPolicy::ClassifyChanges(
					{ { "logging", "level" }, { "SHORTCUTS", "renderer_restart" } })));
			Assert::AreEqual(static_cast<int>(Action::ResetQueues),
				static_cast<int>(ConfigurationApplyPolicy::ClassifyChanges(
					{ { "queue", "queue_size" }, { "shortcuts", "renderer_restart" } })));
		}

		TEST_METHOD(ConfigurationApplyPolicyAppliesSdrGammaAdjustmentLive)
		{
			using ConfigurationApplyPolicy::Action;
			using ConfigurationApplyPolicy::Change;
			const Change change = { "vprenderer.rec709", "sdr_adjust_gamma" };
			Assert::IsFalse(ConfigurationApplyPolicy::IsOutputExperimentChange(change));
			Assert::AreEqual(static_cast<int>(Action::ApplyProfiles),
				static_cast<int>(ConfigurationApplyPolicy::ClassifyChange(change)));
			Assert::AreEqual(static_cast<int>(Action::RestartCapture),
				static_cast<int>(ConfigurationApplyPolicy::ClassifyChange(
					{ "vprenderer.output.default", "output_range" })));
		}

		TEST_METHOD(ConfigurationApplyPolicyKeepsStartupPresentationDefaultsForNextStart)
		{
			using ConfigurationApplyPolicy::Action;
			using ConfigurationApplyPolicy::Change;
			const Change startupDefaults[] = {
				{ "general", "noui" },
				{ "GENERAL", "NO_UI" },
				{ "general", "fullscreen" },
				{ "General", "WindowedFullscreenMode" },
				{ "GENERAL", "WINDOWED_FULLSCREEN_MODE" }
			};
			for (const Change& change : startupDefaults)
			{
				Assert::IsTrue(
					ConfigurationApplyPolicy::IsStartupPresentationDefaultChange(change));
				Assert::AreEqual(static_cast<int>(Action::SaveOnly),
					static_cast<int>(ConfigurationApplyPolicy::ClassifyChange(change)));
			}

			// Section-only callers remain conservative, and live-applicable General
			// values still require a coherent renderer restart.
			Assert::AreEqual(static_cast<int>(Action::RestartRenderer),
				static_cast<int>(ConfigurationApplyPolicy::ClassifySection("general")));
			Assert::AreEqual(static_cast<int>(Action::RestartRenderer),
				static_cast<int>(ConfigurationApplyPolicy::ClassifyChange(
					{ "general", "renderer" })));
			Assert::AreEqual(static_cast<int>(Action::RestartCapture),
				static_cast<int>(ConfigurationApplyPolicy::ClassifyChange(
					{ "general", "capture_device" })));
			Assert::AreEqual(static_cast<int>(Action::RestartCapture),
				static_cast<int>(ConfigurationApplyPolicy::ClassifyChange(
					{ "command_line", "capture_input" })));
			Assert::AreEqual(static_cast<int>(Action::RestartRenderer),
				static_cast<int>(ConfigurationApplyPolicy::ClassifyChange(
					{ "general", "fullscreen_monitor_name" })));
			Assert::IsTrue(
				ConfigurationApplyPolicy::IsFullscreenMonitorSelectionChange(
					{ "GENERAL", "FULLSCREEN_MONITOR_NAME" }));
			Assert::IsTrue(
				ConfigurationApplyPolicy::IsFullscreenMonitorSelectionChange(
					{ "command_line", "fullscreen_monitor_name" }));
			Assert::IsFalse(
				ConfigurationApplyPolicy::IsFullscreenMonitorSelectionChange(
					{ "general", "fullscreen" }));
			Assert::AreEqual(static_cast<int>(Action::RestartRenderer),
				static_cast<int>(ConfigurationApplyPolicy::ClassifyChange(
					{ "general", "fullscreen_monitor_session_mode" })));

			// The General input-processing values are shared defaults. Applying
			// one restarts the active renderer, which then resolves its explicit
			// override or inherits this default during reconstruction.
			for (const char* inputKey : { "video_conversion",
				"container_colorspace", "hdr_colorspace", "hdr_luminance" })
			{
				Assert::AreEqual(static_cast<int>(Action::RestartRenderer),
					static_cast<int>(ConfigurationApplyPolicy::ClassifyChange(
						{ "general", inputKey })));
			}

			// Startup-only settings participate normally in strongest-action
			// precedence without causing an action by themselves.
			Assert::AreEqual(static_cast<int>(Action::SaveOnly),
				static_cast<int>(ConfigurationApplyPolicy::ClassifyChanges(
					{ { "logging", "level" }, { "general", "no_ui" } })));
			Assert::AreEqual(static_cast<int>(Action::ReloadShortcuts),
				static_cast<int>(ConfigurationApplyPolicy::ClassifyChanges(
					{ { "general", "fullscreen" },
						{ "shortcuts", "fullscreen_toggle" } })));
			Assert::AreEqual(static_cast<int>(Action::ResetQueues),
				static_cast<int>(ConfigurationApplyPolicy::ClassifyChanges(
					{ { "general", "windowed_fullscreen_mode" },
						{ "queue", "queue_size" } })));
			Assert::AreEqual(static_cast<int>(Action::RestartRenderer),
				static_cast<int>(ConfigurationApplyPolicy::ClassifyChanges(
					{ { "general", "noui" }, { "general", "renderer" } })));

			Assert::AreEqual(static_cast<int>(Action::SaveOnly),
				static_cast<int>(ConfigurationApplyPolicy::ClassifyChanges(
					{ { "general", "fullscreen" },
						{ "directshow", "frame_offset" } }, false)));
			Assert::AreEqual(static_cast<int>(Action::RestartRenderer),
				static_cast<int>(ConfigurationApplyPolicy::ClassifyChanges(
					{ { "general", "fullscreen" },
						{ "directshow", "frame_offset" } }, true)));
		}

		TEST_METHOD(ConfigurationApplyPolicyClassifiesQueueOnlyChangesAsReset)
		{
			using ConfigurationApplyPolicy::Action;
			const char* queueSections[] = {
				"queue", "queue.low_latency", "queue_recovery",
				"profiles.queue", "profiles.queue.low_latency"
			};
			for (const char* section : queueSections)
			{
				const Action actual = ConfigurationApplyPolicy::ClassifySection(section);
				if (actual != Action::ResetQueues) Logger::WriteMessage(section);
				Assert::AreEqual(static_cast<int>(Action::ResetQueues),
					static_cast<int>(actual));
			}
			Assert::AreEqual(static_cast<int>(Action::ResetQueues),
				static_cast<int>(ConfigurationApplyPolicy::ClassifySections(
					{ "logging", "queue.low_latency", "shortcuts" })));
			Assert::AreEqual(static_cast<int>(Action::ResetQueues),
				static_cast<int>(ConfigurationApplyPolicy::ClassifySection(
					"PROFILES.QUEUE.CINEMA")));
		}

		TEST_METHOD(ConfigurationApplyPolicyQueueActionUsesBackendOwnedResetScope)
		{
			using ConfigurationApplyPolicy::Action;
			using ConfigurationApplyPolicy::Change;
			const std::vector<Change> queuePolicy = {
				{ "queue.low_latency", "queue_size" },
				{ "queue.low_latency", "target_frames" }
			};
			Assert::AreEqual(static_cast<int>(Action::ResetQueues),
				static_cast<int>(ConfigurationApplyPolicy::ClassifyChanges(
					queuePolicy, false)));
			Assert::AreEqual(static_cast<int>(Action::ResetQueues),
				static_cast<int>(ConfigurationApplyPolicy::ClassifyChanges(
					queuePolicy, true)));

			// The action never reconstructs the renderer. Alpha flushes its owned
			// live queue, while DirectShow/madVR serializes the reset across its
			// downstream graph queues.
			Assert::IsFalse(QueuePolicyApplyRequiresGraphReset(false));
			Assert::IsTrue(QueuePolicyApplyRequiresGraphReset(true));
		}

        TEST_METHOD(ConversionInputChangesRebuildTheFormatterForEitherBackend)
        {
            using namespace ConfigurationApplyPolicy;
            // Change carries only the key: enabling, disabling, adding and
            // removing an override all take this same restart path.
            for (bool directShow : {false, true})
            {
                for (const char* section : {"vprenderer.input_processing", "vprenderer.input", "VPRenderer.Input_Processing"})
                {
                    Assert::IsFalse(IsRenderingProfileSection(section));
                    Assert::AreEqual(static_cast<int>(Action::RestartRenderer),
                        static_cast<int>(ClassifySection(section, directShow)));
                    Assert::AreEqual(static_cast<int>(Action::RestartRenderer),
                        static_cast<int>(ClassifyChanges({{section, "video_conversion"},
                            {"vprenderer.rec709", "sdr_adjust_gamma"}}, directShow)));
                }
                for (const char* section : {"general", "command_line", "vprenderer"})
                    Assert::AreEqual(static_cast<int>(Action::RestartRenderer),
                        static_cast<int>(ClassifyChange({section, "video_conversion"}, directShow)));
                for (const char* key : {"chroma_downsampling", "conversion_method", "min_core_count", "max_core_count"})
                    Assert::AreEqual(static_cast<int>(Action::RestartRenderer),
                        static_cast<int>(ClassifyChange({"directshow.conversion", key}, directShow)));
                for (const char* section : {"vprenderer", "vprenderer.rec709", "vprenderer.scaling.normal", "vprenderer.viewport.scope"})
                    Assert::AreEqual(static_cast<int>(Action::ApplyProfiles),
                        static_cast<int>(ClassifySection(section, directShow)));
            }
        }

		TEST_METHOD(ConfigurationApplyPolicyUsesTheActiveRendererForDirectShowChanges)
		{
			using ConfigurationApplyPolicy::Action;
			const char* directShowSections[] = {
				"directshow", "directshow.ppm"
			};
			for (const char* section : directShowSections)
			{
				// Alpha owns presentation, so no DirectShow graph exists to rebuild.
				Assert::AreEqual(static_cast<int>(Action::SaveOnly),
					static_cast<int>(ConfigurationApplyPolicy::ClassifySection(
						section, false)));
				// DirectShow/madVR graph-construction changes require one rebuild.
				Assert::AreEqual(static_cast<int>(Action::RestartRenderer),
					static_cast<int>(ConfigurationApplyPolicy::ClassifySection(
						section, true)));
			}

			// An irrelevant DirectShow edit must not hide the strongest eligible
			// action for the renderer that is actually active.
			Assert::AreEqual(static_cast<int>(Action::ResetQueues),
				static_cast<int>(ConfigurationApplyPolicy::ClassifySections(
					{ "directshow", "queue" }, false)));
			Assert::AreEqual(static_cast<int>(Action::RestartRenderer),
				static_cast<int>(ConfigurationApplyPolicy::ClassifySections(
					{ "directshow.conversion", "profiles.queue.low_latency" }, false)));
			Assert::AreEqual(static_cast<int>(Action::RestartRenderer),
				static_cast<int>(ConfigurationApplyPolicy::ClassifySections(
					{ "directshow", "queue" }, true)));
			Assert::AreEqual(static_cast<int>(Action::RestartRenderer),
				static_cast<int>(ConfigurationApplyPolicy::ClassifySections(
					{ "directshow.conversion", "profiles.queue.low_latency" }, true)));

			// Shortcut replacement remains the eligible action under Alpha, while
			// a live DirectShow/madVR graph still requires the stronger restart.
			Assert::AreEqual(static_cast<int>(Action::ReloadShortcuts),
				static_cast<int>(ConfigurationApplyPolicy::ClassifyChanges(
					{ { "directshow", "frame_offset" },
						{ "shortcuts", "renderer_restart" } }, false)));
			Assert::AreEqual(static_cast<int>(Action::RestartRenderer),
				static_cast<int>(ConfigurationApplyPolicy::ClassifyChanges(
					{ { "directshow", "frame_offset" },
						{ "shortcuts", "renderer_restart" } }, true)));
		}

		TEST_METHOD(LoggingSwitchesApplyLiveWithoutRendererActions)
		{
			using namespace ConfigurationApplyPolicy;
			for (const char* key : { "enabled", "debug", "always_show_frame_counter",
				"auto_framing_capture_frames", "auto_raster_diagnostics" })
				Assert::IsTrue(ClassifyChange({ "Logging", key }) == Action::ApplyLogging);
			Assert::IsTrue(ClassifyChange({ "logging", "debug_log_retention" }) == Action::SaveOnly);
			Assert::IsTrue(ClassifyChanges({ {"logging","debug"}, {"shortcuts","renderer_restart"} }) == Action::ReloadShortcuts);
		}

		TEST_METHOD(ConfigurationApplyPolicyChoosesTheStrongestMixedActionOnce)
		{
			using ConfigurationApplyPolicy::Action;
			using ConfigurationApplyPolicy::Change;
			Assert::AreEqual(static_cast<int>(Action::ApplyProfiles),
				static_cast<int>(ConfigurationApplyPolicy::ClassifySections(
					{ "logging", "queue", "vprenderer.primary", "shortcuts" })));
			Assert::AreEqual(static_cast<int>(Action::RestartRenderer),
				static_cast<int>(ConfigurationApplyPolicy::ClassifySections(
					{ "queue", "general", "lldv", "shader.nls" }, false)));

			const Change representatives[] = {
				{ "general", "no_ui" },                  // SaveOnly
				{ "shortcuts", "renderer_restart" },     // ReloadShortcuts
				{ "state.lamp.low", "shortcut" },       // ApplyState and shortcut update
				{ "queue.low_latency", "queue_size" },   // ResetQueues
				{ "vprenderer.rec709", "quality" }       // ApplyProfiles
			};
			const Action expected[] = {
				Action::SaveOnly, Action::ReloadShortcuts, Action::ApplyState,
				Action::ResetQueues, Action::ApplyProfiles
			};
			for (size_t left = 0; left < ARRAYSIZE(representatives); ++left)
			{
				for (size_t right = 0; right < ARRAYSIZE(representatives); ++right)
				{
					const Action strongest = expected[std::max(left, right)];
					Assert::AreEqual(static_cast<int>(strongest),
						static_cast<int>(ConfigurationApplyPolicy::ClassifyChanges(
							{ representatives[left], representatives[right] })));
					Assert::AreEqual(static_cast<int>(strongest),
						static_cast<int>(ConfigurationApplyPolicy::ClassifyChanges(
							{ representatives[right], representatives[left] })));
				}
			}
			Assert::AreEqual(static_cast<int>(Action::ApplyProfiles),
				static_cast<int>(ConfigurationApplyPolicy::ClassifyChanges(
					{ representatives[0], representatives[1], representatives[2],
						representatives[3], representatives[4] })));
			Assert::AreEqual(std::string("Takes effect next start"),
				std::string(ConfigurationApplyPolicy::ActionLabel(Action::SaveOnly)));
			Assert::AreEqual(std::string("Apply shortcuts live"),
				std::string(ConfigurationApplyPolicy::ActionLabel(Action::ReloadShortcuts)));
			Assert::AreEqual(std::string("Reset queues"),
				std::string(ConfigurationApplyPolicy::ActionLabel(Action::ResetQueues)));
			Assert::AreEqual(std::string("Apply rendering live"),
				std::string(ConfigurationApplyPolicy::ActionLabel(Action::ApplyProfiles)));
			Assert::AreEqual(std::string("Restart renderer"),
				std::string(ConfigurationApplyPolicy::ActionLabel(Action::RestartRenderer)));
			Assert::AreEqual(std::string("Restart capture"),
				std::string(ConfigurationApplyPolicy::ActionLabel(Action::RestartCapture)));
		}

		TEST_METHOD(ConfigEditorCoreRoundTripsSubtitleInPictureAspectAssumption)
		{
			const std::wstring path = MakeTemporaryConfigPath(L"vps");
			Assert::IsFalse(path.empty());
			WriteBytes(path,
				"[general]\nrenderer: VP Renderer\n"
				"[vprenderer.viewport.scope]\nscreen_aspect: 2.35:1\n");
			ConfigEditorCore::ConfigDocument document;
			std::wstring error;
			Assert::IsTrue(document.Load(path, error), error.c_str());
			Assert::IsTrue(document.SetKnown("vprenderer.viewport.scope",
				"subtitle_in_picture_aspect_max", "1.9"));
			Assert::IsTrue(ConfigEditorCore::ValidateCandidate(document, error),
				error.c_str());
			ConfigEditorCore::SaveResult saved;
			Assert::IsTrue(ConfigEditorCore::SaveSafely(document, saved, error),
				error.c_str());
			ConfigEditorCore::ConfigDocument reloaded;
			Assert::IsTrue(reloaded.Load(path, error), error.c_str());
			Assert::AreEqual(std::string("1.9"), reloaded.Get(
				"vprenderer.viewport.scope", "subtitle_in_picture_aspect_max"));
			Assert::IsTrue(ConfigEditorCore::ValidateCandidate(reloaded, error),
				error.c_str());
			for (const char* invalid : { "0.9", "4.1", "invalid" })
			{
				Assert::IsTrue(reloaded.SetKnown(
					"vprenderer.viewport.scope",
					"subtitle_in_picture_aspect_max", invalid));
				Assert::IsFalse(ConfigEditorCore::ValidateCandidate(
					reloaded, error));
				Assert::IsFalse(error.empty());
			}
			Assert::IsTrue(reloaded.SetKnown("vprenderer.viewport.scope",
				"subtitle_in_picture_aspect_max", "none"));
			Assert::IsTrue(ConfigEditorCore::ValidateCandidate(reloaded, error),
				error.c_str());
			DeleteFileW(path.c_str());
		}
		TEST_METHOD(ConfigEditorCoreLoadsAndValidatesCurrentDeployedFixture)
		{
			std::string sourcePath = __FILE__;
			std::replace(sourcePath.begin(), sourcePath.end(), '/', '\\');
			const std::string marker =
				"\\src\\VideoProcessor-Test\\ConfigEditorCoreTests.cpp";
			const size_t markerPosition = sourcePath.rfind(marker);
			Assert::IsTrue(markerPosition != std::string::npos);
			sourcePath.resize(markerPosition);
			sourcePath +=
				"\\test-fixtures\\deployed-VideoProcessor-20260807-current.cfg";
			const std::wstring path(sourcePath.begin(), sourcePath.end());

			ConfigEditorCore::ConfigDocument document;
			std::wstring error;
			Assert::IsTrue(document.Load(path, error), error.c_str());
			const bool valid = ConfigEditorCore::ValidateCandidate(document, error);
			Assert::IsTrue(valid, error.c_str());
		}

		TEST_METHOD(ConfigEditorCorePreservesCommentsUnknownLinesAndTerminalEnding)
		{
			const std::wstring path = MakeTemporaryConfigPath(L"vpc");
			Assert::IsFalse(path.empty());
			const std::string original =
				"# preserve this comment\r\n"
				"[queue]\r\n"
				"queue_size = 32 ; keep this explanation\r\n"
				"manual_setting: value # untouched\r\n"
				"\r\n"
				"[shader.manual]\r\n"
				"when: ${key}==\"F9\"\r\n";
			WriteBytes(path, original);

			ConfigEditorCore::ConfigDocument document;
			std::wstring error;
			Assert::IsTrue(document.Load(path, error), error.c_str());
			Assert::IsTrue(document.SetExisting("queue", "queue_size", "1"));
			const std::string expected =
				"# preserve this comment\r\n"
				"[queue]\r\n"
				"queue_size = 1 ; keep this explanation\r\n"
				"manual_setting: value # untouched\r\n"
				"\r\n"
				"[shader.manual]\r\n"
				"when: ${key}==\"F9\"\r\n";
			Assert::AreEqual(expected, document.Serialize());
			DeleteFileW(path.c_str());
		}

		TEST_METHOD(FileOnlyGeneralRecoveryToggleSurvivesUnrelatedEditorChanges)
		{
			const std::wstring path = MakeTemporaryConfigPath(L"vpi");
			WriteBytes(path, "[logging]\nenabled: true\n[vprenderer]\n[general]\n"
				"# A/B comparison\nbounded_invalid_capture_recovery: true\n");
			ConfigEditorCore::ConfigDocument document;
			std::wstring error;
			Assert::IsTrue(document.Load(path, error), error.c_str());
			Assert::IsTrue(ConfigEditorCore::ValidateCandidate(document, error), error.c_str());
			Assert::IsTrue(document.SetExisting("logging", "enabled", "false"));
			Assert::IsTrue(ConfigEditorCore::ValidateCandidate(document, error), error.c_str());
			Assert::AreEqual(std::string("[logging]\nenabled: false\n[vprenderer]\n[general]\n"
				"# A/B comparison\nbounded_invalid_capture_recovery: true\n"), document.Serialize());
			DeleteFileW(path.c_str());
		}

		TEST_METHOD(ConfigEditorCoreNoOpRoundTripIsByteIdentical)
		{
			const std::wstring path = MakeTemporaryConfigPath(L"vpc");
			const std::string original =
				"\xEF\xBB\xBF# UTF-8 BOM and CRLF must survive\r\n"
				"[general]\r\n"
				"fullscreen = true ; retained\r\n"
				"\r\n"
				"[manual.empty]\r\n";
			WriteBytes(path, original);
			ConfigEditorCore::ConfigDocument document;
			std::wstring error;
			Assert::IsTrue(document.Load(path, error), error.c_str());
			Assert::AreEqual(original, document.Serialize());
			DeleteFileW(path.c_str());
		}

		TEST_METHOD(ConfigEditorCoreSafeSaveReplacesExistingConfigurationWithoutBackup)
		{
			const std::wstring path = MakeTemporaryConfigPath(L"vpc");
			Assert::IsFalse(path.empty());
			const std::string original =
				"# retained comment\n"
				"[queue]\n"
				"queue_size: 32\n";
			WriteBytes(path, original);

			ConfigEditorCore::ConfigDocument document;
			std::wstring error;
			Assert::IsTrue(document.Load(path, error), error.c_str());
			Assert::IsTrue(document.SetExisting("queue", "queue_size", "1"));
			ConfigEditorCore::SaveResult result;
			const bool saved = ConfigEditorCore::SaveSafely(document, result, error);
			if (!saved) Logger::WriteMessage(error.c_str());
			Assert::IsTrue(saved, error.c_str());
			Assert::IsTrue(result.backupPath.empty(),
				L"Saving an existing configuration must not retain a backup path.");
			Assert::AreEqual(std::string("# retained comment\n[queue]\nqueue_size: 1\n"),
				ReadBytes(path));
			DeleteFileW(path.c_str());
		}

		TEST_METHOD(ConfigEditorCoreSafeSaveLeavesOriginalWhenValidationFails)
		{
			const std::wstring path = MakeTemporaryConfigPath(L"vpc");
			Assert::IsFalse(path.empty());
			const std::string original = "[queue]\nqueue_size: 32\n";
			WriteBytes(path, original);

			ConfigEditorCore::ConfigDocument document;
			std::wstring error;
			Assert::IsTrue(document.Load(path, error), error.c_str());
			Assert::IsTrue(document.SetExisting("queue", "queue_size", "0"));
			ConfigEditorCore::SaveResult result;
			Assert::IsFalse(ConfigEditorCore::SaveSafely(document, result, error));
			Assert::IsFalse(error.empty());
			Assert::IsTrue(result.backupPath.empty());
			Assert::AreEqual(original, ReadBytes(path));
			DeleteFileW(path.c_str());
		}

		TEST_METHOD(ConfigEditorCoreProfileLifecyclePreservesSectionContentAndOrder)
		{
			const std::wstring path = MakeTemporaryConfigPath(L"vpc");
			Assert::IsFalse(path.empty());
			WriteBytes(path,
				"# profile document\n"
				"[queue]\n"
				"# baseline note\n"
				"queue_size: 32\n"
				"[queue.low_latency]\n"
				"shortcut: Shift+l\n"
				"queue_size: 1\n");

			ConfigEditorCore::ConfigDocument document;
			std::wstring error;
			Assert::IsTrue(document.Load(path, error), error.c_str());
			Assert::IsTrue(document.RenameSection("queue", "queue.normal"));
			Assert::IsTrue(document.MoveSectionBefore("queue.low_latency", "queue.normal"));
			Assert::IsTrue(document.SetKnown("queue.low_latency", "target_frames", "1"));
			const std::string serialized = document.Serialize();
			Assert::IsTrue(serialized.find("[queue.low_latency]") < serialized.find("[queue.normal]"));
			Assert::IsTrue(serialized.find("# baseline note\nqueue_size: 32") != std::string::npos);
			Assert::IsTrue(serialized.find("target_frames: 1") != std::string::npos);
			Assert::IsTrue(ConfigEditorCore::ValidateCandidate(document, error), error.c_str());
			DeleteFileW(path.c_str());
		}

		TEST_METHOD(ConfigEditorCorePreservesExplicitlyDisabledShortcut)
		{
			const std::wstring path = MakeTemporaryConfigPath(L"vpc");
			Assert::IsFalse(path.empty());
			WriteBytes(path,
				"[shortcuts]\n"
				"fullscreen_toggle: Alt+Enter\n");

			ConfigEditorCore::ConfigDocument document;
			std::wstring error;
			Assert::IsTrue(document.Load(path, error), error.c_str());
			Assert::IsTrue(document.SetKnown("shortcuts", "fullscreen_toggle", ""));
			Assert::AreEqual(std::string("[shortcuts]\nfullscreen_toggle: \n"),
				document.Serialize());
			Assert::IsTrue(ConfigEditorCore::ValidateCandidate(document, error), error.c_str());
			DeleteFileW(path.c_str());
		}

		TEST_METHOD(ConfigEditorCoreEditsShippedNlsWithoutRewritingCustomShaders)
		{
			const std::wstring path = MakeTemporaryConfigPath(L"vpc");
			Assert::IsFalse(path.empty());
			const std::string originalCustom =
				"[shader.nls.unbound]\n"
				"shader_type: custom\n"
				"glsl_file: My Hand Tuned Shader.glsl\n"
				"private_parameter: keep exactly this # manual\n";
			WriteBytes(path,
				"[shader.nls]\nshortcut: n\n"
				"[shader.nls.standard]\n"
				"shortcut: Shift+n\nshader_type: nls\n"
				"geometry: classic\nstrength: 1.0\ncurve: 2.0\n"
				"tolerance_percent: 5\n" + originalCustom);

			ConfigEditorCore::ConfigDocument document;
			std::wstring error;
			Assert::IsTrue(document.Load(path, error), error.c_str());
			Assert::IsTrue(document.SetKnown(
				"shader.nls.standard", "strength", "0.85"));
			Assert::IsTrue(document.SetKnown(
				"shader.nls.standard", "shortcut", "Ctrl+Shift+N"));
			const std::string serialized = document.Serialize();
			Assert::IsTrue(serialized.find("strength: 0.85") != std::string::npos);
			Assert::IsTrue(serialized.find("shortcut: Ctrl+Shift+N") !=
				std::string::npos);
			Assert::IsTrue(serialized.find(originalCustom) != std::string::npos);
			Assert::IsTrue(ConfigEditorCore::ValidateCandidate(document, error),
				error.c_str());
			DeleteFileW(path.c_str());
		}

		TEST_METHOD(ConfigEditorCoreRejectsInvalidStructuredNlsValues)
		{
			const std::wstring path = MakeTemporaryConfigPath(L"vpc");
			Assert::IsFalse(path.empty());
			WriteBytes(path,
				"[shader.nls]\n"
				"[shader.nls.standard]\n"
				"shader_type: nls\n"
				"geometry: classic\n"
				"strength: 1.25\n");

			ConfigEditorCore::ConfigDocument document;
			std::wstring error;
			Assert::IsTrue(document.Load(path, error), error.c_str());
			Assert::IsFalse(ConfigEditorCore::ValidateCandidate(document, error));
			Assert::IsTrue(error.find(L"strength") != std::wstring::npos,
				error.c_str());
			Assert::IsTrue(document.SetKnown(
				"shader.nls.standard", "strength", "0.75"));
			Assert::IsTrue(document.SetKnown(
				"shader.nls.standard", "type", "multi"));
			Assert::IsFalse(ConfigEditorCore::ValidateCandidate(document, error));
			Assert::IsTrue(error.find(L"type=multi") != std::wstring::npos,
				error.c_str());
			DeleteFileW(path.c_str());
		}

		TEST_METHOD(ConfigEditorCorePreservesProfileHeaderCase)
		{
			const std::wstring path = MakeTemporaryConfigPath(L"vpc");
			Assert::IsFalse(path.empty());
			WriteBytes(path,
				"[queue.Low_Latency]\n"
				"queue_size: 2\n");

			ConfigEditorCore::ConfigDocument document;
			std::wstring error;
			Assert::IsTrue(document.Load(path, error), error.c_str());
			const std::vector<std::string> sections =
				document.SectionNamesWithPrefix("QUEUE");
			Assert::AreEqual(static_cast<size_t>(1), sections.size());
			Assert::AreEqual(std::string("queue.Low_Latency"), sections.front());
			Assert::IsTrue(document.RenameSection(
				"queue.low_latency", "queue.HDR_Cinema"));
			Assert::AreEqual(std::string(
				"[queue.HDR_Cinema]\nqueue_size: 2\n"), document.Serialize());
			Assert::IsTrue(document.RenameSection(
				"queue.hdr_cinema", "queue.HDR_CINEMA"));
			Assert::AreEqual(std::string(
				"[queue.HDR_CINEMA]\nqueue_size: 2\n"), document.Serialize());
			Assert::IsTrue(ConfigEditorCore::ValidateCandidate(document, error), error.c_str());
			DeleteFileW(path.c_str());
		}

		TEST_METHOD(ConfigEditorCoreValidatesEveryEditableOrderedProfileSurface)
		{
			const std::wstring path = MakeTemporaryConfigPath(L"vpc");
			Assert::IsFalse(path.empty());
			WriteBytes(path,
				"[queue.normal]\nqueue_size: 32\nlead_frames: 1\ntarget_frames: 4\n"
				"active_picture_lookahead_frames: 0\nstartup_preroll_frames: 0\n"
				"reset_after_render_restart_seconds: 5\nreset_queue_too_large_percent: 75\n"
				"[queue.low]\nshortcut: Shift+l\nqueue_size: 1\nlead_frames: 0\n"
				"startup_preroll_frames: 1\ntarget_frames: 1\nactive_picture_lookahead_frames: 2\n"
				"reset_after_render_restart_seconds: 2\nreset_queue_too_large_percent: 60\n"
				"[vprenderer.primary]\nquality: high\n"
				"output_gamma: srgb\nsdr_target_nits: 203\nsdr_black_nits: auto\n"
				"tone_mapping: auto\ngamut_mapping: auto\npeak_detection: auto\ncontrast_recovery: auto\n"
				"upscaler: auto\ndownscaler: auto\ndeband: auto\ndeband_strength: off\n"
				"sigmoid: auto\ndithering: auto\ndisplay_bit_depth: auto\nsdr_input_transfer: auto\nsdr_target_primaries: rec709\n"
				"report_bt2020_to_display: false\nswitch_refresh_rate: true\n"
				"[vprenderer.bt2020]\nshortcut: F5\nsdr_target_primaries: bt2020\nreport_bt2020_to_display: true\n"
				"[vprenderer.color.primary]\ncalibration_lut_enabled: true\ncalibration_lut_bt709: calibration.cube\n"
				"[vprenderer.output.default]\noutput_presentation: auto\noutput_range: full\n"
				"output_transport_gamma: auto\noutput_diagnostics: false\n"
				"diagnostic_disable_shader_cache: false\ndiagnostic_disable_compute: false\n"
				"diagnostic_force_8bit_sdr_swapchain: false\ndiagnostic_allow_limited_g22: false\n"
				"diagnostic_allow_full_g22: false\n"
				"diagnostic_vp_owned_dxgi_presenter: false\noutput_path_profile: legacy\n"
				"[vprenderer.viewport.viewport_16x9]\nlabel: 16x9\nmode: normal\nscreen_aspect: 16:9\n"
				"automatic_crop: false\nsubtitle_fit: true\nsubtitle_hold_seconds: 2\n"
				"subtitle_engage_drift_ms: 0\nsubtitle_release_drift_ms: 0\nsubtitle_padding_pixels: 20\n"
				"subtitle_target_buffer_pixels: 10\n"
				"[lldv.standard]\nmax_cll: 1000\nmax_fall: 401\nmastering_min_luminance: 0.001\n"
				"mastering_max_luminance: 4000\n");

			ConfigEditorCore::ConfigDocument document;
			std::wstring error;
			Assert::IsTrue(document.Load(path, error), error.c_str());
			Assert::IsTrue(ConfigEditorCore::ValidateCandidate(document, error), error.c_str());
			Assert::IsTrue(document.SetKnown(
				"vprenderer.primary", "display_bit_depth", "12"));
			Assert::IsFalse(ConfigEditorCore::ValidateCandidate(document, error));
			Assert::IsTrue(error.find(L"display_bit_depth") != std::wstring::npos,
				error.c_str());
			Assert::IsTrue(document.SetKnown(
				"vprenderer.primary", "display_bit_depth", "8"));
			Assert::IsTrue(ConfigEditorCore::ValidateCandidate(document, error), error.c_str());
			DeleteFileW(path.c_str());
		}

		TEST_METHOD(ConfigEditorCoreRejectsExternalChangeBeforeSaving)
		{
			const std::wstring path = MakeTemporaryConfigPath(L"vpc");
			WriteBytes(path, "[general]\nfullscreen: false\n"
				"[vprenderer.primary]\nquality: high\n");
			ConfigEditorCore::ConfigDocument document;
			std::wstring error;
			Assert::IsTrue(document.Load(path, error), error.c_str());
			Assert::IsTrue(document.SetKnown("general", "fullscreen", "true"));
			WriteBytes(path, "[general]\nfullscreen: false\n# external edit\n"
				"[vprenderer.primary]\nquality: high\n");
			ConfigEditorCore::SaveResult result;
			Assert::IsFalse(ConfigEditorCore::SaveSafely(document, result, error));
			Assert::IsTrue(error.find(L"changed outside") != std::wstring::npos,
				error.c_str());
			Assert::AreEqual(std::string(
				"[general]\nfullscreen: false\n# external edit\n"
				"[vprenderer.primary]\nquality: high\n"), ReadBytes(path));
			Assert::IsTrue(result.backupPath.empty());
			DeleteFileW(path.c_str());
		}

		TEST_METHOD(ConfigEditorCoreAcceptsRendererInputProcessingPolicy)
		{
			const std::wstring path = MakeTemporaryConfigPath(L"vpc");
			Assert::IsFalse(path.empty());
			WriteBytes(path,
				"[general]\nvideo_conversion: v210_to_p010\n"
				"[vprenderer.input_processing]\nvideo_conversion: none\n"
				"container_colorspace: follow_input\n"
				"hdr_colorspace: follow_input_lldv\n"
				"hdr_luminance: follow_input_lldv\n");

			ConfigEditorCore::ConfigDocument document;
			std::wstring error;
			Assert::IsTrue(document.Load(path, error), error.c_str());
			Assert::IsTrue(ConfigEditorCore::ValidateCandidate(document, error),
				error.c_str());
			Assert::IsTrue(document.SetKnown(
				"vprenderer.input_processing", "video_conversion", "v210_to_p010"));
			Assert::IsTrue(ConfigEditorCore::ValidateCandidate(document, error),
				error.c_str());
			DeleteFileW(path.c_str());
		}

		TEST_METHOD(ConfigEditorCoreSupportsRepeatedSafeSavesFromOneDocument)
		{
			const std::wstring path = MakeTemporaryConfigPath(L"vpc");
			WriteBytes(path, "[general]\nfullscreen: false\n"
				"[vprenderer.primary]\nquality: high\n");
			ConfigEditorCore::ConfigDocument document;
			std::wstring error;
			Assert::IsTrue(document.Load(path, error), error.c_str());
			ConfigEditorCore::SaveResult first;
			Assert::IsTrue(document.SetKnown("general", "fullscreen", "true"));
			Assert::IsTrue(ConfigEditorCore::SaveSafely(document, first, error), error.c_str());
			ConfigEditorCore::SaveResult second;
			Assert::IsTrue(document.SetKnown("general", "startminimized", "true"));
			Assert::IsTrue(ConfigEditorCore::SaveSafely(document, second, error), error.c_str());
			Assert::AreEqual(std::string(
				"[general]\nfullscreen: true\nstartminimized: true\n"
				"[vprenderer.primary]\nquality: high\n"), ReadBytes(path));
			DeleteFileW(path.c_str());
		}

		TEST_METHOD(ConfigEditorCoreLeavesLockedConfigurationUntouched)
		{
			const std::wstring path = MakeTemporaryConfigPath(L"vpc");
			const std::string original = "[general]\nfullscreen: false\n"
				"[vprenderer.primary]\nquality: high\n";
			WriteBytes(path, original);
			ConfigEditorCore::ConfigDocument document;
			std::wstring error;
			Assert::IsTrue(document.Load(path, error), error.c_str());
			Assert::IsTrue(document.SetKnown("general", "fullscreen", "true"));
			HANDLE locked = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ,
				nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
			Assert::IsTrue(locked != INVALID_HANDLE_VALUE);
			ConfigEditorCore::SaveResult result;
			Assert::IsFalse(ConfigEditorCore::SaveSafely(document, result, error));
			Assert::IsTrue(error.find(L"replace") != std::wstring::npos,
				error.c_str());
			CloseHandle(locked);
			Assert::AreEqual(original, ReadBytes(path));
			DeleteFileW(path.c_str());
		}

		TEST_METHOD(ConfigEditorCoreLeavesReadOnlyConfigurationUntouched)
		{
			const std::wstring path = MakeTemporaryConfigPath(L"vpc");
			const std::string original = "[general]\nfullscreen: false\n"
				"[vprenderer.primary]\nquality: high\n";
			WriteBytes(path, original);
			ConfigEditorCore::ConfigDocument document;
			std::wstring error;
			Assert::IsTrue(document.Load(path, error), error.c_str());
			Assert::IsTrue(document.SetKnown("general", "fullscreen", "true"));
			Assert::IsTrue(SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_READONLY) != FALSE);
			ConfigEditorCore::SaveResult result;
			Assert::IsFalse(ConfigEditorCore::SaveSafely(document, result, error));
			Assert::IsTrue(error.find(L"replace") != std::wstring::npos,
				error.c_str());
			Assert::IsTrue(SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL) != FALSE);
			Assert::AreEqual(original, ReadBytes(path));
			DeleteFileW(path.c_str());
		}

		TEST_METHOD(ConfigEditorCoreRoundTripsEveryEditorOwnedKey)
		{
			std::string sourcePath = __FILE__;
			std::replace(sourcePath.begin(), sourcePath.end(), '/', '\\');
			const std::string marker =
				"\\src\\VideoProcessor-Test\\ConfigEditorCoreTests.cpp";
			const size_t markerPosition = sourcePath.rfind(marker);
			Assert::IsTrue(markerPosition != std::string::npos);
			sourcePath.resize(markerPosition);
			sourcePath +=
				"\\test-fixtures\\deployed-VideoProcessor-20260807-current.cfg";
			const std::wstring source(sourcePath.begin(), sourcePath.end());
			const std::wstring path = MakeTemporaryConfigPath(L"vpc");
			WriteBytes(path, ReadBytes(source));

			ConfigEditorCore::ConfigDocument document;
			std::wstring error;
			Assert::IsTrue(document.Load(path, error), error.c_str());
			Assert::IsTrue(document.AddSection("vprenderer.output.default"));
			// The UI migrates this legacy shared-input spelling when its canonical
			// General control is edited.
			document.RemoveKnown("directshow", "video_conversion");

			struct Edit { const char* section; const char* key; const char* value; };
			const Edit edits[] = {
				{ "general", "capture_device", "Test Capture Device" },
				{ "general", "capture_input", "HDMI" },
				{ "general", "renderer", "VideoProcessor Renderer (Alpha)" },
				{ "general", "hide_legacy_renderers", "true" },
				{ "general", "fullscreen", "false" },
				{ "general", "windowed_fullscreen_mode", "false" },
				{ "general", "startminimized", "false" },
				{ "general", "scene_detect", "true" },
				{ "general", "disable_detection_features", "true" },
				{ "general", "scene_correction_basic", "true" },
				{ "general", "fullscreen_monitor_name", "Test Display" },
				{ "general", "video_conversion", "V210_TO_P010" },
				{ "general", "container_colorspace", "BT2020" },
				{ "general", "hdr_colorspace", "FOLLOW_INPUT_LLDV" },
				{ "general", "hdr_luminance", "FOLLOW_INPUT_LLDV" },
				{ "general", "newlldv", "true" },

				{ "queue.low_latency", "shortcut", "Ctrl+Q" },
				{ "queue.low_latency", "when", "${width} >= 1920" },
				{ "queue", "queue_size", "48" },
				{ "queue", "lead_frames", "3" },
				{ "queue", "startup_preroll_frames", "2" },
				{ "queue", "target_frames", "4" },
				{ "queue", "active_picture_lookahead_frames", "1" },
				{ "queue", "reset_after_render_restart_seconds", "6" },
				{ "queue", "reset_queue_too_large_percent", "200" },

				{ "vprenderer.rec709", "shortcut", "Ctrl+R" },
				{ "vprenderer.rec709", "when", "${eotf} == \"SDR\"" },
				{ "vprenderer.rec709", "quality", "balanced" },
				{ "vprenderer.rec709", "output_gamma", "srgb" },
				{ "vprenderer.rec709", "sdr_input_transfer", "bt1886" },
				{ "vprenderer.rec709", "sdr_target_primaries", "REC709" },
				{ "vprenderer.rec709", "sdr_target_nits", "220" },
				{ "vprenderer.rec709", "sdr_black_nits", "0.005" },
				{ "vprenderer.rec709", "tone_mapping", "bt2390" },
				{ "vprenderer.rec709", "gamut_mapping", "softclip" },
				{ "vprenderer.rec709", "peak_detection", "high_quality" },
				{ "vprenderer.rec709", "contrast_recovery", "0.25" },
				{ "vprenderer.rec709", "upscaler", "ewa_lanczos" },
				{ "vprenderer.rec709", "downscaler", "bicubic" },
				{ "vprenderer.rec709", "deband", "on" },
				{ "vprenderer.rec709", "deband_strength", "light" },
				{ "vprenderer.rec709", "sigmoid", "on" },
				{ "vprenderer.rec709", "dithering", "on" },
				{ "vprenderer.color.rec709", "calibration_lut_enabled", "true" },
				{ "vprenderer.color.rec709", "calibration_lut_bt709", "calibration.cube" },
				{ "vprenderer.rec709", "report_bt2020_to_display", "false" },
				{ "vprenderer.rec709", "switch_refresh_rate", "true" },
				{ "vprenderer.output.default", "output_presentation", "composed" },
				{ "vprenderer.output.default", "output_range", "limited" },
				{ "vprenderer.output.default", "output_transport_gamma", "2.4" },
				{ "vprenderer.output.default", "output_diagnostics", "true" },
				{ "vprenderer.output.default", "diagnostic_disable_shader_cache", "false" },
				{ "vprenderer.output.default", "diagnostic_disable_compute", "false" },
				{ "vprenderer.output.default", "diagnostic_force_8bit_sdr_swapchain", "false" },
				{ "vprenderer.output.default", "diagnostic_allow_limited_g22", "false" },
				{ "vprenderer.output.default", "diagnostic_allow_full_g22", "false" },
				{ "vprenderer.output.default", "diagnostic_vp_owned_dxgi_presenter", "false" },
				{ "vprenderer.output.default", "output_path_profile", "custom" },

				{ "vprenderer.viewport.scope", "shortcut", "Ctrl+V" },
				{ "vprenderer.viewport.scope", "when", "${width} >= 1280" },
				{ "vprenderer.viewport", "screen_aspect", "21:10" },
				{ "vprenderer.viewport", "vertical_alignment", "bottom" },
				{ "vprenderer.viewport", "anamorphic_scale", "4:3" },
				{ "vprenderer.viewport", "automatic_crop", "true" },
				{ "vprenderer.viewport", "subtitle_fit", "true" },
				{ "vprenderer.viewport", "subtitle_hold_seconds", "3" },
				{ "vprenderer.viewport", "subtitle_engage_drift_ms", "100" },
				{ "vprenderer.viewport", "subtitle_release_drift_ms", "1000" },
				{ "vprenderer.viewport", "subtitle_padding_pixels", "24" },
				{ "vprenderer.viewport", "subtitle_target_buffer_pixels", "10" },

				{ "directshow", "renderer_start_stop_time_method", "RATIONAL_RATIONAL" },
				{ "directshow", "frame_offset", "75" },
				{ "directshow", "renderer_nominal_range", "FULL" },
				{ "directshow", "renderer_transfer_function", "PQ" },
				{ "directshow", "renderer_transfer_matrix", "BT2020_10" },
				{ "directshow", "renderer_primaries", "BT2020" },

				{ "lldv", "max_cll", "1200" },
				{ "lldv", "max_fall", "450" },
				{ "lldv", "mastering_min_luminance", "0.001" },
				{ "lldv", "mastering_max_luminance", "4000" },

				{ "shader.nls.standard", "shortcut", "Ctrl+N" },
				{ "shader.nls.standard", "when", "${width} >= 1920" },
				{ "shader.nls.standard", "label", "Verified Stretch" },
				{ "shader.nls.standard", "stage", "post_resize" },
				{ "shader.nls.standard", "order", "12" },
				{ "shader.nls.standard", "hlsl_file", "NLS.hlsl" },
				{ "shader.nls.standard", "glsl_file", "NLS.glsl" },
				{ "shader.nls.standard", "quality", "high" },
				{ "shader.nls.standard", "geometry", "classic" },
				{ "shader.nls.standard", "strength", "0.85" },
				{ "shader.nls.standard", "curve", "1.75" },
				{ "shader.nls.standard", "tolerance_percent", "6" },
				{ "shader.nls.protected", "center_protection", "0.4" },

				{ "actions.audio_delay_film", "renderer", "*" },
				{ "actions.audio_delay_film", "on", "refresh.applied,refresh.restored" },
				{ "actions.audio_delay_film", "when", "${actual_refresh} <= 30" },
				{ "actions.audio_delay_film", "run", "C:\\Tools\\verified-action.cmd 42" },

				{ "shortcuts", "config_editor", "Ctrl+E" },
				{ "shortcuts", "toggle_noui", "Alt+U" },
				{ "shortcuts", "reapply_rules", "Ctrl+Alt+R" },
				{ "shortcuts", "show_profiles", "Ctrl+Alt+P" },
				{ "shortcuts", "fullscreen_toggle", "Ctrl+F" },
				{ "shortcuts", "fullscreen_exit", "Esc" },
				{ "shortcuts", "toggle_stats_overlay", "Ctrl+I" },
				{ "shortcuts", "auto_set", "Ctrl+Shift+A" },
				{ "shortcuts", "pq_set", "Ctrl+Shift+P" },
				{ "shortcuts", "renderer_restart", "Shift+R" },
				{ "shortcuts", "renderer_reset", "R" },
				{ "shortcuts", "capture_1", "Ctrl+1" },
				{ "shortcuts", "capture_2", "Ctrl+2" },
				{ "shortcuts", "capture_3", "Ctrl+3" },
				{ "shortcuts", "capture_4", "Ctrl+4" },
				{ "shortcuts", "video_conversion_off", "V" },
				{ "shortcuts", "video_conversion_p010", "Shift+V" }
			};
			for (const Edit& edit : edits)
				Assert::IsTrue(document.SetKnown(edit.section, edit.key, edit.value));
			ConfigEditorCore::SaveResult result;
			const bool allFieldsSaved = ConfigEditorCore::SaveSafely(document, result, error);
			if (!allFieldsSaved) Logger::WriteMessage(error.c_str());
			Assert::IsTrue(allFieldsSaved, error.c_str());

			ConfigEditorCore::ConfigDocument reloaded;
			Assert::IsTrue(reloaded.Load(path, error), error.c_str());
			for (const Edit& edit : edits)
				Assert::AreEqual(std::string(edit.value),
					reloaded.Get(edit.section, edit.key));
			Assert::IsTrue(ConfigEditorCore::ValidateCandidate(reloaded, error),
				error.c_str());
			DeleteFileW(path.c_str());
		}
	};
}
