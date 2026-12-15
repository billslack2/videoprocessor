#include <pch.h>

#include "ActivePictureTransitionModel.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <climits>

namespace
{
std::atomic<double> g_runtimeStableGeometryDeadbandPercent(
	ActivePictureTransitionModel::DEFAULT_STABLE_GEOMETRY_DEADBAND_PERCENT);

// Eligibility for the secondary learned path only. Native detection remains
// format-agnostic, and accepted history always keeps its exact measured edges.
int RememberedAspectFamily(const ActivePictureBounds& bounds)
{
    if (bounds.rasterWidth <= 0 || bounds.rasterHeight <= 0 ||
        bounds.left < 0 || bounds.top < 0 || bounds.right > bounds.rasterWidth ||
        bounds.bottom > bounds.rasterHeight || bounds.left >= bounds.right || bounds.top >= bounds.bottom)
        return 0;
    constexpr std::array<double, 9> commonAspects{{1.85, 1.90, 2.00, 2.20, 2.35, 2.39, 2.40, 2.55, 2.76}};
    const double measured = static_cast<double>(bounds.right - bounds.left) / (bounds.bottom - bounds.top);
    constexpr std::array<int, 9> families{{1, 1, 2, 3, 4, 4, 4, 5, 6}};
    for (size_t i = 0; i < commonAspects.size(); ++i)
        if (std::abs(measured / commonAspects[i] - 1.0) <= 0.01 + 1e-12) return families[i];
    return 0;
}

bool IsCommonRememberedAspect(const ActivePictureBounds& bounds)
{
    return RememberedAspectFamily(bounds) != 0;
}

bool SameRememberedFamily(const ActivePictureBounds& a, const ActivePictureBounds& b)
{
    const int family = RememberedAspectFamily(a);
    return family != 0 && family == RememberedAspectFamily(b) &&
        a.rasterWidth == b.rasterWidth && a.rasterHeight == b.rasterHeight &&
        a.left == 0 && b.left == 0 && a.right == a.rasterWidth && b.right == b.rasterWidth &&
        a.trustedBarAxes == ActivePictureBounds::BarAxes::TOP_BOTTOM && a.trustedBarAxes == b.trustedBarAxes;
}

// This is an alternative learning relationship, not crop authority. Preserve
// the existing equivalence gate for tiny drift; only real centered height
// corrections may take the broader family route.
bool CanCorrectRememberedFamily(const ActivePictureBounds& measured, const ActivePictureBounds& retained)
{
    if (!SameRememberedFamily(measured, retained) ||
        measured.bottom - measured.top == retained.bottom - retained.top) return false;
    const auto consistentAspect = [](const ActivePictureBounds& bounds)
    {
        const double computed = static_cast<double>(bounds.right - bounds.left) / (bounds.bottom - bounds.top);
        return std::isfinite(bounds.aspectRatio) && std::abs(bounds.aspectRatio - computed) <= 1e-6;
    };
    const int tolerance = std::max(2, std::max(measured.rasterWidth / 480, measured.rasterHeight / 270));
    const int64_t centerDeltaTwice = int64_t(measured.top) + measured.bottom - retained.top - retained.bottom;
    return consistentAspect(measured) && consistentAspect(retained) &&
        std::abs(centerDeltaTwice) <= int64_t(2) * tolerance;
}

bool RemovesPictureAtSides(const ActivePictureBounds& base, const ActivePictureBounds& candidate)
{
	return candidate.rasterWidth == base.rasterWidth && candidate.rasterHeight == base.rasterHeight &&
		candidate.left > 0 && candidate.right < candidate.rasterWidth && candidate.left < candidate.right &&
		(candidate.left > base.left || candidate.right < base.right);
}

bool ContainsPicture(const ActivePictureBounds& outer, const ActivePictureBounds& inner)
{
    return outer.rasterWidth == inner.rasterWidth && outer.rasterHeight == inner.rasterHeight &&
        outer.left <= inner.left && outer.right >= inner.right &&
        outer.top <= inner.top && outer.bottom >= inner.bottom;
}

bool ExactSparseBounds(const ActivePictureBounds& a, const ActivePictureBounds& b)
{
    return a.SameRectangleAndAxes(b);
}

}


void ActivePictureTransitionModel::Reset()
{
    m_oscillation = {};
	m_hasStable = false;
    m_guardedWindowAdmission = false;
    m_hasGuardedRememberedEnvelope = false;
    m_guardedRememberedNominal = {};
	m_stableOrigin = ActivePictureAuthorityOrigin::NATIVE;
	m_stable = {};
	m_stableClassification = ActivePictureClassification::UNAVAILABLE;
	m_recentTrusted = {};
	m_recentTrustedCount = 0;
	m_qualifiedNativeGeometry = {};
    m_pendingNativeGeometry = {};
	m_rememberedContext = {};
	m_rememberedContextFresh = false;
	ClearCandidate();
	m_unavailableCandidates = 0;
	m_lastAnalyzedFrame = 0;
	m_lastObservedFrame = 0;
}


void ActivePictureTransitionModel::ResetPresentationState()
{
    const auto qualification = m_qualifiedNativeGeometry;
    const auto context = m_rememberedContext;
    Reset();
    m_qualifiedNativeGeometry = qualification;
    m_rememberedContext = context;
}


bool ActivePictureTransitionModel::ResetForNativeQueueContinuity(
    const ActivePictureBounds& exactNativeBounds)
{
    ActivePictureObservation stable;
    stable.available = m_hasStable;
    stable.bounds = m_stable;
    stable.classification = m_stableClassification;
    stable.authorityOrigin = m_stableOrigin;
    if (!m_hasStable || m_stableOrigin != ActivePictureAuthorityOrigin::NATIVE ||
        m_stableClassification != ActivePictureClassification::BAR_CROP_TRUSTED ||
        !HasCropAuthority(stable) || !ExactSparseBounds(m_stable, exactNativeBounds))
        return false;
    const auto native = m_stable;
    const auto recent = m_recentTrusted;
    const auto recentCount = m_recentTrustedCount;
    Reset();
    m_hasStable = true;
    m_stable = native;
    m_stableClassification = ActivePictureClassification::BAR_CROP_TRUSTED;
    m_stableOrigin = ActivePictureAuthorityOrigin::NATIVE;
    m_recentTrusted = recent;
    m_recentTrustedCount = recentCount;
    return true;
}

void ActivePictureTransitionModel::ResetCandidateEvidence()
{
    // Scene edits interrupt corroboration, but must not erase a rapid cycle.
    m_oscillation.supportStart = 0;
	ClearCandidate();
	m_unavailableCandidates = 0;
	m_lastAnalyzedFrame = 0;
}


void ActivePictureTransitionModel::SetOscillationHoldMilliseconds(unsigned milliseconds)
{
    if (milliseconds == m_oscillationHoldMs) return;
    m_oscillationHoldMs = milliseconds;
    m_oscillation = {};
}

void ActivePictureTransitionModel::RecordOscillationPublication(
    const ActivePictureBounds& target, const ActivePictureObservation& current)
{
    if (!m_oscillationHoldMs) return;
    if (m_hasStable && !MateriallyDifferent(m_stable,target)) return;
    const uint64_t sourceFrame = current.frameNumber;
    const auto& cycle = m_oscillation;
    // This publication closes A -> B -> A. Candidate votes, lookahead through
    // later frames, and isolated returns outside the interval do not count.
    const bool rapidReturn = cycle.changeFrame && sourceFrame > cycle.changeFrame &&
        std::isfinite(current.framesPerSecond) && current.framesPerSecond > 0.0 &&
        1000.0*(sourceFrame-cycle.changeFrame) < current.framesPerSecond*m_oscillationHoldMs &&
        m_hasStable && m_stable.trustedBarAxes == cycle.published.trustedBarAxes &&
        SameBounds(m_stable,cycle.published) && target.trustedBarAxes == cycle.previous.trustedBarAxes &&
        SameBounds(target,cycle.previous) && CurrentNativeOscillationSupport(current,target);
    m_oscillation = {};
    if (m_hasStable && sourceFrame && m_stable.rasterWidth == target.rasterWidth &&
        m_stable.rasterHeight == target.rasterHeight) {
        m_oscillation.previous = m_stable;
        m_oscillation.published = target;
        m_oscillation.rapidReturnPublished = rapidReturn;
        m_oscillation.changeFrame = sourceFrame;
        m_oscillation.lastFrame = sourceFrame;
    }
}

bool ActivePictureTransitionModel::HasSustainedOscillationSupport(const ActivePictureBounds& target) const
{
    const auto& cycle = m_oscillation;
    return cycle.supportStart && cycle.lastFrame >= cycle.supportStart &&
        SameBounds(cycle.supporting,target) && cycle.supporting.trustedBarAxes == target.trustedBarAxes &&
        1000.0 * (cycle.lastFrame-cycle.supportStart) >= cycle.rate * m_oscillationHoldMs;
}

bool ActivePictureTransitionModel::CurrentNativeOscillationSupport(
    const ActivePictureObservation& current, const ActivePictureBounds& target)
{
    return current.frameNumber && !current.transitionDeferred &&
        current.authorityOrigin == ActivePictureAuthorityOrigin::NATIVE && HasCropAuthority(current) &&
        !current.axisEvidence.HasBlockingFailedBar(current.bounds) &&
        current.bounds.trustedBarAxes == target.trustedBarAxes && SameBounds(current.bounds,target);
}

void ActivePictureTransitionModel::TrackOscillationObservation(const ActivePictureObservation& observation)
{
    auto& cycle = m_oscillation;
    if (!cycle.changeFrame) return;
    const auto frame = observation.frameNumber;
    const double rate = observation.framesPerSecond;
    if (!frame || !std::isfinite(rate) || rate <= 0.0) {
        cycle.supportStart = 0;
        return;
    }
    // Scheduled adoption and live fallback may inspect the same current source.
    if (frame <= cycle.lastFrame || frame < cycle.changeFrame) return;
    if (!cycle.armed && 1000.0*(frame-cycle.changeFrame) >= rate*m_oscillationHoldMs) {
        cycle = {};
        return;
    }
    const bool adjacent = cycle.lastFrame && rate == cycle.rate &&
        frame-cycle.lastFrame <= AnalysisIntervalFrames(rate);
    cycle.lastFrame = frame;
    cycle.rate = rate;
    if (!CurrentNativeOscillationSupport(observation,observation.bounds)) {
        cycle.supportStart = 0;
        return;
    }
    if (cycle.rapidReturnPublished && !cycle.armed && SameBounds(cycle.previous,observation.bounds) &&
        cycle.previous.trustedBarAxes == observation.bounds.trustedBarAxes &&
        !ContainsPicture(observation.bounds,cycle.published)) {
        cycle.armed = true;
        cycle.mixed = !ContainsPicture(cycle.published,observation.bounds);
        if (cycle.mixed) {
            // Neither rectangle covers both pictures. Withdraw crop authority
            // until a current source independently establishes the next format.
            m_hasStable = false;
            m_stable = {};
            m_stableClassification = ActivePictureClassification::UNAVAILABLE;
            m_hasGuardedRememberedEnvelope = false;
            m_guardedRememberedNominal = {};
            ClearCandidate();
        }
    }
    if (!cycle.armed) return;
    if (!adjacent || !cycle.supportStart ||
        cycle.supporting.trustedBarAxes != observation.bounds.trustedBarAxes ||
        !SameBounds(cycle.supporting,observation.bounds)) {
        cycle.supporting = observation.bounds;
        cycle.supportStart = frame;
    }
    if (!cycle.mixed && HasSustainedOscillationSupport(cycle.published))
        cycle = {};
}

bool ActivePictureTransitionModel::OscillationBlocks(const ActivePictureBounds& target,
    const ActivePictureObservation& current) const
{
    const auto& cycle = m_oscillation;
    if (!cycle.changeFrame) return false;
    if (cycle.mixed) {
        if (ContainsPicture(target,cycle.previous) && ContainsPicture(target,cycle.published))
            return false;
        return !HasSustainedOscillationSupport(target);
    }
    if (ContainsPicture(target,cycle.published) || cycle.previous.trustedBarAxes != target.trustedBarAxes ||
        !SameBounds(cycle.previous,target)) return false;
    // A single well-supported return is a normal cut. A remembered rectangle
    // or a provisional match cannot remove pixels on its own.
    if (!cycle.rapidReturnPublished) return !CurrentNativeOscillationSupport(current,target);
    return !HasSustainedOscillationSupport(target);
}

void ActivePictureTransitionModel::SetStableGeometryDeadbandPercent(
	double percent)
{
	if (std::isfinite(percent) && percent >= 0.0 &&
		percent <= MAX_STABLE_GEOMETRY_DEADBAND_PERCENT)
		m_stableGeometryDeadbandPercent = percent;
}


void ActivePictureTransitionModel::SetRuntimeStableGeometryDeadbandPercent(
	double percent)
{
	if (std::isfinite(percent) && percent >= 0.0 &&
		percent <= MAX_STABLE_GEOMETRY_DEADBAND_PERCENT)
		g_runtimeStableGeometryDeadbandPercent.store(percent,
			std::memory_order_release);
}


double ActivePictureTransitionModel::GetRuntimeStableGeometryDeadbandPercent()
{
	return g_runtimeStableGeometryDeadbandPercent.load(
		std::memory_order_acquire);
}


