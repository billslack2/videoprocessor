/*
 * Copyright(C) 2025 Dennis Fleurbaaij <mail@dennisfleurbaaij.com>
 *
 * This program is free software: you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 3.
 * This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.
 * You should have received a copy of the GNU General Public License along with this program. If not, see < https://www.gnu.org/licenses/>.
 */

#include <pch.h>
#include <DisplayRasterInfo.h>
#include <OsdTimingPolicy.h>
#include <PresentationRates.h>
#include <MotionConfig.h>
#include "StatsOverlayWindow.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <sstream>
#include <iomanip>

// Bitmap rasterizer only: the active renderer owns OSD presentation.
StatsOverlayWindow::StatsOverlayWindow()
	: m_font(nullptr), m_alphaFont(nullptr)
{
}

StatsOverlayWindow::~StatsOverlayWindow()
{
	Destroy();
}

bool StatsOverlayWindow::Initialize()
{
	if (m_font && m_alphaFont)
		return true;
	Destroy();
	m_font = CreateFont(LINE_HEIGHT, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
		DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
		CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, TEXT("Consolas"));
	m_alphaFont = CreateFont(ALPHA_LINE_HEIGHT, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
		DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
		CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, TEXT("Consolas"));
	if (m_font && m_alphaFont)
		return true;
	Destroy();
	return false;
}

void StatsOverlayWindow::Destroy()
{
	if (m_font)
	{
		DeleteObject(m_font);
		m_font = nullptr;
	}

	if (m_alphaFont)
	{
		DeleteObject(m_alphaFont);
		m_alphaFont = nullptr;
	}
}

void StatsOverlayWindow::UpdateStats(const StatsData& stats)
{
	std::lock_guard<std::mutex> lock(m_statsMutex);
	m_stats = stats;
}

void StatsOverlayWindow::UpdateAspectRatio(const CString& ratio, const CString& name)
{
	std::lock_guard<std::mutex> lock(m_statsMutex);
	m_stats.aspectRatio = ratio;
	m_stats.aspectName = name;
}

bool StatsOverlayWindow::RenderBgra(
	std::vector<uint8_t>& pixels, int& width, int& height, int& stride)
{
	if (!Initialize())
		return false;
	StatsData stats;
	{
		std::lock_guard<std::mutex> lock(m_statsMutex);
		stats = m_stats;
	}
	HDC screen = GetDC(nullptr);
	HDC memory = screen ? CreateCompatibleDC(screen) : nullptr;
	if (!memory)
	{
		if (screen) ReleaseDC(nullptr, screen);
		return false;
	}
	HGDIOBJ oldFont = SelectObject(memory, stats.isAlphaRenderer ? m_alphaFont : m_font);
	const auto rows = StatsOverlayLayout::Arrange(memory, BuildStatsRows(stats));
	SelectObject(memory, oldFont);
	width = WINDOW_WIDTH;
	height = StatsOverlayLayout::Height(rows);
	stride = width * 4;
	BITMAPINFO info{};
	info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
	info.bmiHeader.biWidth = width;
	info.bmiHeader.biHeight = -height;
	info.bmiHeader.biPlanes = 1;
	info.bmiHeader.biBitCount = 32;
	info.bmiHeader.biCompression = BI_RGB;
	void* bits = nullptr;
	HBITMAP bitmap = CreateDIBSection(
		screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
	ReleaseDC(nullptr, screen);
	if (!bitmap || !memory || !bits)
	{
		if (memory) DeleteDC(memory);
		if (bitmap) DeleteObject(bitmap);
		return false;
	}
	HGDIOBJ oldBitmap = SelectObject(memory, bitmap);
	RECT rect{ 0, 0, width, height };
	HBRUSH brush = CreateSolidBrush(BACKGROUND_COLOR);
	FillRect(memory, &rect, brush);
	DeleteObject(brush);
	DrawStats(memory, rows, stats.isAlphaRenderer);
	SelectObject(memory, oldBitmap);
	pixels.assign(
		static_cast<uint8_t*>(bits),
		static_cast<uint8_t*>(bits) + static_cast<size_t>(stride) * height);
	for (size_t i = 3; i < pixels.size(); i += 4)
		pixels[i] = 220;
	DeleteDC(memory);
	DeleteObject(bitmap);
	return true;
}


CStringW StatsData::ProfileText(const std::string& text)
{
	const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
		text.c_str(), -1, nullptr, 0);
	if (size > 0)
	{
		CStringW wide;
		wchar_t* buffer = wide.GetBuffer(size);
		const bool decoded = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
			text.c_str(), -1, buffer, size) == size;
		wide.ReleaseBuffer(decoded ? size - 1 : 0);
		if (decoded)
			return wide;
	}
	// Legacy non-UTF-8 config labels use the Windows code page.
	return CStringW(text.c_str());
}

