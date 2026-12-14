#pragma once
#include <libplacebo/renderer.h>
#include <libplacebo/utils/upload.h>
#include <cstdint>

// Direct upload for native planar sources and the current converted frame
// when the asynchronous transfer is unavailable. The caller owns both textures.
inline bool UploadPlanarSource(pl_gpu gpu, int width, int height, int chromaHeight,
    const uint8_t* y, const uint8_t* uv, pl_tex* textures, pl_plane* result) {
    pl_plane_data planes[2]{};
    for (int i = 0; i < 2; ++i) {
        auto& p = planes[i];
        p.type = PL_FMT_UNORM;
        p.width = i ? (width + 1) / 2 : width;
        p.height = i ? chromaHeight : height;
        p.row_stride = size_t(width) * sizeof(uint16_t);
        p.component_size[0] = 16;
        p.component_map[0] = i ? PL_CHANNEL_CB : PL_CHANNEL_Y;
        p.pixel_stride = sizeof(uint16_t);
        p.pixels = i ? uv : y;
        if (i) {
            p.component_size[1] = 16;
            p.component_map[1] = PL_CHANNEL_CR;
            p.pixel_stride *= 2;
        }
        if (!pl_upload_plane(gpu, &result[i], &textures[i], &p)) return false;
    }
    return true;
}