uint64_t ActivePictureTransitionModel::AnalysisIntervalFrames(
	double framesPerSecond)
{
	if (!std::isfinite(framesPerSecond) || framesPerSecond <= 0.0)
		framesPerSecond = 60.0;
	const uint64_t interval = static_cast<uint64_t>(
		std::llround(framesPerSecond * ANALYSIS_PERIOD_SECONDS));
	return std::max<uint64_t>(1, std::min<uint64_t>(6, interval));
}


bool ActivePictureTransitionModel::ShouldAnalyze(
	uint64_t frameNumber, double framesPerSecond)
{
	const uint64_t interval = (m_candidateUsesKnownTrustedGeometry ||
        m_candidateOrigin == ActivePictureAuthorityOrigin::REMEMBERED_EDGE_RETURN) ?
		1 : AnalysisIntervalFrames(framesPerSecond);
	if (m_lastAnalyzedFrame != 0 && frameNumber <= m_lastAnalyzedFrame)
		return false;
	if (m_lastAnalyzedFrame != 0 &&
		frameNumber > m_lastAnalyzedFrame &&
		frameNumber - m_lastAnalyzedFrame < interval)
		return false;
	m_lastAnalyzedFrame = frameNumber;
	return true;
}


bool ActivePictureTransitionModel::SameBounds(
	const ActivePictureBounds& left,
	const ActivePictureBounds& right)
{
	if (left.rasterWidth != right.rasterWidth ||
		left.rasterHeight != right.rasterHeight ||
		left.rasterWidth <= 0 || left.rasterHeight <= 0)
		return false;
	const int tolerance = std::max(
		2, std::max(left.rasterWidth / 480, left.rasterHeight / 270));
	return std::abs(left.aspectRatio - right.aspectRatio) <= 0.025 &&
		std::abs(left.left - right.left) <= tolerance &&
		std::abs(left.top - right.top) <= tolerance &&
		std::abs(left.right - right.right) <= tolerance &&
		std::abs(left.bottom - right.bottom) <= tolerance;
}


bool ActivePictureTransitionModel::MateriallyDifferent(
	const ActivePictureBounds& left,
	const ActivePictureBounds& right)
{
	if (left.rasterWidth != right.rasterWidth ||
		left.rasterHeight != right.rasterHeight)
		return true;
	const int tolerance = std::max(
		4, std::max(left.rasterWidth / 240, left.rasterHeight / 135));
	return std::abs(left.aspectRatio - right.aspectRatio) >= 0.06 ||
		std::abs(left.left - right.left) > tolerance ||
		std::abs(left.top - right.top) > tolerance ||
		std::abs(left.right - right.right) > tolerance ||
		std::abs(left.bottom - right.bottom) > tolerance;
}


bool ActivePictureTransitionModel::WithinStableGeometryDeadband(
	const ActivePictureBounds& stable,
	const ActivePictureBounds& observation) const
{
	if (stable.rasterWidth != observation.rasterWidth ||
		stable.rasterHeight != observation.rasterHeight ||
		stable.rasterWidth <= 0 || stable.rasterHeight <= 0)
		return false;

	const double fraction = m_stableGeometryDeadbandPercent / 100.0;
	const int horizontalLimit = std::max(2, static_cast<int>(std::lround(
		stable.rasterWidth * fraction)));
	const int verticalLimit = std::max(2, static_cast<int>(std::lround(
		stable.rasterHeight * fraction)));
	const int stableWidth = stable.right - stable.left;
	const int stableHeight = stable.bottom - stable.top;
	const int observationWidth = observation.right - observation.left;
	const int observationHeight = observation.bottom - observation.top;

	// Limit each edge and the total active-size change. The latter prevents a
	// nominal 2% edge allowance from hiding a 4% contraction on both sides.
	return std::abs(stable.left - observation.left) <= horizontalLimit &&
		std::abs(stable.right - observation.right) <= horizontalLimit &&
		std::abs(stable.top - observation.top) <= verticalLimit &&
		std::abs(stable.bottom - observation.bottom) <= verticalLimit &&
		std::abs(stableWidth - observationWidth) <= horizontalLimit &&
		std::abs(stableHeight - observationHeight) <= verticalLimit;
}

bool ActivePictureTransitionModel::WithinStableAspectDeadband(
    const ActivePictureBounds& stable, const ActivePictureBounds& bounds)
{
	const int width = bounds.right - bounds.left;
	const int height = bounds.bottom - bounds.top;
	const int stableWidth = stable.right - stable.left;
	const int stableHeight = stable.bottom - stable.top;
	if (width <= 0 || height <= 0 || stableWidth <= 0 || stableHeight <= 0)
		return false;
	// Cached aspectRatio can be temporally smoothed; dimensions are authoritative.
	const double relativeAspect = static_cast<double>(width) * stableHeight /
		(static_cast<double>(height) * stableWidth);
	const double aspectChangePercent = std::abs(relativeAspect - 1.0) * 100.0;
    return aspectChangePercent > 1e-9 && aspectChangePercent <= STABLE_ASPECT_DEADBAND_PERCENT + 1e-9;
}

ActivePicturePublicationAdmission ActivePictureTransitionModel::StableRetentionAdmission(
	const ActivePictureBounds& bounds,
	ActivePictureClassification classification,
	const ActivePictureAxisEvidenceSet* currentEvidence) const
{
	if (!m_hasStable) return ActivePicturePublicationAdmission::ACCEPTED;
	if (WithinStableGeometryDeadband(m_stable, bounds))
		return ActivePicturePublicationAdmission::STABLE_GEOMETRY_RETAINED;

	// The established aspect has one publication gate, irrespective of whether
	// the candidate moves inward, outward or reaches the full raster. Compare
	// against the accepted pixels, never the previous raw observation, so noise
	// cannot accumulate into a new format through a series of small steps.
	if ((classification != ActivePictureClassification::BAR_CROP_TRUSTED &&
		 classification != ActivePictureClassification::FULL_RASTER_TRUSTED) ||
		bounds.rasterWidth != m_stable.rasterWidth ||
		bounds.rasterHeight != m_stable.rasterHeight)
		return ActivePicturePublicationAdmission::ACCEPTED;
    if (WithinStableAspectDeadband(m_stable,bounds))
        return ActivePicturePublicationAdmission::STABLE_ASPECT_RETAINED;
	// A fully contained inset may be an inner composition. Replacing an
	// established crop requires current opposing matte on both measured axes.
	// The candidate still goes through ordinary temporal confirmation.
	if (m_stableClassification == ActivePictureClassification::BAR_CROP_TRUSTED &&
		classification == ActivePictureClassification::BAR_CROP_TRUSTED &&
		bounds.left >= m_stable.left && bounds.top >= m_stable.top &&
		bounds.right <= m_stable.right && bounds.bottom <= m_stable.bottom &&
		bounds.left > 0 && bounds.top > 0 &&
		bounds.right < bounds.rasterWidth &&
		bounds.bottom < bounds.rasterHeight)
	{
		return currentEvidence && currentEvidence->HasMeasuredWindowbox(bounds)
			? ActivePicturePublicationAdmission::ACCEPTED
			: ActivePicturePublicationAdmission::CONTAINED_COMPOSITION_RETAINED;
	}
	return ActivePicturePublicationAdmission::ACCEPTED;
}

bool ActivePictureTransitionModel::RetainsIncompleteInwardFormat(
	const ActivePictureBounds& candidate, const ActivePictureAxisEvidenceSet& evidence) const
{
	// An explicitly failed horizontal scan cannot remove visible source columns,
	// including when the established reference is full raster.
	if (m_hasStable && evidence.horizontal.FailedBar() && RemovesPictureAtSides(m_stable, candidate))
		return true;

	// Preserve ordinary top/bottom acquisition after a full-raster/menu frame.
	// A failed axis cannot authorize removing pixels on that axis. Current
	// strict vertical profiles or the existing broad-side path can still admit
	// an independently verified top/bottom crop which preserves every column.
	return m_hasStable && m_stableClassification == ActivePictureClassification::BAR_CROP_TRUSTED &&
		evidence.HasBlockingFailedBar(candidate) && candidate.rasterWidth == m_stable.rasterWidth &&
		candidate.rasterHeight == m_stable.rasterHeight &&
		candidate.left >= m_stable.left && candidate.top >= m_stable.top &&
		candidate.right <= m_stable.right && candidate.bottom <= m_stable.bottom &&
		candidate.left < candidate.right && candidate.top < candidate.bottom &&
		(candidate.left > m_stable.left || candidate.top > m_stable.top ||
		 candidate.right < m_stable.right || candidate.bottom < m_stable.bottom);
}

const char* ActivePicturePublicationAdmissionName(ActivePicturePublicationAdmission admission)
{
	switch (admission)
	{
    case ActivePicturePublicationAdmission::OSCILLATING_FORMAT_RETAINED: return "oscillating-format-retained";
	case ActivePicturePublicationAdmission::INCOMPLETE_AXIS_RETAINED: return "incomplete-axis-retained";
	case ActivePicturePublicationAdmission::NOT_EVALUATED: return "not-evaluated";
	case ActivePicturePublicationAdmission::ACCEPTED: return "accepted";
	case ActivePicturePublicationAdmission::DEFERRED: return "current-evidence-deferred";
	case ActivePicturePublicationAdmission::NON_AUTHORITATIVE: return "non-authoritative";
	case ActivePicturePublicationAdmission::STABLE_REFERENCE_MISMATCH: return "stable-reference-mismatch";
	case ActivePicturePublicationAdmission::STABLE_GEOMETRY_RETAINED: return "stable-geometry-deadband";
	case ActivePicturePublicationAdmission::CONTAINED_COMPOSITION_RETAINED: return "contained-composition";
	case ActivePicturePublicationAdmission::STABLE_ASPECT_RETAINED: return "stable-aspect-deadband";
	default: return "unknown";
	}
}

bool ActivePictureTransitionModel::IsSparseBoundaryInwardTransitionGeometry(
    const ActivePictureBounds& base, const ActivePictureBounds& target, double deadbandPercent)
{
    if (!std::isfinite(deadbandPercent) || deadbandPercent < 0.0 ||
        deadbandPercent > MAX_STABLE_GEOMETRY_DEADBAND_PERCENT ||
        base.rasterWidth < 320 || base.rasterHeight < 180 ||
        base.left != 0 || base.right != base.rasterWidth || base.top < 0 ||
        base.bottom > base.rasterHeight || base.top >= base.bottom ||
        target.rasterWidth != base.rasterWidth || target.rasterHeight != base.rasterHeight ||
        target.left != 0 || target.right != base.rasterWidth ||
        target.trustedBarAxes != ActivePictureBounds::BarAxes::TOP_BOTTOM ||
        target.top <= base.top || target.bottom >= base.bottom || target.top >= target.bottom)
        return false;
    const bool fullBase = IsFullRaster(base) && base.trustedBarAxes == ActivePictureBounds::BarAxes::NONE;
    const bool verticalBase = base.top > 0 && base.bottom < base.rasterHeight &&
        base.trustedBarAxes == ActivePictureBounds::BarAxes::TOP_BOTTOM;
    if (!fullBase && !verticalBase) return false;
    const int baseHeight = base.bottom - base.top;
    const int targetHeight = target.bottom - target.top;
    const double targetAspect = static_cast<double>(target.rasterWidth) / targetHeight;
    if (targetHeight < target.rasterHeight / 3 || targetAspect < 1.0 || targetAspect > 4.0)
        return false;
    const int limit = std::max(2, static_cast<int>(std::lround(base.rasterHeight * deadbandPercent / 100.0)));
    if (target.top - base.top <= limit && base.bottom - target.bottom <= limit &&
        baseHeight - targetHeight <= limit) return false;
    // The experiment never turns tiny inward sampling drift into a new format.
    return (static_cast<double>(baseHeight) / targetHeight - 1.0) * 100.0 > STABLE_ASPECT_DEADBAND_PERCENT;
}

bool ActivePictureTransitionModel::ValidSparseTransitionObservation(
    const ActivePictureObservation& observation) const
{
    const auto& proof = observation.sparseTransitionProof;
    const auto& horizontal = observation.axisEvidence.horizontal;
    if (observation.authorityOrigin != ActivePictureAuthorityOrigin::SPARSE_TRANSITION_EXPERIMENT ||
        !m_hasStable || m_stableOrigin != ActivePictureAuthorityOrigin::NATIVE ||
        !proof.available || !proof.referenceId || !proof.sourceGeneration ||
        !proof.sourceSequence || proof.sourceSequence != observation.frameNumber ||
        !ExactSparseBounds(proof.establishedBase, m_stable) ||
        !ExactSparseBounds(proof.guardedBounds, observation.bounds) ||
        !horizontal.scanComplete || horizontal.barCandidate || horizontal.FailedBar() ||
        horizontal.state == ActivePictureAxisState::TRUSTED_BARS ||
        !HasCropAuthority(observation)) return false;
    const bool fullBase = IsFullRaster(m_stable);
    if (m_stableClassification != (fullBase ? ActivePictureClassification::FULL_RASTER_TRUSTED :
        ActivePictureClassification::BAR_CROP_TRUSTED)) return false;
    return IsSparseBoundaryInwardTransitionGeometry(m_stable, observation.bounds, m_stableGeometryDeadbandPercent);
}

