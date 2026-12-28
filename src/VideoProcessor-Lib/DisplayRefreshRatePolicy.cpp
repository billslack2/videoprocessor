#include "DisplayRefreshRatePolicy.h"
#include "MotionConfig.h"

#include <algorithm>
#include <cmath>
#include <exception>
#include <cctype>
#include <sstream>
#include <string>
#include <limits>

namespace
{
constexpr uint64_t MINIMUM_RAW_INTERVALS = 12;
constexpr double MINIMUM_RATE_HZ = 10.0;
constexpr double MAXIMUM_RATE_HZ = 240.0;
constexpr double NOMINAL_TOLERANCE_RATIO = 0.02;
constexpr double NOMINAL_TOLERANCE_HZ = 0.5;
constexpr double RAW_NOMINAL_TOLERANCE_RATIO = 0.03;
constexpr double RAW_NOMINAL_TOLERANCE_HZ = 0.75;
constexpr double RAW_EXCESS_TOLERANCE_RATIO = 0.02;
constexpr double HARMONIC_TOLERANCE_RATIO = 0.03;
constexpr double MAXIMUM_UNEXPLAINED_COMPENSATION = 1.5;
constexpr double MINIMUM_STARTUP_OBSERVATION_SECONDS = 2.0;
constexpr double MINIMUM_READINESS_OBSERVATION_SECONDS = 10.0;
constexpr double RESTORE_EQUIVALENCE_TOLERANCE_RATIO = 0.0005;
constexpr double RESTORE_EQUIVALENCE_TOLERANCE_HZ = 0.02;
constexpr double MODE_CLOSE_TOLERANCE_RATIO = 0.0005;
constexpr double MODE_CLOSE_TOLERANCE_HZ = 0.02;
constexpr double MODE_FALLBACK_TOLERANCE_RATIO = 0.005;

double AllowedDifference(double rateHz, double ratio, double minimumHz)
{
	return std::max(minimumHz, rateHz * ratio);
}

bool IsClose(double first, double second, double ratio, double minimumHz)
{
	return std::fabs(first - second) <=
		AllowedDifference(second, ratio, minimumHz);
}

bool IsObviousHarmonic(double candidateRateHz, double nominalRateHz)
{
	if (candidateRateHz <= 0.0 || nominalRateHz <= 0.0)
		return false;

	const double ratio = candidateRateHz / nominalRateHz;
	for (const double harmonic : { 0.5, 2.0, 3.0, 4.0 })
	{
		if (std::fabs(ratio - harmonic) <=
			harmonic * HARMONIC_TOLERANCE_RATIO)
		{
			return true;
		}
	}
	return false;
}

DisplayRefreshRateResult Result(
	DisplayRefreshRateDecision decision,
	DisplayRefreshRateReason reason,
	bool shouldRecalculate = false)
{
	DisplayRefreshRateResult result;
	result.decision = decision;
	result.reason = reason;
	result.shouldRecalculate = shouldRecalculate;
	return result;
}
}


double DisplayRefreshRateHz(const DisplayRefreshRational& rate)
{
	return rate.denominator > 0 ?
		static_cast<double>(rate.numerator) / rate.denominator : 0.0;
}


DisplayRefreshModeSelection SelectDisplayRefreshMode(
	const DisplayRefreshRational& requested,
	const std::vector<DisplayRefreshRational>& candidates)
{
	DisplayRefreshModeSelection result;
	result.requestedRateHz = DisplayRefreshRateHz(requested);
	if (!std::isfinite(result.requestedRateHz) ||
		result.requestedRateHz <= 0.0)
	{
		return result;
	}

	const auto selectClosest = [&](double toleranceHz,
		DisplayRefreshModeSelectionPath path) {
		bool found = false;
		for (const DisplayRefreshRational& candidate : candidates)
		{
			const double candidateRateHz = DisplayRefreshRateHz(candidate);
			if (!std::isfinite(candidateRateHz) || candidateRateHz <= 0.0)
				continue;
			const double differenceHz = std::fabs(
				candidateRateHz - result.requestedRateHz);
			if (differenceHz > toleranceHz)
				continue;
			// Stable tie-breaker: retain the higher supported refresh when cadence
			// distance is indistinguishable, preserving presentation headroom.
			if (!found || differenceHz < result.differenceHz - 0.000001 ||
				(std::fabs(differenceHz - result.differenceHz) <= 0.000001 &&
					candidateRateHz > result.selectedRateHz))
			{
				found = true;
				result.path = path;
				result.selected = candidate;
				result.selectedRateHz = candidateRateHz;
				result.differenceHz = differenceHz;
			}
		}
		return found;
	};

	for (const DisplayRefreshRational& candidate : candidates)
	{
		if (DisplayRefreshRatesExactlyEqual(requested, candidate))
		{
			result.path = DisplayRefreshModeSelectionPath::ExactOrClose;
			result.selected = candidate;
			result.selectedRateHz = DisplayRefreshRateHz(candidate);
			result.differenceHz = 0.0;
			return result;
		}
	}
	if (selectClosest(std::max(MODE_CLOSE_TOLERANCE_HZ,
		result.requestedRateHz * MODE_CLOSE_TOLERANCE_RATIO),
		DisplayRefreshModeSelectionPath::ExactOrClose))
	{
		return result;
	}
	selectClosest(result.requestedRateHz * MODE_FALLBACK_TOLERANCE_RATIO,
		DisplayRefreshModeSelectionPath::ClosestInRange);
	return result;
}


