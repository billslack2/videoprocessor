// Offscreen API 388 regression. No swapchain, capture, CUDA or FilmFI provider.
// Compare the same sequence after the old and expanded startup preparations.
#define NOMINMAX
#include <afxwin.h>
#include <vprenderer/TemporalRenderer.h>
#include <vprenderer/VpGeometryWarmup.h>
#include <vprenderer/VpShaderCache.h>
#include <fstream>
#include <libplacebo/d3d11.h>
#include <libplacebo/options.h>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace VpGeometryWarmup;
constexpr int W=3840,H=2160;
void require(bool ok,const char* why) { if(!ok) throw std::runtime_error(why); }

struct Sample {
    int translations=0,hits=0;
    double compileMs=0;
    static void Log(void* data,pl_log_level level,const char* msg) {
        auto& s=*static_cast<Sample*>(data);
        if(level<=PL_LOG_ERR)std::fprintf(stderr,"%s\n",msg);
        if(std::strstr(msg,"Using cached DXBC"))++s.hits;
        if(std::strncmp(msg,"Spent ",6)==0 && std::strstr(msg," translating ")) {
            if(std::strstr(msg,"GLSL to SPIR-V"))++s.translations;
            s.compileMs+=std::strtod(msg+6,nullptr);
        }
    }
};

struct Fixture {
    Sample sample;
    VpShaderCache::StartupObjects backup;
    pl_log log=nullptr;
    pl_d3d11 device=nullptr;
    pl_cache cache=nullptr;
    pl_options opts=nullptr;
    pl_frame src{},dst{};
    Plan plan=Build(W,H,W,H,2.35);
    ~Fixture() {
        pl_options_free(&opts);
        pl_d3d11_destroy(&device);
        pl_cache_destroy(&cache);
        pl_log_destroy(&log);
    }
    void init() {
        pl_log_params lp{};
        lp.log_cb=Sample::Log;lp.log_priv=&sample;lp.log_level=PL_LOG_DEBUG;
        log=pl_log_create(PL_API_VER,&lp);
        pl_d3d11_params d{};
        device=pl_d3d11_create(log,&d);
        require(device && !device->software,"Hardware D3D11 required");
        pl_cache_params cp{};
        VpShaderCache::Configure(cp);
        cp.priv=this;
        cp.get=[](void* context,uint64_t key) {
            auto& f=*static_cast<Fixture*>(context);
            return f.backup.Lookup(key);
        };
        cache=pl_cache_create(&cp);
        pl_gpu_set_cache(device->gpu,cache);
        // Resolved options from the 4K P210, 79-nit, 10-bit scope trial.
        opts=pl_options_alloc(log);
        require(pl_options_load(opts,"upscaler=ewa_lanczossharp,downscaler=lanczos,"
            "plane_upscaler=ewa_lanczossharp,deband=yes,sigmoid=yes,peak_detect=yes,"
            "peak_percentile=99.99500274658203,vp_gamut_compression=yes,"
            "contrast_recovery=0.10000000149011612,dither=yes,dynamic_constants=yes"),"Options failed");
        src.repr.sys=PL_COLOR_SYSTEM_BT_2020_NC;src.repr.alpha=PL_ALPHA_NONE;
        src.repr.levels=PL_COLOR_LEVELS_LIMITED;
        src.repr.bits.sample_depth=16;src.repr.bits.color_depth=10;src.repr.bits.bit_shift=6;
        src.color.primaries=PL_COLOR_PRIM_BT_2020;src.color.transfer=PL_COLOR_TRC_PQ;
        dst.repr.sys=PL_COLOR_SYSTEM_RGB;dst.repr.levels=PL_COLOR_LEVELS_FULL;
        dst.repr.bits.sample_depth=dst.repr.bits.color_depth=10;
        dst.color.primaries=PL_COLOR_PRIM_BT_2020;dst.color.transfer=PL_COLOR_TRC_GAMMA24;
        dst.color.hdr.min_luma=.005f;dst.color.hdr.max_luma=79.f;
    }
    void seed(const wchar_t* path) {
        pl_cache_reset(cache);
        backup.Clear();
        // A cold cache generates a randomized blue-noise LUT (src/dither.c).
        // Seed the test process only, including the bundled MinGW DLL's CRT,
        // so each side generates the same dither without pre-seeding shaders.
        std::srand(1);
        if(auto crt=GetModuleHandleW(L"msvcrt.dll")) {
            using Seed=void(__cdecl*)(unsigned);
            if(auto seed=reinterpret_cast<Seed>(GetProcAddress(crt,"srand")))seed(1);
        }
        if(!path)return;
        std::ifstream input(path,std::ios::binary|std::ios::ate);
        require(input.is_open(),"Cannot read seed");
        const auto size=static_cast<size_t>(input.tellg());
        input.seekg(0,std::ios::beg);
        require(VpShaderCache::Load(cache,input,size)>0,"Invalid seed");
    }
    void warm(bool film,bool expanded) {
        const auto gpu=device->gpu;
        const int initial=pl_cache_objects(cache);
        sample={};
        const auto start=Clock::now();
        int extra=0;
        require(Run(gpu,log,cache,plan,W,H,W,H,false,"rgb10a2",src,dst,opts->params,
            [&](const char* name,bool,double,int,double) {
                if(!std::strncmp(name,"hdr_",4)||!std::strncmp(name,"fade_",5))++extra;
            },nullptr,0.,2.35,false,0,film?&TemporalRenderer::WarmFilmFi:nullptr,expanded),
            "Startup failed");
        pl_gpu_finish(gpu);
        std::printf("path=%s expanded=%d startup_ms=%.3f added=%d translations=%d compile_ms=%.3f\n",
            film?"filmfi":"direct",int(expanded),Ms(start),pl_cache_objects(cache)-initial,
            sample.translations,sample.compileMs);
        require(expanded ? extra>=8 : !extra,"Wrong startup coverage");
    }

