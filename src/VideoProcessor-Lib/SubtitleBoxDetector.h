#pragma once
#include <array>
#include <cstdint>
#include <vector>
#include <memory>
#include <AnalysisLumaSource.h>

// Diagnostic only. Half-open source-raster bounds; no source-pixel mutation,
// OCR, glyph extraction, crop authority or subtitle presentation decisions.
struct SubtitleBoxRect
{
    int left = 0, top = 0, right = 0, bottom = 0;
    bool Valid() const { return right > left && bottom > top; }
};
struct SubtitlePanelTopEdge
{
    int y = 0, left = 0, right = 0;
    unsigned supportBasisPoints = 0;
    bool Valid() const { return right > left && supportBasisPoints >= 4500; }
};
// Ink coverage in a normalized 64x16 grid. Density preserves stroke changes
// in long lines where a one-bit cell would be set by several adjacent glyphs.
using SubtitleLineSignature = std::array<uint8_t, 64 * 16>;
// Immutable bounded analysis evidence for fixed-coordinate cue revalidation.
// Rows retain their actual source positions, including explicitly sampled bar
// boundary rows. Raw ink is captured before component grouping can fail.
struct SubtitleInkSnapshot {
    bool rawEvidenceComplete=false;
    // Detector palette for independent current-frame continuity sampling.
    // Raw evidence covers sampled search regions, not the entire raster.
    bool paletteValid=false;
    int inkFloor=0, inkU=512, inkV=512, blackLimit=0;
    int width=0,height=0,step=0;
    std::vector<int> sourceRows;
    std::vector<uint64_t> rawInk,ownedInk;
    // Independent sampled near-black evidence, available even if grouping fails.
    std::vector<uint64_t> blackBacking;
    int rawTopEnd=0,rawBottomStart=-1; // Fully sampled initial search bands, in grid rows.
    bool Black(int x,int y) const {
        if(x<0 || y<0 || x>=width || y>=height)return false;
        const size_t pixel=static_cast<size_t>(y)*width+x;
        return pixel/64<blackBacking.size() && (blackBacking[pixel/64]&(uint64_t{1}<<(pixel%64)))!=0;
    }
    bool Get(int x,int y,bool owned=false) const {
        if(x<0 || y<0 || x>=width || y>=height) return false;
        const size_t pixel=static_cast<size_t>(y)*width+x;
        const auto& bits=owned?ownedInk:rawInk;
        return pixel/64<bits.size() && (bits[pixel/64]&(uint64_t{1}<<(pixel%64)))!=0;
    }
};
struct SubtitleBoxResult
{
    SubtitleBoxRect bounds;
    // Measured original opaque card footprint inside the active picture.
    // Independent of destination styling and display padding.
    SubtitleBoxRect sourcePanel;
    // Complete finite-card proof from this frame, for cleanup only.
    // Never grants glyph ownership or inherits destination padding.
    SubtitleBoxRect provenSourcePanel;
    // Worker-verified heuristic backing candidate, not a measured edge. May
    // inform acquired display backing; never glyph or movie crop authority.
    SubtitleBoxRect cleanupEstimate;
    unsigned cleanupEstimateSamples = 0;
    const char* cleanupEstimateReason = "none";
    uint64_t cleanupEstimateSource = 0, cleanupEstimateGeneration = 0;
    std::array<uint64_t,10> cleanupEstimateContext{};
    std::array<SubtitleBoxRect, 3> linePanels{};
    // True measured opaque interior, excluding the outside cleanup fringe.
    // Live detection always marks this measured, including an empty interior
    // for cues wholly in the letterbox. Legacy geometry fixtures may omit it.
    SubtitleBoxRect capturePanel;
    std::array<SubtitleBoxRect, 3> lineCapturePanels{};
    bool capturePanelMeasured = false;
    // Fresh observation evidence for queued-frame cue matching. The anchor is
    // the actual bar-intersecting line, excluding companion lines and padding.
    SubtitleBoxRect anchor;
    std::array<uint64_t, 16> signature{}, anchorSignature{};
    std::array<SubtitleBoxRect, 3> lineBounds{};
    std::array<SubtitleLineSignature, 3> lineSignatures{};
    // Optional broad backing evidence, always subordinate to current glyphs.
    std::array<SubtitlePanelTopEdge, 3> panelTopEdges{};
    uint64_t cue = 0;
    uint32_t observations = 0;
    int lineCount = 0;
    bool detected = false;
    bool held = false;
    // Current glyph presentation only; never a strong acquisition/lease seed.
    bool confirmationPending = false;
    bool revised = false;
    bool workLimit = false;
    // Detector-owned admission; measured means callers must not substitute
    // cleanup/display padding for the original backing's proximity evidence.
    bool nearBarEligibilityMeasured = false, nearBarEligible = false;
    // True only when this source frame completed the configured search on
    // that physical bar side. A missing side is not a complete empty search.
    bool topSearchComplete = false, bottomSearchComplete = false;
    const char* diagnosticReason = "not-analyzed";
    unsigned diagnosticComponentCount = 0;
    // Picture-only acquisition needs a real glyph row when no finite opaque
    // card is visible. These metrics never grant bar or cleanup authority.
    bool diagnosticPictureGlyphProofRequired = false;
    unsigned diagnosticCoreGlyphCount = 0;
    int diagnosticCoreGlyphHeight = 0;
    unsigned diagnosticInkDensityBasisPoints = 0;
    unsigned diagnosticBaselineSupportBasisPoints = 0;
    const char* diagnosticGlyphTopology = "not-required";
    int diagnosticNearBarGap = -1;
    bool diagnosticNearBarGapInferred = false;
};
enum class SubtitleScriptHint : int
{
    GeneralMixed = 0,
    Latin = 1,
    Arabic = 2,
    Cjk = 3,
    Thai = 4
};