FilmFiRefreshMode FilmFiSportsRefreshMode(DisplayRefreshRational input,
    bool interlaced, const std::string& preference)
{
    if (interlaced || !MotionConfig::SportsRate(DisplayRefreshRateHz(input)))
        return FilmFiRefreshMode::Off;
    if (preference=="59.94") return FilmFiRefreshMode::Fixed5994;
    if (preference=="60") return FilmFiRefreshMode::Fixed60;
    return FilmFiRefreshMode::Off;
}

size_t FilmFiInputIndex(DisplayRefreshRational input)
{
    for (size_t i=0; i<FilmFiInputCount; ++i)
        if (std::fabs(DisplayRefreshRateHz(input)-DisplayRefreshRateHz(FilmFiInputs[i]))<0.01) return i;
    return FilmFiInputCount;
}

bool FilmFiCompatibleMode(const DisplayOutputMode& mode)
{
    const double hz=DisplayRefreshRateHz(mode.refreshRate);
    return mode.width && mode.height && hz>=47. && hz<=61.;
}

bool FilmFiRefreshRequest::operator!=(const FilmFiRefreshRequest& other) const
{
    auto same=[](const DisplayOutputMode& a,const DisplayOutputMode& b) {
        return (!a.width && !b.width) || DisplayOutputModesExactlyEqual(a,b);
    };
    return mode!=other.mode || !same(preferred,other.preferred) || !same(fallback,other.fallback);
}

DisplayRefreshRational FilmFiRefreshRequest::Target(DisplayRefreshRational input, bool interlaced) const
{
    if (mode==FilmFiRefreshMode::Advanced && !interlaced &&
        FilmFiInputIndex(input)<FilmFiInputCount && FilmFiCompatibleMode(preferred))
        return preferred.refreshRate;
    return FilmFiRefreshTarget(input,interlaced,mode);
}

DisplayRefreshRational FilmFiRefreshTarget(DisplayRefreshRational input,
    bool interlaced, FilmFiRefreshMode mode)
{
    if (!input.numerator || !input.denominator || mode==FilmFiRefreshMode::Off) return {};
    if (mode==FilmFiRefreshMode::Fixed5994) return {60000,1001};
    if (mode==FilmFiRefreshMode::Fixed60) return {60,1};
    const double hz=DisplayRefreshRateHz(input);
    if (interlaced || hz<23. || hz>30.) return {};
    if (mode==FilmFiRefreshMode::PreferDouble) {
        const auto index=FilmFiInputIndex(input);
        if (index<FilmFiInputCount)
            return {2*FilmFiInputs[index].numerator,FilmFiInputs[index].denominator};
    }
    // Use the closer member of the fractional/integer input families.
    // In particular, Windows may report 23976/1000 instead of 24000/1001.
    if (std::fabs(hz-25.)<0.1) return {50,1};
    const double base=hz<27.?24.:30.;
    if (std::fabs(hz-base*1000./1001.)<std::fabs(hz-base)) return {60000,1001};
    return {60,1};
}

