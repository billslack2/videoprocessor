/*
 * Copyright(C) 2026 Bill Slack
 *
 * This program is free software: you can redistribute it and/or modify it under the terms of the
 * GNU General Public License as published by the Free Software Foundation, version 3.
 */

#pragma once

#include "ConversionRowWork.h"

#include <Windows.h>
#include <VideoFrameEncoding.h>

#include <video_frame_formatter/IVideoFrameFormatter.h>


/** Converts DeckLink r210, R10b/R10l, or SMPTE 268M R12B/R12L packed RGB to 10-bit P010. */
class CDeckLinkRGBToP010VideoFrameFormatter : public IVideoFrameFormatter
{
public:
	enum class ConversionMethod
	{
		AUTO,
		SCALAR,
		AVX2,
	};

	CDeckLinkRGBToP010VideoFrameFormatter();
	~CDeckLinkRGBToP010VideoFrameFormatter() override = default;

	CDeckLinkRGBToP010VideoFrameFormatter(const CDeckLinkRGBToP010VideoFrameFormatter&) = delete;
	CDeckLinkRGBToP010VideoFrameFormatter& operator=(const CDeckLinkRGBToP010VideoFrameFormatter&) = delete;

	void OnVideoState(VideoStateComPtr& videoState) override;
	bool FormatVideoFrame(const VideoFrame& inFrame, BYTE* outBuffer) override;
	LONG GetOutFrameSize() const override;
	VideoFrameFormatterOutputContract GetOutputContract() const override;
	void GetConversionPerformance(double& currentUs, double& avg10s, double& max10s) const override;
	void SetConversionMethod(ConversionMethod method) { m_conversionMethod = method; }
	ConversionMethod GetConversionMethod() const { return m_conversionMethod; }

private:
	struct RGB10
	{
		uint16_t r;
		uint16_t g;
		uint16_t b;
	};

	static constexpr size_t PERFORMANCE_WINDOW_SIZE = 600;
	// Five reusable workers plus the delivery thread keep 4K60 conversion below one
	// frame period without creating or destroying threads in the hot path.
	static constexpr uint32_t MAX_WORKERS = 5;

	VideoFrameEncoding m_encoding = VideoFrameEncoding::UNKNOWN;
	uint32_t m_width = 0;
	uint32_t m_height = 0;
	uint32_t m_inputStride = 0;
	LONG m_outFrameSize = 0;
	bool m_useBT2020 = false;
	bool m_hasAVX2 = false;
	ConversionMethod m_conversionMethod = ConversionMethod::AUTO;
	double m_conversionTimes[PERFORMANCE_WINDOW_SIZE] = {};
	size_t m_conversionTimeIndex = 0;
	size_t m_conversionTimeCount = 0;
	double m_lastConversionTimeUs = 0.0;

	ConversionRowWork<MAX_WORKERS> m_rowWork;

	void AddPerformanceSample(double timeUs);
	void ConvertRowPairs(const uint8_t* sourceFrame, uint16_t* destinationY,
		uint16_t* destinationUV, uint32_t firstPair, uint32_t pairCount) const;
	void ConvertLimited10RowPairsAVX2(const uint8_t* sourceFrame,
		uint16_t* destinationY, uint16_t* destinationUV,
		uint32_t firstPair, uint32_t pairCount) const;
	void ConvertR12RowPairsAVX2(const uint8_t* sourceFrame,
		uint16_t* destinationY, uint16_t* destinationUV,
		uint32_t firstPair, uint32_t pairCount) const;
	void ReadPixelPair(const uint8_t* source, uint32_t pixelPairIndex,
		RGB10& first, RGB10& second) const noexcept;
};
