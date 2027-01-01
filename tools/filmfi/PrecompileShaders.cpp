// Generate API 388 cache objects with the production render paths. Offline only.
// Input is synthetic, and this process never opens VP configuration, a capture
// device, swapchain, CUDA provider or the user's persistent shader cache.
#define NOMINMAX
#include <afxwin.h>
#include <d3d11.h>
#include <dxgi.h>
#include <vprenderer/TemporalRenderer.h>
#include <vprenderer/VpGeometryWarmup.h>
#include <vprenderer/VpPrecompiledPrograms.h>
#include <vprenderer/VpSha256.h>
#include <vprenderer/SubtitlePipelinePreparation.h>
#include "ShaderProgramTracker.h"
#include <cstdio>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <string>

namespace {
constexpr int W=3840,H=2160;
using ShaderProgramTracker::Tracker;
void require(bool ok,const char* message) {
    if (!ok) throw std::runtime_error(message);
}

enum class Path { Film, Direct, Smooth, Fields };
struct Profile {
    bool tv=false,pq=true,full=false,p420=false;
    std::string name() const {
        return std::string(tv?"TV":"Movie")+(pq?".PQ":".SDR")+
            (full?".full":".limited")+(p420?".P010":".P210");
    }
};
const pl_filter_config* linear() {
    for (const pl_filter_preset* p=pl_frame_mixers;p->name;++p)
        if (!std::strcmp(p->name,"linear")) return p->filter;
    throw std::runtime_error("Missing Smooth Motion linear mixer");
}

struct Harness {
    VpShaderCache::StartupObjects snapshot;
    Tracker trace;
    pl_log log=nullptr;
    pl_d3d11 device=nullptr;
    pl_cache cache=nullptr;
    pl_options options=nullptr;
    LUID adapter{};
    pl_frame src{},dst{};
    Profile profile;
    bool verify=false,verifyBundle=false;
    int cases=0,misses=0,hits=0;
    ~Harness() {
        pl_options_free(&options);
        pl_d3d11_destroy(&device);
        pl_cache_destroy(&cache);
        pl_log_destroy(&log);
    }
    void init(bool warp,int level,const wchar_t* seed) {
        pl_log_params lp{};
        lp.log_cb=Tracker::log; lp.log_priv=&trace; lp.log_level=PL_LOG_DEBUG;
        log=pl_log_create(PL_API_VER,&lp);
        require(log,"pl_log_create");
        pl_d3d11_params dp{};
        dp.allow_software=dp.force_software=warp;
        dp.min_feature_level=dp.max_feature_level=level;
        device=pl_d3d11_create(log,&dp);
        require(device && device->software==warp,"Requested D3D11 adapter unavailable");
        CComPtr<IDXGIDevice> dxgi;
        CComPtr<IDXGIAdapter> gpu;
        DXGI_ADAPTER_DESC desc{};
        require(SUCCEEDED(device->device->QueryInterface(IID_PPV_ARGS(&dxgi))) &&
            SUCCEEDED(dxgi->GetAdapter(&gpu)) && SUCCEEDED(gpu->GetDesc(&desc)),"Adapter identity");
        adapter=desc.AdapterLuid;
        const auto actual=device->device->GetFeatureLevel();
        require(!level || level==actual,"Feature level mismatch");
        std::printf("GPU name=%ls feature_level=%x warp=%d api=%d\n",desc.Description,actual,int(warp),PL_API_VER);
        pl_cache_params cp{};
        VpShaderCache::Configure(cp);
        cp.priv=&trace; cp.get=Tracker::get; cp.set=Tracker::set;
        cache=pl_cache_create(&cp);
        require(cache,"pl_cache_create");
        if (std::wcscmp(seed,L"-")) {
            std::ifstream file(seed,std::ios::binary|std::ios::ate);
            require(file.is_open(),"Cannot read private seed");
            const auto length=static_cast<size_t>(file.tellg());
            file.seekg(0);
            require(VpShaderCache::Load(cache,file,length)>0,"Invalid private seed");
            pl_cache_iterate(cache,Tracker::seed,&trace);
            // A packaged-file verification must use VP's loader. Start with
            // an empty writable cache. A successful draw must request a
            // shipped key, not a previously inserted same-key program.
            if (verifyBundle) {
                require(length==VpProgramBundle::Bytes,"Bundle size mismatch");
                file.clear(); file.seekg(0);
                std::vector<uint8_t> bytes(length);
                require(file.read(reinterpret_cast<char*>(bytes.data()),length) &&
                    VpDigest::Sha256Hex(bytes.data(),length)==VpProgramBundle::Digest,"Bundle hash mismatch");
                pl_cache_reset(cache);
                trace.lookup=&snapshot;
                const auto start=VpGeometryWarmup::Clock::now();
                const auto result=VpProgramBundle::Install(cache,snapshot,VpDigest::Sha256Hex);
                std::printf("BUNDLE status=%s count=%zu load_ms=%.3f\n",result,snapshot.Size(),VpGeometryWarmup::Ms(start));
                require(!std::strcmp(result,"ready"),"Production bundle loader failed");
            }
        }
        require(!trace.failed && !trace.errors,"Initialization failure");
        pl_gpu_set_cache(device->gpu,cache);
        std::printf("INPUT objects=%d programs=%zu verify=%d\n",pl_cache_objects(cache),trace.original.size(),int(verify));
    }
    void select(Profile p) {
        profile=p;
        pl_options_free(&options);
        options=pl_options_alloc(log);
        // Resolved scope-screen profiles, no user hooks or custom LUTs.
        const char* settings=p.tv?
            "upscaler=ewa_lanczossharp,downscaler=catmull_rom,plane_upscaler=bicubic,"
            "deband=yes,peak_detect=yes,peak_percentile=99.99500274658203,vp_gamut_compression=yes,"
            "contrast_recovery=0.10000000149011612,dither=yes,dither_method=ordered,dynamic_constants=yes":
            "upscaler=ewa_lanczossharp,downscaler=lanczos,plane_upscaler=ewa_lanczossharp,"
            "deband=yes,sigmoid=yes,peak_detect=yes,peak_percentile=99.99500274658203,"
            "vp_gamut_compression=yes,contrast_recovery=0.10000000149011612,dither=yes,dynamic_constants=yes";
        require(options && pl_options_load(options,settings),"Profile settings");
        src={}; dst={};
        src.repr.sys=p.pq?PL_COLOR_SYSTEM_BT_2020_NC:PL_COLOR_SYSTEM_BT_709;
        src.repr.alpha=PL_ALPHA_NONE;
        src.repr.levels=p.full?PL_COLOR_LEVELS_FULL:PL_COLOR_LEVELS_LIMITED;
        src.repr.bits.sample_depth=16; src.repr.bits.color_depth=10; src.repr.bits.bit_shift=6;
        src.color.primaries=p.pq?PL_COLOR_PRIM_BT_2020:PL_COLOR_PRIM_BT_709;
        src.color.transfer=p.pq?PL_COLOR_TRC_PQ:PL_COLOR_TRC_GAMMA24;
        dst.repr.sys=PL_COLOR_SYSTEM_RGB; dst.repr.levels=PL_COLOR_LEVELS_FULL;
        dst.repr.bits.sample_depth=dst.repr.bits.color_depth=10;
        dst.color.primaries=PL_COLOR_PRIM_BT_2020; dst.color.transfer=PL_COLOR_TRC_GAMMA24;
        dst.color.hdr.min_luma=.005f; dst.color.hdr.max_luma=79.f;
    }
    void save() {
        // Keep the last completed case recoverable after interruption.
        std::ofstream file("programs.bin.tmp",std::ios::binary|std::ios::trunc);
        const size_t bytes=VpShaderCache::Save(cache,file);
        file.close();
        require(bytes && file && MoveFileExW(L"programs.bin.tmp",L"programs.bin",
            MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH),"Checkpoint failed");
    }
    template<class Run>
    void run(const std::string& suffix,Run action,bool core=false) {
        const auto label=profile.name()+"."+suffix;
        std::printf("BEGIN %s\n",label.c_str()); std::fflush(stdout);
        trace.reset();
        const auto start=VpGeometryWarmup::Clock::now();
        const int before=pl_cache_objects(cache);
        const bool ok=action();
        pl_gpu_finish(device->gpu);
        const double elapsed=VpGeometryWarmup::Ms(start);
        size_t absent=0;
        for (auto key:trace.used) {
            const bool seeded=trace.original.count(key)!=0;
            if (!seeded) ++absent;
            if (core || (verify && !seeded))
                std::printf("KEY case=%s key=%016llx seeded=%d\n",label.c_str(),key,int(seeded));
        }
        std::printf("CASE %s ok=%d elapsed_ms=%.3f programs=%zu hits=%d misses=%d "
            "missed_stages=%d logged_translations=%d absent_from_seed=%zu objects_added=%d\n",
            label.c_str(),int(ok),elapsed,trace.used.size(),trace.hits,trace.misses,
            trace.stages,trace.translated,absent,pl_cache_objects(cache)-before);
        std::fflush(stdout);
        require(ok && !trace.failed && !trace.errors && !trace.used.empty(),"Render or cache observation failed");
        require(!core || trace.used.size()>=16,"Missing required subtitle passes");
        if (verify) require(!absent && !trace.misses && !trace.translated,"Seed did not cover all DXBC programs");
        else if (!cases || trace.misses || pl_cache_objects(cache)!=before) save();
        ++cases; hits+=trace.hits; misses+=trace.misses;
    }
    void subtitles(Path path,bool core=false,const VpGeometryWarmup::Shape* shape=nullptr) {
        const auto name=path==Path::Film?"filmfi":path==Path::Direct?"direct":
            path==Path::Smooth?"smooth":"bwdif";
        run(std::string("subtitle.")+name+(shape ? std::string(".")+shape->name : ""),[&] {
            const auto gpu=device->gpu;
            VpGeometryWarmup::Resources resources{gpu};
            auto input=src,output=dst;
            input.num_planes=2; output.num_planes=1;
            input.crop={0,262,3840,1896}; output.crop={0,263,3840,1897};
            if (shape) { input.crop=shape->source; output.crop=shape->target; }
            for (int i=0;i<3;++i) {
                pl_tex_params t{};
                t.w=i==1?W/2:W; t.h=i==1 && profile.p420?H/2:H;
                t.blit_dst=true; t.renderable=i==2; t.sampleable=i!=2;
                t.format=pl_find_named_fmt(gpu,i==0?"r16":i==1?"rg16":"rgb10a2");
                if (!t.format || !(resources.tex[i]=pl_tex_create(gpu,&t))) return false;
                auto& plane=i==2?output.planes[0]:input.planes[i];
                plane.texture=resources.tex[i]; plane.components=i==0?1:i==1?2:4;
                for (int j=0;j<plane.components;++j) plane.component_mapping[j]=j+(i==1);
            }
            pl_frame_set_chroma_location(&input,PL_CHROMA_LEFT);
            auto params=options->params;
            params.frame_mixer=path==Path::Smooth?linear():nullptr;
            pl_deinterlace_params deinterlace{};
            deinterlace.algo=PL_DEINTERLACE_BWDIF;
            params.deinterlace_params=path==Path::Fields?&deinterlace:nullptr;
            if (path==Path::Fields) input.field=input.first_field=PL_FIELD_TOP;
            SubtitleGeneratedGrayStyle style{};
            style.color={0,0,0}; style.borderOpacity=.4f; style.borderWidth=1;
            style.opacity=.65f; style.maxLuminance=.25f; style.blurPixels=30;
            ParseSubtitleRgbHex("C9C9C9",style.textColor);
            SubtitlePipelinePreparationRequest request(input,params,path!=Path::Direct,style,3,&output);
            request.adapter=adapter; request.featureLevel=device->device->GetFeatureLevel();
            request.mixDuration=.4f;
            return request.Compile(cache);
        },core);
    }
    void warm(Path path,int variant=0) {
        const bool film=path==Path::Film,smooth=path==Path::Smooth;
        const auto label=film?"filmfi":smooth?"smooth":"direct";
        run(std::string(label)+"."+std::to_string(variant),[&] {
            return VpGeometryWarmup::Run(device->gpu,log,cache,VpGeometryWarmup::Build(W,H,W,H,2.35),
                W,H,W,H,profile.p420,"rgb10a2",src,dst,options->params,
                [](const char*,bool,double,int,double){},smooth?linear():nullptr,.4,2.35,false,
                variant,film?&TemporalRenderer::WarmFilmFi:nullptr,profile.pq);
        });
    }
    void generate(int mode) {
        // Keep earlier modes strict subsets in the same order for checkpoint reuse.
        select({});
        subtitles(Path::Film,true);
        if (!mode) return;
        for (bool tv:{false,true}) for (bool pq:{true,false}) {
            select({tv,pq});
            warm(Path::Film); warm(Path::Direct);
            if (tv || !pq) subtitles(Path::Film);
            subtitles(Path::Direct);
        }
        if (mode<2) return;
        for (bool tv:{false,true}) for (bool pq:{true,false}) {
            select({tv,pq});
            for (int variant=0;variant<=4;++variant) warm(Path::Smooth,variant);
            subtitles(Path::Smooth);
            if (tv && !pq) subtitles(Path::Fields);
            // Raw-plane geometry warmups cannot cover presentation from a
            // normalized RGB packet. Include full input, fitted and both
            // vertical scaling directions at the ready transition.
            const auto plan=VpGeometryWarmup::Build(W,H,W,H,2.35);
            const VpGeometryWarmup::Shape fullScope{"full_scope",{0,0,W,H},{0,263,3840,1897}};
            for (auto path:{Path::Film,Path::Direct,Path::Smooth}) {
                subtitles(path,false,&fullScope);
                for (unsigned i=0;i<plan.count;++i)
                    if (std::strcmp(plan.shapes[i].name,"cropped_1to1"))
                        subtitles(path,false,&plan.shapes[i]);
            }
            for (bool full:{false,true}) for (bool p420:{false,true}) {
                if (!full && !p420) continue;
                select({tv,pq,full,p420});
                warm(Path::Film); // Includes ordinary direct draws and PQ transitions.
                subtitles(Path::Film); subtitles(Path::Direct);
            }
        }
    }
};
}