std::vector<DisplayRefreshModeSelection> RankDisplayRefreshModesForInput(
	const DisplayRefreshRational& input, bool interlaced,
	const std::vector<DisplayRefreshRational>& candidates, FilmFiRefreshRequest request)
{
    const auto filmFi=request.mode;
	std::vector<DisplayRefreshModeSelection> ranked;
	if (input.numerator == 0 || input.denominator == 0) return ranked;
	std::vector<DisplayRefreshRational> remaining = candidates;
	auto appendGroup = [&](DisplayRefreshRational requested, bool doubled) {
		while (!remaining.empty())
		{
			auto selected = SelectDisplayRefreshMode(requested, remaining);
			if (selected.path == DisplayRefreshModeSelectionPath::None) break;
            // A fixed rate may tolerate driver rounding, never the other
            // broadcast family. 60.000 and 59.940 are separate choices.
            if (FixedFilmFiRefresh(filmFi) &&
                selected.path!=DisplayRefreshModeSelectionPath::ExactOrClose) break;
			selected.doubledRate = doubled;
			ranked.push_back(selected);
			remaining.erase(std::remove_if(remaining.begin(), remaining.end(),
				[&](const DisplayRefreshRational& candidate) {
					return DisplayRefreshRatesExactlyEqual(candidate, selected.selected);
				}), remaining.end());
		}
	};
    // A near miss (48.000 instead of 47.952) must not preempt Auto.
    if (filmFi==FilmFiRefreshMode::PreferDouble && !interlaced &&
        FilmFiInputIndex(input)<FilmFiInputCount) {
        auto choice=SelectDisplayRefreshMode(request.Target(input,false),remaining);
        if (choice.path==DisplayRefreshModeSelectionPath::ExactOrClose) {
            choice.doubledRate=true;
            ranked.push_back(choice);
            remaining.erase(std::remove_if(remaining.begin(),remaining.end(),[&](const auto& rate) {
                return DisplayRefreshRatesExactlyEqual(rate,choice.selected);
            }),remaining.end());
        }
    }
    // Desktop-only ranking receives preferences already filtered by raster.
    if (filmFi==FilmFiRefreshMode::Advanced && !interlaced &&
        FilmFiInputIndex(input)<FilmFiInputCount) {
        for (const auto& mode : {request.preferred,request.fallback}) {
            if (!FilmFiCompatibleMode(mode)) continue;
            const auto match=std::find_if(remaining.begin(),remaining.end(),[&](const auto& rate) {
                return DisplayRefreshRatesExactlyEqual(rate,mode.refreshRate);
            });
            if (match==remaining.end()) continue;
            ranked.push_back(SelectDisplayRefreshMode(*match,{*match}));
            remaining.erase(match);
        }
    }
    const auto preferred=FilmFiRefreshTarget(input,interlaced,
        filmFi==FilmFiRefreshMode::PreferDouble ? FilmFiRefreshMode::Best : filmFi);
    if (preferred.numerator) {
        appendGroup(preferred,false);
        if (FixedFilmFiRefresh(filmFi)) return ranked;
        // Prefer a clean double for film if neither 60 Hz timing exists.
        if (DisplayRefreshRateHz(input)<24.1)
            appendGroup(preferred.denominator==1001 ? DisplayRefreshRational{48000,1001}
                                                     : DisplayRefreshRational{48,1},true);
        if (preferred.numerator==50) appendGroup({60,1},false);
        else appendGroup({50,1},false);
        // Include other supported FilmFI timings before falling back to
        // ordinary matching. Never invent a timing absent from this output.
        std::vector<DisplayRefreshRational> other;
        for (auto rate : remaining) {
            const double hz=DisplayRefreshRateHz(rate);
            if (hz>=47. && hz<=61.) other.push_back(rate);
        }
        std::stable_sort(other.begin(),other.end(),[&](const auto& a,const auto& b) {
            const double target=DisplayRefreshRateHz(preferred);
            return std::fabs(DisplayRefreshRateHz(a)-target)<std::fabs(DisplayRefreshRateHz(b)-target);
        });
        for (auto rate : other) {
            if (std::none_of(ranked.begin(),ranked.end(),[&](const auto& entry) {
                return DisplayRefreshRatesExactlyEqual(entry.selected,rate);
            })) ranked.push_back(SelectDisplayRefreshMode(rate,{rate}));
        }
        remaining.erase(std::remove_if(remaining.begin(),remaining.end(),[](auto rate) {
            const double hz=DisplayRefreshRateHz(rate);
            return hz>=47. && hz<=61.;
        }),remaining.end());
    }
	if (!interlaced) appendGroup(input, false);
	const double inputHz = DisplayRefreshRateHz(input);
	if ((interlaced || (inputHz > 24.1 && inputHz < 31.0)) &&
		input.numerator <= (std::numeric_limits<uint32_t>::max)() / 2)
	{
		appendGroup({ input.numerator * 2, input.denominator }, true);
	}
	return ranked;
}

bool DisplayRefreshRatesExactlyEqual(
	const DisplayRefreshRational& first,
	const DisplayRefreshRational& second)
{
	if (first.denominator == 0 || second.denominator == 0)
		return false;
	return static_cast<uint64_t>(first.numerator) *
		static_cast<uint64_t>(second.denominator) ==
		static_cast<uint64_t>(second.numerator) *
		static_cast<uint64_t>(first.denominator);
}


bool DisplayRefreshRatesEquivalentForRestore(
	const DisplayRefreshRational& first,
	const DisplayRefreshRational& second)
{
	if (DisplayRefreshRatesExactlyEqual(first, second))
		return true;
	if (first.denominator == 0 || second.denominator == 0)
		return false;
	const double firstRate = static_cast<double>(first.numerator) /
		static_cast<double>(first.denominator);
	const double secondRate = static_cast<double>(second.numerator) /
		static_cast<double>(second.denominator);
	return std::isfinite(firstRate) && std::isfinite(secondRate) &&
		IsClose(firstRate, secondRate,
			RESTORE_EQUIVALENCE_TOLERANCE_RATIO,
			RESTORE_EQUIVALENCE_TOLERANCE_HZ);
}

