// Standalone libplacebo API 388 D3D11 scaler test. Run a separate process for
// each DLL, then compare the PIXELS lines. No player, swapchain or cache files.
// MSVC x64 /MD /O2 /EHsc /std:c++17, libplacebo-388.lib d3d11.lib dxgi.lib.
#define NOMINMAX
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <windows.h>
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")
#include <libplacebo/log.h>
#include <libplacebo/d3d11.h>
#include <libplacebo/cache.h>
#include <libplacebo/dispatch.h>
#include <libplacebo/renderer.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

static_assert(PL_API_VER == 388, "Requires the VP API 388 headers");
namespace {
using Clock = std::chrono::steady_clock;
void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
double ms(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

std::string sha256(std::vector<uint8_t>& bytes) {
    unsigned char digest[32]{};
    require(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, bytes.data(),
        static_cast<ULONG>(bytes.size()), digest, sizeof(digest)) >= 0, "SHA-256 failed");
    const char* hex = "0123456789abcdef";
    std::string s;
    for (auto c : digest) { s += hex[c >> 4]; s += hex[c & 15]; }
    return s;
}

struct Sample {
    int translations = 0, dxbc = 0, hits = 0, passes = 0, x = 0, y = 0;
    double compileMs = 0;
    static void log(void* ptr, pl_log_level level, const char* msg) {
        auto& s = *static_cast<Sample*>(ptr);
        if (level <= PL_LOG_ERR) std::fprintf(stderr, "%s\n", msg);
        if (std::strstr(msg, "Using cached DXBC")) ++s.hits;
        if (!std::strncmp(msg, "Spent ", 6) && std::strstr(msg, " translating ")) {
            if (std::strstr(msg, "GLSL to SPIR-V")) ++s.translations;
            if (std::strstr(msg, "HLSL to DXBC")) ++s.dxbc;
            s.compileMs += std::strtod(msg + 6, nullptr);
        }
    }
    static void info(void* ptr, const pl_render_info* info) {
        if (!info || !info->pass || !info->pass->shader) return;
        auto& s = *static_cast<Sample*>(ptr);
        ++s.passes;
        const auto* desc = info->pass->shader->description;
        if (desc && std::strstr(desc, "ortho (horiz)")) ++s.x;
        if (desc && std::strstr(desc, "ortho (vert)")) ++s.y;
    }
};

struct Axis {
    int pixels, taps, columns;
};
struct Case { Axis x, y; bool fractional; };

struct Fixture {
    const int w, h;
    const bool dynamic, fp16, catmull;
    const pl_filter_config* filter;
    const char* mode;
    const char* format;
    Sample sample;
    pl_log log = nullptr;
    pl_d3d11 device = nullptr;
    pl_gpu gpu = nullptr;
    pl_cache cache = nullptr;
    pl_renderer rr = nullptr;
    pl_tex src = nullptr, dst = nullptr;
    pl_render_params params{};
    std::vector<Case> cases;
    std::map<std::pair<int,int>, std::string> reference;

    Fixture(bool uhd, bool useDynamic, bool floating, bool tv)
        : w(uhd ? 3840 : 512), h(uhd ? 2160 : 416), dynamic(useDynamic), fp16(floating), catmull(tv),
          filter(tv ? &pl_filter_catmull_rom : &pl_filter_lanczos),
          mode(dynamic ? "dynamic" : "static"), format(fp16 ? "rgba16hf" : "rgb10a2") {}
    ~Fixture() {
        pl_renderer_destroy(&rr);
        if (gpu) {
            pl_tex_destroy(gpu, &dst);
            pl_tex_destroy(gpu, &src);
        }
        pl_d3d11_destroy(&device);
        pl_cache_destroy(&cache);
        pl_log_destroy(&log);
    }

