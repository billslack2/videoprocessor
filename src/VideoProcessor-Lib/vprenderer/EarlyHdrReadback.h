#pragma once
#include <vprenderer/D3D11PlanarStage.h>
#include <libplacebo/renderer.h>
#include <PresentationRates.h>
#include <algorithm>
#include <cmath>

// Direct, progressive path only. The render thread may issue the native
// detector during an existing low-water wait. This class cannot dequeue,
// advance a clock, choose a frame, or acquire a swapchain buffer.
class EarlyHdrReadback {
public:
    using Source = D3D11PlanarStage::Source;
    struct Context {
        uint64_t generation, output, processing, revision, viewport;
        bool Same(const Context& c) const {
            return generation==c.generation && output==c.output && processing==c.processing &&
                revision==c.revision && viewport==c.viewport;
        }
    };
    // Upload eligibility only. Film on a faster display still consumes one
    // source per draw when motion is off. It has no matched-rate flip credit.
    static bool TransferRate(double inputHz,double displayHz,bool directFilmHdr,
                             const pl_render_params& params) {
        if (PresentationConfig::MatchedSourceRate(inputHz,displayHz)) return true;
        return directFilmHdr && PresentationConfig::FilmTo60(inputHz,displayHz) &&
            params.peak_detect_params && !params.peak_detect_params->allow_delayed &&
            !params.num_hooks && !params.lut;
    }
    bool Enabled() const { return enabled; }
    // Wake once inside the existing predicate wait. If the predicted input
    // is too close, already late, or the queue has no reserve, do nothing.
    static double WakeMs(double hz, double ageMs) {
        if (!(hz>=23 && hz<=61 && ageMs>=0)) return -1;
        const double period=1000.0/hz, left=period-ageMs;
        return left>=0.20*period ? (std::max)(0.0,left-0.35*period) : -1;
    }
    struct Window {
        uint64_t generation=0, start=0, draws=0, staged=0, accepted=0, discarded=0;
        uint64_t earlyMaps=0, normalMaps=0, refused=0;
        double earlyMs=0, normalMs=0, earlyMax=0, normalMax=0, prepMax=0, leadMax=0;
        uint64_t wakes=0, interrupted=0, unavailable=0, late=0;
        double overshootMs=0, overshootMax=0;
        void Restart(uint64_t now) {
            const auto current=generation;
            *this={};
            generation=current;
            start=now;
        }
    } stats;
    double lastMapMs=-1;
private:
    using Operation=int (*)(pl_renderer,const pl_frame*,const pl_frame*,const pl_render_params*,uint64_t);
    using Times=int (*)(pl_gpu,int64_t*);
    Operation prepare=nullptr, finish=nullptr;
    Times times=nullptr;
    bool enabled=false, ready=false;
    Context prior{}, pending{};
    uint64_t priorSequence=0, serial=0, ticket=0, since=0;
    Source pixels{};
    // Value-only geometry hypothesis. Never retain a swapchain texture,
    // overlays, LUT, source metadata or scratch callback from an old draw.
    pl_frame layout{};
    pl_tex_t descriptor{};
    pl_rect2df crop{};
    bool accepted=false;
    int64_t began=0;
public:
    EarlyHdrReadback() {
        auto mod=GetModuleHandleW(L"libplacebo-388.dll");
        if (!mod) return;
        prepare=reinterpret_cast<Operation>(GetProcAddress(mod,"pl_vp_peak_prepare_v1"));
        finish=reinterpret_cast<Operation>(GetProcAddress(mod,"pl_vp_peak_finish_v1"));
        times=reinterpret_cast<Times>(GetProcAddress(mod,"pl_vp_peak_times_v1"));
        char flag[4]{};
        enabled=prepare && finish && times &&
            !(GetEnvironmentVariableA("VP_EARLY_HDR",flag,sizeof(flag))==1 && flag[0]=='0');
    }

