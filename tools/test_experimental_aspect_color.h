#pragma once

// Change only the exterior chroma on the cut. Exercise the native sampler,
// active evidence adapter and transition model on the first affected source.
enum class ColorLayout { SideFields, Scope, NoisyBars, NearNeutral, LeftOnly, ThinPillars, Striped, Solid };
static bool TestColoredSides(int u, int v, ColorLayout layout = ColorLayout::SideFields)
{
    constexpr int width = 896, height = 504, left = 224, right = 672;
    const bool scope = layout == ColorLayout::Scope;
    const bool noisyBars = layout == ColorLayout::NoisyBars;
    const bool oneSided = layout == ColorLayout::LeftOnly;
    const bool solid = layout == ColorLayout::Solid;
    const bool colorBands = layout == ColorLayout::Striped;
    const int outerBar = layout == ColorLayout::ThinPillars ? 16 : 0;
    const int top = scope ? 60 : 0, bottom = height - top;
    std::vector<uint16_t> pixels(width * height * 3 / 2, 512 << 6);
    AnalysisLumaSource source;
    source.width = width;
    source.height = height;
    source.rowBytes = source.chromaRowBytes = width * 2;
    source.data = reinterpret_cast<const uint8_t*>(pixels.data());
    source.dataBytes = pixels.size() * sizeof(uint16_t);
    source.range = AnalysisLumaRange::Limited;
    source.colorspace = ColorSpace::REC_709;
    ActivePictureTransitionModel model;
    for (unsigned frame = 1; frame <= 25; ++frame) {
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                const bool side = x < left || x >= right;
                const bool rowBar = y < top || y >= bottom;
                pixels[y * width + x] = (solid && frame == 25 ? 76 : rowBar ? 64 : side ? (scope && frame < 25 ? 136 : 76) :
                    420 + (x / 16 % 2) * 180) << 6;
                if ((y | x) & 1) continue;
                int cb = 512, cr = 512;
                if ((side || solid) && !rowBar && frame == 25 && (!oneSided || x < left) &&
                    x >= outerBar && x < width - outerBar) {
                    const bool reverse = (noisyBars && (x / 2 + y / 2) % 7 < 3) ||
                        (colorBands && ((y / 64) & 1));
                    const int sign = reverse ? -1 : 1;
                    cb += sign * u;
                    cr += sign * v;
                }
                const int index = width * height + y / 2 * width + x;
                pixels[index] = static_cast<uint16_t>(cb << 6);
                pixels[index + 1] = static_cast<uint16_t>(cr << 6);
            }
        }
        auto m = Measure(width, height, 64, [&](int x, int y, Pixel& p) {
            AnalysisLumaSample sample;
            if (!source.Sample(x, y, sample)) return false;
            p = {sample.luma, sample.chromaU, sample.chromaV};
            return true;
        }, [] { return true; });
        auto e = EvidenceFromMeasurement(source, m);
        if (!e.available) e = CurrentFallback(source, m);
        const auto d = model.Observe(MakeActivePictureObservation(e, frame, 59.94));
        if (frame < 24) continue;
        if (oneSided && frame == 25)
            return d.clearTransition && d.withdrewColoredMatte && !d.publish && !d.stable;
        const bool narrow = frame < 25 || noisyBars || layout == ColorLayout::NearNeutral;
        const auto& b = d.publish ? d.bounds : d.stableBounds;
        if (!d.stable || b.left != (narrow ? left : outerBar) ||
            b.right != (narrow ? right : width - outerBar) || b.top != top || b.bottom != bottom) {
            std::printf("frame=%u measured=%d,%d-%d,%d stable=%d,%d-%d,%d reason=%s\n",
                frame,e.trustedBounds.left,e.trustedBounds.top,e.trustedBounds.right,
                e.trustedBounds.bottom,b.left,b.top,b.right,b.bottom,e.reason.c_str());
            return false;
        }
        if (frame == 25 && !narrow && !scope && !outerBar) {
            // Exercise the same movie source, configured fill and destination
            // functions used to assemble the renderer's submission.
            using namespace AlphaSourceCrop;
            PresentationRecoveryInput recovery;
            auto& crop = recovery.crop;
            crop.automaticCropEnabled = crop.sharedGeometryAvailable = true;
            crop.geometry = b;
            crop.classification = d.authoritativeClassification;
            crop.frameSourceGeneration = crop.geometrySourceGeneration = 1;
            crop.frameSourceSequence = frame;
            crop.framePresentationEpoch = recovery.presentationEpoch = 1;
            crop.rasterWidth = width; crop.rasterHeight = height;
            const auto movie = ResolveMoviePresentation(recovery, {});
            if (!movie.sourceBounds.SameRectangleAndAxes(b)) return false;
            for (const double limit : {2.32, 1.75}) {
                FinalAspectLimitFillInput fill;
                fill.configuredScreenActive = true;
                fill.configured.screenAspect = 2.0;
                fill.configured.cropNarrowerContentToFillScreen = true;
                fill.configured.narrowerLimitConfigured = true;
                fill.configured.narrowerAspectLimit = limit;
                fill.crop = crop; fill.presentation = movie; fill.evidence = recovery;
                const auto applied = EvaluateFinalAspectLimitFill(fill);
                const bool expectFill = limit < 1.78;
                const auto& source = applied.applied ? applied.sourceBounds : movie.sourceBounds;
                if (applied.applied != expectFill || source.left != 0 || source.right != width ||
                    source.top != (expectFill ? 28 : 0) || source.bottom != (expectFill ? 476 : height))
                    return false;
                constexpr auto center = VerticalPictureAlignment::CENTER;
                const auto screen = AnamorphicPresentation::FitScreen(true, 2.0, 1.0,
                    {0,0,1920,1080}, center, 0);
                const auto fit = AnamorphicPresentation::FitPicture(
                    double(source.right-source.left)/(source.bottom-source.top),1.0,screen,center);
                const double inset = expectFill ? 0.0 : (1920.0 - 960.0 * width / height) / 2;
                if (!fit.valid || std::abs(fit.picture.left-inset) > 0.01 ||
                    std::abs(fit.picture.right-(1920-inset)) > 0.01 ||
                    std::abs(fit.picture.top-60) > 0.01 || std::abs(fit.picture.bottom-1020) > 0.01)
                    return false;
            }
        }
    }
    return true;
}

