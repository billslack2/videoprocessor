#include "pch.h"
#include "CppUnitTest.h"

#include <AnalysisDiagnosticTrace.h>
#include <vprenderer/SubtitleSubmissionTrace.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <new>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace Microsoft::VisualStudio::CppUnitTestFramework;

namespace
{
	struct OwnerCounters
	{
		std::atomic<int> retained{ 0 };
		std::atomic<int> released{ 0 };
	};

	struct OwnerSource
	{
		std::shared_ptr<const std::vector<uint8_t>> bytes;
		OwnerCounters* counters = nullptr;
	};

	struct OwnerToken
	{
		std::shared_ptr<const void> owner;
		OwnerCounters* counters = nullptr;
	};

	std::string TempDirectory();
	void RemoveTree(const std::string& directory);

	void* __cdecl RetainOwner(const void* context)
	{
		auto* source = const_cast<OwnerSource*>(
			static_cast<const OwnerSource*>(context));
		OwnerToken* token = new (std::nothrow) OwnerToken();
		if (token != nullptr)
		{
			token->owner = source->bytes;
			token->counters = source->counters;
			source->counters->retained.fetch_add(1, std::memory_order_relaxed);
		}
		return token;
	}

	void __cdecl ReleaseOwner(void* token)
	{
		auto* retained = static_cast<OwnerToken*>(token);
		retained->counters->released.fetch_add(1, std::memory_order_relaxed);
		delete retained;
	}

	struct TraceFixture
	{
		AnalysisDiagnosticTraceOptions options;
		std::string root;
		std::unique_ptr<AnalysisDiagnosticTrace> trace;

		explicit TraceFixture(
			bool frameCaptureSupported = false, uint32_t captureMs = 40)
		{
			static std::atomic<uint64_t> sequence{ 0 };
			root = TempDirectory() + "\\vp-analysis-trace-test-" +
				std::to_string(GetCurrentProcessId()) + "-" +
				std::to_string(GetTickCount64()) + "-" +
				std::to_string(sequence.fetch_add(1));
			options.outputRoot = root;
			options.preRollMs = 1000;
			options.captureMs = captureMs;
			options.maxRecordHistory = 32;
			options.maxCaptureRecords = 32;
			options.maxFrameBytes = 8;
			options.maxCaptureFrameBytes = 32;
			options.maxOutstandingFrames = 2;
			trace.reset(new AnalysisDiagnosticTrace(options));
			trace->SetProducerAvailable(true, frameCaptureSupported);
		}

		~TraceFixture()
		{
			trace.reset();
			RemoveTree(root);
		}
	};

	std::string TempDirectory()
	{
		char path[MAX_PATH] = {};
		const DWORD length = GetTempPathA(MAX_PATH, path);
		if (length == 0 || length >= MAX_PATH)
			return ".";
		std::string result(path, length);
		while (!result.empty() &&
			(result.back() == '\\' || result.back() == '/'))
			result.pop_back();
		return result;
	}