namespace
{
std::string TrimModeWhitespace(const std::string& text)
{
	size_t first = 0;
	while (first < text.size() && std::isspace(static_cast<unsigned char>(text[first])))
		++first;
	size_t last = text.size();
	while (last > first && std::isspace(static_cast<unsigned char>(text[last - 1])))
		--last;
	return text.substr(first, last - first);
}

bool ParseUnsignedModeComponent(const std::string& text, uint32_t& value)
{
	if (text.empty() || !std::all_of(text.begin(), text.end(),
		[](unsigned char c) { return std::isdigit(c) != 0; }))
		return false;
	try
	{
		size_t consumed = 0;
		const unsigned long long parsed = std::stoull(text, &consumed);
		if (consumed != text.size() || parsed > UINT32_MAX) return false;
		value = static_cast<uint32_t>(parsed);
		return true;
	}
	catch (const std::exception&) { return false; }
}

uint32_t WidthForShortDisplayMode(uint32_t height)
{
	switch (height)
	{
	case 240: return 426;
	case 360: return 640;
	case 480: return 854;
	case 576: return 1024;
	case 720: return 1280;
	case 1080: return 1920;
	case 1440: return 2560;
	case 2160: return 3840;
	case 4320: return 7680;
	default: return 0;
	}
}

bool ParseModeRate(const std::string& text, DisplayRefreshRational& rate)
{
	const size_t slash = text.find('/');
	if (slash != std::string::npos)
	{
		if (text.find('/', slash + 1) != std::string::npos ||
			!ParseUnsignedModeComponent(text.substr(0, slash), rate.numerator) ||
			!ParseUnsignedModeComponent(text.substr(slash + 1), rate.denominator) ||
			rate.denominator == 0)
			return false;
	}
	else if (text == "23.976") rate = { 24000, 1001 };
	else if (text == "29.97") rate = { 30000, 1001 };
	else if (text == "59.94") rate = { 60000, 1001 };
	else if (text.find('.') != std::string::npos)
	{
		try
		{
			size_t consumed = 0;
			const double parsed = std::stod(text, &consumed);
			if (consumed != text.size() || !std::isfinite(parsed) || parsed < 20.0 || parsed > 240.0)
				return false;
			const std::string fraction = text.substr(text.find('.') + 1);
			if (fraction.empty() || fraction.size() > 3 ||
				!std::all_of(fraction.begin(), fraction.end(),
					[](unsigned char c) { return std::isdigit(c) != 0; }))
				return false;
			uint32_t denominator = fraction.size() == 1 ? 10 :
				(fraction.size() == 2 ? 100 : 1000);
			uint32_t numerator = static_cast<uint32_t>(std::llround(parsed * denominator));
			uint32_t divisor = numerator;
			uint32_t remainder = denominator;
			while (remainder != 0)
			{
				const uint32_t next = divisor % remainder;
				divisor = remainder;
				remainder = next;
			}
			rate = { numerator / divisor, denominator / divisor };
		}
		catch (const std::exception&) { return false; }
	}
	else
	{
		uint32_t integer = 0;
		if (!ParseUnsignedModeComponent(text, integer)) return false;
		if (integer == 23) rate = { 24000, 1001 };
		else if (integer == 29) rate = { 30000, 1001 };
		else if (integer == 59) rate = { 60000, 1001 };
		else rate = { integer, 1 };
	}
	const double hz = DisplayRefreshRateHz(rate);
	return std::isfinite(hz) && hz >= 20.0 && hz <= 240.0;
}

bool IsDisplayModeAvailable(const DisplayOutputMode& requested,
	const std::vector<DisplayOutputMode>& available)
{
	return std::any_of(available.begin(), available.end(),
		[&requested](const DisplayOutputMode& candidate)
			{ return DisplayOutputModesExactlyEqual(requested, candidate); });
}
}

bool ParseDisplayOutputMode(const std::string& text,
	DisplayOutputMode& mode, std::string& error)
{
	error.clear();
	mode = {};
	const std::string token = TrimModeWhitespace(text);
	const size_t progressive = token.find_first_of("pP");
	if (progressive == std::string::npos || progressive == 0 ||
		progressive + 1 >= token.size())
	{
		error = "mode must use progressive WIDTHxHEIGHTpRATE or HEIGHTpRATE form";
		return false;
	}
	const size_t raster = token.find_first_of("xX");
	if (raster == std::string::npos || raster > progressive)
	{
		if (!ParseUnsignedModeComponent(token.substr(0, progressive), mode.height))
		{
			error = "short-form mode height must be a whole number";
			return false;
		}
		mode.width = WidthForShortDisplayMode(mode.height);
		if (mode.width == 0)
		{
			error = "short-form height has no documented 16:9 width; use WIDTHxHEIGHTpRATE";
			return false;
		}
	}
	else
	{
		if (!ParseUnsignedModeComponent(token.substr(0, raster), mode.width) ||
			!ParseUnsignedModeComponent(token.substr(raster + 1,
				progressive - raster - 1), mode.height))
		{
			error = "mode width and height must be whole numbers";
			return false;
		}
	}
	if (mode.width < 100 || mode.width > 10000 ||
		mode.height < 100 || mode.height > 10000)
	{
		error = "mode width and height must be from 100 through 10000 pixels";
		return false;
	}
	if (!ParseModeRate(token.substr(progressive + 1), mode.refreshRate))
	{
		error = "mode rate must be a supported decimal, integer, or exact rational from 20 through 240 Hz";
		return false;
	}
	return true;
}

bool ParseDisplayOutputModeList(const std::string& text,
	std::vector<DisplayOutputMode>& modes, std::string& error)
{
	modes.clear();
	error.clear();
	std::string normalized = text;
	std::replace(normalized.begin(), normalized.end(), ',', ' ');
	std::istringstream input(normalized);
	std::string token;
	while (input >> token)
	{
		DisplayOutputMode mode;
		std::string detail;
		if (!ParseDisplayOutputMode(token, mode, detail))
		{
			error = "invalid display mode '" + token + "': " + detail;
			modes.clear();
			return false;
		}
		if (std::any_of(modes.begin(), modes.end(),
			[&mode](const DisplayOutputMode& existing)
				{ return DisplayOutputModesExactlyEqual(existing, mode); }))
		{
			error = "duplicate display mode '" + FormatDisplayOutputMode(mode) + "'";
			modes.clear();
			return false;
		}
		modes.push_back(mode);
	}
	return true;
}