    void verifyPreviousWorkers() {
        for(int v=1;v<=4;++v) {
            sample={};
            const int before=pl_cache_objects(cache);
            require(Run(device->gpu,log,cache,plan,W,H,W,H,false,"rgb10a2",src,dst,opts->params,
                [](const char*,bool,double,int,double){},nullptr,0.,2.35,false,v,
                &TemporalRenderer::WarmFilmFi),"Private startup variant failed");
            std::printf("  previous_worker=%d added=%d translations=%d hits=%d\n",
                v,pl_cache_objects(cache)-before,sample.translations,sample.hits);
            require(sample.hits && !sample.translations,"Missing prior worker program");
        }
        pl_gpu_finish(device->gpu);
    }

    // Hold every primary entry across actual pass creation. This forces the
    // same interval a concurrent user can expose between get and reinsert.
    void overlap(bool film,const std::array<uint64_t,5>& reference) {
        std::vector<pl_cache_obj> held;
        held.reserve(pl_cache_objects(cache));
        pl_cache_iterate(cache,[](void* ctx,pl_cache_obj obj){
            static_cast<std::vector<pl_cache_obj>*>(ctx)->push_back({obj.key});
        },&held);
        require(!held.empty(),"No objects after startup");
        pl_cache_obj one=held.front(),two=one;
        require(pl_cache_get(cache,&one) && !pl_cache_get(cache,&two),"Expected a transient native miss");
        pl_cache_set(cache,&one);
        backup.Include(cache);
        require(backup.Size()==held.size(),"Partial snapshot");
        for(auto& obj:held)require(pl_cache_get(cache,&obj),"Checkout failed");
        require(!pl_cache_objects(cache),"Primary cache should be empty");
        const auto pixels=replay(film,true);
        const auto recovered=backup.Reuses();
        for(auto& obj:held)pl_cache_set(cache,&obj);
        std::printf("  held=%zu recovered=%u\n",held.size(),recovered);
        require(recovered && pixels==reference,"Overlapping use failed");
    }

