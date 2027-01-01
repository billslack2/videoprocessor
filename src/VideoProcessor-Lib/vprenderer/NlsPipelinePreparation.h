#pragma once

#include <libplacebo/cache.h>
#include <libplacebo/d3d11.h>
#include <libplacebo/options.h>
#include <libplacebo/shaders/custom.h>
#include <objbase.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <unordered_set>
#include <vector>

// Only CPU-owned snapshots cross this boundary. The compiler owns its device,
// immediate context, renderer, hooks and textures. pl_cache is explicitly
// thread-safe; the owner must Stop() before destroying that cache or its DLL.
class NlsPipelinePreparation {
public:
    enum class Status { Missing, Pending, Ready, Failed };

    struct Lut {
        pl_custom_lut value{};
        std::vector<float> data;
        const pl_custom_lut* Copy(const pl_custom_lut* input) {
            if (!input) return nullptr;
            value = *input;
            const size_t count = size_t(input->size[0]) *
                std::max(1, input->size[1]) * std::max(1, input->size[2]) * 3;
            if (!input->data || !count || count > 64u * 1024u * 1024u)
                throw std::runtime_error("invalid preparation LUT");
            data.assign(input->data, input->data + count);
            value.data = data.data();
            return &value;
        }
    };

    struct Frame {
        pl_frame value{};
        pl_tex_params textures[PL_MAX_PLANES]{};
        std::string formats[PL_MAX_PLANES];
        pl_dovi_metadata dovi{};
        std::vector<unsigned char> profile;
        Lut lut;
        void Copy(const pl_frame& input) {
            // VP uses profile bytes, not externally owned ICC objects. Refuse
            // an unsupported contract instead of borrowing GPU-backed state.
            if (input.icc || input.acquire || input.release || input.film_grain.type == PL_FILM_GRAIN_H274 || input.num_planes <= 0 ||
                input.num_planes > PL_MAX_PLANES)
                throw std::runtime_error("unsupported preparation frame");
            value = input;
            value.prev = value.next = nullptr;
            value.user_data = nullptr;
            value.overlays = nullptr;
            value.num_overlays = 0; // UI overlays have their own warm draw passes.
            if (input.repr.dovi) { dovi = *input.repr.dovi; value.repr.dovi = &dovi; }
            if (input.profile.data && input.profile.len) {
                const auto bytes = static_cast<const unsigned char*>(input.profile.data);
                profile.assign(bytes, bytes + input.profile.len);
                value.profile.data = profile.data();
            }
            value.lut = lut.Copy(input.lut);
            for (int i = 0; i < input.num_planes; ++i) {
                if (!input.planes[i].texture) throw std::runtime_error("missing preparation texture");
                textures[i] = input.planes[i].texture->params;
                formats[i] = textures[i].format->name;
                textures[i].format = nullptr;
                textures[i].initial_data = nullptr;
                textures[i].user_data = nullptr;
                value.planes[i].texture = nullptr;
            }
        }
        bool Create(pl_gpu gpu) {
            for (int i = 0; i < value.num_planes; ++i) {
                auto p = textures[i];
                p.format = pl_find_named_fmt(gpu, formats[i].c_str());
                if (!p.format) return false;
                p.export_handle = p.import_handle = static_cast<pl_handle_type>(0);
                p.shared_mem = {};
                p.blit_dst = true;
                value.planes[i].texture = pl_tex_create(gpu, &p);
                if (!value.planes[i].texture) return false;
                const float black[4] = {0, 0, 0, 1};
                pl_tex_clear(gpu, value.planes[i].texture, black);
            }
            return true;
        }
        void Destroy(pl_gpu gpu) {
            for (int i = 0; i < value.num_planes; ++i)
                pl_tex_destroy(gpu, &value.planes[i].texture);
        }
    };

    // Owned only by a single background worker. Reuse the D3D device, never
    // the live GPU, hook bindings, renderer history or request textures.
    struct Compiler {
        unsigned creates = 0, reuses = 0, translations = 0, dxbcHits = 0;
        double setupMs = 0.0, compileMs = 0.0;