    // Mirror sample_ortho2's filter generation on the CPU, outside all timers.
    // Choose ratios centered between row-size cutoffs to avoid ambiguous taps.
    Axis axis(int srcSize, int taps, bool fractional) {
        if (!taps) return {srcSize, 0, 0};
        const double radius = catmull ? 2.0 : 3.0;
        // Choose the 4096-tap case by ratio, independent of adapter limits.
        if (taps == 4096) { srcSize = 2048; fractional = true; }
        const int out = int(std::lround(radius * srcSize / (taps / 2 - 0.5)));
        pl_filter_params p{};
        p.config = *filter;
        p.config.blur = std::max(1.0f, float(1.0 / (float(out) / (srcSize - (fractional ? 0.5f : 0.0f)))));
        p.lut_entries = 256;
        p.max_row_size = gpu->limits.max_tex_2d_dim / 4;
        p.row_stride_align = 4;
        pl_filter f = pl_filter_generate(log, &p);
        require(f != nullptr, "Filter generation failed");
        Axis result{out, f->row_size, f->row_stride / 4};
        pl_filter_free(&f);
        if (result.taps != taps || result.columns != (taps + 3) / 4) {
            std::fprintf(stderr, "src=%d out=%d requested=%d actual=%d columns=%d max=%d\n",
                srcSize, out, taps, result.taps, result.columns, p.max_row_size);
            throw std::runtime_error("Unexpected filter geometry");
        }
        return result;
    }

    void init(bool warp, bool extreme) {
        pl_log_params lp{};
        lp.log_cb = Sample::log;
        lp.log_priv = &sample;
        lp.log_level = PL_LOG_DEBUG;
        log = pl_log_create(PL_API_VER, &lp);
        require(log != nullptr, "Log creation failed");
        pl_d3d11_params dp{};
        dp.allow_software = dp.force_software = warp;
        device = pl_d3d11_create(log, &dp);
        require(device != nullptr, "D3D11 device creation failed");
        std::printf("DEVICE mode=%s software=%d warp_requested=%d\n", mode,int(device->software),int(warp));
        require(device->software == warp, "Unexpected D3D11 adapter type");
        gpu = device->gpu;
        pl_cache_params cp{};
        cp.max_total_size = 128u << 20;
        cache = pl_cache_create(&cp);
        require(cache != nullptr, "Cache creation failed");
        pl_gpu_set_cache(gpu, cache);
        params = pl_render_fast_params;
        params.upscaler = params.downscaler = filter;
        params.disable_builtin_scalers = true;
        params.disable_linear_scaling = true;
        params.skip_anti_aliasing = false;
        params.dynamic_constants = dynamic;
        params.dither_params = nullptr;
        params.info_callback = Sample::info;
        params.info_priv = &sample;

        // Gradients, high frequencies, hard steps and independent noise in RGB.
        std::vector<uint32_t> pixels(size_t(w) * h);
        uint32_t rng = 0x1483397u;
        for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
            rng = rng * 1664525u + 1013904223u;
            const uint32_t r = (x * 799 / w + y * 11 + (rng >> 26)) & 1023;
            const uint32_t g = (y * 1023 / h + ((x / 7 ^ y / 5) & 1) * 627) & 1023;
            const uint32_t b = ((x ^ y) & 1) ? (rng >> 22) : (x < w / 3 ? 97 : 930);
            pixels[size_t(y) * w + x] = r | (g << 10) | (b << 20) | (3u << 30);
        }
        pl_tex_params t{};
        t.w = w; t.h = h;
        t.format = pl_find_named_fmt(gpu, "rgb10a2");
        t.sampleable = true;
        t.initial_data = pixels.data();
        require(t.format && t.format->texel_size == 4, "RGB10 input unavailable");
        src = pl_tex_create(gpu, &t);
        require(src != nullptr, "Source allocation failed");
        pl_gpu_finish(gpu);

        // A/B/A on each axis and on two passes, including widths 3, 5, 6, 8.
        // N=22 and N=24 deliberately share a table width with different offsets.
        auto add = [&](int x, int y, bool frac = false) { cases.push_back({axis(w,x,frac), axis(h,y,frac), frac}); };
        add(10,0); add(22,0); add(10,0); add(24,0); add(30,0); add(14,0);
        add(0,10); add(0,24); add(0,10); add(0,22); add(0,30); add(0,18);
        add(10,14); add(24,30); add(10,14); add(30,22); add(18,10); add(8,8);
        add(22,30,true); add(10,14); add(22,30,true);
        // Unity LUT divisor, non-power-of-two reciprocal and changing tap counts
        // within one table width. The first case also tests upscaling.
        add(catmull ? 4 : 6,0); add(8,0); add(12,0); add(16,0); add(34,0);
        add(0,catmull ? 4 : 6); add(0,8); add(0,12); add(0,16); add(0,34);
        if (extreme) { add(4096,0); add(10,0); add(4096,0); }
    }