bool StatsOverlayWindow::RenderProfileChangesBgra(
	const std::vector<ProfileChangeOverlay::Item>& items,
	uint8_t opacity, std::vector<uint8_t>& pixels,
	int& width, int& height, int& stride, unsigned long long animationTick)
{
	if (items.empty() || opacity == 0)
		return false;

	HDC screen = GetDC(nullptr);
	HDC memory = screen ? CreateCompatibleDC(screen) : nullptr;
	if (screen) ReleaseDC(nullptr, screen);
	if (!memory) return false;

	HFONT labelFont = CreateFont(14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
		DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
		CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, TEXT("Segoe UI"));
	HFONT valueFont = CreateFont(22, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
		DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
		CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, TEXT("Segoe UI"));
	if (!labelFont || !valueFont)
	{
		if (labelFont) DeleteObject(labelFont);
		if (valueFont) DeleteObject(valueFont);
		DeleteDC(memory);
		return false;
	}

	constexpr int horizontalPadding = 12;
	constexpr int separatorGap = 12;
	constexpr int minimumColumnWidth = 90;
	constexpr int indicatorDiameter = 10;
	constexpr int indicatorGap = 7;
	struct Column
	{
		CStringW label;
		CStringW value;
		int width;
	};
	std::vector<Column> columns;
	columns.reserve(items.size());
	for (const auto& item : items)
	{
		const CStringW label = StatsData::ProfileText(item.label);
		const CStringW value = StatsData::ProfileText(item.value);
		SIZE labelSize{};
		SIZE valueSize{};
		HGDIOBJ oldFont = SelectObject(memory, labelFont);
		GetTextExtentPoint32W(memory, label, label.GetLength(), &labelSize);
		SelectObject(memory, valueFont);
		GetTextExtentPoint32W(memory, value, value.GetLength(), &valueSize);
		SelectObject(memory, oldFont);
		const int indicatorWidth = item.indicator ==
			ProfileChangeOverlay::Item::Indicator::None ? 0 :
			indicatorDiameter + indicatorGap;
		const int columnWidth = (std::max)(minimumColumnWidth,
			static_cast<int>((std::max)(labelSize.cx,
				valueSize.cx + indicatorWidth)) +
			horizontalPadding * 2);
		columns.push_back({ label, value, columnWidth });
	}

	width = 4;
	for (const auto& column : columns) width += column.width;
	width += separatorGap * static_cast<int>(items.size() - 1);
	height = 64;
	stride = width * 4;
	BITMAPINFO info{};
	info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
	info.bmiHeader.biWidth = width;
	info.bmiHeader.biHeight = -height;
	info.bmiHeader.biPlanes = 1;
	info.bmiHeader.biBitCount = 32;
	info.bmiHeader.biCompression = BI_RGB;
	void* bits = nullptr;
	HBITMAP bitmap = CreateDIBSection(memory, &info, DIB_RGB_COLORS,
		&bits, nullptr, 0);
	if (!bitmap || !bits)
	{
		if (bitmap) DeleteObject(bitmap);
		DeleteObject(labelFont);
		DeleteObject(valueFont);
		DeleteDC(memory);
		return false;
	}
	std::memset(bits, 0, static_cast<size_t>(stride) * height);
	HGDIOBJ oldBitmap = SelectObject(memory, bitmap);
	SetBkMode(memory, TRANSPARENT);
	// GDI writes this DIB as BGRA while the native overlay upload presents the
	// first color byte as red. Swap red and blue at drawing time so the on-screen
	// colors match the design values below.
	const auto overlayColor = [](BYTE red, BYTE green, BYTE blue)
	{
		return RGB(blue, green, red);
	};
	RECT panel{ 0, 0, width, height };
	HBRUSH background = CreateSolidBrush(overlayColor(20, 29, 37));
	HPEN panelPen = CreatePen(PS_SOLID, 1, overlayColor(66, 82, 94));
	HGDIOBJ oldBrush = SelectObject(memory, background);
	HGDIOBJ oldPen = SelectObject(memory, panelPen);
	RoundRect(memory, panel.left, panel.top, panel.right, panel.bottom, 8, 8);
	SelectObject(memory, oldBrush);
	SelectObject(memory, oldPen);
	DeleteObject(background);
	DeleteObject(panelPen);

	RECT accent{ 0, 0, 4, height };
	HBRUSH accentBrush = CreateSolidBrush(overlayColor(0, 190, 210));
	FillRect(memory, &accent, accentBrush);
	DeleteObject(accentBrush);

	int x = 4;
	for (size_t index = 0; index < items.size(); ++index)
	{
		const auto& column = columns[index];
		SelectObject(memory, labelFont);
		SetTextColor(memory, overlayColor(174, 187, 197));
		TextOutW(memory, x + horizontalPadding, 8,
			column.label, column.label.GetLength());
		SelectObject(memory, valueFont);
		SetTextColor(memory, overlayColor(248, 250, 252));
		int valueX = x + horizontalPadding;
		if (items[index].indicator !=
			ProfileChangeOverlay::Item::Indicator::None)
		{
            if (items[index].indicator == ProfileChangeOverlay::Item::Indicator::Preparing) {
                // Small twelve-segment ring, one quiet revolution every 1.6 seconds.
                const int phase = static_cast<int>((animationTick % 1600) * 12 / 1600);
                for (int segment = 0; segment < 12; ++segment) {
                    const int age = (segment - phase + 12) % 12;
                    const double intensity = 0.25 + 0.75 * (11 - age) / 11.0;
                    HPEN pen = CreatePen(PS_SOLID, 1, overlayColor(
                        static_cast<BYTE>(174 * intensity), static_cast<BYTE>(187 * intensity),
                        static_cast<BYTE>(197 * intensity)));
                    HGDIOBJ previous = SelectObject(memory, pen);
                    const double angle = segment * 6.283185307179586 / 12;
                    const double cx = valueX + 5, cy = 40;
                    MoveToEx(memory, static_cast<int>(cx + 3 * std::cos(angle)),
                        static_cast<int>(cy + 3 * std::sin(angle)), nullptr);
                    LineTo(memory, static_cast<int>(cx + 5 * std::cos(angle)),
                        static_cast<int>(cy + 5 * std::sin(angle)));
                    SelectObject(memory, previous); DeleteObject(pen);
                }
            } else {
			const bool enabled = items[index].indicator ==
				ProfileChangeOverlay::Item::Indicator::On;
			const COLORREF color = enabled ? overlayColor(52, 211, 153) :
				overlayColor(148, 163, 184);
			HPEN indicatorPen = CreatePen(PS_SOLID, 2, color);
			HBRUSH indicatorBrush = enabled ? CreateSolidBrush(color) :
				static_cast<HBRUSH>(GetStockObject(HOLLOW_BRUSH));
			HGDIOBJ previousPen = SelectObject(memory, indicatorPen);
			HGDIOBJ previousBrush = SelectObject(memory, indicatorBrush);
			Ellipse(memory, valueX, 35, valueX + indicatorDiameter,
				35 + indicatorDiameter);
			SelectObject(memory, previousBrush);
			SelectObject(memory, previousPen);
			if (enabled) DeleteObject(indicatorBrush);
			DeleteObject(indicatorPen);
            }
			valueX += indicatorDiameter + indicatorGap;
		}
		TextOutW(memory, valueX, 29,
			column.value, column.value.GetLength());
		x += column.width;
		if (index + 1 < items.size())
		{
			HPEN separator = CreatePen(
				PS_SOLID, 1, overlayColor(76, 91, 103));
			HGDIOBJ previousPen = SelectObject(memory, separator);
			MoveToEx(memory, x + separatorGap / 2, 11, nullptr);
			LineTo(memory, x + separatorGap / 2, height - 11);
			SelectObject(memory, previousPen);
			DeleteObject(separator);
			x += separatorGap;
		}
	}

	SelectObject(memory, oldBitmap);
	pixels.assign(static_cast<uint8_t*>(bits),
		static_cast<uint8_t*>(bits) + static_cast<size_t>(stride) * height);
	const uint8_t alpha = static_cast<uint8_t>(
		(static_cast<unsigned int>(opacity) * 224) / 255);
	for (size_t index = 0; index + 3 < pixels.size(); index += 4)
	{
		pixels[index + 3] = (pixels[index] || pixels[index + 1] ||
			pixels[index + 2]) ? alpha : 0;
	}
	DeleteObject(bitmap);
	DeleteObject(labelFont);
	DeleteObject(valueFont);
	DeleteDC(memory);
	return true;
}

