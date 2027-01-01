#pragma once
#include <libplacebo/renderer.h>
#include <libplacebo/cache.h>
#include <libplacebo/dispatch.h>
#include <cstdio>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <type_traits>

// Synthetic geometry only. No detector state, capture surface, swapchain,
// live renderer, temporal history, or queued source enters this helper.
namespace VpGeometryWarmup {
struct Shape { const char* name; pl_rect2df source, target; };
struct Plan { Shape shapes[6]{}; unsigned count=0; };
inline Plan Build(int w,int h,int ow,int oh,double aspect)
{
    Plan plan{};
    if (w<64 || h<64 || ow<64 || oh<64 || w>8192 || h>8192 || ow>8192 || oh>8192 ||
        (w&1) || (h&1) || !(aspect>=0.5 && aspect<=5.0)) return plan;
    const float sw=float(w), sh=float(h), dw=float(ow), dh=float(oh);
    const float tw=(std::min)(dw,float(dh*aspect));
    const float th=(std::min)(dh,float(dw/aspect));
    auto centered=[](float width,float height,float x,float y) {
        return pl_rect2df{(width-x)/2,(height-y)/2,(width+x)/2,(height+y)/2};
    };
    const pl_rect2df source{0,0,sw,sh}, output{0,0,dw,dh};
    const float fit=(std::min)(tw/sw,th/sh);
    plan.shapes[plan.count++]={"fit",source,centered(dw,dh,sw*fit,sh*fit)};
    // A cropped 1:1 pass is distinct from an uncropped 1:1 pass. Generate
    // even source coordinates like VP's planar upload and a centered target.
    const int x=(std::min)(w,int(std::round(tw))) & ~1;
    int y=(std::min)(h,int(std::round(th))) & ~1;
    if (y==h && x==w) y-=8;
    if (x<8 || y<16) return {};
    const int left=((w-x)/2+1)&~1, top=((h-y)/2+1)&~1;
    const auto target=centered(dw,dh,float(x),float(y));
    plan.shapes[plan.count++]={"cropped_1to1",
        {float(left),float(top),float(left+x),float(top+y)},target};
    if (y+8<=h) plan.shapes[plan.count++]={"vertical_down",
        centered(sw,sh,float(x),float(y+8)),target};
    plan.shapes[plan.count++]={"vertical_up",centered(sw,sh,float(x),float(y-8)),target};
    plan.shapes[plan.count++]={"raster",source,output};
    return plan;
}

struct Resources {
    pl_gpu gpu;
    pl_renderer rr=nullptr;
    pl_tex tex[4]{};
    ~Resources() {
        if(rr) pl_renderer_destroy(&rr);
        for(auto& t:tex) if(t) pl_tex_destroy(gpu,&t);
    }
};
using Clock=std::chrono::steady_clock;
inline double Ms(Clock::time_point start) {
    return std::chrono::duration<double,std::milli>(Clock::now()-start).count();
}
inline bool SupportsHdrTransitions(const pl_frame& src,const pl_frame& dst,const pl_render_params& params)
{
    return src.color.transfer==PL_COLOR_TRC_PQ && src.color.primaries==PL_COLOR_PRIM_BT_2020 &&
        params.peak_detect_params && !pl_color_transfer_is_hdr(dst.color.transfer) &&
        dst.color.hdr.max_luma>0.f;
}

// Black alone resets peak inference and a uniform dim frame can still
// hit the histogram floor. Supply a below-target scene peak, keeping
// scene_avg unset so the synthetic render still exercises peak detection.
inline void SetDimScene(pl_frame& src,const pl_frame& dst)
{
    auto& hdr=src.color.hdr;
    const auto target=dst.color.hdr.max_luma;
    const float peak=target>0.f ? (std::min)(10.f,target*.5f) : 10.f;
    hdr.min_luma=dst.color.hdr.min_luma;
    hdr.scene_avg=0;
    for(float& channel:hdr.scene_max)channel=peak;
    hdr.max_pq_y=pl_hdr_rescale(PL_HDR_NITS,PL_HDR_PQ,peak);
    hdr.avg_pq_y=pl_hdr_rescale(PL_HDR_NITS,PL_HDR_PQ,peak*.1f);
}

template<class Report>
bool Run(pl_gpu gpu,pl_log log,pl_cache cache,const Plan& plan,
    int w,int h,int ow,int oh,bool is420,const char* format,
    pl_frame src,pl_frame dst,pl_render_params params,Report report,
    const pl_filter_config* mixer=nullptr,double duration=0.,double aspect=0.,bool diagnostic=false,int variant=0,
    bool (*filmFi)(pl_gpu,pl_renderer,const pl_frame&,const pl_frame&,pl_render_params&)=nullptr,
    bool warmHdrTransitions=false)
{
    if(!gpu || !cache || !plan.count || !format || !params.dynamic_constants) return false;
    // A private FilmFI worker exercises the FP16 route only. Keep the
    // input encoding, calibration and output contract from initialization.
    // The mastering volume can change without a new HDMI mode or crop.
    const auto initialHdr=src.color.hdr;
    const bool privateFilm=filmFi && variant!=0;
    if(privateFilm && variant!=1) {
        const bool container=variant==3;
        const bool low=variant==4;
        auto& hdr=src.color.hdr;
        hdr={};
        hdr.prim=*pl_raw_primaries_get(container ? PL_COLOR_PRIM_BT_2020 : PL_COLOR_PRIM_DISPLAY_P3);
        hdr.min_luma=low ? .05f : .005f;
        hdr.max_luma=low ? 250.f : 4000.f;
        hdr.max_cll=low ? 250.f : 1000.f;
        hdr.max_fall=low ? 100.f : 400.f;
    }
    Resources resources{gpu};
    resources.rr=pl_renderer_create(log,gpu);
    if(!resources.rr) return false;
    const auto start=Clock::now();
    src.num_planes=2; dst.num_planes=1;
    for(int i=0;i<3;++i) {
        struct pl_tex_params t{};
        t.w=i==2?ow:i==1?w/2:w; t.h=i==2?oh:i==1 && is420?h/2:h;
        t.format=pl_find_named_fmt(gpu,i==0?"r16":i==1?"rg16":format);
        if(!t.format || !(t.format->caps & PL_FMT_CAP_RENDERABLE) ||
            !(t.format->caps & PL_FMT_CAP_BLITTABLE) ||
            (i!=2 && !(t.format->caps & PL_FMT_CAP_SAMPLEABLE))) return false;
        t.sampleable=i!=2; t.renderable=true; t.blit_dst=true;
        t.blit_src=filmFi && i!=2;
        resources.tex[i]=pl_tex_create(gpu,&t);
        if(!resources.tex[i]) return false;
        const float neutral[]={0.5f,0.5f,0.5f,1};
        pl_tex_clear(gpu,resources.tex[i],neutral);
        auto& plane=i<2?src.planes[i]:dst.planes[0];
        plane.texture=resources.tex[i];
        plane.components=i==0?1:i==1?2:4;
        for(int j=0;j<plane.components;j++) plane.component_mapping[j]=j+(i==1?1:0);
    }
    const double allocationMs=Ms(start);
    params.info_callback=nullptr; params.info_priv=nullptr;
    params.hooks=nullptr; params.num_hooks=0;
    const auto drawProgram=[&](const Shape& shape,const char* name,bool fp16,double allocation=0.) {
        src.crop=shape.source; dst.crop=shape.target;
        const int before=pl_cache_objects(cache);
        const auto begin=Clock::now();
        const bool ok=fp16 ? filmFi(gpu,resources.rr,src,dst,params)
                           : pl_render_image(resources.rr,&src,&dst,&params);
        report(name,ok,Ms(begin),pl_cache_objects(cache)-before,allocation);
        return ok;
    };
    // Independent synthetic histories for the optional startup workers.
    // The ordinary geometry pass has already run on the startup device.
    for(unsigned i=variant>1 ? plan.count-1 : 0;!privateFilm && i<plan.count;++i) {
        const auto& shape=plan.shapes[i];
        if(!drawProgram(shape,shape.name,false,i ? 0. : allocationMs)) return false;
    }
    if (filmFi) {
        // FilmFI first maps into FP16 and dithers separately.
        if(!drawProgram(plan.shapes[0],"filmfi_fit",true))return false;
        if(plan.count>1 && !drawProgram(plan.shapes[1],"filmfi_cropped",true))return false;
        if(src.color.transfer==PL_COLOR_TRC_PQ && params.peak_detect_params) {
            const float black[4]={64.f/1024.f,0.f,0.f,1.f};
            pl_tex_clear(gpu,resources.tex[0],black);
            if(!drawProgram(plan.shapes[0],"filmfi_dark",true))return false;
            if(privateFilm || warmHdrTransitions) {
                SetDimScene(src,dst);
                const float dim[4]={.25f,0.f,0.f,1.f};
                pl_tex_clear(gpu,resources.tex[0],dim);
                if(!drawProgram(plan.shapes[0],"filmfi_dim_fit",true) ||
                    (plan.count>1 && !drawProgram(plan.shapes[1],"filmfi_dim_cropped",true)))return false;
            }
        }
    }
    // PQ can switch between untagged, container-mastered and P3-mastered
    // pictures without a mode change. The peak pass and final pass both
    // specialize for this. Exercise the two scaling paths on the actual
    // output route, with private frames and no input or display history.
    if (warmHdrTransitions && !variant && !mixer && plan.count>=2 &&
        SupportsHdrTransitions(src,dst,params)) {
        const auto exercise=[&](const pl_hdr_metadata& metadata,bool dim,
                const char* fit,const char* crop,const char* direct) {
            // Startup has already covered its own bright signal, plus the
            // FilmFI dim pair. Different mastering data may still select a
            // different graph even with an unchanged crop and container.
            const bool same=pl_hdr_metadata_equal(&metadata,&initialHdr);
            if (same && !dim) return true;
            src.color.hdr=metadata;
            if (dim) SetDimScene(src,dst);
            const float level[]={dim ? .18f : .65f,0.f,0.f,1.f};
            pl_tex_clear(gpu,resources.tex[0],level);
            if (filmFi && !same && (!drawProgram(plan.shapes[0],fit,true) ||
                !drawProgram(plan.shapes[1],crop,true))) return false;
            // Also cover a return to direct output. Fit and near-unity
            // exercise both fade paths. Bright adds planar scaler choices.
            const unsigned count=dim ? 2u : plan.count;
            for (unsigned i=0;i<count;++i)
                if (!drawProgram(plan.shapes[i],filmFi || i>1 ? direct : i ? crop : fit,false))
                    return false;
            return true;
        };
        pl_hdr_metadata untagged{},container{};
        container.prim=*pl_raw_primaries_get(PL_COLOR_PRIM_BT_2020);
        container.max_luma=4000.f;
        container.min_luma=.005f;
        container.max_cll=1000.f;
        container.max_fall=400.f;
        auto p3=container;
        p3.prim=*pl_raw_primaries_get(PL_COLOR_PRIM_DISPLAY_P3);
        if (!exercise(untagged,false,"hdr_untagged_fit","hdr_untagged_cropped","direct_untagged") ||
            !exercise(container,false,"hdr_2020_fit","hdr_2020_cropped","direct_2020") ||
            !exercise(p3,false,"hdr_p3_fit","hdr_p3_cropped","direct_p3") ||
            !exercise(p3,true,"fade_p3_fit","fade_p3_cropped","direct_dim_p3") ||
            !exercise(container,true,"fade_2020_fit","fade_2020_cropped","direct_dim_2020") ||
            !exercise(untagged,true,"fade_untagged_fit","fade_untagged_cropped","direct_dim_untagged"))
            return false;
    }
    if (filmFi) return true;
    if (mixer && duration>0 && aspect>0 && plan.count>=2) {
        // Use only the startup renderer and neutral surfaces. Unique signatures
        // prevent the mixer reusing a picture processed for a different crop.
        struct Pass {
            char desc[256]{};
            static void Record(void* data,const pl_render_info* info) {
                if (info && info->stage==PL_RENDER_STAGE_FRAME && info->pass && info->pass->shader &&
                    info->pass->shader->description)
                    std::snprintf(static_cast<Pass*>(data)->desc,256,"%s",info->pass->shader->description);
            }
        } pass;
        if (diagnostic) { params.info_callback=Pass::Record; params.info_priv=&pass; }
        const auto direct=params;
        params.frame_mixer=mixer;
        params.deband_params=nullptr;
        const float sw=float(w),sh=float(h),dw=float(ow),dh=float(oh);
        const float height=(std::min)(sh,float(sw/aspect));
        const float width=(std::min)(sw,float(sh*aspect));
        const float tw=(std::min)(dw,float(dh*aspect)),th=(std::min)(dh,float(dw/aspect));
        const Shape scope{"scope",{(sw-width)/2,(sh-height)/2,(sw+width)/2,(sh+height)/2},
            {(dw-tw)/2,(dh-th)/2,(dw+tw)/2,(dh+th)/2}};
        uint64_t signature=100;
        auto draw=[&](const Shape& shape,const char* name,bool pair) {
            src.crop=shape.source;
            dst.crop=shape.target;
            const pl_frame* frames[]={&src,&src};
            const uint64_t signatures[]={signature,signature+1};
            signature+=2;
            using Timestamp=std::remove_const_t<std::remove_pointer_t<decltype(pl_frame_mix{}.timestamps)>>;
            const Timestamp times[]={pair ? -.8f : 0.f,.2f};
            pl_frame_mix mix{};
            mix.num_frames=pair ? 2 : 1;
            mix.frames=frames;
            mix.signatures=signatures;
            mix.timestamps=times;
            mix.vsync_duration=float(duration);
            const int before=pl_cache_objects(cache);
            const auto begin=Clock::now();
            const bool ok=pl_render_image_mix(resources.rr,&mix,&dst,&params);
            report(name,ok,Ms(begin),pl_cache_objects(cache)-before,0.);
            if (diagnostic) {
                pl_hdr_metadata hdr{};
                pl_renderer_get_hdr_metadata(resources.rr,&hdr);
                char desc[420]{};
                std::snprintf(desc,sizeof(desc),"pass_%s peak=%.6f avg=%.6f stage=%s",name,hdr.max_pq_y,hdr.avg_pq_y,pass.desc);
                report(desc,ok,0.,0,0.);
            }
            return ok;
        };
        // Cross the peak-detection threshold on this private renderer.
        // Neutral mid-gray alone leaves the low-peak HDR path cold. A black
        // Y plane with neutral chroma models a fade without any input pixels.
        if (variant==3) {
            // Bright HDR with changing scale, including near-unity filters.
            for(unsigned i=0;i<plan.count;++i)
                if (!draw(plan.shapes[i],plan.shapes[i].name,false) ||
                    !draw(plan.shapes[i],plan.shapes[i].name,true)) return false;
            return true;
        }
        if (variant==4) {
            // Synthetic source-frame RGBA layer. Never borrow a real cue.
            pl_tex_params t{};
            t.format=pl_find_named_fmt(gpu,"rgba8");
            if (!t.format) return false;
            t.w=128; t.h=32; t.sampleable=true; t.blit_dst=true; t.renderable=true;
            resources.tex[3]=pl_tex_create(gpu,&t);
            if (!resources.tex[3]) return false;
            const float white[]={1.f,1.f,1.f,.75f};
            pl_tex_clear(gpu,resources.tex[3],white);
            pl_overlay_part part{};
            part.src={0,0,128,32}; part.dst={sw/2-64,sh/2-16,sw/2+64,sh/2+16};
            pl_overlay overlay{};
            overlay.tex=resources.tex[3]; overlay.mode=PL_OVERLAY_NORMAL;
            overlay.coords=PL_OVERLAY_COORDS_SRC_FRAME;
            overlay.repr=pl_color_repr_rgb; overlay.repr.levels=PL_COLOR_LEVELS_FULL;
            overlay.repr.alpha=PL_ALPHA_INDEPENDENT; overlay.color=src.color;
            overlay.parts=&part; overlay.num_parts=1;
            src.overlays=&overlay; src.num_overlays=1;
            return draw(scope,"overlay_single",false) && draw(scope,"overlay_pair",true) &&
                draw(plan.shapes[0],"overlay_fit",true);
        }
        const float black[]={64.f/1024,0,0,1};
        pl_tex_clear(gpu,resources.tex[0],black);
        const int before=pl_cache_objects(cache);
        const auto begin=Clock::now();
        const bool primed=pl_render_image(resources.rr,&src,&dst,&direct);
        report("fade_raster",primed,Ms(begin),pl_cache_objects(cache)-before,0.);
        if (!primed) return false;
        // Exercise the low-peak path without a gamut conversion, even when
        // HDMI mastering metadata differs from the configured output. Only
        // the synthetic frame is changed. The actual input remains untouched.
        if (dst.color.primaries!=PL_COLOR_PRIM_UNKNOWN) {
            src.color.primaries=dst.color.primaries;
            dst.color.hdr.prim=*pl_raw_primaries_get(dst.color.primaries);
        }
        src.color.hdr={};
        src.color.hdr.prim=dst.color.hdr.prim;
        src.color.hdr.min_luma=dst.color.hdr.min_luma;
        src.color.hdr.max_luma=1000.f;
        if (variant==2) {
            src.color.primaries=dst.color.primaries==PL_COLOR_PRIM_BT_2020 ?
                PL_COLOR_PRIM_DISPLAY_P3 : PL_COLOR_PRIM_BT_2020;
            src.color.hdr.prim=*pl_raw_primaries_get(src.color.primaries);
        }
        return draw(scope,"fade_single",false) && draw(scope,"fade_pair",true) &&
            draw(plan.shapes[0],"fit_single",false) && draw(plan.shapes[0],"fit_pair",true);
    }
    return true;
}
}