    void keys() {
        std::vector<uint64_t> keys;
        keys.reserve(pl_cache_objects(cache));
        pl_cache_iterate(cache, [](void* ptr, pl_cache_obj obj) {
            static_cast<std::vector<uint64_t>*>(ptr)->push_back(obj.key);
        }, &keys);
        std::sort(keys.begin(), keys.end());
        std::printf("KEYS mode=%s", mode);
        for (auto key : keys) std::printf(" %016llx", static_cast<unsigned long long>(key));
        std::puts("");
    }

    pl_frame frame(pl_tex tex, int depth) const {
        pl_frame f{};
        f.num_planes = 1;
        auto& p = f.planes[0];
        p.texture = tex;
        p.components = 4;
        for (int i = 0; i < 4; ++i) p.component_mapping[i] = i;
        f.repr.sys = PL_COLOR_SYSTEM_RGB;
        f.repr.levels = PL_COLOR_LEVELS_FULL;
        f.repr.alpha = PL_ALPHA_NONE;
        f.repr.bits.sample_depth = f.repr.bits.color_depth = depth;
        f.color.primaries = PL_COLOR_PRIM_BT_709;
        f.color.transfer = PL_COLOR_TRC_GAMMA24;
        return f;
    }

    void run(const char* phase, bool fresh) {
        if (fresh) {
            pl_renderer_destroy(&rr);
            rr = pl_renderer_create(log, gpu);
            require(rr != nullptr, "Renderer creation failed");
        }
        int compiled = 0, hits = 0, index = 0;
        double drawTotal = 0, drawPeak = 0, drainTotal = 0, compileTotal = 0;
        const int before = pl_cache_objects(cache);
        for (const auto& c : cases) {
            const int x = c.x.pixels, y = c.y.pixels;
            pl_tex_params t{};
            t.w = x; t.h = y;
            t.format = pl_find_named_fmt(gpu, format);
            require(t.format && t.format->texel_size == (fp16 ? 8u : 4u), "Output format unavailable");
            t.renderable = t.host_readable = t.blit_dst = true;
            require(pl_tex_recreate(gpu, &dst, &t), "Output allocation failed");
            const float clear[] = {0, 0, 0, 1};
            pl_tex_clear(gpu, dst, clear);
            auto input = frame(src, 10);
            if (c.fractional) input.crop = pl_rect2df{0.25f,0.25f,w-0.25f,h-0.25f};
            if (c.x.taps == 4096) input.crop = pl_rect2df{0.25f,0.0f,2047.75f,float(h)};
            const auto output = frame(dst, fp16 ? 16 : 10);
            std::vector<uint8_t> bytes(size_t(x) * y * t.format->texel_size);
            pl_gpu_finish(gpu);
            sample = {};
            const int prior = pl_cache_objects(cache);
            const auto start = Clock::now();
            require(pl_render_image(rr, &input, &output, &params), "Draw failed");
            const double cpu = ms(start);
            pl_gpu_finish(gpu);
            const double drained = ms(start);
            const auto s = sample;
            require(pl_renderer_get_errors(rr).errors == PL_RENDER_ERR_NONE, "Renderer fallback or error");
            require(bool(s.x) == bool(c.x.taps) && bool(s.y) == bool(c.y.taps), "Missing orthogonal scaler pass");
            pl_tex_transfer_params read{};
            read.tex = dst;
            read.ptr = bytes.data();
            const auto readStart = Clock::now();
            require(pl_tex_download(gpu, &read), "Readback failed");
            const double readMs = ms(readStart);
            const auto pixelSize = t.format->texel_size;
            require(std::memcmp(bytes.data(), bytes.data() + pixelSize, bytes.size() - pixelSize) != 0,
                "Blank or constant output");
            const auto hash = sha256(bytes);
            const auto old = reference.emplace(std::make_pair(c.fractional ? -x : x,y), hash);
            std::printf("PIXELS mode=%s src=%dx%d fmt=%s phase=%s case=%d dst=%dx%d fractional=%d taps=%d,%d lut=%d,%d bytes=%zu sha256=%s\n",
                mode,w,h,format,phase,index,x,y,int(c.fractional || c.x.taps == 4096),c.x.taps,c.y.taps,c.x.columns,c.y.columns,bytes.size(),hash.c_str());
            std::printf("TIME mode=%s phase=%s case=%d passes=%d translations=%d dxbc=%d hits=%d new_objects=%d "
                "translate_ms=%.3f draw_ms=%.3f through_drain_ms=%.3f read_ms=%.3f\n",
                mode,phase,index,s.passes,s.translations,s.dxbc,s.hits,pl_cache_objects(cache)-prior,
                s.compileMs,cpu,drained,readMs);
            require(old.first->second == hash, "Same geometry changed pixels on return or replay");
            drawTotal += cpu;
            drawPeak = std::max(drawPeak,cpu);
            drainTotal += drained;
            compileTotal += s.compileMs;
            compiled += s.translations;
            hits += s.hits;
            ++index;
        }
        std::printf("SUMMARY mode=%s src=%dx%d fmt=%s phase=%s draws=%d translations=%d hits=%d added=%d objects=%d "
            "translate_ms=%.3f draw_total_ms=%.3f draw_peak_ms=%.3f through_drain_total_ms=%.3f\n",
            mode,w,h,format,phase,index,compiled,hits,pl_cache_objects(cache)-before,pl_cache_objects(cache),
            compileTotal,drawTotal,drawPeak,drainTotal);
        require(!std::strcmp(phase,"cold") ? compiled > 0 : compiled == 0, "Unexpected cold or repeat translations");
        if (!std::strcmp(phase,"reload")) require(hits > 0, "Fresh renderer did not consult DXBC cache");
    }
};
}