std::string FormatDisplayOutputMode(const DisplayOutputMode& mode)
{
	std::string rate;
	if (DisplayRefreshRatesExactlyEqual(mode.refreshRate, { 24000, 1001 }))
		rate = "23.976";
	else if (DisplayRefreshRatesExactlyEqual(mode.refreshRate, { 30000, 1001 }))
		rate = "29.97";
	else if (DisplayRefreshRatesExactlyEqual(mode.refreshRate, { 60000, 1001 }))
		rate = "59.94";
	else if (mode.refreshRate.denominator == 1)
		rate = std::to_string(mode.refreshRate.numerator);
	else
		rate = std::to_string(mode.refreshRate.numerator) + "/" +
			std::to_string(mode.refreshRate.denominator);
	return std::to_string(mode.width) + "x" + std::to_string(mode.height) +
		"p" + rate;
}

std::string FormatDisplayOutputModeLabel(const DisplayOutputMode& mode)
{
    return std::to_string(mode.width) + "x" + std::to_string(mode.height) + "p" +
        std::to_string(mode.refreshRate.denominator ?
            mode.refreshRate.numerator / mode.refreshRate.denominator : 0);
}

std::vector<DisplayOutputMode> DisplayOutputModePickerChoices(
    const std::vector<DisplayOutputMode>& available, uint32_t preferredWidth,
    uint32_t preferredHeight, bool recommendedOnly)
{
    std::vector<DisplayOutputMode> modes;
    for (const auto& mode : available)
    {
        if (!mode.refreshRate.numerator || !mode.refreshRate.denominator || !mode.width || !mode.height) continue;
        const bool preferred = mode.width == preferredWidth && mode.height == preferredHeight;
        // This is a UI recommendation, not a claim that scaled video modes are
        // panel-native. Only timings actually reported by Windows are offered.
        const bool hdFamily = preferredWidth && preferredHeight && preferredWidth % 1920 == 0 &&
            preferredHeight % 1080 == 0 && preferredWidth / 1920 == preferredHeight / 1080;
        const bool videoResolution = (mode.width == 1920 && mode.height == 1080) ||
            (mode.width == 3840 && mode.height == 2160);
        const bool video = hdFamily && videoResolution &&
            ((preferredWidth % mode.width == 0 && preferredHeight % mode.height == 0) ||
             (mode.width % preferredWidth == 0 && mode.height % preferredHeight == 0));
        if (!recommendedOnly || !preferredWidth || !preferredHeight || preferred || video) modes.push_back(mode);
    }
    const auto standardTiming = [](const DisplayRefreshRational& rate)
    {
        if (rate.numerator % rate.denominator == 0) return true;
        for (const uint32_t nominal : {24u, 30u, 48u, 60u, 120u, 144u, 240u, 480u})
            if (DisplayRefreshRatesExactlyEqual(rate, {nominal * 1000, 1001})) return true;
        return false;
    };
    std::stable_sort(modes.begin(), modes.end(), [&](const DisplayOutputMode& a, const DisplayOutputMode& b)
    {
        const uint64_t aa = uint64_t(a.width) * a.height, ba = uint64_t(b.width) * b.height;
        if (aa != ba) return aa > ba;
        if (a.width != b.width) return a.width > b.width;
        if (a.height != b.height) return a.height > b.height;
        const uint32_t ar = a.refreshRate.numerator / a.refreshRate.denominator;
        const uint32_t br = b.refreshRate.numerator / b.refreshRate.denominator;
        if (ar != br) return ar > br;
        const bool as = standardTiming(a.refreshRate), bs = standardTiming(b.refreshRate);
        if (as != bs) return as;
        return uint64_t(a.refreshRate.numerator) * b.refreshRate.denominator >
            uint64_t(b.refreshRate.numerator) * a.refreshRate.denominator;
    });
    // Near-identical driver timings share a compact label. Prefer exact integer
    // and broadcast timings; preserve the selected rational in item data.
    modes.erase(std::unique(modes.begin(), modes.end(), [](const DisplayOutputMode& a, const DisplayOutputMode& b)
    {
        return a.width == b.width && a.height == b.height &&
            a.refreshRate.numerator / a.refreshRate.denominator == b.refreshRate.numerator / b.refreshRate.denominator;
    }), modes.end());
    return modes;
}

bool DisplayOutputModesExactlyEqual(const DisplayOutputMode& first,
	const DisplayOutputMode& second)
{
	return first.width == second.width && first.height == second.height &&
		DisplayRefreshRatesExactlyEqual(first.refreshRate, second.refreshRate);
}

