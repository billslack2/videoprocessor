#pragma once
#include <SubtitleBoxLookahead.h>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <vector>

// Accepted caption metadata for current-source verification on the worker.
class SubtitleCueSeed {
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
};
