// Hardware integration test for VP's real temporal scheduler and optional
// FilmFI provider. Offscreen Render + MarkSubmitted is not a DXGI presentation.
#define NOMINMAX
#include <afxwin.h>
#include <vprenderer/TemporalRenderer.h>
#include <vprenderer/VpGeometryWarmup.h>
#include <vprenderer/VpShaderCache.h>
#include <libplacebo/d3d11.h>
#include <DirectXPackedVector.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <thread>

namespace {
using Clock = std::chrono::steady_clock;
using namespace DirectX::PackedVector;
using Cue = TemporalRenderer::CueMixEvidence;
constexpr int W=3840, H=2160, Pan=25, Warm=120, Measure=48, Preroll=2;
constexpr int Sources=Warm+Measure+Preroll, Stride=W+Pan*(Sources+4);
constexpr int SampleW=384, SampleH=128, X=(W-SampleW)/2, Y=(H-SampleH)/2;
using Pixels=std::array<unsigned char,SampleW*SampleH*4>;

void require(bool ok,const char* why) { if(!ok) throw std::runtime_error(why); }
double ms(Clock::duration d) { return std::chrono::duration<double,std::milli>(d).count(); }

// Same aperiodic pan as the provider test. Upload once, change only the GPU
// source box per frame. At 60% strength the exact phase shifts are 3,6,9,12 px.
float noise(unsigned x,unsigned y,unsigned scale) {
    auto grid=[](unsigned i,unsigned j) {
        unsigned n=0x9e3779b9u*i+0x6a09e667u*j+17;
        n^=n>>16; n*=0x7feb352du; n^=n>>15;
        return float(n&65535)/65535.f;
    };
    const unsigned i=x/scale,j=y/scale;
    const float u=float(x%scale)/scale,v=float(y%scale)/scale;
    return (1-v)*((1-u)*grid(i,j)+u*grid(i+1,j))
             +v*((1-u)*grid(i,j+1)+u*grid(i+1,j+1));
}

// Use a local high-resolution waitable timer. The default Windows sleep
// granularity can exceed almost an entire display interval.
struct TestTimer {
    HANDLE timer=CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_ALL_ACCESS);
    ~TestTimer(){if(timer)CloseHandle(timer);}
    void until(Clock::time_point deadline) {
        const auto left=deadline-Clock::now();
        if(left<=Clock::duration::zero())return;
        LARGE_INTEGER delay{};
        delay.QuadPart=-(std::max)(1LL,std::chrono::duration_cast<std::chrono::nanoseconds>(left).count()/100LL);
        require(timer && SetWaitableTimer(timer,&delay,0,nullptr,nullptr,FALSE) &&
            WaitForSingleObject(timer,2000)==WAIT_OBJECT_0,"Timer failed");
    }
};

struct Fixture {
    TestTimer timer;
    double speed=1.0;
    uint64_t peakPasses=0;
    bool hdrTest=false;
    pl_log log=nullptr;
    pl_cache cache=nullptr;
    pl_d3d11 device=nullptr;
    pl_gpu gpu=nullptr;
    pl_renderer renderer=nullptr;
    pl_tex panorama=nullptr,source=nullptr,target=nullptr,sample=nullptr,secondSample=nullptr,cue=nullptr;
    pl_frame in{},out{};
    TemporalRenderer t;
    MotionConfig::Settings settings;
    std::atomic<int> errors{0};
    std::vector<XMHALF4> pixels;
    Pixels readback{};

