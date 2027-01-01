#define NOMINMAX
#include <windows.h>
#include <libplacebo/d3d11.h>
#include <libplacebo/renderer.h>
#include <libplacebo/cache.h>
#include <libplacebo/dispatch.h>
#include <vprenderer/VpGeometryWarmup.h>
#include <vprenderer/VpShaderCache.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <fstream>
#include <iterator>
#define CHECK(x) do { if(!(x)){fprintf(stderr,"failed line %d %s\n",__LINE__,#x);return 1;} }while(0)
template<class T> const T* exported(const char* name){
    auto p=GetProcAddress(GetModuleHandleW(L"libplacebo-388.dll"),name);
    if(!p){fprintf(stderr,"missing %s\n",name);exit(2);}
    return reinterpret_cast<const T*>(p);
}
static int compiled,hits,passes;
static double compMs;
static unsigned long long sig;
static void logfn(void*,pl_log_level level,const char* msg){
    if(strstr(msg,"Using cached DXBC"))++hits;
    if(strstr(msg,"translating ")){
        double ms=0; if(sscanf_s(msg,"Spent %lf ms",&ms)==1)compMs+=ms;
        if(strstr(msg,"GLSL to SPIR-V"))++compiled;
    }
    if(level<=PL_LOG_WARN)fprintf(stderr,"%s\n",msg);
}
static void passfn(void*,const struct pl_render_info* info){
    ++passes;sig=(sig*1099511628211ULL)^info->pass->signature;
}
int main(int argc,char** argv){
    CHECK(argc==2 || (argc==3 && !strcmp(argv[2],"warm")));
    using VpGeometryWarmup::Build;
    CHECK(!Build(0,2160,3840,2160,2.35).count);
    CHECK(!Build(3840,2160,0,2160,2.35).count);
    CHECK(!Build(3840,2160,3840,2160,0).count);
    for(double aspect:{1.33,16.0/9.0,2.35,2.39,2.40}) for(int width:{1280,1920,3840}){
        int height=width*9/16;
        auto plan=Build(width,height,3840,2160,aspect); CHECK(plan.count>=4 && plan.count<=6);
        for(unsigned j=0;j<plan.count;j++){
            auto r=plan.shapes[j].source; auto o=plan.shapes[j].target;
            CHECK(r.x0>=0 && r.x1<=width && r.y0>=0 && r.y1<=height && r.x1>r.x0 && r.y1>r.y0);
            CHECK(o.x0>=0 && o.y0>=0 && o.x1<=3840 && o.y1<=2160 && o.x1>o.x0 && o.y1>o.y0);
        }
    }
    auto exact=Build(3840,2160,3840,2160,2.35).shapes[1];
    CHECK(exact.source.y0==264 && exact.source.y1==1898 && exact.target.y0==263 && exact.target.y1==1897);
    struct pl_log_params lp{};lp.log_cb=logfn;lp.log_level=PL_LOG_DEBUG;
    pl_log log=pl_log_create(PL_API_VER,&lp);
    struct pl_d3d11_params params{};pl_d3d11 dev=pl_d3d11_create(log,&params);CHECK(dev);
    pl_gpu gpu=dev->gpu;
    struct pl_cache_params cp{};VpShaderCache::Configure(cp);
    pl_cache cache=pl_cache_create(&cp);CHECK(cache);
    if(strcmp(argv[1],"-")){
        std::ifstream file(argv[1],std::ios::binary);CHECK(file);
        std::vector<uint8_t> data((std::istreambuf_iterator<char>(file)),{});
        CHECK(pl_cache_load(cache,data.data(),data.size())>0);
    }
    pl_gpu_set_cache(gpu,cache);
    printf("lib=%s cache=%d\n",pl_version(),pl_cache_objects(cache));
    struct pl_frame src{},dst{};src.num_planes=2;dst.num_planes=1;
    pl_tex textures[3]={};
    for(int i=0;i<3;++i){
        struct pl_tex_params t{};t.w=i==1?1920:3840;t.h=2160;
        t.format=pl_find_named_fmt(gpu,i==0?"r16":i==1?"rg16":"rgb10a2");CHECK(t.format);
        t.host_readable=i==2;t.sampleable=i!=2;t.renderable=true;t.blit_dst=true;
        std::vector<uint16_t> pixels;
        if(i!=2){
            pixels.resize(3840*2160);
            for(int y=0;y<2160;y++)for(int x=0;x<3840;x++)
                pixels[y*3840+x]=uint16_t((i?512+((x%2)?32:-32):64+((x/4+y/4)%876))<<6);
            t.initial_data=pixels.data();
        }
        textures[i]=pl_tex_create(gpu,&t);CHECK(textures[i]);

        auto& plane=i<2?src.planes[i]:dst.planes[0];plane.texture=textures[i];
        plane.components=i==0?1:i==1?2:4;
        for(int j=0;j<plane.components;j++)plane.component_mapping[j]=j+(i==1?1:0);
    }
    src.repr.alpha=PL_ALPHA_NONE;src.repr.sys=PL_COLOR_SYSTEM_BT_709;src.repr.levels=PL_COLOR_LEVELS_LIMITED;
    src.repr.bits.sample_depth=16;src.repr.bits.color_depth=10;src.repr.bits.bit_shift=6;
    src.color.primaries=PL_COLOR_PRIM_BT_709;src.color.transfer=PL_COLOR_TRC_GAMMA24;
    src.color.hdr.min_luma=.203f;src.color.hdr.max_luma=203;
    dst.repr.sys=PL_COLOR_SYSTEM_RGB;dst.repr.levels=PL_COLOR_LEVELS_FULL;
    dst.repr.bits.sample_depth=dst.repr.bits.color_depth=10;
    dst.color=src.color;dst.color.primaries=PL_COLOR_PRIM_BT_2020;
    auto rp=*exported<struct pl_render_params>("pl_render_fast_params");
    rp.upscaler=exported<struct pl_filter_config>("pl_filter_ewa_lanczos");
    rp.downscaler=exported<struct pl_filter_config>("pl_filter_mitchell");
    rp.plane_upscaler=exported<struct pl_filter_config>("pl_filter_lanczos");
    auto map=*exported<struct pl_color_map_params>("pl_color_map_default_params");
    map.tone_mapping_function=exported<struct pl_tone_map_function>("pl_tone_map_spline");
    map.gamut_mapping=exported<struct pl_gamut_map_function>("pl_gamut_map_perceptual");
    map.contrast_recovery=.1f;rp.color_map_params=&map;
    auto dither=*exported<struct pl_dither_params>("pl_dither_default_params");
    dither.method=PL_DITHER_ORDERED_FIXED;rp.dither_params=&dither;
    rp.deband_params=exported<struct pl_deband_params>("pl_deband_default_params");
    rp.peak_detect_params=exported<struct pl_peak_detect_params>("pl_peak_detect_high_quality_params");
    rp.dynamic_constants=true;rp.info_callback=passfn;
    struct Case {const char* name;pl_rect2df in,out;};
    const Case full={"full",{0,0,3840,2160},{467.52f,262.98f,3372.48f,1897.02f}};
    const Case scope={"scope",{0,264,3840,1898},{0,263,3840,1897}};
    const Case pillar={"pillar",{298,0,3552,2160},{689.17f,262.98f,3150.83f,1897.02f}};
    const Case inset={"inset",{624,108,3216,2054},{831.76f,262.98f,3008.24f,1897.02f}};
    const Case zoom={"zoom",{0,280,3840,1880},{0,263,3840,1897}};
    const Case crop={"crop",{0,260,3840,1902},{0,263,3840,1897}};
    const Case native={"native",{0,0,3840,2160},{0,0,3840,2160}};
    const Case cases[]={full,full,pillar,full,inset,full,scope,scope,full,scope,crop,zoom,native,scope,full};
    std::vector<uint32_t> output(3840*2160);
    if(argc>2){
        auto plan=VpGeometryWarmup::Build(3840,2160,3840,2160,2.35);
        auto s=src,t=dst;s.planes[0]={};s.planes[1]={};t.planes[0]={};
        CHECK(VpGeometryWarmup::Run(gpu,log,cache,plan,3840,2160,3840,2160,false,"rgb10a2",s,t,rp,
            [](const char* name,bool ok,double ms,int added,double alloc){
                printf("warm %s ok=%d draw=%.3f added=%d compiles=%d compile_ms=%.3f hits=%d allocation_ms=%.3f\n",name,int(ok),ms,added,compiled,compMs,hits,alloc);
                compiled=hits=0;compMs=0;
            }));
    }
    puts("renderer case draw_ms drain_ms added compile_count compile_ms dxbc_hits passes signature");
    for(int round=0;round<2;round++){
        pl_renderer rr=pl_renderer_create(log,gpu);CHECK(rr);
        for(auto& c:cases){
            src.crop=c.in;dst.crop=c.out;
            compiled=hits=passes=0;compMs=0;sig=0;
            int before=pl_cache_objects(cache);
            using clock=std::chrono::steady_clock;
            const float black[]={0,0,0,1};pl_tex_clear(gpu,textures[2],black);
            auto start=clock::now();
            CHECK(pl_render_image(rr,&src,&dst,&rp));
            auto end=clock::now();pl_gpu_finish(gpu);auto done=clock::now();
            printf("%d %s %.3f %.3f %d %d %.3f %d %d %llx\n",round,c.name,
              std::chrono::duration<double,std::milli>(end-start).count(),
              std::chrono::duration<double,std::milli>(done-end).count(),
              pl_cache_objects(cache)-before,compiled,compMs,hits,passes,sig);
            CHECK(argc==2 || compiled==0);
            struct pl_tex_transfer_params download{};download.tex=textures[2];download.ptr=output.data();
            CHECK(pl_tex_download(gpu,&download));
            uint64_t hash=14695981039346656037ull;
            for(auto pixel:output) hash=(hash^pixel)*1099511628211ull;
            printf("pixels %d %s %016llx\n",round,c.name,(unsigned long long)hash);
            Sleep(20);
        }
        pl_renderer_destroy(&rr);
    }
    for(auto& t:textures)pl_tex_destroy(gpu,&t);
    pl_d3d11_destroy(&dev);pl_cache_destroy(&cache);pl_log_destroy(&log);
}