// Promote complete modes only after the allowed-list / native raster
// intersection. Keep all remaining Auto candidates in their original order.
static void PrioritizeFilmFiModes(DisplayRefreshRational input, bool interlaced,
    const FilmFiRefreshRequest& request, std::vector<DisplayOutputModeChoice>& choices)
{
    if (request.mode!=FilmFiRefreshMode::Advanced || interlaced ||
        FilmFiInputIndex(input)==FilmFiInputCount || !FilmFiCompatibleMode(request.preferred)) return;
    auto front=choices.begin();
    for (const auto& mode : {request.preferred,request.fallback}) {
        if (!FilmFiCompatibleMode(mode)) continue;
        const auto match=std::find_if(front,choices.end(),[&](const auto& candidate) {
            return DisplayOutputModesExactlyEqual(candidate.mode,mode);
        });
        if (match!=choices.end()) {
            std::rotate(front,match,match+1);
            ++front;
        }
    }
}

std::vector<DisplayOutputModeChoice> RankNativeDisplayModes(
    DisplayRefreshRational input, bool interlaced, DisplayRefreshRational current,
    uint32_t width, uint32_t height, const std::vector<DisplayOutputMode>& available,
    FilmFiRefreshRequest request)
{
    const auto filmFi=request.mode;
    if (width < 100 || height < 100 || !input.numerator || !input.denominator) return {};
    std::vector<DisplayRefreshRational> rates;
    for (const auto& mode : available)
        if (mode.width == width && mode.height == height &&
            mode.refreshRate.numerator && mode.refreshRate.denominator)
            rates.push_back(mode.refreshRate);
    std::vector<DisplayOutputModeChoice> result;
    for (const auto& choice : RankDisplayRefreshModesForInput(input, interlaced, rates, filmFi))
        result.push_back({{width,height,choice.selected},choice.path,choice.doubledRate});
    // A monitor without a film rate can still draw native pixels at its
    // existing refresh. Do not select a different unrelated desktop rate.
    if (!FixedFilmFiRefresh(filmFi) && result.empty() && current.numerator && current.denominator)
    {
        const auto fallback = SelectDisplayRefreshMode(current, rates);
        if (fallback.path == DisplayRefreshModeSelectionPath::ExactOrClose)
            result.push_back({{width,height,fallback.selected},fallback.path});
    }
    PrioritizeFilmFiModes(input,interlaced,request,result);
    return result;
}

std::vector<DisplayOutputModeChoice> RankDisplayOutputModesForInput(
	const DisplayRefreshRational& input, bool interlaced,
	const std::vector<DisplayOutputMode>& configured,
	const std::vector<DisplayOutputMode>& available, FilmFiRefreshRequest request)
{
    const auto filmFi=request.mode;
    if (!input.numerator || !input.denominator) return {};
	std::vector<DisplayRefreshRational> rates;
	for (const DisplayOutputMode& mode : configured)
	{
		if (!IsDisplayModeAvailable(mode, available)) continue;
		if (std::none_of(rates.begin(), rates.end(),
			[&mode](const DisplayRefreshRational& rate)
				{ return DisplayRefreshRatesExactlyEqual(rate, mode.refreshRate); }))
			rates.push_back(mode.refreshRate);
	}
	const std::vector<DisplayRefreshModeSelection> rankedRates =
		RankDisplayRefreshModesForInput(input, interlaced, rates, filmFi);
	std::vector<DisplayOutputModeChoice> result;
	for (const DisplayRefreshModeSelection& rate : rankedRates)
		for (const DisplayOutputMode& mode : configured)
			if (DisplayRefreshRatesExactlyEqual(mode.refreshRate, rate.selected) &&
				IsDisplayModeAvailable(mode, available) &&
				std::none_of(result.begin(), result.end(),
					[&mode](const DisplayOutputModeChoice& existing)
						{ return DisplayOutputModesExactlyEqual(existing.mode, mode); }))
				result.push_back({ mode, rate.path, rate.doubledRate });
    if (FixedFilmFiRefresh(filmFi)) return result;
    struct CadenceRatioMode { DisplayOutputMode mode; uint64_t factor; bool multiple; };
    std::vector<CadenceRatioMode> related;
    if (!interlaced || input.numerator <= (std::numeric_limits<uint32_t>::max)() / 2)
    {
        const uint64_t sourceNumerator = uint64_t(input.numerator) * (interlaced ? 2 : 1);
        for (const auto& mode : configured)
        {
            if (!IsDisplayModeAvailable(mode, available) || !mode.refreshRate.numerator || !mode.refreshRate.denominator ||
                std::any_of(result.begin(), result.end(), [&](const DisplayOutputModeChoice& existing)
                    { return DisplayOutputModesExactlyEqual(existing.mode, mode); })) continue;
            const uint64_t a = uint64_t(mode.refreshRate.numerator) * input.denominator;
            const uint64_t b = sourceNumerator * mode.refreshRate.denominator;
            const bool multiple = a >= b;
            const uint64_t larger = multiple ? a : b, smaller = multiple ? b : a;
            if (smaller && larger % smaller == 0)
                related.push_back({mode, larger / smaller, multiple});
        }
    }
    std::stable_sort(related.begin(), related.end(), [](const CadenceRatioMode& a, const CadenceRatioMode& b)
    {
        if (a.multiple != b.multiple) return a.multiple;
        return a.factor < b.factor;
    });
    for (const auto& item : related)
        result.push_back({item.mode, DisplayRefreshModeSelectionPath::None, false, false, true});
    for (const auto& mode : configured)
        if (IsDisplayModeAvailable(mode, available) &&
            std::none_of(result.begin(), result.end(), [&](const DisplayOutputModeChoice& existing)
                { return DisplayOutputModesExactlyEqual(existing.mode, mode); }))
            result.push_back({mode, DisplayRefreshModeSelectionPath::None, false, true});
	PrioritizeFilmFiModes(input,interlaced,request,result);
    return result;
}
bool ShouldSwitchRefreshRateForPresentationTarget(bool isChildWindow,
	RefreshRateSwitchMode mode)
{
	return mode == RefreshRateSwitchMode::Always ||
		(mode == RefreshRateSwitchMode::FullscreenOnly && !isChildWindow);
}