        explicit Compiler(bool trace = true) : tracePrograms(trace) {}
        Compiler(const Compiler&) = delete;
        Compiler& operator=(const Compiler&) = delete;
        ~Compiler() { Reset(); }

        void Reset() {
            if (device) pl_d3d11_destroy(&device);
            if (logger) pl_log_destroy(&logger);
            attached = nullptr;
        }
        void BeginJob() {
            creates = reuses = translations = dxbcHits = 0;
            setupMs = compileMs = 0.0;
        }
        pl_gpu Acquire(pl_cache cache, LUID adapter, int level, bool noCompute) {
            if (device && attached == cache &&
                params.adapter_luid.HighPart == adapter.HighPart &&
                params.adapter_luid.LowPart == adapter.LowPart &&
                params.min_feature_level == level && params.no_compute == noCompute &&
                !pl_gpu_is_failed(device->gpu)) {
                ++reuses;
                return device->gpu;
            }
            Reset();
            const auto start = std::chrono::steady_clock::now();
            if (tracePrograms) {
                pl_log_params logging{};
                logging.log_priv = this;
                logging.log_level = PL_LOG_DEBUG;
                logging.log_cb = Observe;
                logger = pl_log_create(PL_API_VER, &logging);
            }
            params.adapter_luid = adapter;
            params.min_feature_level = params.max_feature_level = level;
            params.no_compute = noCompute;
            ++creates;
            device = pl_d3d11_create(logger, &params);
            setupMs += std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - start).count();
            if (!device) return nullptr;
            attached = cache;
            pl_gpu_set_cache(device->gpu, cache);
            return device->gpu;
        }
    private:
        bool tracePrograms;
        const DWORD owner = GetCurrentThreadId();
        pl_d3d11_params params{};
        pl_d3d11 device = nullptr;
        pl_log logger = nullptr;
        pl_cache attached = nullptr;

