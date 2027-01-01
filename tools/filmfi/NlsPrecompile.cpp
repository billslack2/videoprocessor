// Offline VP renderer NLS coverage. The output is an intermediate API 388
// cache for the portable shader packer. Never install this raw file.
#define NOMINMAX
#include <vprenderer/NlsPipelinePreparation.h>
#include <vprenderer/VpShaderCache.h>
#include "ShaderProgramTracker.h"
#include <wrl/client.h>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace {
static_assert(PL_API_VER==388, "Revalidate the NLS preparation contract");
using Path=std::filesystem::path;
struct Profile { const char* name; bool protect,plus; };
constexpr Profile profiles[]={{"standard",false,false},{"protected/vertical",true,false},{"plus",true,true}};

void require(bool ok,const char* message) {
    if (!ok) throw std::runtime_error(message);
}

// Match NormalizeNlsSetting and LoadTypedNlsSettings for the bundled rules.
// An omitted center_protection retains the literal default in Standard.
// Axis and ratio are DYNAMIC hook parameters, not shader-source variants.
std::string expand(const Path& directory,Profile p) {
    std::ifstream in(directory/(p.plus?"NLSPlus.glsl":"NLS.glsl"),std::ios::binary);
    std::string source{std::istreambuf_iterator<char>(in),{}};
    require(in.is_open() && !in.bad() && !source.empty(),"Missing shipped NLS source");
    const auto number=[](double value) {
        std::ostringstream text;
        text<<std::setprecision(17)<<value;
        return text.str();
    };
    const auto replace=[&](std::string token,const std::string& value) {
        token="{{"+token+"}}";
        for (auto pos=source.find(token);pos!=std::string::npos;pos=source.find(token,pos+value.size()))
            source.replace(pos,token.size(),value);
    };
    replace("geometry",p.protect?"1":"0");
    replace("strength","1");
    replace("curve","2");
    replace("center_protection",p.protect?number(.35):"0.35");
    replace("axis_balance",number(.25));
    replace("max_center_zoom",number(1.08));
    replace("horizontal_center_protection",number(.35));
    replace("vertical_center_protection",number(.25));
    require(source.find("{{")==std::string::npos && source.find("}}")==std::string::npos,
        "Unresolved NLS parameter");
    return source;
}

enum class Input { P210, P010, Reconstruction };
const char* label(Input type) {
    return type==Input::P210?"P210":type==Input::P010?"P010":"Reconstruction";
}

// Only Frame::Copy reads these CPU descriptors. Request::Compile resolves
// each format by name and creates all real textures on its own device.
struct Snapshot {
    pl_fmt_t formats[3]{};
    pl_tex_t descriptors[3]{};
    pl_frame src{},dst{};
    void plane(pl_frame& frame,int slot,const char* format,int w,int h,int components,int first=0) {
        auto& plane=frame.planes[frame.num_planes++];
        auto& params=descriptors[slot].params;
        formats[slot].name=format;
        params.format=&formats[slot];
        params.w=w;params.h=h;
        params.sampleable=slot!=2;
        params.renderable=true;
        plane.texture=&descriptors[slot];
        plane.components=components;
        for(int c=0;c<components;++c) plane.component_mapping[c]=first+c;
    }
    Snapshot(Input type,bool pq) {
        constexpr int w=3840,h=2160;
        src.crop={0,0,w,h};
        src.color.primaries=pq?PL_COLOR_PRIM_BT_2020:PL_COLOR_PRIM_BT_709;
        src.color.transfer=pq?PL_COLOR_TRC_PQ:PL_COLOR_TRC_GAMMA24;
        src.repr.alpha=PL_ALPHA_NONE;
        if(type==Input::Reconstruction) {
            src.repr.sys=PL_COLOR_SYSTEM_RGB;
            src.repr.levels=PL_COLOR_LEVELS_FULL;
            plane(src,0,"rgba16f",w,h,4);
        } else {
            src.repr.sys=pq?PL_COLOR_SYSTEM_BT_2020_NC:PL_COLOR_SYSTEM_BT_709;
            src.repr.levels=PL_COLOR_LEVELS_LIMITED;
            src.repr.bits.sample_depth=16;
            src.repr.bits.color_depth=10;
            src.repr.bits.bit_shift=6;
            plane(src,0,"r16",w,h,1);
            plane(src,1,"rg16",w/2,type==Input::P010?h/2:h,2,1);
            pl_chroma_location_offset(PL_CHROMA_LEFT,&src.planes[1].shift_x,&src.planes[1].shift_y);
        }
        plane(dst,2,"rgb10a2",w,h,4);
        dst.crop={0,263,w,1897};
        dst.repr.sys=PL_COLOR_SYSTEM_RGB;
        dst.repr.levels=PL_COLOR_LEVELS_FULL;
        dst.repr.bits.sample_depth=dst.repr.bits.color_depth=10;
        dst.color.primaries=PL_COLOR_PRIM_BT_2020;
        dst.color.transfer=PL_COLOR_TRC_GAMMA24;
        dst.color.hdr.min_luma=.005f;
        dst.color.hdr.max_luma=79.f;
    }
};

