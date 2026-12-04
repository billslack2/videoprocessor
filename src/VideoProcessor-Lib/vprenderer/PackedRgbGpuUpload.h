#pragma once

#include "AlphaNativeRgbIngress.h"
#include <string>
#include <libplacebo/dispatch.h>
#include <libplacebo/shaders/custom.h>
#include <libplacebo/shaders/sampling.h>
#include <libplacebo/utils/upload.h>

// Uploads a packed RGB frame whose pad sits in the low bits (R10l, R10b),
// which no D3D11 texture format matches (AlphaNativeRgbIngress.h). The
// 32-bit words upload unchanged into an R10G10B10A2 texture, read there as
// plain bit fields; a GPU pass reassembles each word, byte-swaps it for
// R10b, and writes the R, G and B components into destination. No CPU copy.
inline bool UploadLowPadNativeRgb(pl_gpu gpu, pl_log log, pl_dispatch& nativeRgbDispatch,
	pl_tex& nativeRgbPackedTexture, pl_tex& destination, const pl_plane_data& source,
	const AlphaNativeRgbLayout& layout, pl_plane& out)
{
	struct pl_plane_data packed = source;
	packed.swapped = false;
	uint64_t wordFields[4] = { 0x000003FFu, 0x000FFC00u, 0x3FF00000u, 0xC0000000u };
	pl_plane_data_from_mask(&packed, wordFields);
	struct pl_plane packedPlane{};
	if (!pl_upload_plane(gpu, &packedPlane, &nativeRgbPackedTexture, &packed))
		return false;

	constexpr auto required = static_cast<pl_fmt_caps>(
		PL_FMT_CAP_RENDERABLE | PL_FMT_CAP_SAMPLEABLE | PL_FMT_CAP_BLITTABLE);
	pl_fmt format = nativeRgbPackedTexture->params.format;
	// Some D3D11 devices can sample packed RGB10 but cannot blit it.
	// Keep the upload packed and use a higher-precision history-compatible output.
	if ((format->caps & required) != required)
		format = pl_find_fmt(gpu, PL_FMT_UNORM, 4, 16, 16, required);
	if (!format)
		return false;
	struct pl_tex_params target{};
	target.w = source.width;
	target.h = source.height;
	target.format = format;
	target.sampleable = true;
	target.renderable = true;
	// Smooth Motion retains this plane by copying it into its GPU history.
	target.blit_src = true;
	target.storable = (format->caps & PL_FMT_CAP_STORABLE) != 0;
	if (!pl_tex_recreate(gpu, &destination, &target))
		return false;

	if (!nativeRgbDispatch)
		nativeRgbDispatch = pl_dispatch_create(log, gpu);
	if (!nativeRgbDispatch)
		return false;
	pl_dispatch_reset_frame(nativeRgbDispatch);
	pl_shader sh = pl_dispatch_begin(nativeRgbDispatch);
	struct pl_sample_src sample{};
	sample.tex = nativeRgbPackedTexture;
	std::string body =
		"uvec4 field = uvec4(round(color * vec4(1023.0, 1023.0, 1023.0, 3.0)));\n"
		"uint word = field.x | (field.y << 10u) | (field.z << 20u) | (field.w << 30u);\n";
	if (layout.swapped)
		body += "word = (word >> 24u) | ((word >> 8u) & 0xFF00u) | "
			"((word << 8u) & 0xFF0000u) | (word << 24u);\n";
	std::string components;
	for (int c = 0; c < 3; ++c)
	{
		const uint64_t mask = layout.masks[c] >> AlphaNativeRgbMaskShift(layout.masks[c]);
		const std::string max = std::to_string(mask) + "u";
		components += (c ? ", " : "") + std::string("float((word >> ") +
			std::to_string(AlphaNativeRgbMaskShift(layout.masks[c])) + "u) & " + max +
			") / " + std::to_string(mask) + ".0";
	}
	body += "color = vec4(" + components + ", 1.0);\n";
	struct pl_custom_shader unpack{};
	unpack.description = "packed RGB unpack";
	unpack.body = body.c_str();
	unpack.input = PL_SHADER_SIG_COLOR;
	unpack.output = PL_SHADER_SIG_COLOR;
	if (!pl_shader_sample_nearest(sh, &sample) || !pl_shader_custom(sh, &unpack))
	{
		pl_dispatch_abort(nativeRgbDispatch, &sh);
		return false;
	}
	struct pl_dispatch_params run{};
	run.shader = &sh;
	run.target = destination;
	if (!pl_dispatch_finish(nativeRgbDispatch, &run))
		return false;

	out = {};
	out.texture = destination;
	out.components = 3;
	out.component_mapping[0] = PL_CHANNEL_R;
	out.component_mapping[1] = PL_CHANNEL_G;
	out.component_mapping[2] = PL_CHANNEL_B;
	return true;
}
