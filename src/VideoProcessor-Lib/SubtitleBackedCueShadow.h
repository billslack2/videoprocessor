#pragma once
#include <SubtitleBoxLookahead.h>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <vector>

// Research-only sampled comparison. A hit is never current pixel, absence,
// crop, cleanup or presentation authority; normal full analysis still runs.
class SubtitleBackedCueShadow {
public:
    struct Seed {
        ActivePictureFrameIdentity identity{};
        SubtitleBoxResult cue{};
        std::shared_ptr<const SubtitleInkSnapshot> ink;
        uint64_t policy=0,continuity=0;
        int width=0,height=0,top=0,bottom=0,nearBar=0,optimization=0;
        SubtitleScriptHint script=SubtitleScriptHint::Latin;
        unsigned stride=1;
        SubtitleBoxRect verified{};
        int movieLeft=0,movieRight=0;
        bool recovered=false;
    };
    struct Result {
        enum Decision { Unknown, Match, Changed } decision=Unknown;
        const char* reason="no-seed";
        uint64_t samples=0,seedGap=0;
        double elapsedMs=0;
    };
    static bool ExtractAccepted(const SubtitleBoxPreview& preview,const SubtitleBoxResult& accepted,Seed& out) {
        const auto& o=preview.current;
        if(!preview.available || !o.analyzed || o.pendingRefresh || o.analysisRefresh || o.discontinuity ||
           !o.text.detected || o.text.held || o.text.workLimit || !o.ink || !o.ink->rawEvidenceComplete ||
           !o.ink->paletteValid || !accepted.detected || accepted.held || accepted.revised ||
           accepted.confirmationPending || accepted.workLimit || !accepted.cue ||
           accepted.lineCount<1 || accepted.lineCount>3 || accepted.lineCount!=o.text.lineCount ||
           accepted.signature!=o.text.signature || !accepted.capturePanelMeasured || !o.text.capturePanelMeasured ||
           !o.identity.acceptedSequence || !o.identity.sourceFrameNumber || !o.identity.captureTimestamp ||
           !o.policyGeneration || !o.continuityGeneration || preview.policyGeneration!=o.policyGeneration ||
           preview.continuityGeneration!=o.continuityGeneration || !o.identity.analysisDomainKey ||
           !o.identity.transportGeneration || !o.identity.sourceFormatGeneration ||
           !o.identity.rendererGeneration) return false;
        for(int i=0;i<accepted.lineCount;++i) {
            const auto& a=accepted.lineBounds[i];const auto& b=o.text.lineBounds[i];
            const auto& ap=accepted.lineCapturePanels[i];const auto& bp=o.text.lineCapturePanels[i];
            if(!a.Valid() || a.left!=b.left || a.top!=b.top || a.right!=b.right || a.bottom!=b.bottom ||
               ap.left!=bp.left || ap.top!=bp.top || ap.right!=bp.right || ap.bottom!=bp.bottom ||
               accepted.lineSignatures[i]!=o.text.lineSignatures[i]) return false;
        }
        out.verified=o.glyphLocalVerifiedBounds;out.movieLeft=o.sharedPicture.bounds.left;out.movieRight=o.sharedPicture.bounds.right;
        out.recovered=o.text.diagnosticReason && std::strcmp(o.text.diagnosticReason,"displayed-cue-current-pixels")==0;
        out.identity=o.identity;out.cue=accepted;out.ink=o.ink;out.policy=o.policyGeneration;
        out.continuity=o.continuityGeneration;out.width=o.width;out.height=o.height;
        out.top=o.pictureTop;out.bottom=o.pictureBottom;out.nearBar=o.nearBarDistance;
        out.optimization=o.optimizationMode;out.script=o.scriptHint;out.stride=o.analysisStride;
        return out.width>0 && out.height>0 && (out.stride==1 || out.stride==2);
    }
    bool SetSeed(Seed seed) {
        Reset(); const auto ink=seed.ink;
        if(!ink || !ink->paletteValid || !ink->rawEvidenceComplete || ink->width<=0 || ink->width>960 ||
           ink->height<=0 || ink->height>540 || ink->step<=0 || ink->sourceRows.size()!=size_t(ink->height))return false;
        const size_t count=size_t(ink->width)*ink->height, words=(count+63)/64;
        if(ink->ownedInk.size()!=words || ink->rawInk.size()!=words || ink->blackBacking.size()!=words)return false;
        std::vector<uint64_t> covered(words,0);
        for(int line=0;line<seed.cue.lineCount;++line) {
            const auto& b=seed.cue.lineBounds[line];const auto& card=seed.cue.lineCapturePanels[line];
            for(int y=0;y<ink->height;++y) {
                const int sy=ink->sourceRows[size_t(y)];
                if(sy<(std::max)(0,b.top-2*ink->step)||sy>=(std::min)(seed.height,b.bottom+2*ink->step))continue;
                const int lo=(std::max)(0,b.left-2*ink->step)/ink->step;
                const int hi=(std::min)(ink->width,(b.right+3*ink->step-1)/ink->step);
                for(int x=lo;x<hi;++x) {
                    const int sx=x*ink->step; const bool owned=ink->Get(x,y,true);
                    const bool bar=(seed.top>0&&sy<seed.top)||(seed.bottom<seed.height&&sy>=seed.bottom);
                    const bool inside=card.Valid()&&sx>=card.left&&sx<card.right&&sy>=card.top&&sy<card.bottom;
                    const bool linePixel=sx>=b.left&&sx<b.right&&sy>=b.top&&sy<b.bottom;
                    if(owned && !(bar||inside))return false;
                    if(!(bar||inside) || (!owned && !(linePixel&&ink->Black(x,y))))continue;
                    if(owned && !ink->Get(x,y,false))return false;
                    const size_t bit=size_t(y)*ink->width+x;
                    if(covered[bit/64] & (uint64_t{1}<<(bit%64)))continue;
                    covered[bit/64]|=uint64_t{1}<<(bit%64);
                    if(m_points.size()>=16384)return false;
                    m_points.push_back({sx,sy,owned});
                }
            }
        }
        for(size_t i=0;i<words;++i)if(ink->ownedInk[i]&~covered[i]){Reset();return false;}
        bool bright=false,dark=false;for(const auto& p:m_points){bright|=p.ink;dark|=!p.ink;}
        if(!bright || !dark){Reset();return false;}
        m_floor=ink->inkFloor;m_black=ink->blackLimit;m_u=ink->inkU;m_v=ink->inkV;
        m_seed=std::move(seed);m_last={};m_valid=true;return true;
    }
    Result Observe(const AnalysisLumaSource& source,const SubtitleBoxObservation& key) {
        const auto start=std::chrono::steady_clock::now();Result r;
        const auto finish=[&](){r.elapsedMs=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();return r;};
        if(!m_valid)return finish();
        const auto& a=m_seed.identity;const auto& b=key.identity;
        if(!source.IsValid() || source.width!=m_seed.width || source.height!=m_seed.height || key.discontinuity ||
           key.width!=m_seed.width || key.height!=m_seed.height || key.policyGeneration!=m_seed.policy ||
           key.continuityGeneration!=m_seed.continuity || key.nearBarDistance!=m_seed.nearBar ||
           key.optimizationMode!=m_seed.optimization || key.scriptHint!=m_seed.script || key.analysisStride!=m_seed.stride ||
           a.transportGeneration!=b.transportGeneration || a.sourceFormatGeneration!=b.sourceFormatGeneration ||
           a.viewportGeneration!=b.viewportGeneration || a.rendererGeneration!=b.rendererGeneration ||
           a.analysisDomainKey!=b.analysisDomainKey || b.acceptedSequence<=a.acceptedSequence ||
           b.sourceFrameNumber<=a.sourceFrameNumber || b.captureTimestamp<=a.captureTimestamp) {r.reason="context";m_valid=false;return finish();}
        const auto gap=b.acceptedSequence-a.acceptedSequence;r.seedGap=gap;
        if(gap>48u*m_seed.stride || b.sourceFrameNumber-a.sourceFrameNumber!=gap) {r.reason="seed-age-or-source-gap";m_valid=false;return finish();}
        if(m_last.acceptedSequence && (b.acceptedSequence-m_last.acceptedSequence!=m_seed.stride ||
           b.sourceFrameNumber-m_last.sourceFrameNumber!=m_seed.stride || b.captureTimestamp<=m_last.captureTimestamp)) {
            r.reason="worker-gap";m_valid=false;return finish();
        }
        if(!m_last.acceptedSequence && gap>4u*m_seed.stride) {r.reason="initial-seed-gap";return finish();}
        m_last=b;
        for(const auto& point:m_points) {
            AnalysisLumaSample p;++r.samples;
            if(!source.Sample(point.x,point.y,p)) {r.reason="sample-unavailable";m_valid=false;return finish();}
            const bool bright=p.luma>=m_floor && std::abs(int(p.chromaU)-m_u)<=80 && std::abs(int(p.chromaV)-m_v)<=80;
            if(point.ink ? !bright : p.luma>m_black) {r.decision=Result::Changed;r.reason="sample-changed";m_valid=false;return finish();}
        }
        r.decision=Result::Match;r.reason="sampled-match";return finish();
    }
    // This is an after-the-fact comparison to the independent ordinary scan,
    // not evidence that either method proves the actual displayed caption.
    int CompareFullResult(const SubtitleBoxObservation& full) const {
        if(!m_valid || !full.analyzed || full.pendingRefresh || full.analysisRefresh ||
           full.pictureTop!=m_seed.top || full.pictureBottom!=m_seed.bottom || !full.barEvidence.available ||
           full.barEvidence.top!=m_seed.top || full.barEvidence.bottom!=m_seed.bottom ||
           full.barEvidence.topRevalidatedAtReference || full.barEvidence.topRevalidatedNearby ||
           full.barEvidence.bottomRevalidatedAtReference || full.barEvidence.bottomRevalidatedNearby ||
           full.barEvidence.captionBackedTop || full.barEvidence.captionBackedBottom || full.text.workLimit ||
           full.text.held || !full.ink || !full.ink->rawEvidenceComplete ||
           (full.pictureTop>0 && !full.text.topSearchComplete) ||
           (full.pictureBottom<full.height && !full.text.bottomSearchComplete))return 0;
        if(!full.text.detected)return 1;
        if(full.text.lineCount!=m_seed.cue.lineCount || full.text.signature!=m_seed.cue.signature)return 2;
        for(int i=0;i<full.text.lineCount;++i) {
            const auto& a=full.text.lineBounds[i];const auto& b=m_seed.cue.lineBounds[i];
            if(a.left!=b.left || a.top!=b.top || a.right!=b.right || a.bottom!=b.bottom ||
               full.text.lineSignatures[i]!=m_seed.cue.lineSignatures[i])return 2;
        }
        if(!m_seed.ink || full.ink->ownedInk!=m_seed.ink->ownedInk)return 2;
        if(full.text.capturePanelMeasured!=m_seed.cue.capturePanelMeasured ||
           full.text.nearBarEligibilityMeasured!=m_seed.cue.nearBarEligibilityMeasured ||
           full.text.nearBarEligible!=m_seed.cue.nearBarEligible)return 4;
        for(int i=0;i<full.text.lineCount;++i) {
            const auto& a=full.text.lineCapturePanels[i];const auto& b=m_seed.cue.lineCapturePanels[i];
            if(a.left!=b.left || a.top!=b.top || a.right!=b.right || a.bottom!=b.bottom)return 4;
        }
        return 3;
    }
    void Reset(){m_seed={};m_last={};m_points.clear();m_valid=false;}
private:
    struct Point{int x,y;bool ink;};
    Seed m_seed{};ActivePictureFrameIdentity m_last{};std::vector<Point> m_points;
    int m_floor=0,m_black=0,m_u=512,m_v=512;bool m_valid=false;
};
