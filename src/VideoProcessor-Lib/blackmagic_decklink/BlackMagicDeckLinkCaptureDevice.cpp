/*
 * Copyright(C) 2021 Dennis Fleurbaaij <mail@dennisfleurbaaij.com>
 *
 * This program is free software: you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 3.
 * This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.
 * You should have received a copy of the GNU General Public License along with this program. If not, see < https://www.gnu.org/licenses/>.
 */

#include <pch.h>

#include <DebugLog.h>
#include <CaptureCallbackBoundary.h>

#pragma warning(disable : 26812)  // class enum over class in BM API

#include <set>
#include <chrono>
#include <math.h>

#include <blackmagic_decklink/BlackMagicDeckLinkTranslate.h>
#include <blackmagic_decklink/DeckLinkEotfPolicy.h>
#include <cie.h>
#include <StringUtils.h>
#include <WallClock.h>

#include "BlackMagicDeckLinkCaptureDevice.h"


static const timingclocktime_t DECKLINK_CLOCK_MAX_TICKS_SECOND = 1000000LL;  // us

static double DeliveryNowSeconds()
{
	return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool BlackMagicDeckLinkCaptureDevice::GetCaptureDeliveryStats(CaptureDeliveryStats& stats) const
{
	std::lock_guard<std::mutex> lock(m_deliveryMutex);
	stats = m_outputCaptureData.load(std::memory_order_acquire)
		? m_delivery.Snapshot(DeliveryNowSeconds()) : CaptureDeliveryStats{};
	return true;
}

//
// Constructor & destructor
//


BlackMagicDeckLinkCaptureDevice::BlackMagicDeckLinkCaptureDevice(
	const IDeckLinkComPtr& deckLinkDevice,
	const DeckLinkCaptureFormatPreferences& formatPreferences) :
	m_deckLink(deckLinkDevice),
	m_deckLinkConfiguration(deckLinkDevice),
	m_deckLinkAttributes(deckLinkDevice),
	m_deckLinkProfileManager(deckLinkDevice),
	m_deckLinkNotification(deckLinkDevice),
	m_deckLinkStatus(deckLinkDevice),
	m_deckLinkHDMIInputEDID(deckLinkDevice),
	m_formatPreferences(formatPreferences)
{
	if (!deckLinkDevice)
		throw std::runtime_error("No DeckLink device given in constructor");

	if (!m_deckLinkNotification)
		throw std::runtime_error("Sorry but this class depends on IDeckLinkNotification which your card does not support");

	// Does the card support format detection?
	BOOL supportsFormatDetection;
	IF_NOT_S_OK(m_deckLinkAttributes->GetFlag(BMDDeckLinkSupportsInputFormatDetection, &supportsFormatDetection))
	{
		m_canCapture = false;
		return;
	}

	// Not simplex or duplex, so no data either way
	LONGLONG duplexMode;
	IF_S_OK(m_deckLinkAttributes->GetInt(BMDDeckLinkDuplex, &duplexMode))
	{
		if((BMDDuplexMode)duplexMode == bmdDuplexInactive)
		{
			m_canCapture = false;
			return;
		}
	}

	// Enable all EDID functionality if possible
	if (m_deckLinkHDMIInputEDID)
	{
		const LONGLONG allKnownRanges = bmdDynamicRangeSDR | bmdDynamicRangeHDRStaticPQ | bmdDynamicRangeHDRStaticHLG;
		IF_NOT_S_OK(m_deckLinkHDMIInputEDID->SetInt(bmdDeckLinkHDMIInputEDIDDynamicRange, allKnownRanges))
			throw std::runtime_error("Failed to set EDID ranges");

		IF_NOT_S_OK(m_deckLinkHDMIInputEDID->WriteToEDID())
			throw std::runtime_error("Failed to write EDID");
	}

	// Get current capture id
	LONGLONG captureInputId;
	if (m_deckLinkConfiguration->GetInt(bmdDeckLinkConfigVideoInputConnection, &captureInputId) != S_OK)
		throw std::runtime_error("Failed to get bmdDeckLinkConfigVideoInputConnection from config");

	m_captureInputId = (BMDVideoConnection)captureInputId;

	if (m_deckLinkProfileManager)
	{
		IF_NOT_S_OK(m_deckLinkProfileManager->SetCallback(this))
			throw std::runtime_error("Failed to set profile manager callback");
	}

	IF_NOT_S_OK(m_deckLinkNotification->Subscribe(bmdStatusChanged, this))
		throw std::runtime_error("Failed to set notification callback");

	// Build capture inputs
	m_captureInputSet.push_back(CaptureInput(static_cast<CaptureInputId>(bmdVideoConnectionSDI), CaptureInputType::SDI_ELECTRICAL, TEXT("SDI")));
	m_captureInputSet.push_back(CaptureInput(static_cast<CaptureInputId>(bmdVideoConnectionHDMI), CaptureInputType::HDMI, TEXT("HDMI")));
	m_captureInputSet.push_back(CaptureInput(static_cast<CaptureInputId>(bmdVideoConnectionOpticalSDI), CaptureInputType::SDI_OPTICAL, TEXT("Optical SDI")));
	m_captureInputSet.push_back(CaptureInput(static_cast<CaptureInputId>(bmdVideoConnectionComponent), CaptureInputType::COMPONENT, TEXT("Component")));
	m_captureInputSet.push_back(CaptureInput(static_cast<CaptureInputId>(bmdVideoConnectionComposite), CaptureInputType::COMPOSITE, TEXT("Composite")));
	m_captureInputSet.push_back(CaptureInput(static_cast<CaptureInputId>(bmdVideoConnectionSVideo), CaptureInputType::S_VIDEO, TEXT("S-Video")));

	ResetVideoState();
	m_state = CaptureDeviceState::CAPTUREDEVICESTATE_READY;
}


BlackMagicDeckLinkCaptureDevice::~BlackMagicDeckLinkCaptureDevice()
{
	m_callback = nullptr;

	if (m_deckLinkProfileManager)
		m_deckLinkProfileManager->SetCallback(nullptr);

	if (m_deckLinkNotification)
		m_deckLinkNotification->Unsubscribe(bmdStatusChanged, this);
}


//
// ACaptureDevice
//


void BlackMagicDeckLinkCaptureDevice::SetCallbackHandler(ICaptureDeviceCallback* callback)
{
	m_callback = callback;

	// Update client if subscribing
	// Note that thisis a read from the state which is set by the capture thread.
	if (m_callback)
	{
		m_callback->OnCaptureDeviceState(m_state);
		SendVideoStateCallback(0);
	}

	DbgLog((LOG_TRACE, 1, TEXT("BlackMagicDeckLinkCaptureDevice::SetCallbackHandler(): updated callback")));
}


CString BlackMagicDeckLinkCaptureDevice::GetName()
{
	CString name;

	CComBSTR deviceNameBSTR;
	if (m_deckLink->GetDisplayName(&deviceNameBSTR) == S_OK)
	{
		name = CString(deviceNameBSTR);
		::SysFreeString(deviceNameBSTR);
	}
	else
	{
		name = _T("DeckLink");
	}

	return name;
}


bool BlackMagicDeckLinkCaptureDevice::CanCapture()
{
	return m_canCapture;
}


void BlackMagicDeckLinkCaptureDevice::StartCapture(
	CaptureRunToken captureRunToken)
{
	if (m_outputCaptureData.load(std::memory_order_acquire))
		throw std::runtime_error("StartCapture() callbed but already started");
	if (captureRunToken == 0)
		throw std::runtime_error(
			"StartCapture() called with invalid capture run token");

	if (!CanCapture())
		throw std::runtime_error("Card cannot capture");

	//
	// Set up input
	//

	if (m_captureInputId == bmdVideoConnectionUnspecified)
		throw std::runtime_error("Set input with SetCaptureInput() before calling StartCapture()");

	IF_NOT_S_OK(m_deckLinkConfiguration->SetInt(bmdDeckLinkConfigVideoInputConnection, (int64_t)m_captureInputId))
		throw std::runtime_error("Failed to set bmdDeckLinkConfigVideoInputConnection in config");

	m_deckLinkInput = m_deckLink;
	if (!m_deckLinkInput)
		throw std::runtime_error("Failed to create IDeckLinkInput");

	m_deckLinkInput->SetCallback(this);

	//
	// Enable video input
	//
	CComQIPtr<IDeckLinkDisplayMode> displayMode;
	CComPtr<IDeckLinkDisplayModeIterator> displayModeIterator;

	IF_NOT_S_OK(m_deckLinkInput->GetDisplayModeIterator(&displayModeIterator))
	{
		m_deckLinkInput.Release();
		m_deckLinkInput = nullptr;
		throw std::runtime_error("Failed to get display mode");
	}

	IF_NOT_S_OK(displayModeIterator->Next(&displayMode))
	{
		m_deckLinkInput.Release();
		m_deckLinkInput = nullptr;
		throw std::runtime_error("Failed to get first display mode");
	}

	const static BMDVideoInputFlags videoInputFlags = bmdVideoInputFlagDefault | bmdVideoInputEnableFormatDetection;
	IF_NOT_S_OK(m_deckLinkInput->EnableVideoInput(
		displayMode->GetDisplayMode(),
		bmdFormat8BitYUV,
		videoInputFlags))
	{
		displayMode.Release();
		m_deckLinkInput.Release();
		m_deckLinkInput = nullptr;
		throw std::runtime_error("Failed to EnableVideoInput");
	}

	displayMode.Release();

	//
	// Reset stats
	//

	m_capturedVideoFrameCount = 0;
	m_missedVideoFrameCount = 0;
	{ std::lock_guard<std::mutex> lock(m_deliveryMutex); m_delivery.Reset(); }


	//
	// Push current known state, it might be in the
	// right state already so that there never will be
	// a change.
	//

	SendCardStateCallback();


	//
	// Start the capture
	//

	// From here on out data can egress
	m_captureRunToken.store(captureRunToken, std::memory_order_release);
	m_outputCaptureData.store(true, std::memory_order_release);

	// Log startup information
	DEBUGLOG("=== DeckLink Capture Starting ===");
	DEBUGLOG("Log file location: %s", DEBUGLOG_PATH().c_str());
	DEBUGLOG("Device: %s", CStringA(GetName()).GetString());

	IF_NOT_S_OK(m_deckLinkInput->StartStreams())
	{
		m_outputCaptureData.store(false, std::memory_order_release);
		m_captureRunToken.store(0, std::memory_order_release);
		m_deckLinkInput.Release();
		m_deckLinkInput = nullptr;
		throw std::runtime_error("Failed to StartStreams");
	}

	DbgLog((LOG_TRACE, 1, TEXT("BlackMagicDeckLinkCaptureDevice::StartCapture(): completed successfully")));
}


void BlackMagicDeckLinkCaptureDevice::StopCapture()
{
	if (!m_outputCaptureData.load(std::memory_order_acquire))
		throw std::runtime_error("StopCapture() called while not started");

	{ std::lock_guard<std::mutex> lock(m_deliveryMutex); m_delivery.Reset(); }

	// Stop egressing data
	m_outputCaptureData.store(false, std::memory_order_release);
	m_captureRunToken.store(0, std::memory_order_release);

	assert(m_deckLinkInput);

	IF_NOT_S_OK(m_deckLinkInput->StopStreams())
	{
		m_deckLinkInput.Release();
		m_deckLinkInput = nullptr;
		throw std::runtime_error("Failed to stop streams");
	}

	IF_NOT_S_OK(m_deckLinkInput->SetCallback(nullptr))
	{
		m_deckLinkInput.Release();
		m_deckLinkInput = nullptr;
		throw std::runtime_error("Failed to set input callback to nullptr");
	}

	IF_NOT_S_OK(m_deckLinkInput->DisableVideoInput())
	{
		m_deckLinkInput.Release();
		m_deckLinkInput = nullptr;
		throw std::runtime_error("Failed to disable video input");
	}

	m_deckLinkInput.Release();
	m_deckLinkInput = nullptr;

	DbgLog((LOG_TRACE, 1, TEXT("BlackMagicDeckLinkCaptureDevice::StopCapture() completed successfully")));
}


CaptureInputId BlackMagicDeckLinkCaptureDevice::CurrentCaptureInputId()
{
	return static_cast<CaptureInputId>(m_captureInputId);
}


CaptureInputs BlackMagicDeckLinkCaptureDevice::SupportedCaptureInputs()
{
	CaptureInputs captureInputs;

	LONGLONG availableInputConnections;
	IF_NOT_S_OK(m_deckLinkAttributes->GetInt(BMDDeckLinkVideoInputConnections, &availableInputConnections))
		throw std::runtime_error("Failed to get BMDDeckLinkVideoInputConnections from attributes");

	for (const auto& captureInput : m_captureInputSet)
	{
		// The used id's are actually BMDVideoConnection.
		if ((captureInput.id & (BMDVideoConnection)availableInputConnections) != 0)
		{
			captureInputs.push_back(captureInput);
		}
	}

	return captureInputs;
}


void BlackMagicDeckLinkCaptureDevice::SetCaptureInput(const CaptureInputId captureInputId)
{
	DbgLog((LOG_TRACE, 1, TEXT("BlackMagicDeckLinkCaptureDevice::SetCaptureInput() to %i (only used in StartCapture())"), m_captureInputId));

	m_captureInputId = static_cast<BMDVideoConnection>(captureInputId);
}


ITimingClock* BlackMagicDeckLinkCaptureDevice::GetTimingClock()
{
	// WARNING: m_state will be updated by some internal capture thread so this might be a race
	//          condition. Probably only an academic problem given that the clients of this will
	//          only be requesting it after they see the capture state
	if (m_state != CaptureDeviceState::CAPTUREDEVICESTATE_CAPTURING)
		return nullptr;

	return this;
}


void BlackMagicDeckLinkCaptureDevice::SetFrameOffsetMs(int frameOffsetMs)
{
	DbgLog((LOG_TRACE, 1, TEXT("BlackMagicDeckLinkCaptureDevice::SetFrameOffsetMs() to %i"), frameOffsetMs));

	static_assert(DECKLINK_CLOCK_MAX_TICKS_SECOND % 1000 == 0, "DECKLINK_CLOCK_MAX_TICKS_SECOND  must be mod 1k for optimization here");
	const timingclocktime_t ticksPerMs = DECKLINK_CLOCK_MAX_TICKS_SECOND / 1000;
	m_frameOffsetTicks = frameOffsetMs * ticksPerMs;
}

//
// ITimingClock
//


timingclocktime_t BlackMagicDeckLinkCaptureDevice::TimingClockNow()
{
	assert(m_deckLinkInput);

	assert(m_outputCaptureData.load(std::memory_order_acquire));
	assert(
		m_state == CaptureDeviceState::CAPTUREDEVICESTATE_CAPTURING ||
		m_state == CaptureDeviceState::CAPTUREDEVICESTATE_READY );  // TODO: We will also get called if we're ready not sure if we want to be more strict on this and not allow it + tighten up state machine

	BMDTimeValue currentTimeTicks;
	BMDTimeValue ticksPerFrame = 0;
	BMDTimeScale timeScale = 0;
	
	// DECKLINK BEST PRACTICE: Capture all clock parameters for drift detection
	// ticksPerFrame and timeScale can indicate clock instability or genlock issues
	IF_NOT_S_OK(m_deckLinkInput->GetHardwareReferenceClock(
		TimingClockTicksPerSecond(),
		&currentTimeTicks,
		&ticksPerFrame,  // Now capturing frame timing info
		&timeScale))     // Now capturing time scale info
		throw std::runtime_error("Could not get the hardware clock timestamp");

#ifdef _DEBUG
	// CLOCK DRIFT DETECTION: Warn if hardware clock reports unexpected time scale
	// This can indicate genlock problems, signal instability, or firmware issues
	static bool firstCall = true;
	static BMDTimeScale expectedTimeScale = TimingClockTicksPerSecond();
	
	if (firstCall)
	{
		expectedTimeScale = timeScale;
		firstCall = false;
		
		if (timeScale != 0)
		{
			DbgLog((LOG_TRACE, 1, TEXT("DeckLink hardware clock: timeScale=%I64d, ticksPerFrame=%I64d"),
				timeScale, ticksPerFrame));
		}
	}
	else if (timeScale != 0 && timeScale != expectedTimeScale)
	{
		// Clock drift detected - log warning
		DbgLog((LOG_WARNING, 1, TEXT("DeckLink clock drift detected: timeScale=%I64d (expected %I64d), ticksPerFrame=%I64d"),
			timeScale, expectedTimeScale, ticksPerFrame));
	}
#endif

	return currentTimeTicks;
}


timingclocktime_t BlackMagicDeckLinkCaptureDevice::TimingClockTicksPerSecond() const
{
	// This is hard-coded, we can also take a more course approach by using the exact frame-frequency muliplied by 1000
	// as shown in the DeckLink examples. Given that we most likely want to convert it to a DirectShow timestamp,
	// which is 100ns the choice here is to go for maximum usable resolution.
	return DECKLINK_CLOCK_MAX_TICKS_SECOND;
}


const TCHAR* BlackMagicDeckLinkCaptureDevice::TimingClockDescription()
{
	return TEXT("DeckLink hardware clock");
}

//
// IDeckLinkInputCallback
//


HRESULT STDMETHODCALLTYPE BlackMagicDeckLinkCaptureDevice::VideoInputFormatChanged(
	BMDVideoInputFormatChangedEvents notificationEvents,
	IDeckLinkDisplayMode* newMode,
	BMDDetectedVideoInputFormatFlags detectedSignalFlags)
{
	return CaptureCallbackBoundary([&]() -> HRESULT
	{
	// WARNING: Called from some internal capture card thread!
	if (!newMode)
		return E_INVALIDARG;

	const CaptureRunToken captureRunToken =
		m_captureRunToken.load(std::memory_order_acquire);
	// Dot not process if we're not capturing anymore
	if (captureRunToken == 0 ||
		!m_outputCaptureData.load(std::memory_order_acquire))
		return S_OK;

#ifdef _DEBUG

	// We can validate our Displaymode against the given
	{
		DisplayModeSharedPtr dp = Translate(newMode->GetDisplayMode());
		assert(dp->FrameWidth() == newMode->GetWidth());
		assert(dp->FrameHeight() == newMode->GetHeight());

		BMDTimeValue frameDuration;
		BMDTimeScale timeScale;
		assert(newMode->GetFrameRate(&frameDuration, &timeScale) == S_OK);
		const double frameRate = (double)timeScale / frameDuration;
		assert(fabs(frameRate - dp->RefreshRateHz()) < 0.01);
	}

#endif // _DEBUG

	bool changed = false;

	//
	// Determine pixel format
	//
	const BMDPixelFormat canonicalPixelFormat =
		CanonicalDeckLinkCapturePixelFormat(detectedSignalFlags);
	if (canonicalPixelFormat == BMD_PIXEL_FORMAT_INVALID)
	{
		if ((detectedSignalFlags & bmdDetectedVideoInputYCbCr422) &&
			(detectedSignalFlags & bmdDetectedVideoInput12BitDepth))
			Error(TEXT("DeckLink does not support YCbCr422 12bit input"));
		else
			Error(TEXT("Failed to determine supported input pixel format"));
		return E_FAIL;
	}

	const BMDPixelFormat preferredPixelFormat =
		PreferredDeckLinkCapturePixelFormat(
			detectedSignalFlags, m_formatPreferences);
	bool usedPackingFallback = false;
	const BMDPixelFormat bmdPixelFormat = ResolveDeckLinkCapturePixelFormat(
		detectedSignalFlags, m_formatPreferences,
		[this, newMode](BMDPixelFormat candidate)
		{
			BOOL supported = FALSE;
			BMDDisplayMode actualMode = newMode->GetDisplayMode();
			const HRESULT result = m_deckLinkInput->DoesSupportVideoMode(
				m_captureInputId, newMode->GetDisplayMode(), candidate,
				bmdNoVideoInputConversion, bmdSupportedVideoModeDefault,
				&actualMode, &supported);
			return SUCCEEDED(result) && supported;
		}, usedPackingFallback);
	if (usedPackingFallback)
	{
		DebugLog::Log(
			"BlackMagic: requested capture packing %s is unsupported for the active mode; falling back to %s",
			DeckLinkPixelFormatName(preferredPixelFormat),
			DeckLinkPixelFormatName(bmdPixelFormat));
	}
	else
	{
		DebugLog::Log(
			"BlackMagic: capture packing selected requested=%s effective=%s",
			DeckLinkPixelFormatName(preferredPixelFormat),
			DeckLinkPixelFormatName(bmdPixelFormat));
	}

	// CRITICAL FIX: ALWAYS reset when VideoInputFormatChanged is called
	// This handles the YouTube TV channel change case where refresh rate stays the same
	// but HDMI re-syncs. Even with identical formats, we need to clear async queue state
	// to prevent the "repeated frames and reset loop" issue.
	
	// ENHANCED HDMI RESYNC DETECTION: Check for any format parameter changes OR timing discontinuities
	bool formatChanged = (m_bmdPixelFormat != bmdPixelFormat) ||
		(notificationEvents & bmdVideoInputDisplayModeChanged) ||
		(notificationEvents & bmdVideoInputColorspaceChanged) ||
		(notificationEvents & bmdVideoInputFieldDominanceChanged);
	
	// ADDITIONAL RESYNC TRIGGERS: Detect subtle HDMI handshake resyncs
	bool timingDiscontinuity = false;
	if (m_previousTimingClockFrameTime != TIMING_CLOCK_TIME_INVALID)
	{
		BMDTimeValue currentTimeTicks;
		BMDTimeValue ticksPerFrame = 0;
		BMDTimeScale timeScale = 0;
		
		if (SUCCEEDED(m_deckLinkInput->GetHardwareReferenceClock(
			TimingClockTicksPerSecond(), &currentTimeTicks, &ticksPerFrame, &timeScale)))
		{
			// Check for large timing jumps that indicate HDMI resync
			const timingclocktime_t timeDelta = abs(currentTimeTicks - m_previousTimingClockFrameTime);
			const timingclocktime_t maxNormalDelta = m_ticksPerFrame * 5; // 5 frame periods
			
			if (timeDelta > maxNormalDelta)
			{
				timingDiscontinuity = true;
				DebugLog::Log("BlackMagic: HDMI timing discontinuity detected - delta=%lld ticks (%.2fms)", 
					timeDelta, timeDelta / (double)(TimingClockTicksPerSecond() / 1000));
			}
		}
	}
	
	//
	// Things changed and we will stop current capture and restart.
	// That means the video state will be invalid and we'll need to wait for it be to be rebuilt.
	//
	if (formatChanged || timingDiscontinuity)
	{
		if (formatChanged)
		{
			DbgLog((LOG_TRACE, 1, TEXT("BlackMagicDeckLinkCaptureDevice::VideoInputFormatChanged(): format change detected")));
		}
		if (timingDiscontinuity)
		{
			DbgLog((LOG_TRACE, 1, TEXT("BlackMagicDeckLinkCaptureDevice::VideoInputFormatChanged(): timing discontinuity detected - HDMI resync")));
		}
		
		DebugLog::Log("BlackMagic: HDMI format change/resync - forcing complete restart (format=%d, timing=%d)", 
			formatChanged, timingDiscontinuity);
		//
		// Wipe internal state & store what we know
		//

		ResetVideoState();
		m_bmdPixelFormat = bmdPixelFormat;
		m_bmdDisplayMode = newMode->GetDisplayMode();
        m_bmdFieldDominance=newMode->GetFieldDominance();
		m_ticksPerFrame = (timingclocktime_t)round((1.0 / FPS(m_bmdDisplayMode)) * TimingClockTicksPerSecond());
		{ std::lock_guard<std::mutex> lock(m_deliveryMutex); m_delivery.Reset(FPS(m_bmdDisplayMode)); }

		// Inform callback handlers that stream will be invalid before re-starting
		if (!SendVideoStateCallback(captureRunToken))
			return E_FAIL;

		//
		// Restart stream with new input mode
		//
		const HRESULT stopResult = m_deckLinkInput->StopStreams();
		DebugLog::Log("BlackMagic: resync StopStreams hr=0x%08lx", stopResult);
		if (stopResult != S_OK)
		{
			// Keep the capture interface alive for later callbacks and StopCapture.
			// Releasing it here leaves a live driver callback with a null input.
			Error(TEXT("Failed to stop streams"));
			return E_FAIL;
		}

		// Set the video input mode
		const HRESULT enableResult = m_deckLinkInput->EnableVideoInput(
			newMode->GetDisplayMode(),
			bmdPixelFormat,
			bmdVideoInputFlagDefault | bmdVideoInputEnableFormatDetection);
		DebugLog::Log("BlackMagic: resync EnableVideoInput hr=0x%08lx", enableResult);
		if (enableResult != S_OK)
		{
			// TODO: StopStreams() or how does this work under failure conditions?

			Error(TEXT("Failed to set video input"));
			return E_FAIL;
		}

		// Start the capture
		const HRESULT startResult = m_deckLinkInput->StartStreams();
		DebugLog::Log("BlackMagic: resync StartStreams hr=0x%08lx", startResult);
		if (startResult != S_OK)
		{
			// TODO: StopStreams() or how does this work under failure conditions?

			Error(TEXT("Failed to start stream"));
			return E_FAIL;
		}

		DbgLog((LOG_TRACE, 1, TEXT("BlackMagicDeckLinkCaptureDevice::VideoInputFormatChanged(): restart success")));
	}
	// Note: For same-format HDMI re-syncs (e.g., YouTube TV channel changes at same refresh rate),
	// the async queue's timestamp discontinuity detection will automatically purge stale frames.
	// No action needed here - the queue handles it when frames arrive with large timestamp jumps.

	return S_OK;
	}, [](const char* error)
	{
		DebugLog::Log("BlackMagic: VideoInputFormatChanged exception contained: %s", error);
	});
}


HRESULT STDMETHODCALLTYPE BlackMagicDeckLinkCaptureDevice::VideoInputFrameArrived(
	IDeckLinkVideoInputFrame* videoFrame,
	IDeckLinkAudioInputPacket* audioPacket)
{
	return CaptureCallbackBoundary([&]() -> HRESULT
	{
	// WARNING: Called from some internal capture card thread!

	const CaptureRunToken captureRunToken =
		m_captureRunToken.load(std::memory_order_acquire);
	// Dot not process if we're not capturing anymore
	if (captureRunToken == 0 ||
		!m_outputCaptureData.load(std::memory_order_acquire))
		return S_OK;

	// TODO: This smells like a poor state machine, how can we be here if m_outputCaptureData is false?
	if (m_bmdDisplayMode == BMD_DISPLAY_MODE_INVALID)
		return S_OK;

	bool videoStateChanged = false;

	if (videoFrame)
	{
		assert(m_bmdDisplayMode);

		timingclocktime_t timingClockFrameTime = 0;

		// Get timestamp
		IF_NOT_S_OK(videoFrame->GetHardwareReferenceTimestamp(TimingClockTicksPerSecond(), &timingClockFrameTime, nullptr))
		{
			Error(TEXT("Failed to get video frame hardware timestamp"));
			return E_FAIL;
		}
		const timingclocktime_t captureTimingClockFrameTime = timingClockFrameTime;

        const auto frameFlags = videoFrame->GetFlags();
        const bool hasInput = (frameFlags & bmdFrameHasNoInputSource) == 0;
        DeckLinkCaptureDelivery::Observation delivery;
        CaptureDeliveryStats deliveryStats;
        {
            std::lock_guard<std::mutex> lock(m_deliveryMutex);
            if (hasInput)
            {
                m_delivery.SetExpectedFps(FPS(m_bmdDisplayMode));
                delivery = m_delivery.Observe(captureTimingClockFrameTime,
                    m_ticksPerFrame > 0 ? static_cast<uint32_t>(m_ticksPerFrame) : 0,
                    DeliveryNowSeconds());
            }
            else
                m_delivery.Reset(FPS(m_bmdDisplayMode));
            deliveryStats = m_delivery.Snapshot(DeliveryNowSeconds());
        }
        m_missedVideoFrameCount += delivery.missedFrames;
        if (delivery.windowComplete)
            DebugLog::Log("DeckLink delivery cadence: delivered_fps=%.5f expected_fps=%.5f window_s=%.3f skipped_input_frames=%llu total_missed=%llu",
                deliveryStats.deliveredFps, deliveryStats.expectedFps, deliveryStats.windowSeconds,
                static_cast<unsigned long long>(deliveryStats.recentMissedFrames),
                static_cast<unsigned long long>(m_missedVideoFrameCount.load()));

		// Figure out how many frames fit in the interval
		if (m_previousTimingClockFrameTime != TIMING_CLOCK_TIME_INVALID)
		{
			assert(m_previousTimingClockFrameTime < timingClockFrameTime);

			const double frameDiffTicks = (double)(timingClockFrameTime - m_previousTimingClockFrameTime);
			const int frames = (int)round(frameDiffTicks / m_ticksPerFrame);
			assert(frames >= 0);

			m_capturedVideoFrameCount += frames;

			// Simple frame counting without PLL correction
			// PLL correction system has been removed for simplicity
		}

		m_previousTimingClockFrameTime = timingClockFrameTime;

		// Hardware latency measurement removed to prevent blocking in frame callback
		// TODO: Move to background thread or timer if latency monitoring is needed

		// Offset timestamp. Do this after getting the hardware latency else it'll account for this as well
		timingClockFrameTime += m_frameOffsetTicks;

		// Check if vertical inverted
		const bool videoInvertedVertical = (frameFlags & bmdFrameFlagFlipVertical) != 0;
		if (videoInvertedVertical != m_videoInvertedVertical)
		{
			m_videoInvertedVertical = videoInvertedVertical;
			videoStateChanged = true;
		}

		// TODO: What to do with this?
		//assert(videoFrame->GetFlags() & bmdFrameCapturedAsPsF == 0);

#ifdef _DEBUG
		{
			// Check the incoming video frame against our known state and translations
			DisplayModeSharedPtr dp = Translate(m_bmdDisplayMode);
			assert(videoFrame->GetHeight() == dp->FrameHeight());
			assert(videoFrame->GetWidth() == dp->FrameWidth());
			assert(videoFrame->GetPixelFormat() == m_bmdPixelFormat);

			VideoState vs;
			vs.displayMode = dp;
			vs.videoFrameEncoding = Translate(m_bmdPixelFormat, vs.colorspace);
			assert(vs.BytesPerRow() == videoFrame->GetRowBytes());
		}
#endif // _DEBUG

		double doubleValue = 0.0;
		LONGLONG observedEotf = BMD_EOTF_INVALID;
		LONGLONG observedColorspace = BMD_COLOR_SPACE_INVALID;
		HRESULT eotfResult = E_NOINTERFACE;
		HRESULT colorspaceResult = E_NOINTERFACE;

		// Input changed
		if (hasInput)
		{
			if (!m_videoHasInputSource)
			{
				m_videoHasInputSource = true;
				NoteInputSignalAcquired();
				videoStateChanged = true;
			}

			m_videoFrameSeen = true;
		}
		else if (m_videoHasInputSource)
		{
			m_videoHasInputSource = false;
			videoStateChanged = true;
		}

		// Observe the SDK flag, read failures and validation separately. The
		// GUI's raw_hdr only describes the pointer after all three checks.
		const bool hdrFlag = (frameFlags & bmdFrameContainsHDRMetadata) != 0;
		unsigned failedFields = 0;
		HRESULT firstFailure = S_OK;
		const char* firstField = "none";
		CComQIPtr<IDeckLinkVideoFrameMetadataExtensions> metadataExtensions(videoFrame);
		if (metadataExtensions)
		{
			// EOTF
			eotfResult = metadataExtensions->GetInt(bmdDeckLinkFrameMetadataHDRElectroOpticalTransferFunc, &observedEotf);
			if (eotfResult == S_OK)
			{
				// CTA-861.3 defines 0-3 and reserves 4-7. Ignore a value outside
				// 0-3 so the last valid EOTF stays in force.
				const auto eotf = BlackMagicDeckLinkEotfPolicy::Observe(
					{ m_videoEotf, m_ignoredVideoEotf },
					static_cast<int64_t>(observedEotf));
				m_videoEotf = eotf.next.acceptedValue;
				m_ignoredVideoEotf = eotf.next.lastIgnoredValue;
				if (eotf.logIgnoredValue)
				{
					DebugLog::Log("BlackMagic: ignoring reserved HDR EOTF value %lld, keeping the last valid EOTF",
						static_cast<long long>(observedEotf));
				}
				if (eotf.videoStateChanged)
					videoStateChanged = true;
			}

			// Color space
			colorspaceResult = metadataExtensions->GetInt(bmdDeckLinkFrameMetadataColorspace, &observedColorspace);
			if (colorspaceResult == S_OK)
			{
				if (m_videoColorSpace != observedColorspace)
				{
					m_videoColorSpace = observedColorspace;
					videoStateChanged = true;
				}
			}

			// HDR meta data - OPTIMIZED: Skip heavy HDR processing for SDR content
			if (hdrFlag)
			{
				const auto read = [&](BMDDeckLinkFrameMetadataID field, unsigned bit, const char* name) {
					const HRESULT hr = metadataExtensions->GetFloat(field, &doubleValue);
					if (hr == S_OK) return;
					if (!failedFields) {
						firstFailure = hr;
						firstField = name;
					}
					failedFields |= 1u << bit;
					doubleValue = 0.0;
				};
				// Was nothing, now is something
				if (!m_videoHasHdrData)
				{
					m_videoHasHdrData = true;
					videoStateChanged = true;
				}

				// Primaries
				read(bmdDeckLinkFrameMetadataHDRDisplayPrimariesBlueX, 0, "blue_x");
				if (!CieEquals(m_videoHdrData.displayPrimaryBlueX, doubleValue))
				{
					m_videoHdrData.displayPrimaryBlueX = doubleValue;
					videoStateChanged = true;
				}

				read(bmdDeckLinkFrameMetadataHDRDisplayPrimariesBlueY, 1, "blue_y");
				if (!CieEquals(m_videoHdrData.displayPrimaryBlueY, doubleValue))
				{
					m_videoHdrData.displayPrimaryBlueY = doubleValue;
					videoStateChanged = true;
				}

				read(bmdDeckLinkFrameMetadataHDRDisplayPrimariesRedX, 2, "red_x");
				if (!CieEquals(m_videoHdrData.displayPrimaryRedX, doubleValue))
				{
					m_videoHdrData.displayPrimaryRedX = doubleValue;
					videoStateChanged = true;
				}

				read(bmdDeckLinkFrameMetadataHDRDisplayPrimariesRedY, 3, "red_y");
				if (!CieEquals(m_videoHdrData.displayPrimaryRedY, doubleValue))
				{
					m_videoHdrData.displayPrimaryRedY = doubleValue;
					videoStateChanged = true;
				}

				read(bmdDeckLinkFrameMetadataHDRDisplayPrimariesGreenX, 4, "green_x");
				if (!CieEquals(m_videoHdrData.displayPrimaryGreenX, doubleValue))
				{
					m_videoHdrData.displayPrimaryGreenX = doubleValue;
					videoStateChanged = true;
				}

				read(bmdDeckLinkFrameMetadataHDRDisplayPrimariesGreenY, 5, "green_y");
				if (!CieEquals(m_videoHdrData.displayPrimaryGreenY, doubleValue))
				{
					m_videoHdrData.displayPrimaryGreenY = doubleValue;
					videoStateChanged = true;
				}

				// White point
				read(bmdDeckLinkFrameMetadataHDRWhitePointX, 6, "white_x");
				if (!CieEquals(m_videoHdrData.whitePointX, doubleValue))
				{
					m_videoHdrData.whitePointX = doubleValue;
					videoStateChanged = true;
				}

				read(bmdDeckLinkFrameMetadataHDRWhitePointY, 7, "white_y");
				if (!CieEquals(m_videoHdrData.whitePointY, doubleValue))
				{
					m_videoHdrData.whitePointY = doubleValue;
					videoStateChanged = true;
				}

				// Mastering display luminance
				read(bmdDeckLinkFrameMetadataHDRMaxDisplayMasteringLuminance, 8, "master_max");
				if (fabs(m_videoHdrData.masteringDisplayMaxLuminance-doubleValue) > 0.001)
				{
					m_videoHdrData.masteringDisplayMaxLuminance = doubleValue;
					videoStateChanged = true;
				}

				read(bmdDeckLinkFrameMetadataHDRMinDisplayMasteringLuminance, 9, "master_min");
				if (fabs(m_videoHdrData.masteringDisplayMinLuminance - doubleValue) > 0.001)
				{
					m_videoHdrData.masteringDisplayMinLuminance = doubleValue;
					videoStateChanged = true;
				}

				// MaxCLL MaxFALL
				read(bmdDeckLinkFrameMetadataHDRMaximumContentLightLevel, 10, "max_cll");
				if (m_videoHdrData.maxCll != doubleValue)
				{
					m_videoHdrData.maxCll = doubleValue;
					videoStateChanged = true;
				}

				read(bmdDeckLinkFrameMetadataHDRMaximumFrameAverageLightLevel, 11, "max_fall");
				if (m_videoHdrData.maxFall != doubleValue)
				{
					m_videoHdrData.maxFall = doubleValue;
					videoStateChanged = true;
				}
			}
			else
			{
				// SDR content or no HDR metadata - clear HDR state if previously had HDR data
				if (m_videoHasHdrData)
				{
					m_videoHasHdrData = false;
					videoStateChanged = true;
					// Note: For SDR content, we skip all 15 HDR metadata COM calls above
					// This eliminates ~900 unnecessary COM calls per second for 59.94fps SDR content
				}
			}
		}

		// Emit on transitions only. No additional COM reads or file I/O.
		const unsigned hdrReadStatus = failedFields | (hdrFlag ? 0x1000u : 0u) |
			(metadataExtensions ? 0x2000u : 0u) | (eotfResult != S_OK ? 0x4000u : 0u) |
			(colorspaceResult != S_OK ? 0x8000u : 0u) |
			(eotfResult == S_OK && observedEotf != m_videoEotf ? 0x10000u : 0u);
		if (videoStateChanged || hdrReadStatus != m_lastHdrReadStatus)
		{
			m_lastHdrReadStatus = hdrReadStatus;
			const bool usable = m_videoHasHdrData && m_videoHdrData.IsValid();
			const char* status = !metadataExtensions ? "interface-unavailable" :
				!hdrFlag ? "flag-absent" : !usable ? "validation-rejected" : "accepted";
			// Never label retained values as measurements on a missing block.
			const HDRData empty;
			const HDRData& h = metadataExtensions && hdrFlag ? m_videoHdrData : empty;
			DebugLog::Log("DeckLink HDR observation: generation=%llu capture_counter=%llu input=%d "
				"accepted_eotf=%lld accepted_colorspace=%lld read_eotf=%lld eotf_hr=0x%08lx "
				"read_colorspace=%lld colorspace_hr=0x%08lx "
				"flag=%d status=%s state_change=%d usable=%d failed_mask=0x%03x first_failed=%s hr=0x%08lx "
				"r=%.5f,%.5f g=%.5f,%.5f b=%.5f,%.5f white=%.5f,%.5f master=%.5f..%.1f cll=%.1f fall=%.1f",
				static_cast<unsigned long long>(InputSignalGeneration()),
				static_cast<unsigned long long>(m_capturedVideoFrameCount.load()), int(hasInput),
				m_videoEotf, m_videoColorSpace, eotfResult == S_OK ? observedEotf : BMD_EOTF_INVALID,
				static_cast<unsigned long>(eotfResult),
				colorspaceResult == S_OK ? observedColorspace : BMD_COLOR_SPACE_INVALID,
				static_cast<unsigned long>(colorspaceResult),
				int(hdrFlag), status, int(videoStateChanged), int(usable), failedFields, firstField,
				static_cast<unsigned long>(firstFailure), h.displayPrimaryRedX, h.displayPrimaryRedY,
				h.displayPrimaryGreenX, h.displayPrimaryGreenY, h.displayPrimaryBlueX, h.displayPrimaryBlueY,
				h.whitePointX, h.whitePointY, h.masteringDisplayMinLuminance, h.masteringDisplayMaxLuminance,
				h.maxCll, h.maxFall);
		}

		if (videoStateChanged)
		{
			if (!SendVideoStateCallback(captureRunToken))
				return E_FAIL;
		}

		void* data;
		if (FAILED(videoFrame->GetBytes(&data)))
			throw std::runtime_error("Failed to get video frame bytes");

		VideoFrame vpVideoFrame(
			data, m_capturedVideoFrameCount,
			timingClockFrameTime, videoFrame, captureTimingClockFrameTime);
		vpVideoFrame.SetInputSignalGeneration(InputSignalGeneration());

		m_callback->OnCaptureDeviceVideoFrame(
			this, captureRunToken, vpVideoFrame);
	}  // videoFrame

	return S_OK;
	}, [](const char* error)
	{
		DebugLog::Log("BlackMagic: VideoInputFrameArrived exception contained: %s", error);
	});
}

//
// IDeckLinkProfileCallback
//


HRESULT	STDMETHODCALLTYPE BlackMagicDeckLinkCaptureDevice::ProfileChanging(
	IDeckLinkProfile* profileToBeActivated, BOOL streamsWillBeForcedToStop)
{
	return CaptureCallbackBoundary([&]() -> HRESULT
	{
	// WARNING: Called from some internal capture card thread!

	if (streamsWillBeForcedToStop)
	{
		// TODO: Handle properly by stopping and informing the client through the state callback
		throw std::runtime_error("Profile changed and forced to stop, not yet implemented");
	}

	return S_OK;
	}, [](const char* error)
	{
		DebugLog::Log("BlackMagic: ProfileChanging exception contained: %s", error);
	});
}


HRESULT	STDMETHODCALLTYPE BlackMagicDeckLinkCaptureDevice::ProfileActivated(IDeckLinkProfile* activatedProfile)
{
	// WARNING: Called from some internal capture card thread!
	// TODO: Do we need to do anything here?

	return S_OK;
}


//
// IDeckLinkNotificationCallback
//


HRESULT BlackMagicDeckLinkCaptureDevice::Notify(BMDNotifications topic, uint64_t param1, uint64_t param2)
{
	return CaptureCallbackBoundary([&]() -> HRESULT
	{
	// WARNING: Called from some internal capture card thread!

	switch (topic)
	{

	case bmdPreferencesChanged:
		throw std::runtime_error("Preference change not implemented");
		break;

	case bmdStatusChanged:
		OnNotifyStatusChanged(static_cast<BMDDeckLinkStatusID>(param1));
		break;

	default:
		throw std::runtime_error("Unknown BMDNotifications");
	}

	return S_OK;
	}, [](const char* error)
	{
		DebugLog::Log("BlackMagic: Notify exception contained: %s", error);
	});
}

//
// IUnknown
//


HRESULT	BlackMagicDeckLinkCaptureDevice::QueryInterface(REFIID iid, LPVOID* ppv)
{
	if (!ppv)
		return E_INVALIDARG;

	// Initialise the return result
	*ppv = nullptr;

	// Obtain the IUnknown interface and compare it the provided REFIID
	if (iid == IID_IUnknown)
	{
		*ppv = this;
		AddRef();
		return S_OK;
	}
	else if (iid == IID_IDeckLinkInputCallback)
	{
		*ppv = static_cast<IDeckLinkInputCallback*>(this);
		AddRef();
		return S_OK;
	}

	return E_NOINTERFACE;
}


ULONG BlackMagicDeckLinkCaptureDevice::AddRef(void)
{
	return ++m_refCount;
}


ULONG BlackMagicDeckLinkCaptureDevice::Release(void)
{
	ULONG newRefValue = --m_refCount;
	if (newRefValue == 0)
		delete this;

	return newRefValue;
}


void BlackMagicDeckLinkCaptureDevice::ResetVideoState()
{
	{ std::lock_guard<std::mutex> lock(m_deliveryMutex); m_delivery.Reset(); }
	m_videoFrameSeen = false;
	m_bmdPixelFormat = BMD_PIXEL_FORMAT_INVALID;
	m_bmdDisplayMode = BMD_DISPLAY_MODE_INVALID;
	m_videoHasInputSource = false;
	m_videoEotf = BMD_EOTF_INVALID;
	m_ignoredVideoEotf = BMD_EOTF_INVALID;
	m_videoColorSpace = BMD_COLOR_SPACE_INVALID;
	m_videoHasHdrData = false;
	m_lastHdrReadStatus = 0;

	ZeroMemory(&m_videoHdrData, sizeof(m_videoHdrData));
}


bool BlackMagicDeckLinkCaptureDevice::SendVideoStateCallback(
	CaptureRunToken captureRunToken)
{
	// WARNING: Called from some internal capture card thread!

	assert(m_callback);

	const bool hasValidVideoState =
		(m_videoFrameSeen) &&
		(m_bmdPixelFormat != BMD_PIXEL_FORMAT_INVALID) &&
		(m_bmdDisplayMode != BMD_DISPLAY_MODE_INVALID) &&
		(m_videoHasInputSource) &&
		(m_videoEotf != BMD_EOTF_INVALID) &&
		(m_videoColorSpace != BMD_COLOR_SPACE_INVALID);

	const bool hasValidHdrData =
		m_videoHasHdrData &&
		m_videoHdrData.IsValid();

	//
	// Build and send reply
	//

	try
	{

		VideoStateComPtr videoState = new VideoState();
		if (!videoState)
			throw std::runtime_error("Failed to alloc VideoStateComPtr");

		// Not valid, don't send
		if (!hasValidVideoState)
		{
			videoState->valid = false;
		}
		// Valid state, send
		else
		{
			assert(m_videoFrameSeen);
			assert(m_videoHasInputSource);
			assert(m_bmdPixelFormat != BMD_PIXEL_FORMAT_INVALID);
			assert(m_bmdDisplayMode != BMD_DISPLAY_MODE_INVALID);
			assert(m_videoEotf != BMD_EOTF_INVALID);
			assert(m_videoColorSpace != BMD_COLOR_SPACE_INVALID);

			videoState->valid = true;
			videoState->displayMode = Translate(m_bmdDisplayMode,m_bmdFieldDominance);
			videoState->eotf = TranslateEOTF(m_videoEotf);
			videoState->colorspace = Translate(
				(BMDColorspace)m_videoColorSpace,
				videoState->displayMode->FrameHeight());
			videoState->invertedVertical = m_videoInvertedVertical;
			videoState->videoFrameEncoding = Translate(m_bmdPixelFormat, videoState->colorspace);

			// Build a fresh copy of the HDR data if valid
			if (hasValidHdrData)
			{
				videoState->hdrData = std::make_shared<HDRData>();
				*(videoState->hdrData) = m_videoHdrData;
			}
		}

		m_callback->OnCaptureDeviceVideoStateChange(
			this, captureRunToken, videoState);
	}
	catch (const std::runtime_error& e)
	{
		wchar_t* ew = ToString(e.what());
		Error(ew);
		delete[] ew;

		return false;
	}

	return true;
}


void BlackMagicDeckLinkCaptureDevice::SendCardStateCallback()
{
	// WARNING: Called from some internal capture card thread!

	assert(m_deckLinkStatus);

	if (!m_callback)
		return;

	CaptureDeviceCardStateComPtr cardState = new CaptureDeviceCardState();
	if (!cardState)
		throw std::runtime_error("Failed to alloc CaptureDeviceCardStateComPtr");

	LONGLONG intValue;
	BOOL boolValue;

	//
	// Input data
	//

	IF_S_OK(m_deckLinkStatus->GetFlag(bmdDeckLinkStatusVideoInputSignalLocked, &boolValue))
		cardState->inputLocked = boolValue ? InputLocked::YES : InputLocked::NO;

	IF_S_OK(m_deckLinkStatus->GetInt(bmdDeckLinkStatusDetectedVideoInputMode, &intValue))
		cardState->inputDisplayMode = Translate((BMDDisplayMode)intValue);

	IF_S_OK(m_deckLinkStatus->GetInt(bmdDeckLinkStatusDetectedVideoInputFormatFlags, &intValue))
	{
		cardState->inputEncoding = TranslateColorFormat((BMDDetectedVideoInputFormatFlags)intValue);
		cardState->inputBitDepth = TranslateBithDepth((BMDDetectedVideoInputFormatFlags)intValue);
	}

	//
	// Other
	//
	CString s;

	if (m_deckLinkStatus->GetInt(bmdDeckLinkStatusPCIExpressLinkWidth, &intValue) == S_OK)
	{
		s.Format(_T("PCIe link width: %lld"), intValue);
		cardState->other.push_back(s);
	}

	if (m_deckLinkStatus->GetInt(bmdDeckLinkStatusPCIExpressLinkSpeed, &intValue) == S_OK)
	{
		s.Format(_T("PCIe link speed: %lld"), intValue);
		cardState->other.push_back(s);
	}

	//
	// Send
	//
	m_callback->OnCaptureDeviceCardStateChange(cardState);
}


void BlackMagicDeckLinkCaptureDevice::UpdateState(CaptureDeviceState state)
{
	// WARNING: Called from some internal capture card thread!

	assert(state != m_state);  // Double state is not allowed
	m_state = state;

	if (m_callback)
		m_callback->OnCaptureDeviceState(state);
}


void BlackMagicDeckLinkCaptureDevice::Error(const CString& error)
{
	// WARNING: Can be called from any thread.
	{ std::lock_guard<std::mutex> lock(m_deliveryMutex); m_delivery.Reset(); }

	if (m_callback)
		m_callback->OnCaptureDeviceError(error);

	// TODO: Stop capture and return error state?
}

//
// Internal helpers
//


void BlackMagicDeckLinkCaptureDevice::OnNotifyStatusChanged(BMDDeckLinkStatusID statusID)
{
	// WARNING: Called from some internal capture card thread!

	if (!m_deckLinkInput)
		return;

	switch (statusID)
	{
	// Device state changed
	case bmdDeckLinkStatusBusy:
		OnLinkStatusBusyChange();
		break;

	// Card state changed.
	case bmdDeckLinkStatusVideoInputSignalLocked:
	case bmdDeckLinkStatusDetectedVideoInputFieldDominance:
	case bmdDeckLinkStatusDetectedVideoInputMode:
	case bmdDeckLinkStatusDetectedVideoInputFormatFlags:
		SendCardStateCallback();
		break;

	// Video state changed
	case bmdDeckLinkStatusCurrentVideoInputPixelFormat:
	case bmdDeckLinkStatusDetectedVideoInputColorspace:
	case bmdDeckLinkStatusCurrentVideoInputMode:
		// not used as we get these from from the frame and format callbacks
		break;

	// All others ignored
	default:
		break;
	}
}


void BlackMagicDeckLinkCaptureDevice::OnLinkStatusBusyChange()
{
	// WARNING: Called from some internal capture card thread!

	LONGLONG intValue;
	IF_NOT_S_OK(m_deckLinkStatus->GetInt(bmdDeckLinkStatusBusy, &intValue))
		throw std::runtime_error("Failed to call bmdDeckLinkStatusBusy");

	const bool captureBusy = (intValue & bmdDeviceCaptureBusy);

	if (captureBusy)
	{
		assert(m_state == CaptureDeviceState::CAPTUREDEVICESTATE_READY);
		UpdateState(CaptureDeviceState::CAPTUREDEVICESTATE_CAPTURING);
	}
	else
	{
		assert(m_state == CaptureDeviceState::CAPTUREDEVICESTATE_CAPTURING);
		ResetVideoState();
		UpdateState(CaptureDeviceState::CAPTUREDEVICESTATE_READY);
	}
}