bool StatsOverlayWindow::RenderSweepBannerBgra(const CString& status,
	SweepBannerState state,
	std::vector<uint8_t>& pixels, int& width, int& height, int& stride)
{
	if (status.IsEmpty())
		return false;
	width = 1400;
	height = 390;
	stride = width * 4;
	BITMAPINFO info{};
	info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
	info.bmiHeader.biWidth = width;
	info.bmiHeader.biHeight = -height;
	info.bmiHeader.biPlanes = 1;
	info.bmiHeader.biBitCount = 32;
	info.bmiHeader.biCompression = BI_RGB;
	void* bits = nullptr;
	HDC screen = GetDC(nullptr);
	HBITMAP bitmap = CreateDIBSection(
		screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
	HDC memory = bitmap ? CreateCompatibleDC(screen) : nullptr;
	ReleaseDC(nullptr, screen);
	if (!bitmap || !memory || !bits)
	{
		if (memory) DeleteDC(memory);
		if (bitmap) DeleteObject(bitmap);
		return false;
	}
	HGDIOBJ oldBitmap = SelectObject(memory, bitmap);
	RECT rect{ 0, 0, width, height };
	HBRUSH background = CreateSolidBrush(RGB(15, 45, 68));
	FillRect(memory, &rect, background);
	DeleteObject(background);
	const COLORREF stateColor = state == SweepBannerState::Passed ? RGB(50, 230, 110) :
		state == SweepBannerState::Expected ? RGB(80, 210, 235) :
		state == SweepBannerState::Measure ? RGB(255, 190, 0) :
		state == SweepBannerState::Failed ? RGB(255, 75, 75) : RGB(255, 190, 0);
	const CString stateLabel = state == SweepBannerState::Passed ? L"PASS" :
		state == SweepBannerState::Expected ? L"EXPECTED" :
		state == SweepBannerState::Measure ? L"MEASURE" :
		state == SweepBannerState::Failed ? L"FAIL" : L"TESTING";
	HBRUSH border = CreateSolidBrush(stateColor);
	FrameRect(memory, &rect, border);
	DeleteObject(border);
	SetBkMode(memory, TRANSPARENT);
	HFONT titleFont = CreateFont(36, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
		DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
		CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, TEXT("Consolas"));
	HFONT stateFont = CreateFont(58, 0, 0, 0, FW_HEAVY, FALSE, FALSE, FALSE,
		DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
		CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, TEXT("Consolas"));
	HFONT valueFont = CreateFont(32, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
		DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
		CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, TEXT("Consolas"));
	HFONT oldFont = static_cast<HFONT>(SelectObject(memory, titleFont));
	SetTextColor(memory, RGB(220, 235, 245));
	const CString title(TEXT("VP OUTPUT SWEEP - ACTIVE TEST"));
	TextOut(memory, 26, 16, title, title.GetLength());
	SelectObject(memory, stateFont);
	SetTextColor(memory, stateColor);
	TextOut(memory, 26, 86, stateLabel, stateLabel.GetLength());
	CString value(status);
	SelectObject(memory, valueFont);
	SetTextColor(memory, RGB(255, 255, 255));
	RECT valueRect{ 330, 86, width - 28, height - 18 };
	::DrawText(memory, value, -1, &valueRect,
		DT_LEFT | DT_TOP | DT_WORDBREAK | DT_NOPREFIX);
	SelectObject(memory, oldFont);
	DeleteObject(titleFont);
	DeleteObject(stateFont);
	DeleteObject(valueFont);
	SelectObject(memory, oldBitmap);
	pixels.assign(static_cast<uint8_t*>(bits),
		static_cast<uint8_t*>(bits) + static_cast<size_t>(stride) * height);
	for (size_t i = 3; i < pixels.size(); i += 4)
		pixels[i] = 255;
	DeleteDC(memory);
	DeleteObject(bitmap);
	return true;
}

bool StatsOverlayWindow::RenderSweepSummaryBgra(
	const std::vector<SweepSummaryItem>& items, size_t page, size_t itemsPerPage,
	std::vector<uint8_t>& pixels, int& width, int& height, int& stride)
{
	if (items.empty() || itemsPerPage == 0)
		return false;
	const size_t pageCount = (items.size() + itemsPerPage - 1) / itemsPerPage;
	page %= pageCount;
	const size_t first = page * itemsPerPage;
	const size_t count = (std::min)(itemsPerPage, items.size() - first);
	width = 1400;
	height = 168 + static_cast<int>(count) * 160;
	stride = width * 4;
	BITMAPINFO info{};
	info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
	info.bmiHeader.biWidth = width;
	info.bmiHeader.biHeight = -height;
	info.bmiHeader.biPlanes = 1;
	info.bmiHeader.biBitCount = 32;
	info.bmiHeader.biCompression = BI_RGB;
	void* bits = nullptr;
	HDC screen = GetDC(nullptr);
	HBITMAP bitmap = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits,
		nullptr, 0);
	HDC memory = bitmap ? CreateCompatibleDC(screen) : nullptr;
	ReleaseDC(nullptr, screen);
	if (!bitmap || !memory || !bits)
	{
		if (memory) DeleteDC(memory);
		if (bitmap) DeleteObject(bitmap);
		return false;
	}
	HGDIOBJ oldBitmap = SelectObject(memory, bitmap);
	RECT rect{ 0, 0, width, height };
	HBRUSH background = CreateSolidBrush(RGB(15, 45, 68));
	FillRect(memory, &rect, background);
	DeleteObject(background);
	HBRUSH border = CreateSolidBrush(RGB(115, 185, 230));
	FrameRect(memory, &rect, border);
	DeleteObject(border);
	SetBkMode(memory, TRANSPARENT);
	HFONT titleFont = CreateFont(36, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
		DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
		CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, TEXT("Consolas"));
	HFONT valueFont = CreateFont(29, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
		DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
		CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, TEXT("Consolas"));
	HFONT oldFont = static_cast<HFONT>(SelectObject(memory, titleFont));
	SetTextColor(memory, RGB(220, 235, 245));
	CString title;
	title.Format(L"VP OUTPUT SWEEP SUMMARY - PAGE %zu/%zu", page + 1, pageCount);
	TextOut(memory, 26, 16, title, title.GetLength());
	const auto countState = [&items](SweepResultState state)
	{
		return static_cast<size_t>(std::count_if(items.begin(), items.end(),
			[state](const SweepSummaryItem& item) { return item.state == state; }));
	};
	const size_t passed = countState(SweepResultState::Passed);
	const size_t expected = countState(SweepResultState::Expected);
	const size_t measure = countState(SweepResultState::Measure);
	const size_t failed = countState(SweepResultState::Failed);
	CString totals;
	totals.Format(L"%zu PASS / %zu EXPECTED / %zu MEASURE / %zu FAIL",
		passed, expected, measure, failed);
	SetTextColor(memory, failed > 0 ? RGB(255, 75, 75) :
		measure > 0 ? RGB(255, 190, 0) :
		expected > 0 ? RGB(80, 210, 235) : RGB(50, 230, 110));
	TextOut(memory, 26, 70, totals, totals.GetLength());
	SelectObject(memory, valueFont);
	int y = 132;
	for (size_t index = first; index < first + count; ++index)
	{
		const SweepSummaryItem& item = items[index];
		const COLORREF color = item.state == SweepResultState::Passed ? RGB(50, 230, 110) :
			item.state == SweepResultState::Expected ? RGB(80, 210, 235) :
			item.state == SweepResultState::Measure ? RGB(255, 190, 0) : RGB(255, 75, 75);
		const CString verdict = item.state == SweepResultState::Passed ? L"PASS" :
			item.state == SweepResultState::Expected ? L"EXPECTED" :
			item.state == SweepResultState::Measure ? L"MEASURE" : L"FAIL";
		SetTextColor(memory, color);
		TextOut(memory, 26, y, verdict, verdict.GetLength());
		SetTextColor(memory, RGB(255, 255, 255));
		RECT labelRect{ 270, y, width - 28, y + 70 };
		::DrawText(memory, item.label, -1, &labelRect,
			DT_LEFT | DT_TOP | DT_WORDBREAK | DT_NOPREFIX);
		SetTextColor(memory, RGB(185, 215, 235));
		RECT detailRect{ 270, y + 72, width - 28, y + 150 };
		::DrawText(memory, item.detail, -1, &detailRect,
			DT_LEFT | DT_TOP | DT_WORDBREAK | DT_NOPREFIX);
		y += 160;
	}
	SelectObject(memory, oldFont);
	DeleteObject(titleFont);
	DeleteObject(valueFont);
	SelectObject(memory, oldBitmap);
	pixels.assign(static_cast<uint8_t*>(bits),
		static_cast<uint8_t*>(bits) + static_cast<size_t>(stride) * height);
	for (size_t i = 3; i < pixels.size(); i += 4)
		pixels[i] = 255;
	DeleteDC(memory);
	DeleteObject(bitmap);
	return true;
}

