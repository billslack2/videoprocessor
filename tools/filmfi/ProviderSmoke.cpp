// Standalone hardware test. All waits, synthetic uploads and readbacks are
// confined to this executable. The measured times exclude output readback.
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <DirectXPackedVector.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <thread>
#include <vector>
#include "FilmFiApi.h"

namespace {
using Microsoft::WRL::ComPtr;
using namespace VpFilmFi;
using namespace DirectX::PackedVector;
using Clock = std::chrono::steady_clock;
constexpr unsigned Width = 3840, Height = 2160, Pan = 25;
constexpr unsigned Warmup = 24 * 5, Measured = 24 * 2, Pairs = Warmup + Measured;
constexpr unsigned Stride = Width + Pan * Pairs;
constexpr double BudgetMs = 1000.0 / 24;
using Pixel = XMHALF4;
static_assert(sizeof(Pixel) == 8);
static_assert(sizeof(Job)==56 && sizeof(Report)==12,"Do not grow the V2-V4 job or report");

double elapsed(Clock::time_point t) {
    return std::chrono::duration<double, std::milli>(Clock::now() - t).count();
}
void check(HRESULT hr, const char* where) {
    if (FAILED(hr)) {
        std::fprintf(stderr, "%s failed (HRESULT 0x%08lx)\n", where, static_cast<unsigned long>(hr));
        throw std::runtime_error(where);
    }
}

// Interpolate a deterministic, aperiodic grid at three spatial scales. A single
// panorama yields exact source and between-frame references without wrapping.
float noise(unsigned x, unsigned y, unsigned scale) {
    auto sample = [](unsigned i, unsigned j) {
        unsigned n = 0x9e3779b9u * i + 0x6a09e667u * j + 17;
        n ^= n >> 16;
        n *= 0x7feb352du;
        n ^= n >> 15;
        return float(n & 65535) / 65535.f;
    };
    const unsigned i = x / scale, j = y / scale;
    const float u = float(x % scale) / scale, v = float(y % scale) / scale;
    return (1-v)*((1-u)*sample(i,j) + u*sample(i+1,j)) +
               v*((1-u)*sample(i,j+1) + u*sample(i+1,j+1));
}

struct Test {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11Query> ready;
    ComPtr<ID3D11Texture2D> panorama, staging;
    Surfaces boxes[Slots]{};
    std::vector<Pixel> pixels;
    void init() {
        check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
            D3D11_SDK_VERSION, &device, nullptr, &context), "D3D11CreateDevice");
        D3D11_QUERY_DESC q{D3D11_QUERY_EVENT,0};
        check(device->CreateQuery(&q, &ready), "CreateQuery");
        pixels.resize(size_t(Stride)*Height);
        for (unsigned y=0; y<Height; ++y) for (unsigned x=0; x<Stride; ++x) {
            const float a=noise(x,y,128), b=noise(x,y,41), c=noise(x,y,13);
            const float l=.06f+.22f*a+.30f*b+.18f*c;
            pixels[y*Stride+x]=Pixel(l+.18f*a, l+.18f*b, l+.18f*c, 1.f);
        }
        CD3D11_TEXTURE2D_DESC d(DXGI_FORMAT_R16G16B16A16_FLOAT,Stride,Height,
            1,1,D3D11_BIND_SHADER_RESOURCE,D3D11_USAGE_IMMUTABLE);
        D3D11_SUBRESOURCE_DATA src{pixels.data(),Stride*sizeof(Pixel),0};
        check(device->CreateTexture2D(&d,&src,&panorama), "Create panorama");
        d.Width=Width;
        d.Usage=D3D11_USAGE_STAGING;
        d.BindFlags=0;
        d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        check(device->CreateTexture2D(&d,nullptr,&staging), "Create readback");
    }
    void prepare(unsigned slot, unsigned x, bool cut, unsigned span=Pan,
                 unsigned w=Width,unsigned h=Height) {
        for (unsigned i=0;i<2;++i) {
            auto* texture=boxes[slot].input[i];
            if (cut && i==1) {
                ComPtr<ID3D11RenderTargetView> black;
                check(device->CreateRenderTargetView(texture,nullptr,&black), "Cut target");
                const float rgba[4]={0,0,0,1};
                context->ClearRenderTargetView(black.Get(),rgba);
            } else {
                const unsigned left=x+i*span;
                D3D11_BOX crop{left,0,0,left+w,h,1};
                context->CopySubresourceRegion(texture,0,0,0,0,panorama.Get(),0,&crop);
            }
        }
        context->End(ready.Get());
        context->Flush();
        const auto t=Clock::now();
        HRESULT hr;
        while ((hr=context->GetData(ready.Get(),nullptr,0,D3D11_ASYNC_GETDATA_DONOTFLUSH))==S_FALSE) {
            if (elapsed(t)>5000) throw std::runtime_error("Input GPU fence timed out");
            std::this_thread::yield();
        }
        check(hr,"Input GPU fence");
    }
    void verify(ID3D11Texture2D* texture, unsigned start, double phase, int strength) {
        // A 25-pixel pan makes every sampled phase integral at both strengths.
        const double t=phase*strength/100.0;
        const int expected=int(std::lround(Pan*t));
        std::array<double,Pan+1> error{};
        double blend=0;
        unsigned count=0;
        context->CopyResource(staging.Get(),texture);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        check(context->Map(staging.Get(),0,D3D11_MAP_READ,0,&mapped),"Map output");
        bool valid=true;
        for (unsigned y=96;y<Height-96;y+=37) {
            const auto* row=reinterpret_cast<const Pixel*>(static_cast<const unsigned char*>(mapped.pData)+y*mapped.RowPitch);
            for (unsigned x=96;x<Width-96;x+=31) {
                const auto* ref=&pixels[y*Stride+start+x];
                const auto actual=row[x];
                valid=valid && actual.w==0x3c00;
                for (auto component : {&Pixel::x,&Pixel::y,&Pixel::z}) {
                    const double v=XMConvertHalfToFloat(actual.*component);
                    valid=valid && std::isfinite(v) && v>=0 && v<=1;
                    const double a=XMConvertHalfToFloat(ref[0].*component);
                    const double b=XMConvertHalfToFloat(ref[Pan].*component);
                    blend+=std::abs((1-t)*a+t*b-XMConvertHalfToFloat(ref[expected].*component));
                    for(unsigned p=0;p<=Pan;++p)
                        error[p]+=std::abs(v-XMConvertHalfToFloat(ref[p].*component));
                    ++count;
                }
            }
        }
        context->Unmap(staging.Get(),0);
        const auto best=int(std::min_element(error.begin(),error.end())-error.begin());
        std::printf("strength=%d phase=%.1f pan_px=%d expected=%d MAE(target,A,B)=%.5f,%.5f,%.5f "
                    "linear_blend_target_MAE=%.5f\n",strength,phase,best,expected,error[expected]/count,
                    error[0]/count,error[Pan]/count,blend/count);
        if (!valid || std::abs(best-expected)>2 || !(error[expected]<std::min({error.front(),error.back(),blend})))
            throw std::runtime_error("Output does not track the known pan better than either original and a linear blend");
    }
    // Read a grid of raw FP16 samples, including the adaptive confidence channel.
    std::vector<uint16_t> sample(ID3D11Texture2D* texture) {
        std::vector<uint16_t> pixels;
        pixels.reserve(4ull*((Width+63)/64)*((Height+63)/64));
        context->CopyResource(staging.Get(),texture);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        check(context->Map(staging.Get(),0,D3D11_MAP_READ,0,&mapped),"Map mailbox");
        for(unsigned y=0;y<Height;y+=64) {
            const auto row=reinterpret_cast<const Pixel*>(static_cast<const unsigned char*>(mapped.pData)+y*mapped.RowPitch);
            for(unsigned x=0;x<Width;x+=64)
                pixels.insert(pixels.end(),{row[x].x,row[x].y,row[x].z,row[x].w});
        }
        context->Unmap(staging.Get(),0);
        return pixels;
    }
    void advanced(const ApiV5& api,void* worker) {
        char error[1024]{};
        Processing settings{};
        Job job{};
        job.a=10000;job.b=10001;job.count=1;job.strength=100;job.phase[0]=.5;
        Report report{};
        auto submit=[&](unsigned output=0) {
            const auto result=api.processAdvanced(worker,&job,output,&settings,&report,error,sizeof(error));
            if(result==Result::Error)throw std::runtime_error(error);
            return result;
        };
        auto generate=[&](unsigned span,unsigned output=0) {
            job.a+=2;job.b=job.a+1;
            prepare(0,0,false,span);
            if(submit(output)!=Result::Generated)throw std::runtime_error("V5 missed known pan");
        };
        auto reject=[&](Processing invalid) {
            if(api.processAdvanced(worker,&job,0,&invalid,&report,error,sizeof(error))!=Result::Error)
                throw std::runtime_error("Invalid V5 settings accepted");
        };
        reject({800});reject({720,2});reject({720,1,1});reject({720,1,15,0});reject({720,1,15,8,0});

        // V5 defaults reproduce the V4 midpoint and keep the primary untouched.
        prepare(0,0,false);
        if(api.v4.processAt(worker,&job,0,&report,error,sizeof(error))!=Result::Generated)
            throw std::runtime_error("V4 reference failed");
        const auto ref=sample(boxes[0].output[0]);
        generate(Pan,1);
        const auto compat=sample(boxes[0].output[1]);
        double diff=0;
        for(size_t i=0;i<ref.size();++i)
            diff+=std::abs(XMConvertHalfToFloat(ref[i])-XMConvertHalfToFloat(compat[i]));
        if(!(diff/ref.size()<.0001) || ref!=sample(boxes[0].output[0]) || report.analysisWidth!=720)
            throw std::runtime_error("V5 default or mailbox isolation mismatch");
        job.phase[0]=.4;
        for(unsigned w:{480u,960u,720u}) {
            settings.analysisWidth=w;
            generate(Pan);
            if(report.analysisWidth!=w || report.retry)throw std::runtime_error("Fixed analysis width ignored");
            verify(boxes[0].output[0],0,.4,100);
        }
        job.phase[0]=.5;

        // Compare the same moving picture at both spacings, including the
        // projected real anchor. A change to the midpoint alone is insufficient.
        job.effect=Effect::Subframe;job.count=2;job.phase[1]=1.;
        generate(Pan);
        auto mid=sample(boxes[0].output[0]),end=sample(boxes[0].output[1]);
        settings.spacing=16;
        generate(Pan);
        if(mid==sample(boxes[0].output[0]) || end==sample(boxes[0].output[1]))
            throw std::runtime_error("V5 subframe spacing ignored");
        settings={};settings.panLimit=5;job.effect=Effect::Pan;
        generate(20);
        job.a=job.b;++job.b;
        prepare(0,20,false,28);
        if(submit()!=Result::Generated || report.correctionPixels<.25f ||
           report.correctionPixels>Width*.0005f+.001f)
            throw std::runtime_error("V5 pan limit mismatch");

        settings={};job.count=1;job.effect=Effect::NativeFiveAdaptive;
        auto confidence=[&](unsigned sensitivity) {
            settings.sensitivity=sensitivity;
            generate(3,1);
            const auto pixels=sample(boxes[0].output[1]);
            double alpha=0;
            for(size_t i=3;i<pixels.size();i+=4)alpha+=XMConvertHalfToFloat(pixels[i]);
            return 4*alpha/pixels.size();
        };
        const double low=confidence(50),high=confidence(200);
        if(!(high>low && low>=0 && high<=1))throw std::runtime_error("Camera sensitivity ignored");
        std::printf("V5 known pan confidence low=%.4f high=%.4f\n",low,high);

        // Measure real adjacent pairs at each fixed width with the most
        // expensive native effect. This excludes scanout and VP composition.
        for(unsigned w:{480u,720u,960u}) {
            settings={w};job.b+=100;
            constexpr unsigned samples=30;
            double sum=0,peak=0,pathPeak=0;
            unsigned over=0;
            for(unsigned i=0;i<=samples;++i) {
                job.a=job.b;++job.b;
                job.slot=i%Slots;
                const auto begin=Clock::now();
                prepare(job.slot,i*Pan,false);
                const auto process=Clock::now();
                if(submit((i/Slots)%2)!=Result::Generated || report.analysisWidth!=w)
                    throw std::runtime_error("V5 missed adjacent native pair");
                const double ms=elapsed(process),path=elapsed(begin);
                if(i==0)continue; // first pair encodes two pictures
                sum+=ms;peak=std::max(peak,ms);pathPeak=std::max(pathPeak,path);
                if(path>1000./60)++over;
            }
            std::printf("V5 native_five_adaptive width=%u adjacent_pairs=%u process_mean_ms=%.3f "
                        "process_max_ms=%.3f copy_fence_and_process_max_ms=%.3f over_60fps_budget=%u\n",
                        w,samples,sum/samples,peak,pathPeak,over);
        }
        job.slot=0;

        // Film uses the regular interpolation job with a different analysis
        // policy. Sports Adaptive retains the V4 effect and default selector.
        for(auto effect:{Effect::Standard,Effect::Adaptive})for(unsigned retry:{0u,1u}) {
            settings={};settings.retry=retry;
            settings.analysisWidth=effect==Effect::Standard?0:720;
            job.effect=effect;
            job.strength=effect==Effect::Standard?60:100;
            unsigned pos=0;
            job.b+=100;
            bool retried=false,fast=false,recovered=false;
            for(unsigned span:{20u,20u,26u,20u,24u,120u,110u,20u,20u,20u,20u,20u,0u}) {
                job.a=job.b;++job.b;
                prepare(0,pos,!span,span);
                const auto result=submit();
                if(!span && result!=Result::Original)throw std::runtime_error("V5 crossed a cut");
                if(!pos && report.analysisWidth!=960)throw std::runtime_error("V5 carried adaptive history");
                if(report.retry)retried=true;
                if(report.analysisWidth==480)fast=true;
                if(span && fast && report.analysisWidth==960)recovered=true;
                pos+=span;
            }
            std::printf("V5 effect=%u retry=%u retried=%d fast=%d recovered=%d\n",
                        unsigned(effect),retry,int(retried),int(fast),int(recovered));
            if(retried!=bool(retry) || !recovered)throw std::runtime_error("V5 adaptive policy mismatch");
        }
    }
    void run(const Api* api,const Api* v3,const ApiV4* v4,const ApiV5* v5,const wchar_t* root) {
        char error[1024]{};
        const auto initTime=Clock::now();
        std::unique_ptr<void,decltype(api->destroy)> worker(
            api->create(device.Get(),Width,Height,root,boxes,error,sizeof(error)),api->destroy);
        if (!worker) throw std::runtime_error(error);
        std::printf("FilmFI 3840x2160 FP16, 24 to 60 Hz, init_ms=%.2f\n",elapsed(initTime));
        const auto origin=Clock::now();
        double sum=0,worst=0,totalWorst=0;
        unsigned over=0;
        for (unsigned i=0;i<=Pairs;++i) {
            const bool cut=i==Pairs;
            Job job;
            job.slot=i%Slots;
            job.a=1+i;
            job.b=job.a+1;
            job.count=2;
            job.phase[0]=(i%2) ? .2 : .4;
            job.phase[1]=(i%2) ? .6 : .8;
            job.strength=(i<2) ? 100 : 60;
            std::this_thread::sleep_until(origin+std::chrono::microseconds(1000000LL*i/24));
            const auto begin=Clock::now();
            prepare(job.slot,i*Pan,cut);
            const auto process=Clock::now();
            auto result=api->process(worker.get(),&job,nullptr,error,sizeof(error));
            const double ms=elapsed(process), total=elapsed(begin);
            if (result==Result::Error) throw std::runtime_error(error);
            if (cut) {
                if (result!=Result::Original) throw std::runtime_error("Cut to black was interpolated");
                std::printf("Cut to black vetoed (%.3f ms)\n",ms);
                break;
            }
            if (result!=Result::Generated) throw std::runtime_error("Pan did not generate both intermediate frames");
            if (i>=Warmup) {
                sum+=ms;
                worst=std::max(worst,ms);
                totalWorst=std::max(totalWorst,total);
                if(total>BudgetMs) ++over;
            }
            if (i<2 || i>=Pairs-2)
                for (unsigned n=0;n<job.count;++n)
                    verify(boxes[job.slot].output[n],i*Pan,job.phase[n],job.strength);
        }
        std::printf("settled_pairs=%u generated=%u process_mean_ms=%.3f process_max_ms=%.3f "
                    "copy_fence_and_process_max_ms=%.3f over_24fps_budget=%u\n",
                    Measured,2*Measured,sum/Measured,worst,totalWorst,over);
        // Use real job boundaries. A 4K pan with changing speed should
        // trigger bounded corrections, a cut must invalidate all history.
        unsigned position=0;
        uint64_t id=1000;
        for(auto effect:{Effect::Subframe,Effect::Pan,Effect::Adaptive}) {
            id+=100;
            bool corrected=false,fast=false,back=false;
            for(unsigned step:{20u,20u,26u,20u,24u,120u,110u,20u,20u,20u,20u,20u,0u}) {
                Job job{};
                job.a=id++;job.b=id;job.slot=unsigned(id%Slots);
                job.effect=effect;job.strength=100;job.count=effect==Effect::Adaptive?1:2;
                job.phase[0]=.5;job.phase[1]=1.;
                prepare(job.slot,position,!step,step);
                position+=step;
                Report report{};
                const auto started=Clock::now();
                const auto result=api->process(worker.get(),&job,&report,error,sizeof(error));
                if(result==Result::Error)throw std::runtime_error(error);
                std::printf("effect=%u span=%u result=%d width=%u retry=%d pan_px=%.3f ms=%.2f\n",
                    unsigned(effect),step,int(result),report.analysisWidth,int(report.retry),
                    report.correctionPixels,elapsed(started));
                std::fflush(stdout);
                if(!step && result!=Result::Original)throw std::runtime_error("Sports crossed a cut");
                if(step && step<30 && result!=Result::Generated)throw std::runtime_error("Missed measured pan");
                if(report.correctionPixels>Width*.00151f)throw std::runtime_error("Unbounded pan");
                if(report.correctionPixels>.25f)corrected=true;
                if(report.analysisWidth==480)fast=true;
                if(step && fast && report.analysisWidth==960)back=true;
            }
            if(effect==Effect::Pan && !corrected)throw std::runtime_error("No pan correction");
            if(effect==Effect::Adaptive && !back)throw std::runtime_error("No fast resolution recovery");
        }
        // A previous frame can still read the other surface in this slot.
        // Compare both directions and the old ABI against the same mailbox.
        for(auto effect:{Effect::Standard,Effect::NativeFive,Effect::NativeAdaptive,Effect::NativeFiveAdaptive}) {
            Job job{};
            job.a=id+=100;job.b=id+1;job.count=1;job.effect=effect;job.phase[0]=.5;job.strength=100;
            prepare(0,0,false);
            if(v3->process(worker.get(),&job,nullptr,error,sizeof(error))!=Result::Generated)
                throw std::runtime_error("Legacy midpoint failed");
            const auto original=sample(boxes[0].output[0]);
            job.a+=2;job.b+=2;
            prepare(0,10*Pan,false);
            if(v4->processAt(worker.get(),&job,1,nullptr,error,sizeof(error))!=Result::Generated)
                throw std::runtime_error("V4 midpoint failed");
            const auto alternate=sample(boxes[0].output[1]);
            if(original!=sample(boxes[0].output[0]) || original==alternate)
                throw std::runtime_error("V4 output alias or stale alternate");
            job.a+=2;job.b+=2;
            prepare(0,20*Pan,false);
            if(v4->base.process(worker.get(),&job,nullptr,error,sizeof(error))!=Result::Generated ||
               alternate!=sample(boxes[0].output[1]) || original==sample(boxes[0].output[0]))
                throw std::runtime_error("V4 primary output overwrote alternate or was stale");
            if(v4->processAt(worker.get(),&job,MaxOutputs,nullptr,error,sizeof(error))!=Result::Error)
                throw std::runtime_error("Invalid destination accepted");
            job.count=2;
            if(v4->processAt(worker.get(),&job,1,nullptr,error,sizeof(error))!=Result::Error)
                throw std::runtime_error("Multiple outputs accepted for alternate");
            std::printf("V4 midpoint effect=%u primary and alternate isolation passed\n",unsigned(effect));
        }
        advanced(*v5,worker.get());
        // Recreate the worker for a different input geometry. At 16:9 FHD the
        // existing double-FHD policy should select the same three network widths.
        worker.reset();
        worker.reset(api->create(device.Get(),Width/2,Height/2,root,boxes,error,sizeof(error)));
        if(!worker)throw std::runtime_error(error);
        Job fhd{};fhd.count=1;fhd.phase[0]=.5;fhd.strength=100;
        for(unsigned width:{480u,720u,960u}) {
            Processing settings{width};Report report{};
            fhd.a=width;fhd.b=width+1;
            prepare(0,0,false,12,Width/2,Height/2);
            if(v5->processAdvanced(worker.get(),&fhd,0,&settings,&report,error,sizeof(error))!=Result::Generated ||
               report.analysisWidth!=width)
                throw std::runtime_error("FHD analysis width mismatch");
        }
        std::printf("V5 advanced processing and UHD to FHD reset passed\n");
    }
};
} // namespace