    // Keep one fresh processing renderer across the fade. Repeating the
    // warmup itself would miss the low-peak branch reached through history.
    std::array<uint64_t,5> replay(bool film,bool expanded,bool dropMetadata=false) {
        const auto gpu=device->gpu;
        Resources rr{gpu};
        rr.rr=pl_renderer_create(log,gpu);
        require(rr.rr!=nullptr,"Renderer creation failed");
        auto input=src,target=dst;
        input.num_planes=2;target.num_planes=1;
        for(int i=0;i<3;++i) {
            pl_tex_params t{};
            t.w=i==1?W/2:W;t.h=H;t.blit_dst=t.renderable=true;
            t.sampleable=i!=2;t.host_readable=i==2;
            t.format=pl_find_named_fmt(gpu,i==0?"r16":i==1?"rg16":film?"rgba16f":"rgb10a2");
            require(t.format!=nullptr,"Missing texture format");
            rr.tex[i]=pl_tex_create(gpu,&t);
            require(rr.tex[i]!=nullptr,"Allocation failed");
            const float gray[]={.5f,.5f,.5f,1};
            pl_tex_clear(gpu,rr.tex[i],gray);
            auto& plane=i==2?target.planes[0]:input.planes[i];
            plane.texture=rr.tex[i];plane.components=i==0?1:i==1?2:4;
            for(int j=0;j<plane.components;++j)plane.component_mapping[j]=j+(i==1);
        }
        pl_frame_set_chroma_location(&input,PL_CHROMA_LEFT);
        auto params=opts->params;
        if(film) {
            // ProcessSource maps to full-range float, deferring dithering.
            target.repr=pl_color_repr_rgb;target.repr.levels=PL_COLOR_LEVELS_FULL;
            target.repr.alpha=PL_ALPHA_NONE;params.dither_params=nullptr;
        }
        std::array<uint64_t,5> pixels{};
        std::vector<uint8_t> bytes(size_t(W)*H*rr.tex[2]->params.format->texel_size);
        const float levels[]={.55f,.55f,.45f,.0625f,.0625f};
        int translations=0,hits=0;
        bool gamutOnly=false;
        params.info_priv=&gamutOnly;
        params.info_callback=[](void* ctx,const pl_render_info* info) {
            if(!info || !info->pass || !info->pass->shader)return;
            const auto text=info->pass->shader->description;
            if(text && std::strstr(text,"gamut map") && !std::strstr(text,"tone map"))
                *static_cast<bool*>(ctx)=true;
        };
        for(int i=0;i<5;++i) {
            // The two incidents came from separate HDMI generations.
            if(i==2)pl_renderer_flush_cache(rr.rr);
            auto a=input,b=target;
            a.crop=i<2?pl_rect2df{28,380,3810,1990}:pl_rect2df{0,0,W,H};
            b.crop=i<2?pl_rect2df{.75f,263,3839.25f,1897}:pl_rect2df{467.5f,263,3372.5f,1897};
            auto& hdr=a.color.hdr;
            hdr.prim=*pl_raw_primaries_get(i?PL_COLOR_PRIM_DISPLAY_P3:PL_COLOR_PRIM_BT_2020);
            hdr.min_luma=i?.005f:.05f;hdr.max_luma=i?4000.f:250.f;
            hdr.max_cll=i?1003.f:250.f;hdr.max_fall=i?882.f:100.f;
            if(dropMetadata && !i)hdr={};
            const float level[]={levels[i],0,0,1};
            pl_tex_clear(gpu,rr.tex[0],level);
            const float black[]={0,0,0,1};
            pl_tex_clear(gpu,rr.tex[2],black);
            sample={};
            gamutOnly=false;
            const auto start=Clock::now();
            if(film)pl_frames_infer(rr.rr,&a,&b);
            require(pl_render_image(rr.rr,&a,&b,&params),"Render failed");
            const double draw=Ms(start);
            pl_gpu_finish(gpu);
            std::printf("  draw=%d draw_ms=%.3f through_drain_ms=%.3f translations=%d compile_ms=%.3f hits=%d gamut_only=%d\n",
                i,draw,Ms(start),sample.translations,sample.compileMs,sample.hits,int(gamutOnly));
            translations+=sample.translations;hits+=sample.hits;
            pl_tex_transfer_params read{};
            read.tex=rr.tex[2];read.ptr=bytes.data();
            require(pl_tex_download(gpu,&read),"Readback failed");
            uint64_t hash=14695981039346656037ULL;
            for(auto v:bytes)hash=(hash^v)*1099511628211ULL;
            pixels[i]=hash;
        }
        require(!expanded || (hits>0 && !translations),"Prepared playback recompiled or trace was silent");
        require(gamutOnly,"Fade never reached the gamut-only shader");
        require(pixels[2]!=pixels[4],"No picture change on fade");
        return pixels;
    }
};
}

int wmain(int argc,wchar_t** argv) {
    try {
        Fixture f;
        f.init();
        for(bool film:{true,false}) {
            f.seed(argc>1?argv[1]:nullptr);
            f.warm(film,false);
            const auto reference=f.replay(film,false);
            f.seed(argc>1?argv[1]:nullptr);
            f.warm(film,true);
            require(f.replay(film,true)==reference,"Startup changed output pixels");
            if(film)f.verifyPreviousWorkers();
            f.warm(film,true);
            require(!f.sample.translations,"Repeat startup recompiled");
            f.overlap(film,reference);
            if(argc==1) {
                // Begin with a tagged master and lose the tag at the
                // first crop. Start cold again, with no residual entries.
                f.seed(nullptr);
                auto& hdr=f.src.color.hdr;
                hdr.prim=*pl_raw_primaries_get(PL_COLOR_PRIM_DISPLAY_P3);
                hdr.max_luma=4000.f;hdr.min_luma=.005f;
                hdr.max_cll=1003.f;hdr.max_fall=882.f;
                std::puts("  tagged startup to untagged input");
                f.warm(film,true);
                hdr={};
                f.replay(film,true,true);
            }
        }
        if(argc==3) {
            // Optional local seed. Carry forward the entire supplied cache,
            // then add both sets of startup programs before saving once.
            f.seed(argv[1]);
            const int before=pl_cache_objects(f.cache);
            f.warm(true,true);
            f.warm(false,true);
            const int count=pl_cache_objects(f.cache);
            require(count>=before,"Cache capacity exceeded");
            require(CreateDirectoryW(argv[2],nullptr)!=0,"Choose a new output directory");
            const auto path=std::wstring(argv[2])+L"\\VideoProcessorShaderCache.bin";
            std::ofstream out(path,std::ios::binary);
            const auto bytes=VpShaderCache::Save(f.cache,out);
            out.close();
            require(bytes && out,"Seed write failed");
            f.seed(path.c_str());
            require(pl_cache_objects(f.cache)==count,"Seed reload lost objects");
            for(bool film:{true,false}) {
                f.warm(film,true);
                require(!f.sample.translations,"Saved seed recompiled");
            }
            std::printf("Prepared %d objects from %d, %zu bytes\n",count,before,bytes);
        }
        std::puts("PASS 4K P210 HDR transitions and identical output on both paths");
        return 0;
    } catch(const std::exception& e) {
        std::fprintf(stderr,"Shader smoke failed: %s\n",e.what());
        return 1;
    }
}