CString StatsData::DtmDisplayName(CString identifier, CString label)
{
    label.Trim();
    if (!label.IsEmpty()) return label;

    // Runtime keys are lowercase. Config encodes spaces as _ and literal underscores as __.
    CString result;
    bool wordStart = true;
    for (int i = 0; i < identifier.GetLength(); ++i) {
        wchar_t ch = identifier[i];
        if (ch == L'_') {
            if (i + 1 < identifier.GetLength() && identifier[i + 1] == L'_')
                ++i;
            else
                ch = L' ';
        }
        if (wordStart && ch >= L'a' && ch <= L'z') ch -= L'a' - L'A';
        result += ch;
        wordStart = ch == L' ' || ch == L'|';
    }
    return result;
}

// PresentMon PresentMode values from the display observer. A flip-model
// swapchain alone cannot tell us how Windows actually showed the picture.
const wchar_t* StatsData::ObservedPresentName() const
{
    if (!isAlphaRenderer) return L"";
    return PresentModeName(observedPresentMode);
}

bool StatsData::HasFilmIntervals() const
{
    return hasPlaybackCounters && !headroom.smoothMotion &&
        playbackPhase == OsdPlaybackSession::Phase::Counting &&
        displayCounters.fresh && !displayCounters.error && filmCadence.eligible && filmCadence.intervals &&
        PresentationConfig::FilmTo60(refreshRate, displayRefreshRate) &&
        PresentationConfig::MatchedSourceRate(filmCadence.sourceHz, refreshRate) &&
        PresentationConfig::MatchedSourceRate(filmCadence.displayHz, displayRefreshRate);
}

CString StatsData::CadenceText() const
{
    if (headroom.smoothMotion) {
        if (!filmFiActive) return L"Smooth Motion";
        // Only Sports can activate FilmFI on 60p input. Neither a selected
        // profile nor a 60 Hz display proves that this schedule is active.
        return MotionConfig::SportsRate(refreshRate) ? L"FilmFI Sports" : L"FilmFI";
    }
    if (!hasPlaybackCounters) return {};
    if (PresentationConfig::MatchedCaptureRate(refreshRate, displayRefreshRate)) return L"1:1";
    if (!PresentationConfig::FilmTo60(refreshRate, displayRefreshRate)) return {};

    // The rates predict the pattern. Only consecutive screen timestamps
    // establish extra refreshes. Never treat a missing observer as a zero.
    if (playbackPhase != OsdPlaybackSession::Phase::Counting)
        return L"3:2 expected   Measuring...";
    const auto& film = filmCadence;
    if (!HasFilmIntervals())
        return L"3:2 expected   Extra refreshes N/A";
    CString text;
    text.Format(L"3:2 expected   %llu extra refresh%s", film.extraRefreshes, film.extraRefreshes == 1 ? L"" : L"es");
    return text;
}

const wchar_t* StatsData::PresentModeName(uint32_t mode)
{
    switch (mode) {
    case 1: return L"Legacy Flip";
    case 2: return L"Legacy Copy";
    case 3: return L"Independent Flip";
    case 4: return L"Composed Flip";
    case 5: return L"Composed Copy (GPU)";
    case 6: return L"Composed Copy (CPU)";
    case 8: return L"Hardware Composed Independent Flip";
    default: return L"";
    }
}

// Round only the displayed intervals. Compute eligibility from the signed
// distance to the threshold in the direction the current trend is moving.
static CString ApproximateInterval(double seconds)
{
    CString value;
    if (seconds > 48 * 3600) return L">48h";
    if (seconds < 1) return L"<1s";
    if (seconds >= 3599.5) value.Format(L"~%.0fh", seconds / 3600);
    else if (seconds >= 59.5) value.Format(L"~%.0fm", seconds / 60);
    else value.Format(L"~%.0fs", seconds);
    return value;
}

void StatsData::UpdateFrameHistory(FrameHistory& saved, uint64_t now, double hz)
{
    frameHistoryText.Empty();
    // A saved single-rate window cannot describe a mixed stream or vice versa.
    if (headroom.smoothMotion || playbackPhase != OsdPlaybackSession::Phase::Counting || !displayCounters.cutoff) {
        saved = {};
        return;
    }
    // Native film on a faster display supplies ~120 samples in five
    // seconds. Test completeness against source cadence, not scanout Hz.
    if (hz>0 && filmCadence.sourceHz>0 && filmCadence.displayHz>0)
        hz=filmCadence.sourceHz;
    if (saved.cutoff != displayCounters.cutoff || now < saved.tick ||
        (hz > 0 && saved.hz > 0 && !PresentationConfig::MatchedSourceRate(saved.hz,hz)) ||
        (displayCounters.lastPresent && displayCounters.lastPresent < saved.present))
        saved = {};

    const bool live = displayCounters.fresh && !displayCounters.error && headroom.frameSamples;
    const double rate = hz > 0 ? hz : saved.hz;
    // Store the same per-draw cost shown live, including the legacy fallback.
    const auto& average = headroom.OsdAverage();
    const auto& peak = headroom.OsdPeak();
    // Allow endpoint rounding. A handful of new samples after a gap
    // must not overwrite the previous complete five-second measurement.
    if (live && rate >= 10 && rate <= 500 && headroom.frameSamples + 2 >= 5*rate) {
        if (displayCounters.lastPresent > saved.present)
            saved = {now,displayCounters.lastPresent,displayCounters.cutoff,rate,average.usedMs,peak.usedMs};
        return;
    }
    if (saved.present && now-saved.tick <= ObservationHistoryMs)
        frameHistoryText.Format(L"%.0f s ago   avg %.2f ms   max %.2f ms",
            (now-saved.tick)/1000.0,saved.average,saved.peak);
    else if (live && rate >= 10 && rate <= 500)
        frameHistoryText.Format(L"Partial   avg %.2f ms   max %.2f ms",average.usedMs,peak.usedMs);
}