bool ActivePictureTransitionModel::SameSparseCandidateProof(const ActivePictureObservation& observation) const
{
    if (observation.authorityOrigin != ActivePictureAuthorityOrigin::SPARSE_TRANSITION_EXPERIMENT) return true;
    const auto& a = m_candidateSparseTransitionProof;
    const auto& b = observation.sparseTransitionProof;
    return a.available && b.available && a.referenceId == b.referenceId &&
        a.sourceGeneration == b.sourceGeneration && ExactSparseBounds(a.establishedBase, b.establishedBase) &&
        ExactSparseBounds(a.guardedBounds, b.guardedBounds);
}

void ActivePictureTransitionModel::SetRememberedEdgeReturnContext(const RememberedEdgeReturnContext& context)
{
    const auto& old = m_rememberedContext;
    const bool sameSourceContext = old.sourceGeneration && old.sourceGeneration == context.sourceGeneration &&
        old.rendererGeneration == context.rendererGeneration && old.sourceFormatGeneration == context.sourceFormatGeneration;
    const bool sameProofContext = sameSourceContext && old.enabled == context.enabled && old.shadowOnly == context.shadowOnly &&
        old.guardedEnabled == context.guardedEnabled &&
        old.viewportGeneration == context.viewportGeneration && old.policyGeneration == context.policyGeneration;
    const bool backward = sameSourceContext && (context.sourceSequence < old.sourceSequence ||
        context.timestampMs < old.timestampMs || context.sceneId < old.sceneId);
    if (!sameSourceContext || backward)
    {
        m_qualifiedNativeGeometry = {};
        m_pendingNativeGeometry = {};
        m_hasGuardedRememberedEnvelope = false;
        m_guardedRememberedNominal = {};
    }
    const bool discontinuity = !sameProofContext || backward || context.discontinuity ||
        context.sceneId != old.sceneId || (context.sourceSequence > old.sourceSequence &&
        (context.sourceSequence - old.sourceSequence > 1 || context.timestampMs - old.timestampMs > 500));
    if (discontinuity && m_candidateOrigin == ActivePictureAuthorityOrigin::REMEMBERED_EDGE_RETURN)
        ClearCandidate();
    m_rememberedContextFresh = (context.enabled || context.shadowOnly) && context.sourceGeneration && context.sceneId &&
        context.sourceSequence && context.timestampMs && !context.cadenceRepeat &&
        (!sameSourceContext || context.sourceSequence > old.sourceSequence) && !backward;
    m_rememberedContext = context;
}

bool ActivePictureTransitionModel::RecordIndependentNativeGeometry(const ActivePictureObservation& raw)
{
    const auto& context = m_rememberedContext;
    if (!m_rememberedContextFresh || context.discontinuity || !m_hasStable || m_stableOrigin != ActivePictureAuthorityOrigin::NATIVE ||
        m_stableClassification != ActivePictureClassification::BAR_CROP_TRUSTED ||
        raw.authorityOrigin != ActivePictureAuthorityOrigin::NATIVE || raw.transitionDeferred ||
        raw.sparseTransitionProof.available || raw.rememberedEdgeReturnProof.available ||
        // A conservative boundary envelope is safe geometry, not an exact edge
        // measurement from which to train the separate remembered-edge path.
        raw.axisEvidence.HasVerticalCropBoundaryGuard() ||
        raw.frameNumber != context.sourceSequence || !HasCropAuthority(raw) ||
        raw.classification != ActivePictureClassification::BAR_CROP_TRUSTED ||
        raw.bounds.trustedBarAxes != ActivePictureBounds::BarAxes::TOP_BOTTOM ||
        raw.bounds.left != 0 || raw.bounds.right != raw.bounds.rasterWidth ||
        // Learning may correct a retained native representative within its family.
        // This does not relax Observe or the presentation deadband; exact candidates
        // still qualify independently and cannot pool nearby measurements.
        raw.bounds.trustedBarAxes != m_stable.trustedBarAxes ||
        (!SameBounds(raw.bounds, m_stable) && !CanCorrectRememberedFamily(raw.bounds, m_stable)) ||
        raw.axisEvidence.vertical.state != ActivePictureAxisState::TRUSTED_BARS ||
        !raw.axisEvidence.vertical.scanComplete || !raw.axisEvidence.horizontal.scanComplete ||
        raw.axisEvidence.HasBlockingFailedBar(raw.bounds) || !IsCommonRememberedAspect(raw.bounds)) return false;
    // A new candidate may replace unqualified or expired history, but cannot
    // evict an established format until it earns the same two-scene proof.
    auto expired = [&](const QualifiedNativeGeometry& value)
    {
        return value.id && (value.sourceGeneration != context.sourceGeneration ||
            context.timestampMs < value.lastTickMs ||
            context.timestampMs - value.lastTickMs > REMEMBERED_RETURN_MAX_AGE_MS ||
            context.sceneId < value.lastSceneId || (value.lastSceneId != 0 &&
            context.sceneId - value.lastSceneId > REMEMBERED_RETURN_MAX_SCENE_DISTANCE));
    };
    for (auto& value : m_qualifiedNativeGeometry) if (expired(value)) value = {};
    if (expired(m_pendingNativeGeometry)) m_pendingNativeGeometry = {};
    auto replacementSlot = [&]() -> QualifiedNativeGeometry*
    {
        return &*std::min_element(m_qualifiedNativeGeometry.begin(), m_qualifiedNativeGeometry.end(),
            [](const QualifiedNativeGeometry& a, const QualifiedNativeGeometry& b)
            {
                const int aRank = !a.id ? 0 : (a.confirmedScenes < 2 ? 1 : 2);
                const int bRank = !b.id ? 0 : (b.confirmedScenes < 2 ? 1 : 2);
                return aRank != bRank ? aRank < bRank : a.lastTickMs < b.lastTickMs;
            });
    };
    QualifiedNativeGeometry* familyEntry = nullptr;
    for (auto& value : m_qualifiedNativeGeometry)
        if (value.id && SameRememberedFamily(value.bounds, raw.bounds)) { familyEntry = &value; break; }
    QualifiedNativeGeometry* entry = nullptr;
    for (auto& value : m_qualifiedNativeGeometry)
        if (value.id && ExactSparseBounds(value.bounds, raw.bounds)) { entry = &value; break; }
    if (!entry && m_pendingNativeGeometry.id && ExactSparseBounds(m_pendingNativeGeometry.bounds, raw.bounds))
        entry = &m_pendingNativeGeometry;
    if (!entry)
    {
        entry = familyEntry ? familyEntry : replacementSlot();
        if (entry->id && entry->confirmedScenes >= 2) entry = &m_pendingNativeGeometry;
        *entry = {};
        entry->bounds = raw.bounds;
        entry->id = ++m_nextQualifiedNativeId;
        entry->sourceGeneration = context.sourceGeneration;
    }
    if (context.sourceSequence <= entry->lastSequence) return false;
    if (entry->pendingSceneId != context.sceneId || entry->lastSequence == UINT64_MAX ||
        context.sourceSequence != entry->lastSequence + 1)
    {
        entry->pendingSceneId = context.sceneId;
        entry->pendingVerifications = 1;
    }
    else if (entry->pendingVerifications < 3) ++entry->pendingVerifications;
    if (entry->pendingVerifications >= 3 && entry->lastSceneId != context.sceneId)
    {
        if (entry->confirmedScenes < UINT32_MAX) ++entry->confirmedScenes;
        entry->lastSceneId = context.sceneId;
        ++entry->revision;
    }
    entry->lastSequence = context.sourceSequence;
    entry->lastTickMs = context.timestampMs;
    if (entry == &m_pendingNativeGeometry && entry->confirmedScenes >= 2)
    {
        // One exact representative per family. Retired bounds are veto-only
        // witnesses, never extra nomination targets or qualification credit.
        auto* target = familyEntry ? familyEntry : replacementSlot();
        if (familyEntry && familyEntry->confirmedScenes >= 2)
        {
            entry->retired = familyEntry->retired;
            entry->overflowTickMs = familyEntry->overflowTickMs;
            entry->overflowSceneId = familyEntry->overflowSceneId;
            for (auto& witness : entry->retired)
                if (witness.lastTickMs && (!RememberedWitnessFresh(witness.lastTickMs, witness.lastSceneId) ||
                    ExactSparseBounds(witness.bounds, entry->bounds))) witness = {}; // Now active, not a retired alternative.
            auto existingWitness = std::find_if(entry->retired.begin(), entry->retired.end(),
                [&](const RetiredNativeGeometry& witness)
                { return witness.lastTickMs && ExactSparseBounds(witness.bounds, familyEntry->bounds); });
            auto* witness = existingWitness != entry->retired.end() ? &*existingWitness :
                &*std::min_element(entry->retired.begin(), entry->retired.end(),
                    [](const RetiredNativeGeometry& a, const RetiredNativeGeometry& b) { return a.lastTickMs < b.lastTickMs; });
            if (existingWitness == entry->retired.end() && witness->lastTickMs)
            {
                // Keep bounded memory. Dropping a still-fresh witness cannot
                // manufacture certainty; abstain until that lost history expires.
                entry->overflowTickMs = std::max(entry->overflowTickMs, witness->lastTickMs);
                entry->overflowSceneId = std::max(entry->overflowSceneId, witness->lastSceneId);
            }
            *witness = {familyEntry->bounds, familyEntry->lastTickMs, familyEntry->lastSceneId};
            entry->activateAfterSceneId = context.sceneId;
        }
        *target = *entry;
        m_pendingNativeGeometry = {};
    }
    return true;
}

bool ActivePictureTransitionModel::RememberedWitnessFresh(uint64_t tick, uint64_t scene) const
{
    const auto& context = m_rememberedContext;
    return tick && context.timestampMs >= tick && context.timestampMs - tick <= REMEMBERED_RETURN_MAX_AGE_MS &&
        context.sceneId >= scene && context.sceneId - scene <= REMEMBERED_RETURN_MAX_SCENE_DISTANCE;
}

bool ActivePictureTransitionModel::RememberedEdgeAmbiguous(const QualifiedNativeGeometry& entry, bool top) const
{
    if (RememberedWitnessFresh(entry.overflowTickMs, entry.overflowSceneId)) return true;
    for (const auto& retired : entry.retired)
    {
        if (!RememberedWitnessFresh(retired.lastTickMs, retired.lastSceneId)) continue;
        if (top ? retired.bounds.top == entry.bounds.top && retired.bounds.bottom != entry.bounds.bottom :
            retired.bounds.bottom == entry.bounds.bottom && retired.bounds.top != entry.bounds.top) return true;
    }
    return false;
}

RememberedEdgeReturnNomination ActivePictureTransitionModel::NominateRememberedEdgeReturn(
    const ActivePictureBounds& observed, bool topTrusted, bool bottomTrusted) const
{
    return NominateRememberedEdgeReturnImpl(observed, topTrusted, bottomTrusted, false);
}

RememberedEdgeReturnNomination ActivePictureTransitionModel::NominateRememberedEdgeReturnImpl(
    const ActivePictureBounds& observed, bool topTrusted, bool bottomTrusted, bool shadow, bool guarded) const
{
    RememberedEdgeReturnNomination result;
    const auto& context = m_rememberedContext;
    const bool partial = shadow || guarded;
    if ((shadow ? !context.shadowOnly || context.enabled || context.guardedEnabled :
        !context.enabled || context.shadowOnly || context.guardedEnabled != guarded) ||
        !m_rememberedContextFresh || context.discontinuity || !m_hasStable ||
        m_stableOrigin != ActivePictureAuthorityOrigin::NATIVE ||
        observed.rasterWidth != m_stable.rasterWidth || observed.rasterHeight != m_stable.rasterHeight ||
        observed.left < 0 || observed.right > observed.rasterWidth || observed.left >= observed.right ||
        (!partial && (observed.left != 0 || observed.right != observed.rasterWidth)) ||
        observed.top < 0 || observed.bottom > observed.rasterHeight || observed.top >= observed.bottom) return result;
    for (const auto& entry : m_qualifiedNativeGeometry)
    {
        if (!entry.id || entry.confirmedScenes < 2 || context.sceneId <= entry.activateAfterSceneId ||
            !IsCommonRememberedAspect(entry.bounds) ||
            entry.sourceGeneration != context.sourceGeneration ||
            context.timestampMs < entry.lastTickMs || context.timestampMs - entry.lastTickMs > REMEMBERED_RETURN_MAX_AGE_MS ||
            context.sceneId < entry.lastSceneId || context.sceneId - entry.lastSceneId > REMEMBERED_RETURN_MAX_SCENE_DISTANCE ||
            !IsSparseBoundaryInwardTransitionGeometry(m_stable, entry.bounds, m_stableGeometryDeadbandPercent)) continue;
        const bool top = topTrusted && observed.top == entry.bounds.top;
        const bool bottom = bottomTrusted && observed.bottom == entry.bounds.bottom;
        if (top == bottom) continue; // Exactly one current independently trusted edge recurs.
        if (RememberedEdgeAmbiguous(entry, top)) return {};
        if (result.available) return {}; // Recency cannot resolve an ambiguous prior.
        result.available = true;
        result.shadowOnly = shadow;
        result.guarded = guarded;
        result.establishedBase = m_stable;
        result.rememberedBounds = entry.bounds;
        result.historyId = entry.id;
        result.historyRevision = entry.revision;
        result.sourceGeneration = context.sourceGeneration;
        result.confirmedSceneCount = entry.confirmedScenes;
        result.lastIndependentNativeSequence = entry.lastSequence;
        result.lastIndependentNativeTickMs = entry.lastTickMs;
        result.matchedEdge = top ? RememberedEdge::TOP : RememberedEdge::BOTTOM;
        result.observedEdgeCoordinate = top ? observed.top : observed.bottom;
        result.sceneId = context.sceneId;
        result.sourceSequence = context.sourceSequence;
        result.timestampMs = context.timestampMs;
        result.rendererGeneration = context.rendererGeneration;
        result.viewportGeneration = context.viewportGeneration;
        result.sourceFormatGeneration = context.sourceFormatGeneration;
        result.policyGeneration = context.policyGeneration;
    }
    return result;
}