        static void Observe(void* priv, pl_log_level, const char* message) {
            // Match ProgramSample on the worker's own log. Never touch live
            // logging levels or conflate driver device setup with translation.
            auto& self = *static_cast<Compiler*>(priv);
            if (!message || GetCurrentThreadId() != self.owner) return;
            if (std::strstr(message, "Using cached DXBC")) ++self.dxbcHits;
            if (std::strncmp(message, "Spent ", 6) == 0 && std::strstr(message, " translating ")) {
                self.compileMs += std::strtod(message + 6, nullptr);
                if (std::strstr(message, "GLSL to SPIR-V")) ++self.translations;
            }
        }
    };

    // pl_options_reset leaves external data pointers in a subset of options.
    // Own the same snapshot for normalization and the final presentation pass.
    struct Options {
        Lut lut;
        pl_options options = nullptr;
        pl_blend_params blend{};
        pl_error_diffusion_kernel diffusion{};
        std::string diffusionName, diffusionDescription;
        explicit Options(const pl_render_params& params) {
            options = pl_options_alloc(nullptr);
            if (!options) throw std::bad_alloc();
            try {
                pl_options_reset(options, &params);
                options->params.hooks = nullptr;
                options->params.num_hooks = 0;
                options->params.info_callback = nullptr;
                options->params.info_priv = nullptr;
                options->params.lut = lut.Copy(params.lut);
                if (params.blend_params) { blend = *params.blend_params; options->params.blend_params = &blend; }
                if (params.error_diffusion) {
                    diffusion = *params.error_diffusion;
                    if (diffusion.name) {
                        diffusionName = diffusion.name;
                        diffusion.name = diffusionName.c_str();
                    }
                    if (diffusion.description) {
                        diffusionDescription = diffusion.description;
                        diffusion.description = diffusionDescription.c_str();
                    }
                    options->params.error_diffusion = &diffusion;
                }
            } catch (...) { pl_options_free(&options); throw; }
        }
        ~Options() { pl_options_free(&options); }
        Options(const Options&) = delete;
        Options& operator=(const Options&) = delete;
    };

    struct Request : Options {
        Frame source, target;
        LUID adapter{};
        bool noCompute = false;
        int featureLevel = 0;
        std::string shader;
        float stretch = 1.0f, axis = 0.0f;
        float mixDuration = 0.5f;
        bool processedSource = false;
        bool subtitleOverlay = false;
        Request(const pl_frame& input, const pl_frame& output,
            const pl_render_params& params, std::string text)
            : Options(params), shader(std::move(text)) {
            source.Copy(input);
            target.Copy(output);
        }
        Request(const Request&) = delete;
        Request& operator=(const Request&) = delete;

        bool Compile(pl_cache cache) {
            Compiler compiler(false);
            return Compile(cache, compiler);
        }
        bool Compile(pl_cache cache, Compiler& compiler) {
            const auto gpu = compiler.Acquire(cache, adapter, featureLevel, noCompute);
            return gpu && CompileOnDevice(gpu);
        }
        bool CompileOnDevice(pl_gpu gpu) {
            struct Resources {
                pl_gpu gpu;
                pl_renderer renderer = nullptr;
                const pl_hook* hook = nullptr;
                Request& request;
                Resources(pl_gpu g, Request& r) : gpu(g), request(r) {}
                ~Resources() {
                    request.source.Destroy(gpu);
                    request.target.Destroy(gpu);
                    pl_mpv_user_shader_destroy(&hook);
                    pl_renderer_destroy(&renderer);
                }
            } owned(gpu, *this);
            owned.renderer = pl_renderer_create(nullptr, gpu);
            if (!shader.empty()) owned.hook = pl_mpv_user_shader_parse(gpu, shader.data(), shader.size());
            if (processedSource) {
                const auto format = pl_find_fmt(gpu, PL_FMT_FLOAT, 4, 16, 0,
                    static_cast<pl_fmt_caps>(PL_FMT_CAP_SAMPLEABLE|PL_FMT_CAP_RENDERABLE|PL_FMT_CAP_BLITTABLE));
                if (!format) return false;
                target.formats[0] = format->name;
                target.value.repr = pl_color_repr_rgb;
                target.value.repr.levels = PL_COLOR_LEVELS_FULL;
                target.value.repr.alpha = PL_ALPHA_NONE;
            }
            if (!owned.renderer || (!shader.empty() && !owned.hook) || !source.Create(gpu) || !target.Create(gpu)) return false;
            for (int i = 0; owned.hook && i < owned.hook->num_parameters; ++i) {
                const auto& parameter = owned.hook->parameters[i];
                if (!parameter.name || !parameter.data || parameter.type != PL_VAR_FLOAT) continue;
                if (std::string(parameter.name) == "stretch_ratio") parameter.data->f = stretch;
                if (std::string(parameter.name) == "warp_axis") parameter.data->f = axis;
            }
            auto params = options->params;
            params.hooks = owned.hook ? &owned.hook : nullptr;
            params.num_hooks = owned.hook ? 1 : 0;
            if (processedSource) {
                params.frame_mixer = nullptr;
                params.dither_params = nullptr; params.error_diffusion = nullptr; params.blend_params = nullptr;
            }
            // Neighbour metadata/textures are identical synthetic inputs; only
            // the shader topology matters. Prepare both field directions.
            pl_frame neighbor = source.value;
            if (source.value.field != PL_FIELD_NONE)
                source.value.prev = source.value.next = &neighbor;
            if (!pl_render_image(owned.renderer, &source.value, &target.value, &params)) return false;
            if (source.value.field != PL_FIELD_NONE) {
                source.value.field = pl_field_other(source.value.field);
                if (!pl_render_image(owned.renderer, &source.value, &target.value, &params)) return false;
            }
            if (source.value.field != PL_FIELD_NONE && params.deinterlace_params &&
                params.deinterlace_params->algo != PL_DEINTERLACE_BOB) {
                auto fallback = *params.deinterlace_params;
                fallback.algo = PL_DEINTERLACE_BOB;
                auto bob = params; bob.deinterlace_params = &fallback;
                source.value.prev = source.value.next = nullptr;
                for (int field = 0; field < 2; ++field) {
                    if (!pl_render_image(owned.renderer, &source.value, &target.value, &bob)) return false;
                    source.value.field = pl_field_other(source.value.field);
                }
                source.value.prev = source.value.next = &neighbor;
            }
            // Per-source subtitle layers are composited before scaling/tone mapping.
            // Prepare both presence/absence; only this private device owns the texture.
            if (subtitleOverlay) {
                pl_overlay_part part{};
                part.src = {0,0,float(source.textures[0].w),float(source.textures[0].h)};
                part.dst = part.src;
                pl_overlay overlay{}; overlay.tex = source.value.planes[0].texture;
                overlay.mode = PL_OVERLAY_NORMAL; overlay.coords = PL_OVERLAY_COORDS_SRC_FRAME;
                overlay.repr = pl_color_repr_rgb; overlay.repr.levels = PL_COLOR_LEVELS_FULL;
                overlay.repr.alpha = PL_ALPHA_INDEPENDENT; overlay.color = source.value.color;
                overlay.parts = &part; overlay.num_parts = 1;
                source.value.overlays = &overlay; source.value.num_overlays = 1;
                const bool rendered = pl_render_image(owned.renderer, &source.value, &target.value, &params);
                source.value.overlays = nullptr; source.value.num_overlays = 0;
                if (!rendered) return false;
            }
            if (params.frame_mixer) {
                using Timestamp = std::remove_const_t<std::remove_pointer_t<decltype(pl_frame_mix{}.timestamps)>>;
                // Match real capture spacing and output duration. Compressing
                // sixteen samples into a fraction of a frame invents an
                // oversized blend that the live cadence never requested.
                // Cover bounded startup/history sizes and fractional phases.
                const pl_frame* frames[16]{};
                uint64_t signatures[16]{};
                Timestamp timestamps[16]{};
                for (int count = 1; count <= 16; ++count) for (float phase : {0.0f, 0.25f, 0.5f, 0.75f}) {
                    for (int i = 0; i < count; ++i) {
                        frames[i] = &source.value;
                        signatures[i] = uint64_t(i + 1);
                        timestamps[i] = Timestamp(i - count / 2 + phase);
                    }
                    pl_frame_mix mix{};
                    mix.num_frames = count; mix.frames = frames;
                    mix.signatures = signatures; mix.timestamps = timestamps; mix.vsync_duration = mixDuration;
                    if (!pl_render_image_mix(owned.renderer, &mix, &target.value, &params)) return false;
                    pl_gpu_finish(gpu); // Bound background GPU work in flight.
                }
            }
            const auto errors = pl_renderer_get_errors(owned.renderer);
            for (int i = 0; i < errors.num_disabled_hooks; ++i)
                if (owned.hook && errors.disabled_hooks[i] == owned.hook->signature) return false;
            pl_gpu_finish(gpu);
            return !pl_gpu_is_failed(gpu);
        }
    };

    ~NlsPipelinePreparation() { Stop(); }
    Status Get(const std::string& key) const {
        const auto publication = std::atomic_load(&current);
        if (publication && publication->key == key)
            return publication->status.load(std::memory_order_acquire);
        const auto ready = std::atomic_load(&completed);
        return ready && ready->Contains(key)
            ? Status::Ready : Status::Missing;
    }
    // A replacement cancels pending work, not an in-flight driver call. A
    // superseded completion can populate the content-addressed cache but can
    // never activate a different selection. No lock is held while compiling.
    using Job = std::function<bool(Compiler&)>;
    bool Submit(const std::string& key, std::function<bool()> compile) {
        return Submit(key, [work = std::move(compile)](Compiler&) { return work(); });
    }
    bool Submit(const std::string& key, Job compile) {
        std::unique_lock<std::mutex> lock(mutex, std::try_to_lock);
        if (!lock.owns_lock() || stopping || !compile) return false;
        const auto status = Get(key);
        if (status == Status::Ready || status == Status::Pending) return true;
        if (!worker.joinable()) worker = std::thread([this] { Run(); });
        auto publication = std::make_shared<Publication>(key);
        ++generation;
        pending = std::move(compile);
        std::atomic_store(&current, std::move(publication));
        changed.notify_one();
        return true;
    }
    // Selection changes cancel obsolete work but may retain successful exact
    // pipeline contracts. Device/settings invalidation still forgets everything.
    void Invalidate(bool forgetCompleted = true) {
        std::lock_guard<std::mutex> lock(mutex);
        if (forgetCompleted) {
            std::atomic_store(&completed, std::shared_ptr<const ReadyKeys>{});
            // Release on the worker before its next job, or at Stop().
            // Never wake a competing waiter just before a retry Submit.
            resetDevice = true;
        }
        ++generation;
        std::atomic_store(&current, std::shared_ptr<Publication>{});
        pending = {};
    }
    // Called by the renderer's existing background retirement, never a UI
    // command handler. The cache and module remain alive until this returns.
    void Stop() {
        {
            std::lock_guard<std::mutex> lock(mutex);
            stopping = true;
            std::atomic_store(&completed, std::shared_ptr<const ReadyKeys>{});
            pending = {};
            ++generation;
            std::atomic_store(&current, std::shared_ptr<Publication>{});
        }
        changed.notify_all();
        if (worker.joinable()) worker.join();
    }