struct Generator {
    using Tracker=ShaderProgramTracker::Tracker;
    Tracker trace;
    pl_cache cache=nullptr;
    pl_options options=nullptr;
    LUID adapter{};
    int level=0;
    bool extended=false;
    ~Generator() { pl_options_free(&options);pl_cache_destroy(&cache); }

    void setup(int requestedLevel) {
        struct Probe {
            pl_d3d11 device=nullptr;
            ~Probe() { pl_d3d11_destroy(&device); }
        } probe;
        pl_d3d11_params d{};
        d.min_feature_level=d.max_feature_level=requestedLevel;
        probe.device=pl_d3d11_create(nullptr,&d);
        require(probe.device && !probe.device->software,"Requested D3D11 hardware unavailable");
        Microsoft::WRL::ComPtr<IDXGIDevice> dxgi;
        Microsoft::WRL::ComPtr<IDXGIAdapter> gpu;
        DXGI_ADAPTER_DESC desc{};
        require(SUCCEEDED(probe.device->device->QueryInterface(IID_PPV_ARGS(dxgi.GetAddressOf()))) &&
            SUCCEEDED(dxgi->GetAdapter(gpu.GetAddressOf())) && SUCCEEDED(gpu->GetDesc(&desc)),
            "Adapter identification failed");
        adapter=desc.AdapterLuid;
        level=probe.device->device->GetFeatureLevel();
        require(!requestedLevel || level==requestedLevel,"D3D11 feature level mismatch");
        std::printf("NLS GPU=%ls feature_level=%x api=%d\n",desc.Description,level,PL_API_VER);
        pl_cache_params params{};
        VpShaderCache::Configure(params);
        params.priv=&trace; params.get=Tracker::get; params.set=Tracker::set;
        cache=pl_cache_create(&params);
    }

    void select(bool tv) {
        pl_options_free(&options);
        options=pl_options_alloc(nullptr);
        const char* settings=tv?
            "upscaler=ewa_lanczossharp,downscaler=catmull_rom,plane_upscaler=bicubic,"
            "deband=yes,peak_detect=yes,peak_percentile=99.99500274658203,vp_gamut_compression=yes,"
            "contrast_recovery=0.10000000149011612,dither=yes,dither_method=ordered,dynamic_constants=yes":
            "upscaler=ewa_lanczossharp,downscaler=lanczos,plane_upscaler=ewa_lanczossharp,"
            "deband=yes,sigmoid=yes,peak_detect=yes,peak_percentile=99.99500274658203,"
            "vp_gamut_compression=yes,contrast_recovery=0.10000000149011612,dither=yes,dynamic_constants=yes";
        require(options && pl_options_load(options,settings),"Cannot load release render options");
    }

