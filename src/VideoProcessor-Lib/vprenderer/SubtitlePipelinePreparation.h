#pragma once

#include <vprenderer/NlsPipelinePreparation.h>
#include <SubtitleCutPasteShader.h>

// Reuses the generation-aware worker and CPU-only frame snapshot. Subtitle
// hooks are private to this device; live nativePrepare callbacks never cross
// the thread boundary.
struct SubtitlePipelinePreparationRequest : NlsPipelinePreparation::Options {
    NlsPipelinePreparation::Frame source, target;
    bool warmPresentation = false;
    LUID adapter{};
    int featureLevel = 0;
    bool noCompute = false;
    bool temporal = false;
    float mixDuration = 1.0f;
    SubtitleGeneratedGrayStyle style;
    int spatialFill = 0;

    SubtitlePipelinePreparationRequest(const pl_frame& input,
        const pl_render_params& params, bool temporalComposition,
        const SubtitleGeneratedGrayStyle& generated, int fill, const pl_frame* output = nullptr)
        : Options(params), temporal(temporalComposition), style(generated), spatialFill(fill) {
        source.Copy(input);
        if (output) { target.Copy(*output); warmPresentation = true; }
    }
    SubtitlePipelinePreparationRequest(const SubtitlePipelinePreparationRequest&) = delete;
    SubtitlePipelinePreparationRequest& operator=(const SubtitlePipelinePreparationRequest&) = delete;

    bool CompilePresentation(pl_cache cache, const pl_frame& normalized, const pl_frame& output) const {
        NlsPipelinePreparation::Compiler compiler(false);
        const auto gpu = compiler.Acquire(cache, adapter, featureLevel, noCompute);
        return gpu && CompilePresentationOnDevice(gpu, normalized, output);
    }
    bool CompilePresentationOnDevice(pl_gpu gpu, const pl_frame& normalized, const pl_frame& output) const {
        auto finalParams = options->params;
        finalParams.deinterlace_params = nullptr;
        if (temporal) finalParams.deband_params = nullptr;
        NlsPipelinePreparation::Request final(normalized, output, finalParams, "");
        // Progressive Smooth Motion mixes complete RGB packets directly
        // into the output. Its captions are already in the packet pixels.
        const bool mixesCompletePackets = finalParams.frame_mixer != nullptr;
        final.processedSource = temporal && !mixesCompletePackets;
        final.subtitleOverlay = final.processedSource;
        final.mixDuration = mixDuration;
        // The final pass uses the same worker-owned GPU. Its fresh renderer
        // cannot carry hooks, disabled passes or temporal pixels across jobs.
        return final.CompileOnDevice(gpu);
    }