int main(int argc, char** argv) {
    try {
        bool uhd = false, fp16 = false, dynamic = true, control = true, warp = false, catmull = false, extreme = false;
        for (int i = 1; i < argc; ++i) {
            if (!std::strcmp(argv[i],"--4k")) uhd = true;
            else if (!std::strcmp(argv[i],"--warp")) warp = true;
            else if (!std::strcmp(argv[i],"--float")) fp16 = true;
            else if (!std::strcmp(argv[i],"--catmull")) catmull = true;
            else if (!std::strcmp(argv[i],"--extreme")) extreme = true;
            else if (!std::strcmp(argv[i],"--dynamic-only")) control = false;
            else if (!std::strcmp(argv[i],"--static-only")) dynamic = false;
            else throw std::runtime_error("Options: [--warp] [--4k] [--float] [--catmull] [--extreme] [--dynamic-only | --static-only]");
        }
        require(dynamic || control, "Choose a single mode or omit both mode options");
        require(!extreme || (uhd && !control), "Use --4k --dynamic-only with --extreme");
        std::printf("FILTER %s\n", catmull ? "catmull_rom" : "lanczos");
        wchar_t path[32768]{};
        auto module = GetModuleHandleW(L"libplacebo-388.dll");
        require(module && GetModuleFileNameW(module, path, 32768), "Cannot identify loaded libplacebo DLL");
        std::printf("DLL path=%ls api=%d version=%s\n", path, PL_API_VER, pl_version());
        for (bool mode : {true,false}) {
            if (mode ? !dynamic : !control) continue;
            Fixture f(uhd,mode,fp16,catmull);
            f.init(warp,extreme);
            f.run("cold",true);
            f.run("repeat",false);
            f.run("reload",true);
            f.keys();
        }
        std::puts("PASS orthogonal scaling, repeated geometry and DXBC replay");
        return 0;
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "FAIL %s\n", ex.what());
        return 1;
    }
}