CString StatsData::DriftRateText() const
{
    if (!lastDriftRate.IsEmpty()) return lastDriftRate;
    const bool projected=std::isfinite(projectedDifferenceHz) && projectedDifferenceHz!=0;
    const double rate=projected ? projectedDifferenceHz : estimatedDriftHz;
    if (observedHz<=0 || !std::isfinite(rate) || !rate) return L"Measuring trend";
    CString text;
    text.Format(L"%+.1f ms/h",3600000.0*rate/observedHz);
    if (!driftFromRates && driftEvidenceSeconds>=60)
        text.AppendFormat(L"   %.0f s fit",driftEvidenceSeconds);
    else if (!projected)
        text+=driftFromRates ? L" (rates)" : L" (estimate)";
    return text;
}

void StatsData::UpdateTimingHistory(TimingHistory& saved, uint64_t now, bool recovering)
{
    // The caller scopes this cache to the current HDMI signal, monitor,
    // renderer and swap chain. A held reading never extends its own lifetime.
    if (playbackPhase!=OsdPlaybackSession::Phase::Counting || !displayCounters.cutoff ||
        displayCounters.error || (observedPresentMode && observedPresentMode!=3) ||
        sceneDetectMode.CompareNoCase(L"Correction")!=0) {
        saved={};
        return;
    }
    if (saved.cutoff!=displayCounters.cutoff) {
        saved={};
        saved.cutoff=displayCounters.cutoff;
    }
    const auto recent=[now](uint64_t tick) { return tick && now>=tick && now-tick<=BriefGapMs; };
    const bool direct=observedPresentMode==3 && displayCounters.fresh && observedHz>0;
    if (displayRefreshRate>0 && displayRefreshRateStatus.IsEmpty()) {
        saved.displayHz=displayRefreshRate;
        saved.displayTick=now;
    } else if (recent(saved.displayTick) && (displayRefreshRateStatus.IsEmpty() ||
        displayRefreshRateStatus.CompareNoCase(L"Unavailable")==0)) {
        displayRefreshRate=saved.displayHz;
        displayRefreshRateStatus.Empty();
    }

    // Preserve the slope through a short revalidation, while still applying
    // current phase measurements and freshly verified whole-frame steps.
    if (direct && !recovering && !cadenceIntervalEstimate.IsEmpty() &&
        cadenceIntervalEstimate!=L"Unavailable") {
        saved.rateTick=now;
        saved.interval=cadenceIntervalEstimate;
        saved.rate=DriftRateText();
        saved.estimate=estimatedDriftHz;
        saved.projection=projectedDifferenceHz;
        saved.seconds=driftEvidenceSeconds;
        saved.fromRates=driftFromRates;
    } else if (recent(saved.rateTick)) {
        cadenceIntervalEstimate=saved.interval;
        lastDriftRate=saved.rate;
        estimatedDriftHz=saved.estimate;
        projectedDifferenceHz=saved.projection;
        driftEvidenceSeconds=saved.seconds;
        driftFromRates=saved.fromRates;
    }

    // An outstanding cut request expires on any observed step, even if
    // the clock fit is still valid. Never repeat the pre-step timing error.
    if (saved.drops!=sceneDetectCorrectionDrops || saved.repeats!=sceneDetectCorrectionRepeats ||
        saved.counts.held!=displayCounters.held || saved.counts.dxgiHeld!=displayCounters.dxgiHeld ||
        saved.counts.repeated!=displayCounters.repeated || saved.counts.discarded!=displayCounters.discarded ||
        adjustment.state==SceneAdjustment::Checking || sceneTimingStatus==L"Checking") {
        saved.phaseTick=saved.clockTick=0;
        saved.correction.Empty();
        saved.drift.Empty();
    }
    saved.drops=sceneDetectCorrectionDrops;
    saved.repeats=sceneDetectCorrectionRepeats;
    saved.counts=displayCounters;
    if (direct && sceneTimingStatus!=L"Checking" && adjustment.state!=SceneAdjustment::Checking) {
        CString correction;
        FormatClockRows(saved.drift,correction);
        saved.clockTick=now;
        if (haveCorrectionTarget && sceneTimingRatesCompatible) {
            saved.phaseTick=now;
            saved.correction=correction;
            return;
        }
    } else if (saved.clockTick && now>=saved.clockTick && now-saved.clockTick<=ObservationHistoryMs)
        lastObservedDrift=saved.drift;
    briefClockGap=recent(saved.clockTick) || recent(saved.rateTick);
    if (recent(saved.phaseTick))
        lastObservedCorrection=saved.correction;
    else if (!direct && recent(saved.rateTick) && sceneTimingStatus==L"Unavailable")
        lastObservedCorrection=L"Checking";
}

void StatsData::FormatClockRows(CString& drift, CString& correction) const
{
    const bool enabled = sceneDetectMode.CompareNoCase(L"Correction") == 0;
    const bool measured = playbackPhase == OsdPlaybackSession::Phase::Counting &&
        observedPresentMode == 3 && displayCounters.fresh && !displayCounters.error;
    const bool havePhase = measured && enabled && observedHz > 0;
    const bool trend = measured && std::isfinite(projectedDifferenceHz) && projectedDifferenceHz != 0;
    drift = L"Measuring";
    if (!havePhase && enabled && !lastObservedDrift.IsEmpty())
        drift = briefClockGap ? lastObservedDrift : L"Last seen: " + lastObservedDrift;
    if (havePhase)
        drift.Format(L"%+.2f ms   %+.2f frames",correctionOffsetMs,correctionOffsetMs*observedHz/1000.0);
    if (!enabled) { correction = L"Off"; return; }
    if (adjustment.state==SceneAdjustment::Checking || sceneTimingStatus==L"Checking") {
        correction=L"Checking";
        return;
    }
    if (!lastObservedCorrection.IsEmpty()) {
        correction = briefClockGap ? lastObservedCorrection : L"Last seen: " + lastObservedCorrection;
        return;
    }
    if (!havePhase || !haveCorrectionTarget || !sceneTimingRatesCompatible) {
        correction = !sceneTimingStatus.IsEmpty() && sceneTimingStatus != L"Ready" &&
            sceneTimingStatus != L"Awaiting cut" ? sceneTimingStatus : CString(L"Measuring");
        return;
    }
    const double phase = correctionOffsetMs * observedHz / 1000.0;
    const double magnitude = std::abs(phase);
    const double threshold = PresentationConfig::SceneCorrectionFrames;
    if (magnitude >= threshold) {
        const bool due = sceneCorrectionDue && (phase > 0 ? sceneCorrectionAction == -1 : sceneCorrectionAction == 1);
        const auto frames = static_cast<int>(std::round(magnitude));
        const wchar_t* state = !due ? L"Confirming" :
            sceneCorrectionBlockReason == L"scene" ? L"Waiting for scene cut" :
            sceneCorrectionBlockReason == L"upload" ? L"Last cut missed (upload)" :
            sceneCorrectionBlockReason == L"buffer" ? L"Waiting for buffer" : L"Waiting for timing";
        correction.Format(L"%d frame%s %s   %s", frames, frames == 1 ? L"" : L"s",
            phase > 0 ? L"late" : L"early", state);
        return;
    }
    const double remaining = threshold - (trend ? (projectedDifferenceHz > 0 ? phase : -phase) : magnitude);
    const double remainingMs = remaining * 1000.0 / observedHz;
    if (!trend) {
        correction.Format(L"%.1f ms to nearest threshold", remainingMs);
        return;
    }
    const CString eta = ApproximateInterval(remaining / std::abs(projectedDifferenceHz));
    correction.Format(L"%s eligible in %s   %.1f ms left", projectedDifferenceHz > 0 ? L"Drop" : L"Repeat",
        eta.GetString(), remainingMs);
}