bool ShouldSwitchRefreshRateForPresentationTarget(bool isChildWindow)
{
	return ShouldSwitchRefreshRateForPresentationTarget(isChildWindow,
		RefreshRateSwitchMode::FullscreenOnly);
}


bool DisplayRefreshRestoreVerifier::Observe(
	bool querySucceeded, DisplayRefreshRational observed)
{
	if (!querySucceeded ||
		!DisplayRefreshRatesEquivalentForRestore(observed, m_expected))
	{
		m_consecutiveMatches = 0;
		return false;
	}
	if (m_consecutiveMatches < m_requiredConsecutiveMatches)
		++m_consecutiveMatches;
	return m_consecutiveMatches >= m_requiredConsecutiveMatches;
}

DisplayRefreshRateResult EvaluateDisplayRefreshRate(
	const DisplayRefreshRateInput& input)
{
	if (!std::isfinite(input.candidateRateHz))
	{
		return Result(DisplayRefreshRateDecision::Quarantined,
			DisplayRefreshRateReason::NonFiniteCandidate, true);
	}
	if (input.candidateRateHz <= 0.0)
	{
		return Result(DisplayRefreshRateDecision::Warming,
			DisplayRefreshRateReason::NoSamples);
	}
	if (input.candidateRateHz < MINIMUM_RATE_HZ ||
		input.candidateRateHz > MAXIMUM_RATE_HZ)
	{
		return Result(DisplayRefreshRateDecision::Quarantined,
			DisplayRefreshRateReason::NominalMismatch, true);
	}
	if (!input.fresh)
	{
		return Result(DisplayRefreshRateDecision::Unavailable,
			DisplayRefreshRateReason::StaleCandidate, true);
	}
	if (input.rawWaitIntervals < MINIMUM_RAW_INTERVALS)
	{
		return Result(DisplayRefreshRateDecision::Warming,
			DisplayRefreshRateReason::InsufficientSamples);
	}
	if (input.compensatedIntervals < input.rawWaitIntervals)
	{
		return Result(DisplayRefreshRateDecision::Quarantined,
			DisplayRefreshRateReason::InvalidRawCadence, true);
	}
	if (!std::isfinite(input.rawWaitRateHz) ||
		input.rawWaitRateHz <= 0.0)
	{
		return Result(DisplayRefreshRateDecision::Quarantined,
			DisplayRefreshRateReason::InvalidRawCadence, true);
	}
	if (!std::isfinite(input.minimumWaitIntervalMs) ||
		!std::isfinite(input.maximumWaitIntervalMs) ||
		input.minimumWaitIntervalMs <= 0.0 ||
		input.maximumWaitIntervalMs < input.minimumWaitIntervalMs)
	{
		return Result(DisplayRefreshRateDecision::Quarantined,
			DisplayRefreshRateReason::InvalidIntervalRange, true);
	}
	if (input.rawWaitRateHz >
		input.candidateRateHz * (1.0 + RAW_EXCESS_TOLERANCE_RATIO))
	{
		return Result(DisplayRefreshRateDecision::Quarantined,
			DisplayRefreshRateReason::RawCadenceExceedsCandidate, true);
	}

	if (std::isfinite(input.nominalRateHz) &&
		input.nominalRateHz >= MINIMUM_RATE_HZ &&
		input.nominalRateHz <= MAXIMUM_RATE_HZ)
	{
		const bool rawMatchesNominal = IsClose(
			input.rawWaitRateHz, input.nominalRateHz,
			RAW_NOMINAL_TOLERANCE_RATIO, RAW_NOMINAL_TOLERANCE_HZ);
		if (rawMatchesNominal &&
			IsObviousHarmonic(input.candidateRateHz, input.nominalRateHz))
		{
			return Result(DisplayRefreshRateDecision::Quarantined,
				DisplayRefreshRateReason::HarmonicMismatch, true);
		}
		if (!IsClose(input.candidateRateHz, input.nominalRateHz,
			NOMINAL_TOLERANCE_RATIO, NOMINAL_TOLERANCE_HZ))
		{
			return Result(DisplayRefreshRateDecision::Quarantined,
				DisplayRefreshRateReason::NominalMismatch, true);
		}

		const double nominalPeriodMs = 1000.0 / input.nominalRateHz;
		if (input.minimumWaitIntervalMs < nominalPeriodMs * 0.30 ||
			input.maximumWaitIntervalMs > nominalPeriodMs * 10.0)
		{
			return Result(DisplayRefreshRateDecision::Quarantined,
				DisplayRefreshRateReason::InvalidIntervalRange, true);
		}
	}
	else if (input.candidateRateHz / input.rawWaitRateHz >
		MAXIMUM_UNEXPLAINED_COMPENSATION)
	{
		return Result(DisplayRefreshRateDecision::Quarantined,
			DisplayRefreshRateReason::UnexplainedCompensation, true);
	}

	DisplayRefreshRateResult result = Result(
		input.stable ? DisplayRefreshRateDecision::Accepted :
			DisplayRefreshRateDecision::Warming,
		input.stable ? DisplayRefreshRateReason::Accepted :
			DisplayRefreshRateReason::Stabilizing);
	// The checks above validate all cadence and nominal-family constraints.
	// A short two-second observation may start the one reset/prefill sequence;
	// it is not phase confidence and must not be reused as such.
	if (std::isfinite(input.startupObservationSeconds) &&
		input.startupObservationSeconds >=
			MINIMUM_STARTUP_OBSERVATION_SECONDS)
	{
		result.startupRateHz = input.candidateRateHz;
		result.startupValidated = true;
	}
	// Ten seconds gives stronger current-rate evidence while keeping the
	// 30-second phase/scene confidence separate from image startup.
	if (std::isfinite(input.readinessObservationSeconds) &&
		input.readinessObservationSeconds >=
			MINIMUM_READINESS_OBSERVATION_SECONDS)
	{
		result.readinessRateHz = input.candidateRateHz;
		result.readinessValidated = true;
	}
	if (input.stable)
		result.selectedRateHz = input.candidateRateHz;
	return result;
}