bool ActivePictureTransitionModel::ValidRememberedEdgeReturnObservation(const ActivePictureObservation& observation) const
{
    const auto& proof = observation.rememberedEdgeReturnProof;
    const auto& nomination = proof.nomination;
    const auto& context = m_rememberedContext;
    const auto& horizontal = observation.axisEvidence.horizontal;
    const bool guarded = proof.guarded;
    const auto& nominal = nomination.rememberedBounds;
    auto presentation = nominal;
    if (guarded)
    {
        if (nominal.rasterWidth <= 0 || nominal.rasterHeight <= 0 || nominal.left != 0 ||
            nominal.right != nominal.rasterWidth || nominal.top < 2 || nominal.top >= nominal.bottom ||
            nominal.bottom > nominal.rasterHeight || nominal.bottom > INT_MAX-3) return false;
        presentation.top = ((nominal.top-2)/2)*2;
        presentation.bottom = ((nominal.bottom+3)/2)*2;
        presentation.aspectRatio = static_cast<double>(presentation.right-presentation.left)/(presentation.bottom-presentation.top);
    }
    const bool cleanHorizontal = horizontal.scanComplete && !horizontal.barCandidate &&
        !horizontal.FailedBar() && horizontal.state != ActivePictureAxisState::TRUSTED_BARS;
    const bool partialHorizontal = guarded && horizontal.scanComplete && horizontal.FailedBar() &&
        horizontal.reason == ActivePictureAxisReason::BAR_EDGE_REJECTED;
    if (observation.authorityOrigin != ActivePictureAuthorityOrigin::REMEMBERED_EDGE_RETURN ||
        !context.enabled || context.shadowOnly || nomination.shadowOnly ||
        context.guardedEnabled != guarded || nomination.guarded != guarded ||
        context.cadenceRepeat || context.discontinuity || !m_hasStable ||
        m_stableOrigin != ActivePictureAuthorityOrigin::NATIVE || !proof.available || !nomination.available ||
        !HasCropAuthority(observation) || !context.sourceGeneration || !context.sceneId ||
        nomination.sourceGeneration != context.sourceGeneration || nomination.sceneId != context.sceneId ||
        nomination.rendererGeneration != context.rendererGeneration || nomination.viewportGeneration != context.viewportGeneration ||
        nomination.sourceFormatGeneration != context.sourceFormatGeneration || nomination.policyGeneration != context.policyGeneration ||
        proof.sourceSequence != observation.frameNumber || proof.sourceSequence != context.sourceSequence ||
        nomination.sourceSequence != proof.sourceSequence || proof.timestampMs != context.timestampMs ||
        nomination.timestampMs != proof.timestampMs || !proof.sourceSequence || !proof.timestampMs ||
        !ExactSparseBounds(nomination.establishedBase, m_stable) ||
        !ExactSparseBounds(presentation, observation.bounds) ||
        (guarded && (!ExactSparseBounds(proof.presentationBounds, presentation) ||
            presentation.top <= m_stable.top || presentation.bottom >= m_stable.bottom)) ||
        (!cleanHorizontal && !partialHorizontal) ||
        !observation.axisEvidence.vertical.scanComplete ||
        (observation.axisEvidence.vertical.reason != ActivePictureAxisReason::BAR_ASYMMETRY &&
            !(guarded && observation.axisEvidence.vertical.reason == ActivePictureAxisReason::BAR_EDGE_REJECTED)) ||
        !observation.axisEvidence.vertical.FailedBar() ||
        !IsSparseBoundaryInwardTransitionGeometry(m_stable, observation.bounds, m_stableGeometryDeadbandPercent)) return false;
    const bool top = nomination.matchedEdge == RememberedEdge::TOP;
    if ((!top && nomination.matchedEdge != RememberedEdge::BOTTOM) ||
        nomination.observedEdgeCoordinate != (top ? nominal.top : nominal.bottom)) return false;
    for (const auto& entry : m_qualifiedNativeGeometry)
        if (entry.id == nomination.historyId && entry.revision == nomination.historyRevision &&
            entry.sourceGeneration == context.sourceGeneration && entry.confirmedScenes >= 2 &&
            context.sceneId > entry.activateAfterSceneId && !RememberedEdgeAmbiguous(entry, top) &&
            IsCommonRememberedAspect(entry.bounds) &&
            entry.confirmedScenes == nomination.confirmedSceneCount &&
            entry.lastSequence == nomination.lastIndependentNativeSequence && entry.lastTickMs == nomination.lastIndependentNativeTickMs &&
            ExactSparseBounds(entry.bounds, nominal) && context.timestampMs >= entry.lastTickMs &&
            context.timestampMs - entry.lastTickMs <= REMEMBERED_RETURN_MAX_AGE_MS &&
            context.sceneId >= entry.lastSceneId && context.sceneId - entry.lastSceneId <= REMEMBERED_RETURN_MAX_SCENE_DISTANCE)
            return true;
    return false;
}

bool ActivePictureTransitionModel::SameRememberedCandidateProof(const ActivePictureObservation& observation) const
{
    if (observation.authorityOrigin != ActivePictureAuthorityOrigin::REMEMBERED_EDGE_RETURN) return true;
    const auto& a = m_candidateRememberedProof.nomination;
    const auto& b = observation.rememberedEdgeReturnProof.nomination;
    return m_candidateRememberedProof.available && observation.rememberedEdgeReturnProof.available &&
        a.guarded == b.guarded && m_candidateRememberedProof.guarded == observation.rememberedEdgeReturnProof.guarded &&
        (!a.guarded || ExactSparseBounds(m_candidateRememberedProof.presentationBounds, observation.rememberedEdgeReturnProof.presentationBounds)) &&
        a.historyId == b.historyId && a.historyRevision == b.historyRevision && a.sourceGeneration == b.sourceGeneration &&
        a.sceneId == b.sceneId && a.rendererGeneration == b.rendererGeneration && a.viewportGeneration == b.viewportGeneration &&
        a.sourceFormatGeneration == b.sourceFormatGeneration && a.policyGeneration == b.policyGeneration &&
        a.matchedEdge == b.matchedEdge && a.observedEdgeCoordinate == b.observedEdgeCoordinate &&
        ExactSparseBounds(a.establishedBase, b.establishedBase) && ExactSparseBounds(a.rememberedBounds, b.rememberedBounds);
}

bool ActivePictureTransitionModel::ValidCurrentSpatialExpansion(
    const ActivePictureObservation& observation) const
{
    const auto& proof = observation.currentSpatialExpansion;
    const auto& candidate = observation.bounds;
    const int tolerance = std::max(2, std::max(candidate.rasterWidth / 480, candidate.rasterHeight / 270));
    return proof.available && proof.sourceGeneration != 0 && proof.sourceSequence != 0 &&
        proof.sourceSequence == observation.frameNumber && m_hasStable &&
        m_stableOrigin == ActivePictureAuthorityOrigin::NATIVE &&
        m_stableClassification == ActivePictureClassification::BAR_CROP_TRUSTED &&
        observation.authorityOrigin == ActivePictureAuthorityOrigin::NATIVE &&
        observation.classification == ActivePictureClassification::BAR_CROP_TRUSTED && HasCropAuthority(observation) &&
        ExactSparseBounds(proof.base, m_stable) && proof.base.trustedBarAxes == m_stable.trustedBarAxes &&
        ExactSparseBounds(proof.candidate, candidate) && proof.candidate.trustedBarAxes == candidate.trustedBarAxes &&
        m_stable.trustedBarAxes == ActivePictureBounds::BarAxes::TOP_BOTTOM &&
        candidate.trustedBarAxes == ActivePictureBounds::BarAxes::TOP_BOTTOM &&
        m_stable.left == 0 && m_stable.right == m_stable.rasterWidth &&
        candidate.rasterWidth == m_stable.rasterWidth && candidate.rasterHeight == m_stable.rasterHeight &&
        candidate.left == 0 && candidate.right == candidate.rasterWidth &&
        candidate.top > 0 && candidate.bottom < candidate.rasterHeight &&
        m_stable.top - candidate.top > tolerance && candidate.bottom - m_stable.bottom > tolerance &&
        ((candidate.top | candidate.bottom | m_stable.top | m_stable.bottom) & 1) == 0 &&
        observation.axisEvidence.vertical.scanComplete &&
        observation.axisEvidence.vertical.state == ActivePictureAxisState::TRUSTED_BARS &&
        !observation.axisEvidence.HasFailedBar();
}

bool ActivePictureTransitionModel::HasCropAuthority(
	const ActivePictureObservation& observation)
{
	if (!observation.available)
		return false;
	const ActivePictureBounds& bounds = observation.bounds;
	if (bounds.rasterWidth <= 0 || bounds.rasterHeight <= 0 ||
		bounds.left < 0 || bounds.top < 0 ||
		bounds.right > bounds.rasterWidth ||
		bounds.bottom > bounds.rasterHeight ||
		bounds.left >= bounds.right || bounds.top >= bounds.bottom)
		return false;
	if (observation.authorityOrigin != ActivePictureAuthorityOrigin::NATIVE &&
		(observation.classification != ActivePictureClassification::BAR_CROP_TRUSTED ||
		 bounds.left != 0 || bounds.right != bounds.rasterWidth ||
		 bounds.trustedBarAxes != ActivePictureBounds::BarAxes::TOP_BOTTOM))
		return false;
	if (observation.classification ==
		ActivePictureClassification::FULL_RASTER_TRUSTED)
		return IsFullRaster(bounds);
	return observation.classification ==
		ActivePictureClassification::BAR_CROP_TRUSTED &&
		HasAuthorityForCroppedAxes(bounds) && !IsFullRaster(bounds);
}


bool ActivePictureTransitionModel::IsFullRaster(
	const ActivePictureBounds& bounds)
{
	return bounds.rasterWidth > 0 && bounds.rasterHeight > 0 &&
		bounds.left == 0 && bounds.top == 0 &&
		bounds.right == bounds.rasterWidth &&
		bounds.bottom == bounds.rasterHeight;
}


bool ActivePictureTransitionModel::HasAuthorityForCroppedAxes(
	const ActivePictureBounds& bounds)
{
	const uint8_t axes = static_cast<uint8_t>(bounds.trustedBarAxes);
	const bool cropsTop = bounds.top > 0;
	const bool cropsBottom = bounds.bottom < bounds.rasterHeight;
	const bool cropsLeft = bounds.left > 0;
	const bool cropsRight = bounds.right < bounds.rasterWidth;
	const bool cropsTopBottom = cropsTop || cropsBottom;
	const bool cropsLeftRight = cropsLeft || cropsRight;
	if (!cropsTopBottom && !cropsLeftRight)
		return false;
	if ((cropsTop != cropsBottom || cropsLeft != cropsRight) && !bounds.MatchesMeasuredPerimeter())
		return false;
	if (cropsTopBottom &&
		(axes & static_cast<uint8_t>(
			ActivePictureBounds::BarAxes::TOP_BOTTOM)) == 0)
		return false;
	if (cropsLeftRight &&
		(axes & static_cast<uint8_t>(
			ActivePictureBounds::BarAxes::LEFT_RIGHT)) == 0)
		return false;
	return true;
}


void ActivePictureTransitionModel::RememberTrustedGeometry(
	const ActivePictureBounds& bounds,
	ActivePictureClassification classification, ActivePictureAuthorityOrigin origin)
{
	// Experimental geometry must never become a remembered native format.
	if (origin != ActivePictureAuthorityOrigin::NATIVE ||
		classification == ActivePictureClassification::UNAVAILABLE)
		return;
	for (size_t index = 0; index < m_recentTrustedCount; ++index)
	{
		if (!SameBounds(m_recentTrusted[index].bounds, bounds))
			continue;
		// Promote a returning geometry to the front instead of retaining a
		// duplicate, so recency remains meaningful for a three-mode feature.
		const TrustedGeometry known = m_recentTrusted[index];
		for (size_t move = index; move > 0; --move)
			m_recentTrusted[move] = m_recentTrusted[move - 1];
		m_recentTrusted[0] = known;
		return;
	}
	const size_t retained = std::min(
		m_recentTrustedCount, RECENT_TRUSTED_GEOMETRIES - 1);
	for (size_t move = retained; move > 0; --move)
		m_recentTrusted[move] = m_recentTrusted[move - 1];
	m_recentTrusted[0] = { bounds, classification };
	m_recentTrustedCount = std::min(
		RECENT_TRUSTED_GEOMETRIES, m_recentTrustedCount + 1);
}


