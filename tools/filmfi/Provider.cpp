// Optional x64 plug-in. Only the worker calls CUDA, including engine creation,
// inference, waits and teardown. No DirectShow registration or clock changes.
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <cuda_runtime.h>
#include <cuda_d3d11_interop.h>
#include <filesystem>
#include <algorithm>
#include <memory>
#include <cmath>
#include <memory>
#include "FilmFiApi.h"
#include "film_core.h"
#include "policy.h"

void NativeRgb(cudaTextureObject_t,cudaTextureObject_t,cudaSurfaceObject_t,filmfi::NetGeometry,
               const float*,const float*,const float*,const filmfi::CamState*,float,cudaStream_t);
void PrepareRgb(cudaTextureObject_t,filmfi::NetGeometry,float*,cudaStream_t);
void WarpRgb(cudaTextureObject_t,cudaTextureObject_t,cudaSurfaceObject_t,
             filmfi::NetGeometry,const float*,cudaStream_t);

// Both outputs are centered on their own 60 Hz timestamp.
void ExposeRgb(cudaTextureObject_t,cudaTextureObject_t,cudaSurfaceObject_t,cudaSurfaceObject_t,
               filmfi::NetGeometry,const float*,const float*,const float*,const float*,float,cudaStream_t);
void PanRgb(cudaTextureObject_t,cudaTextureObject_t,cudaSurfaceObject_t,cudaSurfaceObject_t,
            filmfi::NetGeometry,const float*,const float*,float2,float2,cudaStream_t);

namespace {
using namespace VpFilmFi;
using namespace filmfi;
using Microsoft::WRL::ComPtr;
namespace fs=std::filesystem;
void check(HRESULT hr,const char* what) {
    if(FAILED(hr))throw CoreError(what);
}
struct SharedImage {
    ComPtr<ID3D11Texture2D> image;
    cudaExternalMemory_t external{};
    cudaMipmappedArray_t levels{};
    cudaTextureObject_t tex{};
    cudaSurfaceObject_t surface{};
    ~SharedImage() {
        if(tex)cudaDestroyTextureObject(tex);
        if(surface)cudaDestroySurfaceObject(surface);
        if(levels)cudaFreeMipmappedArray(levels);
        if(external)cudaDestroyExternalMemory(external);
    }
    ID3D11Texture2D* create(ID3D11Device* device,unsigned w,unsigned h,bool input) {
        CD3D11_TEXTURE2D_DESC d(DXGI_FORMAT_R16G16B16A16_FLOAT,w,h,1,1,
            // libplacebo's D3D11 blit destination requires both SRV and UAV.
            D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET|D3D11_BIND_UNORDERED_ACCESS,
            D3D11_USAGE_DEFAULT,0,1,0,
            D3D11_RESOURCE_MISC_SHARED);
        check(device->CreateTexture2D(&d,nullptr,&image),"D3D11 FP16 texture allocation failed");
        ComPtr<IDXGIResource> resource;
        check(image.As(&resource),"DXGI resource unavailable");
        cudaExternalMemoryHandleDesc desc{};
        desc.type=cudaExternalMemoryHandleTypeD3D11ResourceKmt;
        desc.size=uint64_t(w)*h*8;
        desc.flags=cudaExternalMemoryDedicated;
        check(resource->GetSharedHandle(&desc.handle.win32.handle),"D3D11 shared handle unavailable");
        FILMFI_CUDA(cudaImportExternalMemory(&external,&desc));
        cudaExternalMemoryMipmappedArrayDesc map{};
        map.formatDesc=cudaCreateChannelDesc(16,16,16,16,cudaChannelFormatKindFloat);
        map.extent=make_cudaExtent(w,h,0);
        map.flags=cudaArrayColorAttachment|cudaArraySurfaceLoadStore;
        map.numLevels=1;
        FILMFI_CUDA(cudaExternalMemoryGetMappedMipmappedArray(&levels,external,&map));
        cudaResourceDesc r{};
        r.resType=cudaResourceTypeArray;
        FILMFI_CUDA(cudaGetMipmappedArrayLevel(&r.res.array.array,levels,0));
        if(input) {
            cudaTextureDesc td{};
            td.addressMode[0]=td.addressMode[1]=cudaAddressModeClamp;
            td.filterMode=cudaFilterModeLinear;
            td.readMode=cudaReadModeElementType;
            FILMFI_CUDA(cudaCreateTextureObject(&tex,&r,&td,nullptr));
        } else FILMFI_CUDA(cudaCreateSurfaceObject(&surface,&r));
        return image.Get();
    }
};
struct Network {
    cudaStream_t stream{};