int wmain(int argc,wchar_t** argv) {
    try {
        require(argc==6,"Usage: PrecompileShaders seed|- mode[0-2] verify[0|1|2] warp[0|1] featureLevel");
        const int mode=_wtoi(argv[2]);
        require(mode>=0 && mode<=2,"Unknown mode");
        require(SUCCEEDED(CoInitializeEx(nullptr,COINIT_MULTITHREADED)),"COM initialization");
        {
            Harness h;
            h.verify=_wtoi(argv[3])!=0;
            h.verifyBundle=_wtoi(argv[3])==2;
            require(!h.verifyBundle || std::wcscmp(argv[1],L"-"),"Require packaged seed");
            h.init(_wtoi(argv[4])!=0,_wtoi(argv[5]),argv[1]);
            h.generate(mode);
            if (h.snapshot.Size()) {
                std::printf("BUNDLE lookups=%u\n",h.snapshot.ProgramHits());
                require(h.snapshot.ProgramHits()>0,"No immutable program was used");
            }
            std::printf("PASS cases=%d hits=%d misses=%d objects=%d verify=%d\n",
                h.cases,h.hits,h.misses,pl_cache_objects(h.cache),int(h.verify));
        }
        CoUninitialize();
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr,"PrecompileShaders failed: %s\n",e.what());
        return 1;
    }
}
