#pragma once
#include <Windows.h>
#include <libplacebo/renderer.h>
#include <cstdint>
#include <cmath>

// One optional ticket, belonging exclusively to the complete-packet renderer.
// No presentation, queue, frame-selection or clock authority. The extension
// can commit only at the regular mixer's matching first cache miss.
class MotionPeakPreparation {
public:
    struct Counters { uint64_t attempts=0,ready=0,used=0,discarded=0; };
    using Prepare=bool (*)(pl_renderer,const pl_frame*,const pl_frame*,const pl_render_params*,uint64_t);
    using Cancel=void (*)(pl_renderer);
    using Report=void (*)(pl_renderer,Counters*);
    Prepare prepare=nullptr;
    Cancel cancel=nullptr;
    Report report=nullptr;
    using Direct=int (*)(pl_renderer,const pl_frame*,const pl_frame*,const pl_render_params*,uint64_t);
    Direct directPrepare=nullptr,directFinish=nullptr;

    struct Context {
        uint64_t generation=0,output=0,processing=0,revision=0,viewport=0;
        bool Same(const Context& b) const {
            return generation==b.generation && output==b.output && processing==b.processing &&
                   revision==b.revision && viewport==b.viewport;
        }
    };
    struct Draw {
        uint64_t packet=0;
        int64_t started=0;
        double preparation=0,lead=0;
        bool issued=false,used=false;
    } draw;