bool ActivePictureTransitionModel::FindRecentTrustedGeometry(
	const ActivePictureObservation& observation,
	ActivePictureBounds& bounds,
	ActivePictureClassification& classification) const
{
	if (!m_hasStable ||
		!MateriallyDifferent(m_stable, observation.bounds))
	{
		return false;
	}
	for (size_t index = 0; index < m_recentTrustedCount; ++index)
	{
		const TrustedGeometry& known = m_recentTrusted[index];
		if (!SameBounds(known.bounds, observation.bounds))
			continue;
		// A previous side matte can recur as scene composition or broadcast art.
		// Coordinates alone cannot remove columns from the current stable picture.
		if (RemovesPictureAtSides(m_stable, known.bounds) &&
			(!HasCropAuthority(observation) || !RemovesPictureAtSides(m_stable, observation.bounds)))
			continue;
		// History cannot substitute a nearby old inset for current four-edge proof.
		if (observation.axisEvidence.HasMeasuredWindowbox(observation.bounds) &&
			!known.bounds.SameRectangleAndAxes(observation.bounds))
			continue;
		// Vertical crop permission belongs to its exact current aperture. History
		// must not replace that aperture with a nearby, more tightly cropped one.
		if (observation.axisEvidence.SupportsVerticalCropDespiteSideAmbiguity(observation.bounds) &&
			!observation.axisEvidence.SupportsVerticalCropDespiteSideAmbiguity(known.bounds))
			continue;
		bounds = known.bounds;
		classification = known.classification;
		return true;
	}
	return false;
}


void ActivePictureTransitionModel::StartCandidate(
	const ActivePictureObservation& observation)
{
	if (m_matchingCandidates > 0 &&
		!SameBounds(m_candidate, observation.bounds) &&
		m_candidateReversals < 255)
		++m_candidateReversals;
	m_candidateUsesKnownTrustedGeometry = false;
	m_candidate = observation.bounds;
	m_candidateClassification = observation.classification;
	m_candidateOrigin = observation.authorityOrigin;
	m_candidateSparseTransitionProof = observation.sparseTransitionProof;
	m_candidateRememberedProof = observation.rememberedEdgeReturnProof;
	m_candidateRememberedLastSequence = observation.frameNumber;
	m_matchingCandidates = 1;
	m_firstContradictoryFrame = observation.frameNumber;
}


void ActivePictureTransitionModel::ClearCandidate()
{
	m_candidate = {};
	m_candidateClassification = ActivePictureClassification::UNAVAILABLE;
	m_candidateOrigin = ActivePictureAuthorityOrigin::NATIVE;
	m_candidateSparseTransitionProof = {};
	m_candidateRememberedProof = {};
	m_candidateRememberedLastSequence = 0;
	m_candidateUsesKnownTrustedGeometry = false;
	m_matchingCandidates = 0;
	m_contradictoryCandidates = 0;
	m_candidateReversals = 0;
	m_firstContradictoryFrame = 0;
}


ActivePictureTransitionDecision
ActivePictureTransitionModel::CommitCandidate(
	const ActivePictureObservation& observation,
	const char* reason)
{
	// Every publication route uses the same established-aspect admission,
	// including spatial cuts and remembered/queued shortcuts that commit before
	// ordinary candidate confirmation. No route can ratchet the reference.
	const auto admission = StableRetentionAdmission(m_candidate,
		m_candidateClassification, &observation.axisEvidence);
	if (m_hasStable && !m_candidate.SameRectangleAndAxes(m_stable) &&
		admission != ActivePicturePublicationAdmission::ACCEPTED)
	{
		ClearCandidate();
		ActivePictureTransitionDecision held;
		held.state = ActivePictureTransitionState::STABLE;
		held.stable = true;
		held.bounds = held.stableBounds = m_stable;
		held.authoritativeClassification = m_stableClassification;
		held.authorityOrigin = held.stableAuthorityOrigin = m_stableOrigin;
		held.reason = ActivePicturePublicationAdmissionName(admission);
		return held;
	}
	if (m_candidateOrigin == ActivePictureAuthorityOrigin::SPARSE_TRANSITION_EXPERIMENT &&
		(!ValidSparseTransitionObservation(observation) || !SameSparseCandidateProof(observation)))
	{
		ClearCandidate();
		ActivePictureTransitionDecision retained;
		retained.state = m_hasStable ? ActivePictureTransitionState::STABLE : ActivePictureTransitionState::UNAVAILABLE;
		retained.stable = m_hasStable;
		retained.bounds = retained.stableBounds = m_stable;
		retained.authoritativeClassification = m_stableClassification;
		retained.authorityOrigin = retained.stableAuthorityOrigin = m_stableOrigin;
		retained.reason = "experimental inward proof no longer matches established base";
		return retained;
	}
    if (m_candidateOrigin == ActivePictureAuthorityOrigin::REMEMBERED_EDGE_RETURN &&
        (!ValidRememberedEdgeReturnObservation(observation) || !SameRememberedCandidateProof(observation)))
    {
        ClearCandidate();
        ActivePictureTransitionDecision retained;
        retained.state = ActivePictureTransitionState::STABLE;
        retained.stable = m_hasStable;
        retained.bounds = retained.stableBounds = m_stable;
        retained.authoritativeClassification = m_stableClassification;
        retained.authorityOrigin = retained.stableAuthorityOrigin = m_stableOrigin;
        retained.reason = "remembered return proof no longer matches native history and base";
        return retained;
    }
	// Confirm against the anchored candidate, then publish the current trusted
	// sample. The first sample's tiny measurement error is not authority to
	// exclude pixels verified on this commit frame. Provisional/history-only
	// recurrence keeps its canonical remembered contract.
	ActivePictureBounds committedBounds = m_candidate;
	if (HasCropAuthority(observation) &&
		observation.classification == m_candidateClassification &&
		observation.bounds.trustedBarAxes == m_candidate.trustedBarAxes &&
		SameBounds(m_candidate, observation.bounds) &&
		StableRetentionAdmission(observation.bounds, observation.classification, &observation.axisEvidence) ==
			ActivePicturePublicationAdmission::ACCEPTED &&
		(!RetainsIncompleteInwardFormat(observation.bounds, observation.axisEvidence) ||
		 ValidSparseTransitionObservation(observation) || ValidRememberedEdgeReturnObservation(observation)))
	{
		committedBounds = observation.bounds;
	}
    if (OscillationBlocks(committedBounds,observation)) {
        ActivePictureTransitionDecision hold;
        hold.stable = m_hasStable;
        hold.state = m_hasStable ? ActivePictureTransitionState::STABLE : ActivePictureTransitionState::UNAVAILABLE;
        hold.bounds = hold.stableBounds = m_stable;
        hold.authoritativeClassification = m_stableClassification;
        hold.authorityOrigin = hold.stableAuthorityOrigin = m_stableOrigin;
        hold.clearTransition = m_oscillation.mixed;
        hold.reason = "rapid format return awaits continuous current-source evidence";
        return hold;
    }
	ActivePictureTransitionDecision decision;
	decision.state = ActivePictureTransitionState::STABLE;
	decision.bounds = committedBounds;
	decision.stableBounds = m_stable;
	decision.publish = true;
	decision.stable = true;
	decision.diagnostic = true;
	decision.authoritativeClassification = m_candidateClassification;
	decision.authorityOrigin = m_candidateOrigin;
	decision.stableAuthorityOrigin = m_stableOrigin;
	decision.knownTrustedGeometryReacquired =
		m_candidateUsesKnownTrustedGeometry;
	decision.matchingCandidates = m_matchingCandidates;
	decision.contradictoryCandidates = m_contradictoryCandidates;
	decision.candidateReversals = m_candidateReversals;
	decision.confidence = 1.0;
	decision.firstContradictoryFrame = m_firstContradictoryFrame;
	decision.decisionLatencyFrames =
		observation.frameNumber >= m_firstContradictoryFrame ?
		observation.frameNumber - m_firstContradictoryFrame : 0;
	decision.reason = reason;
	if (m_hasStable && !SameBounds(m_stable, committedBounds))
	{
		RememberTrustedGeometry(m_stable, m_stableClassification, m_stableOrigin);
	}
    RecordOscillationPublication(committedBounds, observation);
	m_stable = committedBounds;
	m_stableClassification = m_candidateClassification;
	m_stableOrigin = m_candidateOrigin;
    m_hasGuardedRememberedEnvelope = m_candidateRememberedProof.available && m_candidateRememberedProof.guarded &&
        m_candidateOrigin == ActivePictureAuthorityOrigin::REMEMBERED_EDGE_RETURN;
    m_guardedRememberedNominal = m_hasGuardedRememberedEnvelope ? m_candidateRememberedProof.nomination.rememberedBounds : ActivePictureBounds{};
	m_hasStable = true;
	m_unavailableCandidates = 0;
	ClearCandidate();
	return decision;
}