const char* ToString(DisplayRefreshRateDecision decision)
{
	switch (decision)
	{
	case DisplayRefreshRateDecision::Accepted: return "accepted";
	case DisplayRefreshRateDecision::Warming: return "warming";
	case DisplayRefreshRateDecision::Quarantined: return "quarantined";
	case DisplayRefreshRateDecision::Unavailable: return "unavailable";
	default: return "unavailable";
	}
}

const char* ToString(DisplayRefreshRateReason reason)
{
	switch (reason)
	{
	case DisplayRefreshRateReason::Accepted: return "candidate validated";
	case DisplayRefreshRateReason::NoSamples: return "no measured samples";
	case DisplayRefreshRateReason::InsufficientSamples:
		return "insufficient raw interval count";
	case DisplayRefreshRateReason::Stabilizing:
		return "measurement stability warm-up";
	case DisplayRefreshRateReason::NonFiniteCandidate:
		return "candidate is not finite";
	case DisplayRefreshRateReason::StaleCandidate:
		return "candidate publication is stale";
	case DisplayRefreshRateReason::InvalidRawCadence:
		return "raw wait cadence is invalid";
	case DisplayRefreshRateReason::InvalidIntervalRange:
		return "raw wait interval range is invalid";
	case DisplayRefreshRateReason::RawCadenceExceedsCandidate:
		return "raw cadence exceeds compensated candidate";
	case DisplayRefreshRateReason::HarmonicMismatch:
		return "candidate is a harmonic of nominal while raw cadence matches nominal";
	case DisplayRefreshRateReason::NominalMismatch:
		return "candidate is implausible for Windows target-path nominal";
	case DisplayRefreshRateReason::UnexplainedCompensation:
		return "compensation factor is unexplained without a nominal cross-check";
	default: return "unknown";
	}
}

bool DisplayOutputModeMatches(const DisplayOutputModeState& expected,
    const DisplayOutputModeState& observed)
{
    const bool scanMatches = expected.scan == DisplayOutputScan::Progressive ?
        observed.scan != DisplayOutputScan::InterlacedUpper && observed.scan != DisplayOutputScan::InterlacedLower :
        expected.scan == observed.scan;
    return observed.targetKnown && expected.refreshRate.numerator && expected.refreshRate.denominator &&
        observed.refreshRate.numerator && observed.refreshRate.denominator && expected.sourceWidth && expected.sourceHeight &&
        expected.targetWidth && expected.targetHeight &&
        expected.sourceWidth == observed.sourceWidth && expected.sourceHeight == observed.sourceHeight &&
        expected.targetWidth == observed.targetWidth && expected.targetHeight == observed.targetHeight &&
        scanMatches && DisplayRefreshRatesEquivalentForRestore(expected.refreshRate, observed.refreshRate);
}
bool DisplayOutputModeChangesRaster(const DisplayOutputModeState& before,
    const DisplayOutputModeState& desired)
{
    return desired.sourceWidth != before.sourceWidth || desired.sourceHeight != before.sourceHeight ||
        desired.targetWidth != before.targetWidth || desired.targetHeight != before.targetHeight;
}
bool DisplayOutputModePrefersGdi(const DisplayOutputModeState& before,
    const DisplayOutputModeState& desired)
{
    return desired.sourceWidth && desired.sourceHeight &&
        desired.sourceWidth == desired.targetWidth && desired.sourceHeight == desired.targetHeight &&
        DisplayOutputModeChangesRaster(before, desired);
}
bool DisplayOutputModeVerifier::Observe(bool querySucceeded, const DisplayOutputModeState& observed)
{
    if (!querySucceeded || !DisplayOutputModeMatches(expected_, observed)) consecutive_ = 0;
    else if (consecutive_ < 2) ++consecutive_;
    return consecutive_ >= 2;
}