    bool Compile(pl_cache cache) {
        NlsPipelinePreparation::Compiler compiler(false);
        return Compile(cache, compiler);
    }
    bool Compile(pl_cache cache, NlsPipelinePreparation::Compiler& compiler) {
        const auto gpu = compiler.Acquire(cache, adapter, featureLevel, noCompute);
        if (!gpu) return false;
        struct Resources {
            pl_gpu gpu;
            SubtitlePreparationRenderer renderer;
            const pl_hook* hook = nullptr;
            pl_tex surface = nullptr, layer = nullptr;
            NlsPipelinePreparation::Frame& source;
            NlsPipelinePreparation::Frame& target;
            Resources(pl_gpu g, NlsPipelinePreparation::Frame& input, NlsPipelinePreparation::Frame& output)
                : gpu(g), source(input), target(output) {}
            ~Resources() {
                source.Destroy(gpu);
                target.Destroy(gpu);
                pl_tex_destroy(gpu, &surface);
                pl_tex_destroy(gpu, &layer);
                pl_mpv_user_shader_destroy(&hook);
                renderer.Reset();
            }
        } owned(gpu, source, target);
        owned.hook = CreateSubtitleCutPasteHook(gpu);
        if (!owned.renderer.Get(gpu) || !owned.hook || !source.Create(gpu)) return false;

        const int w = source.textures[0].w, h = source.textures[0].h;
        SubtitleCutPasteGeometry geometry{};
        geometry.valid = true;
        geometry.pictureTop = h / 4;
        geometry.pictureBottom = h * 3 / 4;
        geometry.source = { w / 4, h * 7 / 8, w * 3 / 4, h * 15 / 16 };
        geometry.destination = { w / 4, h * 5 / 8, w * 3 / 4, h * 11 / 16 };
        geometry.content = geometry.destination;
        geometry.pictureCapture = geometry.destination;
        geometry.generatedCleanup = geometry.source;
        // Bootstrap draws use a declared synthetic full-raster movie. This
        // compiles the production graph; it never infers live movie authority
        // from subtitle sampling planes or presents these dummy pixels.
        geometry.acceptedMovie = {0, 0, w, h};
        geometry.pictureTop=geometry.displayPictureTop=0;
        geometry.pictureBottom=geometry.displayPictureBottom=h;
        geometry.displayPictureLeft=0;geometry.displayPictureRight=w;
        geometry.placementLimits=geometry.acceptedMovie;
        geometry.layoutCoverage=geometry.generatedCleanup;
        geometry=CoverMeasuredSubtitleBacking(geometry);
        ConstrainSubtitleCleanupToBacking(geometry);
        geometry.donorExclusion = {
            (std::max)(0, geometry.generatedCleanup.left),
            (std::max)(0, geometry.generatedCleanup.top),
            (std::min)(w, geometry.generatedCleanup.right),
            (std::min)(h, geometry.generatedCleanup.bottom)};
        geometry.donorFromTop = false;
        geometry.glyphLines[0] = geometry.source;
        geometry.glyphScale = 1.0f;
        const auto processing = CaptureSubtitleSourceProcessingOptions(options->params);
        const auto* processingPtr = temporal ? &processing : nullptr;
        const bool fields = source.value.field != PL_FIELD_NONE;
        pl_frame neighbor = source.value;
        if (fields) source.value.prev = source.value.next = &neighbor;

        // Normalization, full composition, cleanup, and independent-alpha
        // layers are distinct graphs. Only generated gray (5) can enable
        // the Gaussian passes. Geometry and styling remain dynamic uniforms.
        for (int field = 0; field < (fields ? 2 : 1); ++field) {
            if (field) source.value.field = pl_field_other(source.value.field);
            pl_deinterlace_params deinterlace = options->params.deinterlace_params ?
                *options->params.deinterlace_params : pl_deinterlace_params{};
            for (int algorithm = 0; algorithm < (fields ? 2 : 1); ++algorithm) {
                if (algorithm) deinterlace.algo = PL_DEINTERLACE_BOB; // Missing-neighbor fallback.
                const auto* deinterlacePtr = fields ? &deinterlace : nullptr;
                pl_frame composed{};
                if (!RenderSubtitleFullRaster(owned.renderer, gpu, source.value, nullptr,
                    &owned.surface, composed, temporal, false, false, deinterlacePtr, processingPtr)) return false;
                for (int background : {3, 5}) for (bool blur : {false, true}) {
                    if (background != 5 && blur) continue;
                    auto generated = style;
                    generated.blurPixels = blur ? (std::max)(1.0f, style.blurPixels) : 0.0f;
                    for (auto phase : {SubtitleCompositionPhase::All, SubtitleCompositionPhase::CleanupOnly}) {
                        if (!BindSubtitleCutPasteHook(owned.hook, geometry, background,
                            source.value.color.transfer, generated, spatialFill, phase) ||
                            !RenderSubtitleFullRaster(owned.renderer, gpu, source.value, owned.hook,
                                &owned.surface, composed, temporal, background == 5, false,
                                deinterlacePtr, processingPtr)) return false;
                        pl_gpu_finish(gpu);
                    }
                    // Layer-only inputs strip both field parity and temporal
                    // neighbors. Repeating them for every algorithm adds no keys.
                    if (field || algorithm) continue;
                    auto glyphs = source.value;
                    glyphs.field = glyphs.first_field = PL_FIELD_NONE;
                    glyphs.prev = glyphs.next = nullptr;
                    if (!BindSubtitleCutPasteHook(owned.hook, geometry, background,
                        glyphs.color.transfer, generated, spatialFill, SubtitleCompositionPhase::LayerOnly) ||
                        !ComposeSubtitleLayerBeforeCrop(owned.renderer, gpu, glyphs, owned.hook,
                            &owned.layer, composed, nullptr, processingPtr)) return false;
                    pl_gpu_finish(gpu);
                }
            }
        }
        if (warmPresentation) {
            if (!target.Create(gpu)) return false;
            pl_frame normalized{};
            auto input = source.value;
            input.field = input.first_field = PL_FIELD_NONE;
            input.prev = input.next = nullptr;
            if (!RenderSubtitleFullRaster(owned.renderer, gpu, input, nullptr,
                &owned.surface, normalized, temporal, false, false, nullptr, processingPtr)) return false;
            if (!CompilePresentationOnDevice(gpu, normalized, target.value)) return false;
        }
        return !pl_gpu_is_failed(gpu);
    }
};
