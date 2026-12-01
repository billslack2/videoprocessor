#pragma once
#include <SubtitleBoxLookahead.h>
#include <SubtitleBackgroundGuard.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>

struct SubtitleBoxPadding
{
    int sides = 60, top = 40, bottom = 21;
    SubtitleBoxPadding() = default;
    SubtitleBoxPadding(int uniform) : sides(uniform), top(uniform), bottom(uniform) {}
    SubtitleBoxPadding(int horizontal, int above, int below) : sides(horizontal), top(above), bottom(below) {}
    bool Valid() const { return sides >= 0 && top >= 0 && bottom >= 0; }
    bool operator==(const SubtitleBoxPadding& other) const {
        return sides == other.sides && top == other.top && bottom == other.bottom;
    }
};

// All rectangles and distances use half-open, unscaled source-raster pixels.
// The caller supplies an accepted current cue and fresh picture authority.
inline SubtitleBoxRect ExpandSubtitleBox(const SubtitleBoxRect& bounds,
    int width, int height, SubtitleBoxPadding padding = {})
{
    if (!bounds.Valid() || width <= 0 || height <= 0 || !padding.Valid() ||
        bounds.right <= 0 || bounds.bottom <= 0 || bounds.left >= width || bounds.top >= height)
        return {};
    auto clip = [](int64_t value, int limit) {
        return static_cast<int>((std::max)(int64_t(0), (std::min)(int64_t(limit), value)));
    };
    return {clip(int64_t(bounds.left) - padding.sides, width),
        clip(int64_t(bounds.top) - padding.top, height),
        clip(int64_t(bounds.right) + padding.sides, width),
        clip(int64_t(bounds.bottom) + padding.bottom, height)};
}

// Configured padding is retained where its margin is clear. Nearby sampled
// glyph ink limits expansion when the requested margin would cross that ink.
inline SubtitleBoxPadding LimitSubtitlePaddingAtGlyphInk(const SubtitleBoxRect& bounds,
    int width, int height, SubtitleBoxPadding requested, const SubtitleInkSnapshot* ink)
{
    if (!bounds.Valid() || width <= 0 || height <= 0 || !requested.Valid() ||
        !ink || ink->step <= 0 || ink->width <= 0 || ink->height <= 0 ||
        ink->sourceRows.size() != static_cast<size_t>(ink->height)) return requested;

    const int x0=(std::max)(0,bounds.left/ink->step);
    const int x1=(std::min)(ink->width,(bounds.right+ink->step-1)/ink->step);
    const int y0=(std::max)(0,bounds.top/ink->step);
    const int y1=(std::min)(ink->height,(bounds.bottom+ink->step-1)/ink->step);
    if(x0>=x1 || y0>=y1) return requested;
    const int rowSupport=(std::max)(2,(std::min)(8,(x1-x0)/120));
    const int columnSupport=(std::max)(2,(std::min)(8,(y1-y0)/40));

    int nearestAbove=-1,nearestBelow=height+1;
    auto clipToRaster=[](int64_t value,int limit) {
        return static_cast<int>((std::max)(int64_t(0),(std::min)(int64_t(limit),value)));
    };
    const int topLimit=clipToRaster(int64_t(bounds.top)-requested.top,height);
    const int bottomLimit=clipToRaster(int64_t(bounds.bottom)+requested.bottom,height);
    for(int y=0;y<ink->height;++y) {
        const int sourceY=ink->sourceRows[static_cast<size_t>(y)];
        if(sourceY<topLimit || sourceY>=bottomLimit ||
            (sourceY>=bounds.top && sourceY<bounds.bottom)) continue;
        int support=0;
        for(int x=x0;x<x1;++x) support+=ink->Get(x,y);
        if(support<rowSupport) continue;
        if(sourceY<bounds.top) nearestAbove=(std::max)(nearestAbove,sourceY);
        else nearestBelow=(std::min)(nearestBelow,sourceY);
    }

    SubtitleBoxPadding safe=requested;
    if(nearestAbove>=0)
        safe.top=(std::min)(safe.top,(std::max)(0,bounds.top-nearestAbove-ink->step));
    if(nearestBelow<=height)
        safe.bottom=(std::min)(safe.bottom,(std::max)(0,nearestBelow-bounds.bottom));

    int nearestLeft=-1,nearestRight=width+1;
    const int leftLimit=clipToRaster(int64_t(bounds.left)-requested.sides,width);
    const int rightLimit=clipToRaster(int64_t(bounds.right)+requested.sides,width);
    for(int x=0;x<ink->width;++x) {
        const int sourceX=x*ink->step;
        if(sourceX<leftLimit || sourceX>=rightLimit ||
            (sourceX>=bounds.left && sourceX<bounds.right)) continue;
        int support=0;
        for(int y=y0;y<y1;++y) support+=ink->Get(x,y);
        if(support<columnSupport) continue;
        if(sourceX<bounds.left) nearestLeft=(std::max)(nearestLeft,sourceX);
        else nearestRight=(std::min)(nearestRight,sourceX);
    }
    if(nearestLeft>=0)
        safe.sides=(std::min)(safe.sides,(std::max)(0,bounds.left-nearestLeft-ink->step));
    if(nearestRight<=width)
        safe.sides=(std::min)(safe.sides,(std::max)(0,nearestRight-bounds.right));
    return safe;
}

// The accepted per-line measurements own extraction. The overall cue bounds
// may be frozen by tracking, so they must not clip current verified glyphs or
// their antialias fringe. Picture capture still requires measured card ownership;
// this guard cannot grant subtitle/bar eligibility or change display padding.
inline std::array<SubtitleBoxRect,3> SubtitleGlyphCaptureLines(
    const SubtitleBoxResult& text,int width,int height)
{
    std::array<SubtitleBoxRect,3> lines{};
    const int leading=SubtitleBoxDetector::SamplingStep(width,height)-1;
    constexpr int fringe=2; // Native antialias pixels; never configured display padding.
    for(int i=0;i<text.lineCount && i<3;++i) {
        const auto& line=text.lineBounds[i];
        if(!line.Valid())continue;
        lines[i]={(std::max)(0,line.left-leading-fringe),
            (std::max)(0,line.top-leading),
            (std::min)(width,line.right+fringe),
            (std::min)(height,line.bottom)};
    }
    return lines;
}
inline SubtitleBoxRect SubtitleGlyphCaptureBounds(const SubtitleBoxResult& text,int width,int height)
{
    SubtitleBoxRect glyphs{};
    for(const auto& line:SubtitleGlyphCaptureLines(text,width,height)) {
        if(!line.Valid())continue;
        if(!glyphs.Valid())glyphs=line;
        else glyphs={(std::min)(glyphs.left,line.left),(std::min)(glyphs.top,line.top),
            (std::max)(glyphs.right,line.right),(std::max)(glyphs.bottom,line.bottom)};
    }
    return glyphs.Valid()?glyphs:ExpandSubtitleBox(text.bounds,width,height,0);
}

// Percentages apply to one typical glyph row, never the multiline block.
// Fixed mode preserves the historical source-pixel settings and fallback.
struct SubtitlePaddingPolicy
{
    bool glyphRelative=false;
    int sidesPercent=75,topPercent=35,bottomPercent=25;
    int minimumHeadroomPixels=0;
    bool operator==(const SubtitlePaddingPolicy& b) const {
        return glyphRelative==b.glyphRelative && sidesPercent==b.sidesPercent &&
            topPercent==b.topPercent && bottomPercent==b.bottomPercent &&
            minimumHeadroomPixels==b.minimumHeadroomPixels;
    }
};
inline int SubtitleTypicalLineHeight(const SubtitleBoxResult& text)
{
    std::array<int,3> heights{};int count=0;
    for(int i=0;i<text.lineCount && i<3;++i) {
        const auto& line=text.lineBounds[i];
        if(line.Valid()) heights[count++]=line.bottom-line.top;
    }
    if(count==0) return 0;
    std::sort(heights.begin(),heights.begin()+count);
    // Detached punctuation may be grouped into a short row. Keep it in the
    // capture envelope, but do not let it define the font's padding scale.
    const int floor=(heights[count-1]+1)/2;
    int first=0;while(first<count-1 && heights[first]<floor) ++first;
    return heights[first+(count-first)/2];
}
inline SubtitleBoxPadding SubtitleRelativePadding(int height,const SubtitlePaddingPolicy& policy)
{
    auto scale=[height](int percent) {
        return int((std::min)(int64_t(500),(std::max)(int64_t(0),
            (int64_t(height)*(std::max)(0,(std::min)(200,percent))+99)/100)));
    };
    return {scale(policy.sidesPercent),scale(policy.topPercent),scale(policy.bottomPercent)};
}