    static bool Window(bool paced,bool linear,int64_t remaining) {
        // Never extend a deadline to make room for preparation.
        return paced && linear && remaining>=2000000;
    }
    static bool NewNeighbor(double offset,bool geometry,bool cue) {
        // At zero weight the mix cache will not be populated. Only the
        // actual mixer may decide whether to use an offered neighbor.
        return geometry && cue && offset>0 && offset<0.999;
    }
    // Bind once at renderer creation. An older API 388 runtime can still
    // use normal synchronous rendering without speculative preparation.
    bool BindRuntime() {
        const auto module=GetModuleHandleW(L"libplacebo-388.dll");
        if (!module) return false;
        prepare=reinterpret_cast<Prepare>(GetProcAddress(module,"pl_vp_mix_peak_prepare_v1"));
        cancel=reinterpret_cast<Cancel>(GetProcAddress(module,"pl_vp_mix_peak_cancel_v1"));
        report=reinterpret_cast<Report>(GetProcAddress(module,"pl_vp_mix_peak_stats_v1"));
        directPrepare=reinterpret_cast<Direct>(GetProcAddress(module,"pl_vp_peak_prepare_v1"));
        directFinish=reinterpret_cast<Direct>(GetProcAddress(module,"pl_vp_peak_finish_v1"));
        return Enabled();
    }
    bool Enabled() const { return prepare && cancel && report; }
    void CancelPending(pl_renderer rr) {
        if (ticket && rr) {
            if (direct) directFinish(rr,nullptr,nullptr,nullptr,0);
            else cancel(rr);
        }
        ticket=0;
    }
    void Retire(pl_renderer rr,uint64_t signature) {
        if (signature==ticket) CancelPending(rr);
    }
    void Reset(pl_renderer rr) {
        CancelPending(rr);
        valid=false;
        lastOffered=lastCommitted=0;
        draw={};
    }
    void Observe(const Context& ctx,const pl_frame& src,const pl_frame& dst,bool eligible) {
        valid=false;
        if (!eligible || dst.num_planes!=1 || !dst.planes[0].texture || dst.profile.data ||
            dst.icc || dst.acquire || dst.release || dst.repr.dovi || dst.lut ||
            dst.prev || dst.next || dst.enhancement_layer || dst.film_grain.type) return;
        // Value-only hypothesis, with no backbuffer, overlay or callback.
        context=ctx;
        layout=dst;
        layout.overlays=nullptr;layout.num_overlays=0;layout.user_data=nullptr;
        const auto& tex=dst.planes[0].texture->params;
        descriptor.params.w=tex.w;descriptor.params.h=tex.h;
        descriptor.params.format=tex.format;descriptor.params.renderable=true;
        layout.planes[0].texture=&descriptor;
        crop=src.crop;rotation=src.rotation;
        valid=true;
    }
    bool ReadyForDraw(const Context& ctx) const { return ticket && valid && context.Same(ctx); }
    bool Ready(const Context& ctx) const { return valid && context.Same(ctx) && !ticket; }
    pl_rect2df Crop() const { return crop; }
    void Begin(pl_renderer rr,const pl_frame& source,const pl_render_params& rendering,
               uint64_t sequence,uint64_t signature) {
        if (!signature || signature<=lastCommitted || signature==lastOffered || !pl_color_space_is_hdr(&source.color) ||
            source.acquire || source.release || source.user_data) return;
        lastOffered=signature;
        auto frame=source;
        frame.crop=crop;frame.rotation=rotation;
        draw.packet=sequence;
        direct=false;
        report(rr,&before);
        draw.issued=prepare(rr,&frame,&layout,&rendering,signature);
        if (draw.issued) ticket=signature;
    }
    // Without a composed layer the temporal renderer processes a source
    // into an RGB float surface first. Reuse the direct API only for this
    // inner pass. The real display-rate blend must still run afterward.
    void BeginDirect(pl_renderer rr,const pl_frame& source,pl_fmt format,
                     const pl_render_params& processing,uint64_t sequence,uint64_t signature) {
        if (!directPrepare || !directFinish || !signature || signature==lastOffered || !format ||
            !pl_color_space_is_hdr(&source.color) || source.acquire || source.release ||
            source.num_overlays || source.lut || source.icc || source.user_data ||
            source.profile.data || source.enhancement_layer || source.film_grain.type ||
            source.prev || source.next || source.field || pl_renderer_get_errors(rr).errors) return;
        auto input=source;
        input.crop=crop;input.rotation=rotation;
        auto dest=layout;
        surface=descriptor;
        surface.params.format=format;
        dest.planes[0]={};
        dest.planes[0].texture=&surface;
        dest.planes[0].components=4;
        for (int c=0;c<4;++c) dest.planes[0].component_mapping[c]=c;
        dest.repr=pl_color_repr_rgb;dest.repr.levels=PL_COLOR_LEVELS_FULL;
        dest.repr.alpha=PL_ALPHA_NONE;dest.field=PL_FIELD_NONE;dest.first_field=PL_FIELD_NONE;
        pl_frames_infer(rr,&input,&dest);
        lastOffered=signature;
        draw.packet=sequence;
        direct=true;
        draw.issued=directPrepare(rr,&input,&dest,&processing,signature)==1;
        if (draw.issued) ticket=signature;
        else {
            // The direct API predates speculative error rollback. Only enter
            // it with a clean renderer, and clear only errors from this call.
            const auto failed=pl_renderer_get_errors(rr);
            if (failed.errors) pl_renderer_reset_errors(rr,&failed);
        }
    }
    int FinishDirect(pl_renderer rr,const pl_frame& input,const pl_frame& output,
                     const pl_render_params& params,uint64_t signature) {
        if (!ticket || !direct) return 0;
        const int status=directFinish(rr,&input,&output,&params,signature);
        draw.used=status!=0;
        ticket=0;
        return status;
    }
    void Finished(pl_renderer rr) {
        if (!ticket) return;
        Counters after{};
        report(rr,&after);
        draw.used=after.used!=before.used;
        if (draw.used) lastCommitted=ticket;
        CancelPending(rr);
    }
private:
    Context context{};
    Counters before{};
    uint64_t ticket=0,lastOffered=0,lastCommitted=0;
    bool valid=false;
    pl_frame layout{};
    pl_tex_t descriptor{},surface{};
    bool direct=false;
    pl_rect2df crop{};
    pl_rotation rotation{};
};