    ~Fixture() {
        t.ShutdownFilmFi();
        t.Clear();
        if(gpu) for(auto p:{&source,&target,&panorama,&sample,&secondSample,&cue,&atlas}) pl_tex_destroy(gpu,p);
        pl_renderer_destroy(&renderer);
        pl_d3d11_destroy(&device);
        pl_cache_destroy(&cache);
        pl_log_destroy(&log);
    }
    void init() {
        pl_log_params logging{};
        logging.log_level=PL_LOG_ERR;logging.log_priv=this;
        logging.log_cb=[](void* p,pl_log_level level,const char* text) {
            if(level<=PL_LOG_ERR) { ++static_cast<Fixture*>(p)->errors;std::fprintf(stderr,"%s\n",text); }
        };
        log=pl_log_create(PL_API_VER,&logging);
        pl_d3d11_params d{};
        device=pl_d3d11_create(log,&d);
        require(device && !device->software,"Hardware D3D11 required");
        gpu=device->gpu;
        pl_cache_params cp{};
        VpShaderCache::Configure(cp);
        cache=pl_cache_create(&cp);
        pl_gpu_set_cache(gpu,cache);
        renderer=pl_renderer_create(log,gpu);
        require(renderer!=nullptr,"Renderer creation failed");
        pixels.resize(Stride*H);
        for(int y=0;y<H;++y)for(int x=0;x<Stride;++x) {
            const auto a=noise(x,y,128), b=noise(x,y,41), c=noise(x,y,13);
            const auto l=.06f+.22f*a+.30f*b+.18f*c;
            pixels[y*Stride+x]=XMHALF4(l+.18f*a,l+.18f*b,l+.18f*c,1.f);
        }
        pl_tex_params p{};
        p.w=Stride;p.h=H;p.format=pl_find_named_fmt(gpu,"rgba16f");
        require(p.format && p.format->internal_size==8,"FP16 format missing");
        p.sampleable=p.blit_src=true;
        // D3D11 can expose FP16 texture storage through a float32 host view.
        if(p.format->texel_size==16) {
            std::vector<DirectX::XMFLOAT4> full(pixels.size());
            for(size_t i=0;i<pixels.size();++i)
                DirectX::XMStoreFloat4(&full[i],XMLoadHalf4(&pixels[i]));
            p.initial_data=full.data();
            panorama=pl_tex_create(gpu,&p);
        } else {
            require(p.format->texel_size==sizeof(XMHALF4),"Unsupported host layout");
            p.initial_data=pixels.data();
            panorama=pl_tex_create(gpu,&p);
        }
        p.initial_data=nullptr;p.w=W;p.renderable=p.blit_dst=true;
        source=pl_tex_create(gpu,&p);
        p.w=64;p.h=32;
        cue=pl_tex_create(gpu,&p);
        p.w=W;p.h=H;p.format=pl_find_named_fmt(gpu,"rgba8");
        require(p.format!=nullptr,"RGBA8 missing");
        target=pl_tex_create(gpu,&p);
        p.w=SampleW;p.h=SampleH;p.host_readable=true;
        sample=pl_tex_create(gpu,&p);
        secondSample=pl_tex_create(gpu,&p);
        require(panorama && source && cue && target && sample && secondSample,"Texture allocation failed");
        const float white[]={1,1,1,1};
        pl_tex_clear(gpu,cue,white);
        in.num_planes=1;in.planes[0].texture=source;in.planes[0].components=4;
        for(int c=0;c<4;++c)in.planes[0].component_mapping[c]=c;
        in.repr=pl_color_repr_rgb;in.repr.levels=PL_COLOR_LEVELS_FULL;in.repr.alpha=PL_ALPHA_NONE;
        in.color=pl_color_space_srgb;in.crop={0,0,float(W),float(H)};
        out=in;out.planes[0].texture=target;
        // The saved wide-radius filter must not set FilmFI's delay or cadence.
        settings.smoothMotion="off";settings.mixer="mitchell_clamp";settings.deinterlace="off";
        settings.filmFi=true;settings.filmFiStrength=60;
    }
    void capture(int i,bool complete,int epoch,bool caption=false) {
        const uint64_t seq=i+1;
        t.Begin(settings,24*speed,60*speed,false,0,epoch,seq,double(i)/(24*speed),false,complete);
        require(t.FilmFiActive() && !t.skipOutput && std::abs(t.DelayMs()-2000./(24*speed))<1e-6,
                "FilmFI bypassed or exceeded its two-source buffer");
        if(i==0)require(t.HistoryDepth()==0,"History survived reset");
        if(epoch==3) {
            const float green[]={0,1,0,1};pl_tex_clear(gpu,source,green);
        } else {
            pl_tex_blit_params b{};b.src=panorama;b.dst=source;
            b.src_rc={i*Pan,0,0,i*Pan+W,H,1};pl_tex_blit(gpu,&b);
            if(caption) {
                b={};b.src=cue;b.dst=source;
                b.dst_rc={W/2-32,H/2-16,0,W/2+32,H/2+16,1};pl_tex_blit(gpu,&b);
            }
        }
        if(complete) {
            require(t.CaptureCompleteComposition(gpu,in,seq,caption),"Complete capture failed");
            Cue proof{};proof.contextFingerprint=epoch;
            proof.status=caption ? Cue::Status::Present : Cue::Status::ConfirmedAbsent;
            if(caption) {
                proof.cue=1;proof.glyphFingerprint=2;proof.placementFingerprint=3;
                proof.captionBounds={W/2-32,H/2-16,W/2+32,H/2+16};
            }
            require(t.AnnotateCueMixEvidence(seq,proof),"Cue annotation failed");
        } else require(t.Capture(gpu,in,seq),"Source capture failed");
        require(t.HistoryDepth()<=8 && t.HasCurrentFrame(seq),"History lost the current source");
    }
    void draw(double pts,int tick,int epoch) {
        t.outputPts=pts;
        const uint64_t floor=1+tick*2/5;
        require(std::abs(pts-tick/(60*speed))<1e-7 && t.SelectedPacketSequence()==floor,"Grid or source skipped");
        auto params=hdrTest?pl_render_default_params:pl_render_fast_params;
        DeadlineDispatchTrace trace;
        if(hdrTest) {
            params.deband_params=nullptr;
            params.peak_detect_params=&pl_peak_detect_high_quality_params;
            params.info_callback=DeadlineDispatchTrace::Observe;
            params.info_priv=&trace;
        }
        require(t.Render(renderer,in,out,params,epoch,hdrTest?&trace:nullptr),"Render failed");
        require(!trace.peakUnknown && trace.peakCount<=1,"Extra or unattributed HDR peak dispatch");
        peakPasses+=trace.peakCount;
        t.MarkSubmitted();
        RendererHdrStatus hdr{};
        require(t.HdrStatusSnapshot(hdr) && hdr.sourceSequence==floor && t.SelectedPacketSequence()==floor,
                "Output no longer belongs to the selected source");
        pl_gpu_flush(gpu);
    }
    void saveCenter(bool second=false) {
        pl_tex_blit_params b{};b.src=target;b.dst=second?secondSample:sample;b.src_rc={X,Y,0,X+SampleW,Y+SampleH,1};
        pl_tex_blit(gpu,&b);
    }
    void read(bool second=false) {
        pl_tex_transfer_params x{};x.tex=second?secondSample:sample;x.ptr=readback.data();
        require(pl_tex_download(gpu,&x),"Readback failed");
    }
    void verifyMotion(int tick) {
        read();
        const int start=Pan*(tick*2/5),expected=3*((tick*2)%5);
        std::array<double,Pan+1> errorsByShift{};
        for(int y=0;y<SampleH;++y)for(int x=0;x<SampleW;++x) {
            const auto* p=&pixels[(Y+y)*Stride+X+x+start];
            const double actual=readback[4*(y*SampleW+x)+1]/255.;
            for(int offset=0;offset<=Pan;++offset)
                errorsByShift[offset]+=std::abs(actual-XMConvertHalfToFloat(p[offset].y));
        }
        const auto best=int(std::min_element(errorsByShift.begin(),errorsByShift.end())-errorsByShift.begin());
        std::printf("tick=%d pan_px=%d expected=%d MAE(target,A,B)=%.5f,%.5f,%.5f\n",tick,best,expected,
            errorsByShift[expected]/(SampleW*SampleH),errorsByShift[0]/(SampleW*SampleH),errorsByShift[Pan]/(SampleW*SampleH));
        require(expected>0 && std::abs(best-expected)<=2 &&
            errorsByShift[expected]<std::min(errorsByShift.front(),errorsByShift.back()),"Wrong motion in generated output");
    }
    void checkStartupPrograms() {
        pl_frame src{},dst{};
        src.repr.sys=PL_COLOR_SYSTEM_BT_2020_NC;
        src.repr.alpha=PL_ALPHA_NONE;
        src.repr.levels=PL_COLOR_LEVELS_LIMITED;
        src.repr.bits.sample_depth=16;src.repr.bits.color_depth=10;src.repr.bits.bit_shift=6;
        src.color=pl_color_space_hdr10;
        dst.repr=out.repr;dst.color=out.color;
        auto params=pl_render_default_params;
        params.dynamic_constants=true;
        params.peak_detect_params=&pl_peak_detect_high_quality_params;
        const auto plan=VpGeometryWarmup::Build(W,H,W,H,2.35);
        for(int pass=0;pass<2;++pass) {
            int draws=0;
            const bool ok=VpGeometryWarmup::Run(gpu,log,cache,plan,W,H,W,H,false,
                "rgba8",src,dst,params,[&](const char* name,bool success,double ms,int added,double) {
                    if(std::string(name).find("filmfi_")==0 && success) {
                        ++draws;
                        std::printf("warmup=%s pass=%d draw_ms=%.3f added=%d\n",name,pass,ms,added);
                    }
                },nullptr,0.,2.35,false,0,&TemporalRenderer::WarmFilmFi);
            require(ok && draws==3 && !t.HistoryDepth() && !t.ProcessingSnapshot().sourceRenders,
                    "Synthetic FilmFI startup passes failed or leaked into live state");
        }
        dst.repr.bits.sample_depth=dst.repr.bits.color_depth=10;
        dst.color.primaries=PL_COLOR_PRIM_BT_2020;
        dst.color.transfer=PL_COLOR_TRC_GAMMA24;
        dst.color.hdr.max_luma=79.f;
        dst.color.hdr.min_luma=.005f;
        auto mapping=pl_color_map_default_params;
        mapping.contrast_recovery=.10f;
        params.color_map_params=&mapping;
        for(int pass=0;pass<2;++pass) {
            const int initial=pl_cache_objects(cache);
            for(int v=1;v<=4;++v) {
                int draws=0;
                const bool ok=VpGeometryWarmup::Run(gpu,log,cache,plan,W,H,W,H,false,
                    "rgb10a2",src,dst,params,[&](const char* name,bool success,double,int,double) {
                        if(success && std::string(name).find("filmfi_")==0)++draws;
                    },nullptr,0.,2.35,false,v,&TemporalRenderer::WarmFilmFi);
                require(ok && draws==5 && !t.HistoryDepth() && !t.ProcessingSnapshot().sourceRenders,
                        "HDR mastering or fade preparation failed or leaked into live state");
            }
            const int added=pl_cache_objects(cache)-initial;
            std::printf("warmup=filmfi_hdr pass=%d added=%d\n",pass,added);
            require(!pass || !added,"FilmFI prepared HDR programs were not reusable");
        }
    }
    void run(bool complete,bool hdr=false) {
        hdrTest=hdr;
        speed=hdr?1000./1001.:1.;
        in.color=hdr?pl_color_space_hdr10:pl_color_space_srgb;
        const int epoch=hdr?4:complete?2:1;
        uint64_t priorPeaks=0;
        auto warmParams=hdr?pl_render_default_params:pl_render_fast_params;
        if(hdr) {
            warmParams.deband_params=nullptr;
            warmParams.peak_detect_params=&pl_peak_detect_high_quality_params;
        }
        const auto prior=t.ProcessingSnapshot();
        const float black[]={0.f,0.f,0.f,1.f};
        pl_tex_clear(gpu,source,black);
        require(TemporalRenderer::WarmFilmFi(gpu,renderer,in,out,warmParams),"FP16 startup warmup failed");
        require(t.ProcessingSnapshot().sourceRenders==prior.sourceRenders,"Warmup contaminated live statistics");
        const auto origin=Clock::now();
        int tick=0,sampleTick=-1,distinct=0;
        uint64_t lastSource=0;
        double renderMax=0,captureMax=0,activeMax=0,gapMax=0;
        Clock::time_point previous{};
        TemporalRenderer::ProcessingStatistics before{};
        for(int i=0;i<Sources;++i) {
            const bool settled=i>=Warm+Preroll;
            timer.until(origin+std::chrono::microseconds(int64_t(i*1000000./(24*speed))));
            if(i==Warm+Preroll) {
                before=t.ProcessingSnapshot();priorPeaks=peakPasses;
                t.TakeFilmFiPeak();t.TakeFilmFiWorkerWindow();
            }
            const auto start=Clock::now();
            capture(i,complete,epoch);
            double captureMs=ms(Clock::now()-start);
            if(i<Preroll)continue;
            if(settled)captureMax=std::max(captureMax,captureMs);
            for(double pts:t.outputs) {
                timer.until(origin+std::chrono::microseconds(int64_t((tick+5)*1000000./(60*speed))));
                const auto generated=t.ProcessingSnapshot().filmFiGenerated;
                const auto begin=Clock::now();
                draw(pts,tick,epoch);
                const auto end=Clock::now();
                if(settled) {
                    const auto current=t.SelectedPacketSequence();
                    if(current!=lastSource) { ++distinct;lastSource=current; }
                    renderMax=std::max(renderMax,ms(end-begin));
                    activeMax=std::max(activeMax,captureMs+ms(end-begin));
                    if(previous!=Clock::time_point{})gapMax=std::max(gapMax,ms(end-previous));
                    previous=end;
                    if(t.ProcessingSnapshot().filmFiGenerated>generated) {
                        require(tick%5!=0,"Original incorrectly classified as generated");
                        if(sampleTick<0) { saveCenter(); sampleTick=tick; }
                    }
                }
                ++tick;captureMs=0;
            }
        }
        const auto after=t.ProcessingSnapshot();
        const auto draws=after.outputRenders-before.outputRenders;
        const auto inputs=after.sourceRenders-before.sourceRenders;
        const auto generated=after.filmFiGenerated-before.filmFiGenerated;
        const auto queued=after.filmFiQueued-before.filmFiQueued;
        const auto fallback=after.filmFiFallback-before.filmFiFallback;
        const auto originals=after.filmFiOriginal-before.filmFiOriginal;
        std::printf("smooth_motion=off mixer=mitchell_clamp complete=%d settled_sources=%d processed=%llu outputs=%llu queued=%llu generated=%llu "
            "fallback=%llu original=%llu max_cpu_ms(capture,render,combined)=%.3f,%.3f,%.3f "
            "max_offscreen_draw_gap_ms=%.3f status=%s\n",int(complete),distinct,inputs,draws,queued,generated,
            fallback,originals,captureMax,renderMax,activeMax,gapMax,t.FilmFiStatus());
        require(tick==(Warm+Measure)*5/2 && draws==120 && distinct==48,"Bad source or output cadence");
        require(inputs>=Measure-2 && inputs<=Measure+2,"Processing did not stay at input cadence");
        require(originals==24 && generated+fallback==96,"Invalid 24 to 60 phase counts");
        require(after.filmFiReasons.Total()==after.filmFiFallback,"Missing FilmFI fallback classification");
        require(after.filmFiFreshSurfaces==before.filmFiFreshSurfaces &&
                after.filmFiRecycledSurfaces-before.filmFiRecycledSurfaces==Measure,
                "Steady UHD processing failed to recycle one surface per source");
        const auto worker=t.TakeFilmFiWorkerWindow();
        const auto peak=t.TakeFilmFiPeak();
        require(worker.jobs && worker.totalUs>=worker.processUs && worker.totalUs>=worker.fenceUs &&
                peak.selected && peak.totalMs>0.,"FilmFI timing diagnostics missing");
        std::printf("recycled=%llu new_surfaces=%llu jobs=%u fence_peak_us=%u process_peak_us=%u worker_peak_us=%u peak_selected=%llu peak_processed=%llu draw_peak_ms=%.3f\n",
            after.filmFiRecycledSurfaces-before.filmFiRecycledSurfaces,after.filmFiFreshSurfaces-before.filmFiFreshSurfaces,
            worker.jobs,worker.fenceUs,worker.processUs,worker.totalUs,peak.selected,peak.processed,peak.totalMs);
        require(queued>0 && generated>0 && generated<=96 && sampleTick>=0,"No genuine intermediate frames");
        if(hdr) {
            std::printf("23.976 -> 59.94 HDR peak dispatches=%llu\n",peakPasses-priorPeaks);
            require(peakPasses-priorPeaks==inputs,"HDR peak work exceeded source cadence or was skipped");
        } else verifyMotion(sampleTick);
    }
    // Anchors pan at ten pixels per output tick. Offset the real intervening
    // images by six pixels so each phase, the original and their blend differ.
    static constexpr int SportsPan=10, BOffset=6, SportsWarm=306, SportsMeasure=120;
    static constexpr int SettledEnd=SportsWarm+SportsMeasure, Sports20Delay=3;
    static_assert(W+SportsPan*(SettledEnd+5+Sports20Delay)+BOffset<=Stride);
    void verifySportsPixels(int tick,int stride,int strength,bool caption) {
        const int phase=tick%stride;
        read(phase==2);
        const int base=(tick-phase)*SportsPan;
        double err[6]{};int count=0;
        const double amount=strength/100.;
        for(int y=0;y<SampleH;++y)for(int x=0;x<SampleW;++x) {
            const auto* p=&pixels[(Y+y)*Stride+X+x+base];
            const double actual=readback[4*(y*SampleW+x)+1]/255.;
            if(caption && x>=SampleW/2-32 && x<SampleW/2+32 && y>=SampleH/2-16 && y<SampleH/2+16) {
                require(actual>.98,"Protected B lost its caption");
                continue;
            }
            const double a=XMConvertHalfToFloat(p[0].y), c=XMConvertHalfToFloat(p[stride*SportsPan].y);
            const double mid=XMConvertHalfToFloat(p[phase*SportsPan].y);
            const double b=XMConvertHalfToFloat(p[phase*SportsPan+BOffset].y);
            const double other=XMConvertHalfToFloat(p[(stride-phase)*SportsPan].y);
            const double targets[]={b+amount*(mid-b),a,b,c,mid,b+amount*(other-b)};
            for(int j=0;j<6;++j)err[j]+=std::abs(actual-targets[j]);
            ++count;
        }
        for(double& e:err)e/=count;
        std::printf("sports_tick=%d phase=%d/%d influence=%d protected=%d "
            "MAE(target,A,original,end,generated,other_phase)=%.5f,%.5f,%.5f,%.5f,%.5f,%.5f\n",
            tick,phase,stride,strength,int(caption),err[0],err[1],err[2],err[3],err[4],err[5]);
        require(err[0]<err[1] && err[0]<err[3],"Sports reproduced an anchor instead of B");
        if(caption)require(err[0]<.004 && err[0]<err[4],"Protected output did not use exact B");
        else require(err[0]<err[2] && (strength==100 || err[0]<err[4]) &&
                     (stride!=3 || err[0]<err[5]),"Sports phase or original blend incorrect");
    }
    void verifyExposure(int tick) {
        // 20-pixel motion between anchors gives +/-2.5 pixels for the
        // two side samples. Compare against sharp output at the same time.
        read(tick%2==0);
        double exposure=0,sharp=0;
        for(int y=0;y<SampleH;++y)for(int x=0;x<SampleW;++x) {
            const auto* p=&pixels[(Y+y)*Stride+X+x+tick*SportsPan];
            const auto at=[&](int distance){return XMConvertHalfToFloat(p[distance].y);};
            const double expected=.5*at(0)+.125*(at(-3)+at(-2)+at(2)+at(3));
            const double actual=readback[4*(y*SampleW+x)+1]/255.;
            exposure+=std::abs(actual-expected);
            sharp+=std::abs(actual-at(0));
        }
        std::printf("exposure_tick=%d MAE(exposure,sharp)=%.6f,%.6f\n",tick,
            exposure/(SampleW*SampleH),sharp/(SampleW*SampleH));
        require(exposure<sharp*.85 && exposure/(SampleW*SampleH)<.004,"Subframe exposure absent or shifted");
    }
    // Counter-moving orange ball and a fixed two-tone graphic, over the
    // existing 4K pan. Upload the test tiles once, outside the timed loop.
    static_assert(SettledEnd+6<=432 && SampleW==384 && SampleH==128);
    pl_tex atlas=nullptr;
    static constexpr int tileW=16*SampleW;
    static int bx(int i){return 78+int(13*((i+5)%18));}
    static int by(int i){const int n=(i+5)%18-9;return 48+n*n/2;}
    static bool onBall(int x,int y,int i) {
        const int dx=x-bx(i),dy=y-by(i);
        return dx*dx+dy*dy<=8*8;
    }
    static bool clockArea(int x,int y){return x>=70 && x<294 && y>=97 && y<121;}
    XMHALF4 scene(int x,int y,int i) {
        if(onBall(x,y,i))return XMHALF4(.99f,.24f,.03f,1.f);
        if(clockArea(x,y)) {
            const float l=(x%12<4 && y>101 && y<117)?.96f:.035f;
            return XMHALF4(l,l,l,1.f);
        }
        return pixels[(Y+y)*Stride+X+x+i*SportsPan];
    }
    void makeAtlas(){
        pl_tex_params p{};p.format=source->params.format;p.w=tileW;p.h=27*SampleH;p.blit_src=true;p.sampleable=true;
        std::vector<XMHALF4> half(p.w*p.h);
        for(int i=0;i<432;i++)for(int y=0;y<SampleH;y++)for(int x=0;x<SampleW;x++)
            half[(i/16*SampleH+y)*p.w+i%16*SampleW+x]=scene(x,y,i);
        std::vector<DirectX::XMFLOAT4> full;
        if(p.format->texel_size==16) {
            full.resize(half.size());
            for(size_t i=0;i<half.size();++i)DirectX::XMStoreFloat4(&full[i],XMLoadHalf4(&half[i]));
            p.initial_data=full.data();
        }else p.initial_data=half.data();
        atlas=pl_tex_create(gpu,&p);
        require(atlas!=nullptr,"shot texture");
    }
    void checkShot(int tick){
        read(tick%2==0);
        double rgb[4]={};int count[4]={},found=0,ghost=0;
        double sx=0,sy=0;
        for(int y=0;y<SampleH;y++)for(int x=0;x<SampleW;x++) {
            auto p=scene(x,y,tick);auto q=&readback[4*(y*SampleW+x)];
            const bool actual=q[0]>210 && q[1]<110 && q[2]<65;
            const bool real=onBall(x,y,tick);
            if(actual){sx+=x;sy+=y;++found;if(!real)++ghost;}
            const int bin=real?0:clockArea(x,y)?1:(std::abs(x-bx(tick))<28 && std::abs(y-by(tick))<16)?2:3;
            rgb[bin]+=(std::abs(q[0]-XMConvertHalfToFloat(p.x)*255)+std::abs(q[1]-XMConvertHalfToFloat(p.y)*255)+std::abs(q[2]-XMConvertHalfToFloat(p.z)*255))/3;
            count[bin]++;
        }
        const double dist=std::hypot(sx/(std::max)(1,found)-bx(tick),sy/(std::max)(1,found)-by(tick));
        std::printf("shot=%s tick=%d ball_pixels=%d/%d orange_outside=%d centroid_error_px=%.3f mean_absolute_delta_8bit(ball,score,near,pan)=%.2f,%.2f,%.2f,%.2f\n",
          settings.SportsEffect().c_str(),tick,found,count[0],ghost,dist,rgb[0]/count[0],rgb[1]/count[1],rgb[2]/count[2],rgb[3]/count[3]);
        require(found>count[0]*.9 && dist<1. && ghost<10 && rgb[1]/count[1]<(MotionConfig::NativeVariant(settings.filmFiSportsMode)?1.:3.),"lost ball, trail or damaged score");
    }
    void verifyNative(int tick,int strength,bool caption,double expected=-1.) {
        read(tick%2==0);
        double sharp=0,exposed=0,slope=0,energy=0;
        static_assert(SportsPan==10,"Reference offsets require the 10px pan");
        const bool five=settings.FiveSamples(),adaptive=settings.AdaptiveExposure();
        const double amount=expected>=0.?expected:strength*(adaptive || settings.filmFiSportsMode=="native_ultra"?.0065:.005);
        double wrong=0;
        for(int y=0;y<SampleH;++y)for(int x=0;x<SampleW;++x) {
            const double actual=readback[4*(y*SampleW+x)+1]/255.;
            if(caption && x>=SampleW/2-32 && x<SampleW/2+32 && y>=SampleH/2-16 && y<SampleH/2+16) {
                require(actual>.98,"Native 60 lost a protected cue");
                continue;
            }
            const auto* p=&pixels[(Y+y)*Stride+X+x+tick*SportsPan];
            const double center=XMConvertHalfToFloat(p->y);
            auto channel=[&](int i){return double(XMConvertHalfToFloat(p[i].y));};
            const double midpoint=.5*(channel(-5)+channel(5))-center;
            const double quarters=.125*(channel(-8)+channel(-7)+channel(-3)+channel(-2)+
                                         channel(2)+channel(3)+channel(7)+channel(8))-center;
            const double d=five?quarters:midpoint;
            wrong+=std::abs(actual-center-amount*(five?midpoint:quarters));
            sharp+=std::abs(actual-center);
            exposed+=std::abs(actual-center-amount*d);
            slope+=(actual-center)*d;
            energy+=d*d;
        }
        const double measured=slope/energy;
        std::printf("native_tick=%d protected=%d weight_expected=%.3f measured=%.3f MAE(exposure,sharp)=%.6f,%.6f\n",
            tick,int(caption),amount,measured,exposed/(SampleW*SampleH),sharp/(SampleW*SampleH));
        std::printf("native_variant=%s alternate_mae=%.6f\n",settings.SportsEffect().c_str(),wrong/(SampleW*SampleH));
        if(!caption && strength==100)require(exposed<wrong,"Native sample locations wrong");
        require(exposed/(SampleW*SampleH)<.003 && std::abs(measured-amount)<(adaptive?.10:.035) &&
            (caption || (amount==0.?sharp/(SampleW*SampleH)<.002:exposed<sharp)),"Wrong Native 60 samples, exposure or strength");
    }
    void runSports(double hz,int strength,int epoch,int fps=30,const std::string& effect="standard",bool advanced=false) {
        // One uninterrupted source, switching from a preset to direct
        // processing and back at the same cadence and strength. Check weights
        // independently of the renderer's own NativeSideWeight calculation.
        struct Edit {const char *key,*value;bool five,camera;double share;};
        constexpr Edit edits[]={
            {nullptr,nullptr,true,false,.50},
            {"filmfi_limit","65",true,false,.65},
            {"filmfi_camera","on",true,true,.65},
            {"filmfi_sensitivity","50",true,true,.65},
            {"filmfi_samples","3",false,true,.65},
            {nullptr,nullptr,true,false,.50}
        };
        constexpr int stages=int(sizeof(edits)/sizeof(edits[0]));
        static_assert(SportsMeasure%stages==0);
        constexpr int period=SportsMeasure/stages;
        bool checked[stages]{};
        settings.filmFiSportsMode=effect;
        const bool native=fps==60;
        const bool dual=native || effect=="subframe" || effect=="pan";
        // For native, check even and odd output ticks independently.
        const int stride=native?2:60/fps,delay=fps==20?Sports20Delay:Preroll;
        const int firstCaption=SettledEnd+stride+1,lastCaption=firstCaption+stride-2;
        settings.filmFiSports=true;
        settings.filmFiSportsFps=fps;
        settings.filmFiStrength=strength;
        in.color=pl_color_space_srgb;
        const auto origin=Clock::now();
        Clock::time_point previous{};
        int sampleTick[3]={-1,-1,-1},phaseHits[3]{},overBudget=0;
        double maxCapture=0,maxDraw=0,maxCombined=0,maxGap=0;
        TemporalRenderer::ProcessingStatistics before{};
        for(int i=0;i<=lastCaption+delay;++i) {
            const int tick=i-delay;
            const bool settled=tick>=SportsWarm && tick<SettledEnd;
            const int stage=advanced && settled?(tick-SportsWarm)/period:-1;
            const bool edit=stage>=0 && (tick-SportsWarm)%period==0;
            if(edit) {
                const auto& e=edits[stage];
                if(stage==1) {
                    // Copy the effective centered pattern before removing the
                    // preset. The renderer must not throw away either neighbor.
                    require(settings.SetAdvanced("filmfi_samples","5") &&
                        settings.SetAdvanced("filmfi_graphics","normal") &&
                        settings.SetProcessing("60","single"),"Cannot enter direct processing");
                }
                if(e.key)require(settings.SetAdvanced(e.key,e.value),"Rejected native override");
                else if(stage)settings.BeginMotionProfile();
                require(settings.FiveSamples()==e.five && settings.AdaptiveExposure()==e.camera &&
                    settings.filmFiStrength==100 && settings.DirectProcessing()==bool(e.key) &&
                    settings.filmFiSportsMode==(e.key?"standard":"native_five") &&
                    settings.AdvancedFingerprint().empty()==(!e.key),"Wrong effective native settings");
                std::printf("advanced_step=%d key=%s value=%s samples=%d camera=%d share=%.2f\n",
                    stage,e.key?e.key:"preset",e.value?e.value:"default",e.five?5:3,int(e.camera),e.share);
            }
            timer.until(origin+std::chrono::microseconds(int64_t(i*1000000./hz)));
            if(tick==SportsWarm) {
                before=t.ProcessingSnapshot();
                t.TakeFilmFiPeak();t.TakeFilmFiWorkerWindow();
            }
            const auto prior=t.ProcessingSnapshot();
            const auto start=Clock::now();
            const uint64_t seq=i+1;
            t.Begin(settings,hz,hz,false,0,epoch,seq,i/hz,false,true);
            require(t.FilmFiActive() && std::abs(t.DelayMs()-1000.*delay/hz)<1e-6,"Sports bypass or wrong delay");
            if(!i)require(!t.HistoryDepth(),"Sports history crossed a source reset");
            pl_tex_blit_params b{};b.src=panorama;b.dst=source;
            const int pan=i*SportsPan+(!native && i%stride?BOffset:0);
            b.src_rc={pan,0,0,pan+W,H,1};pl_tex_blit(gpu,&b);
            if(atlas) {
                b={};b.src=atlas;b.dst=source;
                const int ax=i%16*SampleW,ay=i/16*SampleH;
                b.src_rc={ax,ay,0,ax+SampleW,ay+SampleH,1};
                b.dst_rc={X,Y,0,X+SampleW,Y+SampleH,1};
                pl_tex_blit(gpu,&b);
            }
            const bool caption=i>=firstCaption && i<=lastCaption;
            if(caption) {
                b={};b.src=cue;b.dst=source;
                b.dst_rc={W/2-32,H/2-16,0,W/2+32,H/2+16,1};pl_tex_blit(gpu,&b);
            }
            require(t.CaptureCompleteComposition(gpu,in,seq,caption),"Sports capture failed");
            Cue proof{};proof.contextFingerprint=epoch;
            // The full-height 59.94 path only proves mixing safety. Exercise
            // the independent bar-absence contract at exact 60 Hz as well.
            proof.status=caption?Cue::Status::Present:
                (native && hz<60.0?Cue::Status::MixClear:Cue::Status::ConfirmedAbsent);
            if(caption) {
                proof.cue=1;proof.glyphFingerprint=2;proof.placementFingerprint=3;
                proof.captionBounds={W/2-32,H/2-16,W/2+32,H/2+16};
            }
            require(t.AnnotateCueMixEvidence(seq,proof) && t.HasCurrentFrame(seq) && t.HistoryDepth()<=8,
                "Sports lost its current input or cue");
            if(tick<0)continue;
            require(!t.skipOutput && t.outputs.size()==1 && std::abs(t.outputs.front()-tick/hz)<1e-7,
                "Sports lost the 1:1 output grid");
            t.outputPts=t.outputs.front();
            const uint64_t selected=tick+1;
            require(t.SelectedPacketSequence()==selected,"Sports skipped an input");
            const auto drawStart=Clock::now();
            auto params=pl_render_fast_params;
            require(t.Render(renderer,in,out,params,epoch,nullptr),"Sports draw failed");
            t.MarkSubmitted();
            pl_gpu_flush(gpu);
            const auto end=Clock::now();
            RendererHdrStatus hdr{};
            require(t.HdrStatusSnapshot(hdr) && hdr.sourceSequence==selected &&
                    t.SelectedPacketSequence()==selected && std::abs(t.SelectedPacketPts()-tick/hz)<1e-7,
                    "Sports lost the selected source or timestamp");
            const auto after=t.ProcessingSnapshot();
            const auto generated=after.filmFiGenerated-prior.filmFiGenerated;
            const auto fallback=after.filmFiFallback-prior.filmFiFallback;
            const auto original=after.filmFiOriginal-prior.filmFiOriginal;
            const int phase=tick%stride;
            require(original==((phase||dual)?0u:1u) && generated+fallback==((phase||dual)?1u:0u) &&
                    after.outputRenders==prior.outputRenders+1,"Sports output parity or accounting error");
            const auto renders=after.sourceRenders-prior.sourceRenders;
            require(renders<=2 && (!settled || renders==1),"Sports exceeded one settled source render per tick");
            if(settled) {
                maxCapture=std::max(maxCapture,ms(drawStart-start));
                maxDraw=std::max(maxDraw,ms(end-drawStart));
                maxCombined=std::max(maxCombined,ms(end-start));
                if(ms(end-start)>1000./hz)++overBudget;
                if(previous!=Clock::time_point{})maxGap=std::max(maxGap,ms(end-previous));
                previous=end;
                if(generated && !phaseHits[phase]++ && !advanced) {
                    saveCenter(phase==2 || phase==0);
                    sampleTick[phase]=tick;
                }
                // A blend-limit edit can reuse the same worker results. A
                // camera, sensitivity or sample change must reject both old
                // neighbors and immediately submit this center unmodified.
                // Synchronous pixel checks make --advanced a correctness run.
                if(advanced && edit && stage>=2) {
                    require(fallback && !generated,"Stale native result at processing switch");
                    saveCenter(tick%2==0);
                    verifyNative(tick,0,false,0.);
                } else if(advanced && generated && !checked[stage]) {
                    saveCenter(tick%2==0);
                    verifyNative(tick,strength,false,edits[stage].share);
                    checked[stage]=true;
                }
            }
            if(tick==SettledEnd-1) {
                const auto worker=t.TakeFilmFiWorkerWindow();
                const auto peak=t.TakeFilmFiPeak();
                const auto& f=after.filmFiReasons;
                const auto& old=before.filmFiReasons;
                std::printf("sports_hz=%.6f strength=%d anchor_fps=%d phase1_hits=%d phase2_hits=%d "
                    "settled_sources=%d processed=%llu outputs=%llu "
                    "original=%llu queued=%llu generated=%llu fallback=%llu pending=%llu policy=%llu "
                    "max_cpu_ms(capture,draw,combined)=%.3f,%.3f,%.3f over_budget=%d max_offscreen_gap_ms=%.3f "
                    "jobs=%u fence_peak_us=%u process_peak_us=%u worker_peak_us=%u draw_peak_ms=%.3f status=%s\n",
                    hz,strength,fps,phaseHits[1],phaseHits[2],SportsMeasure,
                    after.sourceRenders-before.sourceRenders,after.outputRenders-before.outputRenders,
                    after.filmFiOriginal-before.filmFiOriginal,after.filmFiQueued-before.filmFiQueued,
                    after.filmFiGenerated-before.filmFiGenerated,after.filmFiFallback-before.filmFiFallback,
                    f.pending-old.pending,f.policy-old.policy,maxCapture,maxDraw,maxCombined,overBudget,maxGap,
                    worker.jobs,worker.fenceUs,worker.processUs,worker.totalUs,peak.totalMs,t.FilmFiStatus());
                require(worker.jobs && f.Total()==after.filmFiFallback,"No Sports work or unclassified fallback");
                std::printf("effect=%s endpoints=%d width=%u exposure_pairs=%u max_pan_px=%.3f\n",
                    effect.c_str(),phaseHits[0],worker.width,worker.subframePairs,worker.maxCorrection);
                if(dual)require(phaseHits[0]>0 && phaseHits[1]>0,"Missing effect phase");
                if(native) {
                    const auto n=after.nativeBlends-before.nativeBlends;
                    const auto kept=after.nativeFallbacks-before.nativeFallbacks;
                    std::printf("native60_blended=%llu passthrough=%llu adjacent_pairs=%llu\n",
                        n,kept,after.nativePairs-before.nativePairs);
                    require(n+kept==SportsMeasure && n==after.filmFiGenerated-before.filmFiGenerated,
                        "Native 60 lost a real center");
                    if(advanced) {
                        for(bool hit:checked)require(hit,"A native edit never produced a verified blend");
                    } else for(int sample: {sampleTick[0],sampleTick[1]}) {
                        if(atlas)checkShot(sample);
                        else verifyNative(sample,strength,false);
                    }
                    std::fflush(stdout);
                }
                if(effect=="adaptive")require(worker.width==960,"Adaptive missed detailed network");
                if(effect=="subframe") {
                    require(worker.subframePairs>0,"Subframe jobs absent");
                    verifyExposure(sampleTick[0]);
                    verifyExposure(sampleTick[1]);
                }
                // Separate samples avoid CPU readback between the two outputs.
                if(!advanced)for(int j=1;j<stride;++j) {
                    require(sampleTick[j]>=0,"No generated output at a required Sports phase");
                    if(!native && effect!="subframe")verifySportsPixels(sampleTick[j],stride,strength,false);
                }
            }
            if(tick>=firstCaption) {
                require(fallback && after.filmFiReasons.protectedCue==prior.filmFiReasons.protectedCue+1 &&
                        t.LastSubtitleSequence()==selected,"Sports failed to protect B");
                saveCenter(phase==2);
                if(atlas) {
                    read(false);
                    for(int y=SampleH/2-16;y<SampleH/2+16;++y)
                        for(int x=SampleW/2-32;x<SampleW/2+32;++x)
                            require(readback[4*(y*SampleW+x)+1]>250,"Missing protected shot caption");
                } else if(native)verifyNative(tick,0,true);
                else verifySportsPixels(tick,stride,0,true);
            }
        }
    }
    // Force the same one-input trim, then a second trim before both retained
    // centers are shown. An independent later trim straddles a composed cue
    // and a frame whose preparation is pending. Readbacks are outside the
    // throughput samples in runSports.
    void checkNativeRecovery(bool complete,int epoch) {
        const double hz=60000./1001.;
        settings.filmFiSports=true;settings.filmFiSportsFps=60;
        settings.filmFiSportsMode=complete?"native_five_adaptive":"native_ultra";
        settings.filmFiStrength=100;
        in.color=pl_color_space_srgb;
        const uint64_t ids[]={1,2,3,4,5,6,7,8,10,13,14,15,16,17,18,19,20,22,23,24,25};
        constexpr size_t count=sizeof(ids)/sizeof(ids[0]);
        const auto before=t.ProcessingSnapshot();
        for(size_t i=0;i<count;++i) {
            const auto seq=ids[i];
            const bool pending=complete && seq==22;
            const bool caption=complete && seq==20;
            t.Begin(settings,hz,hz,false,0,epoch,seq,seq/hz,false,complete,false,
                EOTF::SDR,ColorSpace::REC_709,pending);
            require(t.FilmFiActive() && t.outputs.size()==1 && !t.skipOutput,
                "Native recovery changed output cadence");
            const unsigned value=unsigned(seq%6)+1;
            const float color[]={float(value&1),float((value>>1)&1),float((value>>2)&1),1};
            pl_tex_clear(gpu,source,color);
            if(caption) {
                pl_tex_blit_params b{};b.src=cue;b.dst=source;
                b.dst_rc={W/2-32,H/2-16,0,W/2+32,H/2+16,1};pl_tex_blit(gpu,&b);
            }
            if(!complete || pending) require(t.Capture(gpu,in,seq),"Native raw capture");
            else require(t.CaptureCompleteComposition(gpu,in,seq,caption),"Native composed capture");
            if(complete) {
                Cue evidence{};evidence.contextFingerprint=epoch;
                evidence.status=caption?Cue::Status::Present:Cue::Status::ConfirmedAbsent;
                if(caption) {
                    evidence.cue=1;evidence.glyphFingerprint=2;evidence.placementFingerprint=3;
                    evidence.captionBounds={W/2-32,H/2-16,W/2+32,H/2+16};
                }
                require(t.AnnotateCueMixEvidence(seq,evidence),"Native cue evidence lost");
            }
            if(i && seq!=ids[i-1]+1)
                require(t.HistoryDepth()>=3 && !t.FilmFiPair(t.HistoryDepth()-2,in),
                    "Gap accepted as a valid neighbor pair");
            if(i<2)continue;
            const auto center=ids[i-2];
            require(t.SelectedPacketSequence()==center && std::abs(t.SelectedPacketPts()-center/hz)<1e-7 &&
                t.CompleteCompositionSelected()==(complete && center!=22),"Wrong retained source, PTS or kind");
            const auto prior=t.ProcessingSnapshot();
            auto params=pl_render_fast_params;
            require(t.Render(renderer,in,out,params,epoch),"Native recovery draw failed");
            t.MarkSubmitted();
            RendererHdrStatus hdr{};
            require(t.HdrStatusSnapshot(hdr) && hdr.sourceSequence==center &&
                t.LastSubtitleSequence()==(complete && center==20?center:0),"Stale metadata after trim");
            const auto after=t.ProcessingSnapshot();
            require(after.outputRenders==prior.outputRenders+1 && after.sourceRenders<=prior.sourceRenders+2,
                "Re-primed under a single slot");
            if(seq!=ids[i-1]+1 || ids[i-1]!=center+1)
                require(after.nativePairs==prior.nativePairs,"Submitted an inference job across a gap");
            if((i>2 && center!=ids[i-3]+1) || ids[i-1]!=center+1) {
                require(after.nativeBlends==prior.nativeBlends,"Blended across a retired source");
                saveCenter();read();
                const int pixel=(SampleH/2*SampleW+SampleW/2)*4;
                const unsigned expected=unsigned(center%6)+1;
                for(int c=0;c<3;++c) {
                    const bool high=(expected>>c)&1;
                    require(high?readback[c]>245:readback[c]<10,"Stale picture after trim");
                    require((high || (complete && center==20))?readback[pixel+c]>245:readback[pixel+c]<10,
                        "Stale or missing caption after trim");
                }
            }
            if(i+1<count && ids[i+1]!=seq+1)
                require(t.RecoverAfterQueueTrim(seq,size_t(ids[i+1]-seq-1),ids[i+1]),
                    "Rejected verified Native 60 trim");
        }
        const auto after=t.ProcessingSnapshot();
        require(after.sourceRendererHistoryFlushes==before.sourceRendererHistoryFlushes+3,
            "Missing or repeated source peak reset at a recovery boundary");
        require(after.outputRenders==before.outputRenders+count-2,"Extra source lost during recovery");
        std::printf("native_trim mode=%s inputs=%zu outputs=%zu trims=3 retired=4\n",
            settings.filmFiSportsMode.c_str(),count,count-2);
    }
    void checkNativeSubtitleChanges(int epoch) {
        t.Clear();
        const double hz=60000./1001.;
        settings.filmFiSports=true;settings.filmFiSportsFps=60;
        settings.filmFiSportsMode="native_five_adaptive";settings.filmFiStrength=100;
        in.color=pl_color_space_srgb;
        auto before=t.ProcessingSnapshot();
        for(uint64_t seq=1;seq<=24;++seq) {
            const bool composed=seq>=7 && seq<15;
            const bool pending=seq==7 || seq==8;
            if(seq==7 || seq==15) {
                require(!t.CarryNativeSubtitleChange(epoch+1,epoch+2,seq,composed),
                    "Accepted a stale subtitle epoch");
                require(!t.CarryNativeSubtitleChange(epoch,epoch+1,seq+1,composed),
                    "Accepted an unverified source gap");
                require(t.CarryNativeSubtitleChange(epoch,epoch+1,seq,composed),
                    "Rejected intact pending pictures");
                ++epoch;
            }
            t.Begin(settings,hz,hz,false,0,epoch,seq,seq/hz,false,composed,false,
                EOTF::SDR,ColorSpace::REC_709,pending);
            const unsigned value=unsigned(seq%6)+1;
            const float color[]={float(value&1),float((value>>1)&1),float((value>>2)&1),1};
            pl_tex_clear(gpu,source,color);
            const bool caption=seq==14;
            if(caption) {
                pl_tex_blit_params b{};b.src=cue;b.dst=source;
                b.dst_rc={W/2-32,H/2-16,0,W/2+32,H/2+16,1};pl_tex_blit(gpu,&b);
            }
            if(composed && !pending)require(t.CaptureCompleteComposition(gpu,in,seq,caption),"Capture subtitle");
            else require(t.Capture(gpu,in,seq),"Capture original");
            if(seq<3)continue;
            const auto center=seq-2;
            const bool retiring=seq==7 || seq==8 || seq==15 || seq==16;
            require(t.NativeSubtitleTail(center)==retiring && t.SelectedPacketSequence()==center &&
                std::abs(t.SelectedPacketPts()-center/hz)<1e-7,"Subtitle switch skipped or replayed source");
            auto params=pl_render_fast_params;
            const auto previous=t.ProcessingSnapshot();
            require(t.Render(renderer,in,out,params,epoch),"Subtitle switch draw");
            t.MarkSubmitted();
            if(!retiring)continue;
            RendererHdrStatus hdr{};
            require(t.HdrStatusSnapshot(hdr) && hdr.sourceSequence==center &&
                t.LastSubtitleSequence()==(center==14?center:0),"Wrong source metadata or cue");
            require(t.ProcessingSnapshot().nativeBlends==previous.nativeBlends,
                "Interpolated across subtitle change");
            saveCenter();read();
            const int pixel=(SampleH/2*SampleW+SampleW/2)*4;
            for(unsigned c=0;c<3;++c) {
                const bool high=((center%6+1)>>c)&1;
                require(high?readback[c]>245:readback[c]<10,"Lost original on switch");
                require((high || center==14)?readback[pixel+c]>245:readback[pixel+c]<10,
                    "Lost delayed cue on switch");
            }
        }
        require(t.ProcessingSnapshot().outputRenders==before.outputRenders+22,"Subtitle switch re-primed");
        std::puts("PASS Native 60 subtitle changes both directions, four pending originals and cue");
    }
    void checkTrimInvalidation() {
        // Begin must consume a trim proof exactly once. Any new context, raw
        // signal break, unexpected source or timestamp starts a fresh queue.
        enum Fault { Unguarded, WrongCount, MissingInput, Discontinuity, WrongPts,
            Generation, Format, Profile, Composition, Cadence, NoSubmission };
        for(const Fault fault:{Unguarded,WrongCount,MissingInput,Discontinuity,WrongPts,
                Generation,Format,Profile,Composition,Cadence,NoSubmission}) {
            auto cfg=settings;
            cfg.filmFiSportsMode="native_ultra";
            if(fault==Cadence)cfg.filmFiSportsFps=30;
            const int epoch=200+int(fault);
            for(uint64_t seq=1;seq<=3;++seq) {
                t.Begin(cfg,60.,60.,false,0,epoch,seq,seq/60.,false);
                require(t.Capture(gpu,in,seq),"Invalidation setup failed");
            }
            if(fault!=NoSubmission)t.MarkSubmitted();
            if(fault!=Unguarded) {
                const bool carried=t.RecoverAfterQueueTrim(3,fault==WrongCount?2:1,5);
                require(carried==(fault!=WrongCount && fault!=Cadence && fault!=NoSubmission),
                    "Invalid trim certification");
            }
            const uint64_t seq=fault==MissingInput?6:5;
            if(fault==Profile)cfg.filmFiSportsMode="native_adaptive";
            t.Begin(cfg,60.,60.,false,0,epoch+(fault==Generation),seq,(seq+(fault==WrongPts))/60.,
                fault==Discontinuity,fault==Composition,false,fault==Format?EOTF::PQ:EOTF::UNKNOWN);
            require(!t.HistoryDepth() && !t.SelectedPacketSequence(),"Unverified recovery retained old pixels");
        }
    }
    // Exercise complete, already composed Reconstruction packets. Record GPU
    // output tiles during playback and download only after the timed loop.
    // Every output is checked against the scheduled source, including the
    // first and last transition pictures, independently of fallback counters.
    void checkStableCaptions(double hz,bool native,int epoch) {
        constexpr int first=120,change=140,release=160;
        constexpr int w=128,h=48,x0=(W-w)/2,y0=H-380;
        constexpr int movieX=x0-900,columns=8,rows=14;
        const int step=native?SportsPan:Pan;
        const double fps=native?hz:24.;
        const auto text=[=](int i){return i<first||i>=release?0:i<change?1:2;};
        // Two stable lines differ by punctuation only. Partial coverage
        // around each stroke makes subpixel shifts and blur observable.
        const auto coverage=[](int x,int y,int word) {
            constexpr unsigned glyphs[][7]={{17,17,17,31,17,17,17},{31,4,4,4,4,4,31},
                {4,4,4,4,4,0,4},{14,17,1,2,4,0,4}};
            const auto on=[&](int u,int v) {
                if(u<14||u>=116||v<6||v>=41)return 0;
                const int letter=(u-14)/34,col=(u-14)%34/5;
                return col<5?int((glyphs[letter==2?word+1:letter][(v-6)/5]>>(4-col))&1):0;
            };
            return .125f*(4*on(x,y)+on(x-1,y)+on(x+1,y)+on(x,y-1)+on(x,y+1));
        };
        const auto pixel=[&](int i,int x,int y) {
            const auto& pan=pixels[(y0+y)*Stride+x0+x+i*step];
            const int word=text(i);
            if(!word)return pan;
            const float a=coverage(x,y,word);
            // A fixed dark panel followed by a translucent, changing one.
            const float base=word==1?.07f:.05f+.27f*XMConvertHalfToFloat(pan.y);
            const float value=base*(1-a)+.97f*a;
            return XMHALF4(value,value,value,1.f);
        };
        std::vector<XMHALF4> images((release-first)*w*h);
        for(int i=first;i<release;++i)for(int y=0;y<h;++y)for(int x=0;x<w;++x)
            images[((i-first)*h+y)*w+x]=pixel(i,x,y);
        pl_tex_params p{};
        p.w=w;p.h=h*(release-first);p.format=source->params.format;
        p.sampleable=p.blit_src=true;
        std::vector<DirectX::XMFLOAT4> full;
        if(p.format->texel_size==16) {
            full.resize(images.size());
            for(size_t i=0;i<images.size();++i)DirectX::XMStoreFloat4(&full[i],XMLoadHalf4(&images[i]));
            p.initial_data=full.data();
        } else p.initial_data=images.data();
        struct TileCache {
            pl_gpu gpu;
            pl_tex lines=nullptr,sheet=nullptr;
            ~TileCache(){pl_tex_destroy(gpu,&sheet);pl_tex_destroy(gpu,&lines);}
        } cacheTiles{gpu};
        cacheTiles.lines=pl_tex_create(gpu,&p);
        p={};p.w=columns*w*2;p.h=rows*h;p.format=target->params.format;
        p.host_readable=p.renderable=p.sampleable=p.blit_dst=true;
        cacheTiles.sheet=pl_tex_create(gpu,&p);
        require(cacheTiles.sheet && cacheTiles.lines,"Caption sample textures missing");
        struct Tile { int tick,index;bool generated; };
        std::vector<Tile> tiles;
        tiles.reserve(columns*rows);
        settings.filmFiSports=native;settings.filmFiSportsFps=60;
        settings.filmFiSportsMode=native?"native_five_adaptive":"standard";
        settings.filmFiStrength=100;
        in.color=pl_color_space_srgb;
        int tick=0,boundaries=0;
        double peakMs=0;
        auto origin=Clock::now();
        for(int i=0;i<=release+Preroll;++i) {
            timer.until(origin+std::chrono::microseconds(int64_t(i*1000000./fps)));
            const auto start=Clock::now();
            const uint64_t seq=i+1;
            t.Begin(settings,fps,hz,false,0,epoch,seq,i/fps,false,true);
            require(t.FilmFiActive() && std::abs(t.DelayMs()-2000./fps)<1e-6,"Caption lab clock changed");
            pl_tex_blit_params b{};b.src=panorama;b.dst=source;
            b.src_rc={i*step,0,0,i*step+W,H,1};pl_tex_blit(gpu,&b);
            Cue proof{};proof.contextFingerprint=epoch;
            proof.status=Cue::Status::ConfirmedAbsent;
            if(text(i)) {
                b={};b.src=cacheTiles.lines;b.dst=source;
                b.src_rc={0,(i-first)*h,0,w,(i-first+1)*h,1};
                b.dst_rc={x0,y0,0,x0+w,y0+h,1};pl_tex_blit(gpu,&b);
                proof.status=Cue::Status::Present;
                proof.cue=1;proof.glyphFingerprint=text(i);proof.placementFingerprint=3;
                proof.captionBounds={x0,y0,x0+w,y0+h};
            }
            require(t.CaptureCompleteComposition(gpu,in,seq,text(i)!=0) &&
                t.AnnotateCueMixEvidence(seq,proof),"Caption packet rejected");
            if(i>=first)require(t.FilmFiPair(t.HistoryDepth()-2,in)==(text(i-1)==text(i)),
                "Wrong caption pair admission");
            double capture=ms(Clock::now()-start);
            if(i<Preroll)continue;
            for(double pts:t.outputs) {
                if(!native)timer.until(origin+std::chrono::microseconds(int64_t((tick+5)*1000000./hz)));
                const auto begin=Clock::now();
                const int index=native?tick:tick*2/5;
                t.outputPts=pts;
                require(std::abs(pts-tick/hz)<1e-7 && t.SelectedPacketSequence()==uint64_t(index+1),
                        "Caption lab skipped a scheduled picture");
                const auto before=t.ProcessingSnapshot();
                auto params=pl_render_fast_params;
                require(t.Render(renderer,in,out,params,epoch),"Caption lab render failed");
                t.MarkSubmitted();
                pl_gpu_flush(gpu);
                if(index>=first-1) {
                    peakMs=std::max(peakMs,capture+ms(Clock::now()-begin));
                    const auto& after=t.ProcessingSnapshot();
                    const bool generated=after.filmFiGenerated>before.filmFiGenerated;
                    require(after.outputRenders==before.outputRenders+1 &&
                        t.LastSubtitleSequence()==(text(index)?uint64_t(index+1):0),"Wrong selected cue");
                    require(after.filmFiCaptionBlends==before.filmFiCaptionBlends+(generated && text(index)) &&
                        after.filmFiCaptionFallbacks==before.filmFiCaptionFallbacks,
                        "Caption preservation failed or counted the wrong frame");
                    const bool boundary=text(index)!=text(index+1) || (native && text(index-1)!=text(index));
                    if(boundary) {
                        require(!generated,"Blended across a caption change");
                        ++boundaries;
                    }
                    const int n=int(tiles.size()),x=n%columns*w*2,y=n/columns*h;
                    require(n<columns*rows,"Too many caption samples");
                    for(int c=0;c<2;++c) {
                        const int from=c?movieX:x0;
                        b={};b.src=target;b.dst=cacheTiles.sheet;
                        b.src_rc={from,y0,0,from+w,y0+h,1};
                        b.dst_rc={x+c*w,y,0,x+(c+1)*w,y+h,1};pl_tex_blit(gpu,&b);
                    }
                    tiles.push_back({tick,index,generated});
                }
                capture=0.;++tick;
            }
        }
        require(tick==(native?release+1:((release+1)*5+1)/2) && boundaries>=3,"Missing caption transition");
        std::vector<unsigned char> sheet(size_t(p.w)*p.h*4);
        pl_tex_transfer_params tx{};tx.tex=cacheTiles.sheet;tx.ptr=sheet.data();
        require(pl_tex_download(gpu,&tx),"Caption sheet download failed");
        int blends[3]={},peak[4]={};
        double sharp=0.,warped=0.;
        for(size_t n=0;n<tiles.size();++n) {
            const auto& tile=tiles[n];
            const int i=tile.index,word=text(i);
            if(tile.generated)++blends[word];
            for(int y=0;y<h;++y)for(int x=0;x<w;++x) {
                const size_t idx=(n/columns*h+y)*p.w+n%columns*2*w+x;
                if(word || !tile.generated) {
                    const auto ref=pixel(i,x,y);
                    const float a=word?coverage(x,y,word):0.f;
                    const int bin=!word?3:a==1.f?0:a>0.f?1:2;
                    int c=0;
                    for(auto component:{ref.x,ref.y,ref.z}) {
                        const int delta=int(sheet[4*idx+c++])-int(std::lround(XMConvertHalfToFloat(component)*255));
                        peak[bin]=std::max(peak[bin],std::abs(delta));
                    }
                }
                if(!tile.generated || !word)continue;
                // Independent background check. A sharp whole-frame bypass
                // must fail even if a counter incorrectly labels it generated.
                const auto* src=&pixels[(y0+y)*Stride+movieX+x+i*step];
                auto value=[&](int d){return double(XMConvertHalfToFloat(src[d].y));};
                const double targetValue=native?.35*value(0)+.65*.125*(value(-8)+value(-7)+value(-3)+
                    value(-2)+value(2)+value(3)+value(7)+value(8)):value(tile.tick*10-i*Pan);
                const double observed=sheet[4*(idx+w)+1]/255.;
                sharp+=std::abs(observed-value(0));
                warped+=std::abs(observed-targetValue);
            }
        }
        const int samples=(blends[1]+blends[2])*w*h;
        std::printf("caption_hz=%.6f->%.6f output_tiles=%zu boundaries=%d fixed_blends=%d moving_blends=%d "
            "max_rgb_delta8(core,edge,panel,absent)=%d,%d,%d,%d movie_mae(motion,sharp)=%.6f,%.6f peak_cpu_ms=%.3f\n",
            fps,hz,tiles.size(),boundaries,blends[1],blends[2],peak[0],peak[1],peak[2],peak[3],
            warped/std::max(samples,1),sharp/std::max(samples,1),peakMs);
        std::fflush(stdout);
        require(blends[1]>=8 && blends[2]>=8,"Stable captions suppressed FilmFI");
        require(peak[0]<=2 && peak[1]<=2 && peak[2]<=2 && peak[3]<=2,"Glyph, backing or transition pixels changed");
        require(warped<sharp*.75 && warped/samples<.015,"Moving background lost FilmFI interpolation");
    }
    void checkCuesAndReset() {
        int tick=(Warm+Measure)*5/2,vetoes=0;
        for(int i=Sources;i<Sources+4;++i) {
            capture(i,true,2,i==Sources);
            for(double pts:t.outputs) {
                const int selected=tick*2/5;
                const auto generated=t.ProcessingSnapshot().filmFiGenerated;
                draw(pts,tick++,2);
                const bool present=selected==Sources;
                require(t.LastSubtitleSequence()==(present?uint64_t(selected+1):0),"Cue source mismatch");
                if(selected==Sources-1 || present) {
                    require(t.ProcessingSnapshot().filmFiGenerated==generated,"Interpolated across a cue boundary");
                    saveCenter();read();
                    const int center=4*((SampleH/2)*SampleW+SampleW/2);
                    const auto expected=present?1.f:XMConvertHalfToFloat(pixels[(H/2)*Stride+W/2+selected*Pan].y);
                    require(std::abs(readback[center+1]/255.-expected)<.015,"Caption lost or displayed too early");
                    ++vetoes;
                }
            }
        }
        require(vetoes==5,"Cue appearance and release missed a display tick");
        const auto counters=t.ProcessingSnapshot();
        require(counters.filmFiReasons.Total()==counters.filmFiFallback &&
                counters.filmFiReasons.protectedCue>=3,"Cue protection was not reported");
        // Reuse sequence IDs and timestamps under a new generation. The old
        // textured scene must never reappear over the new green raster.
        for(int i=0;i<=Preroll;++i)capture(i,true,3);
        tick=0;
        for(double pts:t.outputs) {
            draw(pts,tick++,3);
            saveCenter();read();
            for(size_t n=0;n<readback.size();n+=4)
                require(readback[n]<3 && readback[n+1]>252 && readback[n+2]<3,"Stale output after reset");
        }
        require(tick==3,"No output after reset");
        std::printf("cue_boundary_ticks=%d reset_ticks=%d\n",vetoes,tick);
    }
};
} // namespace