// Establish a guarded margin from the acquisition window, then freeze it for
// the unchanged cue. Moving scenery must neither shrink nor restore that margin.
class SubtitlePaddingGuard
{
public:
    void Reset()
    {
        m_reference={};m_safe={};m_requested={};m_cue=0;m_policy=0;m_continuity=0;
        m_valid=false;m_glyphHeight=0;m_displayBounds={};m_scalePolicy={};
        m_cachedPictureTop=m_cachedPictureBottom=0;
    }
    int GlyphHeight() const { return m_glyphHeight; }
    SubtitleBoxRect DisplayBounds() const { return m_displayBounds; }
    SubtitleBoxPadding Consume(const SubtitleBoxResult& text,const SubtitleBoxPreview& preview,
        SubtitleBoxPadding requested,SubtitlePaddingPolicy scalePolicy={},
        const SubtitleCueContinuation* cueContinuation=nullptr)
    {
        if(!preview.available || (!text.detected && !text.held) || !text.bounds.Valid()) {
            Reset();return requested;
        }
        const auto& current=preview.current;
        if(cueContinuation && m_valid && m_cue==text.cue && m_requested==requested &&
            m_scalePolicy==scalePolicy && m_policy==preview.policyGeneration &&
            m_continuity==preview.continuityGeneration && !current.discontinuity &&
            current.sharedPicture.required && current.pictureAuthorityUnavailableForMeasurement &&
            !current.sharedPicture.AvailableFor(current.identity,current.width,current.height) &&
            SameLocalSubtitlePresentationContext(m_reference,current) &&
            cueContinuation->MatchesLocal(current.identity,preview.policyGeneration,
                preview.continuityGeneration,current.width,current.height,text,m_reference.identity) &&
            cueContinuation->MatchesCachedGlyphPicture(m_cachedPictureTop,m_cachedPictureBottom)) {
            m_reference=current;m_reference.ink.reset();m_reference.text={};
            return m_safe;
        }
        if(cueContinuation && m_valid && m_cue==text.cue && m_requested==requested && m_scalePolicy==scalePolicy &&
            m_policy==preview.policyGeneration && m_continuity==preview.continuityGeneration &&
            cueContinuation->Matches(preview.current.identity,preview.policyGeneration,preview.continuityGeneration,
                text,preview.current.sharedPicture.bounds) &&
            preview.current.sharedPicture.AvailableFor(preview.current.identity,preview.current.width,preview.current.height))
            return m_safe;
        const bool same=m_valid && m_cue==text.cue && m_requested==requested && m_scalePolicy==scalePolicy &&
            m_policy==preview.policyGeneration && m_continuity==preview.continuityGeneration &&
            !preview.current.discontinuity && SameCueContext(m_reference,preview.current);
        if(!same) {
            m_requested=requested;m_scalePolicy=scalePolicy;m_cue=text.cue;
            m_policy=preview.policyGeneration;m_continuity=preview.continuityGeneration;
            m_valid=true;m_glyphHeight=0;
            m_cachedPictureTop=preview.current.pictureTop;
            m_cachedPictureBottom=preview.current.pictureBottom;
            m_displayBounds=scalePolicy.glyphRelative
                ? SubtitleGlyphCaptureBounds(text,preview.current.width,preview.current.height) : text.bounds;
            if(scalePolicy.glyphRelative) {
                std::array<int,6> heights{};int count=0;
                auto measure=[&](const SubtitleBoxResult& measured) {
                    const int h=SubtitleTypicalLineHeight(measured);
                    if(h>0 && count<int(heights.size()))heights[count++]=h;
                };
                measure(text);
                // No extra latency or scan: use the already queued, consecutive
                // observations of this cue. An unrelated future cue never votes.
                for(unsigned i=0;i<preview.followingCount && i<preview.following.size();++i) {
                    const auto& next=preview.following[i];
                    if(!next.analyzed || next.discontinuity ||
                        next.identity.acceptedSequence!=preview.current.identity.acceptedSequence+i+1 ||
                        !SubtitleBoxLookahead::SameCue(preview.current,next))break;
                    measure(next.text);
                }
                if(count>0) {
                    std::sort(heights.begin(),heights.begin()+count);
                    m_glyphHeight=heights[count/2];
                    requested=SubtitleRelativePadding(m_glyphHeight,scalePolicy);
                }
            }
            m_safe=requested;
            const auto include=[&](const SubtitleBoxObservation& observation) {
                if(!observation.text.detected || !observation.ink) return;
                const auto measured=LimitSubtitlePaddingAtGlyphInk(m_displayBounds,
                    observation.width,observation.height,requested,observation.ink.get());
                m_safe.sides=(std::min)(m_safe.sides,measured.sides);
                m_safe.top=(std::min)(m_safe.top,measured.top);
                m_safe.bottom=(std::min)(m_safe.bottom,measured.bottom);
            };
            include(preview.current);
            // Only consecutive queued observations of this cue participate.
            // Future captions, scene/context changes and seeks cannot set its margin.
            for(unsigned i=0;i<preview.followingCount && i<preview.following.size();++i) {
                const auto& next=preview.following[i];
                if(!next.analyzed || next.discontinuity ||
                    next.identity.acceptedSequence!=preview.current.identity.acceptedSequence+i+1 ||
                    !SubtitleBoxLookahead::SameCue(preview.current,next)) break;
                include(next);
            }
        }
        if(same && scalePolicy.glyphRelative && text.revised) {
            // Only an expansion already confirmed by cue tracking may resize
            // an acquired display box. Raw measurement jitter cannot breathe.
            auto current=SubtitleGlyphCaptureBounds(text,preview.current.width,preview.current.height);
            // The tracker may confirm detached extension ink before line grouping
            // incorporates it. Its revised accepted bounds are also display proof.
            if(current.Valid()) current={(std::min)(current.left,text.bounds.left),
                (std::min)(current.top,text.bounds.top),(std::max)(current.right,text.bounds.right),
                (std::max)(current.bottom,text.bounds.bottom)};
            if(current.Valid()) m_displayBounds={
                (std::min)(m_displayBounds.left,current.left),(std::min)(m_displayBounds.top,current.top),
                (std::max)(m_displayBounds.right,current.right),(std::max)(m_displayBounds.bottom,current.bottom)};
        }
        // A display-only floor above the frozen glyph envelope. Nearby ink can
        // limit detection/capture padding, but must not remove requested visual
        // headroom. Keyed extraction retains its independent per-line masks.
        m_safe.top=(std::max)(m_safe.top,(std::max)(0,(std::min)(200,scalePolicy.minimumHeadroomPixels)));
        m_reference=preview.current;
        return m_safe;
    }
private:
    static bool SameLocalSubtitlePresentationContext(const SubtitleBoxObservation& a,
        const SubtitleBoxObservation& b) {
        const auto& x=a.identity;const auto& y=b.identity;
        return x.transportGeneration==y.transportGeneration &&
            x.sourceFormatGeneration==y.sourceFormatGeneration &&
            x.analysisDomainKey==y.analysisDomainKey && x.viewportGeneration==y.viewportGeneration &&
            x.rendererGeneration==y.rendererGeneration && a.width==b.width && a.height==b.height &&
            a.scriptHint==b.scriptHint && a.optimizationMode==b.optimizationMode &&
            a.nearBarDistance==b.nearBarDistance;
    }
    static bool SameCueContext(const SubtitleBoxObservation& a,const SubtitleBoxObservation& b)
    {
        const auto& x=a.identity;const auto& y=b.identity;
        return x.transportGeneration==y.transportGeneration &&
            x.sourceFormatGeneration==y.sourceFormatGeneration &&
            x.viewportGeneration==y.viewportGeneration && x.rendererGeneration==y.rendererGeneration &&
            a.width==b.width && a.height==b.height &&
            (a.pictureTop>0)==(b.pictureTop>0) &&
            (a.pictureBottom<a.height)==(b.pictureBottom<b.height) &&
            std::abs(a.pictureTop-b.pictureTop)<(std::max)(1,a.height/180) &&
            std::abs(a.pictureBottom-b.pictureBottom)<(std::max)(1,a.height/180);
    }
    SubtitleBoxObservation m_reference;
    SubtitleBoxPadding m_safe,m_requested;
    uint64_t m_cue=0,m_policy=0,m_continuity=0;
    bool m_valid=false;
    int m_glyphHeight=0;
    SubtitleBoxRect m_displayBounds;
    SubtitlePaddingPolicy m_scalePolicy;
    int m_cachedPictureTop=0,m_cachedPictureBottom=0;
};

struct SubtitleCutPasteGeometry
{
    SubtitleBoxRect source, destination, content, generatedCleanup, pictureCapture;
    // Exact-current native row spans remove a rounded backing without erasing
    // the live corners of its bounding box. The legacy cleanup rectangle stays
    // the fully proved common intersection for existing ownership contracts.
    std::array<SubtitleBoxRect,128> generatedCleanupRows{};
    unsigned generatedCleanupRowCount=0;
    // Donor exclusion only: includes the measured edge collar, never erasure.
    SubtitleBoxRect generatedCleanupExclusion;
    // Explicit AR-owner movie domain and stable cue sampling veto. Neither
    // supplies physical subtitle ownership nor changes the current erase mask.
    SubtitleBoxRect acceptedMovie, donorExclusion;
    bool donorFromTop=false;
    std::array<SubtitleBoxRect,3> glyphLines{};
    // Display-only mapping, applied after stable placement. Source ownership and
    // source cleanup stay in the original raster. Default keeps the exact old path.
    float glyphScale=1.0f,glyphTranslateX=0.0f,glyphTranslateY=0.0f;
    SubtitleBoxRect placementLimits, layoutContent, layoutCoverage;
    SubtitleBoxRect cleanupLimit; // Fresh local proof, when backing edges are hidden.
    bool centeredGlyphMapping=false, roundedCorners=true, extendToBar=true, pictureIntrusion=false;
    bool backgroundGuarded=false;
    bool pendingGlyphsOnly=false;
    bool sourceSupportRequired=false; // Retained AR supplies geometry, never black-pixel ownership.
    int pictureTop = 0, pictureBottom = 0;
    // Display-only attachment edges. They grant no source glyph or cleanup ownership.
    int displayPictureLeft = 0, displayPictureTop = 0, displayPictureRight = 0, displayPictureBottom = 0;
    bool valid = false;
    bool fromTopBar = false;
};

// Preserve only sampling geometry, never pixels or erasure authority. Current
// cleanup may change while the same cue remains accepted; its donor veto may
// grow for safety but cannot shrink back on a weaker background measurement.
class SubtitleDonorGeometryTracker {
public:
    void Reset() {m_valid=false;m_exclusion={};m_cue=0;}
    bool Apply(SubtitleCutPasteGeometry& g,const SubtitleBoxRect& acceptedDomain,
        const SubtitleBoxResult& accepted,const SubtitleBoxObservation& current) {
        const auto movie=acceptedDomain; // Copy before clearing potentially aliased output.
        g.acceptedMovie={};g.donorExclusion={};
        if(!g.valid || !movie.Valid() || movie.left<0 || movie.top<0 ||
            movie.right>current.width || movie.bottom>current.height || !accepted.detected) {
            Reset();return false;
        }
        auto unite=[](const SubtitleBoxRect& a,const SubtitleBoxRect& b) {
            return !a.Valid()?b:!b.Valid()?a:SubtitleBoxRect{(std::min)(a.left,b.left),
                (std::min)(a.top,b.top),(std::max)(a.right,b.right),(std::max)(a.bottom,b.bottom)};
        };
        auto exclusion=unite(g.generatedCleanupExclusion,g.generatedCleanup);
        exclusion=unite(exclusion,g.source);exclusion=unite(exclusion,g.content);
        for(const auto& row:g.glyphLines)exclusion=unite(exclusion,row);
        if(!exclusion.Valid()) {Reset();return false;}
        exclusion={(std::max)(movie.left,exclusion.left),(std::max)(movie.top,exclusion.top),
            (std::min)(movie.right,exclusion.right),(std::min)(movie.bottom,exclusion.bottom)};
        if(!exclusion.Valid())exclusion={};
        // A wholly bar-side cue has no movie-pixel donor veto.
        const auto& a=m_identity;const auto& b=current.identity;
        const bool context=m_valid && !current.discontinuity &&
            m_width==current.width && m_height==current.height &&
            m_policy==current.policyGeneration && m_continuity==current.continuityGeneration &&
            a.transportGeneration==b.transportGeneration && a.sourceFormatGeneration==b.sourceFormatGeneration &&
            a.viewportGeneration==b.viewportGeneration && a.rendererGeneration==b.rendererGeneration &&
            a.analysisDomainKey==b.analysisDomainKey;
        const bool same=context && m_cue==accepted.cue &&
            m_movie.left==movie.left && m_movie.top==movie.top &&
            m_movie.right==movie.right && m_movie.bottom==movie.bottom;
        if(context && b.acceptedSequence<=a.acceptedSequence) {
            // A late optional result can serve only its own current-source
            // draw. It cannot rewrite donor geometry used by later sources.
            g.acceptedMovie=movie;g.donorExclusion=same?unite(m_exclusion,exclusion):exclusion;
            g.donorFromTop=same?m_fromTop:g.fromTopBar;return true;
        }
        if(same)exclusion=unite(m_exclusion,exclusion);
        else m_fromTop=g.fromTopBar;
        g.acceptedMovie=movie;g.donorExclusion=exclusion;g.donorFromTop=m_fromTop;
        m_movie=movie;m_exclusion=exclusion;m_identity=current.identity;m_cue=accepted.cue;
        m_width=current.width;m_height=current.height;m_policy=current.policyGeneration;
        m_continuity=current.continuityGeneration;m_valid=true;return true;
    }
private:
    SubtitleBoxRect m_movie,m_exclusion;ActivePictureFrameIdentity m_identity;
    uint64_t m_cue=0,m_policy=0,m_continuity=0;
    int m_width=0,m_height=0;bool m_valid=false,m_fromTop=false;
};
inline void LimitSubtitleCleanupToLocalProof(SubtitleCutPasteGeometry& g) {
    if(!g.cleanupLimit.Valid())return;
    const auto clamp=[&](SubtitleBoxRect& r) {
        if(!r.Valid())return;
        const auto& v=g.cleanupLimit;
        r={(std::max)(r.left,v.left),(std::max)(r.top,v.top),
            (std::min)(r.right,v.right),(std::min)(r.bottom,v.bottom)};
        if(!r.Valid())r={};
    };
    clamp(g.generatedCleanup);clamp(g.layoutCoverage);clamp(g.pictureCapture);
}