class SubtitleBoxDetector
{
public:
    SubtitleBoxDetector() = default;
    // Diagnostic counters are independent of detection state and survive Reset.
    // Analyze elapsed includes nested Detect elapsed; these are wall durations.
    struct Diagnostics {
        uint64_t analyzeCalls=0,detectPasses=0,rejectedInputs=0,sameFrameReuses=0;
        double analyzeElapsedMs=0,analyzePeakMs=0,detectElapsedMs=0,detectPeakMs=0;
        uint64_t overlapPasses=0,widenedPasses=0,finiteCardReuses=0;
        uint64_t topologyReuseHits=0,topologyReuseMisses=0,topologyComparedCells=0,topologyBudgetSkips=0;
        uint64_t verifiedMaskHits=0,verifiedLayoutHits=0;
        double overlapElapsedMs=0,overlapPeakMs=0,widenedElapsedMs=0,widenedPeakMs=0;
    };
    Diagnostics TakeDiagnostics() {auto out=m_diagnostics;m_diagnostics={};return out;}
    Diagnostics DiagnosticsSnapshot() const {return m_diagnostics;}
    void SetDetailedDiagnostics(bool enabled) {m_detailedDiagnostics=enabled;}
    SubtitleBoxResult Analyze(const AnalysisLumaSource& source, int pictureTop,
        int pictureBottom, uint64_t sequence, uint64_t viewportGeneration,
        bool discardedBottomOnly = false);
    SubtitleBoxResult Analyze(const AnalysisLumaSource& source, int pictureTop,
        int pictureBottom, uint64_t sequence, uint64_t viewportGeneration,
        bool discardedBottomOnly, bool acceptedPictureBounds);
    // Worker supplies this only for the accepted picture measurement.
    void SetBarCueReference(const SubtitleBoxRect& box,std::shared_ptr<const SubtitleInkSnapshot> ink) {
        m_barCueBox=box;m_barCueInk=std::move(ink);
    }
    void Reset();
    // A known fresh-frame measurement resets detector output but preserves only
    // context-bound, exactly verified component traversal. It grants no evidence.
    void ResetForFreshFrame();
    void SetTopologyReuseContext(uint64_t transport, uint64_t formatGeneration,
        uint64_t domain, uint64_t renderer, uint64_t viewport, uint64_t policy,
        uint64_t continuity, uint64_t sequence, uint64_t sourceFrame,
        uint64_t timestamp, unsigned analysisStride, bool discontinuity);
    void SetVerifiedReuseForTesting(bool enabled) {m_verifiedReuse=enabled;InvalidateTopology();}
    void SetTopologyReuseEnabledForTesting(bool enabled) {
        m_topologyEnabled=enabled; InvalidateTopology(); m_topologyContext={};
    }
    void SetScriptHint(SubtitleScriptHint hint) {
        if(hint==SubtitleScriptHint::GeneralMixed)hint=SubtitleScriptHint::Latin;
        if(m_scriptHint!=hint) {Reset();m_scriptHint=hint;}
    }
    SubtitleScriptHint ScriptHint() const {return m_scriptHint;}
    void SetNearBarDistance(int pixels) { if(m_nearBarDistance!=pixels) {Reset();m_nearBarDistance=pixels;} }
    void SetOptimizationMode(int mode) { if(m_optimizationMode!=mode){Reset();m_optimizationMode=mode;} }
    int OptimizationMode() const {return m_optimizationMode;}
    size_t SharedSampleCount() const {return m_sharedSampleCount;}
    int NearBarDistance() const {return m_nearBarDistance;}
    std::shared_ptr<const SubtitleInkSnapshot> InkSnapshot() const {return m_inkSnapshot;}
    // UHD is sampled at 960x540: one quarter per axis, one sixteenth of pixels.
    static int SamplingStep(int width, int height);
private:
    bool m_usedBarPalette=false;
    SubtitleBoxRect m_barCueBox{};
    std::shared_ptr<const SubtitleInkSnapshot> m_barCueInk;
    struct TopologyContext {
        uint64_t transport=0, format=0, domain=0, renderer=0, viewport=0;
        uint64_t policy=0, continuity=0, sequence=0, sourceFrame=0, timestamp=0;
        unsigned stride=0; bool valid=false;
    };
    struct TopologyComponent {
        int origin=0; SubtitleBoxRect bounds; size_t offset=0, count=0;
    };
    struct RowLayout;
    static constexpr size_t MaxComponents=768;
    struct TopologyPass {
        bool accepted=false,positive=false;
        uint64_t generation=0;
        std::shared_ptr<const RowLayout> layout;
        bool valid=false, discarded=false;
        int w=0,h=0,step=0,top=0,bottom=0,topEnd=0,bottomStart=0,nearBar=0;
        int pictureTop=0,pictureBottom=0; uint64_t sourceSequence=0;
        int optimization=0, script=0, sourceWidth=0, sourceHeight=0;
        size_t rowBytes=0,chromaRowBytes=0;
        AnalysisLumaFormat format=AnalysisLumaFormat::P010;
        VideoFrameEncoding encoding=VideoFrameEncoding::UNKNOWN;
        ColorSpace colorspace=ColorSpace::UNKNOWN;
        AnalysisLumaRange range=AnalysisLumaRange::Unknown;
        uint8_t alignment=0; SubtitleBoxRect discardedRect;
        std::vector<uint64_t> raw;
        std::vector<TopologyComponent> components;
        std::vector<int> pixels;
    };
    void InvalidateTopology();
    TopologyContext m_topologyContext;
    std::array<TopologyPass,2> m_topologyPasses{};
    unsigned m_topologyNextSlot=0;
    bool m_topologyEnabled=true;
    Diagnostics m_diagnostics;
    bool m_detailedDiagnostics=false;
    struct Line {
        SubtitleBoxRect box;
        int ink = 0, components = 0, topBarInk = 0, bottomBarInk = 0;
        uint16_t label = 0;
        int peakLuma = 0, peakPixel = 0;
        bool hasTextCore = true;
        bool actualBarInk = false;
    };
    struct RowLayout {
        std::vector<Line> inputs,lines;
        std::array<uint16_t,MaxComponents+1> owners{};
        int glyphHeight=0;
        bool sparse=false;
    };
    bool m_verifiedReuse=true;
    bool Detect(const AnalysisLumaSource& source, int pictureTop, int pictureBottom,
        SubtitleBoxRect& box, int& lines, std::array<uint64_t, 16>& signature, int nearBarDistance, const SubtitleBoxRect* discardedCard, bool acceptedPictureBounds);
    SubtitleBoxRect m_discardedCard;
    std::vector<uint32_t> m_discardedSamples, m_currentDiscardedSamples;
    // Immutable raw grid for this Analyze call only. Detector scratch remains separate.
    int m_optimizationMode=0;
    SubtitleScriptHint m_scriptHint=SubtitleScriptHint::Latin;
    size_t m_sharedSampleCount=0;
    std::vector<uint8_t> m_sampledRows;
    std::vector<uint16_t> m_rawLuma;
    std::vector<uint32_t> m_rawChroma;
    std::vector<uint16_t> m_luma;
    std::vector<uint32_t> m_chroma;
    std::vector<uint8_t> m_mask;
    std::vector<uint16_t> m_labels;
    std::vector<int> m_flood;
    // Reused bounded native card refinement scratch; never a full-frame raster.
    std::vector<AnalysisLumaSample> m_nativeCardSamples;
    std::vector<uint8_t> m_nativeCardState;
    std::vector<Line> m_components, m_lines;
    std::shared_ptr<SubtitleInkSnapshot> m_inkSnapshot;
    SubtitleBoxResult m_result;
    SubtitleBoxRect m_currentBarAnchor, m_currentSourcePanel, m_currentProvenSourcePanel;
    std::array<SubtitleBoxRect, 3> m_currentLinePanels{};
    SubtitleBoxRect m_currentCapturePanel;
    std::array<SubtitleBoxRect, 3> m_currentLineCapturePanels{};
    std::array<uint64_t, 16> m_signature{};
    std::array<uint64_t, 16> m_currentAnchorSignature{};
    std::array<SubtitleBoxRect, 3> m_currentLineBounds{};
    std::array<SubtitleLineSignature, 3> m_currentLineSignatures{};
    std::array<SubtitlePanelTopEdge, 3> m_currentPanelTopEdges{};
    uint64_t m_generation = 0, m_viewport = 0, m_sequence = 0, m_nextCue = 0;
    int m_width = 0, m_height = 0, m_top = 0, m_bottom = 0, m_misses = 0;
    int m_nearBarDistance=0;
    bool m_workLimit = false, m_hasSequence = false, m_discardedBottomOnly = false;
    bool m_topSearchComplete=false,m_bottomSearchComplete=false;
    bool m_nearBarEligibilityMeasured=false,m_nearBarEligible=false;
    const char* m_diagnosticReason="not-analyzed";
    unsigned m_diagnosticComponentCount=0;
    bool m_diagnosticPictureGlyphProofRequired=false;
    unsigned m_diagnosticCoreGlyphCount=0;
    int m_diagnosticCoreGlyphHeight=0;
    unsigned m_diagnosticInkDensityBasisPoints=0;
    unsigned m_diagnosticBaselineSupportBasisPoints=0;
    const char* m_diagnosticGlyphTopology="not-required";
    int m_diagnosticNearBarGap=-1;
    bool m_diagnosticNearBarGapInferred=false;
};