int wmain(int argc,wchar_t** argv) {
    if(argc!=2) {
        std::fprintf(stderr,"Usage: ProviderSmoke.exe <folder containing VpFilmFi.dll>\n");
        return 2;
    }
    try {
        const auto path=std::filesystem::absolute(argv[1]);
        const auto module=LoadLibraryExW((path/L"VpFilmFi.dll").c_str(),nullptr,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!module) {
            std::fprintf(stderr,"Cannot load VpFilmFi.dll, Win32 error %lu\n",GetLastError());
            return 1;
        }
        const auto load=reinterpret_cast<LoadApi>(GetProcAddress(module,"VpFilmFiV2"));
        const auto api=load ? load() : nullptr;
        if (!api || !api->create || !api->process || !api->destroy) throw std::runtime_error("Invalid VpFilmFiV2");
        Test test;
        test.init();
        const auto load3=reinterpret_cast<LoadApi>(GetProcAddress(module,"VpFilmFiV3"));
        const auto load4=reinterpret_cast<LoadApiV4>(GetProcAddress(module,"VpFilmFiV4"));
        const auto load5=reinterpret_cast<LoadApiV5>(GetProcAddress(module,"VpFilmFiV5"));
        const auto v3=load3?load3():nullptr;
        const auto v4=load4?load4():nullptr;
        if(!v3 || !v3->process || !v4 || !v4->base.process || !v4->processAt)
            throw std::runtime_error("Missing V3 or V4 entry point");
        const auto v5=load5?load5():nullptr;
        if(!v5 || !v5->processAdvanced || !v5->v4.processAt || !v5->v4.base.create ||
           !v5->v4.base.process || !v5->v4.base.destroy)
            throw std::runtime_error("Missing V5 entry point");
        test.run(api,v3,v4,v5,path.c_str());
        return 0;
    } catch(const std::exception& e) {
        std::fprintf(stderr,"FilmFI smoke failed: %s\n",e.what());
        return 1;
    }
}