inline SubtitleCutPasteGeometry ComputeSubtitleCutPaste(const SubtitleBoxRect& bounds,
    int width, int height, int pictureTop, int pictureBottom, SubtitleBoxPadding padding = {}, int gap = 0,
    const SubtitleBoxRect* sourcePanel = nullptr, int nearBarDistance=0,
    const SubtitleBoxRect* capturePanel = nullptr, bool verifiedNearBarEligible = false)
{
    SubtitleCutPasteGeometry result;
    result.pictureTop=pictureTop;result.pictureBottom=pictureBottom;
    result.displayPictureLeft=0;result.displayPictureTop=pictureTop;result.displayPictureRight=width;result.displayPictureBottom=pictureBottom;
    result.placementLimits={0,pictureTop,width,pictureBottom};
    if (width <= 0 || height <= 0 || pictureTop < 0 || pictureBottom > height ||
        pictureBottom <= pictureTop || !padding.Valid() || gap < 0 || !bounds.Valid() ||
        (nearBarDistance==0 && bounds.top >= pictureTop && bounds.bottom <= pictureBottom))
        return result;
    result.content = ExpandSubtitleBox(bounds, width, height, 0);
    result.layoutContent=result.content;
    result.source = ExpandSubtitleBox(bounds, width, height, padding);
    if (!result.source.Valid()) return result;
    // Display width must cover the measured opaque card, even when its blank
    // side margins exceed the configured glyph padding. This is not ink authority.
    if(sourcePanel && sourcePanel->Valid()) {
        result.source.left=(std::min)(result.source.left,(std::max)(0,sourcePanel->left));
        result.source.right=(std::max)(result.source.right,(std::min)(width,sourcePanel->right));
    }
    // Glyph keying may sample picture pixels only on the measured opaque card.
    // The conservative glyph envelope and display padding are not capture authority.
    const auto* capture=capturePanel ? capturePanel : sourcePanel;
    result.pictureCapture=capture ? SubtitleBoxRect{} : SubtitleBoxRect{0,pictureTop,width,pictureBottom};
    if(capture && capture->Valid()) {
        // Native card proof can include the few boundary rows where the
        // subtitle and AR edge estimates differ. Preserve that proof; clipping
        // it to the old estimate would cut real crossing glyphs after docking.
        result.pictureCapture={(std::max)(0,capture->left),
            (std::max)(capturePanel?0:pictureTop,capture->top),
            (std::min)(width,capture->right),
            (std::min)(capturePanel?height:pictureBottom,capture->bottom)};
        if(!result.pictureCapture.Valid()) result.pictureCapture={};
    }
    // The detected source card and the display margin are independent. Legacy
    // geometry-only callers retain their padded cleanup; live presentation
    // always supplies the measured panel, even when it is empty (bar-only cue).
    // A glyph envelope contains sampling fringe, not proof that those picture
    // pixels belonged to the original opaque card. Only measured coverage can
    // authorize live picture restoration; an absent panel authorizes none.
    const auto cleanup = sourcePanel ? *sourcePanel : result.source;
    result.generatedCleanup = {(std::max)(0,cleanup.left),
        (std::max)(cleanup.top,pictureTop),
        (std::min)(width,cleanup.right),
        (std::min)(cleanup.bottom,pictureBottom)};
    // Once an opaque near-bar card is accepted, cover the short picture gap
    // to the physical bar. This is backing/cleanup only, never glyph authority.
    if(result.generatedCleanup.Valid() && nearBarDistance>0) {
        if(pictureBottom<height && result.generatedCleanup.bottom>=pictureBottom-nearBarDistance)
            result.generatedCleanup.bottom=pictureBottom;
        if(pictureTop>0 && result.generatedCleanup.top<=pictureTop+nearBarDistance)
            result.generatedCleanup.top=pictureTop;
    }
    if (!result.generatedCleanup.Valid()) result.generatedCleanup = {};
    result.layoutCoverage=result.generatedCleanup;
    result.pictureIntrusion=result.generatedCleanup.Valid() ||
        (bounds.top<pictureBottom && bounds.bottom>pictureTop);
    // Classify with detected content, never padding. A top cue moves down;
    // a bottom cue moves up. Do not combine opposite-bar cues into one move.
    // Detector admission may use bounded black support when the backing edge
    // blends into black scenery. Use that authority only to choose placement;
    // never enlarge pictureCapture or generatedCleanup to make it qualify.
    const int topGap=pictureTop>0?bounds.top-pictureTop:(std::numeric_limits<int>::max)();
    const int bottomGap=pictureBottom<height?pictureBottom-bounds.bottom:(std::numeric_limits<int>::max)();
    const bool fromTop=pictureTop>0 && (bounds.top<pictureTop || (nearBarDistance>0 &&
        (verifiedNearBarEligible?topGap<bottomGap:sourcePanel && sourcePanel->Valid() && sourcePanel->top<=pictureTop+nearBarDistance)));
    const bool fromBottom=pictureBottom<height && (bounds.bottom>pictureBottom || (nearBarDistance>0 &&
        (verifiedNearBarEligible?bottomGap<topGap:sourcePanel && sourcePanel->Valid() && sourcePanel->bottom>=pictureBottom-nearBarDistance)));
    result.fromTopBar=fromTop;
    if(fromTop==fromBottom) return result;
    // Near-bar text can already be entirely inside the picture. Extend its
    // display-only bar-facing margin so docking never pulls those glyphs back
    // toward the bar. Actual crossing captions still move into the picture.
    if(nearBarDistance>0 && bounds.top>=pictureTop && bounds.bottom<=pictureBottom) {
        if(fromTop) result.source.top=(std::min)(result.source.top,pictureTop);
        else result.source.bottom=(std::max)(result.source.bottom,pictureBottom);
    }
    const int64_t panelHeight=int64_t(result.source.bottom)-result.source.top;
    const int64_t top=fromTop ? int64_t(pictureTop)+gap : int64_t(pictureBottom)-gap-panelHeight;
    const int64_t bottom=top+panelHeight;
    if (top < pictureTop || bottom > pictureBottom || bottom <= top ||
        (nearBarDistance==0 && (fromTop ? top<=result.source.top : top>=result.source.top)))
        return result;
    result.destination = {result.source.left, static_cast<int>(top),
        result.source.right, static_cast<int>(bottom)};
    result.valid = true;
    return result;
}

// Keep the complete moved panel inside the source rectangle selected by the
// normal auto-aspect/zoom path. Detection and original-card cleanup coordinates
// remain in the full source raster; only destination placement is constrained.
// Shared by placement and validation of the resulting composition. This is
// edge-estimate reconciliation only, never permission to crop picture pixels.
constexpr int SubtitlePhysicalEdgeReconciliationTolerance = 3;
inline SubtitleCutPasteGeometry FitSubtitleToVisiblePicture(SubtitleCutPasteGeometry g,
    SubtitleBoxRect visible, int gap=0)
{
    if(!g.valid || !visible.Valid() || gap<0) { g.valid=false;return g; }
    g.displayPictureLeft=visible.left;g.displayPictureTop=visible.top;g.displayPictureRight=visible.right;g.displayPictureBottom=visible.bottom;
    g.acceptedMovie=visible; // Explicit caller-owned movie domain, separate from sampling planes.
    // Reconcile only the few raster rows where the independent subtitle edge
    // differs from the AR owner's physical edge. These are composition-local
    // coordinates: neither detection nor AR state is changed. A real viewport
    // crop farther inside the picture remains placement-only. Using the physical
    // edge also prevents a bright picture sliver from bypassing card ownership
    // through the shader's unconditional black-bar glyph path.
    constexpr int edgeTolerance=SubtitlePhysicalEdgeReconciliationTolerance;
    if(std::abs(visible.top-g.pictureTop)<=edgeTolerance) {
        // Cleanup attached to the sampled bar must meet the physical bar too.
        // Otherwise its last row bypasses reconstruction and enters the blur
        // as live picture/backing. This never enlarges glyph ownership.
        if(g.generatedCleanup.Valid() && g.generatedCleanup.top==g.pictureTop)
            g.generatedCleanup.top=visible.top;
        g.pictureTop=visible.top;
    }
    if(std::abs(visible.bottom-g.pictureBottom)<=edgeTolerance) {
        if(g.generatedCleanup.Valid() && g.generatedCleanup.bottom==g.pictureBottom)
            g.generatedCleanup.bottom=visible.bottom;
        g.pictureBottom=visible.bottom;
    }
    // Output placement follows the independently selected visible picture.
    // Subtitle picture edges above remain source sampling and cleanup limits.
    const int64_t w=int64_t(g.destination.right)-g.destination.left;
    const int64_t h=int64_t(g.destination.bottom)-g.destination.top;
    if(!visible.Valid() || w>int64_t(visible.right)-visible.left ||
        h+gap>int64_t(visible.bottom)-visible.top) {g.valid=false;return g;}
    const bool fromTop=g.fromTopBar;
    const int left=(std::max)(visible.left,(std::min)(g.destination.left,int(int64_t(visible.right)-w)));
    const int top=fromTop ? visible.top+gap : int(int64_t(visible.bottom)-gap-h);
    g.destination={left,top,int(left+w),int(top+h)};
    g.placementLimits=visible;
    // Reconciled physical bar edges can expose a few rows of accepted ink.
    // A deeper viewport crop does not change these physical edge coordinates.
    g.pictureIntrusion |= g.content.Valid() && g.content.top<g.pictureBottom && g.content.bottom>g.pictureTop;
    LimitSubtitleCleanupToLocalProof(g);
    return g;
}