int main(int argc,char** argv) {
    try {
        const bool captions=argc==2 && std::string(argv[1])=="--caption-lab";
        const bool sportsOnly=argc==2 && std::string(argv[1])=="--sports-only";
        const bool sports20Only=argc==2 && std::string(argv[1])=="--sports20-only";
        const bool lab=argc==2 && std::string(argv[1])=="--lab";
        const bool variants=argc==2 && std::string(argv[1])=="--native-lab";
        const bool shot=argc==2 && std::string(argv[1])=="--native-shot";
        const bool native=shot || variants || (argc==2 && std::string(argv[1])=="--native60");
        const bool advanced=argc==2 && std::string(argv[1])=="--advanced";
        require(argc==1 || advanced || captions || lab || native || sportsOnly || sports20Only,
            "Usage: TemporalSmoke [--advanced|--caption-lab|--sports-only|--sports20-only|--lab|--native60|--native-lab|--native-shot]");
        Fixture f;
        f.init();
        if(advanced) {
            require(TemporalRenderer::WarmFilmFiBlends(f.gpu),"Advanced shader warmup failed");
            f.runSports(60.,100,110,60,"native_five",true);
            require(!f.errors.load(),"Advanced processing libplacebo error");
            std::puts("PASS Native 60 advanced weights, camera, sensitivity, sample changes and preset restore");
            return 0;
        }
        if(captions) {
            f.checkStableCaptions(60000./1001.,true,100);
            f.checkStableCaptions(60.,true,101);
            f.checkStableCaptions(60.,false,102);
            require(!f.errors.load(),"Caption lab libplacebo error");
            std::puts("PASS 4K FilmFI stationary captions, moving background and cue boundaries");
            return 0;
        }
        if(!native && !lab && !sportsOnly && !sports20Only) {
            f.checkStartupPrograms();
            f.run(false);
            f.run(true);
            f.checkCuesAndReset();
            f.run(true,true);
            require(f.errors.load()==0,"libplacebo error");
            std::puts("PASS 4K 24 -> 60 Hz offscreen TemporalRenderer + FilmFI");
        }
        if(!native && !lab && !sports20Only) {
            f.runSports(60000./1001.,100,5);
            f.runSports(60.,50,6);
        }
        if(!native && !lab) {
            f.runSports(60000./1001.,100,7,20);
            f.runSports(60.,50,8,20);
        }
        if(lab || argc==1) {
            int epoch=11;
            for(const auto* mode:{"subframe","pan","adaptive"}) {
                f.runSports(60000./1001.,100,epoch++,30,mode);
                f.runSports(60.,100,epoch++,30,mode);
            }
            require(f.errors.load()==0,"Sports lab libplacebo error");
            std::puts("PASS 4K Subframe, Pan Smooth and Adaptive");
        }
        require(f.errors.load()==0,"libplacebo error");
        if(variants || argc==1) {
            int epoch=40;
            for(const char* mode:{"native_five_adaptive","native_ultra","native_five","native_adaptive"})
                for(double hz:{60000./1001.,60.})f.runSports(hz,100,epoch++,60,mode);
            f.checkNativeRecovery(false,epoch++);
            f.checkNativeRecovery(true,epoch++);
            f.checkNativeSubtitleChanges(epoch+10);
            f.checkTrimInvalidation();
            require(f.errors.load()==0,"Native variants libplacebo error");
            std::puts("PASS Native 60 Ultra, Five-Sample, Adaptive, Five-Sample Adaptive");
        }
        if((native && !variants && !shot) || argc==1) {
            int epoch=21;
            for(int strength:{60,30,100})for(double hz:{60000./1001.,60.})
                f.runSports(hz,strength,epoch++,60,"native60");
            require(f.errors.load()==0,"Native 60 libplacebo error");
            std::puts("PASS 4K 59.94/60 Native 60 Light, Medium, Strong");
        }
        if(shot || argc==1) {
            f.makeAtlas();
            int epoch=90;
            for(auto mode:{"standard","native_ultra","native_five","native_adaptive","native_five_adaptive"})
                f.runSports(60000./1001.,100,epoch++,60,mode);
            require(!f.errors.load(),"Shot libplacebo error");
            std::puts("PASS 4K moving ball and stationary score graphic");
        }
        std::puts("PASS 4K 59.94/60 Hz offscreen TemporalRenderer + FilmFI Sports");
        return 0;
    } catch(const std::exception& e) {
        std::fprintf(stderr,"Temporal FilmFI smoke failed: %s\n",e.what());
        return 1;
    }
}