private:
    mutable std::mutex mutex;
    std::condition_variable changed;
    std::thread worker;
    Job pending;
    struct Publication {
        std::string key;
        std::atomic<Status> status{Status::Pending};
        explicit Publication(const std::string& identity) : key(identity) {}
    };
    // Immutable hash buckets retain successful identities for this device's
    // lifetime. The shard count is a copy-cost optimization, never an entry
    // limit. Hashes only route lookups; equality always compares the full key.
    struct ReadyKeys {
        using Bucket = std::unordered_set<std::string>;
        std::array<std::shared_ptr<const Bucket>, 64> shards{};
        bool Contains(const std::string& key) const {
            const auto& bucket = shards[std::hash<std::string>{}(key) % shards.size()];
            return bucket && bucket->find(key) != bucket->end();
        }
        void Add(const std::string& key) {
            auto& bucket = shards[std::hash<std::string>{}(key) % shards.size()];
            auto next = bucket ? std::make_shared<Bucket>(*bucket) : std::make_shared<Bucket>();
            next->insert(key);
            bucket = std::move(next);
        }
    };
    std::shared_ptr<const ReadyKeys> completed;
    std::shared_ptr<Publication> current;
    uint64_t generation = 0;
    bool stopping = false, resetDevice = false;
    void Run() {
        const HRESULT apartment = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        Compiler compiler;
        for (;;) {
            Job compile;
            uint64_t workGeneration;
            bool reset;
            std::shared_ptr<Publication> publication;
            {
                std::unique_lock<std::mutex> lock(mutex);
                changed.wait(lock, [this] { return stopping || bool(pending); });
                if (stopping) break;
                reset = resetDevice;
                resetDevice = false;
                compile.swap(pending);
                workGeneration = generation;
                publication = std::atomic_load(&current);
            }
            if (reset) compiler.Reset();
            if (!compile || !publication) continue;
            compiler.BeginJob();
            bool success = false;
            try { success = compile(compiler); } catch (...) {}
            if (!success) compiler.Reset();
            // Allocate and copy only on the worker, outside the publication
            // lock. A superseded job must not claim readiness after a reset.
            std::shared_ptr<const ReadyKeys> ready;
            if (success) {
                try {
                    const auto previous = std::atomic_load(&completed);
                    auto next = previous ? std::make_shared<ReadyKeys>(*previous) : std::make_shared<ReadyKeys>();
                    next->Add(publication->key);
                    ready = std::move(next);
                } catch (const std::bad_alloc&) {
                    // Still publish this success in current. A future selection
                    // may have to prepare again if we could not retain it.
                }
            }
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (!stopping && generation == workGeneration) {
                    if (ready) std::atomic_store(&completed, std::move(ready));
                    publication->status.store(success ? Status::Ready : Status::Failed,
                        std::memory_order_release);
                }
            }
        }
        compiler.Reset();
        if (SUCCEEDED(apartment)) CoUninitialize();
    }
};