// The visible generated backing is the sole output footprint. Gaussian halos
// and donor exclusions are sampling domains, never additional paint domains.
inline SubtitleBoxRect SubtitleGeneratedBackingBounds(const SubtitleCutPasteGeometry& g)
{
    if(!g.valid || !g.destination.Valid())return {};
    const bool display=g.displayPictureBottom>g.displayPictureTop;
    const int top=display?g.displayPictureTop:g.pictureTop;
    const int bottom=display?g.displayPictureBottom:g.pictureBottom;
    return {g.destination.left-6,
        g.extendToBar && g.fromTopBar?(std::min)(g.destination.top,top)-2:g.destination.top,
        g.destination.right+6,
        g.extendToBar && !g.fromTopBar?(std::max)(g.destination.bottom,bottom)+2:g.destination.bottom};
}
// Source proof remains separate. Only its current repair candidates are clipped;
// the shader additionally applies this same backing's rounded silhouette.
inline bool ConstrainSubtitleCleanupToBacking(SubtitleCutPasteGeometry& g)
{
    if(!g.valid)return false;
    auto bounds=SubtitleGeneratedBackingBounds(g);
    const auto movie=g.placementLimits.Valid()?g.placementLimits:g.acceptedMovie;
    if(movie.Valid())bounds={(std::max)(bounds.left,movie.left),(std::max)(bounds.top,movie.top),
        (std::min)(bounds.right,movie.right),(std::min)(bounds.bottom,movie.bottom)};
    else {bounds.top=(std::max)(bounds.top,g.pictureTop);bounds.bottom=(std::min)(bounds.bottom,g.pictureBottom);}
    bool changed=false;
    const auto clip=[&](SubtitleBoxRect& r) {
        if(!r.Valid())return;
        const auto old=r;
        r={(std::max)(r.left,bounds.left),(std::max)(r.top,bounds.top),
           (std::min)(r.right,bounds.right),(std::min)(r.bottom,bounds.bottom)};
        if(!bounds.Valid() || !r.Valid())r={};
        changed|=old.left!=r.left || old.top!=r.top || old.right!=r.right || old.bottom!=r.bottom;
    };
    clip(g.generatedCleanup);clip(g.generatedCleanupExclusion);
    if(g.generatedCleanupRowCount>g.generatedCleanupRows.size()) {
        g.valid=false;g.generatedCleanupRows={};g.generatedCleanupRowCount=0;return true;
    }
    if(!g.generatedCleanupRowCount)return changed;
    std::array<SubtitleBoxRect,128> rows{};
    unsigned first=g.generatedCleanupRowCount,last=0;
    for(unsigned i=0;i<g.generatedCleanupRowCount;++i) {
        auto r=g.generatedCleanupRows[i];const int y=r.top;
        clip(r);rows[i]=r.Valid()?r:SubtitleBoxRect{0,y,0,y+1};
        if(r.Valid()){first=(std::min)(first,i);last=i+1;}
    }
    const unsigned count=last>first?last-first:0;
    changed|=count!=g.generatedCleanupRowCount;
    g.generatedCleanupRows={};
    for(unsigned i=0;i<count;++i)g.generatedCleanupRows[i]=rows[first+i];
    g.generatedCleanupRowCount=count;
    return changed;
}

// Cover the accepted original backing, then center vertically in its usable area. A local
// glyph-only proof has no reliable outer card boundary and keeps the native-glyph
// padding fallback. This is display coverage only: never enlarge cleanup/capture.
inline SubtitleCutPasteGeometry CoverMeasuredSubtitleBacking(SubtitleCutPasteGeometry g)
{
    if(!g.valid || !g.destination.Valid())return g;
    auto coverage=g.layoutCoverage;
    const auto include=[&](const SubtitleBoxRect& r) {
        if(!r.Valid())return;
        coverage=coverage.Valid()?SubtitleBoxRect{(std::min)(coverage.left,r.left),(std::min)(coverage.top,r.top),
            (std::max)(coverage.right,r.right),(std::max)(coverage.bottom,r.bottom)}:r;
    };
    include(g.generatedCleanup);
    for(unsigned i=0;i<g.generatedCleanupRowCount && i<g.generatedCleanupRows.size();++i)
        include(g.generatedCleanupRows[i]);
    const auto limits=g.placementLimits;
    if(!coverage.Valid() || !limits.Valid())return g;
    const SubtitleBoxRect visible{(std::max)(coverage.left,limits.left),
        (std::max)(coverage.top,limits.top),(std::min)(coverage.right,limits.right),
        (std::min)(coverage.bottom,limits.bottom)};
    if(!visible.Valid())return g;
    // Twelve native pixels cover the shader's maximum 28px rounded corner,
    // even at a viewport side with only the shader's 6px side extension. This
    // leaves the full original corner inside the -0.75px opaque AA threshold.
    const int margin=g.roundedCorners?12:2;
    const float oldCenterY=(g.destination.top+g.destination.bottom)*0.5f;
    g.destination.left=(std::max)(limits.left,(std::min)(g.destination.left,visible.left-margin));
    g.destination.right=(std::min)(limits.right,(std::max)(g.destination.right,visible.right+margin));
    // The attached bar-facing side is extended by the shader. Preserve its
    // configured text offset; grow only the picture-facing edge of the panel.
    if(g.fromTopBar)
        g.destination.bottom=(std::min)(limits.bottom,(std::max)(g.destination.bottom,visible.bottom+margin));
    else
        g.destination.top=(std::max)(limits.top,(std::min)(g.destination.top,visible.top-margin));
    // The bar-facing destination edge excludes the configured pixel strip.
    // Any newly owned picture-facing background belongs in the vertical pivot;
    // horizontal backing growth must not shift the text along the line.
    if(g.centeredGlyphMapping)
        g.glyphTranslateY+=(g.destination.top+g.destination.bottom)*0.5f-oldCenterY;
    g.extendToBar=true;
    return g;
}

// Center in the final owned background after excluding the reserved pixel strip.
// Source capture and cleanup remain immutable.
inline SubtitleCutPasteGeometry ApplySubtitleTextReduction(SubtitleCutPasteGeometry g,
    int reductionPercent,SubtitleBoxPadding padding=SubtitleBoxPadding(0),
    bool roundedCorners=true,bool floatBackground=false)
{
    if(!g.valid || !g.source.Valid() || !g.destination.Valid())return g;
    const auto ink=g.layoutContent.Valid()?g.layoutContent:g.content;
    if(!ink.Valid()) {g.valid=false;return g;}
    const float scale=float(100-(std::max)(0,(std::min)(75,reductionPercent)))/100.0f;
    const int side=(std::max)(0,padding.sides);
    // Both sides meet the larger configured minimum, so visual centering does
    // not sacrifice top headroom or bottom clearance.
    const int vertical=(std::max)(0,(std::max)(padding.top,padding.bottom));
    int w=int(std::ceil(scale*(ink.right-ink.left)))+2*side;
    int h=int(std::ceil(scale*(ink.bottom-ink.top)))+2*vertical;
    const auto limits=g.placementLimits;
    // Size the cue first, then include accepted backing in its vertical center.
    // Wider backing cannot change the horizontal pivot or rescale the text.
    if(limits.Valid()) {
        const int availableHeight=g.fromTopBar?limits.bottom-g.destination.top:g.destination.bottom-limits.top;
        // If symmetric requested margins cannot fit, retain the accepted cue
        // with the largest equal margins that do fit; never discard it merely
        // because centering made an otherwise valid margin larger.
        if(std::ceil(scale*(ink.bottom-ink.top))>availableHeight ||
            std::ceil(scale*(ink.right-ink.left))>limits.right-limits.left) {g.valid=false;return g;}
        h=(std::min)(h,availableHeight);w=(std::min)(w,limits.right-limits.left);
    }
    const float centerX=(ink.left+ink.right)*0.5f;
    int left=int(std::floor(centerX-w*0.5f)),right=left+w;

    if(limits.Valid()) {
        if(w>limits.right-limits.left) {g.valid=false;return g;}
        left=(std::max)(limits.left,(std::min)(left,limits.right-w));right=left+w;
    }
    // Existing placement supplies the bar-facing box edge, already offset.
    int top=g.fromTopBar?g.destination.top:g.destination.bottom-h;
    int bottom=g.fromTopBar?top+h:g.destination.bottom;

    if(limits.Valid() && (top<limits.top || bottom>limits.bottom)) {g.valid=false;return g;}
    g.destination={left,top,right,bottom};
    g.glyphScale=scale;g.centeredGlyphMapping=true;
    g.glyphTranslateX=(left+right)*0.5f-scale*(ink.left+ink.right)*0.5f;
    g.glyphTranslateY=(top+bottom)*0.5f-scale*(ink.top+ink.bottom)*0.5f;
    g.roundedCorners=roundedCorners;
    g.extendToBar=!floatBackground || g.pictureIntrusion || g.generatedCleanup.Valid();
    return CoverMeasuredSubtitleBacking(g);
}

// Fresh glyph identity is separate from current-frame capture and cleanup.
// Blank source-card margins do not change the accepted glyph identity.
inline bool SameFreshSubtitleGlyphs(const SubtitleBoxResult& old,
    const SubtitleBoxResult& current,int tolerance=2)
{
    if(!old.detected || !current.detected || old.held || current.held ||
        old.lineCount<=0 || old.lineCount!=current.lineCount ||
        old.signature!=current.signature || old.anchorSignature!=current.anchorSignature)
        return false;
    const auto hasBits=[](const std::array<uint64_t,16>& signature) {
        return std::any_of(signature.begin(),signature.end(),
            [](uint64_t word) { return word!=0; });
    };
    if(!hasBits(old.signature) || !hasBits(old.anchorSignature))return false;
    for(int i=0;i<old.lineCount && i<3;++i)
        if(!SubtitleBoxLookahead::SameLine(old.lineBounds[i],current.lineBounds[i],tolerance) ||
            !SubtitleBoxLookahead::SimilarSignature(old.lineSignatures[i],current.lineSignatures[i]))
            return false;
    return old.lineCount<=3;
}

