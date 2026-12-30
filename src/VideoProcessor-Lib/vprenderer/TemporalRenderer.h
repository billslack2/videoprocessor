#pragma once
#include <MotionConfig.h>
#include "FilmFiPresenter.h"
#include <vprenderer/MotionPeakPreparation.h>
#include <ColorSpace.h>
#include <EOTF.h>
#include <PresentationRates.h>
#include <vprenderer/FrameHdrStatus.h>
#include <vprenderer/OutputDeadlineTrace.h>
#include <libplacebo/renderer.h>
#include <libplacebo/gpu.h>
#include <libplacebo/dispatch.h>
#include <libplacebo/shaders/custom.h>
#include <algorithm>
#include <deque>
#include <memory>
#include <functional>
#include <array>
#include <vector>
#include <string>
#include <cmath>
#include <type_traits>

// Render-thread-only ownership. Every history plane is a private GPU texture;
// capture buffers and the reusable upload textures are never retained here.
class TemporalRenderer {
public:
    // This is source-bound proof supplied after capture. Unknown is not
    // evidence of either an absent cue or a compatible neighbor.
    struct CueMixEvidence {
        // MixClear and NativeText describe unmodified full-height pixels.
        // Neither is subtitle absence, cleaning or crop authority.
        enum class Status { Unknown, ConfirmedAbsent, Present, MixClear, NativeText };
        Status status=Status::Unknown;
        uint64_t cue=0,glyphFingerprint=0,placementFingerprint=0,contextFingerprint=0;
        // Complete RGB source coordinates including backing and AA. Used only
        // to preserve this scheduled packet's own pixels after optical flow.
        pl_rect2d captionBounds{};
    };
    struct PresentationGeometry {
        pl_rect2d familyBase{};
        pl_rect2d sourceCrop{};
        pl_rect2d verifiedVisible{};
        uint64_t viewportEpoch=0;
        int owner=0;
        bool valid=false,visibleSafe=false,emptyBandsSafe=false,cleaned=false;
        uint64_t outputContract=0;
    };
    // Mode selection is not proof that this source picture was cleaned. A
    // rejected/pending cue keeps raw pixels and cannot blend into a repaired
    // picture even if its final crop happens to be identical.
    static bool HasCleanPresentation(bool compositionMode,bool sourceComposed,
        bool exactNoCaptionConfirmed) {
        return compositionMode && (sourceComposed || exactNoCaptionConfirmed);
    }
    static bool CompatiblePresentationGeometry(const PresentationGeometry& a,
        const PresentationGeometry& b,const pl_rect2df& outputCrop) {
        if(!a.valid)return true; // Standalone users without host annotations.
        if(!b.valid||a.viewportEpoch!=b.viewportEpoch||a.owner!=b.owner||
            !SameRect(a.familyBase,b.familyBase)||a.cleaned!=b.cleaned)return false;
        if(a.cleaned&&b.cleaned)return true;
        if(std::abs(outputCrop.x0-b.sourceCrop.x0)<0.5f&&
            std::abs(outputCrop.y0-b.sourceCrop.y0)<0.5f&&
            std::abs(outputCrop.x1-b.sourceCrop.x1)<0.5f&&
            std::abs(outputCrop.y1-b.sourceCrop.y1)<0.5f)return true;
        if(!b.visibleSafe)return false;
        if(b.verifiedVisible.x1<=b.verifiedVisible.x0||
            b.verifiedVisible.y1<=b.verifiedVisible.y0)return b.emptyBandsSafe;
        return outputCrop.x0<=b.verifiedVisible.x0&&
            outputCrop.y0<=b.verifiedVisible.y0&&
            outputCrop.x1>=b.verifiedVisible.x1&&
            outputCrop.y1>=b.verifiedVisible.y1;
    }
    using NativePrepare = std::function<bool(const pl_frame& fieldFrame,
        const pl_deinterlace_params& algorithm,pl_frame& clean,pl_tex& layer,pl_rect2d& bounds)>;
private:
    struct Stored {
        struct Prepared {
            pl_frame frame{};
            pl_tex texture=nullptr,subtitle=nullptr;
            pl_rect2d subtitleBounds{};
            uint64_t prevSignature=0,nextSignature=0,signature=0;
            pl_deinterlace_algorithm algorithm=PL_DEINTERLACE_BOB;
            bool valid=false;
        };
        struct OutputContract {
            pl_rect2df sourceCrop{},targetCrop{},peakCrop{};
            pl_color_space targetColor{};
            pl_color_repr targetRepr{};
            pl_rotation sourceRotation=PL_ROTATION_0,targetRotation=PL_ROTATION_0;
            const pl_custom_lut* targetLut=nullptr;
            pl_icc_object targetIcc=nullptr;
            uint64_t epoch=0,profileSignature=0;
            std::vector<uint64_t> hooks;
            int width=0,height=0;
            bool valid=false;
        };
        struct Processed : OutputContract {
            pl_frame frame{};
            RendererHdrStatus hdrStatus{};
            pl_tex texture=nullptr;
            uint64_t inputSignature=0,signature=0,prevSignature=0,nextSignature=0;
        };
        // Records an actual successful output of this complete packet. It is
        // not a processed texture or a claim about libplacebo's internal cache.
        OutputContract completeOutput;
        bool completeComposition=false;
        // This packet owns the original raster while subtitle shaders prepare.
        // The scheduler and presentation ledger still follow the requested policy.
        bool rawSubtitleFallback=false;
        // Each replacement keeps the identities of the entire processed
        // span, even after the earlier packets donate their texture storage.
        struct SportsRequest {
            std::array<uint64_t,4> signatures{};
            bool decided=false,used=false;
        } sports;
        std::array<Prepared,2> prepared{};
        std::array<Processed,2> processed{};
        NativePrepare nativePrepare;
        bool hasSubtitle=false;
        CueMixEvidence cueMixEvidence{};
        bool cueMixEvidenceAnnotated=false;
        RendererHdrStatus hdrSource{};
        bool hdrSourceAvailable=false;
        pl_dovi_metadata dovi{};
        pl_frame frame{};
        pl_tex subtitle=nullptr;
        pl_rect2d subtitleBounds{};
        uint64_t sequence=0, nativeSegment=0;
        PresentationGeometry presentation{};
        uint64_t signature=0;
        double pts=0;
        pl_gpu gpu=nullptr;
        pl_tex textures[PL_MAX_PLANES]{};
        ~Stored(){if(gpu){for(auto& texture:textures)pl_tex_destroy(gpu,&texture);pl_tex_destroy(gpu,&subtitle);
            for(auto& field:prepared){pl_tex_destroy(gpu,&field.texture);pl_tex_destroy(gpu,&field.subtitle);}
            for(auto& field:processed)pl_tex_destroy(gpu,&field.texture);}}
    };
    static bool SameRect(pl_rect2d a,pl_rect2d b) {
        return a.x0==b.x0&&a.y0==b.y0&&a.x1==b.x1&&a.y1==b.y1;
    }
    static bool CompatiblePresentation(const Stored& selected,const Stored& candidate,
        const pl_rect2df& outputCrop) {
        return CompatiblePresentationGeometry(selected.presentation,candidate.presentation,outputCrop);
    }
    std::deque<std::unique_ptr<Stored>> history;
    pl_gpu gpu=nullptr;
    pl_renderer sourceRenderer=nullptr;
    uint64_t sourceRendererEpoch=0;
    bool sourceRendererCompleteMode=false;
    pl_tex compositionSurface=nullptr;
    uint64_t generation=0,lastSequence=0,nextSignature=1;
    double previousPts=0,nextOutput=0,sourceDuration=0,displayDuration=0,measuredDisplayHz=0;
    double submittedOutputPts=0;
    bool submittedOutputAvailable=false;
    uint64_t subtitleFallbackSequence=0;
    const char* subtitleFallbackReason="not-selected";
    bool initialized=false,interlaced=false,topFirst=true,mixing=false,composition=false,nativeMode=false;
    bool lastSourceDiscontinuity=false,filmFiActive=false,previousInputInterlaced=false;
    VpFilmFi::Presenter filmFi;
    pl_dispatch sportsBlend=nullptr;
    uint64_t sportsOrigin=0;
    // A verified trim is a hole in the input timeline, not a change of GPU
    // or format. Pending centers still own their exact source and presentation.
    uint64_t expectedAfterTrim=0, nativeSegment=0, processedSegment=0, nativeSubtitleBoundary=0;
    bool pendingComposition=false;
    EOTF inputEotf=EOTF::UNKNOWN;
    ColorSpace inputColor=ColorSpace::UNKNOWN;
    bool cueBoundaryEnabled=true;
    const char* cueBoundaryDecision="no-neighbor";
    int delay=0;
    MotionConfig::Settings settings;
    const pl_filter_config* mixer=nullptr;
    pl_deinterlace_params deinterlace{};
public:
    MotionPeakPreparation motionPeak;
    struct FilmFiFallbacks {
        uint64_t unavailable=0,geometry=0,protectedCue=0,continuity=0;
        uint64_t missing=0,pending=0,policy=0,phase=0,strength=0;
        uint64_t Total() const {
            return unavailable+geometry+protectedCue+continuity+missing+pending+policy+phase+strength;
        }
    };
    struct FilmFiDraw {
        uint64_t selected=0,processed=0;
        double totalMs=0,currentMs=0,prepareMs=0,submitMs=0,presentMs=0;
    };
    struct ProcessingStatistics {
        uint64_t sourceRenders=0,sourceReuses=0,outputRenders=0;
        uint64_t sourceRendererCreations=0,sourceRendererHistoryFlushes=0;
        uint64_t subtitleFallbackOutputs=0;
        uint64_t completeOutputRenders=0;
        uint64_t filmFiQueued=0,filmFiGenerated=0,filmFiFallback=0,filmFiOriginal=0;
        // Distinguish a late first third from a successful second third.
        uint64_t sportsFirstThird=0,sportsSecondThird=0;
        uint64_t nativeBlends=0,nativeFallbacks=0,nativePairs=0;
        uint64_t filmFiCaptionBlends=0,filmFiCaptionFallbacks=0;
        FilmFiFallbacks filmFiReasons;
        uint64_t filmFiFreshSurfaces=0,filmFiRecycledSurfaces=0;
        // Successful renderer draws, not necessarily successful presentations.
        uint64_t cueTrialMixedOutputs=0,cueTrialFloorOnlyUnknown=0;
        uint64_t cueTrialFloorOnlyChanged=0,cueTrialFloorOnlyContext=0;
        uint64_t cueTrialFloorOnlyNoAdmissible=0;
        // Attempts in which the old-picture fallback would have been selected.
        uint64_t cueTrialAvoidedFallback=0;
    };
    const ProcessingStatistics& ProcessingSnapshot() const { return processingStatistics; }
private:
    ProcessingStatistics processingStatistics;
    FilmFiDraw filmFiPeak{};
    RendererHdrStatus lastHdrStatus{};
    bool lastHdrStatusAvailable=false;
    void ResetHistory(bool keepProcessingRenderer) {
        motionPeak.Reset(sourceRenderer);
        lastHdrStatusAvailable=false;lastHdrStatus={};
        cueBoundaryDecision=cueBoundaryEnabled?"no-neighbor":"off";
        submittedOutputAvailable=false;subtitleFallbackSequence=0;subtitleFallbackReason="history-reset";history.clear();
        if(keepProcessingRenderer && sourceRenderer) {
            // Discard all temporal/peak evidence, retaining only the renderer's
            // reusable GPU programs. A queue gap grants no old-pixel authority.
            pl_renderer_flush_cache(sourceRenderer);
            pl_renderer_reset_errors(sourceRenderer,nullptr);
            ++processingStatistics.sourceRendererHistoryFlushes;
        } else {
            pl_renderer_destroy(&sourceRenderer);sourceRendererEpoch=0;sourceRendererCompleteMode=false;
        }
        if(gpu)pl_tex_destroy(gpu,&compositionSurface);
        pl_dispatch_destroy(&sportsBlend);
        sportsOrigin=0;
        expectedAfterTrim=nativeSegment=processedSegment=nativeSubtitleBoundary=0;
        nativeMode=false;initialized=false;pendingComposition=false;
        lastSequence=0;lastSubtitleSequence=0;lastSourceDiscontinuity=false;outputs.clear();
    }
public:
    std::vector<double> outputs;
    double currentPts=0,outputPts=0;
    bool skipOutput=false;
    pl_field lastSubmittedField=PL_FIELD_NONE;
    uint64_t lastSubtitleSequence=0;
    size_t HistoryDepth() const { return history.size(); }
    bool CompositionEnabled() const { return composition; }
    bool RawSubtitleFallback() const { return composition && ProgressiveMix() && pendingComposition; }
    bool HdrStatusSnapshot(RendererHdrStatus& result) const {
        result=lastHdrStatus;return lastHdrStatusAvailable;
    }
    bool AnnotateHdrSource(uint64_t sequence,const pl_frame& frame,
        const DolbyVisionLuminanceStatus& dv={}) {
        if(history.empty()||history.back()->sequence!=sequence)return false;
        auto& packet=*history.back();
        packet.hdrSource=FrameHdrStatus::Source(frame,sequence,dv);
        packet.hdrSourceAvailable=true;return true;
    }
    bool NativeCompositionRequired() const { return composition&&interlaced&&Active(); }
    bool CompositionOutputReady() const {
        if(!composition||!Active())return true;
        for(const auto& packet:history)
            if(packet->pts<=outputPts+1e-8)return true;
        return false;
    }
    uint64_t LastSubtitleSequence() const { return lastSubtitleSequence; }
    // Packet identity is an observation only: subtitle absence cannot be
    // inferred from hasSubtitle=false or from presentation.cleaned.
    struct PacketTraceDescriptor {
        bool found=false,complete=false,hasSubtitle=false;
        uint64_t source=0,signature=0;
        double pts=0.0;
        PresentationGeometry presentation{};
    };
    PacketTraceDescriptor DescribePacket(uint64_t sequence) const {
        for(const auto& packet:history) if(packet->sequence==sequence)
            return {true,packet->completeComposition,packet->subtitle||packet->hasSubtitle,
                packet->sequence,packet->signature,packet->pts,packet->presentation};
        return {};
    }
    uint64_t FloorPacketSequence() const {
        uint64_t selected=0;
        for(const auto& packet:history)
            if(packet->pts<=outputPts+1e-8)selected=packet->sequence;
        return selected;
    }
    uint64_t SelectedPacketSequence() const {
        return subtitleFallbackSequence ? subtitleFallbackSequence : FloorPacketSequence();
    }
    double SelectedPacketPts() const {
        if(subtitleFallbackSequence)for(const auto& packet:history)
            if(packet->sequence==subtitleFallbackSequence)return packet->pts;
        double selected=0.0;
        for(const auto& packet:history)
            if(packet->pts<=outputPts+1e-8)selected=packet->pts;
        return selected;
    }
    double SourceDurationSeconds() const { return sourceDuration; }
    uint64_t SelectedSubtitleSequence() const {
        if(subtitleFallbackSequence)return subtitleFallbackSequence;
        uint64_t selected=0;
        for(const auto& packet:history)
            if(packet->pts<=outputPts+1e-8)selected=(packet->subtitle||packet->hasSubtitle)?packet->sequence:0;
        return selected;
    }
    bool HasCurrentFrame(uint64_t sequence) const { return !history.empty() && history.back()->sequence==sequence; }
    bool HasCurrentCompleteComposition(uint64_t sequence) const {
        return mixing&&composition&&!interlaced&&!history.empty()&&
            history.back()->sequence==sequence&&history.back()->pts==currentPts&&
            history.back()->completeComposition;
    }
    bool AnnotatePresentation(uint64_t sequence,const PresentationGeometry& geometry) {
        if(history.empty()||history.back()->sequence!=sequence)return false;
        history.back()->presentation=geometry;
        return true;
    }
    // Repeated calls with the same value are idempotent. A real toggle
    // invalidates only cue evidence; no source pixels are copied or held.
    void SetCueBoundaryForTesting(bool enabled) {
        if(cueBoundaryEnabled==enabled)return;
        cueBoundaryEnabled=enabled;
        cueBoundaryDecision=enabled?"no-neighbor":"off";
        for(auto& packet:history) {
            packet->cueMixEvidence={};
            // This signature predates the toggle and cannot acquire new proof.
            packet->cueMixEvidenceAnnotated=true;
        }
        if(enabled) {subtitleFallbackSequence=0;subtitleFallbackReason="cue-trial-enabled";}
    }
    const char* CueBoundaryDecisionName() const { return cueBoundaryDecision; }
    // A packet's evidence is immutable once recorded. The caller must annotate
    // only after a NEW original packet or a NEW/revised complete capture.
    // A raw packet can carry exact scan results, never a reconstructed layer.
    bool AnnotateCueMixEvidence(uint64_t sequence,const CueMixEvidence& evidence) {
        if(!cueBoundaryEnabled||!mixing||!composition||interlaced||history.empty())return false;
        auto& packet=*history.back();
        if(packet.sequence!=sequence||packet.sequence!=lastSequence||packet.pts!=currentPts||
            (!packet.completeComposition&&!packet.rawSubtitleFallback)||
            !packet.signature||packet.cueMixEvidenceAnnotated)return false;
        using Status=CueMixEvidence::Status;
        if(evidence.status!=Status::Unknown && evidence.status!=Status::ConfirmedAbsent &&
            evidence.status!=Status::Present && evidence.status!=Status::MixClear &&
            evidence.status!=Status::NativeText)return false;
        if(evidence.status!=Status::Unknown && (evidence.status==Status::Present)!=packet.hasSubtitle)
            return false;
        packet.cueMixEvidence=evidence;
        packet.cueMixEvidenceAnnotated=true;
        return true;
    }
    bool SubtitleFallbackActive() const { return subtitleFallbackSequence!=0; }
    const char* SubtitleFallbackReason() const { return subtitleFallbackReason; }
    bool CompleteCompositionSelected() const {
        if(!mixing||!composition||interlaced)return false;
        const auto selected=SelectedPacketSequence();
        for(const auto& packet:history)
            if(packet->sequence==selected)return packet->completeComposition;
        return false;
    }
    bool FilmFiActive() const {return filmFiActive;}
    const char* FilmFiStatus() const {return filmFi.Status();}
    unsigned FilmFiWorkerWorstUs() const {return filmFi.WorstUs();}
    void ShutdownFilmFi(){filmFi.Shutdown();}
    FilmFiDraw TakeFilmFiPeak() {auto peak=filmFiPeak;filmFiPeak={};return peak;}
    VpFilmFi::WorkerWindow TakeFilmFiWorkerWindow() {return filmFi.TakeWindow();}
    const char* ProcessingPath() const {
        if(FilmFiActive())return "filmfi_after_source";
        return CompleteCompositionSelected()?"complete_packet_library_mix":"source_before_blend";
    }
    // Optional subtitle readiness never selects an older movie packet. Smooth
    // Motion still repeats/mixes its normally scheduled source floor; missing
    // cues cannot hold current-source video in either diagnostic flag mode.
    bool SelectSubtitleFallback(uint64_t epoch,uint64_t viewportEpoch,
        const pl_frame& source,const pl_frame& target,const pl_render_params& params,
        int outputWidth,int outputHeight,uint64_t outputContract=0) {
        (void)epoch; (void)viewportEpoch; (void)source; (void)target; (void)params;
        (void)outputWidth; (void)outputHeight; (void)outputContract;
        subtitleFallbackSequence=0;
        subtitleFallbackReason="current-source-only";
        return false;
    }
    const pl_deinterlace_params& DeinterlaceParameters() const { return deinterlace; }
    const pl_filter_config* MixerParameters() const { return mixer; }
    std::string status="Motion: Off";
    void MarkSubmitted(){if(Active() && SelectedPacketSequence()){submittedOutputPts=outputPts;submittedOutputAvailable=true;}}
    // Full resource release remains mandatory for renderer/device teardown.
    void Clear(){ResetHistory(false);filmFi.Disable();filmFiActive=false;}
    // Same-device queue recovery drops every packet and HDR/mix observation.
    // Keeping compiled programs prevents recovery from recompiling each frame.
    void ResetHistoryAfterSourceGap(){ResetHistory(true);}
    // The host has both immutable presentation records and certified a
    // subtitle-only edit. Retain the last two unshown centers in order.
    // Begin still checks the signal, cadence, motion settings and device.
    bool CarryNativeSubtitleChange(uint64_t previousEpoch,uint64_t nextEpoch,
                                   uint64_t nextSequence,bool nextComposition) {
        const size_t n=history.size();
        if(!initialized || !filmFiActive || !settings.Native60() || !ProgressiveMix() ||
           generation!=previousEpoch || previousEpoch==nextEpoch || nativeMode ||
           expectedAfterTrim || nextSequence<4 || lastSequence+1!=nextSequence ||
           lastSourceDiscontinuity || skipOutput || outputs.size()!=1 ||
           !submittedOutputAvailable || submittedOutputPts!=outputPts || n<3 ||
           history[n-3]->pts!=submittedOutputPts || history[n-3]->sequence!=nextSequence-3 ||
           history[n-2]->sequence!=nextSequence-2 || history.back()->sequence!=lastSequence ||
           history.back()->pts!=previousPts || history[n-2]->pts<=submittedOutputPts ||
           history[n-2]->pts>=previousPts)return false;
        // An original remains raw. It does not acquire either normalized
        // pixels or proof of caption absence just because the mode changed.
        for(size_t i=n-2;i<n;++i)
            if(!history[i]->completeComposition)history[i]->rawSubtitleFallback=true;
        nativeSubtitleBoundary=nativeSegment=nextSequence;
        generation=nextEpoch;
        composition=nextComposition;
        return true;
    }
    bool NativeSubtitleTail(uint64_t selected) const {
        return selected && selected<nativeSubtitleBoundary && nativeSubtitleBoundary-selected<=2;
    }