ActivePictureTransitionDecision ActivePictureTransitionModel::Observe(
	const ActivePictureObservation& observation)
{
    if (!observation.frameNumber || observation.frameNumber > m_lastObservedFrame)
        TrackOscillationObservation(observation);
	ActivePictureTransitionDecision decision;
    decision.clearTransition = m_oscillation.mixed;
	decision.state = m_hasStable ?
		ActivePictureTransitionState::STABLE :
		ActivePictureTransitionState::UNAVAILABLE;
	decision.bounds = m_hasStable ? m_stable : ActivePictureBounds{};
	decision.stableBounds = m_hasStable ? m_stable : ActivePictureBounds{};
	decision.stable = m_hasStable;
	decision.authorityOrigin = m_stableOrigin;
	decision.stableAuthorityOrigin = m_stableOrigin;
	decision.authoritativeClassification = m_hasStable
		? m_stableClassification
		: ActivePictureClassification::UNAVAILABLE;
	const bool sparseTransition = observation.authorityOrigin == ActivePictureAuthorityOrigin::SPARSE_TRANSITION_EXPERIMENT;
	const bool validSparseTransition = sparseTransition && ValidSparseTransitionObservation(observation);
    const bool rememberedReturn = observation.authorityOrigin == ActivePictureAuthorityOrigin::REMEMBERED_EDGE_RETURN;
    const bool validRememberedReturn = rememberedReturn && ValidRememberedEdgeReturnObservation(observation);
    if (rememberedReturn && (!validRememberedReturn ||
        (observation.rememberedEdgeReturnProof.guarded && !m_guardedWindowAdmission)))
    {
        ClearCandidate();
        decision.reason = "remembered return proof does not match current native history and base";
        return decision;
    }
	if (sparseTransition && !validSparseTransition)
	{
		ClearCandidate();
		decision.reason = "experimental inward proof does not match current native base";
		return decision;
	}
	if (observation.frameNumber != 0 && m_lastObservedFrame != 0 &&
		observation.frameNumber <= m_lastObservedFrame)
	{
		if (m_matchingCandidates != 0)
		{
			decision.state =
				ActivePictureTransitionState::CANDIDATE_TRANSITION;
			decision.bounds = m_candidate;
			decision.authorityOrigin = m_candidateOrigin;
			decision.matchingCandidates = m_matchingCandidates;
			decision.contradictoryCandidates = m_contradictoryCandidates;
			decision.candidateReversals = m_candidateReversals;
			decision.firstContradictoryFrame =
				m_firstContradictoryFrame;
		}
		return decision;
	}
	if (observation.frameNumber != 0)
		m_lastObservedFrame = observation.frameNumber;
    if (rememberedReturn && m_candidateOrigin == ActivePictureAuthorityOrigin::REMEMBERED_EDGE_RETURN)
    {
        if (m_candidateRememberedLastSequence == UINT64_MAX || observation.frameNumber != m_candidateRememberedLastSequence + 1)
            ClearCandidate();
        else m_candidateRememberedLastSequence = observation.frameNumber;
    }


    if (m_oscillation.mixed && (!observation.available || OscillationBlocks(observation.bounds,observation))) {
        decision.reason = "alternating intersecting formats require uncropped current-source presentation";
        return decision;
    }
    if (m_oscillation.mixed && HasSustainedOscillationSupport(observation.bounds) &&
        observation.authorityOrigin == ActivePictureAuthorityOrigin::NATIVE && HasCropAuthority(observation) &&
        !observation.transitionDeferred) {
        StartCandidate(observation);
        return CommitCandidate(observation,"continuous native evidence resolves alternating formats");
    }

	if (observation.authorityOrigin == ActivePictureAuthorityOrigin::SPARSE_EXPERIMENT && m_hasStable)
	{
		ClearCandidate();
		decision.reason = "experimental startup cannot replace established authority";
		return decision;
	}
    const bool pairDisproved = observation.disprovedMatteSequence != 0 &&
        observation.disprovedMatteSequence == observation.frameNumber &&
        observation.available && observation.classification == ActivePictureClassification::PROVISIONAL &&
        (m_stable.trustedBarAxes == ActivePictureBounds::BarAxes::LEFT_RIGHT ||
         m_stable.trustedBarAxes == ActivePictureBounds::BarAxes::TOP_BOTTOM) &&
        ExactSparseBounds(m_stable, observation.disprovedMatteBase);
    // A failed opposing pair carries no replacement aspect. If the known
    // picture reaches the raster edge excluded by our sole accepted bar pair,
    // withdraw that obsolete crop. No ratio or orthogonal crop is inferred.
    if (m_hasStable && observation.authorityOrigin == ActivePictureAuthorityOrigin::NATIVE &&
        !HasCropAuthority(observation) && observation.bounds.rasterWidth == m_stable.rasterWidth &&
        observation.bounds.rasterHeight == m_stable.rasterHeight)
    {
        auto excludesColor = [](const ActivePictureAxisEvidence& axis, int before, int after) {
            return ((axis.colorAtRasterEdges & 1) && before > 0) ||
                ((axis.colorAtRasterEdges & 2) && after > 0);
        };
        const bool sideConflict = m_stable.trustedBarAxes == ActivePictureBounds::BarAxes::LEFT_RIGHT &&
            excludesColor(observation.axisEvidence.horizontal, m_stable.left, m_stable.rasterWidth - m_stable.right);
        const bool rowConflict = m_stable.trustedBarAxes == ActivePictureBounds::BarAxes::TOP_BOTTOM &&
            excludesColor(observation.axisEvidence.vertical, m_stable.top, m_stable.rasterHeight - m_stable.bottom);
        const auto& axis = observation.axisEvidence;
        const bool excludesMeasuredRows = observation.available &&
            observation.classification == ActivePictureClassification::PROVISIONAL &&
            m_stable.trustedBarAxes == ActivePictureBounds::BarAxes::TOP_BOTTOM &&
            ((axis.pictureTopDepth > 0 && m_stable.top >= axis.pictureTopDepth) ||
             (axis.pictureBottomDepth > 0 && m_stable.rasterHeight-m_stable.bottom >= axis.pictureBottomDepth));
        if (pairDisproved || excludesMeasuredRows || (!observation.transitionDeferred && (sideConflict || rowConflict))) {
            const ActivePictureBounds raster{0, 0, m_stable.rasterWidth, m_stable.rasterHeight,
                m_stable.rasterWidth, m_stable.rasterHeight, double(m_stable.rasterWidth) / m_stable.rasterHeight};
            if (StableRetentionAdmission(raster, ActivePictureClassification::FULL_RASTER_TRUSTED, nullptr)
                == ActivePicturePublicationAdmission::ACCEPTED) {
                m_hasStable = false;
                m_stable = {};
                m_stableClassification = ActivePictureClassification::UNAVAILABLE;
                m_hasGuardedRememberedEnvelope = false;
                m_guardedRememberedNominal = {};
                ClearCandidate();
                decision = {};
                decision.clearTransition = decision.withdrewInvalidMatte = true;
                decision.diagnostic = true;
                decision.reason = excludesMeasuredRows ? "current picture inside the retained top/bottom matte" :
                    pairDisproved ? "current picture crosses the retained matte" :
                    "current raster-edge color disproves the retained matte";
                return decision;
            }
        }
    }
    if (observation.transitionDeferred)
    {
        decision.diagnostic = decision.diagnostic || m_matchingCandidates != 0;
        ClearCandidate();
        decision.reason = "current presentation evidence defers logical transition";
        return decision;
    }
	if (!observation.available)
	{
		if (m_unavailableCandidates < 255)
			++m_unavailableCandidates;
		if (m_matchingCandidates > 0)
		{
			decision.diagnostic = true;
			decision.matchingCandidates = m_matchingCandidates;
			decision.contradictoryCandidates = m_contradictoryCandidates;
			decision.candidateReversals = m_candidateReversals;
			decision.reason =
				"candidate rejected by unavailable/ambiguous observation";
		}
		ClearCandidate();
		// Black/fade frames carry no geometry evidence. Preserve the last stable
		// mapping so a fade cannot create a false aspect-mode change.
		decision.state = ActivePictureTransitionState::UNAVAILABLE;
		decision.stable = m_hasStable;
		decision.confidence = 0.0;
		return decision;
	}
	m_unavailableCandidates = 0;
    // Only release the old pair when the current native measurement proves
    // picture at both new boundaries. Keep the independent axis exactly fixed.
    // CommitCandidate still checks the established aspect and geometry deadbands.
    if (m_hasStable && observation.authorityOrigin == ActivePictureAuthorityOrigin::NATIVE &&
        HasCropAuthority(observation) && ContainsPicture(observation.bounds, m_stable) &&
        !observation.axisEvidence.HasBlockingFailedBar(observation.bounds))
    {
        const auto& b = observation.bounds;
        const auto& axes = observation.axisEvidence;
        if (axes.currentInsetPerimeterMeasured && b.MatchesMeasuredPerimeter() &&
            !SameBounds(b, m_stable)) {
            StartCandidate(observation);
            return CommitCandidate(observation, "current native perimeter disproves inset graphic crop");
        }
        auto colorProvesExpansion = [](const ActivePictureAxisEvidence& axis, int extent,
            int oldStart, int oldEnd, int start, int end) {
            if (axis.state == ActivePictureAxisState::FULL_EXTENT_SUPPORTED)
                return axis.colorAtRasterEdges == 3 && start == 0 && end == extent &&
                    (oldStart > start || oldEnd < end);
            // The deepest inner color sample must lie inside the old matte.
            return axis.state == ActivePictureAxisState::TRUSTED_BARS && axis.colorInsideBarPair &&
                oldStart - start > 16 && end - oldEnd > 16;
        };
        const bool wider = b.top == m_stable.top && b.bottom == m_stable.bottom &&
            colorProvesExpansion(axes.horizontal, b.rasterWidth, m_stable.left, m_stable.right, b.left, b.right);
        const bool taller = b.left == m_stable.left && b.right == m_stable.right &&
            colorProvesExpansion(axes.vertical, b.rasterHeight, m_stable.top, m_stable.bottom, b.top, b.bottom);
        if (wider || taller) {
            StartCandidate(observation);
            return CommitCandidate(observation, "current color extends to both measured picture edges");
        }
    }
    if (ValidCurrentSpatialExpansion(observation))
    {
        // One completed spatial proof is one observation, not fabricated
        // adjacent history. Ordinary inward/uncertain transitions stay unchanged.
        StartCandidate(observation);
        return CommitCandidate(observation, "current strong spatial expansion accepted");
    }

    // Independently native nominal edges verify the same format, but do not
    // discard the retained uncertainty rows or relabel inferred authority.
    if (m_hasGuardedRememberedEnvelope && m_stableOrigin == ActivePictureAuthorityOrigin::REMEMBERED_EDGE_RETURN &&
        observation.authorityOrigin == ActivePictureAuthorityOrigin::NATIVE && HasCropAuthority(observation) &&
        !observation.axisEvidence.HasBlockingFailedBar(observation.bounds) &&
        ExactSparseBounds(observation.bounds, m_guardedRememberedNominal))
    {
        ClearCandidate();
        decision.confidence = 1.0;
        decision.reason = "native nominal return retains guarded presentation envelope";
        return decision;
    }
	ActivePictureBounds recentTrustedBounds;
	ActivePictureClassification recentTrustedClassification =
		ActivePictureClassification::UNAVAILABLE;
	// History may name native formats, but cannot canonicalize or promote an
	// experimental target into native authority or shorten its current proof.
	const bool matchesRecentTrusted = observation.authorityOrigin == ActivePictureAuthorityOrigin::NATIVE &&
		FindRecentTrustedGeometry(observation, recentTrustedBounds, recentTrustedClassification);
	if (!validSparseTransition && !validRememberedReturn && RetainsIncompleteInwardFormat(
		matchesRecentTrusted ? recentTrustedBounds : observation.bounds, observation.axisEvidence))
	{
		// Axis diagnostics already use the bounded edge trace. Only log a model
		// event here when incomplete evidence actually cancels in-flight proof.
		decision.diagnostic = m_matchingCandidates != 0;
		ClearCandidate();
		decision.reason = "failed bar axis cannot establish a new inward program format";
		return decision;
	}
	const bool exactNativeVerification = m_hasStable &&
		m_stableOrigin != ActivePictureAuthorityOrigin::NATIVE &&
		observation.authorityOrigin == ActivePictureAuthorityOrigin::NATIVE &&
		observation.classification == m_stableClassification && HasCropAuthority(observation) &&
		!observation.axisEvidence.HasBlockingFailedBar(observation.bounds) &&
		m_stable.left == observation.bounds.left && m_stable.top == observation.bounds.top &&
		m_stable.right == observation.bounds.right && m_stable.bottom == observation.bounds.bottom &&
		m_stable.rasterWidth == observation.bounds.rasterWidth &&
		m_stable.rasterHeight == observation.bounds.rasterHeight &&
		m_stable.trustedBarAxes == observation.bounds.trustedBarAxes;
	if (exactNativeVerification)
	{
		// Current, non-deferred native authority verifies this exact rectangle.
		// Near matches and remembered/provisional observations cannot upgrade it.
		m_stableOrigin = ActivePictureAuthorityOrigin::NATIVE;
        m_hasGuardedRememberedEnvelope = false;
        m_guardedRememberedNominal = {};
		ClearCandidate();
		decision.authorityOrigin = m_stableOrigin;
		decision.stableAuthorityOrigin = m_stableOrigin;
		decision.publish = true;
		decision.diagnostic = true;
		decision.reason = "exact native evidence verified experimental geometry";
		return decision;
	}
	// History can corroborate a current candidate, but cannot substitute nearby
	// coordinates that cross the minimum-change gate when the measured pixels do
	// not. Check current authoritative pixels before its canonical history entry.
	auto retention = HasCropAuthority(observation)
		? StableRetentionAdmission(observation.bounds, observation.classification, &observation.axisEvidence)
		: ActivePicturePublicationAdmission::ACCEPTED;
	if (retention == ActivePicturePublicationAdmission::ACCEPTED && matchesRecentTrusted)
		retention = StableRetentionAdmission(recentTrustedBounds, recentTrustedClassification,
			HasCropAuthority(observation) ? &observation.axisEvidence : nullptr);
	if (retention != ActivePicturePublicationAdmission::ACCEPTED)
	{
		const bool geometryMoved = !SameBounds(m_stable,
			matchesRecentTrusted ? recentTrustedBounds : observation.bounds);
		ClearCandidate();
		decision.state = ActivePictureTransitionState::STABLE;
		decision.bounds = decision.stableBounds = m_stable;
		decision.stable = true;
		decision.confidence = 1.0;
		decision.diagnostic = geometryMoved;
		if (geometryMoved)
			decision.reason = retention == ActivePicturePublicationAdmission::CONTAINED_COMPOSITION_RETAINED
				? "all-sided inset retained as inner composition"
				: retention == ActivePicturePublicationAdmission::STABLE_ASPECT_RETAINED
					? "picture retained within established aspect deadband"
					: "minor trusted geometry change retained within deadband";
		return decision;
	}
	if (matchesRecentTrusted)
	{
		if (!m_candidateUsesKnownTrustedGeometry ||
			!SameBounds(m_candidate, observation.bounds))
		{
			StartCandidate(observation);
			// Restore the complete trusted contract, not only its classification.
			// A provisional recurrence carries proposed coordinates but no bar-axis
			// authority; retaining that incomplete value could bypass directional
			// hysteresis and later publish an internally inconsistent crop.
			m_candidate = recentTrustedBounds;
			m_candidateClassification = recentTrustedClassification;
			m_candidateOrigin = ActivePictureAuthorityOrigin::NATIVE;
			m_candidateUsesKnownTrustedGeometry = true;
			decision.diagnostic = true;
			decision.reason =
				"recent trusted geometry candidate";
		}
		else if (m_matchingCandidates < 255)
		{
			++m_matchingCandidates;
		}

		decision.state =
			ActivePictureTransitionState::CANDIDATE_TRANSITION;
		decision.bounds = m_candidate;
		decision.authorityOrigin = m_candidateOrigin;
		decision.stableBounds = m_stable;
		decision.stable = true;
		// Keep the last stable presentation while the known geometry is
		// reacquired.  The renderer's outward presentation envelope guarantees
		// visibility; withdrawing the stable rectangle here only creates a flash.
		decision.clearTransition = false;
		decision.matchingCandidates = m_matchingCandidates;
		decision.confidence = std::min(
			1.0, static_cast<double>(m_matchingCandidates) /
			CLEAR_TRANSITION_CONFIRMATIONS);
		decision.firstContradictoryFrame = m_firstContradictoryFrame;
		decision.decisionLatencyFrames =
			observation.frameNumber >= m_firstContradictoryFrame ?
			observation.frameNumber - m_firstContradictoryFrame : 0;
        // A one-source jump on both edges is distinct from a gradual ramp.
        // Require each edge to move at least 1/16 of the native raster height.
        const auto& current = observation.bounds;
        const int largeStep = (current.rasterHeight + 15) / 16;
        if (observation.currentAbruptInwardPair && !observation.transitionDeferred &&
            observation.classification == ActivePictureClassification::BAR_CROP_TRUSTED &&
            observation.axisEvidence.vertical.scanComplete &&
            observation.axisEvidence.vertical.state == ActivePictureAxisState::TRUSTED_BARS &&
            current.trustedBarAxes == ActivePictureBounds::BarAxes::TOP_BOTTOM &&
            current.left == 0 && current.right == current.rasterWidth &&
            m_stable.left == current.left && m_stable.right == current.right &&
            m_stable.rasterHeight == current.rasterHeight && current.rasterHeight > 0 &&
            current.top - m_stable.top >= largeStep && m_stable.bottom - current.bottom >= largeStep &&
            SameBounds(current, recentTrustedBounds))
            return CommitCandidate(observation, "abrupt current paired bars reacquired on cut");
		if (m_matchingCandidates >= CLEAR_TRANSITION_CONFIRMATIONS)
			return CommitCandidate(observation, "recent trusted geometry reacquired");
		return decision;
	}

	if (!HasCropAuthority(observation))
	{
		const bool candidateChanged =
			m_matchingCandidates == 0 ||
			m_candidateClassification != observation.classification ||
			m_candidateOrigin != observation.authorityOrigin ||
			!SameSparseCandidateProof(observation) ||
			!SameRememberedCandidateProof(observation) ||
			!SameBounds(m_candidate, observation.bounds);
		if (candidateChanged)
			StartCandidate(observation);
		else if (m_matchingCandidates < 255)
			++m_matchingCandidates;
		decision.state = ActivePictureTransitionState::CANDIDATE_TRANSITION;
		decision.bounds = m_candidate;
		decision.authorityOrigin = m_candidateOrigin;
		decision.stableBounds =
			m_hasStable ? m_stable : ActivePictureBounds{};
		decision.stable = m_hasStable;
		decision.diagnostic = candidateChanged;
		decision.matchingCandidates = m_matchingCandidates;
		decision.contradictoryCandidates = m_contradictoryCandidates;
		decision.candidateReversals = m_candidateReversals;
		decision.confidence = 0.0;
		decision.reason =
			"provisional geometry lacks affirmative crop authority";
		return decision;
	}

	if (observation.classification ==
		ActivePictureClassification::FULL_RASTER_TRUSTED && !m_hasStable)
	{
		m_candidate = observation.bounds;
		m_candidateClassification = observation.classification;
		m_candidateOrigin = observation.authorityOrigin;
		m_matchingCandidates = 1;
		m_firstContradictoryFrame = observation.frameNumber;
		return CommitCandidate(
			observation, "safe full-raster authority accepted");
	}

	if (observation.classification ==
		ActivePictureClassification::FULL_RASTER_TRUSTED &&
		!SameBounds(m_stable, observation.bounds))
	{
		const bool candidateChanged = m_matchingCandidates == 0 ||
			m_candidateClassification != observation.classification ||
			m_candidateOrigin != observation.authorityOrigin ||
			!SameSparseCandidateProof(observation) ||
			!SameRememberedCandidateProof(observation) ||
			!SameBounds(m_candidate, observation.bounds);
		if (candidateChanged)
			StartCandidate(observation);
		else if (m_matchingCandidates < 255)
			++m_matchingCandidates;

		decision.state = ActivePictureTransitionState::CANDIDATE_TRANSITION;
		decision.bounds = m_candidate;
		decision.authorityOrigin = m_candidateOrigin;
		decision.stableBounds = m_stable;
		decision.stable = true;
		decision.diagnostic = candidateChanged;
		decision.matchingCandidates = m_matchingCandidates;
		decision.confidence = std::min(1.0,
			static_cast<double>(m_matchingCandidates) /
			CLEAR_TRANSITION_CONFIRMATIONS);
		decision.reason =
			"full-raster transition awaiting adjacent confirmation";
		if (m_matchingCandidates >= CLEAR_TRANSITION_CONFIRMATIONS)
			return CommitCandidate(
				observation, "full-raster transition confirmed");
		return decision;
	}

	if (!m_hasStable)
	{
		if (m_matchingCandidates == 0 ||
			m_candidateClassification != observation.classification ||
			m_candidateOrigin != observation.authorityOrigin ||
			!SameSparseCandidateProof(observation) ||
			!SameRememberedCandidateProof(observation) ||
			!SameBounds(m_candidate, observation.bounds))
		{
			StartCandidate(observation);
			decision.diagnostic = true;
			decision.reason = "initial geometry candidate";
		}
		else if (m_matchingCandidates < 255)
		{
			++m_matchingCandidates;
			m_candidate.aspectRatio =
				m_candidate.aspectRatio * 0.75 +
				observation.bounds.aspectRatio * 0.25;
		}
		decision.state = ActivePictureTransitionState::CANDIDATE_TRANSITION;
		decision.bounds = m_candidate;
		decision.authorityOrigin = m_candidateOrigin;
		decision.matchingCandidates = m_matchingCandidates;
		decision.confidence = static_cast<double>(m_matchingCandidates) /
			INITIAL_CONFIRMATIONS;
		if (m_matchingCandidates >= INITIAL_CONFIRMATIONS)
			return CommitCandidate(
				observation, "initial geometry confirmed");
		return decision;
	}

	if (SameBounds(m_stable, observation.bounds))
	{
		const uint8_t rejectedMatches = m_matchingCandidates;
		const uint8_t rejectedReversals = m_candidateReversals;
		ClearCandidate();
		decision.state = ActivePictureTransitionState::STABLE;
		decision.bounds = m_stable;
		decision.stable = true;
		decision.matchingCandidates = rejectedMatches;
		decision.candidateReversals = rejectedReversals;
		decision.confidence = 1.0;
		if (rejectedMatches > 0)
		{
			decision.diagnostic = true;
			decision.reason =
				"ambiguous transition candidate rejected by stable geometry";
		}
		return decision;
	}

	if (m_contradictoryCandidates < 255)
		++m_contradictoryCandidates;
	if (m_matchingCandidates == 0 ||
		m_candidateClassification != observation.classification ||
		m_candidateOrigin != observation.authorityOrigin ||
		!SameSparseCandidateProof(observation) ||
		!SameRememberedCandidateProof(observation) ||
		!SameBounds(m_candidate, observation.bounds))
	{
		StartCandidate(observation);
		decision.diagnostic = true;
		decision.reason = "materially different geometry candidate";
	}
	else
	{
		if (m_matchingCandidates < 255)
			++m_matchingCandidates;
		m_candidate.aspectRatio =
			m_candidate.aspectRatio * 0.75 +
			observation.bounds.aspectRatio * 0.25;
	}

	const uint8_t required = CLEAR_TRANSITION_CONFIRMATIONS;
	decision.state = ActivePictureTransitionState::CANDIDATE_TRANSITION;
	decision.bounds = m_candidate;
	decision.authorityOrigin = m_candidateOrigin;
	decision.stable = true;
	// Candidate changes are presentation-safe in the outward direction and
	// harmlessly conservative in the inward direction. Retain the stable
	// mapping until adjacent evidence commits the new authority.
	decision.clearTransition = false;
	decision.matchingCandidates = m_matchingCandidates;
	decision.contradictoryCandidates = m_contradictoryCandidates;
	decision.candidateReversals = m_candidateReversals;
	decision.confidence =
		std::min(1.0, static_cast<double>(m_matchingCandidates) / required);
	decision.firstContradictoryFrame = m_firstContradictoryFrame;
	decision.decisionLatencyFrames =
		observation.frameNumber >= m_firstContradictoryFrame ?
		observation.frameNumber - m_firstContradictoryFrame : 0;
	if (m_matchingCandidates >= required)
		return CommitCandidate(observation, "trusted transition confirmed");

	return decision;
}