// Final display anchoring is separate from current-frame capture and cleanup.
// Matching native glyphs may retain an output box across a small subtitle-edge
// wobble even when the worker gives that same visible text a new numeric cue.
class SubtitleLayoutAnchor
{
public:
    void Reset() { m_valid=false; m_geometry={}; m_reference={}; m_text={}; }
    SubtitleCutPasteGeometry Consume(SubtitleCutPasteGeometry g,
        const SubtitleBoxResult& text,const SubtitleBoxPreview& preview,
        SubtitleBoxPadding padding,int offset,bool floatBackground=false)
    {
        if(!g.valid || !text.detected || !preview.available || preview.current.discontinuity) {
            const auto& a=m_reference.identity;const auto& b=preview.current.identity;
            const bool retainMetadata=m_valid && !preview.current.discontinuity &&
                SubtitleBoxLookahead::HasSharedNativeGeometry(preview.current) &&
                (m_reference.sharedPicture.Matches(preview.current.sharedPicture) ||
                    SubtitleBoxLookahead::SameContext(m_reference,preview.current)) &&
                m_policy==preview.policyGeneration && m_continuity==preview.continuityGeneration &&
                a.transportGeneration==b.transportGeneration && a.sourceFormatGeneration==b.sourceFormatGeneration &&
                a.analysisDomainKey==b.analysisDomainKey && a.viewportGeneration==b.viewportGeneration &&
                a.rendererGeneration==b.rendererGeneration && m_padding==padding && m_offset==offset && m_float==floatBackground;
            if(!retainMetadata)Reset();
            return g;
        }
        const auto& a=m_reference.identity;const auto& b=preview.current.identity;
        const auto& priorLimits=m_geometry.placementLimits;
        const auto& limits=g.placementLimits;
        const int edgeTolerance=(std::max)(4,preview.current.height/180);
        const bool nearLimits=priorLimits.Valid() && limits.Valid() &&
            std::abs(priorLimits.left-limits.left)<=edgeTolerance &&
            std::abs(priorLimits.right-limits.right)<=edgeTolerance &&
            std::abs(priorLimits.top-limits.top)<=edgeTolerance &&
            std::abs(priorLimits.bottom-limits.bottom)<=edgeTolerance;
        const bool sameIdentity=m_valid && !text.revised &&
            m_policy==preview.policyGeneration && m_continuity==preview.continuityGeneration &&
            a.transportGeneration==b.transportGeneration &&
            a.sourceFormatGeneration==b.sourceFormatGeneration &&
            a.analysisDomainKey==b.analysisDomainKey &&
            a.viewportGeneration==b.viewportGeneration && a.rendererGeneration==b.rendererGeneration &&
            m_reference.width==preview.current.width && m_reference.height==preview.current.height &&
            m_geometry.fromTopBar==g.fromTopBar && nearLimits &&
            std::abs(m_geometry.displayPictureLeft-g.displayPictureLeft)<=edgeTolerance &&
            std::abs(m_geometry.displayPictureTop-g.displayPictureTop)<=edgeTolerance &&
            std::abs(m_geometry.displayPictureRight-g.displayPictureRight)<=edgeTolerance &&
            std::abs(m_geometry.displayPictureBottom-g.displayPictureBottom)<=edgeTolerance &&
            m_geometry.glyphScale==g.glyphScale && m_padding==padding && m_offset==offset &&
            m_geometry.roundedCorners==g.roundedCorners && m_float==floatBackground;
        const bool visualMatch=SameFreshSubtitleGlyphs(m_text,text);
        const bool same=sameIdentity && (m_cue==text.cue || visualMatch);
        bool retainGlyphTransform=false;
        if(same) {
            const auto& box=m_geometry.destination;
            // A reused output box must still fit the current AR-selected visible
            // picture. This never reuses old source card, mask or cleanup pixels.
            if(box.left>=limits.left && box.right<=limits.right &&
                box.top>=limits.top && box.bottom<=limits.bottom) {
                retainGlyphTransform=true;
                g.destination=box;
                g.glyphTranslateX=m_geometry.glyphTranslateX;
                g.glyphTranslateY=m_geometry.glyphTranslateY;
            }
        }
        // A same-cue box is the acquired drawing plan; cleanup cannot resize it.
        if(!retainGlyphTransform)g=CoverMeasuredSubtitleBacking(g);
        if(retainGlyphTransform) {
            g.destination=m_geometry.destination;
            g.roundedCorners=m_geometry.roundedCorners;g.extendToBar=m_geometry.extendToBar;
            g.glyphTranslateX=m_geometry.glyphTranslateX;
            g.glyphTranslateY=m_geometry.glyphTranslateY;
        }
        m_geometry=g;m_reference=preview.current;m_reference.ink.reset();m_reference.text={};
        m_text=text;m_cue=text.cue;m_policy=preview.policyGeneration;m_continuity=preview.continuityGeneration;
        m_padding=padding;m_offset=offset;m_float=floatBackground;m_valid=true;
        return g;
    }
private:
    bool m_valid=false,m_float=false;
    SubtitleCutPasteGeometry m_geometry;
    SubtitleBoxObservation m_reference;
    SubtitleBoxResult m_text;
    SubtitleBoxPadding m_padding;
    int m_offset=0;
    uint64_t m_cue=0,m_policy=0,m_continuity=0;
};
// Signed edge exclusion consumed by the existing Smart HDR analysis policy.
// Positive protects the lower edge; negative protects the upper edge. Include
// both the displayed overlay and vacated backing, without moving picture geometry.
inline float SubtitleHdrProtectionPixels(const SubtitleCutPasteGeometry& g, bool composed,
    int analysisPictureTop,int analysisPictureBottom)
{
    if(!composed || !g.valid || analysisPictureBottom<=analysisPictureTop)return 0.0f;
    if(g.fromTopBar) {
        const int end=g.generatedCleanup.Valid()?(std::max)(g.destination.bottom,g.generatedCleanup.bottom):g.destination.bottom;
        return -float((std::max)(0,(std::min)(end,analysisPictureBottom)-analysisPictureTop));
    }
    const int start=g.generatedCleanup.Valid()?(std::min)(g.destination.top,g.generatedCleanup.top):g.destination.top;
    return float((std::max)(0,analysisPictureBottom-(std::max)(start,analysisPictureTop)));
}

struct SubtitleCutPasteSample
{
    int x, y;
    bool clear = false;
};

// CPU oracle for the historical unscaled copy operation (glyphScale == 1).
// Reduced glyphs instead use keyed area filtering in the shader.
// Always read the immutable CURRENT frame;
// destination wins where the source and destination rectangles overlap.
inline SubtitleCutPasteSample MapSubtitleCutPastePixel(
    const SubtitleCutPasteGeometry& geometry, int x, int y)
{
    auto contains = [x,y](const SubtitleBoxRect& r) {
        return x >= r.left && x < r.right && y >= r.top && y < r.bottom;
    };
    if (!geometry.valid) return {x,y,false};
    if (contains(geometry.destination))
        return {x - geometry.destination.left + geometry.source.left,
            y - geometry.destination.top + geometry.source.top, false};
    return {x,y,contains(geometry.source)};
}