    // The host certifies that only these contiguous, unsubmitted queue
    // entries were retired. Verify both already-owned, not-yet-shown centers.
    // They can straddle an earlier trim, so compare the actual ordered packets
    // rather than assuming that the last input is always selected + 2.
    bool RecoverAfterQueueTrim(uint64_t submitted,size_t removed,uint64_t retained) {
        const size_t n=history.size();
        // A movie batch ends on a display tick inside the selected picture,
        // not necessarily on its source PTS. Require the last tick to have
        // been submitted. Decimated sports still has different anchor rules.
        const bool completeMovieBatch=!settings.filmFiSports && !outputs.empty() &&
            outputs.size()<=3 && outputs.back()==submittedOutputPts;
        if(initialized && filmFiActive && ProgressiveMix() &&
           !expectedAfterTrim && removed && retained>submitted && retained-submitted-1==removed &&
           submitted==lastSequence && !lastSourceDiscontinuity && !skipOutput &&
           submittedOutputAvailable && submittedOutputPts==outputPts && n>=3 &&
           (completeMovieBatch || (settings.Native60() && outputs.size()==1 &&
               history[n-3]->pts==submittedOutputPts)) &&
           history[n-3]->sequence==SelectedPacketSequence() &&
           history[n-3]->sequence<history[n-2]->sequence && history[n-2]->sequence<submitted &&
           history[n-2]->pts>submittedOutputPts && history[n-2]->pts<previousPts &&
           history.back()->sequence==submitted && history.back()->pts==previousPts) {
            expectedAfterTrim=retained;
            return true;
        }
        ResetHistoryAfterSourceGap();
        return false;
    }
    void Bypass(const std::string& reason){Clear();mixing=false;interlaced=false;skipOutput=false;status=reason;}
    // D3D11 wrapping infers blit_src from bind flags. History needs to
    // recreate this plane through libplacebo, which also checks format caps
    // (notably when compute is disabled or typed stores are unavailable).
    static bool CanRetainStagedPlane(pl_tex plane) {
        if(!plane || !plane->params.blit_src || !plane->params.sampleable || !plane->params.format)
            return false;
        const auto caps=plane->params.format->caps;
        return (caps & PL_FMT_CAP_SAMPLEABLE) && (caps & PL_FMT_CAP_BLITTABLE) &&
            (!plane->params.storable || (caps & PL_FMT_CAP_STORABLE));
    }
    bool Active() const{return mixing||interlaced;}
    bool Mixing() const{return mixing;}
    bool ProgressiveMix() const{return mixing && !interlaced;}
    // Only a single progressive output backed by the original timeline can
    // participate in matched-rate scanout verification. Begin has already
    // advanced the clock. An omitted output must still retain its input.
    unsigned MatchedHistoryFrames(uint64_t input) const {
        if (!ProgressiveMix() || outputs.size()!=1 || skipOutput || SubtitleFallbackActive() ||
            !HasCurrentFrame(input) || delay<1) return 0;
        const auto selected=SelectedPacketSequence();
        if (!selected || selected>=input) return 0;
        const auto frames=input-selected;
        // A blending clock can straddle a source timestamp. The policy
        // starts a new measurement whenever the actual offset changes.
        if (frames!=unsigned(delay) && (FilmFiActive() || frames+1!=unsigned(delay))) return 0;
        if (frames>=history.size() || history[history.size()-1-frames]->sequence!=selected ||
            history[history.size()-frames]->sequence!=selected+1) return 0;
        return static_cast<unsigned>(frames);
    }
    EOTF InputEotf() const {return inputEotf;}
    ColorSpace InputColor() const {return inputColor;}
    static bool WillDeinterlace(const MotionConfig::Settings& requested,
        bool inputInterlaced,int inputOrder) {
        const bool knownOrder=requested.fieldOrder!="auto"||inputOrder!=0;
        return requested.deinterlace!="off"&&requested.algorithm!="weave"&&knownOrder&&
            (inputInterlaced||requested.deinterlace=="force");
    }
    static bool WillFilmFi(const MotionConfig::Settings& requested,double sourceHz,
        double displayHz,bool inputInterlaced,int inputOrder) {
        return requested.filmFi && !inputInterlaced &&
            !WillDeinterlace(requested,inputInterlaced,inputOrder) &&
            (requested.filmFiSports
                ? MotionConfig::SportsRate(sourceHz) && MotionConfig::SportsRate(displayHz) &&
                  PresentationConfig::MatchedSourceRate(sourceHz,displayHz)
                : sourceHz>=23 && sourceHz<=30 && displayHz>=47 && displayHz<=61);
    }
    // The capture estimator publishes its first measurement after five seconds.
    // Use the signalled HDMI timing only while that measurement is unavailable.
    static double FilmFiStartupRate(const MotionConfig::Settings& requested,double measuredHz,
        double nominalHz,double displayHz,bool interlaced,int order) {
        return measuredHz==0. && WillFilmFi(requested,nominalHz,displayHz,interlaced,order)
            ? nominalHz : measuredHz;
    }
    // The display clock is shared by both conversions. FilmFI takes precedence
    // and never uses the saved Smooth Motion mode, filter or filter radius.
    static bool WillMix(const MotionConfig::Settings& requested,double sourceHz,
        double displayHz,bool inputInterlaced,int inputOrder) {
        if(WillFilmFi(requested,sourceHz,displayHz,inputInterlaced,inputOrder))return true;
        const double nominalHz=sourceHz*(WillDeinterlace(requested,inputInterlaced,inputOrder)&&
            requested.cadence=="field"?2.0:1.0);
        return MotionConfig::Mix(requested,nominalHz,displayHz);
    }
    // The queue primes before Begin has a measured capture cadence. Use the
    // HDMI mode for that decision, then let the actual temporal path veto it.
    // Auto can also bypass at multiples of the input rate, which are not 1:1.
    static bool AllowsSourceReserve(const MotionConfig::Settings& requested,
        int inputOrder, double inputHz, double displayHz, bool temporalActive) {
        if (temporalActive || WillDeinterlace(requested,false,inputOrder)) return false;
        if (WillFilmFi(requested,inputHz,displayHz,false,inputOrder)) return false;
        if (requested.smoothMotion=="off") return true;
        return requested.smoothMotion=="auto" &&
            PresentationConfig::MatchedSourceRate(inputHz,displayHz) &&
            !WillMix(requested,inputHz,displayHz,false,inputOrder);
    }
    double NlsPreparationMixDuration() const {
        const double unit = sourceDuration / (interlaced && settings.cadence == "field" ? 2.0 : 1.0);
        return mixing && unit > 0.0 ? displayDuration / unit : 1.0;
    }
    pl_frame SubtitlePreparationInput(pl_frame input, pl_render_params& params) const {
        if (Active()) {
            params.deinterlace_params = interlaced ? &deinterlace : nullptr;
            if (interlaced) input.field = input.first_field = topFirst ? PL_FIELD_TOP : PL_FIELD_BOTTOM;
        }
        params.frame_mixer = nullptr;
        return input;
    }
private:
    // At either edge of a preparation interval the newest packet can have
    // a different source layout from the one due for presentation.
    const Stored* PreparationPacket() const {
        const auto selected=SelectedPacketSequence();
        for(const auto& packet:history)if(packet->sequence==selected)return packet.get();
        return history.empty()?nullptr:history.back().get();
    }
public:
    // NLS runs on each source BEFORE output mixing on the current pipeline.
    // Only metadata is copied; no history texture crosses the worker boundary.
    pl_frame NlsPreparationInput(const pl_frame& source, pl_render_params& params) const {
        if (!composition || !Active()) return SubtitlePreparationInput(source,params);
        const Stored* packet = PreparationPacket();
        if (!packet) return {};
        pl_frame input = packet->frame;
        if (nativeMode) {
            bool available = false;
            // The newest lookahead packet need not have been prepared yet.
            for (auto candidate = history.rbegin(); candidate != history.rend() && !available; ++candidate) {
                for (const auto& field : (*candidate)->prepared) if (field.valid) {
                    input = field.frame; available = true; break;
                }
            }
            if (!available) return {};
        }
        input.crop = source.crop; input.rotation = source.rotation;
        input.overlays = nullptr; input.num_overlays = 0;
        params.deinterlace_params = nullptr;
        if (!packet->rawSubtitleFallback) params.deband_params = nullptr;
        params.frame_mixer = nullptr; // Mixing consumes already-processed frames.
        return input;
    }
    bool PreparesComposedSources() const {
        if(!composition || !Active())return false;
        const auto* packet=PreparationPacket();
        return packet ? !packet->rawSubtitleFallback : !pendingComposition;
    }
    const pl_filter_config* CompleteSubtitlePreparationMixer() const {
        // FilmFI always processes sources individually, including during preparation.
        return mixing && !interlaced && !FilmFiActive() ? mixer : nullptr;
    }
    double ScheduledOutputRateHz() const {
        return Active() && initialized && std::isfinite(displayDuration) && displayDuration>0.0
            ? 1.0/displayDuration : 0.0;
    }
    double DelayMs() const{return Active()?delay*sourceDuration*1000.0:0;}
    void Begin(const MotionConfig::Settings& requested,double sourceHz,double displayHz,
        bool inputInterlaced,int inputOrder,uint64_t epoch,uint64_t sequence,double pts,bool discontinuity,
        bool sourceSubtitleComposition=false,bool cadenceRepeat=false,
        EOTF eotf=EOTF::UNKNOWN,ColorSpace color=ColorSpace::UNKNOWN,
        bool subtitlePreparationPending=false,double filmFiPaceHz=0.) {
        // Strength is applied at synthesis and checked on presentation.
        // It cannot invalidate existing source pixels or restart the clock.
        settings.filmFiStrength=requested.filmFiStrength;
        // Provider results carry their own processing identity. Neither these
        // edits nor the final blend uniforms change source pixels or cadence.
        if(MotionConfig::SameNativeProcessingPath(settings,requested))
            settings.filmFiSportsMode=requested.filmFiSportsMode;
        settings.advanced=requested.advanced;
        // Windows mode changes are handled by the host. An edit with
        // switching disabled must leave this same-rate packet history intact.
        settings.filmFiRefreshRate=requested.filmFiRefreshRate;
        settings.filmFiModes=requested.filmFiModes;
        outputs.clear();skipOutput=false;currentPts=pts;subtitleFallbackSequence=0;
        if(!std::isfinite(sourceHz)||sourceHz<=0||!std::isfinite(pts)) {
            Bypass("Motion: source cadence unavailable");outputs.push_back(pts);outputPts=pts;return;
        }
        if(!std::isfinite(displayHz)||displayHz<0)displayHz=0;
        const bool newTopFirst=requested.fieldOrder=="top"||(requested.fieldOrder=="auto"&&inputOrder==1);
        const bool knownOrder=requested.fieldOrder!="auto"||inputOrder!=0;
        const bool newInterlaced=WillDeinterlace(requested,inputInterlaced,inputOrder);
        const double nominalHz=sourceHz*(newInterlaced&&requested.cadence=="field"?2.0:1.0);
        const bool newFilmFi=WillFilmFi(requested,sourceHz,displayHz,inputInterlaced,inputOrder);
        const bool newMix=newFilmFi || MotionConfig::Mix(requested,nominalHz,displayHz);
        if(filmFiActive && newFilmFi) {
            // An edit to the inactive blending preferences cannot flush the film queue.
            settings.smoothMotion=requested.smoothMotion;
            settings.mixer=requested.mixer;
        }
        // Compare successive input packets, independently of what has made
        // it through the display queue. A new transfer or set of primaries
        // invalidates history once, before scheduling any of its draws.
        const bool changed=inputEotf!=eotf || inputColor!=color ||
            filmFiActive!=newFilmFi || (requested.filmFi && previousInputInterlaced!=inputInterlaced) ||
            settings.Fingerprint(false)!=requested.Fingerprint(false)||generation!=epoch||
            interlaced!=newInterlaced||mixing!=newMix||composition!=sourceSubtitleComposition||(newInterlaced&&topFirst!=newTopFirst)||
            (sourceDuration>0&&std::abs(1.0/sourceDuration-sourceHz)>(std::max)(0.05,sourceHz*0.001))||
            (std::abs(measuredDisplayHz-displayHz)>(std::max)(0.1,displayHz*0.001));
        // One-shot queue proof. A reset, mismatched timestamp or another
        // source missing before the retained head still requires re-priming.
        const auto retained=expectedAfterTrim;
        expectedAfterTrim=0;
        if(!retained && cadenceRepeat && initialized && !changed && discontinuity==lastSourceDiscontinuity &&
            sequence==lastSequence && pts==previousPts && Active()) {
            if(submittedOutputAvailable && !history.empty()) {
                outputPts=submittedOutputPts;
                outputs.push_back(outputPts);
            } else skipOutput=true;
            return; // No new source fact, cadence tick, or history reset.
        }
        if(retained && sequence==retained && !changed && !discontinuity && !cadenceRepeat &&
           std::abs((pts-previousPts)*sourceHz-double(sequence-lastSequence))<=.02) {
            nativeSegment=sequence;
        } else if(retained||changed||discontinuity||(initialized&&(sequence!=lastSequence+1||pts<=previousPts||pts-previousPts>2.5/sourceHz))) {
            const bool forwardGap=!changed && !discontinuity && initialized &&
                sequence>lastSequence && sequence-lastSequence>1 && pts>previousPts;
            if(forwardGap)ResetHistoryAfterSourceGap();
            else Clear();
        }
        // A cadence repeat above keeps its first immutable packet and kind.
        pendingComposition=subtitlePreparationPending;
        inputEotf=eotf;inputColor=color;
        settings=requested;generation=epoch;interlaced=newInterlaced;mixing=newMix;composition=sourceSubtitleComposition;
        topFirst=newTopFirst;measuredDisplayHz=displayHz;
        previousInputInterlaced=inputInterlaced;
        filmFiActive=newFilmFi;
        sourceDuration=1.0/sourceHz;
        deinterlace.algo=requested.algorithm=="bob"?PL_DEINTERLACE_BOB:requested.algorithm=="yadif"?PL_DEINTERLACE_YADIF:PL_DEINTERLACE_BWDIF;
        deinterlace.skip_spatial_check=requested.skipSpatial;
        mixer=nullptr;
        if(!filmFiActive) {
            for(const pl_filter_preset* p=pl_frame_mixers;p->name;++p)
                if(requested.mixer==p->name){mixer=p->filter;break;}
        }
        delay=filmFiActive?int(FilmFiStride()):mixing?static_cast<int>(std::ceil(mixer&&mixer->kernel?mixer->kernel->radius:1.0))+1:interlaced?1:0;
        if(!Active()) {
            outputs.push_back(pts);outputPts=pts;
            status=requested.smoothMotion!="off"&&displayHz<=0?"Motion: display cadence unavailable":
                requested.deinterlace!="off"&&inputInterlaced&&!knownOrder?"Deinterlacing: field order unavailable (select Top/Bottom first)":"Motion: bypassed";
            if(requested.smoothMotion=="off"&&!inputInterlaced)status="Motion: Off";
            previousPts=pts;lastSequence=sequence;lastSourceDiscontinuity=discontinuity;return;
        }
        // Both interpolation and blending use the display clock. Deinterlacing
        // produces the configured number of fields or frames per source.
        // Do not move nextOutput or reset source history as DXGI feedback
        // settles. New increments alone determine the cadence of future draws.
        if(filmFiActive && settings.filmFiSports) {
            // No synthetic display clock for Sports. One slot per source,
            // including real B on a veto. Tiny rate differences must never
            // accumulate into a second tick or shift the interpolation phase.
            if(!initialized)sportsOrigin=sequence;
            initialized=true;
            displayDuration=sourceDuration;
            const auto stride=FilmFiStride();
            outputPts=history.size()>=stride ? history[history.size()-stride]->pts : pts-stride*sourceDuration;
            outputs.push_back(outputPts);
            status=settings.Native60()?std::string("FilmFI Native 60 ")+
                (settings.FiveSamples()?(settings.AdaptiveExposure()?"Five-Sample Adaptive ":"Five-Sample "):
                 settings.AdaptiveExposure()?"Adaptive ":settings.filmFiSportsMode=="native_ultra"?"Ultra ":"")+
                std::to_string(settings.filmFiStrength)+
                "%; progressive; buffer 2 frames":"FilmFI Sports "+std::to_string(settings.filmFiSportsFps)+"->60 "+
                (settings.SportsEffect()=="standard"?"":settings.SportsEffect()+" ")+
                std::to_string(settings.filmFiStrength)+"%; progressive; buffer "+std::to_string(stride)+" frames";
            previousPts=pts;lastSequence=sequence;lastSourceDiscontinuity=discontinuity;
            return;
        }
        const bool corrected=filmFiActive && filmFiPaceHz>0. &&
            filmFiPaceHz<=displayHz && filmFiPaceHz>=displayHz*0.998;
        const double outputHz = corrected ? filmFiPaceHz : mixing ? displayHz : nominalHz;
        displayDuration=1.0/outputHz;
        double start=pts-delay*sourceDuration;
        double end=start+sourceDuration;
        // A certified trim advances capture before the two owned movie
        // pictures are displayed. Give each its own normal interval. At the
        // first retained picture skip only the retired display ticks, never
        // backfill the hole with stale repeats or synthesize across it.
        if(filmFiActive && nativeSegment && history.size()>=2) {
            const auto& center=*history[history.size()-2];
            if(center.sequence<=nativeSegment) {
                start=center.pts;
                end=(std::min)(start+sourceDuration,history.back()->pts);
                if(center.sequence==center.nativeSegment && nextOutput<start-1e-8)
                    nextOutput+=std::ceil((start-nextOutput-1e-8)/displayDuration)*displayDuration;
                // Small capture timestamp jitter must not reselect the
                // already submitted picture at the leading edge.
                nextOutput=(std::max)(start,nextOutput);
            }
        }
        if(!initialized){nextOutput=start;initialized=true;}
        while(nextOutput<end-1e-8&&outputs.size()<16){outputs.push_back(nextOutput);nextOutput+=displayDuration;}
        if(outputs.size()==16&&nextOutput<end-1e-8){Clear();outputs.push_back(pts);mixing=false;interlaced=false;status="Motion: output cadence exceeds bounded live budget";return;}
        skipOutput=outputs.empty();
        if(!skipOutput)outputPts=outputs.front();
        status=(filmFiActive?"FilmFI "+std::to_string(settings.filmFiStrength)+"%":
            mixing?"Smooth motion: "+requested.mixer:"Smooth motion: bypassed")+
            (interlaced?"; deinterlacing: "+requested.algorithm+(topFirst?" TFF":" BFF"):"; progressive")+
            "; buffer "+std::to_string(delay)+" frame(s)"+
            (RawSubtitleFallback()?"; subtitles using original pixels":composition?"; subtitles synchronized":"");
        previousPts=pts;lastSequence=sequence;lastSourceDiscontinuity=discontinuity;
    }
    bool Capture(pl_gpu device,const pl_frame& source,uint64_t sequence,pl_tex subtitleLayer=nullptr,pl_rect2d layerBounds={},bool* capturedNew=nullptr) {
        // A successful duplicate keeps its first immutable GPU packet. The
        // host must bind presentation metadata only when this receipt is true.
        if(capturedNew)*capturedNew=false;
        if(gpu && gpu!=device)Clear(); // Release resources with their original GPU owner.
        gpu=device;if(!Active())return true;
        auto fail=[&](const char* reason) {
            if(composition)Clear(); // Never mix around a partially captured packet.
            status=reason;
            return false;
        };
        if(!history.empty()&&history.back()->pts==currentPts)return true;
        // Recycle the oldest slot once the bounded history is full. Copies
        // and draws share the same ordered GPU queue, so reuse cannot overwrite
        // pixels before their earlier render command consumes them.
        std::unique_ptr<Stored> stored;
        if(history.size()==8){
            motionPeak.Retire(sourceRenderer,history.front()->signature);
            stored=std::move(history.front());history.pop_front();
        }
        else stored=std::make_unique<Stored>();
        stored->gpu=device;stored->pts=currentPts;stored->sequence=sequence;
        stored->nativeSegment=nativeSegment;
        stored->nativePrepare={};stored->hasSubtitle=false;stored->hdrSourceAvailable=false;
        stored->cueMixEvidence={};stored->cueMixEvidenceAnnotated=false;
        stored->completeComposition=false;stored->completeOutput.valid=false;
        for(auto& field:stored->prepared)field.valid=false;
        for(auto& field:stored->processed)field.valid=false;
        if(FilmFiActive() || pendingComposition || stored->rawSubtitleFallback)stored->presentation={};
        stored->rawSubtitleFallback=pendingComposition;
        stored->sports={};
        stored->subtitleBounds={};
        stored->frame=source;stored->frame.overlays=nullptr;stored->frame.num_overlays=0;
        if(source.repr.dovi){stored->dovi=*source.repr.dovi;stored->frame.repr.dovi=&stored->dovi;}
        stored->frame.prev=nullptr;stored->frame.next=nullptr;stored->signature=nextSignature++;
        // First null every borrowed plane so partial failure cannot destroy it.
        for(int p=0;p<source.num_planes;++p)stored->frame.planes[p].texture=nullptr;
        for(int p=0;p<source.num_planes;++p){
            const pl_tex original=source.planes[p].texture;
            if(!original||!original->params.blit_src){return fail("Motion: source texture cannot be retained");}
            pl_tex_params params=original->params;params.initial_data=nullptr;params.user_data=nullptr;
            params.import_handle=static_cast<pl_handle_type>(0);params.export_handle=static_cast<pl_handle_type>(0);
            params.blit_src=true;params.blit_dst=true;params.sampleable=true;
            // Only GPU copies populate history. A direct-upload fallback must
            // not turn an existing GPU-only slot into a host upload texture.
            params.host_writable=false;
            if(!pl_tex_recreate(device,&stored->textures[p],&params)){return fail("Motion: history texture allocation failed");}
            stored->frame.planes[p].texture=stored->textures[p];
            if(!stored->frame.planes[p].texture){return fail("Motion: history texture allocation failed");}
            pl_tex_blit_params copy{};copy.src=original;copy.dst=stored->frame.planes[p].texture;
            pl_tex_blit(device,&copy);
        }
        if(subtitleLayer) {
            if(!subtitleLayer->params.blit_src || subtitleLayer->params.w!=source.planes[0].texture->params.w ||
                subtitleLayer->params.h!=source.planes[0].texture->params.h) {
                return fail("Motion: subtitle layer cannot be retained");
            }
            if(layerBounds.x1<=layerBounds.x0 || layerBounds.y1<=layerBounds.y0)
                layerBounds={0,0,subtitleLayer->params.w,subtitleLayer->params.h};
            layerBounds.x0=(std::max)(0,layerBounds.x0);
            layerBounds.y0=(std::max)(0,layerBounds.y0);
            layerBounds.x1=(std::min)(subtitleLayer->params.w,layerBounds.x1);
            layerBounds.y1=(std::min)(subtitleLayer->params.h,layerBounds.y1);
            // Field parity is defined in the full source raster. An even
            // upper boundary keeps ROI-local parity identical to source parity.
            if(interlaced){layerBounds.y0&=~1;layerBounds.y1=(std::min)(subtitleLayer->params.h,(layerBounds.y1+1)&~1);}
            if(layerBounds.x1<=layerBounds.x0 || layerBounds.y1<=layerBounds.y0) {
                return fail("Motion: subtitle layer bounds are empty");
            }
            pl_tex_params params=subtitleLayer->params;
            params.w=layerBounds.x1-layerBounds.x0;
            params.h=layerBounds.y1-layerBounds.y0;
            params.initial_data=nullptr;params.user_data=nullptr;
            params.import_handle=static_cast<pl_handle_type>(0);
            params.export_handle=static_cast<pl_handle_type>(0);
            params.blit_src=true;params.blit_dst=true;params.sampleable=true;
            if(!pl_tex_recreate(device,&stored->subtitle,&params)){
                return fail("Motion: subtitle layer allocation failed");
            }
            pl_tex_blit_params copy{};
            copy.src=subtitleLayer;copy.dst=stored->subtitle;
            copy.src_rc.x0=layerBounds.x0;copy.src_rc.y0=layerBounds.y0;
            copy.src_rc.x1=layerBounds.x1;copy.src_rc.y1=layerBounds.y1;
            copy.src_rc.z0=0;copy.src_rc.z1=1;
            copy.dst_rc.x0=0;copy.dst_rc.y0=0;
            copy.dst_rc.x1=params.w;copy.dst_rc.y1=params.h;
            copy.dst_rc.z0=0;copy.dst_rc.z1=1;
            pl_tex_blit(device,&copy);
            stored->subtitleBounds=layerBounds;
        } else pl_tex_destroy(device,&stored->subtitle);
        history.push_back(std::move(stored));
        while(history.size()>8)history.pop_front();
        if(capturedNew)*capturedNew=true;
        return true;
    }
    bool CaptureComposition(pl_gpu device,const pl_frame& cleanRgbFullRaster,
        pl_tex subtitleRgbaFullRaster,uint64_t sequence,pl_rect2d layerBounds={},bool* capturedNew=nullptr) {
        if(capturedNew)*capturedNew=false;
        if(!composition||NativeCompositionRequired()||RawSubtitleFallback())return false;
        if(nativeMode){Clear();nativeMode=false;}
        const bool normalized=cleanRgbFullRaster.num_planes==1 &&
            cleanRgbFullRaster.planes[0].texture &&
            cleanRgbFullRaster.planes[0].components>=3 &&
            cleanRgbFullRaster.repr.sys==PL_COLOR_SYSTEM_RGB &&
            cleanRgbFullRaster.repr.levels==PL_COLOR_LEVELS_FULL &&
            cleanRgbFullRaster.repr.alpha==PL_ALPHA_NONE &&
            !cleanRgbFullRaster.repr.dovi &&
            !cleanRgbFullRaster.lut &&
            !cleanRgbFullRaster.icc && !cleanRgbFullRaster.profile.data &&
            !cleanRgbFullRaster.acquire && !cleanRgbFullRaster.release &&
                  !cleanRgbFullRaster.planes[0].texture->params.user_data &&
            !cleanRgbFullRaster.overlays && cleanRgbFullRaster.num_overlays==0 &&
            std::abs(cleanRgbFullRaster.crop.x0)<0.001f &&
            std::abs(cleanRgbFullRaster.crop.y0)<0.001f &&
            std::abs(cleanRgbFullRaster.crop.x1-cleanRgbFullRaster.planes[0].texture->params.w)<0.001f &&
            std::abs(cleanRgbFullRaster.crop.y1-cleanRgbFullRaster.planes[0].texture->params.h)<0.001f;
        if(!normalized) {
            Clear();status="Motion: subtitle picture is not normalized RGB";return false;
        }
        if(!history.empty()) {
            const auto& prior=history.back()->frame;
            const pl_tex priorTexture=prior.planes[0].texture;
            const pl_tex currentTexture=cleanRgbFullRaster.planes[0].texture;
            if(!priorTexture || priorTexture->params.w!=currentTexture->params.w ||
                priorTexture->params.h!=currentTexture->params.h ||
                prior.color.primaries!=cleanRgbFullRaster.color.primaries ||
                prior.color.transfer!=cleanRgbFullRaster.color.transfer) {
                Clear();status="Motion: subtitle picture format changed";return false;
            }
        }
        return Capture(device,cleanRgbFullRaster,sequence,subtitleRgbaFullRaster,layerBounds,capturedNew);
    }
    // This explicit packet kind also applies to normalized no-caption sources.
    // The first capture owns its immutable pixels and marker; a duplicate may
    // not relabel them with a later preparation result for the same PTS.
    bool CaptureCompleteComposition(pl_gpu device,const pl_frame& completeRgb,
        uint64_t sequence,bool hasSubtitle,bool* capturedNew=nullptr) {
        if(capturedNew)*capturedNew=false;
        if(!mixing||!composition||interlaced)return false;
        if(gpu&&gpu!=device)Clear();
        if(!history.empty()&&history.back()->pts==currentPts) {
            if(history.back()->sequence==sequence&&history.back()->completeComposition)return true;
            status="Motion: complete packet duplicate identity or kind changed";return false;
        }
        bool added=false;
        if(!CaptureComposition(device,completeRgb,nullptr,sequence,{},&added))return false;
        if(added) {
            history.back()->completeComposition=true;
            history.back()->hasSubtitle=hasSubtitle;
        }
        if(capturedNew)*capturedNew=added;
        return true;
    }
    // Explicit late-current completion, not an ordinary duplicate capture. The
    // caller must bind a newly complete current cue to the same immutable source
    // and preparation context. Only the latest no-cue packet can be upgraded.
    // Build a private replacement first so allocation/validation failure leaves
    // the original pixels, metadata, history and output clock intact.
    bool ReviseCompleteComposition(pl_gpu device,const pl_frame& completeRgb,
        uint64_t sequence,bool* revised=nullptr) {
        if(revised)*revised=false;
        if(!mixing||!composition||interlaced||gpu!=device||history.empty())return false;
        const auto& prior=*history.back();
        if(prior.sequence!=sequence||prior.pts!=currentPts||!prior.completeComposition||
            prior.hasSubtitle||prior.subtitle||completeRgb.num_planes!=1||
            !completeRgb.planes[0].texture||completeRgb.planes[0].components<3||
            completeRgb.repr.sys!=PL_COLOR_SYSTEM_RGB||completeRgb.repr.levels!=PL_COLOR_LEVELS_FULL||
            completeRgb.repr.alpha!=PL_ALPHA_NONE||completeRgb.repr.dovi||completeRgb.lut||
            completeRgb.icc||completeRgb.profile.data||completeRgb.acquire||completeRgb.release||
            completeRgb.overlays||completeRgb.num_overlays||
            completeRgb.planes[0].texture->params.user_data)return false;
        const auto& before=prior.frame.planes[0];const auto& after=completeRgb.planes[0];
        const auto input=after.texture;
        if(!before.texture||!input->params.blit_src||
            input->params.w!=before.texture->params.w||input->params.h!=before.texture->params.h||
            input->params.format!=before.texture->params.format||
            !pl_color_space_equal(&prior.frame.color,&completeRgb.color)||
            !pl_color_repr_equal(&prior.frame.repr,&completeRgb.repr)||
            prior.frame.rotation!=completeRgb.rotation||
            after.components!=before.components||after.shift_x!=before.shift_x||
            after.shift_y!=before.shift_y||after.flipped!=before.flipped||
            after.address_mode!=before.address_mode||
            std::abs(completeRgb.crop.x0)>0.001f||std::abs(completeRgb.crop.y0)>0.001f||
            std::abs(completeRgb.crop.x1-input->params.w)>0.001f||
            std::abs(completeRgb.crop.y1-input->params.h)>0.001f)return false;
        for(int c=0;c<after.components;++c)
            if(after.component_mapping[c]!=before.component_mapping[c])return false;
        std::unique_ptr<Stored> replacement;
        try { replacement=std::make_unique<Stored>(); }
        catch(...) { return false; }
        replacement->gpu=device;replacement->pts=prior.pts;replacement->sequence=prior.sequence;
        replacement->nativeSegment=prior.nativeSegment;
        replacement->frame=completeRgb;
        replacement->hdrSource=prior.hdrSource;
        replacement->hdrSourceAvailable=prior.hdrSourceAvailable;
        replacement->frame.planes[0].texture=nullptr;
        replacement->frame.prev=nullptr;replacement->frame.next=nullptr;
        auto storage=input->params;storage.initial_data=nullptr;storage.user_data=nullptr;
        storage.import_handle=static_cast<pl_handle_type>(0);storage.export_handle=static_cast<pl_handle_type>(0);
        storage.blit_src=true;storage.blit_dst=true;storage.sampleable=true;
        if(!pl_tex_recreate(device,&replacement->textures[0],&storage))return false;
        replacement->frame.planes[0].texture=replacement->textures[0];
        pl_tex_blit_params copy{};copy.src=input;copy.dst=replacement->textures[0];
        pl_tex_blit(device,&copy);
        replacement->completeComposition=true;replacement->hasSubtitle=true;
        replacement->signature=nextSignature++;
        motionPeak.Retire(sourceRenderer,prior.signature);
        history.back()=std::move(replacement);
        subtitleFallbackSequence=0;subtitleFallbackReason="current-cue-recovered";
        if(revised)*revised=true;
        return true;
    }
    // The callback owns its shader inputs and may use scratch textures only for
    // the duration of a call. Capture immediately copies raw planes; prepared
    // field pictures and layers are copied when the output field is rendered.
    bool CaptureNativeComposition(pl_gpu device,const pl_frame& raw,
        uint64_t sequence,NativePrepare prepare,bool hasSubtitle=false,bool* capturedNew=nullptr) {
        if(capturedNew)*capturedNew=false;
        if(!NativeCompositionRequired()||!prepare)return false;
        if(!history.empty()&&history.back()->pts==currentPts) {
            if(history.back()->sequence==sequence)return true;
            status="Motion: duplicate subtitle PTS changed source identity";return false;
        }
        if(raw.num_planes<1||raw.num_planes>PL_MAX_PLANES||!raw.planes[0].texture||
            raw.acquire||raw.release||raw.icc||raw.profile.data||raw.lut||
            raw.overlays||raw.num_overlays||
            (raw.repr.sys==PL_COLOR_SYSTEM_DOLBYVISION&&!raw.repr.dovi)) {
            Clear();status="Motion: native subtitle packet has borrowed metadata";return false;
        }
        for(int p=0;p<raw.num_planes;++p)
            if(!raw.planes[p].texture||raw.planes[p].texture->params.user_data) {
                Clear();status="Motion: native subtitle packet has borrowed texture";return false;
            }
        if(!nativeMode){if(!history.empty())Clear();nativeMode=true;}
        if(!history.empty()) {
            const auto& prior=history.back()->frame;
            bool compatible=prior.num_planes==raw.num_planes&&
                prior.repr.sys==raw.repr.sys&&prior.repr.levels==raw.repr.levels&&
                prior.repr.alpha==raw.repr.alpha&&
                pl_bit_encoding_equal(&prior.repr.bits,&raw.repr.bits)&&
                prior.color.primaries==raw.color.primaries&&
                prior.color.transfer==raw.color.transfer;
            for(int p=0;compatible&&p<raw.num_planes;++p) {
                const auto& a=prior.planes[p];const auto& b=raw.planes[p];
                compatible=a.texture->params.w==b.texture->params.w&&
                    a.texture->params.h==b.texture->params.h&&
                    a.texture->params.format==b.texture->params.format&&
                    a.components==b.components&&a.shift_x==b.shift_x&&
                    a.shift_y==b.shift_y&&a.flipped==b.flipped&&
                    a.address_mode==b.address_mode;
                for(int c=0;compatible&&c<a.components;++c)
                    compatible=a.component_mapping[c]==b.component_mapping[c];
            }
            if(!compatible){Clear();status="Motion: native subtitle picture format changed";return false;}
        }
        bool added=false;
        if(!Capture(device,raw,sequence,nullptr,{},&added))return false;
        auto& packet=*history.back();
        packet.nativePrepare=std::move(prepare);packet.hasSubtitle=hasSubtitle;
        if(raw.repr.dovi){packet.dovi=*raw.repr.dovi;packet.frame.repr.dovi=&packet.dovi;}
        else packet.frame.repr.dovi=nullptr;
        if(capturedNew)*capturedNew=added;
        return true;
    }
    bool PrepareNativeField(size_t index,int fieldIndex) {
        if(index>=history.size()||fieldIndex<0||fieldIndex>1)return false;
        Stored& packet=*history[index];
        auto& prepared=packet.prepared[fieldIndex];
        const Stored* prev=index?history[index-1].get():nullptr;
        const Stored* next=index+1<history.size()?history[index+1].get():nullptr;
        if (packet.presentation.valid) {
            const auto& crop=packet.presentation.sourceCrop;
            const pl_rect2df presented={float(crop.x0),float(crop.y0),
                float(crop.x1),float(crop.y1)};
            if(prev&&!CompatiblePresentation(packet,*prev,presented))prev=nullptr;
            if(next&&!CompatiblePresentation(packet,*next,presented))next=nullptr;
        }
        const uint64_t prevSignature=prev?prev->signature:0;
        const uint64_t nextSignature=next?next->signature:0;
        pl_deinterlace_params effective=deinterlace;
        if(!prev||!next)effective.algo=PL_DEINTERLACE_BOB;
        if(prepared.valid&&prepared.prevSignature==prevSignature&&
            prepared.nextSignature==nextSignature&&prepared.algorithm==effective.algo)
            return true;
        if(!packet.nativePrepare){status="Motion: native subtitle callback missing";return false;}
        pl_frame field=packet.frame;
        field.crop={0,0,float(packet.frame.planes[0].texture->params.w),
            float(packet.frame.planes[0].texture->params.h)};
        field.rotation=PL_ROTATION_0;
        field.first_field=topFirst?PL_FIELD_TOP:PL_FIELD_BOTTOM;
        field.field=fieldIndex?pl_field_other(field.first_field):field.first_field;
        field.prev=prev?&prev->frame:nullptr;
        field.next=next?&next->frame:nullptr;
        pl_frame clean{};pl_tex layer=nullptr;pl_rect2d bounds{};
        if(!packet.nativePrepare(field,effective,clean,layer,bounds)) {
            status="Motion: native subtitle field preparation failed";return false;
        }
        const pl_tex input=clean.num_planes==1?clean.planes[0].texture:nullptr;
        if(!input||clean.planes[0].components<3||
            clean.repr.sys!=PL_COLOR_SYSTEM_RGB||
            clean.repr.levels!=PL_COLOR_LEVELS_FULL||clean.repr.alpha!=PL_ALPHA_NONE||
            clean.repr.dovi||clean.lut||clean.icc||clean.profile.data||
            clean.acquire||clean.release||clean.overlays||clean.num_overlays||
            !input->params.blit_src||input->params.user_data||
            input->params.w!=field.planes[0].texture->params.w||
            input->params.h!=field.planes[0].texture->params.h||
            std::abs(clean.crop.x0)>0.001f||std::abs(clean.crop.y0)>0.001f||
            std::abs(clean.crop.x1-input->params.w)>0.001f||
            std::abs(clean.crop.y1-input->params.h)>0.001f) {
            status="Motion: native subtitle callback returned invalid RGB";return false;
        }
        pl_tex_params params=input->params;
        params.initial_data=nullptr;params.user_data=nullptr;
        params.import_handle=static_cast<pl_handle_type>(0);
        params.export_handle=static_cast<pl_handle_type>(0);
        params.sampleable=true;params.blit_dst=true;params.blit_src=true;
        if(!pl_tex_recreate(gpu,&prepared.texture,&params)) {
            status="Motion: native field allocation failed";return false;
        }
        pl_tex_blit_params copy{};copy.src=input;copy.dst=prepared.texture;
        pl_tex_blit(gpu,&copy);
        prepared.frame=clean;
        prepared.frame.planes[0].texture=prepared.texture;
        prepared.frame.rotation=PL_ROTATION_0;
        prepared.frame.field=PL_FIELD_NONE;prepared.frame.first_field=PL_FIELD_NONE;
        prepared.frame.prev=nullptr;prepared.frame.next=nullptr;
        prepared.frame.overlays=nullptr;prepared.frame.num_overlays=0;
        prepared.subtitleBounds={};
        if(layer) {
            if(!layer->params.blit_src||layer->params.user_data||
                layer->params.w!=input->params.w||layer->params.h!=input->params.h) {
                status="Motion: native subtitle callback returned invalid layer";return false;
            }
            if(bounds.x1<=bounds.x0||bounds.y1<=bounds.y0)
                bounds={0,0,layer->params.w,layer->params.h};
            bounds.x0=(std::max)(0,bounds.x0);bounds.y0=(std::max)(0,bounds.y0);
            bounds.x1=(std::min)(layer->params.w,bounds.x1);
            bounds.y1=(std::min)(layer->params.h,bounds.y1);
            if(bounds.x1<=bounds.x0||bounds.y1<=bounds.y0) {
                status="Motion: native subtitle layer bounds are empty";return false;
            }
            pl_tex_params layerParams=layer->params;
            layerParams.w=bounds.x1-bounds.x0;layerParams.h=bounds.y1-bounds.y0;
            layerParams.initial_data=nullptr;layerParams.user_data=nullptr;
            layerParams.import_handle=static_cast<pl_handle_type>(0);
            layerParams.export_handle=static_cast<pl_handle_type>(0);
            layerParams.sampleable=true;layerParams.blit_dst=true;layerParams.blit_src=true;
            if(!pl_tex_recreate(gpu,&prepared.subtitle,&layerParams)) {
                status="Motion: native subtitle layer allocation failed";return false;
            }
            pl_tex_blit_params layerCopy{};
            layerCopy.src=layer;layerCopy.dst=prepared.subtitle;
            layerCopy.src_rc={bounds.x0,bounds.y0,0,bounds.x1,bounds.y1,1};
            layerCopy.dst_rc={0,0,0,layerParams.w,layerParams.h,1};
            pl_tex_blit(gpu,&layerCopy);
            prepared.subtitleBounds=bounds;
        } else pl_tex_destroy(gpu,&prepared.subtitle);
        prepared.prevSignature=prevSignature;prepared.nextSignature=nextSignature;
        prepared.algorithm=effective.algo;prepared.signature=this->nextSignature++;
        prepared.valid=true;
        return true;
    }
    struct NativeEntry {size_t index;int field;double offset;};
    std::vector<NativeEntry> NativeEntriesForOutput() const {
        std::vector<NativeEntry> all;
        const bool fields=interlaced&&settings.cadence=="field";
        const double unit=sourceDuration/(fields?2.0:1.0);
        all.reserve(history.size()*(fields?2:1));
        for(size_t i=0;i<history.size();++i)
            for(int f=0;f<(fields?2:1);++f)
                all.push_back({i,f,(history[i]->pts+f*unit-outputPts)/unit});
        if(all.empty())return all;
        if(!mixing) {
            NativeEntry selected=all.front();
            for(const auto& entry:all)if(entry.offset<=1e-6)selected=entry;
            return {selected};
        }
        std::vector<NativeEntry> selected;
        if(!mixer||!mixer->kernel||mixer->kernel==&pl_filter_function_oversample) {
            // Built-in oversample integrates the current frame through one
            // display interval, then needs the first frame beyond that span.
            size_t current=0;
            for(size_t i=0;i<all.size();++i)
                if(all[i].offset<=1e-6)current=i;
            const double interval=displayDuration/unit;
            selected.push_back(all[current]);
            bool endpoint=false;
            for(size_t i=current+1;i<all.size();++i) {
                selected.push_back(all[i]);
                if(all[i].offset>interval+1e-6){endpoint=true;break;}
            }
            if(!endpoint&&selected.size()==1&&current+1<all.size())
                selected.push_back(all[current+1]);
        } else {
            pl_render_params radiusParams=pl_render_fast_params;
            radiusParams.frame_mixer=mixer;
            const double radius=pl_frame_mix_radius(&radiusParams)*
                (std::max)(1.0,displayDuration/unit)+1e-6;
            for(const auto& entry:all)
                if(std::abs(entry.offset)<=radius)selected.push_back(entry);
            if(selected.empty()) {
                NativeEntry nearest=all.front();double distance=std::abs(nearest.offset);
                for(const auto& entry:all)if(std::abs(entry.offset)<distance) {
                    nearest=entry;distance=std::abs(entry.offset);
                }
                selected.push_back(nearest);
            }
        }
        if(composition && !interlaced) {
            // A wide mixer must not reach across a raw/RGB boundary. Until
            // both original packets have exact clear evidence, use only the
            // scheduled floor, including when the filter omits that floor.
            const auto sequence=SelectedPacketSequence();
            size_t floor=0;
            while(floor<history.size() && history[floor]->sequence!=sequence)++floor;
            if(floor==history.size())return {};
            const auto& a=*history[floor];
            for(const auto& entry:selected) {
                const auto& b=*history[entry.index];
                if(a.rawSubtitleFallback!=b.rawSubtitleFallback ||
                    (a.rawSubtitleFallback && !ClearCuePair(a,b)))return {{floor,0,0.0}};
            }
        }
        return selected;
    }
    bool PreflightCompositionOutput() {
        if(!composition||!Active())return true;
        if(history.empty()||!gpu){status="Motion: subtitle picture history unavailable";return false;}
        if(!CompositionOutputReady()){
            status="Motion: subtitle composition buffering";return false;
        }
        if(!nativeMode)return true;
        const bool fields=interlaced&&settings.cadence=="field";
        const double unit=sourceDuration/(fields?2.0:1.0);
        size_t cueIndex=history.size();
        for(size_t i=0;i<history.size();++i)
            if(history[i]->pts<=outputPts+1e-8)cueIndex=i;
        if(cueIndex<history.size()) {
            const int field=fields&&outputPts>=history[cueIndex]->pts+unit-1e-8?1:0;
            if(!PrepareNativeField(cueIndex,field)){Clear();return false;}
        }
        for(const auto& entry:NativeEntriesForOutput())
            if(!PrepareNativeField(entry.index,entry.field)){Clear();return false;}
        return true;
    }
    // Source peak-detection history must not be reset by the inexpensive
    // output passes (which deliberately have peak detection disabled).
    pl_renderer ProcessingRenderer(pl_renderer fallback) {
        if(!Active()||!gpu||history.empty())return fallback;
        if(!sourceRenderer) {
            sourceRenderer=pl_renderer_create(nullptr,gpu);
            if(sourceRenderer)++processingStatistics.sourceRendererCreations;
        }
        return sourceRenderer?sourceRenderer:fallback;
    }
    static bool SameCrop(const pl_rect2df& a,const pl_rect2df& b) {
        return a.x0==b.x0&&a.y0==b.y0&&a.x1==b.x1&&a.y1==b.y1;
    }
    static bool MatchesProcessedOutput(const Stored::OutputContract& cached,
        const pl_frame& source,const pl_frame& target,const pl_render_params& params,
        uint64_t epoch,int width,int height,bool frozenOutputContract=false,
        bool ignoreSourceAnalysis=false) {
        const auto peak=params.peak_detect_params?params.peak_detect_params->analysis_crop:pl_rect2df{};
        if(!cached.valid||cached.epoch!=epoch||cached.width!=width||cached.height!=height||
            cached.sourceRotation!=source.rotation||cached.targetRotation!=target.rotation||
            !SameCrop(cached.sourceCrop,source.crop)||!SameCrop(cached.targetCrop,target.crop))return false;
        // The host defers acquiring the swapchain until packet selection. Its
        // immutable output-contract annotation plus processing epoch binds all
        // target/profile settings even though this provisional target has no
        // color/representation metadata yet. Standalone callers use full keys.
        if(frozenOutputContract)return true;
        if((!ignoreSourceAnalysis&&!SameCrop(cached.peakCrop,peak))||
            cached.hooks.size()!=size_t(params.num_hooks)||
            !pl_color_space_equal(&cached.targetColor,&target.color)||
            !pl_color_repr_equal(&cached.targetRepr,&target.repr)||cached.targetLut!=target.lut||
            cached.targetIcc!=target.icc||cached.profileSignature!=target.profile.signature)return false;
        for(int h=0;h<params.num_hooks;++h)
            if(cached.hooks[h]!=params.hooks[h]->signature)return false;
        return true;
    }
    bool ProcessSource(pl_renderer renderer,size_t index,int fieldIndex,
        const pl_frame& source,const pl_frame& target,pl_render_params& params,
        uint64_t epoch,Stored::Processed*& result,DeadlineDispatchTrace* trace) {
        auto& packet=*history[index];
        if(nativeMode&&!PrepareNativeField(index,fieldIndex))return false;
        pl_frame input=nativeMode?packet.prepared[fieldIndex].frame:packet.frame;
        input.crop=source.crop;input.rotation=source.rotation;
        uint64_t prevSignature=0,nextSignature=0;
        pl_deinterlace_params algorithm=deinterlace;
        if(interlaced&&!nativeMode) {
            input.first_field=topFirst?PL_FIELD_TOP:PL_FIELD_BOTTOM;
            input.field=fieldIndex?pl_field_other(input.first_field):input.first_field;
            input.prev=index&&CompatiblePresentation(packet,*history[index-1],source.crop)?&history[index-1]->frame:nullptr;
            input.next=index+1<history.size()&&CompatiblePresentation(packet,*history[index+1],source.crop)?&history[index+1]->frame:nullptr;
            prevSignature=input.prev?history[index-1]->signature:0;
            nextSignature=input.next?history[index+1]->signature:0;
            if(!input.prev||!input.next)algorithm.algo=PL_DEINTERLACE_BOB;
        }
        const uint64_t inputSignature=nativeMode?packet.prepared[fieldIndex].signature:packet.signature;
        auto& cached=packet.processed[fieldIndex];
        std::vector<uint64_t> hookSignatures;
        for(int h=0;h<params.num_hooks;++h)hookSignatures.push_back(params.hooks[h]->signature);
        const pl_rect2df peakCrop=params.peak_detect_params?params.peak_detect_params->analysis_crop:pl_rect2df{};
        const pl_tex output=target.num_planes==1?target.planes[0].texture:nullptr;
        if(!output)return false;
        if(cached.valid&&cached.epoch==epoch&&cached.inputSignature==inputSignature&&
            cached.prevSignature==prevSignature&&cached.nextSignature==nextSignature&&
            cached.width==output->params.w&&cached.height==output->params.h&&
            cached.sourceRotation==source.rotation&&cached.targetRotation==target.rotation&&
            SameCrop(cached.sourceCrop,source.crop)&&SameCrop(cached.targetCrop,target.crop)&&
            SameCrop(cached.peakCrop,peakCrop)&&cached.hooks==hookSignatures&&
            pl_color_space_equal(&cached.targetColor,&target.color)&&
            pl_color_repr_equal(&cached.targetRepr,&target.repr)&&cached.targetLut==target.lut&&
            cached.targetIcc==target.icc&&cached.profileSignature==target.profile.signature) {
            ++processingStatistics.sourceReuses;result=&cached;return true;
        }
        cached.valid=false;
        pl_tex_params storage{};
        storage.w=output->params.w;storage.h=output->params.h;
        storage.format=pl_find_fmt(gpu,PL_FMT_FLOAT,4,16,0,
            static_cast<pl_fmt_caps>(PL_FMT_CAP_SAMPLEABLE|PL_FMT_CAP_RENDERABLE|PL_FMT_CAP_BLITTABLE));
        storage.sampleable=true;storage.renderable=true;storage.blit_src=true;storage.blit_dst=true;
        const bool freshFilmFiSurface=filmFiActive && !cached.texture;
        if(!storage.format||!pl_tex_recreate(gpu,&cached.texture,&storage)) {
            status="Motion: processed source allocation failed";return false;
        }
        if(freshFilmFiSurface)++processingStatistics.filmFiFreshSurfaces;
        // Compose each packet's own subtitle before scaling and tone mapping.
        // Smooth motion blends complete processed source pictures afterward.
        pl_overlay overlay{};pl_overlay_part part{};
        const pl_tex layer=composition?(nativeMode?packet.prepared[fieldIndex].subtitle:packet.subtitle):nullptr;
        if(layer) {
            const auto bounds=nativeMode?packet.prepared[fieldIndex].subtitleBounds:packet.subtitleBounds;
            part.src={0,0,float(layer->params.w),float(layer->params.h)};
            part.dst={float(bounds.x0),float(bounds.y0),float(bounds.x1),float(bounds.y1)};
            overlay.tex=layer;overlay.mode=PL_OVERLAY_NORMAL;overlay.coords=PL_OVERLAY_COORDS_SRC_FRAME;
            overlay.repr=pl_color_repr_rgb;overlay.repr.levels=PL_COLOR_LEVELS_FULL;
            overlay.repr.alpha=PL_ALPHA_INDEPENDENT;overlay.color=input.color;
            overlay.parts=&part;overlay.num_parts=1;
            input.overlays=&overlay;input.num_overlays=1;
        }
        pl_frame destination=target;
        destination.num_planes=1;destination.planes[0]={};
        destination.planes[0].texture=cached.texture;destination.planes[0].components=4;
        for(int c=0;c<4;++c)destination.planes[0].component_mapping[c]=c;
        destination.repr=pl_color_repr_rgb;destination.repr.levels=PL_COLOR_LEVELS_FULL;
        destination.repr.alpha=PL_ALPHA_NONE;
        destination.overlays=nullptr;destination.num_overlays=0;
        destination.acquire=nullptr;destination.release=nullptr;
        destination.prev=nullptr;destination.next=nullptr;
        destination.field=PL_FIELD_NONE;destination.first_field=PL_FIELD_NONE;
        // The target transfer, gamut and calibration LUT are applied here.
        // Float storage defers only output-depth dithering to presentation.
        ProcessingRenderer(renderer);
        if(!sourceRenderer)return false;
        // Retire peak state when processing actually reaches the new segment.
        // Earlier pending packets can still be drawn or prepared after a trim.
        if(sourceRendererCompleteMode || processedSegment!=packet.nativeSegment) {
            motionPeak.Reset(sourceRenderer);
            if(trace && sourceRendererCompleteMode)trace->rendererFlushReasons|=DeadlineDispatchTrace::FlushExitCompleteMode;
            processedSegment=packet.nativeSegment;
            pl_renderer_flush_cache(sourceRenderer);
            pl_renderer_reset_errors(sourceRenderer,nullptr);
            ++processingStatistics.sourceRendererHistoryFlushes;
            sourceRendererCompleteMode=false;
        }
        if(sourceRendererEpoch!=epoch) {
            motionPeak.Reset(sourceRenderer);
            pl_renderer_reset_errors(sourceRenderer,nullptr);
            sourceRendererEpoch=epoch;
        }
        // Preserve authored metadata before inference supplies fallback values.
        const auto hdrSource=packet.hdrSourceAvailable?packet.hdrSource:
            FrameHdrStatus::Source(input,packet.sequence);
        auto processing=params;
        pl_frames_infer(sourceRenderer,&input,&destination);
        const float black[3]={0,0,0};
        pl_frame_clear(gpu,&destination,black);
        processing.frame_mixer=nullptr;
        processing.deinterlace_params=interlaced&&!nativeMode?&algorithm:nullptr;
        // Two retiring Native 60 packets can still belong to the previous mode.
        if(packet.completeComposition || (composition && !packet.rawSubtitleFallback))
            processing.deband_params=nullptr; // Already normalized.
        processing.dither_params=nullptr;processing.error_diffusion=nullptr;
        processing.blend_params=nullptr;
        const uint64_t priorTraceSource=trace?trace->currentSource:0;
        const uint64_t priorTraceSignature=trace?trace->currentSignature:0;
        const uint64_t priorTraceInputSignature=trace?trace->currentInputSignature:0;
        const int priorTraceField=trace?trace->currentField:DeadlineDispatchTrace::UnknownField;
        if(trace) {trace->currentSource=packet.sequence;trace->currentSignature=packet.signature;
            trace->currentInputSignature=inputSignature;trace->currentField=interlaced?fieldIndex:DeadlineDispatchTrace::ProgressiveField;}
        const int early=motionPeak.FinishDirect(sourceRenderer,input,destination,processing,inputSignature);
        const bool sourceRendered=early ? early>0 : pl_render_image(sourceRenderer,&input,&destination,&processing);
        if(trace) {trace->currentSource=priorTraceSource;trace->currentSignature=priorTraceSignature;
            trace->currentInputSignature=priorTraceInputSignature;trace->currentField=priorTraceField;}
        if(!sourceRendered)return false;
        cached.hdrStatus=FrameHdrStatus::Capture(hdrSource,sourceRenderer,
            processing.peak_detect_params!=nullptr);
        cached.hdrStatus.processingEpoch=epoch;
        cached.frame=destination;
        cached.frame.lut=nullptr;cached.frame.icc=nullptr;cached.frame.profile={};
        cached.frame.overlays=nullptr;cached.frame.num_overlays=0;
        cached.frame.repr=destination.repr;cached.frame.color=destination.color;
        cached.width=output->params.w;cached.height=output->params.h;
        cached.sourceCrop=source.crop;cached.targetCrop=target.crop;cached.peakCrop=peakCrop;
        cached.sourceRotation=source.rotation;cached.targetRotation=target.rotation;
        cached.targetColor=target.color;cached.targetRepr=target.repr;
        cached.targetLut=target.lut;cached.targetIcc=target.icc;cached.profileSignature=target.profile.signature;
        cached.epoch=epoch;cached.inputSignature=inputSignature;
        cached.prevSignature=prevSignature;cached.nextSignature=nextSignature;
        cached.hooks=std::move(hookSignatures);cached.signature=this->nextSignature++;
        cached.valid=true;++processingStatistics.sourceRenders;result=&cached;return true;
    }
    static void RecordOutputContract(Stored::OutputContract& receipt,
        const pl_frame& source,const pl_frame& target,const pl_render_params& params,
        uint64_t epoch,int width,int height) {
        receipt.sourceCrop=source.crop;receipt.targetCrop=target.crop;
        receipt.peakCrop=params.peak_detect_params?params.peak_detect_params->analysis_crop:pl_rect2df{};
        receipt.sourceRotation=source.rotation;receipt.targetRotation=target.rotation;
        receipt.targetColor=target.color;receipt.targetRepr=target.repr;
        receipt.targetLut=target.lut;receipt.targetIcc=target.icc;
        receipt.profileSignature=target.profile.signature;receipt.epoch=epoch;
        receipt.width=width;receipt.height=height;
        receipt.hooks.clear();
        for(int h=0;h<params.num_hooks;++h)receipt.hooks.push_back(params.hooks[h]->signature);
        receipt.valid=true;
    }
    enum class CueMixRelation { Compatible, Unknown, Changed, Context };
    static bool ValidCueMixEvidence(const CueMixEvidence& e) {
        using Status=CueMixEvidence::Status;
        if(!e.contextFingerprint)return false;
        switch(e.status) {
        case Status::Present: return e.cue && e.glyphFingerprint && e.placementFingerprint;
        case Status::NativeText: return !e.cue && e.glyphFingerprint && !e.placementFingerprint;
        case Status::MixClear:
        case Status::ConfirmedAbsent: return !e.cue && !e.glyphFingerprint && !e.placementFingerprint;
        default: return false;
        }
    }
    static CueMixRelation CompareCueMixEvidence(const CueMixEvidence& a,const CueMixEvidence& b) {
        using Status=CueMixEvidence::Status;
        if(!ValidCueMixEvidence(a)||!ValidCueMixEvidence(b))return CueMixRelation::Unknown;
        if(a.contextFingerprint!=b.contextFingerprint)return CueMixRelation::Context;
        if(a.status!=b.status)return CueMixRelation::Changed;
        if(a.status==Status::ConfirmedAbsent)return CueMixRelation::Compatible;
        if(a.cue!=b.cue||a.glyphFingerprint!=b.glyphFingerprint||
            a.placementFingerprint!=b.placementFingerprint)return CueMixRelation::Changed;
        return CueMixRelation::Compatible;
    }
    // Predict one already-owned packet. This never changes outputPts, the
    // mixer list, draw clock, cache or cue admission of the actual draw.
    void PrepareMotionPeak(double pts,const MotionPeakPreparation::Context& ctx,
                           const pl_render_params& params) {
        if (FilmFiActive() || !motionPeak.Ready(ctx) || !ProgressiveMix() || !sourceRenderer || nativeMode ||
            sourceRendererCompleteMode!=composition || sourceRendererEpoch!=ctx.processing ||
            settings.mixer!="linear" || subtitleFallbackSequence || !params.peak_detect_params ||
            params.peak_detect_params->allow_delayed || params.num_hooks || params.lut ||
            !mixer || !(sourceDuration>0)) return;
        const Stored *floor=nullptr,*neighbor=nullptr;
        for (const auto& packet:history) {
            if (packet->pts<=pts+1e-8) floor=packet.get();
            else { neighbor=packet.get();break; }
        }
        if (!floor) return;
        if (!composition) {
            // ProcessSource enumerates the complete linear support including
            // endpoints. Only the very first uncached entry can take a ticket.
            const auto* candidate=floor;
            if (candidate->processed[0].valid) {
                if (!neighbor || neighbor->processed[0].valid ||
                    (neighbor->pts-pts)/sourceDuration>1.000001 ||
                    !CompatiblePresentation(*floor,*neighbor,motionPeak.Crop())) return;
                candidate=neighbor;
            }
            auto processing=params;
            processing.frame_mixer=nullptr;
            processing.deinterlace_params=nullptr;
            processing.dither_params=nullptr;processing.error_diffusion=nullptr;
            processing.blend_params=nullptr;
            processing.info_callback=nullptr;processing.info_priv=nullptr;
            const auto fmt=pl_find_fmt(gpu,PL_FMT_FLOAT,4,16,0,
                static_cast<pl_fmt_caps>(PL_FMT_CAP_SAMPLEABLE|PL_FMT_CAP_RENDERABLE|PL_FMT_CAP_BLITTABLE));
            motionPeak.BeginDirect(sourceRenderer,candidate->frame,fmt,processing,candidate->sequence,candidate->signature);
            return;
        }
        if (!floor->completeComposition) return;
        const Stored* candidate=floor;
        if (neighbor && neighbor->completeComposition &&
            MotionPeakPreparation::NewNeighbor((neighbor->pts-pts)/sourceDuration,
                CompatiblePresentation(*floor,*neighbor,motionPeak.Crop()),
                !cueBoundaryEnabled || CompareCueMixEvidence(floor->cueMixEvidence,
                    neighbor->cueMixEvidence)==CueMixRelation::Compatible))
            candidate=neighbor;
        auto rendering=params;
        rendering.frame_mixer=mixer;
        rendering.deband_params=nullptr;
        rendering.info_callback=nullptr;rendering.info_priv=nullptr;
        // After a cue change, this floor may have been excluded as a
        // neighbor on the previous draw. Offer it before the next packet:
        // the first real cache miss must advance the peak history first.
        motionPeak.Begin(sourceRenderer,floor->frame,rendering,floor->sequence,floor->signature);
        if (!motionPeak.draw.issued && candidate!=floor)
            motionPeak.Begin(sourceRenderer,candidate->frame,rendering,candidate->sequence,candidate->signature);
    }
    double NextScheduledPts() const { return nextOutput; }
    void CancelMotionPeak() { motionPeak.CancelPending(sourceRenderer); }
    bool RenderCompleteComposition(const pl_frame& source,const pl_frame& target,
        pl_render_params& params,uint64_t epoch,
        const PresentationGeometry* selectedOutputGeometry=nullptr,DeadlineDispatchTrace* trace=nullptr) {
        const auto selectedSequence=SelectedPacketSequence();
        size_t selectedIndex=history.size();
        for(size_t i=0;i<history.size();++i)
            if(history[i]->sequence==selectedSequence)selectedIndex=i;
        const pl_tex output=target.num_planes==1?target.planes[0].texture:nullptr;
        if(selectedIndex==history.size()||!output)return false;
        auto& selected=*history[selectedIndex];
        if(!selected.completeComposition)return false;
        const bool held=subtitleFallbackSequence!=0;
        auto entries=held?std::vector<NativeEntry>{{selectedIndex,0,0.0}}:NativeEntriesForOutput();
        CueMixRelation cueRelation=CueMixRelation::Compatible;
        bool cueNeighbor=false,cueFloorOnly=false,cueFloorNoAdmissible=false;
        if(cueBoundaryEnabled && !held && mixing && composition && !interlaced) {
            cueBoundaryDecision="no-neighbor";
            bool floorAdmitted=false;
            for(const auto& entry:entries) {
                if(entry.index==selectedIndex) {floorAdmitted=true;continue;}
                const auto& neighbor=*history[entry.index];
                if(!neighbor.completeComposition || !CompatiblePresentationGeometry(
                    selectedOutputGeometry?*selectedOutputGeometry:selected.presentation,
                    neighbor.presentation,source.crop))continue;
                cueNeighbor=true;
                cueRelation=CompareCueMixEvidence(selected.cueMixEvidence,neighbor.cueMixEvidence);
                if(cueRelation!=CueMixRelation::Compatible) {cueFloorOnly=true;break;}
            }
            if(cueFloorOnly) {
                // Keep the scheduler's floor source and output PTS. Passing
                // one real owned packet avoids blending incompatible cues;
                // it does not select a packet older than the scheduler's floor.
                entries.clear();entries.push_back({selectedIndex,0,0.0});
                cueBoundaryDecision=cueRelation==CueMixRelation::Changed?"floor-changed":
                    cueRelation==CueMixRelation::Context?"floor-context":"floor-unknown";
            } else if(cueNeighbor)cueBoundaryDecision="mixed";
            else if(!floorAdmitted) {
                // A finite-radius list can omit the floor and leave only
                // geometry-rejected future packets. Keep current video moving.
                entries.clear();entries.push_back({selectedIndex,0,0.0});
                cueFloorNoAdmissible=true;
                cueBoundaryDecision="floor-no-admissible";
            }
        } else if(!cueBoundaryEnabled)cueBoundaryDecision="off";
        if(trace)trace->candidatesSuppressedByFallback=held;
        std::array<DeadlineDispatchTrace::SourceTag,8> traceTags{};
        std::vector<pl_frame> owned;
        std::vector<const pl_frame*> frames;
        std::vector<uint64_t> signatures;
        using Timestamp=std::remove_const_t<std::remove_pointer_t<decltype(pl_frame_mix{}.timestamps)>>;
        std::vector<Timestamp> timestamps;
        owned.reserve(entries.size());
        for(const auto& entry:entries) {
            const auto& packet=*history[entry.index];
            const int field=interlaced?entry.field:DeadlineDispatchTrace::ProgressiveField;
            if(!packet.completeComposition) {
                if(trace)trace->AddCandidateDetail(packet.sequence,packet.signature,0,0,field,entry.offset,
                    DeadlineDispatchTrace::CandidateStatus::IncompletePacket);
                continue;
            }
            if(entry.index!=selectedIndex&&!CompatiblePresentationGeometry(
                selectedOutputGeometry?*selectedOutputGeometry:selected.presentation,
                packet.presentation,source.crop)) {
                if(trace)trace->AddCandidateDetail(packet.sequence,packet.signature,0,0,field,entry.offset,
                    DeadlineDispatchTrace::CandidateStatus::IncompatibleGeometry);
                continue;
            }
            auto frame=packet.frame;frame.crop=source.crop;frame.rotation=source.rotation;
            if(trace) {
                const size_t index=trace->candidateCount;
                trace->AddCandidate(packet.sequence);
                trace->AddCandidateDetail(packet.sequence,packet.signature,packet.signature,packet.signature,field,entry.offset,
                    DeadlineDispatchTrace::CandidateStatus::Admitted);
                // Packet copies own their metadata; never override a caller's
                // acquire/release or user_data. Untagged callbacks stay unknown.
                if(index<traceTags.size() && !frame.acquire && !frame.release && !frame.user_data) {
                    traceTags[index]={trace,packet.sequence,packet.signature,packet.signature,field};
                    frame.user_data=&traceTags[index];
                    frame.acquire=DeadlineDispatchTrace::SourceTag::Acquire;
                    frame.release=DeadlineDispatchTrace::SourceTag::Release;
                    ++trace->candidateTagged;
                } else {
                    ++trace->candidateUntagged;
                }
            }
            owned.push_back(frame);signatures.push_back(packet.signature);
            timestamps.push_back(static_cast<Timestamp>(entry.offset));
        }
        for(const auto& frame:owned)frames.push_back(&frame);
        if(frames.empty())return false;
        ProcessingRenderer(nullptr);
        if(!sourceRenderer)return false;
        // The existing processing renderer owns the library cache and remains
        // the target of host hook-error recovery. Hard mode/epoch changes and
        // source gaps discard peak/mix history. Ordinary crop/target changes
        // are checked by the library's frame cache, without resetting peaks.
        if(!sourceRendererCompleteMode || sourceRendererEpoch!=epoch) {
            motionPeak.Reset(sourceRenderer);
            if(trace) {
                if(!sourceRendererCompleteMode)trace->rendererFlushReasons|=DeadlineDispatchTrace::FlushEnterCompleteMode;
                if(sourceRendererEpoch!=epoch)trace->rendererFlushReasons|=DeadlineDispatchTrace::FlushProcessingEpoch;
            }
            pl_renderer_flush_cache(sourceRenderer);
            pl_renderer_reset_errors(sourceRenderer,nullptr);
            ++processingStatistics.sourceRendererHistoryFlushes;
        }
        sourceRendererCompleteMode=true;sourceRendererEpoch=epoch;
        auto rendering=params;
        rendering.frame_mixer=mixer;
        rendering.deband_params=nullptr; // Native source preparation already did this.
        pl_frame_mix mix{};mix.num_frames=static_cast<int>(frames.size());
        mix.frames=frames.data();mix.signatures=signatures.data();mix.timestamps=timestamps.data();
        mix.vsync_duration=static_cast<float>(displayDuration/sourceDuration);
        // Tone mapping and blending deliberately use the normal library path,
        // including the reconstructed text, matching non-motion preparation.
        // A late target change simply renders this same owned complete packet.
        const uint64_t priorTraceSource=trace?trace->currentSource:0;
        const uint64_t priorTraceSignature=trace?trace->currentSignature:0;
        const uint64_t priorTraceInputSignature=trace?trace->currentInputSignature:0;
        const int priorTraceField=trace?trace->currentField:DeadlineDispatchTrace::UnknownField;
        if(trace) {trace->currentSource=0;trace->currentSignature=0;trace->currentInputSignature=0;
            trace->currentField=DeadlineDispatchTrace::UnknownField;}
        const bool mixRendered=pl_render_image_mix(sourceRenderer,&mix,&target,&rendering);
        motionPeak.Finished(sourceRenderer);
        if(trace) {trace->currentSource=priorTraceSource;trace->currentSignature=priorTraceSignature;
            trace->currentInputSignature=priorTraceInputSignature;trace->currentField=priorTraceField;}
        if(!mixRendered)return false;
        if(cueFloorNoAdmissible)++processingStatistics.cueTrialFloorOnlyNoAdmissible;
        if(cueBoundaryEnabled && !held && mixing && composition && !interlaced && cueNeighbor) {
            if(!cueFloorOnly)++processingStatistics.cueTrialMixedOutputs;
            else if(cueRelation==CueMixRelation::Changed)++processingStatistics.cueTrialFloorOnlyChanged;
            else if(cueRelation==CueMixRelation::Context)++processingStatistics.cueTrialFloorOnlyContext;
            else ++processingStatistics.cueTrialFloorOnlyUnknown;
        }
        RecordOutputContract(selected.completeOutput,source,target,params,epoch,
            output->params.w,output->params.h);
        ++processingStatistics.outputRenders;++processingStatistics.completeOutputRenders;
        if(held)++processingStatistics.subtitleFallbackOutputs;
        lastSubtitleSequence=SelectedSubtitleSequence();
        const auto authored=selected.hdrSourceAvailable?selected.hdrSource:
            FrameHdrStatus::Source(selected.frame,selected.sequence);
        // Keep the authored selected-source identity, but label detector state
        // as belonging to the library render/mix rather than that source alone.
        lastHdrStatus=FrameHdrStatus::Capture(authored,sourceRenderer,rendering.peak_detect_params!=nullptr);
        lastHdrStatus.detectedFromMix=true;
        lastHdrStatusAvailable=true;
        return true;
    }
    static bool ClearCuePair(const Stored& a,const Stored& b) {
        using Status=CueMixEvidence::Status;
        return !a.hasSubtitle && !b.hasSubtitle && !a.subtitle && !b.subtitle &&
            (a.cueMixEvidence.status==Status::ConfirmedAbsent||a.cueMixEvidence.status==Status::MixClear) &&
            CompareCueMixEvidence(a.cueMixEvidence,b.cueMixEvidence)==CueMixRelation::Compatible;
    }
    static bool MatchingFilmFiCaption(const Stored& a,const Stored& b) {
        if(!a.completeComposition || !b.completeComposition || a.rawSubtitleFallback ||
           b.rawSubtitleFallback || !a.hasSubtitle || !b.hasSubtitle || a.subtitle || b.subtitle ||
           a.cueMixEvidence.status!=CueMixEvidence::Status::Present ||
           CompareCueMixEvidence(a.cueMixEvidence,b.cueMixEvidence)!=CueMixRelation::Compatible)
            return false;
        const auto& r=a.cueMixEvidence.captionBounds;
        const auto x=a.frame.planes[0].texture,y=b.frame.planes[0].texture;
        return x && y && x->params.w==y->params.w && x->params.h==y->params.h &&
            SameRect(r,b.cueMixEvidence.captionBounds) &&
            r.x0>=0 && r.y0>=0 && r.x0<r.x1 && r.y0<r.y1 &&
            r.x1<=x->params.w && r.y1<=x->params.h;
    }
    enum class FilmFiGuard { Clear, Continuity, Geometry, Protected };
    FilmFiGuard CheckFilmFiPair(size_t index,const pl_frame& source) const {
        if(index+1>=history.size())return FilmFiGuard::Continuity;
        const auto& a=*history[index];const auto& b=*history[index+1];
        // Same-geometry raw and normalized packets are still different
        // processing contracts. Never interpolate across that boundary.
        // Present a retiring center exactly once without blending it into
        // either the previous or the new subtitle treatment.
        if(NativeSubtitleTail(a.sequence) || NativeSubtitleTail(b.sequence) ||
           a.rawSubtitleFallback!=b.rawSubtitleFallback)return FilmFiGuard::Protected;
        if(a.nativeSegment!=b.nativeSegment || b.sequence!=a.sequence+1 ||
           std::abs((b.pts-a.pts)/sourceDuration-1.0)>.02)
            return FilmFiGuard::Continuity;
        if(a.presentation.valid!=b.presentation.valid||
           a.presentation.outputContract!=b.presentation.outputContract||
           !SameRect(a.presentation.sourceCrop,b.presentation.sourceCrop)||
           !CompatiblePresentation(a,b,source.crop))return FilmFiGuard::Geometry;
        if(!composition && !a.rawSubtitleFallback)return FilmFiGuard::Clear;
        // Match Smooth Motion's stable-cue rule only for fully composed
        // sources. Raw strokes cannot establish ownership or placement.
        if(MatchingFilmFiCaption(a,b))return FilmFiGuard::Clear;
        const bool clear=(a.rawSubtitleFallback || (a.completeComposition && b.completeComposition)) &&
            ClearCuePair(a,b);
        return clear?FilmFiGuard::Clear:FilmFiGuard::Protected;
    }
    bool FilmFiPair(size_t index,const pl_frame& source) const {
        return CheckFilmFiPair(index,source)==FilmFiGuard::Clear;
    }
    void CountFilmFiFallback(bool ready,FilmFiGuard guard,VpFilmFi::Lookup lookup) {
        auto& f=processingStatistics.filmFiReasons;
        ++processingStatistics.filmFiFallback;
        if(!ready)++f.unavailable;
        else if(guard==FilmFiGuard::Protected)++f.protectedCue;
        else if(guard==FilmFiGuard::Geometry)++f.geometry;
        else if(guard==FilmFiGuard::Continuity)++f.continuity;
        else if(lookup==VpFilmFi::Lookup::Policy)++f.policy;
        else if(lookup==VpFilmFi::Lookup::Pending)++f.pending;
        else if(lookup==VpFilmFi::Lookup::Phase)++f.phase;
        else if(lookup==VpFilmFi::Lookup::Strength)++f.strength;
        else ++f.missing;
    }
    // For matched-rate sports conversion the closing anchor is needed
    // when drawing the opening anchor. Its first replacement is due one
    // display tick later. Film keeps its existing two-frame schedule.
    size_t FilmFiStride() const {
        return settings.filmFiSports && settings.filmFiSportsFps==20 ? 3u : 2u;
    }
    void RecycleFilmFiSurfaces(size_t floor) {
        // D3D copies to the worker mailboxes are ordered before later writes
        // on this GPU. Move only storage, never a packet's pixels or metadata.
        const size_t end=(std::min)(history.size(),floor+FilmFiStride()+1);
        size_t empty=floor;
        for(size_t i=0;i<history.size();++i) {
            if(i>=floor && i<end)continue;
            auto& old=history[i]->processed[0];
            if(!old.texture)continue;
            old.valid=false;
            old.frame={};
            while(empty<end && history[empty]->processed[0].texture)++empty;
            if(empty==end) {
                pl_tex_destroy(gpu,&old.texture);
                continue;
            }
            auto& dst=history[empty++]->processed[0];
            dst.valid=false;
            dst.texture=old.texture;
            old.texture=nullptr;
            ++processingStatistics.filmFiRecycledSurfaces;
        }
    }
    static bool PresentFilmFi(pl_renderer renderer,const pl_frame& picture,
        const pl_frame& target,const pl_render_params& params) {
        pl_frame destination=target;
        destination.lut=nullptr;destination.icc=nullptr;destination.profile={};
        auto present=pl_render_fast_params;
        present.dither_params=params.dither_params;present.error_diffusion=params.error_diffusion;
        present.blend_params=params.blend_params;present.dynamic_constants=true;
        present.info_callback=params.info_callback;present.info_priv=params.info_priv;
        return pl_render_image(renderer,&picture,&destination,&present);
    }
    // Called only by startup shader preparation with synthetic images. Exercise
    // the identical FP16 source and final dither paths without starting CUDA,
    // feeding a live renderer's peak history or manufacturing a display tick.
    static bool WarmFilmFi(pl_gpu device,pl_renderer renderer,const pl_frame& source,
        const pl_frame& target,pl_render_params& params) {
        TemporalRenderer warm;
        warm.mixing=warm.filmFiActive=true;
        Stored::Processed* frame=nullptr;
        const bool ok=warm.Capture(device,source,1) &&
            warm.ProcessSource(renderer,0,0,source,target,params,1,frame,nullptr) &&
            PresentFilmFi(renderer,frame->frame,target,params);
        warm.Clear();
        return ok;
    }
    // Exercise each descriptor layout once with a tiny FP16 input, before
    // capture. All processing sliders use uniforms on the same three paths.
    static bool WarmFilmFiBlends(pl_gpu device) {
        pl_tex_params p{};
        p.w=p.h=64;
        p.format=pl_find_fmt(device,PL_FMT_FLOAT,4,16,0,
            static_cast<pl_fmt_caps>(PL_FMT_CAP_SAMPLEABLE|PL_FMT_CAP_RENDERABLE|PL_FMT_CAP_BLITTABLE));
        p.sampleable=p.renderable=p.blit_dst=true;
        if(!p.format)return false;
        // libplacebo requires distinct texture objects per descriptor.
        pl_tex input[4]{};
        const float black[4]={0,0,0,1};
        for(auto& texture:input) {
            texture=pl_tex_create(device,&p);
            if(!texture) {
                for(auto& allocated:input)pl_tex_destroy(device,&allocated);
                return false;
            }
            pl_tex_clear(device,texture,black);
        }
        TemporalRenderer warm;
        warm.gpu=device;
        warm.settings.filmFi=warm.settings.filmFiSports=true;
        const bool sports=warm.SportsPicture(input[0],input[1])!=nullptr;
        warm.settings.filmFiSportsFps=60;
        const bool native=warm.SportsPicture(input[0],input[1],input[2])!=nullptr;
        warm.settings.filmFiSportsMode="native_five";
        const bool guarded=warm.SportsPicture(input[0],input[1],input[2],input[3])!=nullptr;
        warm.Clear();
        for(auto& texture:input)pl_tex_destroy(device,&texture);
        return sports && native && guarded;
    }
    bool EnsureFilmFiSurface(pl_tex original) {
        pl_tex_params storage{};
        storage.w=original->params.w;storage.h=original->params.h;
        storage.format=original->params.format;
        storage.renderable=true;storage.sampleable=true;storage.blit_dst=true;
        return pl_tex_recreate(gpu,&compositionSurface,&storage);
    }
    // ProcessSource has already scaled and tone-mapped the complete RGB
    // picture. Map the subtitle support into that FP16 surface, accounting
    // for source cropping and letterboxing. An unspecified crop is full.
    static bool MapFilmFiCaption(pl_rect2d bounds,int w,int h,pl_rect2df s,
                                 int width,int height,pl_rect2df d,pl_rect2d& dst) {
        auto axis=[](int start,int end,int size,float s0,float s1,float d0,float d1,
                     int limit,int& lo,int& hi) {
            if(s0==0 && s1==0)s1=float(size);
            if(d0==0 && d1==0)d1=float(limit);
            if(!(s1>s0 && d1>d0) || !std::isfinite(s1-s0) || !std::isfinite(d1-d0) ||
               start<0 || end<=start || end>size || limit<=0 || start>=s1 || end<=s0)return false;
            const double scale=double(d1-d0)/(s1-s0);
            // Round outwards and include the scaled edge filter footprint.
            const double pad=2.0*(std::max)(1.0,scale);
            const double a=d0+(start-double(s0))*scale-pad,b=d0+(end-double(s0))*scale+pad;
            if(!(a<limit && b>0))return false;
            lo=int(std::floor((std::max)(0.0,a)));
            hi=int(std::ceil((std::min)(double(limit),b)));
            return hi>lo;
        };
        return axis(bounds.x0,bounds.x1,w,s.x0,s.x1,d.x0,d.x1,width,dst.x0,dst.x1) &&
               axis(bounds.y0,bounds.y1,h,s.y0,s.y1,d.y0,d.y1,height,dst.y0,dst.y1);
    }
    pl_tex PreserveFilmFiCaption(pl_tex generated,pl_tex original,pl_rect2d dst) {
        if(!generated || !original || !original->params.blit_src ||
           generated->params.format!=original->params.format ||
           generated->params.w!=original->params.w || generated->params.h!=original->params.h)
            return nullptr;
        // Native 60 has already drawn into our private surface. Other
        // modes can return a shared provider slot. Never write into a slot,
        // history, or a surface still needed by a subsequent output tick.
        if(generated!=compositionSurface) {
            if(!generated->params.blit_src || !EnsureFilmFiSurface(original))return nullptr;
            pl_tex_blit_params copy{};
            copy.src=generated;copy.dst=compositionSurface;
            pl_tex_blit(gpu,&copy);
        }
        pl_tex_blit_params region{};
        region.src=original;region.dst=compositionSurface;
        region.src_rc=region.dst_rc={dst.x0,dst.y0,0,dst.x1,dst.y1,1};
        pl_tex_blit(gpu,&region);
        return compositionSurface;
    }
    // Strength controls same-time pixel influence, never motion phase.
    // A full-strength replacement bypasses mixing. Native always keeps its center.
    pl_tex SportsPicture(pl_tex original,pl_tex generated,pl_tex following=nullptr,pl_tex nextReal=nullptr) {
        if(!generated || (!following && settings.filmFiStrength==100))return generated;
        if(!sportsBlend)sportsBlend=pl_dispatch_create(gpu->log,gpu);
        if(!sportsBlend)return nullptr;
        if(!EnsureFilmFiSurface(original))return nullptr;
        pl_dispatch_reset_frame(sportsBlend);
        auto shader=pl_dispatch_begin(sportsBlend);
        if(!shader)return nullptr;
        const bool variant=following && settings.GuardGraphics();
        if(variant && !nextReal) {
            pl_dispatch_abort(sportsBlend,&shader);
            return nullptr;
        }
        pl_shader_desc images[4]{};
        const int count=variant?4:following?3:2;
        for(int i=0;i<count;++i) {
            images[i].desc.name=i==3?"nextReal":i==2?"following":i?"midpoint":"original";
            images[i].desc.type=PL_DESC_SAMPLED_TEX;
            images[i].binding.object=i==3?nextReal:i==2?following:i?generated:original;
        }
        const float weight=following?settings.NativeSideWeight():settings.filmFiStrength*.01f;
        // Keep sensitivity edits out of the shader source and pass cache key.
        const float riskGain=settings.GhostGain(),motionGain=settings.GraphicsGain();
        pl_shader_var values[]={{pl_var_float("amount"),&weight,true},
            {pl_var_float("riskGain"),&riskGain,true},{pl_var_float("motionGain"),&motionGain,true}};
        pl_custom_shader blend{};
        blend.description="FilmFI Sports influence";
        blend.output=PL_SHADER_SIG_COLOR;
        blend.descriptors=images;blend.num_descriptors=count;
        blend.variables=values;blend.num_variables=count-1;
        // Generated samples are symmetric about the actual captured frame.
        // Attenuate both equally where their average disagrees strongly
        // with that frame, e.g. a small ball against the crowd. This is
        // an RGB consistency check, not a motion classifier.
        if(following) {
            blend.description="FilmFI Native 60 centered exposure";
            // Suppress displaced estimates in stationary score graphics
            // using the already processed, exact next source. The adaptive
            // jobs store camera confidence in alpha. Ultra and Five supply
            // one there. Both sides must agree with the current picture.
            if(variant)blend.body=
                       "ivec2 p=ivec2(gl_FragCoord.xy);"
                       "vec4 center=texelFetch(original,p,0);"
                       "vec4 a=texelFetch(midpoint,p,0);"
                       "vec4 b=texelFetch(following,p,0);"
                       "vec3 change=abs(texelFetch(nextReal,p,0).rgb-center.rgb);"
                       "float moving=smoothstep(0.001,0.006,motionGain*max(change.r,max(change.g,change.b)));"
                       "vec3 delta=max(abs(a.rgb-center.rgb),abs(b.rgb-center.rgb));"
                       "float risk=max(delta.r,max(delta.g,delta.b));"
                       "float trust=clamp(min(a.a,b.a),0.0,1.0)*(1.0-smoothstep(0.12,0.32,riskGain*risk));"
                       "color=vec4(mix(center.rgb,0.5*(a.rgb+b.rgb),2.0*amount*trust*moving),center.a);";
            else blend.body="ivec2 p=ivec2(gl_FragCoord.xy);"
                       "vec4 center=texelFetch(original,p,0);"
                       "vec3 side=0.5*(texelFetch(midpoint,p,0).rgb+texelFetch(following,p,0).rgb);"
                       "vec3 delta=abs(side-center.rgb);"
                       "float risk=max(delta.r,max(delta.g,delta.b));"
                       "float exposure=2.0*amount*(1.0-smoothstep(0.12,0.32,riskGain*risk));"
                       "color=vec4(mix(center.rgb,side,exposure),center.a);";
        } else blend.body="ivec2 p=ivec2(gl_FragCoord.xy);"
                   "color=mix(texelFetch(original,p,0),texelFetch(midpoint,p,0),amount);";
        if(!pl_shader_custom(shader,&blend)) {
            pl_dispatch_abort(sportsBlend,&shader);
            return nullptr;
        }
        pl_dispatch_params run{};
        run.shader=&shader;run.target=compositionSurface;
        return pl_dispatch_finish(sportsBlend,&run)?compositionSurface:nullptr;
    }
    // Movie draws look up A/B while queuing B/C. A subtitle change can
    // forbid blending one pair without invalidating either packet's own
    // source processing. Keep the existing one-new-surface-per-draw limit
    // so a cue change does not force all three renders onto the next input.
    struct FilmFiPreparationPlan {
        size_t ahead=0;
        bool dispatch=false;
    };
    FilmFiPreparationPlan PlanFilmFiPreparation(size_t floor,const pl_frame& source,
        FilmFiGuard first,bool unwarped) const {
        FilmFiPreparationPlan plan{};
        const size_t stride=FilmFiStride();
        for(size_t i=1;i<=stride && floor+i<history.size();++i) {
            const auto edge=i==1?first:CheckFilmFiPair(floor+i-1,source);
            if(edge!=FilmFiGuard::Clear) {
                if(edge!=FilmFiGuard::Protected || settings.filmFiSports || !unwarped ||
                   !composition || !ProgressiveMix())break;
                const auto& a=*history[floor+i-1];
                const auto& b=*history[floor+i];
                // Exclude the early protection cases that precede the pair's
                // continuity and geometry checks. Prime only verified changes
                // within one presentation, never missing evidence or a reset.
                if(a.rawSubtitleFallback || b.rawSubtitleFallback ||
                   NativeSubtitleTail(a.sequence) || NativeSubtitleTail(b.sequence) ||
                   !a.completeComposition || !b.completeComposition ||
                   !a.presentation.valid || !b.presentation.valid ||
                   !a.presentation.cleaned || !b.presentation.cleaned ||
                   CompareCueMixEvidence(a.cueMixEvidence,b.cueMixEvidence)!=CueMixRelation::Changed)break;
            }
            plan.ahead=i;
            plan.dispatch=i==stride && edge==FilmFiGuard::Clear;
        }
        return plan;
    }
    bool RenderFilmFi(pl_renderer renderer,const pl_frame& source,const pl_frame& target,
        pl_render_params& params,uint64_t epoch,DeadlineDispatchTrace* trace) {
        const auto sequence=SelectedPacketSequence();
        size_t floor=0;
        while(floor<history.size() && history[floor]->sequence!=sequence)++floor;
        if(floor==history.size()||target.num_planes!=1||!target.planes[0].texture)return false;
        const auto output=target.planes[0].texture;
        const int width=output->params.w,height=output->params.h;
        using Clock=std::chrono::steady_clock;
        const auto start=Clock::now();
        RecycleFilmFiSurfaces(floor);
        const auto before=processingStatistics.sourceRenders;
        Stored::Processed* current=nullptr;
        if(!ProcessSource(renderer,floor,0,source,target,params,epoch,current,trace))return false;
        if(trace)trace->AddCandidate(sequence);
        uint64_t processed=processingStatistics.sourceRenders!=before?sequence:0;
        const auto currentEnd=Clock::now();
        // Adaptive Sports already selects its own two networks on V4.
        // Keep its default job compatible with that provider.
        const VpFilmFi::Processing policy{
            settings.Sports30("adaptive")?720u:settings.AnalysisWidth(),settings.RetryFast()?1u:0u,
            settings.PanLimitBps(),settings.ExposureSpacing(),settings.CameraSensitivity()};
        bool ready=filmFi.Start(gpu,width,height,policy);
        auto guard=CheckFilmFiPair(floor,source);
        const auto& selected=*history[floor];
        pl_rect2d caption{};
        if(guard==FilmFiGuard::Clear && selected.hasSubtitle) {
            const auto src=selected.frame.planes[0].texture;
            // A custom warp or rotation needs its own coordinate proof.
            if(!src || current->sourceRotation!=PL_ROTATION_0 || current->targetRotation!=PL_ROTATION_0 ||
               !current->hooks.empty() || !MapFilmFiCaption(selected.cueMixEvidence.captionBounds,
                src->params.w,src->params.h,current->sourceCrop,width,height,current->targetCrop,caption)) {
                guard=FilmFiGuard::Protected;
                ++processingStatistics.filmFiCaptionFallbacks;
            }
        }
        const bool pair=ready && guard==FilmFiGuard::Clear;
        const bool sports=settings.filmFiSports;
        const size_t stride=FilmFiStride();
        const size_t offset=sports ? (sequence-sportsOrigin)%stride : 0;
        const bool middle=offset!=0;
        const auto mode=settings.SportsEffect();
        const bool native=settings.Native60();
        const bool dual=mode=="subframe" || mode=="pan";
        // A dual job owns its midpoint and closing tick. The next job
        // submitted on the closing tick uses the other mailbox.
        const size_t position=dual && !middle ? stride : offset;
        const bool replacement=!native && position!=0;
        // Prime at most one extra surface per sports tick. Once primed,
        // only one new picture has to be processed, in chronological order.
        Stored::Processed* frames[4]={current};
        auto prepare=[&](size_t i,Stored::Processed*& result) {
            if(processingStatistics.sourceRenders-before>=(sports?2u:1u) &&
               !MatchesProcessedOutput(history[i]->processed[0],source,target,params,epoch,width,height))return false;
            const auto prior=processingStatistics.sourceRenders;
            const bool ok=ProcessSource(renderer,i,0,source,target,params,epoch,result,trace);
            if(processingStatistics.sourceRenders!=prior)processed=history[i]->sequence;
            return ok;
        };
        const auto plan=ready?PlanFilmFiPreparation(floor,source,guard,
            current->sourceRotation==PL_ROTATION_0 && current->targetRotation==PL_ROTATION_0 &&
            current->hooks.empty()):FilmFiPreparationPlan{};
        size_t prepared=0;
        for(size_t i=1;i<=plan.ahead;++i) {
            if(!prepare(floor+i,frames[i]))break;
            prepared=i;
        }
        const auto prepEnd=Clock::now();
        auto* b=frames[1];
        VpFilmFi::Lookup lookup=VpFilmFi::Lookup::Missing;
        pl_tex generated=nullptr;
        auto reason=guard;
        if(native) {
            using Effect=VpFilmFi::Effect;
            const auto effect=settings.FiveSamples()?
                (settings.AdaptiveExposure()?Effect::NativeFiveAdaptive:Effect::NativeFive):
                (settings.AdaptiveExposure()?Effect::NativeAdaptive:Effect::Standard);
            // Resolve both adjacent averages before changing either slot.
            // Each contributes one midpoint or two quarter phases centered
            // on this exact input, including on odd ticks.
            if(!floor)reason=FilmFiGuard::Continuity;
            else if(reason==FilmFiGuard::Clear)reason=CheckFilmFiPair(floor-1,source);
            const bool eligible=ready && reason==FilmFiGuard::Clear && b;
            pl_tex left=nullptr,right=nullptr;
            VpFilmFi::Lookup leftResult{},rightResult{};
            if(eligible) {
                // Donation of an old texture preserves its unique signature.
                // A rebuilt source or a gap cannot match an earlier midpoint.
                const auto prior=history[floor-1]->processed[0].signature;
                // The right pair has its own deadline even if left is missing.
                left=filmFi.Find(prior,current->signature,.5,100,&leftResult,&effect,policy);
                right=filmFi.Find(current->signature,b->signature,.5,100,&rightResult,&effect,policy);
                lookup=left?rightResult:leftResult; // Existing first-failure priority.
            }
            const bool both=left && right;
            const auto destination=prepared==2?filmFi.NextNativeOutput(left,right):VpFilmFi::NativeOutput{};
            const auto submitNative=[&] {
                VpFilmFi::Job job{};
                job.a=b->signature;job.b=frames[2]->signature;
                job.phase[0]=.5;job.count=1;job.strength=100;job.effect=effect;
                if(filmFi.Submit(b->texture,frames[2]->texture,job,destination,policy)) {
                    ++processingStatistics.filmFiQueued;
                    ++processingStatistics.nativePairs;
                }
            };
            // V4 can populate an independent output while the current center
            // is blended. Submission failure can release all wrapped views.
            if(destination.early) {
                submitNative();
                ready=filmFi.ViewsAvailable();
            }
            if(both && ready)generated=SportsPicture(current->texture,left,right,b->texture);
            if(eligible)filmFi.ObserveNative(leftResult,rightResult,generated!=nullptr);
            if(both && !generated)lookup=VpFilmFi::Lookup::Missing;
            // Older providers overwrite a sampled output, so their fence
            // must remain after this center's last read.
            if(prepared==2 && !destination.early)submitNative();
        } else if(prepared==stride && sports && !middle) {
            // One flow estimate per pair of real anchors. Ask for both
            // thirds together so the second output needs no extra inference.
            VpFilmFi::Job job{};
            job.a=current->signature;job.b=frames[stride]->signature;
            using Effect=VpFilmFi::Effect;
            job.effect=mode=="subframe"?Effect::Subframe:mode=="pan"?Effect::Pan:
                mode=="adaptive"?Effect::Adaptive:Effect::Standard;
            job.count=unsigned(stride-1+dual);job.strength=100;
            for(unsigned i=0;i<job.count;++i)job.phase[i]=double(i+1)/stride;
            if(filmFi.Submit(current->texture,frames[stride]->texture,job,{},policy)) {
                ++processingStatistics.filmFiQueued;
                Stored::SportsRequest request{};
                for(size_t i=0;i<=stride;++i)request.signatures[i]=frames[i]->signature;
                for(size_t i=1;i<=job.count;++i)history[floor+i]->sports=request;
            }
        } else if(!sports && plan.dispatch && prepared==stride) {
            auto* c=frames[2];
            const double from=history[floor+1]->pts,to=history[floor+2]->pts;
            VpFilmFi::Job job{};
            job.a=b->signature;job.b=c->signature;job.strength=settings.filmFiStrength;
            for(int i=1;i<=6 && job.count<VpFilmFi::MaxOutputs;++i) {
                const double tick=outputPts+i*displayDuration;
                if(tick>=to-1e-8)break;
                if(tick>from+1e-8)job.phase[job.count++]=(tick-from)/(to-from);
            }
            if(filmFi.Submit(b->texture,c->texture,job,{},policy))++processingStatistics.filmFiQueued;
        }
        const auto submitEnd=Clock::now();
        auto picture=current->frame;
        const double phase=b?(outputPts-history[floor]->pts)/(history[floor+1]->pts-history[floor]->pts):0;
        if(replacement) {
            auto& request=history[floor]->sports;
            // Validate the full span again on each tick. A late first
            // third falls back to its own original without vetoing the next.
            const size_t ahead=stride-position;
            bool exact=floor>=position && history.size()>floor+ahead;
            if(!exact)reason=FilmFiGuard::Continuity;
            else {
                for(size_t i=0;i<stride && reason==FilmFiGuard::Clear;++i)
                    reason=CheckFilmFiPair(floor-position+i,source);
                for(size_t i=0;i<=stride && exact;++i)
                    exact=request.signatures[i] &&
                        request.signatures[i]==history[floor-position+i]->processed[0].signature;
            }
            if(ready && reason==FilmFiGuard::Clear && exact && prepared>=ahead &&
               (!request.decided || request.used)) {
                generated=SportsPicture(current->texture,filmFi.Find(request.signatures[0],
                    request.signatures[stride],double(position)/stride,100,&lookup,nullptr,policy));
            }
            request.decided=true;request.used=generated!=nullptr;
        } else if(!sports && pair && b) {
            generated=filmFi.Find(current->signature,b->signature,phase,settings.filmFiStrength,&lookup,nullptr,policy);
        }
        if(generated && selected.hasSubtitle) {
            generated=PreserveFilmFiCaption(generated,current->texture,caption);
            if(!generated) {
                ++processingStatistics.filmFiCaptionFallbacks;
                reason=FilmFiGuard::Protected;
            }
        }
        cueBoundaryDecision=generated?(selected.hasSubtitle?"filmfi-caption":sports?"filmfi-sports":"filmfi"):
            reason==FilmFiGuard::Clear?"filmfi-source":"filmfi-guard";
        if(generated) {
            picture.planes[0].texture=generated;
            if(trace && native)trace->AddCandidate(history[floor-1]->sequence);
            if(trace && replacement)trace->AddCandidate(history[floor-position]->sequence);
            if(trace)trace->AddCandidate(history[floor+(replacement?stride-position:1)]->sequence);
        }
        const bool rendered=PresentFilmFi(renderer,picture,target,params);
        if(rendered) {
            ++processingStatistics.outputRenders;
            if(native) {
                if(generated)++processingStatistics.nativeBlends;
                else ++processingStatistics.nativeFallbacks;
            }
            if(generated) {
                ++processingStatistics.filmFiGenerated;
                if(selected.hasSubtitle)++processingStatistics.filmFiCaptionBlends;
                if(sports && stride==3) {
                    if(offset==1)++processingStatistics.sportsFirstThird;
                    else ++processingStatistics.sportsSecondThird;
                }
            } else if(native || replacement || outputPts>history[floor]->pts+1e-8)CountFilmFiFallback(ready,reason,lookup);
            else ++processingStatistics.filmFiOriginal;
            lastHdrStatus=current->hdrStatus;lastHdrStatusAvailable=true;
            lastSubtitleSequence=SelectedSubtitleSequence();
        }
        const auto end=Clock::now();
        const auto ms=[](Clock::duration d){return std::chrono::duration<double,std::milli>(d).count();};
        if(ms(end-start)>filmFiPeak.totalMs) {
            filmFiPeak={sequence,processed,ms(end-start),ms(currentEnd-start),
                ms(prepEnd-currentEnd),ms(submitEnd-prepEnd),ms(end-submitEnd)};
        }
        return rendered;
    }
    bool RenderProcessed(pl_renderer renderer,const pl_frame& source,
        const pl_frame& target,pl_render_params& params,uint64_t epoch,DeadlineDispatchTrace* trace=nullptr) {
        lastHdrStatusAvailable=false;lastHdrStatus={};
        if(composition&&!PreflightCompositionOutput())return false;
        const Stored* selected=nullptr;
        const auto selectedSequence=SelectedPacketSequence();
        size_t selectedIndex=history.size();
        for(size_t i=0;i<history.size();++i)if(history[i]->sequence==selectedSequence) {
            selected=history[i].get();selectedIndex=i;break;
        }
        const bool held=subtitleFallbackSequence && selectedIndex<history.size();
        const auto entries=held?std::vector<NativeEntry>{{selectedIndex,0,0.0}}:NativeEntriesForOutput();
        if(trace)trace->candidatesSuppressedByFallback=held;
        std::vector<const pl_frame*> frames;
        std::vector<uint64_t> signatures;
        std::vector<RendererHdrStatus> hdrStatuses;
        using Timestamp=std::remove_const_t<std::remove_pointer_t<decltype(pl_frame_mix{}.timestamps)>>;
        std::vector<Timestamp> timestamps;
        std::array<std::array<bool,2>,8> used{};
        for(const auto& entry:entries) {
            const auto& packet=*history[entry.index];
            const int field=interlaced?entry.field:DeadlineDispatchTrace::ProgressiveField;
            if(selected&&history[entry.index].get()!=selected&&
                !CompatiblePresentation(*selected,packet,source.crop)) {
                if(trace)trace->AddCandidateDetail(packet.sequence,packet.signature,0,0,field,entry.offset,
                    DeadlineDispatchTrace::CandidateStatus::IncompatibleGeometry);
                continue;
            }
            if(trace)trace->AddCandidate(packet.sequence);
            Stored::Processed* processed=nullptr;
            if(held) {
                // The host selected before acquiring the target. Recheck actual
                // output metadata/mapping here; a changed contract reprocesses
                // this same owned clean picture and matching layer, never the
                // current raw picture. Rejecting only the cache would otherwise
                // send the host through its acquired-frame black-clear path.
                processed=&history[entry.index]->processed[0];
                const pl_tex output=target.num_planes==1?target.planes[0].texture:nullptr;
                if(output&&MatchesProcessedOutput(*processed,source,target,params,epoch,
                    output->params.w,output->params.h,false,true)) {
                    ++processingStatistics.sourceReuses;
                } else {
                    if(!ProcessSource(renderer,entry.index,entry.field,source,target,params,epoch,processed,trace)) {
                        if(trace)trace->AddCandidateDetail(packet.sequence,packet.signature,0,0,field,entry.offset,
                            DeadlineDispatchTrace::CandidateStatus::ProcessingFailed);
                        return false;
                    }
                    subtitleFallbackReason="complete-packet-remapped";
                }
            } else if(!ProcessSource(renderer,entry.index,entry.field,source,target,params,epoch,processed,trace)) {
                if(trace)trace->AddCandidateDetail(packet.sequence,packet.signature,0,0,field,entry.offset,
                    DeadlineDispatchTrace::CandidateStatus::ProcessingFailed);
                return false;
            }
            if(trace)trace->AddCandidateDetail(packet.sequence,packet.signature,processed->inputSignature,processed->signature,field,entry.offset,
                DeadlineDispatchTrace::CandidateStatus::Admitted);
            used[entry.index][entry.field]=true;
            frames.push_back(&processed->frame);signatures.push_back(processed->signature);
            hdrStatuses.push_back(processed->hdrStatus);
            timestamps.push_back(static_cast<Timestamp>(entry.offset));
        }
        if(frames.empty())return false;
        if(composition)lastSubtitleSequence=SelectedSubtitleSequence();
        if(interlaced) {
            const double unit=sourceDuration/(settings.cadence=="field"?2.0:1.0);
            lastSubmittedField=topFirst?PL_FIELD_TOP:PL_FIELD_BOTTOM;
            if(selected&&settings.cadence=="field"&&outputPts>=selected->pts+unit-1e-8)
                lastSubmittedField=pl_field_other(lastSubmittedField);
        }
        // Source work is complete; subsequent mix/output callbacks are not
        // attributable to the last processed packet.
        const uint64_t priorTraceSource=trace?trace->currentSource:0;
        const uint64_t priorTraceSignature=trace?trace->currentSignature:0;
        const uint64_t priorTraceInputSignature=trace?trace->currentInputSignature:0;
        const int priorTraceField=trace?trace->currentField:DeadlineDispatchTrace::UnknownField;
        if(trace) {trace->currentSource=0;trace->currentSignature=0;trace->currentInputSignature=0;
            trace->currentField=DeadlineDispatchTrace::UnknownField;}
        // Expensive source work is complete. Keep the final target overlays
        // live, but never run peak detection, tone mapping, NLS or LUTs again.
        pl_frame destination=target;
        destination.lut=nullptr;destination.icc=nullptr;destination.profile={};
        auto presentation=pl_render_fast_params;
        presentation.dither_params=params.dither_params;
        presentation.error_diffusion=params.error_diffusion;
        presentation.blend_params=params.blend_params;
        presentation.dynamic_constants=true;
        presentation.info_callback=params.info_callback;presentation.info_priv=params.info_priv;
        bool rendered=false;
        if(mixing&&!held) {
            presentation.frame_mixer=mixer;
            pl_frame_mix mix{};mix.num_frames=static_cast<int>(frames.size());
            mix.frames=frames.data();mix.signatures=signatures.data();mix.timestamps=timestamps.data();
            const double unit=sourceDuration/(interlaced&&settings.cadence=="field"?2.0:1.0);
            mix.vsync_duration=static_cast<float>(displayDuration/unit);
            // Stable libplacebo mixes in the target transfer domain. Use an
            // explicitly linear float target on both runtimes so blending is
            // consistent, then only encode/dither and add the live OSD.
            const pl_tex output=destination.planes[0].texture;
            pl_tex_params storage{};storage.w=output->params.w;storage.h=output->params.h;
            storage.format=pl_find_fmt(gpu,PL_FMT_FLOAT,4,16,0,
                static_cast<pl_fmt_caps>(PL_FMT_CAP_SAMPLEABLE|PL_FMT_CAP_RENDERABLE|PL_FMT_CAP_BLITTABLE));
            // The mixer clears borders when target.crop letterboxes the output.
            // Renderability alone cannot satisfy pl_frame_clear's blit contract.
            storage.sampleable=true;storage.renderable=true;storage.blit_dst=true;
            if(!storage.format||!pl_tex_recreate(gpu,&compositionSurface,&storage))return false;
            pl_frame linear=destination;linear.planes[0]={};
            linear.planes[0].texture=compositionSurface;linear.planes[0].components=4;
            for(int c=0;c<4;++c)linear.planes[0].component_mapping[c]=c;
            linear.repr=pl_color_repr_rgb;linear.repr.levels=PL_COLOR_LEVELS_FULL;
            linear.repr.alpha=PL_ALPHA_NONE;linear.color=frames.front()->color;
            linear.color.transfer=PL_COLOR_TRC_LINEAR;
            linear.overlays=nullptr;linear.num_overlays=0;
            auto blending=pl_render_fast_params;blending.frame_mixer=mixer;
            blending.dynamic_constants=true;
            blending.info_callback=params.info_callback;blending.info_priv=params.info_priv;
            rendered=pl_render_image_mix(renderer,&mix,&linear,&blending);
            if(rendered)rendered=pl_render_image(renderer,&linear,&destination,&presentation);
        } else {
            size_t current=0;for(size_t i=0;i<frames.size();++i)if(timestamps[i]<=1e-6)current=i;
            rendered=pl_render_image(renderer,frames[current],&destination,&presentation);
        }
        if(rendered) {
            ++processingStatistics.outputRenders;
            if(held)++processingStatistics.subtitleFallbackOutputs;
            // The output cue is the latest included source at/before the output
            // timestamp, exactly as in the non-mixing presentation selection.
            // Its snapshot survives later neighbour renders and cache reuse.
            size_t cue=0;for(size_t i=0;i<timestamps.size();++i)if(timestamps[i]<=1e-6)cue=i;
            lastHdrStatus=hdrStatuses[cue];lastHdrStatusAvailable=true;
        }
        // Keep only the active filter support. Raw history remains available
        // for deinterlacing and geometry guards; float output caches are bounded.
        // Optional subtitle readiness has no extra processed-picture anchor.
        for(size_t i=0;i<history.size();++i)for(int f=0;f<2;++f)if(!used[i][f]) {
            auto& processed=history[i]->processed[f];
            pl_tex_destroy(gpu,&processed.texture);processed.valid=false;
            if(nativeMode) {
                auto& prepared=history[i]->prepared[f];
                pl_tex_destroy(gpu,&prepared.texture);pl_tex_destroy(gpu,&prepared.subtitle);
                prepared.valid=false;
            }
        }
        if(trace) {trace->currentSource=priorTraceSource;trace->currentSignature=priorTraceSignature;
            trace->currentInputSignature=priorTraceInputSignature;trace->currentField=priorTraceField;}
        return rendered;
    }
    bool RenderComposition(pl_renderer renderer,const pl_frame& source,
        const pl_frame& target,pl_render_params& params,uint64_t epoch=0) {
        return RenderProcessed(renderer,source,target,params,epoch);
    }
    bool Render(pl_renderer renderer,const pl_frame& source,const pl_frame& target,
        pl_render_params& params,uint64_t epoch=0,DeadlineDispatchTrace* trace=nullptr,
        int completedDirectDraw=0) {
        lastSubmittedField=PL_FIELD_NONE;
        lastHdrStatusAvailable=false;lastHdrStatus={};
        if (completedDirectDraw) return completedDirectDraw>0;
        // The host skips preroll before acquiring the swapchain. A direct
        // caller also must not select a future packet before the first floor.
        if(FilmFiActive())
            return SelectedPacketSequence() && RenderFilmFi(renderer,source,target,params,epoch,trace);
        if(CompleteCompositionSelected())return RenderCompleteComposition(source,target,params,epoch,nullptr,trace);
        if(composition&&Active())return RenderProcessed(renderer,source,target,params,epoch,trace);
        if(!Active()||history.empty())return pl_render_image(renderer,&source,&target,&params);
        return RenderProcessed(renderer,source,target,params,epoch,trace);
    }
};