    void Cancel(pl_renderer rr) {
        if (!ticket) return;
        finish(rr,nullptr,nullptr,nullptr,0);
        pixels={}; ticket=0; ++stats.discarded;
    }
    void Reset(pl_renderer rr) {
        Cancel(rr);
        ready=false; since=0; prior={}; layout={}; descriptor={}; stats={};
    }
    bool Committed() const { return accepted; }
    bool Ready() const { return enabled && ready; }
    bool Candidate(const Source& s,const Context& c) const {
        return Ready() && s.owner && s.generation==c.generation && prior.Same(c) &&
            s.sequence==priorSequence+1 && !ticket;
    }
    void Begin(pl_renderer rr,const Source& s,const Context& c,pl_frame& frame,
               const pl_render_params& params) {
        if (!Candidate(s,c)) return;
        frame.crop=crop;
        // The extension only reads the target layout at this point. The
        // actual target is validated and attached at completion.
        layout.planes[0].texture=&descriptor;
        began=DxgiFlipQueue::Now();
        if (!++serial) ++serial;
        if (prepare(rr,&frame,&layout,&params,serial)==1) {
            ticket=serial; pending=c; pixels=s; ++stats.staged;
        } else {
            ++stats.refused;
            since=0; ready=false; // back off unsupported or failed preparations
        }
        stats.prepMax=(std::max)(stats.prepMax,DxgiFlipQueue::Ms(DxgiFlipQueue::Now()-began));
    }
    // Returns 0 to use the normal path. A committed draw (including a
    // post-commit error) must never run a second time.
    int Finish(pl_renderer rr,const Source& s,const Context& c,const pl_frame& src,
               const pl_frame& dst,const pl_render_params& params) {
        accepted=false;
        if (!ticket) return 0;
        const bool current=pixels.Same(s) && pending.Same(c);
        const int result=finish(rr,&src,&dst,&params,current ? ticket : 0);
        pixels={}; ticket=0;
        if (result) {
            accepted=true; ++stats.accepted;
            stats.leadMax=(std::max)(stats.leadMax,DxgiFlipQueue::Ms(DxgiFlipQueue::Now()-began));
        } else {
            ++stats.discarded;
        }
        return result;
    }
    void Observe(pl_gpu gpu, const Context& c,uint64_t sequence,bool direct,
                 const pl_frame& src,const pl_frame& dst,const pl_render_params& params,
                 uint64_t now=GetTickCount64()) {
        if (!stats.start || stats.generation!=c.generation) {
            stats={}; stats.start=now; stats.generation=c.generation;
        }
        ++stats.draws;
        int64_t q[4]{};
        const bool mapped=times && times(gpu,q) && q[3]>=q[2];
        lastMapMs=-1;
        if (mapped) {
            const double ms=DxgiFlipQueue::Ms(q[3]-q[2]);
            lastMapMs=ms;
            if (accepted) {
                ++stats.earlyMaps; stats.earlyMs+=ms; stats.earlyMax=(std::max)(stats.earlyMax,ms);
            } else {
                ++stats.normalMaps; stats.normalMs+=ms; stats.normalMax=(std::max)(stats.normalMax,ms);
            }
        }
        accepted=false;
        ready=false;
        if (!enabled || !direct || !mapped || !params.peak_detect_params ||
            params.peak_detect_params->allow_delayed || params.num_hooks || params.lut ||
            src.num_overlays || src.lut || src.icc || dst.icc || dst.profile.data ||
            dst.acquire || dst.release || dst.repr.dovi || dst.num_planes!=1 ||
            !dst.planes[0].texture || !pl_color_space_is_hdr(&src.color)) {
            if (!prior.Same(c)) since=0;
            return;
        }
        if (!since || !prior.Same(c)) since=now;
        prior=c; priorSequence=sequence;
        // Let ordinary shaders and the display clock settle. The first
        // ten seconds also give a same-process synchronous Map baseline.
        if (now-since<10000) return;
        crop=src.crop;
        layout=dst;
        layout.overlays=nullptr; layout.num_overlays=0;
        layout.lut=nullptr; layout.user_data=nullptr;
        const auto& tex=dst.planes[0].texture->params;
        descriptor.params.w=tex.w; descriptor.params.h=tex.h;
        descriptor.params.format=tex.format; descriptor.params.renderable=true;
        layout.planes[0].texture=nullptr;
        ready=true;
    }
};