// Geometry alone is cached. The renderer samples fresh pixels every frame.
// A one-row independently proved bar fringe cannot move an established cue.
class SubtitleCutPastePresentation
{
public:
    enum ContinuationReject : uint32_t {
        ContinuationSource=1, ContinuationCue=2, ContinuationCachedCue=4, ContinuationCache=8,
        ContinuationPlacement=16, ContinuationPicture=32, ContinuationGlyphCoverage=64,
        ContinuationPanelCoverage=128, ContinuationCleanupCoverage=256
    };
    void Reset() { m_retryContinuationCoverage=false;m_geometry={};m_reference={};m_cue=0;m_policy=m_continuity=0;m_sourcePanel={};m_stablePanel={};m_stableText={};m_stableReference={};m_stablePolicy=m_stableContinuity=0;m_stableFromTop=false;m_relativeDisplay=false;m_backingReason="reset";m_lastRejectReason="none";m_lastRejectFlags=0;m_backingHeld=0;m_guardedCue=false; }
    void SetBackgroundGuard(SubtitleBackgroundGuardPolicy policy) {
        if(!(m_backgroundGuard==policy)) {Reset();m_backgroundGuard=policy;}
    }
    const char* BackingDecisionReason() const { return m_backingReason; }
    const char* LastRejectReason() const { return m_lastRejectReason; }
    uint32_t LastRejectFlags() const { return m_lastRejectFlags; }
    uint64_t HeldBackingMeasurements() const { return m_backingHeld; }
    SubtitleCutPasteGeometry Consume(const SubtitleBoxResult& text,
        const SubtitleBoxPreview& preview, SubtitleBoxPadding padding={}, int gap=0,
        const SubtitleBoxRect* displayBounds=nullptr,
        const SubtitleCueContinuation* cueContinuation=nullptr)
    {
        if(m_retryContinuationCoverage && (!cueContinuation || !cueContinuation->valid ||
            cueContinuation->localGlyphsOnly || !text.held || preview.current.discontinuity ||
            preview.current.pendingRefresh || preview.current.analysisRefresh)) Reset();
        m_lastRejectReason="none";m_lastRejectFlags=0;
        const auto reject=[&](const char* reason,uint32_t flags=0) {
            Reset();m_lastRejectReason=reason;m_lastRejectFlags=flags;
            return SubtitleCutPasteGeometry{};
        };
        if (!text.detected || !text.bounds.Valid() || !preview.available ||
            !preview.current.analyzed || !SubtitleBoxLookahead::HasSubtitleGeometry(preview.current) || text.workLimit ||
            (text.nearBarEligibilityMeasured && !text.nearBarEligible)) {
            const uint32_t flags=(!text.detected?1u:0u) | (!text.bounds.Valid()?2u:0u) |
                (!preview.available?4u:0u) | (!preview.current.analyzed?8u:0u) |
                (!SubtitleBoxLookahead::HasSubtitleGeometry(preview.current)?16u:0u) |
                (text.workLimit?32u:0u) | ((text.nearBarEligibilityMeasured && !text.nearBarEligible)?64u:0u);
            return reject("input-precondition",flags);
        }
        const auto& current=preview.current;
        // A held cue can nominate coordinates; it cannot bypass this frame's
        // support proof when the AR owner is supplying retained geometry.
        if(SubtitleBoxLookahead::HasPendingSharedBarGlyphSupport(current)) {
            // The non-renewing current fingerprint owns bar glyphs only.
            // Build coordinates without reading any cached picture cleanup.
            const SubtitleBoxRect empty;
            const auto& display=displayBounds && displayBounds->Valid()?*displayBounds:text.bounds;
            auto next=ComputeSubtitleCutPaste(display,current.width,current.height,
                current.pictureTop,current.pictureBottom,padding,gap,&empty,current.nearBarDistance,&empty,
                text.nearBarEligibilityMeasured && text.nearBarEligible);
            next.content=SubtitleGlyphCaptureBounds(text,current.width,current.height);
            next.glyphLines=SubtitleGlyphCaptureLines(text,current.width,current.height);
            next.layoutContent=next.content;next.pictureCapture=next.content;
            next.generatedCleanup={};next.generatedCleanupExclusion={};next.generatedCleanupRowCount=0;
            next.sourceSupportRequired=next.pendingGlyphsOnly=true;
            if(!next.content.Valid() || next.source.left>next.content.left || next.source.top>next.content.top ||
                next.source.right<next.content.right || next.source.bottom<next.content.bottom)next.valid=false;
            m_backingReason="pending-current-bar-glyphs-only";
            if(!next.valid)m_lastRejectReason="pending-bar-geometry-invalid";
            return next;
        }
        if(current.sharedNativeGeometry && !SubtitleBoxLookahead::HasCurrentSharedGlyphSupport(current) &&
            !(cueContinuation && text.held && current.sharedPicture.AvailableFor(
                current.identity,current.width,current.height) && cueContinuation->Matches(
                    current.identity,preview.policyGeneration,preview.continuityGeneration,text,current.sharedPicture.bounds)))
            return reject("current-shared-glyph-support");
        if(cueContinuation && cueContinuation->valid && cueContinuation->localGlyphsOnly &&
            current.sharedPicture.required && current.pictureAuthorityUnavailableForMeasurement &&
            !current.sharedPicture.AvailableFor(current.identity,current.width,current.height)) {
            const auto& display=displayBounds && displayBounds->Valid()?*displayBounds:text.bounds;
            const bool localMatch=current.sharedPicture.required &&
                current.pictureAuthorityUnavailableForMeasurement &&
                !current.sharedPicture.AvailableFor(current.identity,current.width,current.height) &&
                !current.discontinuity && !current.pendingRefresh && !current.analysisRefresh &&
                SameLocalSubtitlePresentationContext(m_reference,current) &&
                cueContinuation->MatchesLocal(current.identity,preview.policyGeneration,
                    preview.continuityGeneration,current.width,current.height,text,m_reference.identity) &&
                cueContinuation->MatchesLocal(current.identity,preview.policyGeneration,
                    preview.continuityGeneration,current.width,current.height,m_cachedText,m_reference.identity) &&
                cueContinuation->MatchesCachedGlyphPicture(m_geometry.pictureTop,m_geometry.pictureBottom) &&
                cueContinuation->MatchesCue(m_cachedText) && cueContinuation->MatchesCue(text) &&
                m_geometry.valid && m_cue==text.cue && m_policy==preview.policyGeneration &&
                m_continuity==preview.continuityGeneration && m_padding==padding && m_gap==gap &&
                m_relativeDisplay==(displayBounds!=nullptr) &&
                SubtitleCueContinuation::SameRect(display,m_cachedDisplay) &&
                SubtitleCueContinuation::Contains(cueContinuation->sampledBounds,m_geometry.content) &&
                SubtitleCueContinuation::Contains(cueContinuation->sampledBounds,m_geometry.source) &&
                LocalContentAndGlyphsStayInProvenBar(m_geometry,*cueContinuation) &&
                CoordinateOnlyGeometry(m_geometry) && !m_sourcePanel.Valid() && !m_stablePanel.Valid();
            if(!localMatch) return reject("local-continuation-mismatch");
            auto held=m_geometry;
            // A current glyph lease carries placement coordinates only. The
            // output cannot reuse source capture, old backing or cleanup masks.
            held.pictureCapture={};held.generatedCleanup={};held.generatedCleanupRows={};
            held.generatedCleanupRowCount=0;held.generatedCleanupExclusion={};
            held.cleanupLimit={};held.layoutCoverage={};held.pictureIntrusion=false;
            m_backingReason="current-local-glyph-coordinate-hold";
            m_reference=current;m_reference.ink.reset();m_reference.text={};
            return held;
        }
        if(text.confirmationPending) {
            // Temporary CURRENT glyphs must not borrow the remembered source
            // card, capture rectangle or cleanup. Only placement is retained.
            if(current.discontinuity || current.pendingRefresh || current.analysisRefresh ||
                !current.text.detected || current.text.held || current.text.workLimit) {
                m_lastRejectReason="pending-current-unavailable";return {};
            }
            auto currentText=current.text;currentText.cue=text.cue;
            currentText.confirmationPending=false;
            SubtitleCutPastePresentation fresh;
            fresh.SetBackgroundGuard(m_backgroundGuard);
            auto next=fresh.Consume(currentText,preview,padding,gap,nullptr,nullptr);
            const bool sameSlot=m_geometry.valid && next.valid && m_cue==text.cue &&
                m_policy==preview.policyGeneration && m_continuity==preview.continuityGeneration &&
                m_padding==padding && m_gap==gap &&
                SubtitleBoxLookahead::SameContext(m_reference,current) &&
                m_geometry.pictureTop==current.pictureTop && m_geometry.pictureBottom==current.pictureBottom;
            if(sameSlot) {
                next.destination=m_geometry.destination;
                next.layoutContent=m_geometry.layoutContent;
                next.layoutCoverage=m_geometry.layoutCoverage;
                next.pictureIntrusion|=m_geometry.pictureIntrusion;
            }
            m_backingReason="current-owned-contraction-only";
            if(!next.valid) {
                m_lastRejectReason=std::strcmp(fresh.LastRejectReason(),"none")!=0 ?
                    fresh.LastRejectReason() : "pending-geometry-invalid";
                m_lastRejectFlags=fresh.LastRejectFlags();
            }
            return next;
        }
        const bool glyphLocal=current.glyphLocalTop || current.glyphLocalBottom;
        const int physicalTolerance=(std::max)(
            SubtitleBoxDetector::SamplingStep(current.width,current.height),
            current.height/180);
        const bool compatiblePhysical=m_stableReference.width==current.width &&
            m_stableReference.height==current.height &&
            (m_stableReference.pictureTop>0)==(current.pictureTop>0) &&
            (m_stableReference.pictureBottom<m_stableReference.height)==
                (current.pictureBottom<current.height) &&
            std::abs(m_stableReference.pictureTop-current.pictureTop)<=physicalTolerance &&
            std::abs(m_stableReference.pictureBottom-current.pictureBottom)<=physicalTolerance;
        // A different current glyph or independently proved physical picture
        // breaks the remembered card chain. Local proof can temporarily lack
        // that physical edge, so compare planes only on nonlocal measurements.
        if(m_stablePanel.Valid() && (current.discontinuity ||
            m_stablePolicy!=preview.policyGeneration ||
            m_stableContinuity!=preview.continuityGeneration ||
            !SameFreshSubtitleGlyphs(m_stableText,current.text) ||
            (!glyphLocal && !compatiblePhysical))) {
            m_stablePanel={};m_stableText={};m_stableReference={};
            m_stablePolicy=m_stableContinuity=0;m_stableFromTop=false;
        }
        const auto containsLocal=[&](const SubtitleBoxRect& r) {
            const auto& v=current.glyphLocalVerifiedBounds;
            return v.Valid() && r.Valid() && r.left>=v.left && r.top>=v.top &&
                r.right<=v.right && r.bottom<=v.bottom;
        };
        if(glyphLocal && (!current.text.detected ||
            !containsLocal(SubtitleGlyphCaptureBounds(text,current.width,current.height)))) {
            return reject("capture-outside-current-local-proof");
        }
        if(cueContinuation && cueContinuation->valid) {
            const auto& proof=*cueContinuation;
            uint32_t flags=0;
            if(!proof.Matches(current.identity,preview.policyGeneration,preview.continuityGeneration,
                    current.sharedPicture.bounds) ||
                !current.sharedPicture.AvailableFor(current.identity,current.width,current.height))
                flags|=ContinuationSource;
            if(!proof.MatchesCue(text)) flags|=ContinuationCue;
            if(!proof.MatchesCue(m_cachedText)) flags|=ContinuationCachedCue;
            if(!m_geometry.valid || m_cue!=text.cue || m_policy!=preview.policyGeneration ||
                m_continuity!=preview.continuityGeneration) flags|=ContinuationCache;
            if(!(m_padding==padding) || m_gap!=gap || m_relativeDisplay!=(displayBounds!=nullptr) ||
                !SubtitleCueContinuation::SameRect(displayBounds?*displayBounds:text.bounds,m_cachedDisplay))
                flags|=ContinuationPlacement;
            const bool samePicture=proof.MatchesCachedGlyphPicture(m_geometry.pictureTop,m_geometry.pictureBottom);
            if(!samePicture && !LocalCueSideSamplingJitter(m_geometry,proof,current,m_sourcePanel,m_stablePanel))
                flags|=ContinuationPicture;
            if(!SubtitleCueContinuation::Contains(proof.sampledBounds,m_geometry.content))
                flags|=ContinuationGlyphCoverage;
            if(!SubtitleCueContinuation::Contains(proof.backingVerifiedBounds,m_sourcePanel))
                flags|=ContinuationPanelCoverage;
            if(!SubtitleCueContinuation::Contains(proof.backingVerifiedBounds,m_geometry.generatedCleanup))
                flags|=ContinuationCleanupCoverage;
            if(!flags) {
                m_retryContinuationCoverage=false;
                m_backingReason=samePicture?"current-cue-missing-edge":"current-cue-edge-sampling-jitter";
                return m_geometry;
            }
            const uint32_t coverage=ContinuationGlyphCoverage|ContinuationPanelCoverage|ContinuationCleanupCoverage;
            // Leave an unchanged placement available to the next exact certificate.
            // This source still falls back; an ordinary measurement starts fresh.
            if(flags & ~coverage) Reset();
            else m_retryContinuationCoverage=true;
            m_backingReason="current-cue-geometry-rejected";
            m_lastRejectReason="continuation-geometry-rejected";
            m_lastRejectFlags=flags;
            return {};
        }
        bool sameDisplayCue=!glyphLocal && !m_reference.glyphLocalTop && !m_reference.glyphLocalBottom && m_relativeDisplay==(displayBounds!=nullptr) && m_geometry.valid && !current.discontinuity && m_cue==text.cue &&
            m_policy==preview.policyGeneration && m_continuity==preview.continuityGeneration &&
            m_padding==padding && m_gap==gap && SubtitleBoxLookahead::SameContext(m_reference,current);
        auto panel=glyphLocal?current.glyphLocalVerifiedBounds:text.sourcePanel;
        // A fresh complete-card proof can correct cleanup without changing the
        // glyphs. Use only this frame's proof, never a held/future-frame one.
        const auto& proof=current.text.provenSourcePanel;
        bool freshProof=!glyphLocal && !text.held && current.text.detected && proof.Valid();
        for(int i=0;i<text.lineCount && freshProof;++i) {
            const auto& row=text.lineBounds[i];
            const int top=(std::max)(row.top,current.pictureTop);
            const int bottom=(std::min)(row.bottom,current.pictureBottom);
            if(top<bottom && (row.left<proof.left || row.right>proof.right ||
                top<proof.top || bottom>proof.bottom))freshProof=false;
        }
        const auto& prior=sameDisplayCue?m_sourcePanel:panel;
        if(freshProof && prior.Valid())
            freshProof=(std::min)(prior.right,proof.right)>(std::max)(prior.left,proof.left) &&
                (std::min)(prior.bottom,proof.bottom)>(std::max)(prior.top,proof.top);
        // On an unchanged cue, a complete proof may add only its own area.
        // Do not let unrelated growth in the local estimate ride along.
        // A local proof cannot borrow an old card to erase source pixels.
        // Retain the old footprint only as a cap on a future fresh measurement.
        const auto& sx=m_stableReference.identity;
        const auto& cx=current.identity;
        const bool stableGlyphs=!glyphLocal && !sameDisplayCue && !current.discontinuity &&
            !text.revised && !freshProof && m_stablePanel.Valid() &&
            m_stablePolicy==preview.policyGeneration &&
            m_stableContinuity==preview.continuityGeneration &&
            sx.transportGeneration==cx.transportGeneration &&
            sx.sourceFormatGeneration==cx.sourceFormatGeneration &&
            sx.analysisDomainKey==cx.analysisDomainKey &&
            sx.viewportGeneration==cx.viewportGeneration &&
            sx.rendererGeneration==cx.rendererGeneration &&
            m_stableReference.width==current.width &&
            m_stableReference.height==current.height &&
            SameFreshSubtitleGlyphs(m_stableText,current.text) &&
            SameFreshSubtitleGlyphs(current.text,text);
        bool cappedRecoveredPanel=false;
        if(stableGlyphs && panel.Valid()) {
            auto cap=m_stablePanel;
            // A prior card that ended exactly at its independently proved
            // physical plane may follow a small, newly proved edge drift.
            // The intersection with this frame's panel below still owns every
            // cleanup pixel; no old card area is restored by itself.
            const int edgeTolerance=(std::max)(
                SubtitleBoxDetector::SamplingStep(current.width,current.height),
                current.height/180);
            const auto& oldBar=m_stableReference.barEvidence;
            const auto& nowBar=current.barEvidence;
            if(!m_stableFromTop && oldBar.available && nowBar.available &&
                !oldBar.captionBackedBottom && !nowBar.captionBackedBottom &&
                oldBar.bottom==m_stableReference.pictureBottom &&
                nowBar.bottom==current.pictureBottom && current.pictureBottom<current.height &&
                cap.bottom==m_stableReference.pictureBottom &&
                std::abs(current.pictureBottom-m_stableReference.pictureBottom)<=edgeTolerance)
                cap.bottom=current.pictureBottom;
            if(m_stableFromTop && oldBar.available && nowBar.available &&
                !oldBar.captionBackedTop && !nowBar.captionBackedTop &&
                oldBar.top==m_stableReference.pictureTop &&
                nowBar.top==current.pictureTop && current.pictureTop>0 &&
                cap.top==m_stableReference.pictureTop &&
                std::abs(current.pictureTop-m_stableReference.pictureTop)<=edgeTolerance)
                cap.top=current.pictureTop;
            const SubtitleBoxRect clipped{
                (std::max)(panel.left,cap.left),
                (std::max)(panel.top,cap.top),
                (std::min)(panel.right,cap.right),
                (std::min)(panel.bottom,cap.bottom)};
            bool containsInk=clipped.Valid();
            for(int i=0;i<text.lineCount && containsInk;++i) {
                const auto& row=text.lineBounds[i];
                const int top=(std::max)(row.top,current.pictureTop);
                const int bottom=(std::min)(row.bottom,current.pictureBottom);
                if(top<bottom && (row.left<clipped.left || row.right>clipped.right ||
                    top<clipped.top || bottom>clipped.bottom))containsInk=false;
            }
            if(!containsInk) return reject("current-panel-misses-accepted-ink");
            panel=clipped;cappedRecoveredPanel=true;
        }
        if(freshProof && sameDisplayCue && !text.revised)panel=m_sourcePanel;
        if(freshProof)panel=panel.Valid()?SubtitleBoxRect{
            (std::min)(panel.left,proof.left),(std::min)(panel.top,proof.top),
            (std::max)(panel.right,proof.right),(std::max)(panel.bottom,proof.bottom)}:proof;
        m_backingReason=freshProof?"complete-card-proof":cappedRecoveredPanel?"retained-current-card-intersection":"acquired";
        if(sameDisplayCue) {
            // An unchanged opaque caption owns the same original footprint.
            // Dark scenery can merge with its blank margins, so a fresh larger
            // black run is not evidence that the caption itself grew. Keep the
            // accepted removal footprint; current glyph masks/card interiors
            // remain independent and fresh below. A tracker-confirmed glyph
            // correction can enlarge coverage, but never shrink the old card.
            m_backingReason=freshProof?"complete-card-proof":
                text.revised?"confirmed-glyph-expansion":"retained-cue-footprint";
            if((text.revised || freshProof) && panel.Valid()) {
                if(m_sourcePanel.Valid()) panel={
                    (std::min)(panel.left,m_sourcePanel.left),(std::min)(panel.top,m_sourcePanel.top),
                    (std::max)(panel.right,m_sourcePanel.right),(std::max)(panel.bottom,m_sourcePanel.bottom)};
            } else {
                if(panel.left!=m_sourcePanel.left || panel.top!=m_sourcePanel.top ||
                    panel.right!=m_sourcePanel.right || panel.bottom!=m_sourcePanel.bottom)++m_backingHeld;
                panel=m_sourcePanel;
            }
        } else m_backingHeld=0;
        const bool guarded=!glyphLocal && GuardSubtitleBackgroundPanel(panel,text,
            current.width,current.height,current.pictureTop,current.pictureBottom,
            current.nearBarDistance,m_backgroundGuard,sameDisplayCue && m_guardedCue);
        m_guardedCue=guarded;
        if(guarded) {
            // A rejected remembered envelope must not grow the fallback again.
            sameDisplayCue=false;
            m_backingReason="background-sanity-padding-fallback";
        }
        const auto& display=displayBounds && displayBounds->Valid()?*displayBounds:text.bounds;
        const auto padded=ExpandSubtitleBox(display,current.width,current.height,padding);
        const auto content=SubtitleGlyphCaptureBounds(text,current.width,current.height);
        const auto glyphLines=SubtitleGlyphCaptureLines(text,current.width,current.height);
        const auto& capture=glyphLocal?current.glyphLocalVerifiedBounds:
            (text.capturePanelMeasured?text.capturePanel:text.sourcePanel);
        SubtitleBoxRect captureInPicture{(std::max)(0,capture.left),
            (std::max)(text.capturePanelMeasured?0:current.pictureTop,capture.top),
            (std::min)(current.width,capture.right),
            (std::min)(text.capturePanelMeasured?current.height:current.pictureBottom,capture.bottom)};
        if(!captureInPicture.Valid())captureInPicture={};
        if((cappedRecoveredPanel || guarded) && captureInPicture.Valid()) {
            auto captureLimit=panel;
            // Preserve all current glyph fringe, including native proof across
            // a slightly different physical boundary. Still intersect the
            // measured capture below; padding never creates capture authority.
            if(guarded && content.Valid())captureLimit={
                (std::min)(captureLimit.left,content.left),(std::min)(captureLimit.top,content.top),
                (std::max)(captureLimit.right,content.right),(std::max)(captureLimit.bottom,content.bottom)};
            captureInPicture={
                (std::max)(captureInPicture.left,captureLimit.left),
                (std::max)(captureInPicture.top,captureLimit.top),
                (std::min)(captureInPicture.right,captureLimit.right),
                (std::min)(captureInPicture.bottom,captureLimit.bottom)};
            if(!captureInPicture.Valid())captureInPicture={};
        }
        const bool sameCapture=(!captureInPicture.Valid() && !m_geometry.pictureCapture.Valid()) ||
            SubtitleBoxLookahead::SameLine(captureInPicture,m_geometry.pictureCapture,0);
        bool sameLines=true;
        for(size_t i=0;i<glyphLines.size();++i) {
            const auto& a=glyphLines[i];const auto& b=m_geometry.glyphLines[i];
            sameLines &= a.left==b.left && a.top==b.top && a.right==b.right && a.bottom==b.bottom;
        }
        const auto& old=m_geometry.source;
        const auto& oldContent=m_geometry.content;
        const bool same=!glyphLocal && !m_reference.glyphLocalTop && !m_reference.glyphLocalBottom && sameCapture && sameLines && m_relativeDisplay==(displayBounds!=nullptr) && m_geometry.valid && !current.discontinuity && m_cue==text.cue &&
            m_policy==preview.policyGeneration && m_continuity==preview.continuityGeneration &&
            m_padding==padding && m_gap==gap &&
            m_sourcePanel.left==panel.left && m_sourcePanel.top==panel.top &&
            m_sourcePanel.right==panel.right && m_sourcePanel.bottom==panel.bottom &&
            SubtitleBoxLookahead::SameContext(m_reference,current) &&
            oldContent.left==content.left && oldContent.top==content.top &&
            oldContent.right==content.right && oldContent.bottom==content.bottom &&
            old.left==padded.left && old.top==padded.top &&
            old.right==padded.right && old.bottom==padded.bottom;
        if (same && m_geometry.destination.top>=current.pictureTop &&
            m_geometry.destination.bottom<=current.pictureBottom) return m_geometry;
        auto next=ComputeSubtitleCutPaste(display,current.width,current.height,
            current.pictureTop,current.pictureBottom,padding,gap,&panel,current.nearBarDistance,
            &captureInPicture,
            text.nearBarEligibilityMeasured && text.nearBarEligible);
        if(!next.valid)m_lastRejectReason="computed-native-layout-invalid";
        if(cappedRecoveredPanel && next.valid && next.fromTopBar!=m_stableFromTop) {
            return reject("recovered-caption-side-changed");
        }
        if(next.valid) {
            // The frozen display envelope controls appearance, never clipping.
            // Accepted current glyphs must fit even when their corrected bounds
            // exceed the acquired padding. Keep that envelope for the cue, while
            // fresh measured interiors alone still control glyph extraction.
            auto envelope=next.source;
            if(content.Valid()) envelope={
                (std::min)(envelope.left,content.left),(std::min)(envelope.top,content.top),
                (std::max)(envelope.right,content.right),(std::max)(envelope.bottom,content.bottom)};
            if(sameDisplayCue) envelope={
                (std::min)(envelope.left,m_geometry.source.left),(std::min)(envelope.top,m_geometry.source.top),
                (std::max)(envelope.right,m_geometry.source.right),(std::max)(envelope.bottom,m_geometry.source.bottom)};
            next.destination.left-=next.source.left-envelope.left;
            next.destination.right+=envelope.right-next.source.right;
            const int extraHeight=(next.source.top-envelope.top)+(envelope.bottom-next.source.bottom);
            if(next.fromTopBar)next.destination.bottom+=extraHeight;
            else next.destination.top-=extraHeight;
            next.source=envelope;
            if(next.destination.top<current.pictureTop || next.destination.bottom>current.pictureBottom) {
                next.valid=false;m_lastRejectReason="display-envelope-outside-analysis-picture";
            }
        }
        // Freeze a display-only glyph envelope for the cue; current masks remain
        // authoritative for extraction. A cue that touched picture never floats
        // later merely because a weaker measurement temporarily lost its card.
        if(next.valid) {
            auto ink=next.layoutContent;
            if(content.Valid())ink={(std::min)(ink.left,content.left),(std::min)(ink.top,content.top),
                (std::max)(ink.right,content.right),(std::max)(ink.bottom,content.bottom)};
            if(sameDisplayCue && m_geometry.layoutContent.Valid())ink={
                (std::min)(ink.left,m_geometry.layoutContent.left),(std::min)(ink.top,m_geometry.layoutContent.top),
                (std::max)(ink.right,m_geometry.layoutContent.right),(std::max)(ink.bottom,m_geometry.layoutContent.bottom)};
            next.layoutContent=ink;
            if(sameDisplayCue && m_geometry.layoutCoverage.Valid()) {
                const auto old=m_geometry.layoutCoverage;
                next.layoutCoverage=next.layoutCoverage.Valid()?SubtitleBoxRect{
                    (std::min)(old.left,next.layoutCoverage.left),(std::min)(old.top,next.layoutCoverage.top),
                    (std::max)(old.right,next.layoutCoverage.right),(std::max)(old.bottom,next.layoutCoverage.bottom)}:old;
            }
            bool currentInkIntrusion=false;
            for(int line=0;line<text.lineCount && line<3;++line) {
                const auto inkLine=text.lineBounds[line];
                currentInkIntrusion |= inkLine.Valid() && inkLine.top<current.pictureBottom && inkLine.bottom>current.pictureTop;
            }
            next.pictureIntrusion=next.pictureIntrusion || currentInkIntrusion || (sameDisplayCue && m_geometry.pictureIntrusion);
        }
        if(glyphLocal && next.valid) {
            // Local glyph support owns only this freshly sampled rectangle.
            // Never erase the gap to a retained edge or an older cue's card.
            next.sourceSupportRequired=SubtitleBoxLookahead::HasSharedNativeGeometry(current);
            next.cleanupLimit=current.glyphLocalVerifiedBounds;
            if(next.sourceSupportRequired) {
                // The current proof covers the local union, including bar-side
                // glyphs. Never extend cleanup to an assumed retained bar.
                next.generatedCleanup=current.glyphLocalVerifiedBounds;
                next.generatedCleanup.top=(std::max)(next.generatedCleanup.top,current.pictureTop);
                next.generatedCleanup.bottom=(std::min)(next.generatedCleanup.bottom,current.pictureBottom);
                if(!next.generatedCleanup.Valid())next.generatedCleanup={};
                next.generatedCleanupExclusion=next.generatedCleanup;
                next.generatedCleanupRowCount=0;
                next.pictureCapture=current.glyphLocalVerifiedBounds;
                const auto& complete=current.text.provenSourcePanel;
                if(complete.Valid()) {
                    // This exact source's complete finite-card proof owns the
                    // cleanup fringe; it never enlarges glyph capture.
                    next.cleanupLimit={(std::min)(next.cleanupLimit.left,complete.left),
                        (std::min)(next.cleanupLimit.top,complete.top),
                        (std::max)(next.cleanupLimit.right,complete.right),
                        (std::max)(next.cleanupLimit.bottom,complete.bottom)};
                    next.generatedCleanup={(std::max)(0,complete.left),(std::max)(current.pictureTop,complete.top),
                        (std::min)(current.width,complete.right),(std::min)(current.pictureBottom,complete.bottom)};
                    if(!next.generatedCleanup.Valid())next.generatedCleanup={};
                    next.generatedCleanupExclusion=next.generatedCleanup;
                }
            }
            LimitSubtitleCleanupToLocalProof(next);
            m_backingReason="current-local-glyph-support";
        }
        next.sourceSupportRequired=SubtitleBoxLookahead::HasSharedNativeGeometry(current);
        if(next.valid && next.sourceSupportRequired && current.sharedNativePhysicalSupport) {
            // Current physical bars prove the bar-side part of a line; measured
            // capture panels retain ownership of its picture-side part.
            auto support=next.pictureCapture;
            for(const auto& line:glyphLines)if(line.Valid() &&
                (line.top<current.barEvidence.top || line.bottom>current.barEvidence.bottom)) {
                if(!support.Valid())support=line;
                else support={(std::min)(support.left,line.left),(std::min)(support.top,line.top),
                    (std::max)(support.right,line.right),(std::max)(support.bottom,line.bottom)};
            }
            next.pictureCapture=support;
        }
        next.backgroundGuarded=guarded;
        m_cachedText=text;m_cachedDisplay=display;
        m_geometry=next;
        m_geometry.content=content;m_geometry.glyphLines=glyphLines;
        m_reference=current;m_reference.ink.reset();m_reference.text={};
        m_cue=text.cue;m_policy=preview.policyGeneration;m_continuity=preview.continuityGeneration;
        m_padding=padding;m_gap=gap;m_sourcePanel=panel;m_relativeDisplay=displayBounds!=nullptr;
        if(!glyphLocal && next.valid && panel.Valid() && current.text.detected) {
            m_stablePanel=panel;m_stableText=current.text;m_stableFromTop=next.fromTopBar;
            m_stableReference=current;m_stableReference.ink.reset();m_stableReference.text={};
            m_stablePolicy=preview.policyGeneration;
            m_stableContinuity=preview.continuityGeneration;
        }
        return m_geometry;
    }
private:
    static bool SameLocalSubtitlePresentationContext(const SubtitleBoxObservation& a,
        const SubtitleBoxObservation& b) {
        const auto& x=a.identity;const auto& y=b.identity;
        return x.transportGeneration==y.transportGeneration &&
            x.sourceFormatGeneration==y.sourceFormatGeneration &&
            x.analysisDomainKey==y.analysisDomainKey && x.viewportGeneration==y.viewportGeneration &&
            x.rendererGeneration==y.rendererGeneration && a.width==b.width && a.height==b.height &&
            a.scriptHint==b.scriptHint && a.optimizationMode==b.optimizationMode &&
            a.nearBarDistance==b.nearBarDistance;
    }
    static bool CoordinateOnlyGeometry(const SubtitleCutPasteGeometry& g) {
        return g.valid && g.source.Valid() && g.destination.Valid() &&
            !g.pictureCapture.Valid() && !g.generatedCleanup.Valid() &&
            !g.generatedCleanupRowCount && !g.generatedCleanupExclusion.Valid() &&
            !g.cleanupLimit.Valid() && !g.layoutCoverage.Valid();
    }
    static bool LocalCueSideSamplingJitter(const SubtitleCutPasteGeometry& g,
        const SubtitleCueContinuation& proof,const SubtitleBoxObservation& current,
        const SubtitleBoxRect& sourcePanel,const SubtitleBoxRect& stablePanel) {
        if(!proof.localGlyphsOnly || proof.backingVerifiedBounds.Valid() ||
            sourcePanel.Valid() || stablePanel.Valid() || !CoordinateOnlyGeometry(g) ||
            !SubtitleCueContinuation::Contains(proof.sampledBounds,g.source) ||
            !LocalContentAndGlyphsStayInProvenBar(g,proof)) return false;
        const int tolerance=SubtitleBoxDetector::SamplingStep(
            proof.physicalBase.rasterWidth,proof.physicalBase.rasterHeight);
        // The cached geometry can predate small changes on BOTH sampled
        // planes. Keep the existing opposite-plane freedom while reconciling
        // only one sampling step on the independently current cue side.
        // This retains coordinates, never picture/capture/cleanup authority.
        if(g.fromTopBar)
            return current.pictureTop==proof.pictureTop &&
                proof.MatchesCachedGlyphPicture(proof.pictureTop,g.pictureBottom) &&
                std::abs(g.pictureTop-proof.pictureTop)<=tolerance;
        return current.pictureBottom==proof.pictureBottom &&
            proof.MatchesCachedGlyphPicture(g.pictureTop,proof.pictureBottom) &&
            std::abs(g.pictureBottom-proof.pictureBottom)<=tolerance;
    }
    static bool LocalContentAndGlyphsStayInProvenBar(const SubtitleCutPasteGeometry& g,
        const SubtitleCueContinuation& proof) {
        const auto& base=proof.physicalBase;
        bool top=true,bottom=true;
        for(int i=0;i<proof.accepted.lineCount;++i) {
            const auto& line=proof.accepted.lineBounds[i];
            top &= line.bottom<=(std::min)(base.top,proof.pictureTop);
            bottom &= line.top>=(std::max)(base.bottom,proof.pictureBottom);
        }
        if(top==bottom)return false;
        if(top) {
            const int limit=(std::min)(base.top,proof.pictureTop);
            if(g.content.bottom>limit)return false;
            for(int i=0;i<proof.accepted.lineCount;++i)
                if(!g.glyphLines[i].Valid() || g.glyphLines[i].bottom>limit)return false;
            return true;
        }
        const int limit=(std::max)(base.bottom,proof.pictureBottom);
        if(g.content.top<limit)return false;
        for(int i=0;i<proof.accepted.lineCount;++i)
            if(!g.glyphLines[i].Valid() || g.glyphLines[i].top<limit)return false;
        return true;
    }
    SubtitleBackgroundGuardPolicy m_backgroundGuard{false};
    bool m_guardedCue=false;
    bool m_retryContinuationCoverage=false;
    SubtitleBoxResult m_cachedText;
    SubtitleBoxRect m_cachedDisplay;
    SubtitleCutPasteGeometry m_geometry;
    SubtitleBoxObservation m_reference;
    uint64_t m_cue=0,m_policy=0,m_continuity=0;
    SubtitleBoxRect m_sourcePanel;
    SubtitleBoxRect m_stablePanel;
    SubtitleBoxResult m_stableText;
    SubtitleBoxObservation m_stableReference;
    uint64_t m_stablePolicy=0,m_stableContinuity=0;
    bool m_stableFromTop=false;
    const char* m_backingReason="reset";
    const char* m_lastRejectReason="none";
    uint32_t m_lastRejectFlags=0;
    uint64_t m_backingHeld=0;
    SubtitleBoxPadding m_padding;
    int m_gap=0;
    bool m_relativeDisplay=false;
};