static bool TestNativeColorFormats()
{
    constexpr int width = 960, height = 540, left = 240, right = 720;
    for (auto format : {AnalysisLumaFormat::NativeYuv422, AnalysisLumaFormat::P010,
            AnalysisLumaFormat::P210, AnalysisLumaFormat::DecodedDolbyVision422,
            AnalysisLumaFormat::NativeRgb, AnalysisLumaFormat::SdrTunnelRgb}) {
        const bool packed = format == AnalysisLumaFormat::NativeYuv422;
        const bool rgb = format == AnalysisLumaFormat::NativeRgb || format == AnalysisLumaFormat::SdrTunnelRgb;
        for (bool tinted : {false, true}) {
            std::vector<uint16_t> words(width * height * 2);
            auto bytes = reinterpret_cast<uint8_t*>(words.data());
            AnalysisLumaSource s;
            s.data = bytes; s.dataBytes = words.size() * sizeof(uint16_t);
            s.width = width; s.height = height; s.format = format;
            s.rowBytes = width * (rgb ? 4 : 2); s.chromaRowBytes = width * 2;
            s.range = format == AnalysisLumaFormat::NativeRgb ? AnalysisLumaRange::Full : AnalysisLumaRange::Limited;
            s.colorspace = rgb || packed ? ColorSpace::REC_709 : ColorSpace::BT_2020;
            s.encoding = rgb ? VideoFrameEncoding::BGRA_8BIT : packed ? VideoFrameEncoding::UYVY : VideoFrameEncoding::P010;
            s.rgbBitAlignment = 2;
            for (int y = 0; y < height; ++y) {
                for (int x = 0; x < width; ++x) {
                    const bool side = x < left || x >= right;
                    const uint8_t level = side ? (s.range == AnalysisLumaRange::Full ? 3 : 19) :
                        static_cast<uint8_t>(128 + 30 * ((x / 16) & 1));
                    if (rgb) {
                        auto p = bytes + y * s.rowBytes + x * 4;
                        p[0] = level + (tinted && side ? 12 : 0);
                        p[1] = p[2] = level;
                    } else if (packed) {
                        auto p = bytes + y * s.rowBytes + x * 2;
                        p[0] = 128 + (tinted && side && !(x & 1) ? 6 : 0);
                        p[1] = level;
                    } else {
                        words[y * width + x] = static_cast<uint16_t>(level << 8);
                        const int row = format == AnalysisLumaFormat::P010 ? y / 2 : y;
                        words[(height + row) * width + x] = static_cast<uint16_t>(
                            (512 + (tinted && side && !(x & 1) ? 24 : 0)) << 6);
                    }
                }
            }
            const auto m = Measure(width, height, s.range == AnalysisLumaRange::Limited ? 64 : 0,
                [&](int x, int y, Pixel& pixel) {
                    AnalysisLumaSample native;
                    if (!s.Sample(x, y, native)) return false;
                    pixel = {native.luma, native.chromaU, native.chromaV};
                    return true;
                }, [] { return true; });
            auto e = EvidenceFromMeasurement(s, m);
            if (!e.available) e = CurrentFallback(s, m);
            const auto& b = e.trustedBounds;
            const auto expected = tinted ? ActivePictureClassification::FULL_RASTER_TRUSTED :
                ActivePictureClassification::BAR_CROP_TRUSTED;
            if (!e.available || e.classification != expected || b.left != (tinted ? 0 : left) ||
                b.right != (tinted ? width : right) || b.top != 0 || b.bottom != height) {
                std::printf("format=%d tinted=%d measured=%d,%d-%d,%d reason=%s\n",
                    int(format), tinted, b.left, b.top, b.right, b.bottom, e.reason.c_str());
                return false;
            }
        }
    }
    return true;
}
