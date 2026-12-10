#pragma once
#include <libplacebo/renderer.h>
#include <libplacebo/cache.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>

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
    pl_tex tex[3]{};
    ~Resources() {
        if(rr) pl_renderer_destroy(&rr);
        for(auto& t:tex) if(t) pl_tex_destroy(gpu,&t);
    }
};
using Clock=std::chrono::steady_clock;
inline double Ms(Clock::time_point start) {
    return std::chrono::duration<double,std::milli>(Clock::now()-start).count();
}
template<class Report>
bool Run(pl_gpu gpu,pl_log log,pl_cache cache,const Plan& plan,
    int w,int h,int ow,int oh,bool is420,const char* format,
    pl_frame src,pl_frame dst,pl_render_params params,Report report)
{
    if(!gpu || !cache || !plan.count || !format || !params.dynamic_constants) return false;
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
    for(unsigned i=0;i<plan.count;++i) {
        const auto& shape=plan.shapes[i];
        src.crop=shape.source; dst.crop=shape.target;
        const int before=pl_cache_objects(cache);
        const auto begin=Clock::now();
        const bool ok=pl_render_image(resources.rr,&src,&dst,&params);
        report(shape.name,ok,Ms(begin),pl_cache_objects(cache)-before,i?0.0:allocationMs);
        if(!ok) return false;
    }
    return true;
}
}