bool ActivePictureTransitionModel::NativeObservationReaffirmsSparseEntry(
	const ActivePictureObservation& observation, const ActivePictureBounds& entry) const
{
	// Corroborate only this already-published sparse startup rectangle. A native
	// observation supplies independent evidence, not an upgrade of its origin.
	const auto& bounds = observation.bounds;
	return m_hasStable && m_stableOrigin == ActivePictureAuthorityOrigin::SPARSE_EXPERIMENT &&
		m_stableClassification == ActivePictureClassification::BAR_CROP_TRUSTED &&
		m_stable.left == entry.left && m_stable.top == entry.top &&
		m_stable.right == entry.right && m_stable.bottom == entry.bottom &&
		m_stable.rasterWidth == entry.rasterWidth && m_stable.rasterHeight == entry.rasterHeight &&
		m_stable.trustedBarAxes == entry.trustedBarAxes &&
		observation.authorityOrigin == ActivePictureAuthorityOrigin::NATIVE &&
		observation.classification == ActivePictureClassification::BAR_CROP_TRUSTED &&
		HasCropAuthority(observation) && !observation.transitionDeferred &&
		!observation.axisEvidence.HasBlockingFailedBar(bounds) &&
		bounds.trustedBarAxes == entry.trustedBarAxes &&
		bounds.left >= entry.left && bounds.top >= entry.top &&
		bounds.right <= entry.right && bounds.bottom <= entry.bottom &&
		WithinStableGeometryDeadband(entry, bounds);
}

bool ActivePictureTransitionModel::WouldAdmitGeometryChange(
	const ActivePictureObservation& observation) const
{
	const bool sparseTransition = ValidSparseTransitionObservation(observation);
    const bool rememberedReturn = ValidRememberedEdgeReturnObservation(observation);
	return m_hasStable && (observation.authorityOrigin == ActivePictureAuthorityOrigin::NATIVE || sparseTransition || rememberedReturn) &&
		HasCropAuthority(observation) && !SameBounds(m_stable, observation.bounds) &&
		StableRetentionAdmission(observation.bounds, observation.classification, &observation.axisEvidence) ==
			ActivePicturePublicationAdmission::ACCEPTED &&
		(sparseTransition || rememberedReturn || !RetainsIncompleteInwardFormat(observation.bounds, observation.axisEvidence));
}


bool ActivePictureTransitionModel::AdoptPublishedDecision(
	const ActivePictureTransitionDecision& decision,
	ActivePictureClassification classification, bool transitionDeferred,
	ActivePicturePublicationAdmission* admission,
	const ActivePictureAxisEvidenceSet* currentAxisEvidence,
	bool currentOutwardPictureConfirmed, const ActivePictureObservation* currentObservation)
{
	if (admission) *admission = ActivePicturePublicationAdmission::ACCEPTED;
	const auto reject = [admission](ActivePicturePublicationAdmission reason) {
		if (admission) *admission = reason;
		return false;
	};
	if (transitionDeferred) return reject(ActivePicturePublicationAdmission::DEFERRED);
	// Sparse experimental proof is live-only; no queued certificate may promote it.
	if (decision.authorityOrigin != ActivePictureAuthorityOrigin::NATIVE)
		return reject(ActivePicturePublicationAdmission::NON_AUTHORITATIVE);
    // The renderer consumes the queued decision's rectangle after success.
    // Reject nominal-only handoff here so live Observe retains the envelope.
    if (m_hasGuardedRememberedEnvelope && ExactSparseBounds(decision.bounds, m_guardedRememberedNominal))
        return reject(ActivePicturePublicationAdmission::STABLE_ASPECT_RETAINED);
	ActivePictureObservation observation;
	observation.available = true;
	observation.bounds = decision.bounds;
	observation.classification = classification;
	observation.authorityOrigin = decision.authorityOrigin;
	if (!decision.publish || !decision.stable ||
		!HasCropAuthority(observation))
		return reject(ActivePicturePublicationAdmission::NON_AUTHORITATIVE);
	// CommitCandidate records the pre-publication stable reference. A queue
	// model with a different history cannot transfer its confirmation to this
	// model. A separately proved outward expansion may tolerate one scan step
	// in the old reference only; exact axes and current target checks remain.
	const auto& base = decision.stableBounds;
	const bool matchingReference = m_hasStable
		? (base.left == m_stable.left && base.top == m_stable.top &&
			base.right == m_stable.right && base.bottom == m_stable.bottom &&
			base.rasterWidth == m_stable.rasterWidth && base.rasterHeight == m_stable.rasterHeight &&
			base.trustedBarAxes == m_stable.trustedBarAxes)
		: (base.left == 0 && base.top == 0 && base.right == 0 && base.bottom == 0 &&
			base.rasterWidth == 0 && base.rasterHeight == 0 &&
			base.trustedBarAxes == ActivePictureBounds::BarAxes::NONE);
	bool equivalentOutwardReference = false;
	if (!matchingReference && currentOutwardPictureConfirmed && m_hasStable &&
		classification == ActivePictureClassification::BAR_CROP_TRUSTED &&
		m_stableClassification == ActivePictureClassification::BAR_CROP_TRUSTED)
	{
		ActivePictureObservation reference;
		reference.available = true;
		reference.classification = ActivePictureClassification::BAR_CROP_TRUSTED;
		reference.bounds = base;
		const auto contains = [](const ActivePictureBounds& outer,
			const ActivePictureBounds& inner) {
			return outer.left <= inner.left && outer.top <= inner.top &&
				outer.right >= inner.right && outer.bottom >= inner.bottom;
		};
		const auto expands = [](const ActivePictureBounds& outer,
			const ActivePictureBounds& inner) {
			return outer.left < inner.left || outer.top < inner.top ||
				outer.right > inner.right || outer.bottom > inner.bottom;
		};
		// Match the source detector's actual scan step, not SameBounds' wider
		// temporal matching tolerance. Also bound total size difference so two
		// opposing edge errors cannot double this allowance.
		const int xStep = std::max(2, m_stable.rasterWidth / 960);
		const int yStep = std::max(2, m_stable.rasterHeight / 540);
		equivalentOutwardReference = HasCropAuthority(reference) &&
			base.rasterWidth == m_stable.rasterWidth &&
			base.rasterHeight == m_stable.rasterHeight &&
			decision.bounds.rasterWidth == m_stable.rasterWidth &&
			decision.bounds.rasterHeight == m_stable.rasterHeight &&
			base.trustedBarAxes == m_stable.trustedBarAxes &&
			decision.bounds.trustedBarAxes == m_stable.trustedBarAxes &&
			std::abs(base.left - m_stable.left) <= xStep &&
			std::abs(base.right - m_stable.right) <= xStep &&
			std::abs(base.top - m_stable.top) <= yStep &&
			std::abs(base.bottom - m_stable.bottom) <= yStep &&
			std::abs((base.right - base.left) - (m_stable.right - m_stable.left)) <= xStep &&
			std::abs((base.bottom - base.top) - (m_stable.bottom - m_stable.top)) <= yStep &&
			contains(decision.bounds, base) && contains(decision.bounds, m_stable) &&
			expands(decision.bounds, base) && expands(decision.bounds, m_stable);
	}
	if (!matchingReference && !equivalentOutwardReference)
		return reject(ActivePicturePublicationAdmission::STABLE_REFERENCE_MISMATCH);
	if (currentAxisEvidence && RetainsIncompleteInwardFormat(decision.bounds, *currentAxisEvidence))
		return reject(ActivePicturePublicationAdmission::INCOMPLETE_AXIS_RETAINED);
	const auto retention = StableRetentionAdmission(decision.bounds, classification, currentAxisEvidence);
	if (retention != ActivePicturePublicationAdmission::ACCEPTED)
		return reject(retention);
    if (m_oscillationHoldMs) {
        if (!currentObservation || !currentObservation->frameNumber ||
            (m_lastObservedFrame && currentObservation->frameNumber <= m_lastObservedFrame))
            return reject(ActivePicturePublicationAdmission::OSCILLATING_FORMAT_RETAINED);
        TrackOscillationObservation(*currentObservation);
        if (OscillationBlocks(decision.bounds,*currentObservation))
            return reject(ActivePicturePublicationAdmission::OSCILLATING_FORMAT_RETAINED);
        RecordOscillationPublication(decision.bounds,*currentObservation);
        m_lastObservedFrame = currentObservation->frameNumber;
    }
	if (m_hasStable && !SameBounds(m_stable, decision.bounds))
	{
		RememberTrustedGeometry(m_stable, m_stableClassification, m_stableOrigin);
	}
	m_stable = decision.bounds;
	m_stableClassification = classification;
	m_stableOrigin = decision.authorityOrigin;
    m_hasGuardedRememberedEnvelope = false;
    m_guardedRememberedNominal = {};
	m_hasStable = true;
	m_unavailableCandidates = 0;
	ClearCandidate();
	return true;
}