    void run(const Path& directory,bool verify) {
        const auto start=std::chrono::steady_clock::now();
        int cases=0,hits=0,misses=0;
        std::set<uint64_t> programs;
        for (bool tv:{false,true}) {
            if (tv && !extended) break;
            select(tv);
            for (const auto profile:profiles) {
                const auto shader=expand(directory,profile);
                for (auto type:{Input::P210,Input::P010,Input::Reconstruction})
                for (bool pq:{true,false}) for (bool temporal:{true,false}) {
                    Snapshot frame(type,pq);
                    auto params=options->params;
                    params.frame_mixer=nullptr;
                    if (type==Input::Reconstruction && temporal) params.deband_params=nullptr;
                    NlsPipelinePreparation::Request job(frame.src,frame.dst,params,shader);
                    job.adapter=adapter;
                    job.featureLevel=level;
                    job.processedSource=temporal;
                    job.subtitleOverlay=temporal && type==Input::Reconstruction;
                    job.axis=verify?1.f:0.f;
                    job.stretch=verify?1.05f:1.32f;
                    trace.reset();
                    const bool rendered=job.Compile(cache);
                    unsigned absent=0;
                    for (auto key:trace.used) {
                        if (!trace.original.count(key)) ++absent;
                        programs.insert(key);
                    }
                    std::printf("NLS %s %s profile=%s source=%s transfer=%s output=%s hits=%d misses=%d absent=%u\n",
                        verify?"verify":"generate",tv?"TV":"Movie",profile.name,label(type),pq?"PQ":"SDR",
                        temporal?"FP16":"direct",trace.hits,trace.misses,absent);
                    std::fflush(stdout);
                    require(rendered && !trace.failed && !trace.errors && !trace.used.empty(),
                        "NLS render failed, hook was disabled or no programs were observed");
                    require(!verify || (!absent && !trace.misses),"NLS program missing from seed");
                    hits+=trace.hits; misses+=trace.misses;
                    ++cases;
                }
            }
        }
        const auto elapsed=std::chrono::duration<double>(std::chrono::steady_clock::now()-start);
        std::printf("NLS %s cases=%d objects=%d unique_programs=%zu hits=%d misses=%d elapsed_s=%.3f\n",
            verify?"verify":"generate",cases,pl_cache_objects(cache),programs.size(),hits,misses,elapsed.count());
    }

    void load(const Path& file) {
        pl_cache_reset(cache);
        trace.original.clear();
        std::ifstream in(file,std::ios::binary|std::ios::ate);
        require(in.is_open(),"Cannot read API 388 seed");
        const auto bytes=static_cast<size_t>(in.tellg());
        in.seekg(0);
        require(VpShaderCache::Load(cache,in,bytes)>0,"Invalid API 388 seed");
        pl_cache_iterate(cache,Tracker::seed,&trace);
        require(!trace.failed && !trace.original.empty(),"Seed contained no API 388 programs");
    }

    void generate(const Path& directory,const Path& file) {
        run(directory,false);
        const Path temp=file.wstring()+L".tmp";
        std::ofstream out(temp,std::ios::binary);
        const auto bytes=VpShaderCache::Save(cache,out);
        out.close();
        require(bytes && out.good(),"NLS cache write failed");
        const int count=pl_cache_objects(cache);
        load(temp);
        require(pl_cache_objects(cache)==count,"NLS cache reload mismatch");
        run(directory,true);
        require(MoveFileExW(temp.c_str(),file.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH),
            "Cannot publish verified NLS cache");
    }
};
}

int wmain(int argc,wchar_t** argv) {
    try {
        if (argc==3 && std::wstring(argv[2])==L"--check-source") {
            for (const auto p:profiles)
                std::printf("NLS %s expanded_bytes=%zu\n",p.name,expand(argv[1],p).size());
            return 0;
        }
        require(argc==7,"Usage: NlsPrecompile shaders-directory output.bin seed|- verify featureLevel extended");
        const bool verify=_wtoi(argv[4])!=0;
        require(SUCCEEDED(CoInitializeEx(nullptr,COINIT_MULTITHREADED)),"COM setup failed");
        struct Apartment { ~Apartment() { CoUninitialize(); } } apartment;
        Generator generator;
        generator.extended=_wtoi(argv[6])!=0;
        generator.setup(_wtoi(argv[5]));
        if (std::wstring(argv[3])!=L"-") generator.load(argv[3]);
        if (verify) generator.run(argv[1],true);
        else generator.generate(argv[1],argv[2]);
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr,"NLS precompile failed: %s\n",e.what());
        return 1;
    }
}
