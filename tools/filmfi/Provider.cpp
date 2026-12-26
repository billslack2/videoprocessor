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
#include "FilmFiApi.h"
#include "film_core.h"
#include "policy.h"

void PrepareRgb(cudaTextureObject_t,filmfi::NetGeometry,float*,cudaStream_t);
void WarpRgb(cudaTextureObject_t,cudaTextureObject_t,cudaSurfaceObject_t,
             filmfi::NetGeometry,const float*,cudaStream_t);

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
struct Worker {
    cudaStream_t stream{};
    struct Slot {SharedImage input[2],output[MaxOutputs];} slots[Slots];
    struct Source {DeviceBuffer<float> rgb;DeviceBuffer<unsigned char> features;} source[2];
    NetGeometry g{};
    TrtEngine encoder,decoder;
    DeviceBuffer<float> pair,phase,motion,halfTime,scratch;
    DeviceBuffer<unsigned char> mask;
    DeviceBuffer<CamState> camera;
    DeviceBuffer<PairStatsRaw> stats;
    CameraParams params;
    CutDetector cuts;
    ShotPolicy policy{Mode::Level5,1,0,true};
    uint64_t last=0;
    unsigned previous=0;
    ~Worker() {
        if(stream){cudaStreamSynchronize(stream);cudaStreamDestroy(stream);}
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
        // FilmFI's low-cost UHD network setting. Padding is black, never
        // included in the statistics or the final RGB sampling domain.
        g.width=w;g.height=h;
        const double scale=FrameNetworkRes(w,h,0.1875,true);
        g.nw=NetworkSize(w,scale);g.nh=NetworkSize(h,scale);
        const auto size=EngineSize(w,h,scale);
        g.pw=size.w;g.ph=size.h;
        const size_t n=size_t(g.pw)*g.ph;
        BuildOptions options;
        options.net_w=g.pw;options.net_h=g.ph;
        fs::create_directories(root/L"engines");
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
    Result run(const Job& job) {
        auto& slot=slots[job.slot];
        auto& a=source[previous];auto& b=source[1-previous];
        if(last!=job.a) {
            cuts.Reset();policy.Reset();
            encode(a,slot.input[0].tex);
        }
        encode(b,slot.input[1].tex);
        decoder.SetTensor("f0",a.features.get());decoder.SetTensor("f1",b.features.get());
        decoder.Enqueue(stream);
        LaunchPairStats(a.rgb.get(),b.rgb.get(),pair.get(),g,stats.get(),stream);
        PairStatsRaw raw;
        FILMFI_CUDA(cudaMemcpyAsync(&raw,stats.get(),sizeof(raw),cudaMemcpyDeviceToHost,stream));
        FILMFI_CUDA(cudaStreamSynchronize(stream));
        last=job.b;previous=1-previous;
        const auto st=FinishPairStats(raw);
        const bool cut=cuts.Push(st);
        policy.Push(st,cut,cuts.jump());
        const auto count=policy.Ready();
        const auto decision=policy.At(count-1);
        policy.Trim(count);
        if(cut||decision.jump||decision.blend||decision.strength<=0)return Result::Original;
        LaunchCameraFit(a.rgb.get(),b.rgb.get(),pair.get(),g,params,camera.get(),scratch.get(),mask.get(),stream);
        LaunchMotion(pair.get(),g,motion.get(),stream);
        for(unsigned i=0;i<job.count;++i) {
            const double t=job.phase[i]*job.strength/100.0;
            const float* flow=pair.get();
            if(std::abs(t-.5)>1e-6) {
                LaunchDeriveFlowMask(pair.get(),motion.get(),g,t,2,phase.get(),stream);
                flow=phase.get();
            }
            WarpRgb(slot.input[0].tex,slot.input[1].tex,slot.output[i].surface,g,flow,stream);
        }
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
Result process(void* handle,const Job* job,char* error,unsigned cap) {
    try {return static_cast<Worker*>(handle)->run(*job);}
    catch(const std::exception& e) {snprintf(error,cap,"%s",e.what());return Result::Error;}
}
void destroy(void* handle) {delete static_cast<Worker*>(handle);}
}
extern "C" __declspec(dllexport) const VpFilmFi::Api* VpFilmFiV1() {
    static const VpFilmFi::Api api={create,process,destroy};
    return &api;
}