bool ActivePictureTransitionModel::FindRecentTrustedBarGeometry(
    const ActivePictureBounds& bounds, ActivePictureBounds& remembered) const
{
    // Select the same first geometric match used by known-format reacquisition.
    // An incompatible first match cannot be skipped in favor of another entry.
    for (size_t index = 0; index < m_recentTrustedCount; ++index)
    {
        const auto& known = m_recentTrusted[index];
        if (!SameBounds(known.bounds, bounds)) continue;
        if (known.classification != ActivePictureClassification::BAR_CROP_TRUSTED ||
            known.bounds.trustedBarAxes != ActivePictureBounds::BarAxes::TOP_BOTTOM)
            return false;
        remembered = known.bounds;
        return true;
    }
    return false;
}

RememberedEdgeReturnNomination ActivePictureTransitionModel::NominateRememberedEdgeReturnShadow(
    const ActivePictureBounds& observed, bool topTrusted, bool bottomTrusted) const
{
    return NominateRememberedEdgeReturnImpl(observed, topTrusted, bottomTrusted, true);
}
RememberedEdgeReturnHistoryStatus ActivePictureTransitionModel::GetRememberedEdgeReturnHistoryStatus() const
{
    RememberedEdgeReturnHistoryStatus result;
    const auto& context = m_rememberedContext;
    if ((!context.enabled && !context.shadowOnly) || !context.sourceGeneration) return result;
    const auto& pending = m_pendingNativeGeometry;
    result.overflowPending = pending.id && pending.sourceGeneration == context.sourceGeneration &&
        context.timestampMs >= pending.lastTickMs && context.timestampMs - pending.lastTickMs <= REMEMBERED_RETURN_MAX_AGE_MS &&
        context.sceneId >= pending.lastSceneId && (pending.lastSceneId == 0 ||
        context.sceneId - pending.lastSceneId <= REMEMBERED_RETURN_MAX_SCENE_DISTANCE);
    for (const auto& entry : m_qualifiedNativeGeometry)
    {
        if (!entry.id || entry.sourceGeneration != context.sourceGeneration ||
            context.timestampMs < entry.lastTickMs || context.timestampMs-entry.lastTickMs > REMEMBERED_RETURN_MAX_AGE_MS ||
            context.sceneId < entry.lastSceneId || context.sceneId-entry.lastSceneId > REMEMBERED_RETURN_MAX_SCENE_DISTANCE)
            continue;
        ++result.entries;
        if (entry.confirmedScenes >= 2) ++result.qualifiedEntries;
        result.maxConfirmedScenes = std::max(result.maxConfirmedScenes, entry.confirmedScenes);
    }
    return result;
}

RememberedEdgeReturnNomination ActivePictureTransitionModel::NominateGuardedRememberedEdgeReturn(
    const ActivePictureBounds& observed, bool topTrusted, bool bottomTrusted) const
{
    return NominateRememberedEdgeReturnImpl(observed, topTrusted, bottomTrusted, false, true);
}
bool ActivePictureTransitionModel::AdoptGuardedRememberedReturn(
    const ActivePictureObservation* observations, size_t observationCount,
    ActivePictureTransitionDecision* outDecision)
{
    if (!observations || observationCount < CLEAR_TRANSITION_CONFIRMATIONS || observationCount > 9 ||
        !m_rememberedContext.enabled || !m_rememberedContext.guardedEnabled || m_rememberedContext.shadowOnly ||
        m_rememberedContext.cadenceRepeat || m_rememberedContext.discontinuity ||
        observations[0].frameNumber != m_rememberedContext.sourceSequence ||
        (m_lastObservedFrame && observations[0].frameNumber <= m_lastObservedFrame) ||
        observations[0].frameNumber > UINT64_MAX-(observationCount-1)) return false;
    // Check the entire fixed window against the unchanged base/history before
    // allowing any of its frames to contribute ordinary confirmation votes.
    auto validator = *this;
    validator.ClearCandidate();
    validator.m_candidateRememberedProof = observations[0].rememberedEdgeReturnProof;
    for (size_t i=0; i<observationCount; ++i)
    {
        const auto& observation = observations[i];
        auto context = m_rememberedContext;
        context.sourceSequence = observation.frameNumber;
        context.timestampMs = observation.rememberedEdgeReturnProof.timestampMs;
        if (observation.frameNumber != observations[0].frameNumber+i || observation.transitionDeferred ||
            !observation.rememberedEdgeReturnProof.guarded ||
            context.timestampMs < m_rememberedContext.timestampMs ||
            context.timestampMs-m_rememberedContext.timestampMs > 500 ||
            (i && context.timestampMs < observations[i-1].rememberedEdgeReturnProof.timestampMs)) return false;
        validator.SetRememberedEdgeReturnContext(context);
        if (!validator.ValidRememberedEdgeReturnObservation(observation) ||
            !validator.SameRememberedCandidateProof(observation)) return false;
    }
    auto trial = *this;
    trial.ClearCandidate();
    trial.m_guardedWindowAdmission = true;
    ActivePictureTransitionDecision decision;
    for (size_t i=0; i<observationCount; ++i)
    {
        auto context = m_rememberedContext;
        context.sourceSequence = observations[i].frameNumber;
        context.timestampMs = observations[i].rememberedEdgeReturnProof.timestampMs;
        trial.SetRememberedEdgeReturnContext(context);
        decision = trial.Observe(observations[i]);
        if (decision.publish) break;
    }
    if (!decision.publish || !decision.stable ||
        decision.authorityOrigin != ActivePictureAuthorityOrigin::REMEMBERED_EDGE_RETURN ||
        !trial.m_hasGuardedRememberedEnvelope) return false;
    // Future-window verification cannot shorten an active oscillation dwell.
    if (OscillationBlocks(decision.bounds,observations[0])) return false;
    RecordOscillationPublication(decision.bounds,observations[0]);
    // Commit only presentation authority. Never copy future observation clocks,
    // source context or newly accumulated qualification into the live model.
    RememberTrustedGeometry(m_stable, m_stableClassification, m_stableOrigin);
    m_stable = trial.m_stable;
    m_stableClassification = trial.m_stableClassification;
    m_stableOrigin = trial.m_stableOrigin;
    m_hasStable = true;
    m_hasGuardedRememberedEnvelope = true;
    m_guardedRememberedNominal = trial.m_guardedRememberedNominal;
    m_unavailableCandidates = 0;
    ClearCandidate();
    decision.reason = "guarded remembered return verified across buffered source frames";
    if (outDecision) *outDecision = decision;
    return true;
}

bool ActivePictureTransitionModel::HasQualifiedNativeAspectPair(const ActivePictureBounds& base,
    const ActivePictureBounds& target, uint64_t sourceGeneration, uint64_t sceneId, uint64_t timestampMs) const
{
    // This is history corroboration only. Current pixels, frame identity and the
    // independent publication guard remain the caller's responsibility.
    if (!m_rememberedContextFresh || m_rememberedContext.discontinuity ||
        !sourceGeneration || sourceGeneration != m_rememberedContext.sourceGeneration ||
        !sceneId || !timestampMs || !m_hasStable ||
        m_stableOrigin != ActivePictureAuthorityOrigin::NATIVE ||
        m_stableClassification != ActivePictureClassification::BAR_CROP_TRUSTED)
        return false;
    const int step = std::max(2, base.rasterHeight / 540);
    auto valid = [&](const ActivePictureBounds& b) {
        if (b.rasterWidth <= 0 || b.rasterHeight <= 0 || b.left != 0 || b.right != b.rasterWidth ||
            b.top <= 0 || b.bottom >= b.rasterHeight || b.top >= b.bottom ||
            b.trustedBarAxes != ActivePictureBounds::BarAxes::TOP_BOTTOM ||
            std::abs(b.top - (b.rasterHeight-b.bottom)) > 2*step ||
            !std::isfinite(b.aspectRatio) || !IsCommonRememberedAspect(b)) return false;
        const double measured = static_cast<double>(b.right)/(b.bottom-b.top);
        return std::abs(measured-b.aspectRatio) <= 1e-6;
    };
    auto matches = [&](const ActivePictureBounds& a, const ActivePictureBounds& b) {
        return a.rasterWidth == b.rasterWidth && a.rasterHeight == b.rasterHeight &&
            a.left == b.left && a.right == b.right && a.trustedBarAxes == b.trustedBarAxes &&
            std::abs(a.top-b.top) <= step && std::abs(a.bottom-b.bottom) <= step;
    };
    if (!valid(base) || !valid(target) || !valid(m_stable) || !matches(base,m_stable) ||
        base.rasterWidth != target.rasterWidth || base.rasterHeight != target.rasterHeight ||
        SameRememberedFamily(base,target) ||
        (std::max(base.aspectRatio,target.aspectRatio)/std::min(base.aspectRatio,target.aspectRatio)-1.0)*100.0 <=
            STABLE_ASPECT_DEADBAND_PERCENT)
        return false;
    auto fresh = [&](uint64_t tick, uint64_t scene) {
        return tick && scene && timestampMs >= tick && timestampMs-tick <= REMEMBERED_RETURN_MAX_AGE_MS &&
            sceneId >= scene && sceneId-scene <= REMEMBERED_RETURN_MAX_SCENE_DISTANCE;
    };
    auto qualifiedMatch = [&](const ActivePictureBounds& query) {
        unsigned matching = 0;
        for (const auto& entry : m_qualifiedNativeGeometry)
        {
            if (!entry.id || entry.confirmedScenes < 2 || entry.sourceGeneration != sourceGeneration ||
                sceneId <= entry.activateAfterSceneId || !fresh(entry.lastTickMs,entry.lastSceneId) ||
                !valid(entry.bounds) || !matches(query,entry.bounds)) continue;
            if (fresh(entry.overflowTickMs,entry.overflowSceneId)) return false;
            for (const auto& retired : entry.retired)
            {
                // Both boundaries are freshly measured by the separate pixel
                // proof. Sampling-equivalent representatives are one geometry;
                // a midpoint must not bridge distinct retired/active rectangles.
                if (fresh(retired.lastTickMs,retired.lastSceneId) && matches(query,retired.bounds) &&
                    !matches(entry.bounds,retired.bounds)) return false;
            }
            if (++matching > 1) return false;
        }
        return matching == 1;
    };
    return qualifiedMatch(base) && qualifiedMatch(target);
}