std::vector<StatsOverlayLayout::Row> StatsOverlayWindow::BuildStatsRows(const StatsData& stats)
{
    std::vector<StatsOverlayLayout::Row> rows;
    int gap = 0;
    const auto add = [&](const wchar_t* label, const CString& value, bool wrap = true) {
        rows.push_back({label, value.GetString(), gap, wrap}); gap = 0;
    };
    const auto present = [](const CString& value, const wchar_t* fallback = L"---") {
        return value.IsEmpty() ? CString(fallback) : value;
    };
    const auto format = [](const wchar_t* pattern, auto... values) {
        CString value; value.Format(pattern, values...); return value;
    };
    const auto detail = [&](const wchar_t* marker) {
        const CString tag(marker);
        const int at = stats.outputMode.Find(tag);
        CString value = at >= 0 ? stats.outputMode.Mid(at + tag.GetLength()) : CString();
        const int end = value.Find(L" | ");
        return end >= 0 ? value.Left(end) : value;
    };
    add(L"Renderer:", present(stats.rendererName));
    if (!stats.outputSweep.IsEmpty()) add(L"OUTPUT SWEEP:", stats.outputSweep, false);
    const auto resolution = DisplayRasterInfo::ResolutionLines(
        stats.resolution.GetString(), stats.outputMode.GetString());
    for (size_t i = 0; i < resolution.size(); ++i)
    {
        CString value(resolution[i].c_str()); value.TrimLeft();
        add(i == 0 ? L"Resolution:" : L"", value);
    }
    if (stats.isAlphaRenderer)
        add(L"Aspect Ratio:", format(L"%s (%s)", present(stats.aspectRatio).GetString(),
            present(stats.aspectName, L"Unknown").GetString()));
    add(L"Refresh:", format(L"%.6f Hz", stats.refreshRate));
    CString displayRate = stats.displayRefreshRate > 0.0
        ? format(L"%.6f Hz%s", stats.displayRefreshRate,
            stats.displayRefreshRateOverridden ? L" *" : L"") : CString(L"---");
    if (!stats.displayRefreshRateStatus.IsEmpty())
        displayRate.AppendFormat(L" (%s)", stats.displayRefreshRateStatus.GetString());
    add(L"- Display Rate:", displayRate);
    if (stats.measuredRefreshRate > 0.0)
    {
        add(L"- Est. Rate:", format(L"%.6f Hz", stats.measuredRefreshRate));
        add(L"- Est. PPM:", format(L"%+d ppm", stats.ppmDeviation));
    }
    if (stats.hasPPMCorrection || (!stats.ppmSource.IsEmpty() && stats.ppmSource != L"N/A"))
        add(L"- Applied PPM:", format(L"%+d ppm", stats.ppmCorrection));
    if ((stats.method == L"Rational-Rational" || stats.method == L"Clock-Rational") && stats.hasPPMCorrection)
        add(L"- Delivery Rate:", format(L"%.6f Hz", stats.refreshRate *
            (1.0 - static_cast<double>(stats.ppmCorrection) / 1000000.0)));
    add(L"Input EOTF:", present(stats.eotf));
    add(L"Input Colorspace:", present(stats.colorspace));
    add(L"DTM Profile:", present(stats.dtmProfile), false);
    add(L"HDR10 (nits):", present(stats.hdr10));
    add(L"Measured (nits):", present(stats.measuredHdr));
    add(L"Pixel Format:", present(stats.pixelFormat));
    add(L"Viewport:", present(stats.viewport, L"default (renderer native)"), false);
    add(L"Surface:", present(stats.surfaceMode));
    CString presentationMode = stats.ObservedPresentName();
    if (presentationMode.IsEmpty() && stats.lastObservedPresentMode)
    {
        const wchar_t* previous = stats.lastObservedPresentMode == 8
            ? L"HW Composed Independent Flip" : StatsData::PresentModeName(stats.lastObservedPresentMode);
        presentationMode = CString(previous) + L" (last seen)";
    }
    if (!stats.outputMode.IsEmpty())
    {
        const int targetSeparator = stats.outputMode.Find(L" | ");
        const CString target = targetSeparator >= 0 ? stats.outputMode.Left(targetSeparator) : L"Target ---";
        const CString transport = targetSeparator >= 0 ? stats.outputMode.Mid(targetSeparator + 3) : stats.outputMode;
        const int separator = transport.Find(L" -> ");
        const CString actualAndDetails = separator >= 0 ? transport.Mid(separator + 4) : L"---";
        const int detailsSeparator = actualAndDetails.Find(L" | ");
        const CString actual = detailsSeparator >= 0 ? actualAndDetails.Left(detailsSeparator) : actualAndDetails;
        const int firstSlash = actual.Find(L'/');
        const int secondSlash = firstSlash >= 0 ? actual.Find(L'/', firstSlash + 1) : -1;
        const int lastSlash = actual.ReverseFind(L'/');
        const CString presentation = firstSlash >= 0 ? actual.Left(firstSlash) : actual;
        const CString rangeCode = firstSlash >= 0 && secondSlash > firstSlash
            ? actual.Mid(firstSlash + 1, secondSlash - firstSlash - 1) : L"?";
        const CString transferCode = secondSlash >= 0 && lastSlash > secondSlash
            ? actual.Mid(secondSlash + 1, lastSlash - secondSlash - 1) : L"?";
        const wchar_t* range = rangeCode == L"F" ? L"RGB Full" : rangeCode == L"L" ? L"RGB Limited" : L"RGB ?";
        const CString transfer = transferCode.Find(L"sRGB") >= 0 ? L"sRGB" : transferCode;
        const wchar_t* primaries = target.Find(L"BT.2020") >= 0 ? L"BT.2020" : L"Rec.709";
        add(L"Output:", format(L"%s / %s / %s", range, transfer.GetString(), primaries));
        const auto addDetail = [&](const wchar_t* label, const wchar_t* marker) {
            const CString value = detail(marker); if (!value.IsEmpty()) add(label, value, false);
        };
        CString signal = detail(L" | SIGNAL: ");
        signal.Trim();
        if (!signal.IsEmpty() && signal != L"---" && signal.CompareNoCase(L"not requested") != 0)
            add(L"Signal:", signal, false);
        addDetail(L"Swapchain:", L" | SWAPCHAIN: ");
        if (!stats.isAlphaRenderer)
            add(L"Present:", presentation, false);
        else if (presentationMode.IsEmpty())
            presentationMode = presentation == L"Flip" || presentation == L"Blt"
                ? presentation + L" (swapchain)" : presentation;
        addDetail(L"Presenter:", L" | PRESENTER: ");
        addDetail(L"Contract:", L" | CONTRACT: ");
        addDetail(L"Display:", L" | DISPLAY: ");
        addDetail(L"Gamma:", L" | GAMMA: ");
        addDetail(L"Status:", L" | STATUS: ");
    }
    if (!stats.displayLut.IsEmpty()) add(L"LUT:", stats.displayLut, false);
    add(L"Video Conv:", present(stats.videoConversion));
    add(L"Shader Rule:", present(stats.activeShaderRule, L"None"), false);
    add(L"Shaders:", stats.activeShaders.empty() ? CString(L"None")
        : format(L"%zu Active", stats.activeShaders.size()));
    for (const CString& shader : stats.activeShaders)
        add(L"", L"- " + shader, false);
    if (stats.hasConversionData)
    {
        add(L"Conv Time:", format(L"%.2f ms", stats.currentConversionTimeUs / 1000.0));
        add(L"10s Avg/Max:", format(L"%.2f / %.2f ms", stats.avgConversionTime10s / 1000.0,
            stats.maxConversionTime10s / 1000.0));
    }
    // A section gap only exists when its following section exists. Alpha omits
    // the entire DirectShow scheduling section, including its leading gap.
    if (!stats.isAlphaRenderer)
    {
        gap = StatsOverlayLayout::SectionGap;
        add(L"Method:", present(stats.method));
        add(L"Offset:", format(L"%d ms", stats.frameOffsetMs));
    }
    gap = StatsOverlayLayout::SectionGap;
    const bool sceneEnabled = !stats.sceneDetectMode.IsEmpty() && stats.sceneDetectMode.CompareNoCase(L"Off") != 0;
    if (stats.isAlphaRenderer)
    {
        if (stats.observedPresentMode == 8) presentationMode = L"HW Composed Independent Flip";
        add(L"Presentation:", format(L"%s    Queue %zu/%zu", present(presentationMode).GetString(),
            stats.rawQueueSize, stats.maxQueueSize), false);

        CString delay(L"---");
        if (stats.presentationTargetTimingKnown) {
            const double total = stats.captureToPresentationTargetMs;
            const double lead = stats.presentationTargetLeadMs;
            delay = format(L"%.0f ms   Renderer %.0f ms   Present %.0f ms", total, total - lead, lead);
        } else if (!stats.presentationTimingStatus.IsEmpty())
            delay = OsdTimingPolicy::Status(stats.presentationTimingStatus.GetString()).c_str();
        add(L"Delay:", delay, false);

        const auto& h = stats.headroom;
        const bool counting = stats.playbackPhase == OsdPlaybackSession::Phase::Counting;
        const auto cost = [&](const auto& avg, const auto& peak, uint32_t samples) -> CString {
            if (!counting) return L"warming...";
            if (!stats.displayCounters.fresh || stats.displayCounters.error || !samples) return L"---";
            return format(L"avg %.2f ms (%.0f%%)   max %.2f ms (%.0f%%)",
                avg.usedMs, avg.usedPercent, peak.usedMs, peak.usedPercent);
        };
        // Match the submission metric in the timing log. The raw packet tail
        // may overlap later draws. Source measures a complete input batch.
        const auto outputCost = cost(h.OsdAverage(), h.OsdPeak(), h.frameSamples);
        if (h.smoothMotion) {
            add(L"Source (5s):", cost(h.sourceAverage, h.sourcePeak, h.sourceSamples), false);
            add(L"Output (5s):", outputCost, false);
        } else {
            add(L"Frame (5s):", counting && !stats.frameHistoryText.IsEmpty()
                ? stats.frameHistoryText : outputCost, false);
        }

        CString drift, correction;
        stats.FormatClockRows(drift, correction);
        add(L"Clock drift:", drift, false);
        add(L"Drift rate:", stats.DriftRateText(), false);
        const bool direct=counting && stats.observedPresentMode==3 && stats.observedHz>0 &&
            stats.displayCounters.fresh && !stats.displayCounters.error;
        const auto interval=stats.projectedDifferenceHz;
        CString cadence=present(stats.cadenceIntervalEstimate,L"Measuring");
        if ((direct || !stats.lastDriftRate.IsEmpty()) && std::isfinite(interval) && interval!=0)
            cadence.Format(L"%s every %s",interval>0 ? L"Drop" : L"Repeat",
                ApproximateInterval(1.0/std::abs(interval)).GetString());
        else if (cadence.Find(L"Drop")==0 || cadence.Find(L"Repeat")==0)
            cadence=L"Est. " + cadence;
        const auto pattern = stats.CadenceText();
        if (!pattern.IsEmpty()) add(L"Cadence:", pattern, false);
        // At 24 -> 60 the rate difference describes intentional conversion.
        // "Repeat every <1s" would imply an impending clock correction.
        // Sports still consumes one original per refresh, so keep the
        // normal interval estimate alongside the active schedule label.
        if (!(h.smoothMotion && stats.filmFiActive && !MotionConfig::SportsRate(stats.refreshRate)) &&
            (pattern.IsEmpty() || !PresentationConfig::FilmTo60(stats.refreshRate, stats.displayRefreshRate)))
            add(L"Frame interval:", cadence, false);
        add(L"Correction:", correction, false);
    }
    else
    {
        add(L"Delay:", stats.scheduledLatencyKnown ? format(L"%.0f ms", stats.scheduledLatencyMs) : CString(L"---"));
        add(L"- Renderer:", stats.vpInternalLatencyKnown ? format(L"%.0f ms", stats.vpInternalLatencyMs) : CString(L"---"));
        add(L"- Present:", stats.scheduledLatencyKnown ? format(L"%.0f ms", stats.dsScheduleLeadMs) : CString(L"---"));
        gap = StatsOverlayLayout::SectionGap;
        add(L"Queue R/C/T:", format(L"%zu/%zu/%zu/%zu%s", stats.rawQueueSize,
            stats.convertedQueueSize, stats.currentQueueSize, stats.maxQueueSize, stats.isQueueFull ? L" [FULL]" : L""));
    }
    if (!stats.isAlphaRenderer && stats.renderLoadKnown)
    {
        CString gpuTime(L"measuring...");
        if (OsdTimingPolicy::WarmingEnabled && stats.renderLoadSettling) gpuTime = L"settling...";
        else if (stats.renderLoadGpuValid) gpuTime = format(L"avg/max %.2f/%.2f ms %zu/%zu async 10s",
            stats.renderLoadGpuAvgMs, stats.renderLoadGpuPeakMs,
            stats.renderLoadGpuFrames, stats.renderLoadFrames);
        // Live timings and sample counts can gain a digit at any refresh.
        // Keep one line per metric and let the native text fitter trim extremes.
        // D3D timestamps span any idle gaps between commands.
        add(L"GPU span:", gpuTime, false);
        const CString cpuLoad = stats.cpuUsageKnown ? format(L"%.0f/%.0f%%", stats.cpuUsageAvgPercent,
            stats.cpuUsagePeakPercent) : CString(L"measuring");
        const CString gpuLoad = stats.renderLoadGpuPercentValid ? format(L"%.0f/%.0f%%",
            stats.renderLoadGpuAvgPercent, stats.renderLoadGpuPercent) : CString(L"measuring");
        add(L"10s avg/max:", format(L"CPU %s, GPU span/budget %s", cpuLoad.GetString(), gpuLoad.GetString()), false);
        const double sourceRate = OsdTimingPolicy::FrameBudgetRate(stats.measuredRefreshRate, stats.theoreticalRefreshRate);
        add(L"Source interval:", sourceRate > 0.0 ? format(L"%.2f ms @ %.3f fps", 1000.0 / sourceRate,
            sourceRate) : CString(L"unavailable"));
        CString outputInterval(L"measuring...");
        if (stats.renderLoadFramePeriodMs > 0.0)
            outputInterval = stats.renderLoadFramePeriodFromRenderCadence
                ? format(L"%.2f ms @ %.3f fps", stats.renderLoadFramePeriodMs, 1000.0 / stats.renderLoadFramePeriodMs)
                : CString(L"cadence unavailable");
        add(L"Render budget:", outputInterval);
    }
    gap = StatsOverlayLayout::SectionGap;
    // Only the elapsed clock and counters rebased by OsdCounters::Subtract
    // depend on the five-second baseline. Live and rolling readings stay visible.
    const auto formatCounter = [&](const wchar_t* pattern, auto... values) {
        if (stats.playbackPhase == OsdPlaybackSession::Phase::WaitingForVideo)
            return CString(L"Waiting for video");
        if (stats.playbackPhase == OsdPlaybackSession::Phase::WarmingUp)
            return CString(L"Warming up");
        return format(pattern, values...);
    };
    add(L"Stats elapsed:", formatCounter(L"%02llu:%02llu:%02llu", stats.playbackSeconds / 3600,
        stats.playbackSeconds / 60 % 60, stats.playbackSeconds % 60));
    if (stats.captureDeliverySupported)
    {
        const auto& capture = stats.captureDelivery;
        add(L"Capture fps:", capture.windowSeconds > 0.0
            ? format(L"%.2f / %.2f expected (%.0fs)", capture.deliveredFps,
                capture.expectedFps, capture.windowSeconds)
            : capture.expectedFps > 0.0 ? format(L"starting / %.2f expected", capture.expectedFps)
            : CString(L"unavailable"));
        if(capture.losslessRgb24Capture) add(L"Capture packing:",L"RGB24 -> BGRA (lossless)");
    }
    add(L"Input frames:", formatCounter(L"%llu captured, %llu missed",
        stats.rendererCapturedFrames, stats.capturedDroppedFrames));
    if (sceneEnabled || stats.sceneDetectCorrectionDrops || stats.sceneDetectCorrectionRepeats)
    {
        const auto counts = stats.OutputByCause();
        add(L"Planned:", formatCounter(L"%llu dropped, %llu repeated", counts.plannedDrops,
            stats.hasPlaybackCounters ? counts.plannedRepeats : stats.sceneDetectCorrectionRepeats));
        add(L"Unplanned:", stats.hasPlaybackCounters
            ? formatCounter(L"%llu dropped, %llu repeated", counts.unplannedDrops, counts.unplannedRepeats)
            : formatCounter(L"%llu dropped, repeats N/A", counts.unplannedDrops));
    }
    else
    {
        const auto output = stats.OutputFrames();
        add(L"Output frames:", stats.hasPlaybackCounters
            ? formatCounter(L"%llu dropped, %llu repeated", output.dropped, output.repeated)
            : formatCounter(L"%llu dropped, repeats N/A", stats.queueDroppedFrames));
    }
    if (stats.hasPlaybackCounters && stats.enhancedLogging)
    {
        add(L"Drop detail:", formatCounter(L"%llu overflow, %llu recovery", stats.overflowDrops, stats.recoveryDrops));
        add(L"Submit gaps:", formatCounter(L"%llu", stats.longSubmissions));
    }
    if (!stats.isAlphaRenderer)
    {
        add(L"D/R estimate:", present(stats.cadenceIntervalEstimate, L"Unavailable"));
        add(L"Scene Mode:", present(stats.sceneDetectMode, L"Off"));
    }
    CString sceneStatus;
    if (!sceneEnabled) sceneStatus = L"None";
    else if (!stats.sceneTimingStatus.IsEmpty()) sceneStatus = OsdTimingPolicy::Status(stats.sceneTimingStatus.GetString()).c_str();
    else if (!stats.sceneTimingReady) sceneStatus = OsdTimingPolicy::WarmingEnabled ? L"Warming" : L"Measuring";
    else sceneStatus = stats.sceneTimingRatesCompatible ? L"Ready" : L"Unavailable";
    if (stats.isAlphaRenderer) {
        if (sceneEnabled)
            add(L"Scene detection:", formatCounter(L"%llu detected", stats.sceneDetectDetected), false);
    } else {
        add(L"- Status:", sceneStatus);
        if (sceneEnabled)
            add(L"- Detected:", formatCounter(L"%llu", stats.sceneDetectDetected));
    }
    return rows;
}

void StatsOverlayWindow::DrawStats(HDC hdc,
    const std::vector<StatsOverlayLayout::Row>& rows, bool alphaRenderer)
{
    SetBkMode(hdc, TRANSPARENT);
    HFONT oldFont = static_cast<HFONT>(SelectObject(hdc, alphaRenderer ? m_alphaFont : m_font));
    SetTextColor(hdc, TEXT_COLOR);
    const int valueX = StatsOverlayLayout::ValueX(hdc);
    int y = PADDING;
    for (const auto& row : rows)
    {
        y += row.gapBefore;
        const auto label = StatsOverlayLayout::FitText(hdc, row.label, valueX - PADDING - 9);
        const auto value = StatsOverlayLayout::FitText(hdc, row.value, WINDOW_WIDTH - PADDING - valueX);
        TextOutW(hdc, PADDING, y, label.c_str(), static_cast<int>(label.size()));
        TextOutW(hdc, valueX, y, value.c_str(), static_cast<int>(value.size()));
        y += StatsOverlayLayout::LineHeight;
    }
    SelectObject(hdc, oldFont);
}