    struct Source {DeviceBuffer<float> rgb;DeviceBuffer<unsigned char> features;} source[2];
    NetGeometry g{};
    TrtEngine encoder,decoder;
    DeviceBuffer<float> pair,phase,motion,halfTime,scratch;
    DeviceBuffer<unsigned char> mask;
    DeviceBuffer<CamState> camera;
    DeviceBuffer<PairStatsRaw> stats;
    CameraParams params;
    DeviceBuffer<float> early,late;
    uint64_t last=0;
    unsigned previous=0;
    void init(cudaStream_t cuda,unsigned w,unsigned h,const fs::path& root,double factor) {
        stream=cuda;
        g.width=w;g.height=h;
        const double scale=FrameNetworkRes(w,h,factor,true);
        g.nw=NetworkSize(w,scale);g.nh=NetworkSize(h,scale);
        const auto size=EngineSize(w,h,scale);
        g.pw=size.w;g.ph=size.h;
        const size_t n=size_t(g.pw)*g.ph;
        BuildOptions options;
        options.net_w=g.pw;options.net_h=g.ph;
        fs::create_directories(root/L"engines");
        int ordinal=0;
        FILMFI_CUDA(cudaGetDevice(&ordinal));
        cudaDeviceProp props{};
        FILMFI_CUDA(cudaGetDeviceProperties(&props,ordinal));
        auto load=[&](TrtEngine& engine,const std::string& name) {
            const auto tag=name+"_096_"+std::to_string(g.pw)+"x"+std::to_string(g.ph)+
                "_sm"+std::to_string(props.major)+std::to_string(props.minor);
            engine.LoadOrBuild(PathToUtf8(root/"models"/(name+".onnx")),
                PathToUtf8(root/"engines"/(tag+".engine")),options,{});
        };
        load(encoder,"ifrnetl_enc");
        load(decoder,"ifrnetl_flow");
        const auto bytes=encoder.Bytes("out");
        if(encoder.Bytes("img")!=3*n*sizeof(float)||decoder.Bytes("f0")!=bytes||
           decoder.Bytes("f1")!=bytes||decoder.Bytes("t")!=sizeof(float)||
           decoder.Bytes("out")!=5*n*sizeof(float))throw CoreError("FilmFI model dimensions mismatch");
        for(auto& item:source){item.rgb.Alloc(n*3);item.features.Alloc(bytes);}
        pair.Alloc(n*5);phase.Alloc(n*5);motion.Alloc(n*2);stats.Alloc(1);
        camera.Alloc(1);scratch.Alloc(CameraScratchFloats(g));mask.Alloc(CameraMaskBytes(g,params));
        halfTime.Alloc(1);
        const float midpoint=0.5f;
        FILMFI_CUDA(cudaMemcpy(halfTime.get(),&midpoint,sizeof(float),cudaMemcpyHostToDevice));
        decoder.SetTensor("t",halfTime.get());
        decoder.SetTensor("out",pair.get());
    }
    void encode(Source& s,cudaTextureObject_t tex) {
        PrepareRgb(tex,g,s.rgb.get(),stream);
        encoder.SetTensor("img",s.rgb.get());encoder.SetTensor("out",s.features.get());
        encoder.Enqueue(stream);
    }
    PairStats analyze(const Job& job,cudaTextureObject_t first,cudaTextureObject_t second) {
        auto& a=source[previous];auto& b=source[1-previous];
        if(last!=job.a)encode(a,first);
        encode(b,second);
        decoder.SetTensor("f0",a.features.get());decoder.SetTensor("f1",b.features.get());
        decoder.Enqueue(stream);
        LaunchPairStats(a.rgb.get(),b.rgb.get(),pair.get(),g,stats.get(),stream);
        PairStatsRaw raw;
        FILMFI_CUDA(cudaMemcpyAsync(&raw,stats.get(),sizeof(raw),cudaMemcpyDeviceToHost,stream));
        FILMFI_CUDA(cudaStreamSynchronize(stream));
        last=job.b;previous=1-previous;
        return FinishPairStats(raw);
    }
    void fit() {
        auto& a=source[1-previous];auto& b=source[previous];
        LaunchCameraFit(a.rgb.get(),b.rgb.get(),pair.get(),g,params,camera.get(),scratch.get(),mask.get(),stream);
        LaunchMotion(pair.get(),g,motion.get(),stream);
    }
    void exposure(cudaTextureObject_t a,cudaTextureObject_t b,SharedImage* outputs,float offset) {
        const size_t len=size_t(g.pw)*g.ph*5;
        if(!early.get()){early.Alloc(len);late.Alloc(len);}
        // Integrate a centered exposure. Reuse this pair's motion, with
        // separate occlusion masks on both sides of the midpoint.
        LaunchDeriveFlowMask(pair.get(),motion.get(),g,.5-offset,2,early.get(),stream);
        LaunchDeriveFlowMask(pair.get(),motion.get(),g,.5+offset,2,late.get(),stream);
        LaunchDeriveFlowMask(pair.get(),motion.get(),g,1.,2,phase.get(),stream);
        ExposeRgb(a,b,outputs[0].surface,outputs[1].surface,g,early.get(),pair.get(),late.get(),phase.get(),offset,stream);
    }
    void nativeExposure(Effect effect,cudaTextureObject_t a,cudaTextureObject_t b,SharedImage* outputs,float sensitivity) {
        const bool five=effect!=Effect::NativeAdaptive,adaptive=effect!=Effect::NativeFive;
        if(five) {
            // Use the existing midpoint and its derived motion. No second
            // inference, extra shared textures or further source lookahead.
            LaunchDeriveFlowMask(pair.get(),motion.get(),g,.25,2,phase.get(),stream);
            const size_t len=size_t(g.pw)*g.ph*5;
            if(!early.get()){early.Alloc(len);late.Alloc(len);}
            LaunchDeriveFlowMask(pair.get(),motion.get(),g,.75,2,early.get(),stream);
        }
        // FilmFI 0.9.6 LaunchCameraFit leaves the smoothed background
        // weight in scratch plane 8. Never read it when the fit failed.
        NativeRgb(a,b,outputs[0].surface,g,five?phase.get():pair.get(),five?early.get():nullptr,
            adaptive?scratch.get()+8*size_t(g.pw)*g.ph:nullptr,camera.get(),sensitivity,stream);
    }
    void interpolate(const Job& job,cudaTextureObject_t first,cudaTextureObject_t second,SharedImage* outputs) {
        for(unsigned i=0;i<job.count;++i) {
            const double t=job.phase[i]*job.strength/100.0;
            const float* flow=pair.get();
            if(std::abs(t-.5)>1e-6) {
                LaunchDeriveFlowMask(pair.get(),motion.get(),g,t,2,phase.get(),stream);
                flow=phase.get();
            }
            WarpRgb(first,second,outputs[i].surface,g,flow,stream);
        }
    }
};

// Estimate the local acceleration from successive reliable camera fits.
// The position adjustment is a bounded high-frequency correction, not
// accumulated displacement. A steady pan has zero correction.
struct PanFilter {
    bool valid=false;
    float2 average{},offset{};
    float2 update(float2 v,float limit) {
        if(!valid) {average=v;valid=true;}
        const float2 delta={average.x-v.x,average.y-v.y};
        const float mag=std::hypot(delta.x,delta.y);
        if(mag>limit*6) {average=v;offset={};return offset;}
        const float scale=(std::min)(.36f,limit/(mag+.0001f));
        offset={delta.x*scale,delta.y*scale};
        average={v.x+.35f*delta.x,v.y+.35f*delta.y};
        return offset;
    }
};
struct Worker {
    cudaStream_t stream{};
    struct Slot {SharedImage input[2],output[MaxOutputs];} slots[Slots];
    fs::path rootPath;
    unsigned width=0,height=0;
    std::unique_ptr<Network> normal,detail,fast;
    ResolutionSwitch resolution;
    PanFilter pan;
    Effect effect=Effect::Standard;
    Processing processing{};
    Network& get(std::unique_ptr<Network>& n,double factor) {
        if(!n) {
            auto fresh=std::make_unique<Network>();
            fresh->init(stream,width,height,rootPath,factor);
            n=std::move(fresh);
        }
        return *n;
    }
    CutDetector cuts;
    ShotPolicy policy{Mode::Level5,1,0,true};
    uint64_t last=0;
    ~Worker() {
        if(stream) {
            cudaStreamSynchronize(stream);
            normal.reset();detail.reset();fast.reset();
            cudaStreamDestroy(stream);
        }
    }
    void init(ID3D11Device* device,unsigned w,unsigned h,const fs::path& root,Surfaces* surfaces) {
        ComPtr<IDXGIDevice> dxgi;
        ComPtr<IDXGIAdapter> adapter;
        check(device->QueryInterface(IID_PPV_ARGS(&dxgi)),"no DXGI device");
        check(dxgi->GetAdapter(&adapter),"no DXGI adapter");
        int ordinal=0;
        FILMFI_CUDA(cudaD3D11GetDevice(&ordinal,adapter.Get()));
        FILMFI_CUDA(cudaSetDevice(ordinal));
        FILMFI_CUDA(cudaStreamCreateWithFlags(&stream,cudaStreamNonBlocking));
        for(unsigned i=0;i<Slots;++i) {
            for(unsigned j=0;j<2;++j)surfaces[i].input[j]=slots[i].input[j].create(device,w,h,true);
            for(unsigned j=0;j<MaxOutputs;++j)surfaces[i].output[j]=slots[i].output[j].create(device,w,h,false);
        }
        width=w;height=h;rootPath=root;
        get(normal,.1875);
    }
    Result run(const Job& job,Report& report,unsigned outputIndex,const Processing& settings) {
        report={};
        if(!settings.valid() ||
           (!settings.analysisWidth && job.effect!=Effect::Standard && job.effect!=Effect::Adaptive))
            throw CoreError("Invalid FilmFI processing settings");
        const bool dual=job.effect==Effect::Subframe || job.effect==Effect::Pan;
        if(job.slot>=Slots || !job.count || job.count>MaxOutputs ||
           (outputIndex && (outputIndex>1 || job.count!=1 || job.phase[0]!=.5 || job.strength!=100 ||
                            (job.effect!=Effect::Standard && !NativeExposure(job.effect)))) ||
           (NativeExposure(job.effect) && (job.count!=1 || job.phase[0]!=.5 || job.strength!=100)) ||
           (dual && (job.count!=2 || job.phase[0]!=.5 || job.phase[1]!=1.)))
            throw CoreError("Invalid FilmFI job");
        auto& slot=slots[job.slot];
        const auto a=slot.input[0].tex,b=slot.input[1].tex;
        if(last!=job.a || effect!=job.effect || processing!=settings) {
            cuts.Reset();policy.Reset();resolution.Reset();pan={};
            for(auto* n:{normal.get(),detail.get(),fast.get()})if(n)n->last=0;
        }
        effect=job.effect;
        processing=settings;
        last=job.b;
        // Widths are UHD equivalents. Network::init applies the existing
        // FHD, non-16:9 and padding rules before loading a geometry-specific engine.
        const bool adaptive=effect==Effect::Adaptive || processing.analysisWidth==0;
        Network* network=normal.get();
        if(adaptive) {
            get(detail,.25);get(fast,.125);
            network=resolution.fast()?fast.get():detail.get();
        } else if(processing.analysisWidth==480)network=&get(fast,.125);
        else if(processing.analysisWidth==960)network=&get(detail,.25);
        auto st=network->analyze(job,a,b);
        if(adaptive && processing.retry && !resolution.fast()) {
            auto probe=cuts;
            if(resolution.Retry(st,probe.Push(st))) {
                report.retry=true;
                network=fast.get();
                st=network->analyze(job,a,b);
            }
        }
        report.analysisWidth=network->g.nw;
        const bool cut=cuts.Push(st);
        if(adaptive)resolution.Push(st,cut);
        policy.Push(st,cut,cuts.jump());
        const auto count=policy.Ready();
        const auto decision=policy.At(count-1);
        policy.Trim(count);
        if(cut||decision.jump||decision.blend||decision.strength<=0) {
            pan={};
            return Result::Original;
        }
        auto& n=*network;
        n.fit();
        if(NativeExposure(effect)) {
            n.nativeExposure(effect,a,b,slot.output+outputIndex,processing.sensitivity/100.f);
        } else if(effect==Effect::Subframe) {
            n.exposure(a,b,slot.output,1.f/processing.spacing);
        } else if(effect==Effect::Pan) {
            CamState fit{};
            FILMFI_CUDA(cudaMemcpyAsync(&fit,n.camera.get(),sizeof(fit),cudaMemcpyDeviceToHost,stream));
            FILMFI_CUDA(cudaStreamSynchronize(stream));
            float2 center{},end{};
            if(fit.valid && std::isfinite(fit.coef[0]) && std::isfinite(fit.coef[6])) {
                const float sx=float(width)/n.g.nw,sy=float(height)/n.g.nh;
                auto prev=pan.offset;
                end=pan.update({float(fit.coef[0])*sx,float(fit.coef[6])*sy},width*(processing.panLimit/10000.f));
                center={(prev.x+end.x)*.5f,(prev.y+end.y)*.5f};
                report.correctionPixels=std::hypot(end.x,end.y);
            } else pan={};
            PanRgb(a,b,slot.output[0].surface,slot.output[1].surface,n.g,n.pair.get(),
                   fit.valid?n.scratch.get()+8*size_t(n.g.pw)*n.g.ph:nullptr,center,end,stream);
        } else n.interpolate(job,a,b,slot.output+outputIndex);
        FILMFI_CUDA(cudaStreamSynchronize(stream));
        return Result::Generated;
    }
};
void* create(ID3D11Device* device,unsigned w,unsigned h,const wchar_t* dir,
             Surfaces* surfaces,char* error,unsigned cap) {
    try {
        auto worker=std::make_unique<Worker>();
        worker->init(device,w,h,dir,surfaces);
        return worker.release();
    } catch(const std::exception& e) {snprintf(error,cap,"%s",e.what());return nullptr;}
}
Result processAdvanced(void* handle,const Job* job,unsigned outputIndex,const Processing* settings,
                       Report* out,char* error,unsigned cap) {
    Report discard{};
    try {
        if(!handle || !job || !settings)throw CoreError("Missing FilmFI processing request");
        return static_cast<Worker*>(handle)->run(*job,out?*out:discard,outputIndex,*settings);
    }
    catch(const std::exception& e) {snprintf(error,cap,"%s",e.what());return Result::Error;}
}
Result processAt(void* handle,const Job* job,unsigned outputIndex,Report* out,char* error,unsigned cap) {
    const Processing defaults{};
    return processAdvanced(handle,job,outputIndex,&defaults,out,error,cap);
}
Result process(void* handle,const Job* job,Report* out,char* error,unsigned cap) {
    return processAt(handle,job,0,out,error,cap);
}
void destroy(void* handle) {delete static_cast<Worker*>(handle);}
}
extern "C" __declspec(dllexport) const VpFilmFi::Api* VpFilmFiV2() {
    static const VpFilmFi::Api api={create,process,destroy};
    return &api;
}

// V3 adds native exposure effects. Older V2 hosts still use the original jobs.
extern "C" __declspec(dllexport) const VpFilmFi::Api* VpFilmFiV3() {return VpFilmFiV2();}

extern "C" __declspec(dllexport) const VpFilmFi::ApiV4* VpFilmFiV4() {
    static const VpFilmFi::ApiV4 api={{create,process,destroy},processAt};
    return &api;
}

extern "C" __declspec(dllexport) const VpFilmFi::ApiV5* VpFilmFiV5() {
    static const VpFilmFi::ApiV5 api={*VpFilmFiV4(),processAdvanced};
    return &api;
}
