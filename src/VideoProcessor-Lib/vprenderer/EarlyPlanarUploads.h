#pragma once
#include <ActivePictureDecisionTimeline.h>
#include <libplacebo/renderer.h>
#include <libplacebo/utils/upload.h>
#include <cstdint>

// The render thread owns both pairs. They hold only source planes. Color, DV,
// crop and presentation state are resolved for the selected source at draw time.
class EarlyPlanarUploads {
public:
    struct Entry {
        ActivePictureFrameIdentity identity{};
        pl_tex textures[2]{};
        pl_plane planes[2]{};
        bool valid = false;
    };

    static bool Upload(pl_gpu gpu, int width, int height, int chromaHeight,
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

    const Entry* Find(const ActivePictureFrameIdentity& id) const {
        for (const auto& entry : entries)
            if (entry.valid && SameActivePictureFrameIdentity(entry.identity, id)) return &entry;
        return nullptr;
    }

    const Entry* Match(const ActivePictureFrameIdentity& id, int width, int height,
        int chromaHeight) const {
        const auto* e = Find(id);
        return e && e->textures[0]->params.w == width && e->textures[0]->params.h == height &&
            e->textures[1]->params.h == chromaHeight ? e : nullptr;
    }

    bool Prepare(pl_gpu gpu, const ActivePictureFrameIdentity& id, const Entry* protectedHead,
        int width, int height, int chromaHeight, const uint8_t* y, const uint8_t* uv) {
        auto& entry = protectedHead == &entries[0] ? entries[1] : entries[0];
        entry.valid = false;
        if (!Upload(gpu, width, height, chromaHeight, y, uv, entry.textures, entry.planes)) return false;
        entry.identity = id;
        entry.valid = true;
        return true;
    }

    void Clear(pl_gpu gpu) {
        for (auto& entry : entries) {
            entry.valid = false;
            for (auto& texture : entry.textures) pl_tex_destroy(gpu, &texture);
        }
    }
private:
    Entry entries[2]{};
};
