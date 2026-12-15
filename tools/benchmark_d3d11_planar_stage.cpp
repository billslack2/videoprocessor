// Standalone hardware probe. All readbacks and synchronization are test-only.
#include <vprenderer/D3D11PlanarStage.h>
#include <algorithm>
#include <cstdio>
#include <stdexcept>
#include <vector>
#include <dxgi.h>
using Microsoft::WRL::ComPtr;
using Clock=std::chrono::steady_clock;
using Source=D3D11PlanarStage::Source;
static void Check(bool pass,const char* message) {
    if (!pass) throw std::runtime_error(message);
}
static double Elapsed(Clock::time_point from) {
    return std::chrono::duration<double,std::milli>(Clock::now()-from).count();
}
static void Report(const char* title,std::vector<double> v) {
    std::sort(v.begin(),v.end());
    Check(!v.empty(),title);
    printf("%s n=%zu median=%.4f ms p99=%.4f ms peak=%.4f ms\n",
        title,v.size(),v[v.size()/2],v[(v.size()-1)*99/100],v.back());
}
static void Verify(ID3D11Device* dev, ID3D11DeviceContext* ctx, D3D11PlanarStage& stage,
    const Source& source, int w, int h, int ch) {
    const uint8_t* expected=source.pixels;
    for (int i=0;i<2;++i) {
        D3D11_TEXTURE2D_DESC d{};
        stage.Plane(i)->GetDesc(&d);
        Check(d.Height==UINT(i?ch:h) && d.Width==UINT(i?w/2:w),"size mismatch");
        d.Usage=D3D11_USAGE_STAGING; d.CPUAccessFlags=D3D11_CPU_ACCESS_READ; d.BindFlags=0;
        ComPtr<ID3D11Texture2D> read;
        Check(SUCCEEDED(dev->CreateTexture2D(&d,nullptr,&read)),"readback texture");
        ctx->CopyResource(read.Get(),stage.Plane(i));
        D3D11_MAPPED_SUBRESOURCE m{};
        Check(SUCCEEDED(ctx->Map(read.Get(),0,D3D11_MAP_READ,0,&m)),"readback map");
        for (UINT y=0;y<d.Height;++y) {
            Check(!memcmp(expected,static_cast<uint8_t*>(m.pData)+size_t(y)*m.RowPitch,2*w),"content mismatch");
            expected+=2*w;
        }
        ctx->Unmap(read.Get(),0);
    }
}
static void Run(ID3D11Device* dev,ID3D11DeviceContext* ctx,int w,int h,int ch,int count) {
    D3D11PlanarStage stage;
    Check(stage.Start(dev,w,h,ch),"initialization");
    const size_t len=size_t(w)*2*(h+ch);
    using Pixels=std::vector<uint8_t>;
    std::vector<std::shared_ptr<Pixels>> src;
    for(int k=0;k<4;++k) {
        auto p=std::make_shared<Pixels>(len);
        for(size_t j=0;j<len;++j) (*p)[j]=uint8_t(j*7+(j>>9)+k*51);
        src.push_back(p);
    }
    auto get=[&](int i) {
        auto& data=src[i%4];
        return Source{1,static_cast<uint64_t>(i)+1,data,data->data(),len};
    };
    auto direct=[&](const Source& s) {
        ctx->UpdateSubresource(stage.Plane(0),0,nullptr,s.pixels,2*w,0);
        ctx->UpdateSubresource(stage.Plane(1),0,nullptr,s.pixels+size_t(w)*2*h,2*w,0);
    };
    auto invalid=get(0); --invalid.bytes;
    Check(!stage.Offer(invalid),"accepted truncated source");
    Check(!stage.Matches(w,h+1,ch),"accepted resized source");
    auto discarded=get(0);
    Check(stage.Offer(discarded),"initial job");
    auto other=discarded; ++other.generation;
    auto until=Clock::now()+std::chrono::seconds(2);
    while(!stage.Offer(get(1))) {
        Check(!stage.Issue(other),"wrong generation");
        Check(Clock::now()<until,"worker startup"); Sleep(1);
    }
    Check(stage.stats.stale==1 && !stage.Issue(discarded),"stale job");
    while(!stage.Issue(get(1))) {
        Check(Clock::now()<until,"warmup"); Sleep(1);
    }
    Check(!stage.Issue(get(0)) && !stage.Issue(other),"cross frame");
    auto wrong=get(1); wrong.owner=src[2];
    Check(!stage.Issue(wrong),"wrong owner");
    Verify(dev,ctx,stage,get(1),w,h,ch);
    // Simulate a conversion unavailable before admission and ready at the
    // existing slot. A duplicate offer cannot discard a pending current job.
    const auto head=get(800), next=get(801);
    Check(stage.Advance({}, {}, false),"missing conversion did not request a retry");
    Check(!stage.Advance({}, head, true),"retry requested another pass");
    Check(stage.stats.retryOffered==1 && stage.stats.retries==1,"retry missing");
    const auto staleBefore=stage.stats.stale;
    until=Clock::now()+std::chrono::seconds(2);
    while(!stage.Resident(head)) {
        stage.Advance(head,next,false);
        Check(Clock::now()<until,"head discarded during successor offer");
        Sleep(1);
    }
    Check(stage.stats.stale==staleBefore,"current source lost");
    Verify(dev,ctx,stage,head,w,h,ch);
    Check(!stage.Advance(head,next,false),"duplicate offer scheduled a retry");
    while(!stage.Issue(next)) {
        Check(Clock::now()<until,"successor handoff"); Sleep(1);
    }
    Verify(dev,ctx,stage,next,w,h,ch);
    Check(!stage.Issue(head),"replayed prior source");
    std::vector<double> upload,issue,offer,combined;
    int misses=0, warmupMisses=0;
    printf("%dx%d chroma_rows=%d\n",w,h,ch);
    for(int pass=0;pass<2;++pass) {
        auto begin=Clock::now();
        for(int n=0;n<count+20;++n) {
            if (n==20) { stage.stats.workerPeakMs=0; begin=Clock::now()-std::chrono::microseconds(16683LL*n); }
            const auto s=get(n+2);
            auto start=Clock::now();
            const auto scheduled=begin+std::chrono::microseconds(16683LL*n);
            if(!pass) direct(s);
            else stage.Offer(s);
            const double cpu=Elapsed(start);
            if(pass) {
                // Stand in for advancing to the next source at 60 Hz.
                std::this_thread::sleep_until(begin+std::chrono::microseconds(16683LL*(n+1)));
                const double lead=Elapsed(start);
                start=Clock::now();
                if(!stage.Issue(s)) {
                    if(n>=20) { ++misses; printf("fallback frame=%d start_late_ms=%.3f actual_lead_ms=%.3f\n",n,Elapsed(scheduled)-Elapsed(start)-lead,lead); }
                    else ++warmupMisses;
                    direct(s);
                }
                const double handoff=Elapsed(start);
                if(n>=20) {
                    offer.push_back(cpu);
                    issue.push_back(handoff);
                    combined.push_back(cpu+handoff);
                }
            } else if(n>=20) upload.push_back(cpu);
            // No swapchain in this probe. Submit outside measured sections.
            ctx->Flush();
            if(n==0 || n==count+19) Verify(dev,ctx,stage,s,w,h,ch);
            if(!pass) std::this_thread::sleep_until(begin+std::chrono::microseconds(16683LL*(n+1)));
        }
    }
    Report("direct",upload); Report("map_and_offer",offer); Report("issue_or_fallback",issue);
    Report("combined_render_thread",combined);
    printf("warmup_fallback=%d fallback=%d failures=%llu unavailable=%llu worker_peak_ms=%.4f\n",
        warmupMisses,misses,stage.stats.failures,stage.stats.mapMiss,stage.stats.workerPeakMs);
    Check(stage.stats.copied>1 && !stage.stats.failures,"staging unavailable");
    stage.Offer(get(777));
    stage.Stop();
    Check(!stage.Active() && !stage.Resident(get(777)),"shutdown");
}
int main() {
    try {
        ComPtr<ID3D11Device> dev;
        ComPtr<ID3D11DeviceContext> ctx;
        Check(SUCCEEDED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,0,nullptr,0,
            D3D11_SDK_VERSION,&dev,nullptr,&ctx)),"hardware D3D11");
        ComPtr<IDXGIDevice> dx; ComPtr<IDXGIAdapter> adapter;
        Check(SUCCEEDED(dev.As(&dx)) && SUCCEEDED(dx->GetAdapter(&adapter)),"adapter");
        DXGI_ADAPTER_DESC desc{}; adapter->GetDesc(&desc);
        printf("GPU %ls\n",desc.Description);
        Run(dev.Get(),ctx.Get(),642,361,181,12);
        Run(dev.Get(),ctx.Get(),3840,2160,2160,300);
        Run(dev.Get(),ctx.Get(),3840,2160,1080,150);
        Check(SUCCEEDED(dev->GetDeviceRemovedReason()),"device lost");
        puts("Pixel, pitch, handoff and lifetime checks passed.");
        return 0;
    } catch (const std::exception& e) {fprintf(stderr,"%s\n",e.what()); return 1;}
}
