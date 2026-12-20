#pragma once

// Maps the resolved VP Renderer settings to the exact libplacebo parameter
// structures passed to pl_render_image.  Keeping this boundary separate makes
// the mapping independently testable without creating a D3D11 renderer.

#include <libplacebo/renderer.h>

#include <string>
#include "../ToneMappingTuning.h"

namespace LibplaceboRenderParameters
{
    // API 388 clears uncovered pixels at pass_output_target, after the
    // synchronous HDR peak readback. Full-coverage draws replace every pixel.
    // Do not depend on that clear for blending or nonstandard borders.
    inline bool OutputPassClearsMatte(const pl_frame& target, const pl_render_params& params)
    {
        return target.num_planes == 1 && target.repr.sys == PL_COLOR_SYSTEM_RGB &&
            !params.blend_params && !params.skip_target_clearing &&
            params.border == PL_CLEAR_COLOR && params.background_transparency == 0.0f &&
            params.background_color[0] == 0.0f && params.background_color[1] == 0.0f &&
            params.background_color[2] == 0.0f;
    }

    // A saved zero is explicit black, not libplacebo's unspecified sentinel.
    inline float ResolveTargetBlack(float blackNits)
    {
        return blackNits == 0.0f ? PL_COLOR_HDR_BLACK : blackNits;
    }

	// "Auto" deliberately means retain the selected quality preset's value.
	enum class Toggle
	{
		Auto,
		On,
		Off
	};

	// Peak detection has two deliberately distinct native parameter sets.
	// Do not collapse Standard and HighQuality into Toggle::On: the latter has
	// a much higher percentile and a substantially higher cost.
	enum class PeakDetection
	{
		Auto,
		Standard,
		HighQuality,
		Off
	};

	struct Settings
	{
		std::string quality = "high";
		std::string toneMapping = "auto";
		std::string gamutMapping = "auto";
		PeakDetection peakDetection = PeakDetection::Auto;
		ToneMappingTuning::Overrides toneTuning{};
		bool dynamicTarget = true;
        bool customToneMapping = false;
		bool hasContrastRecovery = false;
		float contrastRecovery = 0.0f;
		std::string upscaler = "auto";
		std::string downscaler = "auto";
        std::string chromaUpscaler = "bicubic";
		// Canonical setting for new configuration. "Auto" preserves the
		// quality preset, "off" disables it, and the other values select an
		// explicit parameter set. `deband` remains for legacy configuration.
		std::string debandStrength = "auto";
		Toggle deband = Toggle::Auto;
		Toggle sigmoid = Toggle::Auto;
		// auto uses the quality preset; the remaining values name the
		// libplacebo PL_DITHER_* methods, with off disabling dithering.
		std::string dithering = "auto";
		// VP is an interactive renderer: output dimensions, crop geometry and
		// presentation properties can change while the renderer remains live.
		// Keep those values out of compiled program keys so a window resize does
		// not synchronously manufacture a new shader variant.
		bool dynamicConstants = false;
	};

	struct Projection
	{
		// These names identify the data export read from libplacebo. They are
		// intentionally retained for tests and diagnostics; the actual
		// structures below are the values sent to libplacebo.
		std::string qualityPresetExport;
		std::string toneMappingExport;
		std::string gamutMappingExport;
		std::string upscalerExport;
		std::string downscalerExport;

		pl_render_params renderParams{};
		pl_color_map_params colorMapParams{};
		pl_peak_detect_params peakDetectParams{};
		pl_sigmoid_params sigmoidParams{};
		pl_deband_params debandParams{};
		pl_dither_params ditherParams{};
	};

	// The target calibration LUT is attached to pl_frame, not render parameters;
	// `hasDisplayLut` remains for source compatibility and does not alter DTM,
	// peak detection, dither, or error diffusion.
	// Returns false only when the expected libplacebo runtime data cannot be
	// obtained. The caller receives a human-readable error in `error`.
    const char* ResolvedPeakDetection(const pl_render_params& parameters);
    std::string ResolvedDithering(const pl_render_params& parameters);

	bool Build(const Settings& settings, bool hasDisplayLut,
		Projection& projection, std::string& error);

	// SDR is display-referred: brightness controls belong only to HDR tone mapping.
	// Equal fixed source/target references preserve SDR code values and keep the
	// renderer's HDR-only scaling/peak decisions independent of display settings.
	void ApplySourceLuminance(bool inputIsSdr, pl_color_space& source);
	void ApplyTargetLuminance(bool inputIsSdr, float targetNits, float blackNits,
		pl_color_space& target);

	// Contain the pre-upstream-4dbc490b D3D11 max_luma-based HDR selection.
	// This copy is transport metadata only; HDR tone mapping keeps its target.
	pl_color_space MakeSwapchainColorHint(const pl_color_space& output);

	// Applies the user-declared native display precision to an already resolved
	// target representation. The storage depth remains unchanged; lower display
	// precision is represented MSB-aligned so libplacebo dithers and writes the
	// correct full-range values into a higher-depth RGB swapchain.
	void ApplyDisplayBitDepth(const std::string& displayBitDepth,
		pl_color_repr& targetRepresentation);
}