	void RemoveTree(const std::string& directory)
	{
		const std::string pattern = directory + "\\*";
		WIN32_FIND_DATAA entry = {};
		HANDLE search = FindFirstFileA(pattern.c_str(), &entry);
		if (search != INVALID_HANDLE_VALUE)
		{
			do
			{
				if (strcmp(entry.cFileName, ".") == 0 ||
					strcmp(entry.cFileName, "..") == 0)
					continue;
				const std::string child = directory + "\\" + entry.cFileName;
				if ((entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
					RemoveTree(child);
				else
					DeleteFileA(child.c_str());
			} while (FindNextFileA(search, &entry));
			FindClose(search);
		}
		RemoveDirectoryA(directory.c_str());
	}

	AnalysisDiagnosticRecordV1 Event(const char* reason)
	{
		AnalysisDiagnosticRecordV1 record;
		record.kind = AnalysisDiagnosticRecordKindV1::Event;
		strncpy_s(record.stage, "test", _TRUNCATE);
		strncpy_s(record.reason, reason, _TRUNCATE);
		record.frameIdentity = 17;
		record.analysisDomainKey = 23;
		return record;
	}


	bool WaitForReady(AnalysisDiagnosticTrace& trace, uint32_t timeoutMs = 2000) {
		const auto deadline=GetTickCount64()+timeoutMs;
		while(GetTickCount64()<deadline) {if(trace.Status().writerReady)return true;Sleep(5);}return false;
	}
	std::string ReadTextFile(const std::string& path) {
		std::ifstream f(path.c_str(),std::ios::in|std::ios::binary);
		return std::string(std::istreambuf_iterator<char>(f),std::istreambuf_iterator<char>());
	}
	std::string WaitForCapturePath(AnalysisDiagnosticTrace& trace,uint32_t timeoutMs=2000) {
		const auto deadline=GetTickCount64()+timeoutMs;
		while(GetTickCount64()<deadline) {auto status=trace.Status();if(status.outputPath[0])return status.outputPath;Sleep(5);}return {};
	}
	AnalysisDiagnosticRecordV1 FramingEvent(uint64_t seq=10842) {
		auto event=Event("material-submitted-geometry-change");
		strncpy_s(event.stage,"possible-framing-incident",_TRUNCATE);
		event.transportGeneration=1;event.acceptedSequence=seq;event.sourceFrameNumber=seq+5;
		event.captureTimestamp=250881233830ull;event.viewportGeneration=2;
		event.sourceFormatGeneration=3;event.analysisDomainKey=4;event.rendererGeneration=5;
		event.policyGeneration=6;event.continuityGeneration=7;
		event.previous[0]=28;event.previous[1]=274;event.previous[2]=3810;event.previous[3]=1884;
		event.displayed[0]=0;event.displayed[1]=148;event.displayed[2]=3840;event.displayed[3]=1976;
		event.counters[0]=seq;event.counters[1]=seq-1;event.counters[2]=seq-2;
		event.counters[3]=seq+4;event.counters[4]=250881192120ull;event.flags=64;
		return event;
	}
	bool SubmitIncidentAccepted(AnalysisDiagnosticTrace& trace,const AnalysisDiagnosticRecordV1& event,uint32_t timeoutMs=2000) {
		const auto initial=trace.Status().autoFramingTriggered;const auto deadline=GetTickCount64()+timeoutMs;
		while(GetTickCount64()<deadline) {trace.Submit(event);if(trace.Status().autoFramingTriggered>initial)return true;Sleep(5);}return false;
	}

	bool WaitForWriter(AnalysisDiagnosticTrace& trace, uint32_t timeoutMs = 2000)
	{
		const uint64_t deadline = GetTickCount64() + timeoutMs;
		while (GetTickCount64() < deadline)
		{
			const AnalysisDiagnosticTraceStatus status = trace.Status();
			if (!status.recording && !status.captureWriting)
				return true;
			Sleep(5);
		}
		return false;
	}

	std::string CapturePath(const AnalysisDiagnosticTrace& trace)
	{
		const auto status = trace.Status();
		return status.outputPath;
	}
}

namespace Tests
{
	TEST_CLASS(AnalysisDiagnosticTraceTests)
	{
	public:

        TEST_METHOD(SubmittedSubtitleGapIdentifiesActualMissingSourceAndSeparatesCueChanges) {
            using namespace SubtitleSubmission;
            auto make=[](uint64_t seq,uint64_t cue) {
                Entry e;
                e.geometry.context.sourceGeneration=4;e.geometry.submitted=true;
                e.geometry.currentSource=seq;e.geometry.selectedSource=seq;
                e.identity.transportGeneration=4;e.identity.acceptedSequence=seq;
                e.identity.sourceFrameNumber=100+seq;e.identity.captureTimestamp=1000*seq;
                e.layerSource=cue?seq:0;e.decision.cue=cue;e.decision.accepted=cue!=0;
                e.serial=seq;e.presentId=seq+10;
                return e;
            };
            for(int variant=0;variant<10;++variant) {
                History history;
                auto first=make(350,8),blank=make(351,0),last=make(352,variant?9:8);
                blank.decision.pendingVerified=true;
                const auto r=Record(blank,nullptr);
                Assert::IsTrue(!std::strcmp(r.reason,"pending-rejected") && !(r.flags&64));
                if(variant==2)last.geometry.context.policyGeneration++;
                if(variant==3)blank.geometry.discontinuity=true;
                if(variant==4)blank.geometry.selectedSource=350;
                if(variant==5)last.serial++;
                if(variant==6)blank.layerSource=350;
                if(variant==7)last.geometry.context.viewportEpoch++;
                if(variant==8)blank.geometry.submitted=false;
                if(variant==9)last.identity.sourceFrameNumber++;
                FramingIncident::Result change;
                ActivePictureFrameIdentity missing;
                Assert::IsFalse(history.Observe(first,change,missing));
                Assert::IsFalse(history.Observe(blank,change,missing));
                Assert::IsTrue(history.Observe(last,change,missing)==(variant<2));
                if(variant<2) {
                    Assert::IsTrue(missing.acceptedSequence==351 && missing.sourceFrameNumber==451);
                    Assert::IsTrue(change.reasons==(variant?32u:16u));
                    FramingIncident::EventInput input;
                    input.currentIdentity=input.selectedIdentity=missing;
                    const auto event=FramingIncident::MakeEvent(change,input);
                    Assert::IsTrue(event.counters[1]==351 && event.counters[2]==350 && event.counters[3]==451);
                }
            }
        }

        TEST_METHOD(AutoFramingDisabledDoesNotStartCapture) {
            TraceFixture fixture(false,200);Assert::IsTrue(WaitForReady(*fixture.trace));
            fixture.trace->Submit(FramingEvent());Sleep(30);
            const auto status=fixture.trace->Status();
            Assert::IsFalse(status.recording);Assert::AreEqual<uint64_t>(0,status.autoFramingTriggered);
            Assert::IsTrue(CapturePath(*fixture.trace).empty());
        }
        TEST_METHOD(ActualPartialShrinkMapsToPersistedAssociatedIncident) {
            TraceFixture fixture(false,1000);Assert::IsTrue(WaitForReady(*fixture.trace));
            fixture.trace->SetAutoFramingCapture(true,false);
            fixture.trace->Submit(Event("geometry-before-incident"));
            FramingIncident::Detector detector;FramingIncident::Sample before;
            before.submitted=true;before.context={1,2,3,4,5,6,7,8};before.currentSource=10844;before.selectedSource=10841;
            before.source={28,274,3810,1884};before.target={0.4f,137,1999.6f,988};
            before.nativeAvailable=true;before.nativeBounds={0,274,3840,1884};
            Assert::IsFalse(detector.Observe(before).triggered);
            auto after=before;after.currentSource=10845;after.selectedSource=10842;
            after.source={0,148,3840,1976};after.target={106.1f,137,1893.9f,988};
            const auto change=detector.Observe(after);Assert::IsTrue(change.triggered);
            FramingIncident::EventInput input;input.currentIdentity.transportGeneration=1;
            input.currentIdentity.acceptedSequence=10845;input.currentIdentity.sourceFrameNumber=10850;
            input.currentIdentity.captureTimestamp=250881358960ull;input.currentIdentity.viewportGeneration=2;
            input.currentIdentity.sourceFormatGeneration=3;input.currentIdentity.analysisDomainKey=4;
            input.currentIdentity.rendererGeneration=5;input.selectedIdentity=input.currentIdentity;
            input.selectedIdentity.acceptedSequence=10842;input.selectedIdentity.sourceFrameNumber=10847;
            input.selectedIdentity.captureTimestamp=250881233830ull;input.policyGeneration=6;input.continuityGeneration=7;
            input.width=3840;input.height=2160;input.temporal=true;input.currentPts=2.0;input.outputPts=2.1;input.selectedPts=1.9;
            const auto event=FramingIncident::MakeEvent(change,input);
            Assert::AreEqual<uint64_t>(10845,event.acceptedSequence);
            Assert::AreEqual<uint64_t>(10842,event.counters[1]);
            Assert::IsTrue((event.flags&64u)!=0);
            Assert::IsTrue((event.flags&256u)!=0);
            Assert::IsFalse((event.flags&512u)!=0,L"Unavailable observation cannot be treated as geometry.");
            auto availableObservation=input;availableObservation.observationAvailable=true;
            Assert::IsTrue((FramingIncident::MakeEvent(change,availableObservation).flags&512u)!=0);
            auto mismatch=input;mismatch.selectedIdentity.viewportGeneration++;
            const auto rejectedSelected=FramingIncident::MakeEvent(change,mismatch);
            Assert::IsFalse((rejectedSelected.flags&64u)!=0);
            Assert::AreEqual<uint64_t>(0,rejectedSelected.counters[3]);
            Assert::AreEqual<uint64_t>(0,rejectedSelected.counters[4]);
            mismatch=input;mismatch.currentIdentity.acceptedSequence++;
            const auto rejectedCurrent=FramingIncident::MakeEvent(change,mismatch);
            Assert::IsFalse((rejectedCurrent.flags&256u)!=0);
            Assert::IsTrue(SubmitIncidentAccepted(*fixture.trace,event));
            const auto path=WaitForCapturePath(*fixture.trace);Assert::IsFalse(path.empty());
            fixture.trace->Submit(Event("geometry-after-incident"));fixture.trace->StopCapture();
            Assert::IsTrue(WaitForWriter(*fixture.trace));
            const auto records=ReadTextFile(path+"\\analysis.jsonl");
            const auto summary=ReadTextFile(path+"\\capture-summary.json");
            Assert::IsTrue(records.find("geometry-before-incident")!=std::string::npos);
            Assert::IsTrue(records.find("possible-framing-incident")!=std::string::npos);
            Assert::IsTrue(records.find("geometry-after-incident")!=std::string::npos);
            Assert::IsTrue(summary.find("\"autoFramingTrigger\":{")!=std::string::npos);
            Assert::IsTrue(summary.find("\"acceptedSequence\":10845")!=std::string::npos);
            Assert::IsTrue(summary.find("\"selectedIdentityValid\":true")!=std::string::npos);
            Assert::IsTrue(summary.find("\"selectedSequence\":10842")!=std::string::npos);
            Assert::IsTrue(summary.find("\"selectedSourceFrameNumber\":10847")!=std::string::npos);
            Assert::IsTrue(summary.find("\"selectedCaptureTimestamp\":250881233830")!=std::string::npos);
            Assert::IsTrue(summary.find("\"baselineSource\":[28,274,3810,1884]")!=std::string::npos);
            Assert::IsTrue(summary.find("\"displayed\":[0,148,3840,1976]")!=std::string::npos);
            Assert::IsTrue(summary.find("\"triggerFramePrebuffered\":false")!=std::string::npos);
        }
        TEST_METHOD(AutoFramingAttachesFirstIncidentToActiveManualCapture) {
            TraceFixture fixture(false,1000);Assert::IsTrue(WaitForReady(*fixture.trace));
            fixture.trace->SetAutoFramingCapture(true,false);
            Assert::IsTrue(fixture.trace->StartCapture(false)==AnalysisDiagnosticCaptureResult::Started);
            const auto path=CapturePath(*fixture.trace);Assert::IsFalse(path.empty());
            Assert::IsTrue(SubmitIncidentAccepted(*fixture.trace,FramingEvent(10842)));
            Assert::IsTrue(SubmitIncidentAccepted(*fixture.trace,FramingEvent(10843)));
            fixture.trace->StopCapture();Assert::IsTrue(WaitForWriter(*fixture.trace));
            const auto summary=ReadTextFile(path+"\\capture-summary.json");
            Assert::IsTrue(summary.find("\"acceptedSequence\":10842")!=std::string::npos,
                L"The first associated event must not be replaced by later incidents.");
            Assert::IsTrue(summary.find("\"automaticCapture\":false")!=std::string::npos);
            const auto status=fixture.trace->Status();
            Assert::IsTrue(status.autoFramingBusy>=1);Assert::IsTrue(status.autoFramingCoalesced>=1);
            Assert::IsTrue(CapturePath(*fixture.trace)==path,L"An active manual capture is not replaced.");
        }
        TEST_METHOD(AutoFramingCooldownRetainsExistingCaptureAndReportsSuppression) {
            TraceFixture fixture(false,1000);Assert::IsTrue(WaitForReady(*fixture.trace));
            fixture.trace->SetAutoFramingCapture(true,false);
            Assert::IsTrue(SubmitIncidentAccepted(*fixture.trace,FramingEvent(10842)));
            const auto first=WaitForCapturePath(*fixture.trace);Assert::IsFalse(first.empty());
            fixture.trace->StopCapture();Assert::IsTrue(WaitForWriter(*fixture.trace));
            Assert::IsTrue(SubmitIncidentAccepted(*fixture.trace,FramingEvent(10900)));
            const auto status=fixture.trace->Status();
            Assert::IsTrue(status.autoFramingCooldown>=1,L"Cooldown suppression must be visible.");
            Assert::IsTrue(CapturePath(*fixture.trace)==first,L"Cooldown must not replace the prior session.");
        }
        TEST_METHOD(AutoFramingFallsBackToMetadataWhenFramesUnavailable) {
            TraceFixture fixture(false,1000);Assert::IsTrue(WaitForReady(*fixture.trace));
            fixture.trace->SetAutoFramingCapture(true,true);
            Assert::IsTrue(SubmitIncidentAccepted(*fixture.trace,FramingEvent()));
            const auto path=WaitForCapturePath(*fixture.trace);Assert::IsFalse(path.empty());
            fixture.trace->StopCapture();Assert::IsTrue(WaitForWriter(*fixture.trace));
            const auto summary=ReadTextFile(path+"\\capture-summary.json");
            Assert::IsTrue(summary.find("\"framesRequested\":true")!=std::string::npos);
            Assert::IsTrue(summary.find("\"framesIncluded\":false")!=std::string::npos);
            Assert::IsTrue(summary.find("producer-frame-unavailable")!=std::string::npos);
            Assert::IsTrue(summary.find("\"triggerFramePrebuffered\":false")!=std::string::npos);
        }


        TEST_METHOD(AutoFramingLimitsFrameCaptureAndReleasesOwner) {
            TraceFixture fixture(true,1000);fixture.trace.reset();
            fixture.options.maxAutoFramingFrames=1;fixture.options.maxAutoFramingFrameBytes=4;
            fixture.options.maxAutoFramingLifetimeFrameBytes=8;
            fixture.trace.reset(new AnalysisDiagnosticTrace(fixture.options));fixture.trace->SetProducerAvailable(true,true);
            Assert::IsTrue(WaitForReady(*fixture.trace));fixture.trace->SetAutoFramingCapture(true,true);
            Assert::IsTrue(SubmitIncidentAccepted(*fixture.trace,FramingEvent()));
            const auto path=WaitForCapturePath(*fixture.trace);Assert::IsFalse(path.empty());
            OwnerCounters counters;OwnerSource owner;
            owner.bytes=std::make_shared<const std::vector<uint8_t>>(std::vector<uint8_t>{1,2,3,4});owner.counters=&counters;
            AnalysisDiagnosticFramePacketV1 frame;frame.data=owner.bytes->data();frame.dataBytes=4;
            frame.width=2;frame.height=2;frame.ownerContext=&owner;frame.retainOwner=RetainOwner;frame.releaseOwner=ReleaseOwner;
            const auto deadline=GetTickCount64()+1500;
            while(counters.retained.load()<1 && GetTickCount64()<deadline) {fixture.trace->SubmitFrame(frame);Sleep(5);}
            Assert::AreEqual(1,counters.retained.load(),L"The first post-start frame should be accepted.");
            while(fixture.trace->Status().framesWritten<1 && GetTickCount64()<deadline)Sleep(5);
            Assert::AreEqual<uint64_t>(1,fixture.trace->Status().framesWritten);
            const auto dropped=fixture.trace->Status().droppedFrames;
            while(fixture.trace->Status().droppedFrames==dropped && GetTickCount64()<deadline) {fixture.trace->SubmitFrame(frame);Sleep(5);}
            Assert::IsTrue(fixture.trace->Status().droppedFrames>dropped,L"The additional frame must be skipped at the auto cap.");
            fixture.trace->StopCapture();Assert::IsTrue(WaitForWriter(*fixture.trace));
            const auto summary=ReadTextFile(path+"\\capture-summary.json");
            Assert::IsTrue(summary.find("\"automaticCapture\":true")!=std::string::npos);
            Assert::IsTrue(summary.find("\"autoFrameLimitsApply\":true")!=std::string::npos);
            Assert::IsTrue(summary.find("\"autoFrameCaptureLimitHit\":true")!=std::string::npos);
            Assert::IsTrue(summary.find("\"maxAutoFramingFrames\":1")!=std::string::npos);
            Assert::IsTrue(summary.find("\"maxAutoFramingFrameBytes\":4")!=std::string::npos);
            Assert::IsTrue(summary.find("\"maxAutoFramingLifetimeFrameBytes\":8")!=std::string::npos);
            Assert::IsTrue(summary.find("\"framesWritten\":1")!=std::string::npos);
            Assert::IsTrue(summary.find("\"triggerFramePrebuffered\":false")!=std::string::npos);
            Assert::AreEqual(1,counters.retained.load());Assert::AreEqual(1,counters.released.load());
        }
        TEST_METHOD(ManualFrameCaptureIsNotReducedByAutomaticFrameCap) {
            TraceFixture fixture(true,1000);fixture.trace.reset();
            fixture.options.maxAutoFramingFrames=1;fixture.options.maxAutoFramingFrameBytes=4;
            fixture.options.maxAutoFramingLifetimeFrameBytes=4;
            fixture.trace.reset(new AnalysisDiagnosticTrace(fixture.options));fixture.trace->SetProducerAvailable(true,true);
            Assert::IsTrue(WaitForReady(*fixture.trace));fixture.trace->SetAutoFramingCapture(true,true);
            Assert::IsTrue(fixture.trace->StartCapture(true)==AnalysisDiagnosticCaptureResult::Started);
            const auto path=CapturePath(*fixture.trace);Assert::IsTrue(SubmitIncidentAccepted(*fixture.trace,FramingEvent()));
            OwnerCounters counters;OwnerSource owner;
            owner.bytes=std::make_shared<const std::vector<uint8_t>>(std::vector<uint8_t>{1,2,3,4});owner.counters=&counters;
            AnalysisDiagnosticFramePacketV1 frame;frame.data=owner.bytes->data();frame.dataBytes=4;
            frame.width=2;frame.height=2;frame.ownerContext=&owner;frame.retainOwner=RetainOwner;frame.releaseOwner=ReleaseOwner;
            const auto deadline=GetTickCount64()+1500;
            while(counters.retained.load()<1 && GetTickCount64()<deadline) {fixture.trace->SubmitFrame(frame);Sleep(5);}
            Assert::AreEqual(1,counters.retained.load());
            while(fixture.trace->Status().framesWritten<1 && GetTickCount64()<deadline)Sleep(5);
            while(counters.retained.load()<2 && GetTickCount64()<deadline) {fixture.trace->SubmitFrame(frame);Sleep(5);}
            Assert::AreEqual(2,counters.retained.load(),L"The incident must not impose automatic frame limits on the manual capture.");
            fixture.trace->StopCapture();Assert::IsTrue(WaitForWriter(*fixture.trace));
            const auto summary=ReadTextFile(path+"\\capture-summary.json");
            Assert::IsTrue(summary.find("\"automaticCapture\":false")!=std::string::npos);
            Assert::IsTrue(summary.find("\"autoFrameLimitsApply\":false")!=std::string::npos);
            Assert::IsTrue(summary.find("\"autoFrameCaptureLimitHit\":false")!=std::string::npos);
            Assert::IsTrue(summary.find("\"framesWritten\":2")!=std::string::npos);
            Assert::AreEqual(2,counters.released.load());
        }
        TEST_METHOD(UnlimitedAutoSessionsCanStartAgainAfterCooldownWhenConfigured) {
            TraceFixture fixture(false,1000);fixture.trace.reset();
            fixture.options.autoFramingCooldownMs=0;fixture.options.maxAutoFramingCaptures=0;
            fixture.trace.reset(new AnalysisDiagnosticTrace(fixture.options));fixture.trace->SetProducerAvailable(true,false);
            Assert::IsTrue(WaitForReady(*fixture.trace));fixture.trace->SetAutoFramingCapture(true,false);
            Assert::IsTrue(SubmitIncidentAccepted(*fixture.trace,FramingEvent(10842)));
            const auto first=WaitForCapturePath(*fixture.trace);Assert::IsFalse(first.empty());
            fixture.trace->StopCapture();Assert::IsTrue(WaitForWriter(*fixture.trace));
            Assert::IsTrue(SubmitIncidentAccepted(*fixture.trace,FramingEvent(11000)));
            const auto deadline=GetTickCount64()+2000;std::string second;
            while(GetTickCount64()<deadline) {second=CapturePath(*fixture.trace);if(!second.empty() && second!=first)break;Sleep(5);}
            Assert::IsFalse(second.empty());Assert::IsTrue(second!=first,L"Later incidents need distinct findable capture directories.");
            fixture.trace->StopCapture();Assert::IsTrue(WaitForWriter(*fixture.trace));
            Assert::IsTrue(ReadTextFile(first+"\\capture-summary.json").find("\"acceptedSequence\":10842")!=std::string::npos);
            Assert::IsTrue(ReadTextFile(second+"\\capture-summary.json").find("\"acceptedSequence\":11000")!=std::string::npos);
        }


        TEST_METHOD(AutomaticFrameBudgetExhaustionContinuesWithMetadata) {
            TraceFixture fixture(true,1000);fixture.trace.reset();
            fixture.options.autoFramingCooldownMs=0;fixture.options.maxAutoFramingFrames=8;
            fixture.options.maxAutoFramingFrameBytes=32;fixture.options.maxAutoFramingLifetimeFrameBytes=4;
            fixture.trace.reset(new AnalysisDiagnosticTrace(fixture.options));fixture.trace->SetProducerAvailable(true,true);
            Assert::IsTrue(WaitForReady(*fixture.trace));fixture.trace->SetAutoFramingCapture(true,true);
            Assert::IsTrue(SubmitIncidentAccepted(*fixture.trace,FramingEvent(10842)));
            const auto first=WaitForCapturePath(*fixture.trace);Assert::IsFalse(first.empty());
            OwnerCounters counters;OwnerSource owner;
            owner.bytes=std::make_shared<const std::vector<uint8_t>>(std::vector<uint8_t>{1,2,3,4});owner.counters=&counters;
            AnalysisDiagnosticFramePacketV1 frame;frame.data=owner.bytes->data();frame.dataBytes=4;
            frame.width=2;frame.height=2;frame.ownerContext=&owner;frame.retainOwner=RetainOwner;frame.releaseOwner=ReleaseOwner;
            const auto deadline=GetTickCount64()+1500;
            while(counters.retained.load()<1 && GetTickCount64()<deadline) {fixture.trace->SubmitFrame(frame);Sleep(5);}
            Assert::AreEqual(1,counters.retained.load());
            fixture.trace->StopCapture();Assert::IsTrue(WaitForWriter(*fixture.trace));
            Assert::IsTrue(SubmitIncidentAccepted(*fixture.trace,FramingEvent(10900)));
            const auto secondDeadline=GetTickCount64()+2000;std::string second;
            while(GetTickCount64()<secondDeadline) {second=CapturePath(*fixture.trace);if(!second.empty() && second!=first)break;Sleep(5);}
            Assert::IsTrue(!second.empty() && second!=first);
            fixture.trace->StopCapture();Assert::IsTrue(WaitForWriter(*fixture.trace));
            const auto summary=ReadTextFile(second+"\\capture-summary.json");
            Assert::IsTrue(summary.find("\"framesRequested\":true")!=std::string::npos);
            Assert::IsTrue(summary.find("\"framesIncluded\":false")!=std::string::npos);
            Assert::IsTrue(summary.find("\"autoFrameBudgetReached\":true")!=std::string::npos);
            Assert::IsTrue(summary.find("process-frame-budget")!=std::string::npos);
            Assert::IsTrue(summary.find("\"acceptedSequence\":10900")!=std::string::npos);
        }
        TEST_METHOD(ConfiguredAutomaticCountLimitReportsSuppressedIncident) {
            TraceFixture fixture(false,1000);fixture.trace.reset();
            fixture.options.autoFramingCooldownMs=0;fixture.options.maxAutoFramingCaptures=1;
            fixture.trace.reset(new AnalysisDiagnosticTrace(fixture.options));fixture.trace->SetProducerAvailable(true,false);
            Assert::IsTrue(WaitForReady(*fixture.trace));fixture.trace->SetAutoFramingCapture(true,false);
            Assert::IsTrue(SubmitIncidentAccepted(*fixture.trace,FramingEvent(10842)));
            const auto first=WaitForCapturePath(*fixture.trace);Assert::IsFalse(first.empty());
            fixture.trace->StopCapture();Assert::IsTrue(WaitForWriter(*fixture.trace));
            Assert::IsTrue(SubmitIncidentAccepted(*fixture.trace,FramingEvent(10900)));
            Assert::IsTrue(fixture.trace->Status().autoFramingLimit>=1);
            Assert::IsTrue(CapturePath(*fixture.trace)==first);
        }


        TEST_METHOD(AutomaticCaptureReservesRecordsForAfterIncident) {
            TraceFixture fixture(false,1000);fixture.trace.reset();
            fixture.options.maxAutoFramingRecords=4;
            fixture.trace.reset(new AnalysisDiagnosticTrace(fixture.options));fixture.trace->SetProducerAvailable(true,false);
            Assert::IsTrue(WaitForReady(*fixture.trace));fixture.trace->SetAutoFramingCapture(true,false);
            for(int i=0;i<12;++i)fixture.trace->Submit(Event("saturated-preroll"));
            Assert::IsTrue(SubmitIncidentAccepted(*fixture.trace,FramingEvent(10842)));
            const auto path=WaitForCapturePath(*fixture.trace);Assert::IsFalse(path.empty());
            for(const char* reason:{"post-incident-one","post-incident-two"}) {
                const auto deadline=GetTickCount64()+1000;
                while(GetTickCount64()<deadline) {
                    const auto before=fixture.trace->Status().droppedRecords;
                    fixture.trace->Submit(Event(reason));
                    if(fixture.trace->Status().droppedRecords==before)break;
                    Sleep(5);
                }
            }
            fixture.trace->StopCapture();Assert::IsTrue(WaitForWriter(*fixture.trace));
            const auto records=ReadTextFile(path+"\\analysis.jsonl");
            const auto summary=ReadTextFile(path+"\\capture-summary.json");
            Assert::IsTrue(records.find("post-incident-one")!=std::string::npos);
            Assert::IsTrue(records.find("post-incident-two")!=std::string::npos);
            Assert::IsTrue(summary.find("\"acceptedSequence\":10842")!=std::string::npos,
                L"The trigger stays associated even when pre-roll is trimmed.");
            Assert::IsTrue(fixture.trace->Status().recordsWritten<=4,L"Automatic record budget is a hard cap.");
        }


        TEST_METHOD(AutomaticIncidentRecordsDiskGuardFailureWithoutCreatingCapture) {
            TraceFixture fixture(false,1000);fixture.trace.reset();
            fixture.options.minAutoFramingFreeBytes=(std::numeric_limits<uint64_t>::max)();
            fixture.trace.reset(new AnalysisDiagnosticTrace(fixture.options));fixture.trace->SetProducerAvailable(true,false);
            Assert::IsTrue(WaitForReady(*fixture.trace));fixture.trace->SetAutoFramingCapture(true,false);
            Assert::IsTrue(SubmitIncidentAccepted(*fixture.trace,FramingEvent()));
            const auto deadline=GetTickCount64()+2000;
            while(fixture.trace->Status().autoFramingDiskGuardFailures==0 && GetTickCount64()<deadline)Sleep(5);
            const auto status=fixture.trace->Status();
            Assert::IsTrue(status.autoFramingDiskGuardFailures>=1);
            Assert::IsTrue(status.autoFramingStartFailures>=1);
            Assert::IsFalse(status.recording);Assert::IsTrue(CapturePath(*fixture.trace).empty());
        }
        TEST_METHOD(AutomaticIncidentUsesMetadataWhenFrameDiskReserveIsInsufficient) {
            TraceFixture fixture(true,1000);fixture.trace.reset();
            ULARGE_INTEGER freeBytes{};const auto root=TempDirectory();
            Assert::IsTrue(GetDiskFreeSpaceExA(root.c_str(),&freeBytes,nullptr,nullptr)!=0);
            const uint64_t oneGiB=1024ull*1024ull*1024ull;
            Assert::IsTrue(freeBytes.QuadPart>2*oneGiB,L"Fixture requires at least 2 GiB free to set a deterministic reserve.");
            fixture.options.minAutoFramingFreeBytes=freeBytes.QuadPart-oneGiB;
            fixture.options.autoFramingMetadataReserveBytes=128ull*1024ull*1024ull;
            fixture.options.maxAutoFramingFrameBytes=2*oneGiB;
            fixture.trace.reset(new AnalysisDiagnosticTrace(fixture.options));fixture.trace->SetProducerAvailable(true,true);
            Assert::IsTrue(WaitForReady(*fixture.trace));fixture.trace->SetAutoFramingCapture(true,true);
            Assert::IsTrue(SubmitIncidentAccepted(*fixture.trace,FramingEvent()));
            const auto path=WaitForCapturePath(*fixture.trace);Assert::IsFalse(path.empty());
            fixture.trace->StopCapture();Assert::IsTrue(WaitForWriter(*fixture.trace));
            const auto summary=ReadTextFile(path+"\\capture-summary.json");
            Assert::IsTrue(summary.find("\"framesRequested\":true")!=std::string::npos);
            Assert::IsTrue(summary.find("\"framesIncluded\":false")!=std::string::npos);
            Assert::IsTrue(summary.find("insufficient-disk-reserve")!=std::string::npos);
        }


        TEST_METHOD(AnalysisTraceOwnerPoolSaturatesImmediatelyAndReleasesSource) {
            AnalysisTraceOwnerTokenPool pool;
            auto pixels=std::make_shared<const std::vector<uint8_t>>(std::vector<uint8_t>{1,2,3,4});
            std::shared_ptr<const void> owner=pixels;std::weak_ptr<const void> weak=owner;
            std::array<void*,AnalysisTraceOwnerTokenPool::Capacity> tokens{};
            for(auto& token:tokens) {token=pool.TryRetain(owner);Assert::IsTrue(token!=nullptr);}
            Assert::IsTrue(pool.TryRetain(owner)==nullptr,L"A full pool must skip instead of waiting or allocating.");
            pixels.reset();owner.reset();Assert::IsFalse(weak.expired(),L"Queued ownership keeps source bytes valid.");
            for(size_t i=0;i<tokens.size()-1;++i)AnalysisTraceOwnerTokenPool::Release(tokens[i]);
            Assert::IsFalse(weak.expired());
            AnalysisTraceOwnerTokenPool::Release(tokens.back());
            Assert::IsTrue(weak.expired(),L"The last writer release must release the source.");
            std::shared_ptr<const void> none;Assert::IsTrue(pool.TryRetain(none)==nullptr);
        }
        TEST_METHOD(AnalysisTraceOwnerPoolHandlesConcurrentClaimsWithoutWaiting) {
            AnalysisTraceOwnerTokenPool pool;auto pixels=std::make_shared<const std::vector<uint8_t>>(4,7);
            std::shared_ptr<const void> owner=pixels;std::atomic<int> ready{0},finished{0},accepted{0};
            std::atomic<bool> start{false},release{false};std::array<std::thread,8> threads;
            for(auto& thread:threads)thread=std::thread([&] {
                ready.fetch_add(1);while(!start.load())std::this_thread::yield();
                void* token=pool.TryRetain(owner);if(token)accepted.fetch_add(1);finished.fetch_add(1);
                while(!release.load())std::this_thread::yield();AnalysisTraceOwnerTokenPool::Release(token);
            });
            const auto deadline=GetTickCount64()+3000;
            while(ready.load()!=8 && GetTickCount64()<deadline)Sleep(1);
            const bool allReady=ready.load()==8;start.store(true);
            while(finished.load()!=8 && GetTickCount64()<deadline)Sleep(1);
            const bool allFinished=finished.load()==8;const int acceptedCount=accepted.load();
            release.store(true);for(auto& thread:threads)thread.join();
            Assert::IsTrue(allReady && allFinished,L"Pool claim must complete even while accepted owners are retained.");
            Assert::AreEqual<int>(static_cast<int>(AnalysisTraceOwnerTokenPool::Capacity),acceptedCount);
            std::array<void*,AnalysisTraceOwnerTokenPool::Capacity> again{};
            for(auto& token:again) {token=pool.TryRetain(owner);Assert::IsTrue(token!=nullptr);}
            for(auto token:again)AnalysisTraceOwnerTokenPool::Release(token);
        }
        TEST_METHOD(FullProcessOwnerPoolDropsDiagnosticFrameAndRecovers) {
            InitializeAnalysisTraceOwnerPool();TraceFixture fixture(true,1000);
            Assert::IsTrue(WaitForReady(*fixture.trace));
            Assert::IsTrue(fixture.trace->StartCapture(true)==AnalysisDiagnosticCaptureResult::Started);
            auto pixels=std::make_shared<const std::vector<uint8_t>>(std::vector<uint8_t>{1,2,3,4});
            std::shared_ptr<const void> owner=pixels;
            struct HeldTokens {
                std::array<void*,AnalysisTraceOwnerTokenPool::Capacity> values{};
                ~HeldTokens() { for(auto token:values) ReleaseAnalysisTraceOwner(token); }
            } held;
            for(auto& token:held.values) {token=RetainAnalysisTraceOwner(&owner);Assert::IsTrue(token!=nullptr);}
            AnalysisDiagnosticFramePacketV1 frame;frame.data=pixels->data();frame.dataBytes=4;frame.width=2;frame.height=2;
            frame.ownerContext=&owner;frame.retainOwner=RetainAnalysisTraceOwner;frame.releaseOwner=ReleaseAnalysisTraceOwner;
            const auto before=fixture.trace->Status().droppedFrames;fixture.trace->SubmitFrame(frame);
            Assert::IsTrue(fixture.trace->Status().droppedFrames>before,L"Diagnostic frame must be dropped when tokens are exhausted.");
            ReleaseAnalysisTraceOwner(held.values[0]);held.values[0]=nullptr;
            const auto deadline=GetTickCount64()+1500;
            while(fixture.trace->Status().framesWritten==0 && GetTickCount64()<deadline) {fixture.trace->SubmitFrame(frame);Sleep(5);}
            fixture.trace->StopCapture();Assert::IsTrue(WaitForWriter(*fixture.trace));
            Assert::IsTrue(fixture.trace->Status().framesWritten>=1,L"Capture must recover when a token is available.");
        }


        TEST_METHOD(AutomaticFrameRemainderIsMarkedExhaustedAndManualRemainsAvailable) {
            TraceFixture fixture(true,1000);fixture.trace.reset();
            fixture.options.autoFramingCooldownMs=0;fixture.options.maxAutoFramingFrames=8;
            fixture.options.maxAutoFramingFrameBytes=32;fixture.options.maxAutoFramingLifetimeFrameBytes=10;
            fixture.trace.reset(new AnalysisDiagnosticTrace(fixture.options));fixture.trace->SetProducerAvailable(true,true);
            Assert::IsTrue(WaitForReady(*fixture.trace));fixture.trace->SetAutoFramingCapture(true,true);
            Assert::IsTrue(SubmitIncidentAccepted(*fixture.trace,FramingEvent(10842)));
            const auto first=WaitForCapturePath(*fixture.trace);Assert::IsFalse(first.empty());
            OwnerCounters counters;OwnerSource owner;
            owner.bytes=std::make_shared<const std::vector<uint8_t>>(std::vector<uint8_t>{1,2,3,4,5,6});owner.counters=&counters;
            AnalysisDiagnosticFramePacketV1 frame;frame.data=owner.bytes->data();frame.dataBytes=6;
            frame.width=2;frame.height=2;frame.ownerContext=&owner;frame.retainOwner=RetainOwner;frame.releaseOwner=ReleaseOwner;
            const auto deadline=GetTickCount64()+1500;
            while(counters.retained.load()<1 && GetTickCount64()<deadline) {fixture.trace->SubmitFrame(frame);Sleep(5);}
            Assert::AreEqual(1,counters.retained.load());
            while(fixture.trace->Status().autoFramingFrameBudgetExhausted==0 && GetTickCount64()<deadline) {
                fixture.trace->SubmitFrame(frame);Sleep(5);
            }
            Assert::IsTrue(fixture.trace->Status().autoFramingFrameBudgetExhausted>=1,
                L"The next frame does not fit the four-byte remainder.");
            fixture.trace->StopCapture();Assert::IsTrue(WaitForWriter(*fixture.trace));
            Assert::IsTrue(SubmitIncidentAccepted(*fixture.trace,FramingEvent(10900)));
            const auto secondDeadline=GetTickCount64()+2000;std::string second;
            while(GetTickCount64()<secondDeadline) {second=CapturePath(*fixture.trace);if(!second.empty() && second!=first)break;Sleep(5);}
            Assert::IsTrue(!second.empty() && second!=first);
            fixture.trace->StopCapture();Assert::IsTrue(WaitForWriter(*fixture.trace));
            const auto summary=ReadTextFile(second+"\\capture-summary.json");
            Assert::IsTrue(summary.find("\"framesRequested\":true")!=std::string::npos);
            Assert::IsTrue(summary.find("\"framesIncluded\":false")!=std::string::npos);
            Assert::IsTrue(summary.find("process-frame-budget")!=std::string::npos);
            Assert::IsTrue(fixture.trace->StartCapture(true)==AnalysisDiagnosticCaptureResult::Started,
                L"The automatic frame budget must not block a later manual frame capture.");
            const int priorRetained=counters.retained.load();const auto manualDeadline=GetTickCount64()+1500;
            while(counters.retained.load()==priorRetained && GetTickCount64()<manualDeadline) {fixture.trace->SubmitFrame(frame);Sleep(5);}
            Assert::AreEqual(priorRetained+1,counters.retained.load());
            fixture.trace->StopCapture();Assert::IsTrue(WaitForWriter(*fixture.trace));
            Assert::AreEqual(counters.retained.load(),counters.released.load());
        }


        TEST_METHOD(RecordedSmallOscillationPersistsPerEdgeAssociation) {
            TraceFixture fixture(false,1000);Assert::IsTrue(WaitForReady(*fixture.trace));
            fixture.trace->SetAutoFramingCapture(true,false);
            FramingIncident::Detector detector;FramingIncident::Sample a;
            a.submitted=true;a.context={1,2,3,4,5,6,7,8};a.currentSource=17059;a.selectedSource=17059;
            a.source={0,272,3840,1886};a.target={0,137,2000,988};
            a.nativeAvailable=true;a.nativeBounds={0,276,3840,1884};
            Assert::IsFalse(detector.Observe(a).triggered);
            auto b=a;b.currentSource=17063;b.selectedSource=17063;b.source={0,276,3840,1884};
            Assert::IsFalse(detector.Observe(b).triggered);
            auto c=a;c.currentSource=17070;c.selectedSource=17070;c.source={0,272,3840,1888};
            const auto change=detector.Observe(c);Assert::IsTrue(change.triggered);
            Assert::IsTrue((change.oscillationEdges&2u)!=0,L"Top returned even though the bottom moved independently.");
            FramingIncident::EventInput input;input.currentIdentity.transportGeneration=1;
            input.currentIdentity.acceptedSequence=17070;input.currentIdentity.sourceFrameNumber=17075;
            input.currentIdentity.captureTimestamp=250881358960ull;input.currentIdentity.viewportGeneration=2;
            input.currentIdentity.sourceFormatGeneration=3;input.currentIdentity.analysisDomainKey=4;
            input.currentIdentity.rendererGeneration=5;input.selectedIdentity=input.currentIdentity;
            input.policyGeneration=6;input.continuityGeneration=7;input.width=3840;input.height=2160;
            const auto event=FramingIncident::MakeEvent(change,input);
            Assert::AreEqual<uint64_t>(17063,event.counters[2]);
            Assert::AreEqual(2.0,event.metrics[11],0.001);
            Assert::AreEqual(2.0,event.metrics[20],0.001);
            Assert::IsTrue(SubmitIncidentAccepted(*fixture.trace,event));
            const auto path=WaitForCapturePath(*fixture.trace);Assert::IsFalse(path.empty());
            fixture.trace->StopCapture();Assert::IsTrue(WaitForWriter(*fixture.trace));
            const auto summary=ReadTextFile(path+"\\capture-summary.json");
            Assert::IsTrue(summary.find("small-source-geometry-oscillation")!=std::string::npos);
            Assert::IsTrue(summary.find("\"oscillationSamples\":2")!=std::string::npos);
            Assert::IsTrue(summary.find("\"oscillationEdges\":2")!=std::string::npos);
            Assert::IsTrue(summary.find("\"oscillationInitialSource\":[0,272,3840,1886]")!=std::string::npos);
            Assert::IsTrue(summary.find("\"baselineSource\":[0,276,3840,1884]")!=std::string::npos);
            Assert::IsTrue(summary.find("\"displayed\":[0,272,3840,1888]")!=std::string::npos);
            Assert::IsTrue(summary.find("\"acceptedSequence\":17070")!=std::string::npos);
        }

        TEST_METHOD(ManualDolbySampleKeepsFirstCompleteBody)
		{
			TraceFixture fixture(false, 1000);
			const uint8_t bytes[] = { 0, 5, 255 };
			Assert::IsTrue(fixture.trace->StartCapture(false, true) == AnalysisDiagnosticCaptureResult::Started);
			for (int i = 0; i < 10; ++i)
				fixture.trace->TrySampleDolbyBody(42, bytes, sizeof(bytes));
			fixture.trace->TrySampleDolbyBody(43, bytes, 1);
			fixture.trace->StopCapture();
			Assert::IsTrue(WaitForWriter(*fixture.trace));
			std::ifstream input(CapturePath(*fixture.trace) + "\\capture-summary.json");
			std::string json((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
			Assert::IsTrue(json.find("\"sourceFrameCounter\":42,\"declaredBytes\":3,\"bodyHex\":\"0005ff\"") != std::string::npos);
		}

        TEST_METHOD(LegacyRasterQueueRespectsFramingCaptureOwnership) {
            using AnalysisDiagnosticScheduling::MayQueueLegacyRaster;
            Assert::IsTrue(MayQueueLegacyRaster(false,false,false,false,false),
                L"Legacy raster capture remains available without another incident.");
            Assert::IsFalse(MayQueueLegacyRaster(true,false,false,false,false),
                L"A pending framing event already schedules the overlapping output.");
            Assert::IsFalse(MayQueueLegacyRaster(false,true,true,false,false),
                L"A requested capture already owns the framing incident.");
            Assert::IsTrue(MayQueueLegacyRaster(false,true,false,false,false),
                L"A stopped unrelated request must not suppress a new raster incident.");
            Assert::IsFalse(MayQueueLegacyRaster(false,false,false,true,false));
            Assert::IsFalse(MayQueueLegacyRaster(false,false,false,false,true));
        }
        TEST_METHOD(FramingAndRasterForOneOutputDoNotStartSecondCapture) {
            TraceFixture fixture(false,1000);Assert::IsTrue(WaitForReady(*fixture.trace));
            fixture.trace->SetAutoFramingCapture(true,false);
            fixture.trace->SetAutoRasterCapture(true);
            const auto framing=FramingEvent(10842);
            Assert::IsTrue(SubmitIncidentAccepted(*fixture.trace,framing));
            auto raster=framing;
            strncpy_s(raster.stage,"auto-raster-incident",_TRUNCATE);
            strncpy_s(raster.reason,"trusted-picture-full-raster-submitted",_TRUNCATE);
            const auto deadline=GetTickCount64()+1500;bool submitted=false;
            while(GetTickCount64()<deadline) {
                const auto dropped=fixture.trace->Status().droppedRecords;
                fixture.trace->Submit(raster);
                if(fixture.trace->Status().droppedRecords==dropped) {submitted=true;break;}
                Sleep(5);
            }
            Assert::IsTrue(submitted,L"The raster observation must be admitted for this test.");
            const auto path=WaitForCapturePath(*fixture.trace);Assert::IsFalse(path.empty());
            fixture.trace->StopCapture();Assert::IsTrue(WaitForWriter(*fixture.trace));
            Sleep(100);const auto later=fixture.trace->Status();
            Assert::IsFalse(later.recording,L"An overlapping raster event must not begin another session.");
            Assert::IsFalse(later.captureWriting);
            Assert::IsTrue(CapturePath(*fixture.trace)==path,L"No new capture path should replace the first incident.");
            const auto records=ReadTextFile(path+"\\analysis.jsonl");
            const auto summary=ReadTextFile(path+"\\capture-summary.json");
            Assert::IsTrue(records.find("possible-framing-incident")!=std::string::npos);
            Assert::IsTrue(records.find("auto-raster-incident")!=std::string::npos);
            Assert::IsTrue(summary.find("\"acceptedSequence\":10842")!=std::string::npos);
        }

        TEST_METHOD(LegacyRasterPendingCoalescesOnlyWhenFramingIsAccepted) {
            using AnalysisDiagnosticScheduling::ShouldCoalesceLegacyRaster;
            Assert::IsTrue(ShouldCoalesceLegacyRaster(true,true,false,false),L"A scheduled framing capture absorbs pending raster.");
            Assert::IsTrue(ShouldCoalesceLegacyRaster(true,false,true,false),L"An active capture absorbs pending raster.");
            Assert::IsTrue(ShouldCoalesceLegacyRaster(true,false,false,true),L"A requested capture absorbs pending raster.");
            Assert::IsFalse(ShouldCoalesceLegacyRaster(true,false,false,false),L"Cooldown, limits or busy-writer suppression must preserve legacy pending.");
            Assert::IsFalse(ShouldCoalesceLegacyRaster(false,true,true,true));
        }
        TEST_METHOD(RasterThenFramingForOneOutputShareOneCapture) {
            TraceFixture fixture(false,1000);Assert::IsTrue(WaitForReady(*fixture.trace));
            fixture.trace->SetAutoFramingCapture(true,false);fixture.trace->SetAutoRasterCapture(true);
            const auto framing=FramingEvent(10842);auto raster=framing;
            strncpy_s(raster.stage,"auto-raster-incident",_TRUNCATE);
            strncpy_s(raster.reason,"trusted-picture-full-raster-submitted",_TRUNCATE);
            const auto deadline=GetTickCount64()+1500;bool submitted=false;
            while(GetTickCount64()<deadline) {
                const auto dropped=fixture.trace->Status().droppedRecords;fixture.trace->Submit(raster);
                if(fixture.trace->Status().droppedRecords==dropped) {submitted=true;break;}Sleep(5);
            }
            Assert::IsTrue(submitted);Assert::IsTrue(SubmitIncidentAccepted(*fixture.trace,framing));
            const auto path=WaitForCapturePath(*fixture.trace);Assert::IsFalse(path.empty());
            fixture.trace->StopCapture();Assert::IsTrue(WaitForWriter(*fixture.trace));Sleep(100);
            const auto later=fixture.trace->Status();Assert::IsFalse(later.recording);Assert::IsFalse(later.captureWriting);
            Assert::IsTrue(CapturePath(*fixture.trace)==path,L"Reverse arrival must not schedule duplicate capture.");
            const auto records=ReadTextFile(path+"\\analysis.jsonl");
            Assert::IsTrue(records.find("auto-raster-incident")!=std::string::npos);
            Assert::IsTrue(records.find("possible-framing-incident")!=std::string::npos);
        }

		TEST_METHOD(AutomaticRasterCaptureIsOptInAndMetadataOnly)
        {
            TraceFixture fixture(false, 200);
            auto incident=Event("trusted-picture-full-raster-submitted");
            strncpy_s(incident.stage, "auto-raster-incident", _TRUNCATE);
            fixture.trace->Submit(incident);
            Sleep(30);
            Assert::IsFalse(fixture.trace->Status().recording);
            Assert::IsTrue(CapturePath(*fixture.trace).empty());
            fixture.trace->SetAutoRasterCapture(true);
            fixture.trace->Submit(Event("before-auto-incident"));
            fixture.trace->Submit(incident);
            const auto deadline=GetTickCount64()+2000;
            while (CapturePath(*fixture.trace).empty() && GetTickCount64()<deadline) Sleep(5);
            Assert::IsFalse(CapturePath(*fixture.trace).empty());
            fixture.trace->Submit(Event("after-auto-incident"));
            Assert::IsTrue(WaitForWriter(*fixture.trace));
            const auto path=CapturePath(*fixture.trace);
            std::ifstream input(path+"\\analysis.jsonl",std::ios::binary);
            const std::string records((std::istreambuf_iterator<char>(input)),std::istreambuf_iterator<char>());
            Assert::IsTrue(records.find("auto-raster-incident")!=std::string::npos);
            Assert::IsTrue(records.find("before-auto-incident")!=std::string::npos);
            std::ifstream summaryFile(path+"\\capture-summary.json",std::ios::binary);
            const std::string summary((std::istreambuf_iterator<char>(summaryFile)),std::istreambuf_iterator<char>());
            Assert::IsTrue(summary.find("\"includeFrames\":false")!=std::string::npos);
            fixture.trace->Submit(incident);
            Sleep(30);
            Assert::IsFalse(fixture.trace->Status().recording);
            Assert::IsTrue(CapturePath(*fixture.trace)==path);
        }

		TEST_METHOD(CaptureIncludesTenSecondStyleRollingHistoryAndPostTriggerRecords)
		{
			TraceFixture fixture(false, 1000);
            // Submit intentionally uses try_lock. Retry only rejected offers so
            // the persistence assertion tests exactly two admitted records,
            // rather than assuming contention can never drop a diagnostic.
            const auto submitAccepted = [&](const char* stage) {
                const auto deadline = GetTickCount64() + 200;
                while (GetTickCount64() < deadline) {
                    const auto dropped = fixture.trace->Status().droppedRecords;
                    fixture.trace->Submit(Event(stage));
                    if (fixture.trace->Status().droppedRecords == dropped) return true;
                    Sleep(1);
                }
                return false;
            };
			Assert::IsTrue(submitAccepted("preroll-record"));
			Assert::AreEqual(
				static_cast<uint32_t>(AnalysisDiagnosticCaptureResult::Started),
				static_cast<uint32_t>(fixture.trace->StartCapture(false)));
			Assert::IsTrue(submitAccepted("post-trigger-record"));
			fixture.trace->StopCapture();

			Assert::IsTrue(WaitForWriter(*fixture.trace));
			const std::string records =
				CapturePath(*fixture.trace) + "\\analysis.jsonl";
			std::ifstream input(records.c_str(), std::ios::in | std::ios::binary);
			Assert::IsTrue(input.is_open());
			const std::string contents(
				(std::istreambuf_iterator<char>(input)),
				std::istreambuf_iterator<char>());
			Assert::IsTrue(contents.find("preroll-record") != std::string::npos);
			Assert::IsTrue(contents.find("post-trigger-record") != std::string::npos);

			const std::string summaryPath =
				CapturePath(*fixture.trace) + "\\capture-summary.json";
			std::ifstream summaryInput(
				summaryPath.c_str(), std::ios::in | std::ios::binary);
			Assert::IsTrue(summaryInput.is_open());
			const std::string summary(
				(std::istreambuf_iterator<char>(summaryInput)),
				std::istreambuf_iterator<char>());
			Assert::IsTrue(summary.find(
				"\"session\":{\"acceptedRecords\":2,\"recordsWritten\":2") !=
				std::string::npos);
			Assert::IsTrue(summary.find(
				"\"lifetime\":{\"droppedRecords\":") !=
				std::string::npos);
			Assert::IsTrue(summary.find(
				"\"limits\":{\"preRollMs\":1000,\"captureMs\":1000,"
				"\"recordHistoryCapacity\":32,\"maxCaptureRecords\":32") !=
				std::string::npos);
			Assert::IsTrue(summary.find(
				"\"lifetimeCounterMeaning\":") != std::string::npos);
		}

		TEST_METHOD(CaptureExpiresWithoutAnySubmittedFrames)
		{
			TraceFixture fixture;
			Assert::AreEqual(
				static_cast<uint32_t>(AnalysisDiagnosticCaptureResult::Started),
				static_cast<uint32_t>(fixture.trace->StartCapture(false)));

			// No Submit or SubmitFrame calls: the writer must observe the deadline
			// itself and finish the empty metadata capture.
			Assert::IsTrue(WaitForWriter(*fixture.trace, 2000));
			const AnalysisDiagnosticTraceStatus status = fixture.trace->Status();
			Assert::IsFalse(status.recording);
			Assert::IsFalse(status.captureWriting);
			Assert::AreEqual<uint64_t>(0, status.recordsWritten);
			Assert::AreEqual<uint64_t>(0, status.framesWritten);

			const std::string records =
				CapturePath(*fixture.trace) + "\\analysis.jsonl";
			std::ifstream input(records.c_str(), std::ios::in | std::ios::binary);
			Assert::IsTrue(input.is_open());
			const std::string contents(
				(std::istreambuf_iterator<char>(input)),
				std::istreambuf_iterator<char>());
			Assert::IsTrue(contents.empty());
		}

		TEST_METHOD(CaptureRecordLimitIsHardClampedInSummary)
		{
			AnalysisDiagnosticTraceOptions options;
			options.captureMs = 40;
			options.maxCaptureRecords =
				AnalysisDiagnosticTrace::MAX_CAPTURE_RECORDS + 1;
			options.outputRoot = TempDirectory() +
				"\\vp-analysis-trace-record-cap-" +
				std::to_string(GetCurrentProcessId()) + "-" +
				std::to_string(GetTickCount64());
			std::unique_ptr<AnalysisDiagnosticTrace> trace(
				new AnalysisDiagnosticTrace(options));
			trace->SetProducerAvailable(true, false);
			Assert::AreEqual(
				static_cast<uint32_t>(AnalysisDiagnosticCaptureResult::Started),
				static_cast<uint32_t>(trace->StartCapture(false)));
			trace->StopCapture();
			Assert::IsTrue(WaitForWriter(*trace));

			const std::string summaryPath =
				std::string(trace->Status().outputPath) + "\\capture-summary.json";
			std::ifstream input(summaryPath.c_str(), std::ios::in | std::ios::binary);
			Assert::IsTrue(input.is_open());
			const std::string summary(
				(std::istreambuf_iterator<char>(input)),
				std::istreambuf_iterator<char>());
			Assert::IsTrue(summary.find("\"maxCaptureRecords\":65536") !=
				std::string::npos);
			trace.reset();
			RemoveTree(options.outputRoot);
		}

		TEST_METHOD(SubmitFillsMissingRecordTimestamp)
		{
			TraceFixture fixture;
			AnalysisDiagnosticRecordV1 record = Event("timestamp-defaulted");
			record.timestampNs = 0;
			fixture.trace->Submit(record);
			Assert::AreEqual(
				static_cast<uint32_t>(AnalysisDiagnosticCaptureResult::Started),
				static_cast<uint32_t>(fixture.trace->StartCapture(false)));
			fixture.trace->StopCapture();

			Assert::IsTrue(WaitForWriter(*fixture.trace));
			const std::string records =
				CapturePath(*fixture.trace) + "\\analysis.jsonl";
			std::ifstream input(records.c_str(), std::ios::in | std::ios::binary);
			Assert::IsTrue(input.is_open());
			const std::string contents(
				(std::istreambuf_iterator<char>(input)),
				std::istreambuf_iterator<char>());
			const std::string timestampKey = "\"timestampNs\":";
			const size_t timestampPosition = contents.find(timestampKey);
			Assert::IsTrue(timestampPosition != std::string::npos);
			const size_t valuePosition = timestampPosition + timestampKey.size();
			char* end = nullptr;
			const unsigned long long timestamp = std::strtoull(
				contents.c_str() + valuePosition, &end, 10);
			Assert::IsTrue(end != contents.c_str() + valuePosition);
			Assert::IsTrue(timestamp != 0);
		}

		TEST_METHOD(MetadataSubmitThroughputIsLoggedWithoutTimingThreshold)
		{
			TraceFixture fixture;
			const AnalysisDiagnosticRecordV1 record = Event("metadata-benchmark");
			const uint32_t submissionCount = 20000;
			const auto start = std::chrono::steady_clock::now();
			for (uint32_t index = 0; index < submissionCount; ++index)
				fixture.trace->Submit(record);
			const auto finish = std::chrono::steady_clock::now();
			const double elapsedUs = std::chrono::duration<double,
				std::micro>(finish - start).count();
			const double microsecondsPerRecord = elapsedUs / submissionCount;
			const AnalysisDiagnosticTraceStatus status = fixture.trace->Status();

			std::ostringstream message;
			message << "AnalysisDiagnosticTrace metadata Submit: "
				<< submissionCount << " calls, " << elapsedUs << " us total, "
				<< microsecondsPerRecord << " us/record, "
				<< status.droppedRecords << " dropped (lock contention is allowed).";
			Logger::WriteMessage(message.str().c_str());
			Assert::IsTrue(elapsedUs > 0.0);
		}

		TEST_METHOD(CaptureReportsProducerAndFrameCapabilityOutcomes)
		{
			AnalysisDiagnosticTraceOptions options;
			options.captureMs = 40;
			options.outputRoot = TempDirectory() +
				"\\vp-analysis-trace-capability-" +
				std::to_string(GetCurrentProcessId()) + "-" +
				std::to_string(GetTickCount64());
			std::unique_ptr<AnalysisDiagnosticTrace> trace(
				new AnalysisDiagnosticTrace(options));
			Assert::AreEqual(
				static_cast<uint32_t>(AnalysisDiagnosticCaptureResult::NoProducer),
				static_cast<uint32_t>(trace->StartCapture(false)));

			trace->SetProducerAvailable(true, false);
			Assert::AreEqual(
				static_cast<uint32_t>(
					AnalysisDiagnosticCaptureResult::FrameCaptureUnavailable),
				static_cast<uint32_t>(trace->StartCapture(true)));
			Assert::AreEqual(
				static_cast<uint32_t>(AnalysisDiagnosticCaptureResult::Started),
				static_cast<uint32_t>(trace->StartCapture(false)));
			Assert::AreEqual(
				static_cast<uint32_t>(
					AnalysisDiagnosticCaptureResult::AlreadyRecording),
				static_cast<uint32_t>(trace->StartCapture(false)));
			trace->StopCapture();
			Assert::IsTrue(WaitForWriter(*trace));
			trace.reset();
			RemoveTree(options.outputRoot);
		}

		TEST_METHOD(FrameCaptureRetainsOwnerAndWritesIdentitySidecar)
		{
			// Admission uses try_lock and can legitimately drop a single offer.
			// Keep the capture open and wait for an actually retained frame.
			TraceFixture fixture(true, 3000);
			Assert::IsTrue(WaitForReady(*fixture.trace));
			Assert::AreEqual(
				static_cast<uint32_t>(AnalysisDiagnosticCaptureResult::Started),
				static_cast<uint32_t>(fixture.trace->StartCapture(true)));

			OwnerCounters counters;
			OwnerSource owner;
			owner.bytes = std::make_shared<const std::vector<uint8_t>>(
				std::vector<uint8_t>{ 1, 2, 3, 4 });
			owner.counters = &counters;
			AnalysisDiagnosticFramePacketV1 frame;
			frame.width = 2;
			frame.height = 2;
			frame.stride0 = 2;
			frame.stride1 = 2;
			frame.format = 4;
			frame.encoding = 6;
			frame.colorspace = 8;
			frame.top = 3;
			frame.bottom = 18;
			frame.scriptHint = 1;
			frame.transportGeneration = 101;
			frame.acceptedSequence = 202;
			frame.sourceFrameNumber = 303;
			frame.captureTimestamp = 404;
			frame.sourceFormatGeneration = 505;
			frame.viewportGeneration = 606;
			frame.rendererGeneration = 707;
			frame.analysisDomainKey = 808;
			frame.policyGeneration = 909;
			frame.continuityGeneration = 1001;
			frame.nearBarDistance = 11;
			frame.optimizationMode = 12;
			frame.frameDuration100ns = 417083;
			frame.discontinuity = 1;
			frame.cadenceRepeat = 0;
			frame.rgbBitAlignment = 2;
			frame.data = owner.bytes->data();
			frame.dataBytes = owner.bytes->size();
			frame.ownerContext = &owner;
			frame.retainOwner = RetainOwner;
			frame.releaseOwner = ReleaseOwner;
			const auto deadline = GetTickCount64() + 1500;
			while (counters.retained.load() == 0 &&
				fixture.trace->IsRecording() && GetTickCount64() < deadline)
			{
				fixture.trace->SubmitFrame(frame);
				if (counters.retained.load() == 0) Sleep(1);
			}
			if (counters.retained.load() == 0)
			{
				const auto failed = fixture.trace->Status();
				std::ostringstream message;
				message << "Frame admission failed: recording=" << failed.recording
					<< " connected=" << failed.producerConnected
					<< " frameSupported=" << failed.frameCaptureSupported
					<< " dropped=" << failed.droppedFrames;
				Logger::WriteMessage(message.str().c_str());
			}
			Assert::AreEqual(1, counters.retained.load(),
				L"A successfully retained frame is required before testing its lifetime.");
			owner.bytes.reset(); // The queued token must keep the pixels alive.
			fixture.trace->StopCapture();

			Assert::IsTrue(WaitForWriter(*fixture.trace));
			const AnalysisDiagnosticTraceStatus status = fixture.trace->Status();
			Assert::AreEqual<uint64_t>(1, status.framesWritten);
			Assert::AreEqual<uint64_t>(4, status.frameBytesWritten);
			Assert::AreEqual(1, counters.retained.load());
			Assert::AreEqual(1, counters.released.load());

			const auto payload = ReadTextFile(CapturePath(*fixture.trace) + "\\frame-000001.bin");
			Assert::IsTrue(payload == std::string("\x01\x02\x03\x04", 4),
				L"The retained owner must preserve the exact source bytes.");
			const std::string sidecar =
				CapturePath(*fixture.trace) + "\\frame-000001.txt";
			std::ifstream input(sidecar.c_str(), std::ios::in | std::ios::binary);
			Assert::IsTrue(input.is_open());
			const std::string contents(
				(std::istreambuf_iterator<char>(input)),
				std::istreambuf_iterator<char>());
			Assert::IsTrue(contents.find("2 2 2 2 4 6 8 3 18 1") == 0);
			Assert::IsTrue(contents.find(
				"identity_v1 101 202 303 404 505 606 707 808 909 1001 11 12 "
				"417083 1 0 2") != std::string::npos);
		}

		TEST_METHOD(FrameSizeCapRejectsBeforeRetainingOwner)
		{
			TraceFixture fixture(true);
			Assert::AreEqual(
				static_cast<uint32_t>(AnalysisDiagnosticCaptureResult::Started),
				static_cast<uint32_t>(fixture.trace->StartCapture(true)));
			OwnerCounters counters;
			OwnerSource owner;
			owner.bytes = std::make_shared<const std::vector<uint8_t>>(
				std::vector<uint8_t>{ 7 });
			owner.counters = &counters;
			const uint8_t pixel = 7;
			AnalysisDiagnosticFramePacketV1 frame;
			frame.data = &pixel;
			frame.dataBytes = 9; // Fixture cap is eight bytes.
			frame.ownerContext = &owner;
			frame.retainOwner = RetainOwner;
			frame.releaseOwner = ReleaseOwner;
			fixture.trace->SubmitFrame(frame);
			fixture.trace->StopCapture();

			Assert::IsTrue(WaitForWriter(*fixture.trace));
			Assert::AreEqual<uint64_t>(1, fixture.trace->Status().droppedFrames);
			Assert::AreEqual(0, counters.retained.load());
			Assert::AreEqual(0, counters.released.load());
		}

		TEST_METHOD(RecordCapacityAndFileFailuresAreReported)
		{
			TraceFixture fixture;
			fixture.options.maxCaptureRecords = 1;
			fixture.trace.reset(new AnalysisDiagnosticTrace(fixture.options));
			fixture.trace->SetProducerAvailable(true, false);
			Assert::AreEqual(
				static_cast<uint32_t>(AnalysisDiagnosticCaptureResult::Started),
				static_cast<uint32_t>(fixture.trace->StartCapture(false)));
			fixture.trace->Submit(Event("first"));
			fixture.trace->Submit(Event("capacity-drop"));
			Assert::IsTrue(WaitForWriter(*fixture.trace));
			Assert::IsTrue(fixture.trace->Status().droppedRecords >= 1);

			const std::string failureRoot = fixture.root + "-file";
			{
				std::ofstream blocker(failureRoot, std::ios::out | std::ios::binary);
				blocker << "not a directory";
			}
			AnalysisDiagnosticTraceOptions failureOptions;
			failureOptions.captureMs = 40;
			failureOptions.outputRoot = failureRoot;
			std::unique_ptr<AnalysisDiagnosticTrace> failing(
				new AnalysisDiagnosticTrace(failureOptions));
			failing->SetProducerAvailable(true, false);
			Assert::AreEqual(
				static_cast<uint32_t>(AnalysisDiagnosticCaptureResult::Started),
				static_cast<uint32_t>(failing->StartCapture(false)));
			const uint64_t deadline = GetTickCount64() + 2000;
			while (GetTickCount64() < deadline &&
				failing->Status().writeFailures == 0)
				Sleep(5);
			Assert::IsTrue(failing->Status().writeFailures > 0);
			failing.reset();
			DeleteFileA(failureRoot.c_str());
		}
	};
}
